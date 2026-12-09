/* Backup and restore between raw disks/devices, raw images, VHDs and mfstools .bak/.tbk files. */
#include "tt.h"
#include "tt_apm.h"
#include "tt_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>

#define CHUNK (1u << 20)
#define BF_COMPRESSED 0x1
#define BF_MFSLSB 0x2
#define BF_NOBSWAP 0x80
#define BF_64 0x200
#define BF_BACKUPALL 0x400
#define BF_PARTLSB 0x10000

static void err_(char *e, size_t n, const char *fmt, const char *a)
{
    if (e && n) snprintf(e, n, fmt, a ? a : "");
}

static void swap_buf(uint8_t *b, size_t n)
{
    for (size_t i = 0; i + 1 < n; i += 2) { uint8_t c = b[i]; b[i] = b[i + 1]; b[i + 1] = c; }
}
static int is_zero(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) if (b[i]) return 0;
    return 1;
}
static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    if (a < b) return 0;
    for (size_t i = 0; i < b; i++) {
        char x = s[a - b + i], y = suf[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (x != y) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------- raw */
static int write_raw(tt_disk *d, tt_src *out, uint64_t total, int swab, int sparse, const tt_copy_opts *o, char *err, size_t el)
{
    uint8_t *buf = malloc(CHUNK);
    if (!buf) return -1;
    for (uint64_t p = 0; p < total; p += CHUNK) {
        if (o->cancel && *o->cancel) { free(buf); err_(err, el, "cancelled", NULL); return -1; }
        size_t n = total - p < CHUNK ? (size_t)(total - p) : CHUNK;
        if (tt_read(d->src, p, buf, n)) { free(buf); snprintf(err, el, "read error at byte %llu", (unsigned long long)p); return -1; }
        if (!(sparse && is_zero(buf, n))) {
            if (swab) swap_buf(buf, n);
            if (tt_write(out, p, buf, n)) { free(buf); snprintf(err, el, "write error at byte %llu", (unsigned long long)p); return -1; }
        }
        if (o->progress) o->progress(o->ud, p + n, total);
    }
    free(buf);
    return 0;
}

/* ------------------------------------------------------------- .bak/.tbk */
typedef struct { uint64_t first, count; } iv;
static int iv_cmp(const void *a, const void *b)
{
    const iv *x = a, *y = b;
    return x->first < y->first ? -1 : x->first > y->first;
}
typedef struct { iv *v; size_t n, cap; } ivl;
static void iv_add(ivl *l, uint64_t f, uint64_t c)
{
    if (!c) return;
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 1024; l->v = realloc(l->v, l->cap * sizeof *l->v); }
    l->v[l->n++] = (iv){f, c};
}
static int run_cb(uint64_t s, uint64_t c, void *ud) { iv_add(ud, s, c); return 0; }
typedef struct { tt_mfs *m; ivl *keep; } scan;
static int ino_cb(const tt_inode *in, void *ud)
{
    scan *s = ud;
    if (in->type == 2) tt_mfs_runs(s->m, in, run_cb, s->keep);
    return 0;
}

/* sectors of the MFS volume set worth keeping: everything outside media zones, plus all stream data */
static int mfs_blocks(tt_disk *d, ivl *out, uint64_t *total, int *is64, int *lsb)
{
    char e[160];
    tt_mfs *m = tt_mfs_open(d, e, sizeof e);
    if (!m) return -1;
    *total = tt_mfs_total_sectors(m);
    *is64 = tt_mfs_is64(m); *lsb = tt_mfs_lsb(m);
    ivl media = {0}, keep = {0};
    for (int i = 0; i < tt_mfs_nzones(m); i++) {
        int t; uint64_t f, s, fr;
        tt_mfs_zone_info(m, i, &t, &f, &s, &fr);
        if (t == 2) iv_add(&media, f, s);
    }
    scan sc = {m, &keep};
    tt_mfs_foreach_inode(m, ino_cb, &sc);
    qsort(keep.v, keep.n, sizeof *keep.v, iv_cmp);
    qsort(media.v, media.n, sizeof *media.v, iv_cmp);
    /* merge the kept stream runs */
    size_t k = 0;
    for (size_t i = 0; i < keep.n; i++) {
        if (k && keep.v[i].first <= keep.v[k - 1].first + keep.v[k - 1].count) {
            uint64_t end = keep.v[i].first + keep.v[i].count;
            if (end > keep.v[k - 1].first + keep.v[k - 1].count) keep.v[k - 1].count = end - keep.v[k - 1].first;
        } else keep.v[k++] = keep.v[i];
    }
    keep.n = k;
    /* the answer = [0,total) minus media zones, plus the kept runs */
    ivl all = {0};
    uint64_t cur = 0;
    for (size_t i = 0; i < media.n; i++) {
        if (media.v[i].first > cur) iv_add(&all, cur, media.v[i].first - cur);
        if (media.v[i].first + media.v[i].count > cur) cur = media.v[i].first + media.v[i].count;
    }
    if (cur < *total) iv_add(&all, cur, *total - cur);
    for (size_t i = 0; i < keep.n; i++) iv_add(&all, keep.v[i].first, keep.v[i].count);
    qsort(all.v, all.n, sizeof *all.v, iv_cmp);
    size_t j = 0;
    for (size_t i = 0; i < all.n; i++) {
        if (j && all.v[i].first <= all.v[j - 1].first + all.v[j - 1].count) {
            uint64_t end = all.v[i].first + all.v[i].count;
            if (end > all.v[j - 1].first + all.v[j - 1].count) all.v[j - 1].count = end - all.v[j - 1].first;
        } else all.v[j++] = all.v[i];
    }
    all.n = j;
    *out = all;
    free(media.v); free(keep.v);
    tt_mfs_close(m);
    return 0;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

typedef struct { z_stream z; tt_src *o; uint64_t pos; uint8_t *ob; int err; } zsink;
static int zs_write(zsink *s, const void *data, size_t n, int flush)
{
    s->z.next_in = (Bytef *)data; s->z.avail_in = (uInt)n;
    do {
        s->z.next_out = s->ob; s->z.avail_out = CHUNK;
        int r = deflate(&s->z, flush);
        if (r == Z_STREAM_ERROR) return -1;
        size_t have = CHUNK - s->z.avail_out;
        if (have) { if (tt_write(s->o, s->pos, s->ob, have)) return -1; s->pos += have; }
    } while (s->z.avail_out == 0);
    return 0;
}

typedef struct { tt_disk *d; int nmfs; const tt_part *mfs[32]; uint64_t mfs_start[32], mfs_sec[32]; } mfsmap;
static int mfs_read(const mfsmap *mm, uint64_t sec, void *buf, size_t nsec)
{
    uint8_t *b = buf;
    while (nsec) {
        int i;
        for (i = 0; i < mm->nmfs; i++) if (sec >= mm->mfs_start[i] && sec < mm->mfs_start[i] + mm->mfs_sec[i]) break;
        if (i == mm->nmfs) return -1;
        uint64_t rel = sec - mm->mfs_start[i], n = mm->mfs_sec[i] - rel;
        if (n > nsec) n = nsec;
        if (tt_part_read(mm->d, mm->mfs[i], rel, b, (size_t)n)) return -1;
        b += n * 512; sec += n; nsec -= (size_t)n;
    }
    return 0;
}

static int write_bak(tt_disk *d, tt_src *out, int swabbed, const tt_copy_opts *o, char *err, size_t el)
{
    /* partitions */
    const tt_part *raw[64]; int nraw = 0;
    mfsmap mm = {d, 0, {0}, {0}, {0}};
    uint64_t cum = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        const char *k = tt_part_kind(p);
        if (!strcmp(k, "MFS")) {
            if (mm.nmfs < 32) {
                mm.mfs[mm.nmfs] = p; mm.mfs_start[mm.nmfs] = cum; mm.mfs_sec[mm.nmfs] = p->sectors & ~1023ULL;
                cum += mm.mfs_sec[mm.nmfs]; mm.nmfs++;
            }
        } else if (!strcmp(k, "ext") || !strcmp(k, "boot")) { if (nraw < 64) raw[nraw++] = p; }
    }
    if (!mm.nmfs) { err_(err, el, "no MFS partitions to back up", NULL); return -1; }
    ivl blocks = {0};
    uint64_t total = 0; int is64 = 0, lsb = 0;
    if (mfs_blocks(d, &blocks, &total, &is64, &lsb)) {
        /* cannot parse MFS (second drive, damaged): keep the volumes whole */
        total = cum;
        blocks.n = 0;
        iv_add(&blocks, 0, cum);
    }
    uint64_t data_sectors = 1;
    for (int i = 0; i < nraw; i++) data_sectors += raw[i]->sectors;
    for (size_t i = 0; i < blocks.n; i++) data_sectors += blocks.v[i].count;
    uint64_t info_bytes = ((uint64_t)nraw + blocks.n + mm.nmfs) * 16;
    uint64_t info_sec = (info_bytes + 511) / 512;
    uint8_t hdr[512] = {0};
    memcpy(hdr, "KABT", 4);
    int level = o->level > 0 ? o->level : 6;
    uint32_t flags = BF_COMPRESSED | ((uint32_t)level << 12) | BF_BACKUPALL | (is64 ? BF_64 : 0) | (lsb ? BF_MFSLSB : 0) | (swabbed ? 0 : BF_NOBSWAP) | (d->lsb ? BF_PARTLSB : 0);
    put32(hdr + 4, flags); put32(hdr + 8, (uint32_t)(data_sectors + info_sec));
    put32(hdr + 12, (uint32_t)nraw); put32(hdr + 16, (uint32_t)blocks.n); put32(hdr + 20, (uint32_t)mm.nmfs);
    if (tt_write(out, 0, hdr, 512)) { err_(err, el, "cannot write backup header", NULL); free(blocks.v); return -1; }
    zsink zs;
    memset(&zs, 0, sizeof zs);
    zs.o = out; zs.pos = 512; zs.ob = malloc(CHUNK);
    if (deflateInit(&zs.z, level) != Z_OK) { free(zs.ob); free(blocks.v); return -1; }
    uint8_t *info = calloc(1, (size_t)info_sec * 512);
    size_t p = 0;
    for (int i = 0; i < nraw; i++, p += 16) { put64(info + p, raw[i]->sectors); info[p + 8] = (uint8_t)raw[i]->num; info[p + 9] = 0; }
    for (size_t i = 0; i < blocks.n; i++, p += 16) { put64(info + p, blocks.v[i].first); put64(info + p + 8, blocks.v[i].count); }
    for (int i = 0; i < mm.nmfs; i++, p += 16) { put64(info + p, mm.mfs_sec[i]); info[p + 8] = (uint8_t)mm.mfs[i]->num; info[p + 9] = 0; }
    int rc = zs_write(&zs, info, (size_t)info_sec * 512, Z_NO_FLUSH);
    free(info);
    uint8_t *buf = malloc(CHUNK);
    uint64_t done = 0, want = data_sectors * 512;
    if (!rc) rc = tt_read(d->src, 0, buf, 512) || zs_write(&zs, buf, 512, Z_NO_FLUSH);
    done += 512;
    for (int i = 0; i < nraw && !rc; i++) {
        for (uint64_t s = 0; s < raw[i]->sectors && !rc; s += CHUNK / 512) {
            uint64_t n = raw[i]->sectors - s < CHUNK / 512 ? raw[i]->sectors - s : CHUNK / 512;
            rc = tt_part_read(d, raw[i], s, buf, (size_t)n) || zs_write(&zs, buf, (size_t)n * 512, Z_NO_FLUSH);
            done += n * 512;
            if (o->progress) o->progress(o->ud, done, want);
            if (o->cancel && *o->cancel) { rc = -2; break; }
        }
    }
    for (size_t b = 0; b < blocks.n && !rc; b++) {
        for (uint64_t s = 0; s < blocks.v[b].count && !rc; s += CHUNK / 512) {
            uint64_t n = blocks.v[b].count - s < CHUNK / 512 ? blocks.v[b].count - s : CHUNK / 512;
            rc = mfs_read(&mm, blocks.v[b].first + s, buf, (size_t)n) || zs_write(&zs, buf, (size_t)n * 512, Z_NO_FLUSH);
            done += n * 512;
            if (o->progress) o->progress(o->ud, done, want);
            if (o->cancel && *o->cancel) { rc = -2; break; }
        }
    }
    if (!rc) rc = zs_write(&zs, "", 0, Z_FINISH);
    deflateEnd(&zs.z);
    free(buf); free(zs.ob); free(blocks.v);
    if (rc == -2) err_(err, el, "cancelled", NULL);
    else if (rc) err_(err, el, "backup failed while reading or writing", NULL);
    return rc ? -1 : 0;
}


/* ------------------------------------------------- MFS Live (WinMFS / DvrBARS "MFSLIVEV002") ----
 * Written to the layout read by open_live in tt_bak.c (worked out from 13 real backups): 0xC4 header, the boot sector,
 * the boot-set partitions (kernel, root, var of the active slot) and the MFS application partitions each as one zlib
 * stream, and the stream data of the recordings as {fsid, sectors, 0, 0, start} runs. Header word 0x70 is the highest inode
 * written, 0x74 the run count, 0x7c 1 + the partition sizes and 0x84 the file size in sectors (all from the WinMFS disassembly). Not tested with WinMFS itself. */
typedef struct { uint32_t fsid; uint64_t sec, cnt; } lrun; /* fsid field holds the inode number written to the run header */
typedef struct { lrun *v; size_t n, cap; uint32_t fsid; uint64_t left; int swab; uint64_t zf[64], zs[64]; int nz; tt_mfs *m_; } lscan;
static int lrun_cb(uint64_t sec, uint64_t cnt, void *ud)
{
    lscan *l = ud;
    int in = 0;
    for (int i = 0; i < l->nz; i++) if (sec >= l->zf[i] && sec + cnt <= l->zf[i] + l->zs[i]) in = 1;
    if (!in || !l->left) return 0;
    if (cnt > l->left) cnt = l->left;   /* WinMFS stops at blocksize * blockused bytes of each stream */
    l->left -= cnt;
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 256; l->v = realloc(l->v, l->cap * sizeof *l->v); }
    l->v[l->n++] = (lrun){l->fsid, sec, cnt};
    return 0;
}
static int lino_cb(const tt_inode *in, void *ud)
{
    lscan *l = ud;
    /* only the small system streams (loopsets, demo and the like), never recordings. WinMFS (disassembled) skips a stream when
     * a value of its inode passes a per-drive limit, except on byte swapped drives (Series 1), where it keeps everything.
     * The field and limit are not known; fsid <= 3000 reproduces the kept set of the real Series 2 backups (kept fsids
     * <= 2417, skipped >= 3397), though not those of the 11.x TiVo HD ones. */
    if (in->type == 2 && (l->swab || in->fsid <= 3000) && in->blockused) {
        l->left = ((uint64_t)in->blocksize * in->blockused) >> 9;
        const uint8_t *r = in->raw;
        l->fsid = tt_mfs_lsb(l->m_) ? (uint32_t)(r[16] | r[17] << 8 | r[18] << 16 | (uint32_t)r[19] << 24) : (uint32_t)(r[19] | r[18] << 8 | r[17] << 16 | (uint32_t)r[16] << 24);
        tt_mfs_runs(l->m_, in, lrun_cb, l);
    }
    return 0;
}

static uint32_t ext_wtime(tt_disk *d, const tt_part *p)
{
    uint8_t b[1024];
    if (!p || p->sectors < 4 || tt_part_read(d, p, 2, b, 2)) return 0;
    if (b[56] != 0x53 || b[57] != 0xEF) return 0;
    return b[48] | b[49] << 8 | b[50] << 16 | (uint32_t)b[51] << 24;
}
static const tt_part *part_by_num(tt_disk *d, int n)
{
    for (int i = 0; i < d->nparts; i++) if (d->parts[i].num == n && d->parts[i].sectors) return &d->parts[i];
    return NULL;
}
static int live_deflate(tt_disk *d, const tt_part *p, tt_src *out, uint64_t *pos, int swab, int level, const tt_copy_opts *o, uint64_t *done, uint64_t want, uint64_t *comp)
{
    zsink zs;
    memset(&zs, 0, sizeof zs);
    zs.o = out; zs.pos = *pos; zs.ob = malloc(CHUNK);
    if (deflateInit(&zs.z, level) != Z_OK) { free(zs.ob); return -1; }
    uint8_t *buf = malloc(CHUNK);
    int rc = 0;
    for (uint64_t s = 0; s < p->sectors && !rc; s += CHUNK / 512) {
        uint64_t n = p->sectors - s < CHUNK / 512 ? p->sectors - s : CHUNK / 512;
        rc = tt_part_read(d, p, s, buf, (size_t)n);
        if (!rc && swab) swap_buf(buf, (size_t)n * 512);
        if (!rc) rc = zs_write(&zs, buf, (size_t)n * 512, Z_NO_FLUSH);
        *done += n * 512;
        if (o->progress) o->progress(o->ud, *done, want);
        if (o->cancel && *o->cancel) rc = -2;
    }
    if (!rc) rc = zs_write(&zs, "", 0, Z_FINISH);
    deflateEnd(&zs.z);
    *comp = zs.pos - *pos; *pos = zs.pos;
    free(buf); free(zs.ob);
    return rc;
}
static int write_live(tt_disk *d, tt_src *out, int swab, const tt_copy_opts *o, char *err, size_t el)
{
    const tt_part *boot[3] = {0}, *app[16], *med[16];
    int napp = 0, nmed = 0;
    int slot = 2;
    int has2 = part_by_num(d, 2) && part_by_num(d, 3) && part_by_num(d, 4), has5 = part_by_num(d, 5) && part_by_num(d, 6) && part_by_num(d, 7);
    if (has5 && !has2) slot = 5;
    else if (has2 && has5) slot = ext_wtime(d, part_by_num(d, 6)) > ext_wtime(d, part_by_num(d, 3)) ? 5 : 2; /* the root written last is the active slot */
    for (int i = 0; i < 3; i++) boot[i] = part_by_num(d, slot + i);
    mfsmap mm = {d, 0, {0}, {0}, {0}};
    uint64_t cum = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        if (strcmp(tt_part_kind(p), "MFS") || !p->sectors) continue;
        if (mm.nmfs < 32) { mm.mfs[mm.nmfs] = p; mm.mfs_start[mm.nmfs] = cum; mm.mfs_sec[mm.nmfs] = p->sectors & ~1023ULL; cum += mm.mfs_sec[mm.nmfs]; mm.nmfs++; }
        int ismed = strstr(p->name, "media") != NULL;
        if (!strstr(p->name, "media") && !strstr(p->name, "pplication")) ismed = (mm.nmfs % 2) == 0;
        if (ismed) { if (nmed < 16) med[nmed++] = p; } else if (napp < 16) app[napp++] = p;
    }
    if (!mm.nmfs || !boot[0] || !boot[1] || !boot[2]) { err_(err, el, "MFS Live backups need the kernel, root and var partitions and the MFS pair on the drive", NULL); return -1; }
    int n1 = 3, n2 = mm.nmfs;
    uint64_t t1 = 0xc4 + 512, t2 = t1 + 40ULL * n1, pos = t2 + 40ULL * n2, d1 = pos;
    int level = o->level > 0 ? o->level : 6;
    uint64_t want = 512, done = 0;
    for (int i = 0; i < n1; i++) want += boot[i]->sectors * 512;
    for (int i = 0; i < napp; i++) want += app[i]->sectors * 512;
    uint8_t *tab = calloc((size_t)(n1 + n2), 40);
    if (!tab) { err_(err, el, "out of memory", NULL); return -1; }
    uint8_t hdr[0xc4 + 512] = {0};
    int rc = 0;
    for (int i = 0; i < n1 && !rc; i++) {
        uint64_t c = 0;
        rc = live_deflate(d, boot[i], out, &pos, swab, level, o, &done, want, &c);
        put32(tab + 40 * i, (uint32_t)boot[i]->num); put32(tab + 40 * i + 12, 1); put64(tab + 40 * i + 24, boot[i]->sectors); put64(tab + 40 * i + 32, c);
    }
    uint64_t d2 = pos;
    for (int k = 0; k < n2 && !rc; k++) {
        const tt_part *p = mm.mfs[k];
        uint8_t *r = tab + 40 * (n1 + k);
        int ismed = 1;
        for (int j = 0; j < napp; j++) if (app[j] == p) ismed = 0;
        put32(r, (uint32_t)p->num); put32(r + 12, 1); put64(r + 24, p->sectors);
        if (ismed) { put64(r + 16, 0x40); continue; }
        uint64_t c = 0;
        rc = live_deflate(d, p, out, &pos, swab, level, o, &done, want, &c);
        put64(r + 32, c);
    }
    uint64_t media_at = pos;
    uint32_t nruns = 0, maxino = 0;
    if (!rc) {
        char e[160];
        tt_mfs *m = tt_mfs_open(d, e, sizeof e);
        lscan l = {0};
        l.m_ = m; l.swab = swab;
        if (m) {
            for (int i = 0; i < tt_mfs_nzones(m) && l.nz < 64; i++) { int t; uint64_t f, s2, fr; tt_mfs_zone_info(m, i, &t, &f, &s2, &fr); if (t == 2) { l.zf[l.nz] = f; l.zs[l.nz] = s2; l.nz++; } }
            tt_mfs_foreach_inode(m, lino_cb, &l);
        }
        uint8_t *buf = malloc(CHUNK);
        for (size_t i = 0; i < l.n && !rc; i++) {
            for (uint64_t off = 0; off < l.v[i].cnt && !rc;) {
                uint64_t n = l.v[i].cnt - off > 0xff00 ? 0xff00 : l.v[i].cnt - off;
                uint8_t mh[24] = {0};
                put32(mh, l.v[i].fsid); put32(mh + 4, (uint32_t)n); put64(mh + 16, l.v[i].sec + off);
                rc = tt_write(out, pos, mh, 24);
                pos += 24;
                for (uint64_t s2 = 0; s2 < n && !rc; s2 += CHUNK / 512) {
                    uint64_t c = n - s2 < CHUNK / 512 ? n - s2 : CHUNK / 512;
                    rc = mfs_read(&mm, l.v[i].sec + off + s2, buf, (size_t)c);
                    if (!rc && swab) swap_buf(buf, (size_t)c * 512);
                    if (!rc) rc = tt_write(out, pos, buf, (size_t)c * 512);
                    pos += c * 512;
                    if (o->cancel && *o->cancel) rc = -2;
                }
                off += n; nruns++;
            }
        }
        for (size_t i = 0; i < l.n; i++) if (l.v[i].fsid > maxino) maxino = l.v[i].fsid;
        free(buf); free(l.v);
        if (m) tt_mfs_close(m);
    }
    if (!rc) {
        memcpy(hdr, "MFSLIVEV002", 11);
        snprintf((char *)hdr + 0x20, 32, "not set in MFS");
        hdr[0x60] = swab ? 1 : 0; hdr[0x62] = 3;
        put32(hdr + 0x68, (uint32_t)n1); put32(hdr + 0x6c, (uint32_t)n2); put32(hdr + 0x74, nruns);
        put32(hdr + 0x78, napp && app[0]->sectors == 0x90000 ? 0x80000 : 0x40000); /* 0x80000 on every 11.x image, 0x40000 on all others seen */ {
            uint64_t sum = 1;                         /* WinMFS: 1 + the sizes of every partition but the map and swap */
            for (int i = 0; i < d->nparts; i++) { int nn = d->parts[i].num; if ((nn >= 2 && nn <= 7) || nn == 9) sum += d->parts[i].sectors; }
            for (int k = 0; k < n2; k++) sum += mm.mfs[k]->sectors;
            put64(hdr + 0x7c, sum);
            put32(hdr + 0x70, maxino);                 /* highest inode number written */
            put64(hdr + 0x84, pos / 512);              /* file size in sectors */
        }
        put64(hdr + 0x8c, t1); put64(hdr + 0x94, t2); put64(hdr + 0x9c, media_at); put64(hdr + 0xa4, d1); put64(hdr + 0xac, d2);
        time_t now = time(NULL);
        struct tm *tmv = localtime(&now);
        if (tmv) {
            uint16_t st[8] = {(uint16_t)(tmv->tm_year + 1900), (uint16_t)(tmv->tm_mon + 1), (uint16_t)tmv->tm_wday, (uint16_t)tmv->tm_mday, (uint16_t)tmv->tm_hour, (uint16_t)tmv->tm_min, (uint16_t)tmv->tm_sec, 0};
            for (int i = 0; i < 8; i++) { hdr[0xb4 + 2 * i] = (uint8_t)st[i]; hdr[0xb5 + 2 * i] = (uint8_t)(st[i] >> 8); }
        }
        rc = tt_read(d->src, 0, hdr + 0xc4, 512);
        if (!rc && swab) swap_buf(hdr + 0xc4, 512);
        if (!rc) rc = tt_write(out, 0, hdr, sizeof hdr) || tt_write(out, t1, tab, (size_t)(n1 + n2) * 40);
    }
    free(tab);
    if (rc == -2) err_(err, el, "cancelled", NULL);
    else if (rc) err_(err, el, "MFS Live backup failed while reading or writing", NULL);
    return rc ? -1 : 0;
}

/* ---------------------------------------------------------------- driver */
static int write_disk(tt_disk *d, int src_swabbed, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    tt_outfmt fmt = o->fmt;
    if (ends_with(dst, ".vhd")) fmt = TT_OUT_VHD;
    else if (fmt != TT_OUT_LIVE && (ends_with(dst, ".tbk") || ends_with(dst, ".bak"))) fmt = TT_OUT_TBK;
    int swab = o->swab_out < 0 ? src_swabbed : o->swab_out;
    uint64_t total = d->sectors * 512;
    if (fmt == TT_OUT_LIVE) {
        tt_src *out = tt_src_create(dst, -1);
        if (!out) { err_(err, el, "cannot create %s", dst); return -1; }
        int rc = write_live(d, out, swab, o, err, el);
        tt_close(out);
        return rc;
    }
    if (fmt == TT_OUT_BAK || fmt == TT_OUT_TBK) {
        tt_src *out = tt_src_create(dst, -1);
        if (!out) { err_(err, el, "cannot create %s", dst); return -1; }
        int rc = write_bak(d, out, src_swabbed, o, err, el);
        tt_close(out);
        return rc;
    }
    tt_src *probe = tt_src_file(dst, 0);
    int is_dev = 0;
    if (probe) {
        is_dev = probe->size >= 0 && strncmp(dst, "/dev/", 5) == 0;
        tt_close(probe);
    }
    if (is_dev && !o->force) { err_(err, el, "refusing to write to a raw device without --yes (%s)", dst); return -1; }
    tt_src *out;
    int sparse = 0;
    if (is_dev) {
        out = tt_src_file(dst, 1);
        if (out && out->size >= 0 && (uint64_t)out->size < total) { err_(err, el, "target %s is smaller than the image", dst); tt_close(out); return -1; }
    } else {
        out = tt_src_create(dst, (int64_t)total + (fmt == TT_OUT_VHD ? 512 : 0));
        sparse = 1;
    }
    if (!out) { err_(err, el, "cannot open %s for writing", dst); return -1; }
    int rc = write_raw(d, out, total, swab, sparse, o, err, el);
    if (!rc && fmt == TT_OUT_VHD) {
        uint8_t f[512];
        tt_vhd_footer(total, f);
        rc = tt_write(out, total, f, 512);
        if (rc) err_(err, el, "cannot write the VHD footer", NULL);
    }
    tt_close(out);
    return rc;
}

int tt_backup(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    tt_disk *d = tt_disk_open(src, 0, NULL, err, el);
    if (!d) return -1;
    int rc = write_disk(d, d->swab, dst, o, err, el);
    tt_disk_close(d);
    return rc;
}

int tt_restore(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    uint8_t m4[4] = {0};
    tt_src *peek = tt_src_file(src, 0);
    if (!peek) { err_(err, el, "cannot open %s", src); return -1; }
    int isbak = !tt_read(peek, 0, m4, 4) && (!memcmp(m4, "TBAK", 4) || !memcmp(m4, "KABT", 4) || !memcmp(m4, "TBK3", 4) || !memcmp(m4, "3KBT", 4) || !memcmp(m4, "MFSL", 4));
    tt_close(peek);
    if (isbak) {
        tt_bak *b = tt_bak_open(src, NULL, err, el);
        if (!b) return -1;
        char de[256] = "";
        tt_disk *bd = tt_bak_restore_disk(b, de, sizeof de);
        if (!bd) {
            err_(err, el, "cannot restore this backup onto a disk: %s", de);
            tt_bak_close(b);
            return -1;
        }
        int rc = write_disk(bd, tt_bak_swapped(b), dst, o, err, el);
        tt_bak_close(b);
        return rc;
    }
    return tt_backup(src, dst, o, err, el);
}

/* ------------------------------------------------------------------ editing a file inside an image or backup */
static int edit_in_disk(const char *path, const char *mfs_path, const void *data, size_t len, char *err, size_t el)
{
    tt_disk *d = tt_disk_open(path, 1, NULL, err, el);
    if (!d) return -1;
    tt_mfs *m = tt_mfs_open(d, err, el);
    int rc = -1;
    if (m) { rc = tt_mfs_replace(m, mfs_path, data, len, err, el); tt_mfs_close(m); }
    tt_disk_close(d);
    return rc;
}
int tt_edit_file(const char *image, const char *mfs_path, const void *data, size_t len, const char *out_backup, char *done_path, size_t dn, char *err, size_t el)
{
    uint8_t h[16] = {0};
    FILE *f = fopen(image, "rb");
    if (!f) { snprintf(err, el, "cannot open %s", image); return -1; }
    size_t got = fread(h, 1, sizeof h, f);
    fclose(f);
    (void)got;
    if (!memcmp(h, "conectix", 8)) { snprintf(err, el, "dynamic VHDs cannot be edited in place (fixed VHDs and raw images can); restore it to a raw image first"); return -1; }
    int live = !memcmp(h, "MFSLIVEV", 8), v1 = !memcmp(h, "TBAK", 4) || !memcmp(h, "KABT", 4), v3 = !memcmp(h, "TBK3", 4) || !memcmp(h, "3KBT", 4);
    if (v3) { snprintf(err, el, "TBK3 backups cannot be restored yet, so they cannot be edited"); return -1; }
    if (!live && !v1) {
        if (done_path) snprintf(done_path, dn, "%s", image);
        return edit_in_disk(image, mfs_path, data, len, err, el);
    }
    /* a backup: restore to a temporary image beside it, edit that, write a new backup, remove the temporary image */
    char out[1100], tmp[1100], base[1000], *dot;
    if (out_backup) snprintf(out, sizeof out, "%s", out_backup);
    else {
        snprintf(base, sizeof base, "%s", image);
        dot = strrchr(base, '.');
        char ext[16];
        snprintf(ext, sizeof ext, "%s", dot ? dot : ".tbk");
        if (dot) *dot = 0;
        snprintf(out, sizeof out, "%s-edited%s", base, ext);
    }
    snprintf(tmp, sizeof tmp, "%s.editing.img", out);
    tt_copy_opts o;
    memset(&o, 0, sizeof o);
    o.fmt = TT_OUT_RAW; o.swab_out = -1; o.level = 6;
    int rc = tt_restore(image, tmp, &o, err, el);
    if (!rc) rc = edit_in_disk(tmp, mfs_path, data, len, err, el);
    if (!rc) {
        memset(&o, 0, sizeof o);
        o.swab_out = -1; o.level = 6;
        const char *oe = strrchr(out, '.');
        o.fmt = live ? TT_OUT_LIVE : (oe && !strcasecmp(oe, ".bak") ? TT_OUT_BAK : TT_OUT_TBK);
        rc = tt_backup(tmp, out, &o, err, el);
    }
    remove(tmp);
    if (rc) remove(out);
    else if (done_path) snprintf(done_path, dn, "%s", out);
    return rc;
}
