/* Backup and restore between raw disks/devices, raw images, VHDs and mfstools .bak/.tbk files. */
#include "tt.h"
#include "tt_apm.h"
#include "tt_os.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>

#define CHUNK         (1u << 20)
#define BF_COMPRESSED 0x1
#define BF_MFSLSB     0x2
#define BF_NOBSWAP    0x80
#define BF_64         0x200
#define BF_BACKUPALL  0x400
#define BF_PARTLSB    0x10000

static void err_(char *e, size_t n, const char *fmt, const char *a)
{
    if (e && n) snprintf(e, n, fmt, a ? a : "");
}

static void swap_buf(uint8_t *b, size_t n)
{
    for (size_t i = 0; i + 1 < n; i += 2) {
        uint8_t c = b[i];
        b[i] = b[i + 1];
        b[i + 1] = c;
    }
}
static int is_zero(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (b[i]) return 0;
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
/* the end of the last non-zero data, rounded up to a whole MiB: where a truncated image stops */
static uint64_t used_end(tt_disk *d, uint64_t total, const tt_copy_opts *o)
{
    uint8_t *buf = malloc(CHUNK);
    if (!buf) return total;
    uint64_t end = total, res = total;
    while (end > 0) {
        if (o->cancel && *o->cancel) break;
        uint64_t st = (end - 1) / CHUNK * CHUNK;
        size_t n = (size_t)(end - st);
        if (tt_read(d->src, st, buf, n)) break;
        if (!is_zero(buf, n)) {
            size_t k = n;
            while (k && !buf[k - 1])
                k--;
            res = st + k;
            res = (res + CHUNK - 1) / CHUNK * CHUNK;
            if (res > total) res = total;
            break;
        }
        end = st;
        if (!end) res = CHUNK < total ? CHUNK : total; /* all zero: keep one MiB */
        if (o->progress) o->progress(o->ud, total - end, total);
    }
    free(buf);
    return res;
}
static int write_raw(tt_disk *d, tt_src *out, uint64_t total, int swab, int sparse, const tt_copy_opts *o, char *err,
                     size_t el)
{
    uint8_t *buf = malloc(CHUNK);
    if (!buf) return -1;
    for (uint64_t p = 0; p < total; p += CHUNK) {
        if (o->cancel && *o->cancel) {
            free(buf);
            err_(err, el, "cancelled", NULL);
            return -1;
        }
        size_t n = total - p < CHUNK ? (size_t)(total - p) : CHUNK;
        if (tt_read(d->src, p, buf, n)) {
            free(buf);
            snprintf(err, el, "read error at byte %llu", (unsigned long long)p);
            return -1;
        }
        if (!(sparse && is_zero(buf, n))) {
            if (swab) swap_buf(buf, n);
            if (tt_write(out, p, buf, n)) {
                free(buf);
                snprintf(err, el, "write error at byte %llu", (unsigned long long)p);
                return -1;
            }
        }
        if (o->progress) o->progress(o->ud, p + n, total);
    }
    free(buf);
    return 0;
}

/* ------------------------------------------------------------- .bak/.tbk */
typedef struct {
    uint64_t first, count;
} iv;
static int iv_cmp(const void *a, const void *b)
{
    const iv *x = a, *y = b;
    return x->first < y->first ? -1 : x->first > y->first;
}
typedef struct {
    iv *v;
    size_t n, cap;
} ivl;
static void iv_add(ivl *l, uint64_t f, uint64_t c)
{
    if (!c) return;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 1024;
        l->v = tt_xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = (iv){f, c};
}
static int run_cb(uint64_t s, uint64_t c, void *ud)
{
    iv_add(ud, s, c);
    return 0;
}
typedef struct {
    tt_mfs *m;
    ivl *keep;
} scan;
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
    *is64 = tt_mfs_is64(m);
    *lsb = tt_mfs_lsb(m);
    ivl media = {0}, keep = {0};
    for (int i = 0; i < tt_mfs_nzones(m); i++) {
        int t;
        uint64_t f, s, fr;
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
        } else
            keep.v[k++] = keep.v[i];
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
    for (size_t i = 0; i < keep.n; i++)
        iv_add(&all, keep.v[i].first, keep.v[i].count);
    qsort(all.v, all.n, sizeof *all.v, iv_cmp);
    size_t j = 0;
    for (size_t i = 0; i < all.n; i++) {
        if (j && all.v[i].first <= all.v[j - 1].first + all.v[j - 1].count) {
            uint64_t end = all.v[i].first + all.v[i].count;
            if (end > all.v[j - 1].first + all.v[j - 1].count) all.v[j - 1].count = end - all.v[j - 1].first;
        } else
            all.v[j++] = all.v[i];
    }
    all.n = j;
    *out = all;
    free(media.v);
    free(keep.v);
    tt_mfs_close(m);
    return 0;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}
static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}
static uint32_t g32le(const uint8_t *p, int le)
{
    return le ? (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24)
              : (uint32_t)((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
}

typedef struct {
    z_stream z;
    tt_src *o;
    uint64_t pos;
    uint8_t *ob;
    int err;
} zsink;
static int zs_write(zsink *s, const void *data, size_t n, int flush)
{
    s->z.next_in = (Bytef *)data;
    s->z.avail_in = (uInt)n;
    do {
        s->z.next_out = s->ob;
        s->z.avail_out = CHUNK;
        int r = deflate(&s->z, flush);
        if (r == Z_STREAM_ERROR) return -1;
        size_t have = CHUNK - s->z.avail_out;
        if (have) {
            if (tt_write(s->o, s->pos, s->ob, have)) return -1;
            s->pos += have;
        }
    } while (s->z.avail_out == 0);
    return 0;
}

typedef struct {
    tt_disk *d;
    int nmfs;
    const tt_part *mfs[32];
    uint64_t mfs_start[32], mfs_sec[32];
} mfsmap;
static int mfs_read(const mfsmap *mm, uint64_t sec, void *buf, size_t nsec)
{
    uint8_t *b = buf;
    while (nsec) {
        int i;
        for (i = 0; i < mm->nmfs; i++)
            if (sec >= mm->mfs_start[i] && sec < mm->mfs_start[i] + mm->mfs_sec[i]) break;
        if (i == mm->nmfs) return -1;
        uint64_t rel = sec - mm->mfs_start[i], n = mm->mfs_sec[i] - rel;
        if (n > nsec) n = nsec;
        if (tt_part_read(mm->d, mm->mfs[i], rel, b, (size_t)n)) return -1;
        b += n * 512;
        sec += n;
        nsec -= (size_t)n;
    }
    return 0;
}

static int write_bak(tt_disk *d, tt_src *out, int swabbed, const tt_copy_opts *o, char *err, size_t el)
{
    /* partitions */
    const tt_part *raw[64];
    int nraw = 0;
    mfsmap mm = {d, 0, {0}, {0}, {0}};
    uint64_t cum = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        const char *k = tt_part_kind(p);
        if (!strcmp(k, "MFS")) {
            if (mm.nmfs < 32) {
                mm.mfs[mm.nmfs] = p;
                mm.mfs_start[mm.nmfs] = cum;
                mm.mfs_sec[mm.nmfs] = p->sectors & ~1023ULL;
                cum += mm.mfs_sec[mm.nmfs];
                mm.nmfs++;
            }
        } else if (!strcmp(k, "ext") || !strcmp(k, "boot")) {
            if (nraw < 64) raw[nraw++] = p;
        }
    }
    if (!mm.nmfs) {
        err_(err, el, "no MFS partitions to back up", NULL);
        return -1;
    }
    ivl blocks = {0};
    uint64_t total = 0;
    int is64 = 0, lsb = 0;
    if (mfs_blocks(d, &blocks, &total, &is64, &lsb)) {
        /* cannot parse MFS (second drive, damaged): keep the volumes whole */
        total = cum;
        blocks.n = 0;
        iv_add(&blocks, 0, cum);
    }
    uint64_t data_sectors = 1;
    for (int i = 0; i < nraw; i++)
        data_sectors += raw[i]->sectors;
    for (size_t i = 0; i < blocks.n; i++)
        data_sectors += blocks.v[i].count;
    uint64_t info_bytes = ((uint64_t)nraw + blocks.n + mm.nmfs) * 16;
    uint64_t info_sec = (info_bytes + 511) / 512;
    uint8_t hdr[512] = {0};
    memcpy(hdr, "KABT", 4);
    int level = o->level > 0 ? o->level : 6;
    uint32_t flags = BF_COMPRESSED | ((uint32_t)level << 12) | BF_BACKUPALL | (is64 ? BF_64 : 0) |
                     (lsb ? BF_MFSLSB : 0) | (swabbed ? 0 : BF_NOBSWAP) | (d->lsb ? BF_PARTLSB : 0);
    put32(hdr + 4, flags);
    put32(hdr + 8, (uint32_t)(data_sectors + info_sec));
    put32(hdr + 12, (uint32_t)nraw);
    put32(hdr + 16, (uint32_t)blocks.n);
    put32(hdr + 20, (uint32_t)mm.nmfs);
    if (tt_write(out, 0, hdr, 512)) {
        err_(err, el, "cannot write backup header", NULL);
        free(blocks.v);
        return -1;
    }
    zsink zs;
    memset(&zs, 0, sizeof zs);
    zs.o = out;
    zs.pos = 512;
    zs.ob = malloc(CHUNK);
    if (deflateInit(&zs.z, level) != Z_OK) {
        free(zs.ob);
        free(blocks.v);
        return -1;
    }
    uint8_t *info = calloc(1, (size_t)info_sec * 512);
    size_t p = 0;
    for (int i = 0; i < nraw; i++, p += 16) {
        put64(info + p, raw[i]->sectors);
        info[p + 8] = (uint8_t)raw[i]->num;
        info[p + 9] = 0;
    }
    for (size_t i = 0; i < blocks.n; i++, p += 16) {
        put64(info + p, blocks.v[i].first);
        put64(info + p + 8, blocks.v[i].count);
    }
    for (int i = 0; i < mm.nmfs; i++, p += 16) {
        put64(info + p, mm.mfs_sec[i]);
        info[p + 8] = (uint8_t)mm.mfs[i]->num;
        info[p + 9] = 0;
    }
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
            if (o->cancel && *o->cancel) {
                rc = -2;
                break;
            }
        }
    }
    for (size_t b = 0; b < blocks.n && !rc; b++) {
        for (uint64_t s = 0; s < blocks.v[b].count && !rc; s += CHUNK / 512) {
            uint64_t n = blocks.v[b].count - s < CHUNK / 512 ? blocks.v[b].count - s : CHUNK / 512;
            rc =
                mfs_read(&mm, blocks.v[b].first + s, buf, (size_t)n) || zs_write(&zs, buf, (size_t)n * 512, Z_NO_FLUSH);
            done += n * 512;
            if (o->progress) o->progress(o->ud, done, want);
            if (o->cancel && *o->cancel) {
                rc = -2;
                break;
            }
        }
    }
    if (!rc) rc = zs_write(&zs, "", 0, Z_FINISH);
    deflateEnd(&zs.z);
    free(buf);
    free(zs.ob);
    free(blocks.v);
    if (rc == -2)
        err_(err, el, "cancelled", NULL);
    else if (rc)
        err_(err, el, "backup failed while reading or writing", NULL);
    return rc ? -1 : 0;
}


/* ------------------------------------------------- mfstools v3 backup (TBK3) ----
 * Layout read by open_v3 in tt_bak.c: 512 byte head (the rest of the header block, the partition and MFS pair tables,
 * the zone table and the extra info strings follow in the stream), then the boot sector, the raw partitions, the volume
 * header, the transaction log and the (zeroed) unknown region, then every MFS inode as its 512 byte record (slot and
 * runs stripped) followed by its data. The stream after the first 512 bytes is one zlib stream when compressed. Checked
 * by reading it back and restoring it; not by mfsrestore. */
typedef struct {
    zsink z;
    int comp;
    tt_src *o;
    uint64_t pos;
} s3;
static int s3_write(s3 *s, const void *data, size_t n)
{
    if (s->comp) return zs_write(&s->z, data, n, Z_NO_FLUSH);
    if (tt_write(s->o, s->pos, data, n)) return -1;
    s->pos += n;
    return 0;
}
static uint32_t crc_inode(const uint8_t *r)
{
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    uint32_t c = 0;
    for (int i = 0; i < 512; i++)
        c = tab[(c ^ r[i]) & 0xff] ^ ((c >> 8) & 0x00FFFFFF);
    return c;
}
static void w32m(uint8_t *p, uint32_t v, int le)
{
    if (le)
        put32(p, v);
    else {
        p[0] = (uint8_t)(v >> 24);
        p[1] = (uint8_t)(v >> 16);
        p[2] = (uint8_t)(v >> 8);
        p[3] = (uint8_t)v;
    }
}
typedef struct {
    s3 *s;
    tt_mfs *m;
    int lsb, is64, rc;
    uint64_t done, want;
    const tt_copy_opts *o;
    uint8_t *buf;
    uint32_t count, cap, *ids;
    int pass;
} w3;
static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static int w3_inode(const tt_inode *in, void *ud)
{
    w3 *w = ud;
    if (w->rc) return 1;
    if (w->pass == 0) {
        if (w->count == w->cap) {
            w->cap = w->cap ? w->cap * 2 : 4096;
            w->ids = realloc(w->ids, w->cap * sizeof *w->ids);
            if (!w->ids) {
                w->rc = -1;
                return 1;
            }
        }
        w->ids[w->count++] = in->fsid;
        return 0;
    }
    uint8_t rec[512];
    memcpy(rec, in->raw, 512);
    int embedded = (in->flags & (0x40000000u | 0x2u)) != 0;
    uint64_t datasize = 0;
    if (!embedded) datasize = in->type == 2 ? (uint64_t)in->blockused * in->blocksize : in->size;
    w32m(rec + 16, 0xFFFFFFFFu, w->lsb);
    w32m(rec + 52, in->flags & ~0x80000000u, w->lsb);
    if (!embedded) {
        w32m(rec + 56, 0, w->lsb);
        memset(rec + 0x3c, 0, 512 - 0x3c);
    }
    w32m(rec + 48, 0xdeadf00du, w->lsb);
    w32m(rec + 48, crc_inode(rec), w->lsb);
    if (s3_write(w->s, rec, 512)) {
        w->rc = -1;
        return 1;
    }
    uint64_t have = embedded ? 0 : tt_inode_bytes(in), off = 0, padded = (datasize + 511) & ~511ULL;
    while (off < padded) {
        size_t n = padded - off < CHUNK ? (size_t)(padded - off) : CHUNK;
        memset(w->buf, 0, n);
        if (off < have && off < datasize) {
            size_t rn = n;
            if (off + rn > have) rn = (size_t)(have - off);
            if (off + rn > datasize) rn = (size_t)(datasize - off);
            if (tt_mfs_read(w->m, in, off, w->buf, rn) < 0) {
                w->rc = -1;
                return 1;
            }
        }
        if (s3_write(w->s, w->buf, n)) {
            w->rc = -1;
            return 1;
        }
        off += n;
        w->done += n;
        if (w->o->progress) w->o->progress(w->o->ud, w->done, w->want);
        if (w->o->cancel && *w->o->cancel) {
            w->rc = -2;
            return 1;
        }
    }
    return 0;
}

static int write_bak3(tt_disk *d, tt_src *out, int swabbed, const tt_copy_opts *o, char *err, size_t el)
{
    tt_mfs *m = tt_mfs_open(d, err, el);
    if (!m) {
        if (!err[0]) err_(err, el, "no MFS volume to back up", NULL);
        return -1;
    }
    int is64 = tt_mfs_is64(m), lsb = tt_mfs_lsb(m), rc = 0;
    if (tt_mfs_partial(m)) {
        err_(err, el, "the image lacks some MFS partitions of its volume set", NULL);
        tt_mfs_close(m);
        return -1;
    }
    const tt_part *raw[64];
    int nraw = 0;
    for (int i = 0; i < d->nparts; i++) {
        const char *k = tt_part_kind(&d->parts[i]);
        if ((!strcmp(k, "ext") || !strcmp(k, "boot")) && nraw < 64) raw[nraw++] = &d->parts[i];
    }
    int nmfs = tt_mfs_nvols(m), nz = tt_mfs_nzones(m);
    uint8_t vh[512];
    tt_mfs_header(m, vh);
    uint64_t lognsec, unknsec;
    if (is64) {
        unknsec = g32le(vh + 0xf8, lsb);
        lognsec = g32le(vh + 0xfc, lsb);
    } else {
        lognsec = g32le(vh + 0xb0, lsb);
        unknsec = g32le(vh + 0xbc, lsb);
    }
    /* extra info: partition names and types, which the restore puts back into the partition map */
    uint8_t *ex = calloc(1, 64 * 2 * 160);
    size_t exn = 0;
    uint32_t nextra = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        if (!p->sectors || p->num <= 0 || p->num >= 64) continue;
        for (int t = 0; t < 2; t++) {
            char key[24], val[48];
            snprintf(key, sizeof key, "%s%d", t ? "ptype" : "pname", p->num);
            snprintf(val, sizeof val, "%s", t ? p->type : p->name);
            size_t kl = strlen(key), vl = strlen(val);
            ex[exn] = (uint8_t)kl;
            ex[exn + 2] = (uint8_t)vl;
            ex[exn + 3] = (uint8_t)(vl >> 8);
            memcpy(ex + exn + 4, key, kl);
            exn += 4 + ((kl + 3) & ~3u);
            memcpy(ex + exn, val, vl);
            exn += (vl + 3) & ~3u;
            nextra++;
        }
    }
    w3 w = {0};
    w.m = m;
    w.lsb = lsb;
    w.is64 = is64;
    w.o = o;
    w.pass = 0;
    tt_mfs_foreach_inode(m, w3_inode, &w);
    if (w.rc) {
        err_(err, el, "out of memory", NULL);
        tt_mfs_close(m);
        return -1;
    }
    qsort(w.ids, w.count, sizeof *w.ids,
          cmp_u32); /* fsid order: the reader indexes by fsid, so a compressed backup is read front to back */
    uint32_t ninodes = w.count;
    uint64_t hsz = 64 + (uint64_t)(nraw + nmfs) * 16 + (uint64_t)nz * 24 + exn, hpad = (hsz + 511) & ~511ULL;
    uint8_t *H = calloc(1, (size_t)hpad);
    int level = o->level > 0 ? o->level : 6;
    uint32_t flags = (level ? 1u : 0u) | ((uint32_t)level << 12) | (lsb ? 2u : 0u) | (is64 ? 0x200u : 0u) |
                     (swabbed ? 0u : 0x80u) | (d->lsb ? 0x10000u : 0u);
    memcpy(H, "3KBT", 4);
    put32(H + 4, flags);
    H[8] = 64;
    H[10] = (uint8_t)nraw;
    H[12] = (uint8_t)nz;
    H[14] = (uint8_t)nmfs;
    put32(H + 16, ninodes);
    put32(H + 56, nextra);
    put32(H + 60, (uint32_t)exn);
    uint8_t *q = H + 64;
    uint64_t sectors = 1;
    for (int i = 0; i < nraw; i++, q += 16) {
        put64(q, raw[i]->sectors);
        q[8] = (uint8_t)raw[i]->num;
        sectors += raw[i]->sectors;
    }
    for (int i = 0; i < nmfs; i++, q += 16) {
        int pn;
        uint64_t st, sc;
        tt_mfs_vol_info(m, i, &pn, &st, &sc);
        put64(q, sc);
        q[8] = (uint8_t)pn;
    }
    for (int i = 0; i < nz; i++, q += 24) {
        uint32_t zl, zt, zst, zm;
        uint64_t zsz;
        if (tt_mfs_zone_table(m, i, &zl, &zt, &zst, &zm, &zsz)) {
            rc = -1;
            break;
        }
        put32(q, zl);
        put32(q + 4, zt);
        put32(q + 8, zst);
        put32(q + 12, zm);
        put32(q + 16, (uint32_t)zsz);
    }
    memcpy(q, ex, exn);
    free(ex);
    sectors += 1 + lognsec + unknsec;
    put64(H + 24, sectors);
    if (rc) {
        err_(err, el, "cannot read the MFS zone maps", NULL);
        free(H);
        tt_mfs_close(m);
        return -1;
    }
    /* the first 512 bytes of the file are raw; the rest is the (compressed) stream */
    s3 s;
    memset(&s, 0, sizeof s);
    s.o = out;
    s.pos = 512;
    s.comp = (flags & 1) != 0;
    if (tt_write(out, 0, H, 512)) {
        err_(err, el, "cannot write backup header", NULL);
        free(H);
        tt_mfs_close(m);
        return -1;
    }
    if (s.comp) {
        s.z.z.zalloc = NULL;
        s.z.o = out;
        s.z.pos = 512;
        s.z.ob = malloc(CHUNK);
        if (deflateInit(&s.z.z, level) != Z_OK) {
            free(s.z.ob);
            free(H);
            tt_mfs_close(m);
            return -1;
        }
    }
    uint8_t *buf = malloc(CHUNK);
    if (hpad > 512) rc = s3_write(&s, H + 512, (size_t)(hpad - 512));
    free(H);
    uint64_t total = 1;
    for (int i = 0; i < nraw; i++)
        total += raw[i]->sectors;
    w.buf = buf;
    w.s = &s;
    w.want = total * 512;
    if (!rc) rc = tt_read(d->src, 0, buf, 512) || s3_write(&s, buf, 512);
    for (int i = 0; i < nraw && !rc; i++) {
        for (uint64_t x = 0; x < raw[i]->sectors && !rc; x += CHUNK / 512) {
            uint64_t n = raw[i]->sectors - x < CHUNK / 512 ? raw[i]->sectors - x : CHUNK / 512;
            rc = tt_part_read(d, raw[i], x, buf, (size_t)n) || s3_write(&s, buf, (size_t)n * 512);
            w.done += n * 512;
            if (o->progress) o->progress(o->ud, w.done, w.want);
            if (o->cancel && *o->cancel) {
                rc = -2;
                break;
            }
        }
    }
    if (!rc) rc = s3_write(&s, vh, 512);
    for (uint64_t x = 0; x < lognsec && !rc;
         x += CHUNK / 512) { /* the log lives in volume sectors 1.. of the first partition */
        uint64_t n = lognsec - x < CHUNK / 512 ? lognsec - x : CHUNK / 512;
        rc = tt_mfs_vol_read(m, 1 + x, buf, (size_t)n) || s3_write(&s, buf, (size_t)n * 512);
    }
    memset(buf, 0, CHUNK);
    for (uint64_t x = 0; x < unknsec && !rc; x += CHUNK / 512) {
        uint64_t n = unknsec - x < CHUNK / 512 ? unknsec - x : CHUNK / 512;
        rc = s3_write(&s, buf, (size_t)n * 512);
    }
    w.want = w.done + 512ULL * 1024;
    w.pass = 1;
    for (uint32_t i = 0; i < w.count && !rc; i++) {
        tt_inode in;
        if (tt_mfs_inode(m, w.ids[i], &in)) {
            rc = -1;
            break;
        }
        w3_inode(&in, &w);
        rc = w.rc;
    }
    if (s.comp) {
        if (!rc) rc = zs_write(&s.z, "", 0, Z_FINISH);
        deflateEnd(&s.z.z);
        free(s.z.ob);
    }
    free(buf);
    free(w.ids);
    tt_mfs_close(m);
    if (rc == -2)
        err_(err, el, "cancelled", NULL);
    else if (rc)
        err_(err, el, "v3 backup failed while reading or writing", NULL);
    return rc ? -1 : 0;
}

/* ------------------------------------------------- MFS Live (WinMFS / DvrBARS "MFSLIVEV002") ----
 * Written to the layout read by open_live in tt_bak.c (worked out from 13 real backups): 0xC4 header, the boot sector,
 * the boot-set partitions (kernel, root, var of the active slot) and the MFS application partitions each as one zlib
 * stream, and the stream data of the recordings as {fsid, sectors, 0, 0, start} runs. Header word 0x70 is the highest
 * inode written, 0x74 the run count, 0x7c 1 + the partition sizes and 0x84 the file size in sectors (all from the
 * WinMFS disassembly). Not tested with WinMFS itself. */
typedef struct {
    uint32_t fsid;
    uint64_t sec, cnt;
} lrun; /* fsid field holds the inode number written to the run header */
typedef struct {
    lrun *v;
    size_t n, cap;
    uint32_t fsid;
    uint64_t left;
    int swab;
    uint64_t zf[64], zs[64];
    int nz;
    tt_mfs *m_;
} lscan;
static int lrun_cb(uint64_t sec, uint64_t cnt, void *ud)
{
    lscan *l = ud;
    int in = 0;
    for (int i = 0; i < l->nz; i++)
        if (sec >= l->zf[i] && sec + cnt <= l->zf[i] + l->zs[i]) in = 1;
    if (!in || !l->left) return 0;
    if (cnt > l->left) cnt = l->left; /* WinMFS stops at blocksize * blockused bytes of each stream */
    l->left -= cnt;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->v = tt_xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = (lrun){l->fsid, sec, cnt};
    return 0;
}
static int lino_cb(const tt_inode *in, void *ud)
{
    lscan *l = ud;
    /* only the small system streams (loopsets, demo and the like), never recordings. WinMFS (disassembled) skips a
     * stream when a value of its inode passes a per-drive limit, except on byte swapped drives (Series 1), where it
     * keeps everything. The field and limit are not known; fsid <= 3000 reproduces the kept set of the real Series 2
     * backups (kept fsids
     * <= 2417, skipped >= 3397), though not those of the 11.x TiVo HD ones. */
    if (in->type == 2 && (l->swab || in->fsid <= 3000) && in->blockused) {
        l->left = ((uint64_t)in->blocksize * in->blockused) >> 9;
        const uint8_t *r = in->raw;
        l->fsid = tt_mfs_lsb(l->m_) ? (uint32_t)(r[16] | r[17] << 8 | r[18] << 16 | (uint32_t)r[19] << 24)
                                    : (uint32_t)(r[19] | r[18] << 8 | r[17] << 16 | (uint32_t)r[16] << 24);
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
    for (int i = 0; i < d->nparts; i++)
        if (d->parts[i].num == n && d->parts[i].sectors) return &d->parts[i];
    return NULL;
}
static int live_deflate(tt_disk *d, const tt_part *p, tt_src *out, uint64_t *pos, int swab, int level,
                        const tt_copy_opts *o, uint64_t *done, uint64_t want, uint64_t *comp)
{
    zsink zs;
    memset(&zs, 0, sizeof zs);
    zs.o = out;
    zs.pos = *pos;
    zs.ob = malloc(CHUNK);
    if (deflateInit(&zs.z, level) != Z_OK) {
        free(zs.ob);
        return -1;
    }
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
    *comp = zs.pos - *pos;
    *pos = zs.pos;
    free(buf);
    free(zs.ob);
    return rc;
}
static int write_live(tt_disk *d, tt_src *out, int swab, const tt_copy_opts *o, char *err, size_t el)
{
    const tt_part *boot[3] = {0}, *app[16], *med[16];
    int napp = 0, nmed = 0;
    int slot = 2;
    int has2 = part_by_num(d, 2) && part_by_num(d, 3) && part_by_num(d, 4),
        has5 = part_by_num(d, 5) && part_by_num(d, 6) && part_by_num(d, 7);
    if (has5 && !has2)
        slot = 5;
    else if (has2 && has5)
        slot = ext_wtime(d, part_by_num(d, 6)) > ext_wtime(d, part_by_num(d, 3))
                   ? 5
                   : 2; /* the root written last is the active slot */
    for (int i = 0; i < 3; i++)
        boot[i] = part_by_num(d, slot + i);
    mfsmap mm = {d, 0, {0}, {0}, {0}};
    uint64_t cum = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        if (strcmp(tt_part_kind(p), "MFS") || !p->sectors) continue;
        if (mm.nmfs < 32) {
            mm.mfs[mm.nmfs] = p;
            mm.mfs_start[mm.nmfs] = cum;
            mm.mfs_sec[mm.nmfs] = p->sectors & ~1023ULL;
            cum += mm.mfs_sec[mm.nmfs];
            mm.nmfs++;
        }
        int ismed = strstr(p->name, "media") != NULL;
        if (!strstr(p->name, "media") && !strstr(p->name, "pplication")) ismed = (mm.nmfs % 2) == 0;
        if (ismed) {
            if (nmed < 16) med[nmed++] = p;
        } else if (napp < 16)
            app[napp++] = p;
    }
    if (!mm.nmfs || !boot[0] || !boot[1] || !boot[2]) {
        err_(err, el, "MFS Live backups need the kernel, root and var partitions and the MFS pair on the drive", NULL);
        return -1;
    }
    int n1 = 3, n2 = mm.nmfs;
    uint64_t t1 = 0xc4 + 512, t2 = t1 + 40ULL * n1, pos = t2 + 40ULL * n2, d1 = pos;
    int level = o->level > 0 ? o->level : 6;
    uint64_t want = 512, done = 0;
    for (int i = 0; i < n1; i++)
        want += boot[i]->sectors * 512;
    for (int i = 0; i < napp; i++)
        want += app[i]->sectors * 512;
    uint8_t *tab = calloc((size_t)(n1 + n2), 40);
    if (!tab) {
        err_(err, el, "out of memory", NULL);
        return -1;
    }
    uint8_t hdr[0xc4 + 512] = {0};
    int rc = 0;
    for (int i = 0; i < n1 && !rc; i++) {
        uint64_t c = 0;
        rc = live_deflate(d, boot[i], out, &pos, swab, level, o, &done, want, &c);
        put32(tab + 40 * i, (uint32_t)boot[i]->num);
        put32(tab + 40 * i + 12, 1);
        put64(tab + 40 * i + 24, boot[i]->sectors);
        put64(tab + 40 * i + 32, c);
    }
    uint64_t d2 = pos;
    for (int k = 0; k < n2 && !rc; k++) {
        const tt_part *p = mm.mfs[k];
        uint8_t *r = tab + 40 * (n1 + k);
        int ismed = 1;
        for (int j = 0; j < napp; j++)
            if (app[j] == p) ismed = 0;
        put32(r, (uint32_t)p->num);
        put32(r + 12, 1);
        put64(r + 24, p->sectors);
        if (ismed) {
            put64(r + 16, 0x40);
            continue;
        }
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
        l.m_ = m;
        l.swab = swab;
        if (m) {
            for (int i = 0; i < tt_mfs_nzones(m) && l.nz < 64; i++) {
                int t;
                uint64_t f, s2, fr;
                tt_mfs_zone_info(m, i, &t, &f, &s2, &fr);
                if (t == 2) {
                    l.zf[l.nz] = f;
                    l.zs[l.nz] = s2;
                    l.nz++;
                }
            }
            tt_mfs_foreach_inode(m, lino_cb, &l);
        }
        uint8_t *buf = malloc(CHUNK);
        for (size_t i = 0; i < l.n && !rc; i++) {
            for (uint64_t off = 0; off < l.v[i].cnt && !rc;) {
                uint64_t n = l.v[i].cnt - off > 0xff00 ? 0xff00 : l.v[i].cnt - off;
                uint8_t mh[24] = {0};
                put32(mh, l.v[i].fsid);
                put32(mh + 4, (uint32_t)n);
                put64(mh + 16, l.v[i].sec + off);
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
                off += n;
                nruns++;
            }
        }
        for (size_t i = 0; i < l.n; i++)
            if (l.v[i].fsid > maxino) maxino = l.v[i].fsid;
        free(buf);
        free(l.v);
        if (m) tt_mfs_close(m);
    }
    if (!rc) {
        memcpy(hdr, "MFSLIVEV002", 11);
        snprintf((char *)hdr + 0x20, 32, "not set in MFS");
        hdr[0x60] = swab ? 1 : 0;
        hdr[0x62] = 3;
        put32(hdr + 0x68, (uint32_t)n1);
        put32(hdr + 0x6c, (uint32_t)n2);
        put32(hdr + 0x74, nruns);
        put32(hdr + 0x78, napp && app[0]->sectors == 0x90000
                              ? 0x80000
                              : 0x40000); /* 0x80000 on every 11.x image, 0x40000 on all others seen */
        {
            uint64_t sum = 1; /* WinMFS: 1 + the sizes of every partition but the map and swap */
            for (int i = 0; i < d->nparts; i++) {
                int nn = d->parts[i].num;
                if ((nn >= 2 && nn <= 7) || nn == 9) sum += d->parts[i].sectors;
            }
            for (int k = 0; k < n2; k++)
                sum += mm.mfs[k]->sectors;
            put64(hdr + 0x7c, sum);
            put32(hdr + 0x70, maxino);    /* highest inode number written */
            put64(hdr + 0x84, pos / 512); /* file size in sectors */
        }
        put64(hdr + 0x8c, t1);
        put64(hdr + 0x94, t2);
        put64(hdr + 0x9c, media_at);
        put64(hdr + 0xa4, d1);
        put64(hdr + 0xac, d2);
        time_t now = time(NULL);
        struct tm *tmv = localtime(&now);
        if (tmv) {
            uint16_t st[8] = {(uint16_t)(tmv->tm_year + 1900), (uint16_t)(tmv->tm_mon + 1),
                              (uint16_t)tmv->tm_wday,          (uint16_t)tmv->tm_mday,
                              (uint16_t)tmv->tm_hour,          (uint16_t)tmv->tm_min,
                              (uint16_t)tmv->tm_sec,           0};
            for (int i = 0; i < 8; i++) {
                hdr[0xb4 + 2 * i] = (uint8_t)st[i];
                hdr[0xb5 + 2 * i] = (uint8_t)(st[i] >> 8);
            }
        }
        rc = tt_read(d->src, 0, hdr + 0xc4, 512);
        if (!rc && swab) swap_buf(hdr + 0xc4, 512);
        if (!rc) rc = tt_write(out, 0, hdr, sizeof hdr) || tt_write(out, t1, tab, (size_t)(n1 + n2) * 40);
    }
    free(tab);
    if (rc == -2)
        err_(err, el, "cancelled", NULL);
    else if (rc)
        err_(err, el, "MFS Live backup failed while reading or writing", NULL);
    return rc ? -1 : 0;
}

/* ---------------------------------------------------------------- driver */
/* A mounted volume on the target must not sit under the write: unmount the whole disk first (macOS, Linux; Windows
 * locks volumes itself). */
static int unmount_dev(const char *dst)
{
#if defined(__APPLE__) || defined(__linux__)
    for (const char *c = dst; *c; c++)
        if (!(isalnum((unsigned char)*c) || strchr("/._-", *c))) return -1; /* goes to a shell */
    char cmd[300];
#ifdef __APPLE__
    snprintf(cmd, sizeof cmd, "diskutil unmountDisk %s >/dev/null 2>&1", dst);
#else
    snprintf(cmd, sizeof cmd,
             "for m in $(awk '$1 ~ \"^%s\" {print $2}' /proc/mounts); do umount \"$m\" || exit 1; done", dst);
#endif
    return system(cmd) ? -1 : 0;
#else
    (void)dst;
    return 0;
#endif
}
/* UTF-8 names, like the files are created with */
static void remove_file(const char *path)
{
#ifdef _WIN32
    wchar_t w[1200];
    tt_u8to16(path, w, 1200);
    DeleteFileW(w);
#else
    remove(path);
#endif
}
static int move_over(const char *from, const char *to)
{
#ifdef _WIN32
    wchar_t a[1200], b[1200];
    tt_u8to16(from, a, 1200);
    tt_u8to16(to, b, 1200);
    return MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
#else
    return rename(from, to);
#endif
}
static int write_disk(tt_disk *d, int src_swabbed, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    tt_outfmt fmt = o->fmt;
    if (ends_with(dst, ".vhd"))
        fmt = TT_OUT_VHD;
    else if (fmt != TT_OUT_LIVE && fmt != TT_OUT_TBK3 && (ends_with(dst, ".tbk") || ends_with(dst, ".bak")))
        fmt = TT_OUT_TBK;
    int swab = o->swab_out < 0 ? src_swabbed : o->swab_out;
    uint64_t total = d->sectors * 512;
    if (fmt == TT_OUT_LIVE) {
        tt_src *out = tt_src_create(dst, -1);
        if (!out) {
            err_(err, el, "cannot create %s", dst);
            return -1;
        }
        int rc = write_live(d, out, swab, o, err, el);
        tt_close(out);
        return rc;
    }
    if (fmt == TT_OUT_TBK3) {
        tt_src *out = tt_src_create(dst, -1);
        if (!out) {
            err_(err, el, "cannot create %s", dst);
            return -1;
        }
        int rc = write_bak3(d, out, src_swabbed, o, err, el);
        tt_close(out);
        return rc;
    }
    if (fmt == TT_OUT_BAK || fmt == TT_OUT_TBK) {
        tt_src *out = tt_src_create(dst, -1);
        if (!out) {
            err_(err, el, "cannot create %s", dst);
            return -1;
        }
        int rc = write_bak(d, out, src_swabbed, o, err, el);
        tt_close(out);
        return rc;
    }
    tt_src *probe = tt_src_file(dst, 0);
    int is_dev = 0;
    if (probe) {
        is_dev = tt_is_drive_path(dst); /* a drive is never written sparsely */
        int sized = probe->size > 0;
        tt_close(probe);
        if (is_dev && !sized) {
            err_(err, el, "cannot tell how big %s is, so nothing was written", dst);
            return -1;
        }
    }
#ifdef _WIN32
    else if (tt_is_drive_path(dst)) { /* never fall through to creating it as a file */
        err_(err, el, "cannot open %s", dst);
        return -1;
    }
#endif
    if (is_dev && !o->force) {
        err_(err, el, "refusing to write to a raw device without --yes (%s)", dst);
        return -1;
    }
    if (o->truncate && fmt == TT_OUT_RAW) {
        uint64_t t = used_end(d, total, o);
        if (o->cancel && *o->cancel) {
            err_(err, el, "cancelled", NULL);
            return -1;
        }
        total = t;
    }
    tt_src *out;
    int sparse = 0;
    if (is_dev) {
        if (unmount_dev(dst)) {
            err_(err, el, "cannot unmount %s; unmount it first", dst);
            return -1;
        }
        out = tt_src_file(dst, 1);
        if (out && out->size >= 0 && (uint64_t)out->size < total) {
            err_(err, el, "target %s is smaller than the image", dst);
            tt_close(out);
            return -1;
        }
    } else {
        out = tt_src_create(dst, (int64_t)total + (fmt == TT_OUT_VHD ? 512 : 0));
        sparse = 1;
    }
    if (!out) {
        err_(err, el, "cannot open %s for writing", dst);
        return -1;
    }
    if (!is_dev) tt_src_nocache(out);
    int rc = write_raw(d, out, total, swab, sparse, o, err, el);
    if (!rc && fmt == TT_OUT_VHD) {
        uint8_t f[512];
        tt_vhd_footer(total, f);
        rc = tt_write(out, total, f, 512);
        if (rc) err_(err, el, "cannot write the VHD footer", NULL);
    }
    tt_close(out);
    if (rc && !is_dev) remove_file(dst); /* a cancelled or failed file is not left behind, however big it was made */
    return rc;
}

/* A file is written under another name and moved into place when it is whole, so an interrupted run never leaves
 * half a backup under the name asked for. Drives are written directly. */
static int write_out(tt_disk *d, int src_swabbed, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    if (tt_is_drive_path(dst)) return write_disk(d, src_swabbed, dst, o, err, el);
    tt_copy_opts named = *o; /* the format goes by the final name */
    if (ends_with(dst, ".vhd"))
        named.fmt = TT_OUT_VHD;
    else if (o->fmt != TT_OUT_LIVE && o->fmt != TT_OUT_TBK3 && (ends_with(dst, ".tbk") || ends_with(dst, ".bak")))
        named.fmt = TT_OUT_TBK;
    char part[1200];
    if (snprintf(part, sizeof part, "%s.partial", dst) >= (int)sizeof part) {
        err_(err, el, "the file name is too long", NULL);
        return -1;
    }
    if (write_disk(d, src_swabbed, part, &named, err, el)) {
        remove_file(part);
        return -1;
    }
    if (move_over(part, dst)) { /* whole, and maybe hours of work: keep it */
        err_(err, el, "the old file could not be replaced (is it open?); the finished one is %s", part);
        return -1;
    }
    return 0;
}

/* write_out, with swap and /var resized first when asked. A restore that writes a disk also makes the ones an MFS
 * Tools backup left out, as the TiVo needs both. */
static int write_sized(tt_disk *d, int src_swabbed, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    uint64_t swap = o->swap_mib, var = o->var_mib;
    int backup = ends_with(dst, ".tbk") || ends_with(dst, ".bak");
    if (tt_is_drive_path(dst) || ends_with(dst, ".vhd") ||
        (!backup && (o->fmt == TT_OUT_RAW || o->fmt == TT_OUT_VHD))) {
        tt_disk_default_sizes(d, &swap, &var);
        if (swap != o->swap_mib) fprintf(stderr, "Creating a %llu MiB swap partition\n", (unsigned long long)swap);
        if (var != o->var_mib) fprintf(stderr, "Creating a %llu MiB /var partition\n", (unsigned long long)var);
    }
    if (!swap && !var) return write_out(d, src_swabbed, dst, o, err, el);
    tt_disk *r = tt_disk_resized(d, swap, var, err, el);
    if (!r) return -1;
    int rc = write_out(r, src_swabbed, dst, o, err, el);
    tt_disk_close(r);
    return rc;
}

int tt_backup(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    if (o->swap_mib || o->var_mib) {
        err_(err, el, "--swap and --var apply to restore only", NULL);
        return -1;
    }
    tt_disk *d = tt_disk_open(src, 0, NULL, err, el);
    if (!d) return -1;
    int rc = write_out(d, d->swab, dst, o, err, el);
    tt_disk_close(d);
    return rc;
}

int tt_restore(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el)
{
    uint8_t m4[4] = {0};
    tt_src *peek = tt_src_file(src, 0);
    if (!peek) {
        err_(err, el, "cannot open %s", src);
        return -1;
    }
    int isbak =
        !tt_read(peek, 0, m4, 4) && (!memcmp(m4, "TBAK", 4) || !memcmp(m4, "KABT", 4) || !memcmp(m4, "TBK3", 4) ||
                                     !memcmp(m4, "3KBT", 4) || !memcmp(m4, "MFSL", 4));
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
        int rc = write_sized(bd, tt_bak_swapped(b), dst, o, err, el);
        tt_bak_close(b);
        return rc;
    }
    tt_disk *d = tt_disk_open(src, 0, NULL, err, el);
    if (!d) return -1;
    int rc = write_sized(d, d->swab, dst, o, err, el);
    tt_disk_close(d);
    return rc;
}

/* ------------------------------------------------------------------ editing a file inside an image or backup */
static int edit_in_disk(const char *path, const char *mfs_path, const void *data, size_t len, int create, char *err,
                        size_t el)
{
    tt_disk *d = tt_disk_open(path, 1, NULL, err, el);
    if (!d) return -1;
    /* a path on a Linux partition is written there; everything else is MFS */
    int rc = tt_ext_write(d, mfs_path, data, len, create, err, el);
    if (rc <= 0) {
        tt_disk_close(d);
        return rc;
    }
    tt_mfs *m = tt_mfs_open(d, err, el);
    rc = -1;
    if (m) {
        rc = create ? tt_mfs_create(m, mfs_path, data, len, err, el) : tt_mfs_replace(m, mfs_path, data, len, err, el);
        tt_mfs_close(m);
    }
    tt_disk_close(d);
    return rc;
}
/* old contents of an MFS file, or NULL */
static uint8_t *read_mfs(const char *path, const char *mfs_path, size_t *len)
{
    char e[256];
    tt_image *im = tt_image_open(path, NULL, e, sizeof e);
    if (!im) return NULL;
    tt_dirent st;
    uint8_t *b = NULL;
    if (!im->root->stat(im->root, mfs_path, &st) && !st.is_dir && st.size < (64u << 20)) {
        b = malloc(st.size ? (size_t)st.size : 1);
        uint64_t got = 0;
        while (b && got < st.size) {
            int64_t r = im->root->read(im->root, mfs_path, got, b + got, (size_t)(st.size - got));
            if (r <= 0) {
                free(b);
                b = NULL;
            } else
                got += (uint64_t)r;
        }
        *len = (size_t)st.size;
    }
    tt_image_close(im);
    return b;
}
static char g_undo[1200];
const char *tt_last_undo(void)
{
    return g_undo;
}
/* A plugged-in drive: unmount it, keep what is replaced, write, flush, then read the file back */
static int edit_drive(const char *path, const char *mfs_path, const void *data, size_t len, int create, char *err,
                      size_t el)
{
    size_t n = 0;
    char parent[1100];
    snprintf(parent, sizeof parent, "%s", mfs_path);
    char *slash = strrchr(parent, '/');
    if (slash) slash[slash == parent] = 0;
    tt_image *im = tt_image_open(path, NULL, err, el);
    if (!im) return -1;
    tt_dirent st;
    int missing = im->root->stat(im->root, create ? parent : mfs_path, &st);
    tt_image_close(im);
    if (missing) {
        snprintf(err, el, "%s is not on %s, so nothing was changed", create ? parent : mfs_path, path);
        return -1;
    }
    if (unmount_dev(path)) {
        snprintf(err, el, "cannot unmount %s; unmount it first", path);
        return -1;
    }
    if (!create) {
        uint8_t *old = read_mfs(path, mfs_path, &n);
        if (!old) {
            snprintf(err, el, "cannot read %s from %s, so nothing was changed", mfs_path, path);
            return -1;
        }
        int bad = tt_save_undo(mfs_path, old, n, g_undo, sizeof g_undo);
        free(old);
        if (bad) {
            snprintf(err, el, "cannot save an undo copy, so nothing was changed");
            g_undo[0] = 0;
            return -1;
        }
    }
    int rc = edit_in_disk(path, mfs_path, data, len, create, err, el);
    tt_fd fd = tt_fd_open(path, 1);
#ifndef _WIN32
    if (fd == TT_BADFD && tt_elevate_drives) fd = tt_elevated_fd(path);
#endif
    int unflushed = fd == TT_BADFD || tt_fd_sync(fd);
    if (fd != TT_BADFD) tt_fd_close(fd);
    if (rc) return rc;
    if (unflushed) {
        snprintf(err, el, "the drive did not confirm the write; check %s before using it", path);
        return -1;
    }
    uint8_t *now = read_mfs(path, mfs_path, &n);
    if (!now || n != len || memcmp(now, data, len)) {
        snprintf(err, el, "%s does not read back as written; check the drive before using it", mfs_path);
        rc = -1;
    }
    free(now);
    return rc;
}
/* whether a file is there, by the same UTF-8 path rules it would be created with */
static int exists(const char *path)
{
    tt_src *f = tt_src_file(path, 0);
    if (f) tt_close(f);
    return f != NULL;
}
static int edit_impl(const char *image, const char *mfs_path, const void *data, size_t len, int create,
                     const char *out_backup, char *done_path, size_t dn, char *err, size_t el)
{
    uint8_t h[16] = {0};
    g_undo[0] = 0;
    tt_src *peek = tt_src_file(image, 0);
    if (!peek) {
        snprintf(err, el, "cannot open %s", image);
        return -1;
    }
    if (tt_read(peek, 0, h, sizeof h)) memset(h, 0, sizeof h);
    tt_close(peek);
    if (tt_is_drive_path(image)) {
        if (done_path) snprintf(done_path, dn, "%s", image);
        return edit_drive(image, mfs_path, data, len, create, err, el);
    }
    if (!memcmp(h, "conectix", 8)) {
        snprintf(
            err, el,
            "dynamic VHDs cannot be edited in place (fixed VHDs and raw images can); restore it to a raw image first");
        return -1;
    }
    int live = !memcmp(h, "MFSLIVEV", 8), v1 = !memcmp(h, "TBAK", 4) || !memcmp(h, "KABT", 4),
        v3 = !memcmp(h, "TBK3", 4) || !memcmp(h, "3KBT", 4);
    if (v3) {
        snprintf(err, el, "TBK3 backups cannot be restored yet, so they cannot be edited");
        return -1;
    }
    if (!live && !v1) {
        if (done_path) snprintf(done_path, dn, "%s", image);
        return edit_in_disk(image, mfs_path, data, len, create, err, el);
    }
    /* A backup cannot be changed where it is. Restoring a whole drive for every write is slow, so it is done once:
     * <name>-edited.img is the working copy, and later writes change that file in place. With out_backup the result
     * is packed into a new backup instead. */
    char out[1100], tmp[1100], base[1000], *dot;
    if (out_backup) {
        snprintf(out, sizeof out, "%s", out_backup);
        snprintf(tmp, sizeof tmp, "%s.editing.img", out);
        if (exists(out)) { /* it could be the original, and a failed edit removes its output */
            snprintf(err, el, "%s already exists: give --out a new name", out);
            return -1;
        }
    } else {
        snprintf(base, sizeof base, "%s", image);
        dot = strrchr(base, '.');
        if (dot && !strpbrk(dot, "/\\")) *dot = 0;
        snprintf(out, sizeof out, "%s-edited.img", base);
        snprintf(tmp, sizeof tmp, "%s", out);
        if (exists(out)) { /* it holds earlier edits: never restore over them */
            snprintf(err, el, "%s already exists: open it to keep editing, or move it away to start over", out);
            return -1;
        }
    }
    tt_copy_opts o;
    memset(&o, 0, sizeof o);
    o.fmt = TT_OUT_RAW;
    o.swab_out = -1;
    o.level = 6;
    int rc = tt_restore(image, tmp, &o, err, el);
    if (!rc) rc = edit_in_disk(tmp, mfs_path, data, len, create, err, el);
    if (!rc && out_backup) {
        memset(&o, 0, sizeof o);
        o.swab_out = -1;
        o.level = 6;
        const char *oe = strrchr(out, '.');
        o.fmt = live ? TT_OUT_LIVE : (oe && !strcasecmp(oe, ".bak") ? TT_OUT_BAK : TT_OUT_TBK);
        rc = tt_backup(tmp, out, &o, err, el);
    }
    if (out_backup) remove_file(tmp);
    if (rc)
        remove_file(out);
    else if (done_path)
        snprintf(done_path, dn, "%s", out);
    return rc;
}

int tt_edit_file(const char *image, const char *mfs_path, const void *data, size_t len, const char *out_backup,
                 char *done_path, size_t dn, char *err, size_t el)
{
    return edit_impl(image, mfs_path, data, len, 0, out_backup, done_path, dn, err, el);
}
int tt_create_file(const char *image, const char *mfs_path, const void *data, size_t len, const char *out_backup,
                   char *done_path, size_t dn, char *err, size_t el)
{
    return edit_impl(image, mfs_path, data, len, 1, out_backup, done_path, dn, err, el);
}
