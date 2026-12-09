/* mfstools backups (.tbk/.bak): TBAK (v1) and TBK3 (v3), compressed or not, either byte order. */
#include "tt.h"
#include <ctype.h>
#include "tt_apm.h"
#include "tt_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BF_COMPRESSED 0x1
#define BF_MFSLSB 0x2
#define BF_STREAMTOT 0x40
#define BF_NOBSWAP 0x80
#define BF_64 0x200
#define BF_PARTLSB 0x10000
#define INODE_DATA 0x40000000u
#define INODE_DATA2 0x2u

typedef struct { uint64_t disk_off, len; tt_src *s; uint64_t soff; const uint8_t *mem; } extent;

/* a disk assembled from extents; gaps read as zero */
typedef struct { extent *e; int n, cap; uint64_t size; uint8_t *own_mem[4]; int nmem; } vdisk;
static int vd_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    vdisk *v = s->p;
    uint8_t *b = buf;
    memset(b, 0, n);
    for (int i = 0; i < v->n; i++) {
        extent *x = &v->e[i];
        if (x->disk_off + x->len <= off || x->disk_off >= off + n) continue;
        uint64_t lo = x->disk_off > off ? x->disk_off : off;
        uint64_t hi = x->disk_off + x->len < off + n ? x->disk_off + x->len : off + n;
        if (x->mem) memcpy(b + (lo - off), x->mem + (lo - x->disk_off), hi - lo);
        else if (tt_read(x->s, x->soff + (lo - x->disk_off), b + (lo - off), (size_t)(hi - lo))) return -1;
    }
    return 0;
}
static void vd_cl(tt_src *s)
{
    vdisk *v = s->p;
    for (int i = 0; i < v->nmem; i++) free(v->own_mem[i]);
    free(v->e); free(v);
}
static void vd_add(vdisk *v, uint64_t doff, uint64_t len, tt_src *s, uint64_t soff, const uint8_t *mem)
{
    if (!len) return;
    if (v->n == v->cap) { v->cap = v->cap ? v->cap * 2 : 64; v->e = realloc(v->e, v->cap * sizeof *v->e); }
    v->e[v->n++] = (extent){doff, len, s, soff, mem};
    if (doff + len > v->size) v->size = doff + len;
}

/* logical stream = 512 raw header bytes + decompressed rest */
typedef struct { tt_src *file; tt_src *tail; uint8_t head[512]; } lsrc;
static int l_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    lsrc *l = s->p;
    uint8_t *b = buf;
    if (off < 512) {
        size_t k = 512 - off < n ? (size_t)(512 - off) : n;
        memcpy(b, l->head + off, k);
        b += k; off += k; n -= k;
    }
    if (!n) return 0;
    return tt_read(l->tail, off - 512, b, n);
}
static void l_cl(tt_src *s) { lsrc *l = s->p; tt_close(l->tail); free(l); }

typedef struct { uint32_t fsid; uint64_t off; } vidx;

struct tt_bak {
    int ver, le, comp;
    uint32_t flags;
    tt_src *L;
    char info[1024];
    char path[1024];
    /* v1 */
    tt_disk *disk;
    /* v3 */
    vidx *idx; uint32_t nidx;
    int lsb, is64;
    tt_fs *fs; tt_mfs *mfs;
    tt_src **extra; int nextra;
};

static uint32_t R32(const uint8_t *p, int le) { return le ? (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0] : (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t R64(const uint8_t *p, int le) { uint64_t a = R32(p, le), b = R32(p + 4, le); return le ? b << 32 | a : a << 32 | b; }
static uint16_t R16(const uint8_t *p, int le) { return le ? p[1] << 8 | p[0] : p[0] << 8 | p[1]; }

typedef struct { uint64_t sectors; int partno, devno; } bpart;

static int plausible(const uint8_t *p, int le, int W)
{
    (void)le;
    int pn = p[W == 16 ? 8 : 4], dn = p[W == 16 ? 9 : 5];
    return pn >= 1 && pn <= 40 && dn <= 3 && p[W == 16 ? 10 : 6] == 0 && p[W == 16 ? 11 : 7] == 0;
}

static const char *part_name(int n, const char **type)
{
    static const char *names[] = {"", "Partition map", "Bootstrap 1", "Kernel 1", "Root 1", "Bootstrap 2", "Kernel 2", "Root 2", "Linux swap", "/var"};
    *type = "Ext2";
    if (n == 2 || n == 3 || n == 5 || n == 6) *type = "Image";
    if (n == 8) *type = "Swap";
    if (n >= 1 && n <= 9) return names[n];
    return "Extra";
}

/* ---------------------------------------------------------------- v1 ---- */
static int open_v1(tt_bak *b, const uint8_t *h, char *err, size_t el)
{
    int le = b->le;
    uint32_t nparts = R32(h + 12, le), nblocks = R32(h + 16, le), nmfs = R32(h + 20, le);
    if (nparts > 64 || nblocks > 1000000 || nmfs > 32) { snprintf(err, el, "implausible v1 backup header"); return -1; }
    int W = 0;
    uint8_t probe[16];
    for (int w = 8; w <= 16 && !W; w += 8) {
        int ok = 1;
        for (uint32_t i = 0; i < nparts && ok; i++) {
            if (tt_read(b->L, 512 + (uint64_t)i * w, probe, w) || !plausible(probe, le, w)) ok = 0;
        }
        if (ok && nparts) W = w;
    }
    if (!W) W = 16;
    uint64_t pos = 512;
    bpart *parts = calloc(nparts + 1, sizeof *parts);
    uint8_t tmp[16];
    for (uint32_t i = 0; i < nparts; i++, pos += W) {
        if (tt_read(b->L, pos, tmp, W)) { free(parts); snprintf(err, el, "truncated backup header"); return -1; }
        parts[i].sectors = W == 16 ? R64(tmp, le) : R32(tmp, le);
        parts[i].partno = tmp[W == 16 ? 8 : 4]; parts[i].devno = tmp[W == 16 ? 9 : 5];
    }
    uint64_t *bfirst = malloc((nblocks + 1) * sizeof *bfirst), *bcount = malloc((nblocks + 1) * sizeof *bcount);
    for (uint32_t i = 0; i < nblocks; i++, pos += W) {
        if (tt_read(b->L, pos, tmp, W)) { free(parts); free(bfirst); free(bcount); snprintf(err, el, "truncated backup block list"); return -1; }
        bfirst[i] = W == 16 ? R64(tmp, le) : R32(tmp, le);
        bcount[i] = W == 16 ? R64(tmp + 8, le) : R32(tmp + 4, le);
    }
    bpart mfs[32] = {0};
    for (uint32_t i = 0; i < nmfs; i++, pos += W) {
        if (tt_read(b->L, pos, tmp, W)) { free(parts); free(bfirst); free(bcount); snprintf(err, el, "truncated backup MFS list"); return -1; }
        mfs[i].sectors = W == 16 ? R64(tmp, le) : R32(tmp, le);
        mfs[i].partno = tmp[W == 16 ? 8 : 4]; mfs[i].devno = tmp[W == 16 ? 9 : 5];
    }
    pos = (pos + 511) & ~511ULL;
    uint64_t boot = pos; pos += 512;

    /* lay the disk out: boot sector, APM, then the partitions in order */
    int total_parts = 1 + (int)nparts + (int)nmfs; /* the map itself, raw partitions, MFS partitions */
    int mapsec = 63; /* the standard TiVo partition map is 63 sectors, so MFS pairs can keep numbers like 10 to 13 */
    if (total_parts > mapsec) mapsec = total_parts;
    uint64_t cur = 1 + (uint64_t)mapsec;
    cur = (cur + 63) & ~63ULL;
    vdisk *v = calloc(1, sizeof *v);
    tt_part *tp = calloc(total_parts, sizeof *tp);
    int k = 0;
    snprintf(tp[k].name, 40, "Apple"); snprintf(tp[k].type, 40, "Apple_partition_map");
    tp[k].num = 1; tp[k].start = 1; tp[k].sectors = mapsec; k++;
    vd_add(v, 0, 512, b->L, boot, NULL);
    for (uint32_t i = 0; i < nparts; i++) {
        const char *ty;
        const char *nm = part_name(parts[i].partno, &ty);
        tp[k].num = parts[i].partno + 0;
        snprintf(tp[k].name, 40, "%s", nm); snprintf(tp[k].type, 40, "%s", ty);
        tp[k].start = cur; tp[k].sectors = parts[i].sectors;
        vd_add(v, cur * 512, parts[i].sectors * 512, b->L, pos, NULL);
        pos += parts[i].sectors * 512;
        cur += parts[i].sectors; k++;
    }
    /* the partition numbers must be unique: MFS partitions follow the highest raw one */
    uint64_t mfs_off[33] = {0};
    uint64_t mfs_start[32];
    int nextnum = 10;
    for (uint32_t i = 0; i < nmfs; i++) {
        tp[k].num = mfs[i].partno > 0 ? mfs[i].partno : nextnum++;
        snprintf(tp[k].name, 40, "MFS %s region", (i & 1) ? "media" : "application");
        snprintf(tp[k].type, 40, "MFS");
        uint64_t sz = (mfs[i].sectors + 1023) & ~1023ULL;
        tp[k].start = cur; tp[k].sectors = sz;
        mfs_start[i] = cur;
        mfs_off[i + 1] = mfs_off[i] + (sz & ~1023ULL);
        cur += sz; k++;
    }
    /* MFS blocks: backup sector (relative to the MFS volume set) -> disk */
    for (uint32_t i = 0; i < nblocks; i++) {
        uint64_t first = bfirst[i], cnt = bcount[i];
        uint64_t src = pos;
        while (cnt) {
            uint32_t j;
            for (j = 0; j < nmfs; j++) if (first >= mfs_off[j] && first < mfs_off[j + 1]) break;
            if (j == nmfs) break;
            uint64_t n = mfs_off[j + 1] - first;
            if (n > cnt) n = cnt;
            vd_add(v, (mfs_start[j] + (first - mfs_off[j])) * 512, n * 512, b->L, src, NULL);
            src += n * 512; first += n; cnt -= n;
        }
        pos += bcount[i] * 512;
    }
    /* synthesize the partition map */
    uint8_t *apm = calloc(mapsec, 512);
    {   /* one slot per partition number: gaps (5 to 9 on a TiVo) become empty Apple_Free entries */
        int maxn = 0;
        for (int i = 0; i < k; i++) if (tp[i].num > maxn) maxn = tp[i].num;
        tt_part *pad = calloc((size_t)maxn + 1, sizeof *pad);
        for (int n = 1; n <= maxn; n++) {
            tt_part *e = &pad[n - 1];
            snprintf(e->name, 40, "Unused"); snprintf(e->type, 40, "Apple_Free");
            e->num = n; e->start = cur; e->sectors = 0;
            for (int i = 0; i < k; i++) if (tp[i].num == n) *e = tp[i];
        }
        tt_apm_build(pad, maxn, (b->flags & BF_PARTLSB) != 0, apm);
        free(pad);
    }
    v->own_mem[v->nmem++] = apm;
    vd_add(v, 512, (uint64_t)mapsec * 512, NULL, 0, apm);

    tt_src *s = calloc(1, sizeof *s);
    s->p = v; s->rd = vd_rd; s->cl = vd_cl; s->size = (int64_t)(cur * 512);
    snprintf(s->desc, sizeof s->desc, "backup(%s)", b->path);
    tt_disk *d = calloc(1, sizeof *d);
    d->src = s; d->lsb = (b->flags & BF_PARTLSB) != 0; d->parts = tp; d->nparts = k; d->sectors = cur;
    d->swab = !(b->flags & BF_NOBSWAP);
    snprintf(d->fmt, sizeof d->fmt, "tbk-v1");
    b->disk = d;
    free(parts); free(bfirst); free(bcount);
    snprintf(b->info, sizeof b->info, "mfstools v1 backup, %s%s, %u raw partitions, %u MFS partitions, %u MFS blocks%s",
             b->comp ? "zlib compressed" : "uncompressed", b->le ? ", little-endian header" : "",
             nparts, nmfs, nblocks, (b->flags & BF_NOBSWAP) ? "" : ", source was byte swapped");
    return 0;
}


/* ------------------------------------------------- MFS Live (WinMFS / DvrBARS) ----
 * "MFSLIVEV002" backups, laid out as found by reading WinMFS's backup and restore code:
 *   0xC4 header (little endian), the 512-byte boot sector, two tables of 40-byte partition records
 *   (non-MFS partitions, then the MFS pair), each partition as one zlib stream, then the media runs:
 *   0x18-byte {fsid, sectors, -, -, start sector (u64)} followed by that many raw sectors.
 * Data is stored as it sits on the drive, so a byte-swapped Series 1 drive stays swapped. */
static uint32_t L32(const uint8_t *p) { return R32(p, 1); }
static uint64_t L64(const uint8_t *p) { return R64(p, 1); }

static void keep_src(tt_bak *b, tt_src *s)
{
    b->extra = realloc(b->extra, (size_t)(b->nextra + 1) * sizeof *b->extra);
    b->extra[b->nextra++] = s;
}

typedef struct { int idx; uint64_t sectors, comp; int is_media; } lrec;

static int open_live(tt_bak *b, tt_src *f, const uint8_t *h, char *err, size_t el)
{
    uint32_t n1 = L32(h + 0x68), n2 = L32(h + 0x6c), nmedia = L32(h + 0x74);
    uint64_t t1 = L64(h + 0x8c), t2 = L64(h + 0x94), media_at = L64(h + 0x9c), d1 = L64(h + 0xa4), d2 = L64(h + 0xac);
    int swab = (h[0x60] | h[0x61] << 8) != 0;
    if (n1 > 32 || n2 > 32 || t1 < 0xc4 || t2 < 0xc4 || d1 < 0xc4) { snprintf(err, el, "implausible MFS Live header"); return -1; }
    lrec r1[32], r2[32];
    uint8_t rec[40];
    for (uint32_t i = 0; i < n1 + n2; i++) {
        uint64_t at = i < n1 ? t1 + 40ULL * i : t2 + 40ULL * (i - n1);
        if (tt_read(f, at, rec, 40)) { snprintf(err, el, "truncated MFS Live partition table"); return -1; }
        lrec *r = i < n1 ? &r1[i] : &r2[i - n1];
        r->idx = (int)L32(rec); r->sectors = L64(rec + 24); r->comp = L64(rec + 32);
        r->is_media = r->comp == 0;
    }
    int total = 1 + (int)n1 + (int)n2;
    int maxnum = 1;
    for (uint32_t i = 0; i < n1; i++) if (r1[i].idx > maxnum) maxnum = r1[i].idx;
    for (uint32_t i = 0; i < n2; i++) if (r2[i].idx > maxnum) maxnum = r2[i].idx;
    int slots = maxnum; /* the map has one slot per partition number, gaps are empty entries */
    tt_part *tp = calloc((size_t)slots + 1, sizeof *tp);
    vdisk *v = calloc(1, sizeof *v);
    uint64_t cur = (uint64_t)slots + 1;
    cur = (cur + 63) & ~63ULL;
    uint64_t starts[64] = {0};
    for (int k = 0; k < slots; k++) {
        int num = k + 1;
        tp[k].num = num;
        snprintf(tp[k].name, 40, "Unused"); snprintf(tp[k].type, 40, "Apple_Free");
        if (num == 1) { snprintf(tp[k].name, 40, "Apple"); snprintf(tp[k].type, 40, "Apple_partition_map"); tp[k].start = 1; tp[k].sectors = 63; continue; }
        const lrec *r = NULL; int pair = -1;
        for (uint32_t i = 0; i < n1; i++) if (r1[i].idx == num) { r = &r1[i]; pair = 0; }
        for (uint32_t i = 0; i < n2; i++) if (r2[i].idx == num) { r = &r2[i]; pair = 1; }
        if (!r) { tp[k].start = cur; tp[k].sectors = 0; continue; }
        const char *ty;
        const char *nm = part_name(num, &ty);
        uint64_t sz = r->sectors;
        if (pair == 1) { snprintf(tp[k].name, 40, "MFS %s region", r->is_media ? "media" : "application"); snprintf(tp[k].type, 40, "MFS"); }
        else { snprintf(tp[k].name, 40, "%s", nm); snprintf(tp[k].type, 40, "%s", ty); }
        tp[k].start = cur; tp[k].sectors = sz;
        starts[num] = cur;
        cur += sz;
    }
    vd_add(v, 0, 512, f, 0xc4, NULL);
    /* compressed partitions, in file order */
    uint64_t pos = d1;
    for (uint32_t i = 0; i < n1; i++) {
        if (!r1[i].comp) continue;
        tt_src *s = r1[i].comp == r1[i].sectors * 512 ? tt_src_slice(f, pos, r1[i].comp, 0) : tt_src_inflate(tt_src_slice(f, 0, (uint64_t)f->size, 0), pos, pos + r1[i].comp, 0, (int64_t)(r1[i].sectors * 512));
        if (!s) { snprintf(err, el, "cannot read partition %d", r1[i].idx); return -1; }
        keep_src(b, s);
        vd_add(v, starts[r1[i].idx] * 512, r1[i].sectors * 512, s, 0, NULL);
        pos += r1[i].comp;
    }
    pos = d2;
    uint64_t mfs_off[33] = {0}, mfs_start[32] = {0};
    int nm = 0;
    for (uint32_t i = 0; i < n2; i++) {
        mfs_start[nm] = starts[r2[i].idx];
        mfs_off[nm + 1] = mfs_off[nm] + (r2[i].sectors & ~1023ULL);
        nm++;
        if (!r2[i].comp) continue;
        tt_src *s = r2[i].comp == r2[i].sectors * 512 ? tt_src_slice(f, pos, r2[i].comp, 0) : tt_src_inflate(tt_src_slice(f, 0, (uint64_t)f->size, 0), pos, pos + r2[i].comp, 0, (int64_t)(r2[i].sectors * 512));
        if (!s) { snprintf(err, el, "cannot read MFS partition %d", r2[i].idx); return -1; }
        keep_src(b, s);
        vd_add(v, starts[r2[i].idx] * 512, r2[i].sectors * 512, s, 0, NULL);
        pos += r2[i].comp;
    }
    /* media runs: raw sectors at volume addresses */
    uint64_t at = media_at;
    uint8_t mh[24];
    uint32_t seen = 0;
    int64_t fsz = f->size;
    while (seen < nmedia && at + 24 <= (uint64_t)fsz && !tt_read(f, at, mh, 24)) {
        uint32_t cnt = L32(mh + 4);
        uint64_t first = L64(mh + 16), src = at + 24;
        uint64_t left = cnt;
        while (left) {
            int j;
            for (j = nm - 1; j > 0 && first < mfs_off[j]; j--) ;
            if (first >= mfs_off[nm]) break;
            uint64_t span = mfs_off[j + 1] - first;
            uint64_t n = left < span ? left : span;
            if (first < mfs_off[j] || n == 0) break;
            vd_add(v, (mfs_start[j] + (first - mfs_off[j])) * 512, n * 512, f, src, NULL);
            src += n * 512; first += n; left -= n;
        }
        at += 24 + (uint64_t)cnt * 512;
        seen++;
    }
    uint8_t *apm = calloc((size_t)slots, 512);
    tt_apm_build(tp, slots, 0, apm);
    if (swab) for (size_t i = 0; i + 1 < (size_t)slots * 512; i += 2) { uint8_t t = apm[i]; apm[i] = apm[i + 1]; apm[i + 1] = t; } /* the whole disk is swapped back below */
    v->own_mem[v->nmem++] = apm;
    vd_add(v, 512, (uint64_t)slots * 512, NULL, 0, apm);
    (void)total;

    tt_src *ds = calloc(1, sizeof *ds);
    ds->p = v; ds->rd = vd_rd; ds->cl = vd_cl; ds->size = (int64_t)(cur * 512);
    snprintf(ds->desc, sizeof ds->desc, "backup(%s)", b->path);
    tt_disk *d = calloc(1, sizeof *d);
    d->src = swab ? tt_src_swab(ds) : ds; d->parts = tp; d->nparts = slots; d->sectors = cur;
    d->swab = swab;
    if (!swab) b->flags |= BF_NOBSWAP; /* tt_bak_swapped() reads this */
    snprintf(d->fmt, sizeof d->fmt, "mfslive");
    b->disk = d;
    char model[33] = "", soft[33] = "";
    memcpy(model, h + 0x20, 32); memcpy(soft, h + 0x40, 32);
    snprintf(b->info, sizeof b->info, "MFS Live backup (%.11s), model %s, software %s, %u partitions, %u media runs%s",
             (const char *)h, model[0] ? model : "unknown", soft[0] ? soft : "unknown", n1 + n2, nmedia, swab ? ", byte swapped (Series 1)" : "");
    return 0;
}

/* ---------------------------------------------------------------- v3 ---- */
static int cmp_idx(const void *a, const void *b)
{
    const vidx *x = a, *y = b;
    return x->fsid < y->fsid ? -1 : x->fsid > y->fsid;
}

static int v3_inode(void *ctx, uint32_t fsid, tt_inode *out)
{
    tt_bak *b = ctx;
    vidx key = {fsid, 0};
    vidx *r = bsearch(&key, b->idx, b->nidx, sizeof *b->idx, cmp_idx);
    if (!r) return -1;
    uint8_t raw[512];
    if (tt_read(b->L, r->off, raw, 512)) return -1;
    tt_inode_parse(raw, b->lsb, b->is64, out);
    out->aux = r->off + 512;
    return 0;
}
static int64_t v3_read(void *ctx, const tt_inode *in, uint64_t off, void *buf, size_t n)
{
    tt_bak *b = ctx;
    uint64_t total = tt_inode_bytes(in);
    if (in->flags & (INODE_DATA | INODE_DATA2)) {
        size_t sz = in->size > 512 - 0x3c ? 512 - 0x3c : in->size;
        if (off >= sz) return 0;
        if (off + n > sz) n = sz - (size_t)off;
        memcpy(buf, in->raw + 0x3c + off, n);
        return (int64_t)n;
    }
    if (off >= total) return 0;
    if (off + n > total) n = (size_t)(total - off);
    if (tt_read(b->L, in->aux + off, buf, n)) return -1;
    return (int64_t)n;
}
static int v3_foreach(void *ctx, int (*cb)(const tt_inode *, void *), void *ud)
{
    tt_bak *b = ctx;
    tt_inode in;
    for (uint32_t i = 0; i < b->nidx; i++) {
        if (v3_inode(b, b->idx[i].fsid, &in)) continue;
        if (cb(&in, ud)) break;
    }
    return 0;
}
static const tt_mfs_hooks v3_hooks_tpl = {v3_inode, v3_read, v3_foreach, 0, 0};
static tt_mfs_hooks v3_hooks;

static int open_v3(tt_bak *b, const uint8_t *h, char *err, size_t el)
{
    int le = b->le;
    uint32_t hs = R16(h + 8, le);
    uint32_t nparts = R16(h + 10, le), nzones = R16(h + 12, le), nmfs = R16(h + 14, le);
    uint32_t ninodes = R32(h + 16, le);
    uint64_t nsectors = R64(h + 24, le);
    uint32_t nextra = 0, extrasize = 0;
    (void)nsectors;
    if (hs >= 64) { nextra = R32(h + 56, le); extrasize = R32(h + 60, le); }
    if (hs < 56 || hs > 64) { snprintf(err, el, "unsupported v3 header size %u", hs); return -1; }
    if (nparts > 64 || nmfs > 64 || nzones > 256 || extrasize > (1u << 20) || ninodes > 20000000u) { snprintf(err, el, "implausible v3 header"); return -1; }
    b->lsb = (b->flags & BF_MFSLSB) != 0; b->is64 = (b->flags & BF_64) != 0;
    uint64_t pos = (hs + 7) & ~7ULL;
    bpart parts[64];
    uint8_t tmp[24];
    /* partition and MFS pair entries are 16 bytes (u64 sectors, partno, devno) in current mfstools and 8 bytes (u32 sectors,
     * partno, devno) in the older v3 writer. The extra info block starts with {key length, value length, key} so check
     * which entry size lands on something that looks like it. */
    unsigned esz = 16;
    if (nextra && extrasize >= 8) {
        for (unsigned t = 0; t < 2; t++) {
            unsigned sz = t ? 8 : 16;
            uint64_t at = pos + (uint64_t)(nparts + nmfs) * sz + (uint64_t)nzones * 24;
            uint8_t *e = malloc(extrasize); int ok = 0;
            if (e && !tt_read(b->L, at, e, extrasize)) {   /* walk all entries: they must tile the block and have sane keys */
                size_t o = 0; ok = 1;
                for (uint32_t k = 0; k < nextra && ok; k++) {
                    if (o + 4 > extrasize) { ok = 0; break; }
                    unsigned tl = e[o], dl = R16(e + o + 2, le);
                    if (!tl || tl > 63 || e[o + 1]) { ok = 0; break; }
                    for (unsigned q = 0; q < tl && o + 4 + q < extrasize; q++) if (!isalnum(e[o + 4 + q]) && e[o + 4 + q] != '_') { ok = 0; break; }
                    o += 4 + ((tl + 3) & ~3u) + ((dl + 3) & ~3u);
                }
                if (ok && (o > extrasize || extrasize - o > 8)) ok = 0;
            }
            free(e);
            if (ok) { esz = sz; break; }
        }
    }
    for (uint32_t i = 0; i < nparts; i++, pos += esz) {
        if (tt_read(b->L, pos, tmp, esz)) { snprintf(err, el, "truncated header"); return -1; }
        if (esz == 16) { parts[i].sectors = R64(tmp, le); parts[i].partno = tmp[8]; parts[i].devno = tmp[9]; }
        else { parts[i].sectors = R32(tmp, le); parts[i].partno = tmp[4]; parts[i].devno = tmp[5]; }
    }
    pos += (uint64_t)nmfs * esz + (uint64_t)nzones * 24 + extrasize;
    /* extra info: strings like the model and release */
    char extra[512] = {0};
    if (nextra && extrasize) {
        uint8_t *x = malloc(extrasize);
        if (x && !tt_read(b->L, pos - extrasize, x, extrasize)) {
            size_t o = 0, w = 0;
            for (uint32_t i = 0; i < nextra && o + 4 <= extrasize; i++) {
                unsigned tl = x[o], dl = R16(x + o + 2, le);
                o += 4;
                char key[64] = {0}, val[160] = {0};
                memcpy(key, x + o, tl < 63 ? tl : 63);
                o += (tl + 3) & ~3u;
                memcpy(val, x + o, dl < 159 ? dl : 159);
                o += (dl + 3) & ~3u;
                w += snprintf(extra + w, sizeof extra - w, "%s%s=%s", w ? ", " : "", key, val);
                if (w >= sizeof extra - 1) break;
            }
        }
        free(x);
    }
    pos = (pos + 511) & ~511ULL;
    pos += 512; /* boot sector */
    for (uint32_t i = 0; i < nparts; i++) pos += parts[i].sectors * 512;
    /* volume header, then the transaction log and the unknown region it describes */
    uint8_t vh[512];
    if (tt_read(b->L, pos, vh, 512)) { snprintf(err, el, "truncated at the volume header"); return -1; }
    uint64_t lognsec, unknsec;
    if (b->is64) { unknsec = R32(vh + 0xf8, b->lsb); lognsec = R32(vh + 0xfc, b->lsb); }
    else { lognsec = R32(vh + 0xb0, b->lsb); unknsec = R32(vh + 0xbc, b->lsb); }
    {   /* the log and unknown region are absent from older v3 backups: if the sector after the log is not an inode record but the
         * one right after the volume header is, use that */
        uint8_t t1[512], t2[512]; tt_inode i1, i2; int ok1 = 0, ok2 = 0;
        if (!tt_read(b->L, pos + 512 + (lognsec + unknsec) * 512, t1, 512)) { tt_inode_parse(t1, b->lsb, b->is64, &i1); ok1 = i1.fsid && i1.fsid < 100000 && (i1.type == 1 || i1.type == 2 || i1.type == 4 || i1.type == 8); }
        if (!tt_read(b->L, pos + 512, t2, 512)) { tt_inode_parse(t2, b->lsb, b->is64, &i2); ok2 = i2.fsid && i2.fsid < 100000 && (i2.type == 1 || i2.type == 2 || i2.type == 4 || i2.type == 8); }
        if (!ok1 && ok2) lognsec = unknsec = 0;
    }
    pos += 512 + lognsec * 512 + unknsec * 512;
    /* walk the inode records */
    b->idx = malloc((size_t)(ninodes ? ninodes : 1) * sizeof *b->idx);
    b->nidx = 0;
    uint8_t raw[512];
    for (uint32_t i = 0; i < ninodes; i++) {
        if (tt_read(b->L, pos, raw, 512)) break; /* truncated backup: keep what we have */
        tt_inode in;
        tt_inode_parse(raw, b->lsb, b->is64, &in);
        uint64_t datasize = 0;
        if (!(in.flags & (INODE_DATA | INODE_DATA2))) {
            if (in.type == 2) datasize = (uint64_t)((b->flags & BF_STREAMTOT) ? in.size : in.blockused) * in.blocksize;
            else datasize = in.size;
        }
        b->idx[b->nidx].fsid = in.fsid; b->idx[b->nidx].off = pos; b->nidx++;
        pos += 512 + ((datasize + 511) / 512) * 512;
    }
    qsort(b->idx, b->nidx, sizeof *b->idx, cmp_idx);
    v3_hooks = v3_hooks_tpl; v3_hooks.lsb = b->lsb; v3_hooks.is64 = b->is64;
    b->mfs = tt_mfs_open_hooks(&v3_hooks, b);
    b->fs = tt_mfs_fs(b->mfs, 0);
    snprintf(b->info, sizeof b->info, "mfstools v3 backup, %s, %u inodes (%u indexed), %u raw partitions%s%s%s",
             b->comp ? "zlib compressed" : "uncompressed", ninodes, b->nidx, nparts,
             b->is64 ? ", 64-bit MFS" : "", b->lsb ? ", little-endian MFS" : "", extra[0] ? "; " : "");
    size_t l = strlen(b->info);
    snprintf(b->info + l, sizeof b->info - l, "%s", extra);
    return 0;
}

tt_bak *tt_bak_open(const char *path, const char *cache, char *err, size_t el)
{
    (void)cache;
    tt_src *f = tt_src_file(path, 0);
    if (!f) { snprintf(err, el, "cannot open %s", path); return NULL; }
    uint8_t h[512];
    if (f->size < 512 || tt_read(f, 0, h, 512)) { snprintf(err, el, "too small"); tt_close(f); return NULL; }
    int ver = 0, le = 0;
    if (!memcmp(h, "MFSLIVEV00", 10)) {
        tt_bak *b = calloc(1, sizeof *b);
        b->ver = 2;
        snprintf(b->path, sizeof b->path, "%s", path);
        b->L = f;
        if (open_live(b, f, h, err, el)) { tt_bak_close(b); return NULL; }
        return b;
    }
    if (!memcmp(h, "TBAK", 4)) { ver = 1; le = 0; }
    else if (!memcmp(h, "KABT", 4)) { ver = 1; le = 1; }
    else if (!memcmp(h, "TBK3", 4)) { ver = 3; le = 0; }
    else if (!memcmp(h, "3KBT", 4)) { ver = 3; le = 1; }
    else { snprintf(err, el, "not an mfstools backup"); tt_close(f); return NULL; }
    tt_bak *b = calloc(1, sizeof *b);
    b->ver = ver; b->le = le;
    snprintf(b->path, sizeof b->path, "%s", path);
    b->flags = R32(h + 4, le);
    b->comp = (b->flags & BF_COMPRESSED) != 0;
    lsrc *l = calloc(1, sizeof *l);
    memcpy(l->head, h, 512);
    l->file = f;
    if (b->comp) {
        l->tail = tt_src_inflate(f, 512, (uint64_t)f->size, 0, -1);
        if (!l->tail) { snprintf(err, el, "cannot start decompression"); free(l); free(b); tt_close(f); return NULL; }
    } else l->tail = tt_src_slice(f, 512, (uint64_t)f->size - 512, 1);
    tt_src *s = calloc(1, sizeof *s);
    s->p = l; s->rd = l_rd; s->cl = l_cl; s->size = -1;
    snprintf(s->desc, sizeof s->desc, "backup stream");
    b->L = s;
    int rc = ver == 1 ? open_v1(b, h, err, el) : open_v3(b, h, err, el);
    if (rc) { tt_bak_close(b); return NULL; }
    return b;
}

void tt_bak_close(tt_bak *b)
{
    if (!b) return;
    if (b->fs) { free(b->fs); }
    tt_mfs_close(b->mfs);
    if (b->disk) { b->disk->src->cl(b->disk->src); free(b->disk->src); free(b->disk->parts); free(b->disk); }
    free(b->idx);
    for (int i = 0; i < b->nextra; i++) tt_close(b->extra[i]);
    free(b->extra);
    tt_close(b->L);
    free(b);
}
int tt_bak_version(tt_bak *b) { return b->ver; }
void tt_bak_info(tt_bak *b, char *o, size_t n) { snprintf(o, n, "%s", b->info); }
tt_disk *tt_bak_disk(tt_bak *b) { return b->disk; }
tt_fs *tt_bak_mfs_fs(tt_bak *b) { return b->fs; }
int tt_bak_swapped(tt_bak *b) { return !(b->flags & BF_NOBSWAP); }

int tt_bak_extract_raw(tt_bak *b, const char *out, void (*prog)(void *, uint64_t, uint64_t), void *ud, char *err, size_t el)
{
    if (!b->disk) { snprintf(err, el, "v3 backups hold MFS inodes, not a disk layout; extract files instead"); return -1; }
    tt_src *o = tt_src_create(out, (int64_t)b->disk->sectors * 512);
    if (!o) { snprintf(err, el, "cannot create %s", out); return -1; }
    uint8_t *buf = malloc(1 << 20);
    uint64_t total = b->disk->sectors * 512;
    for (uint64_t p = 0; p < total; p += 1 << 20) {
        size_t n = total - p < (1 << 20) ? (size_t)(total - p) : (1 << 20);
        if (tt_read(b->disk->src, p, buf, n) || tt_write(o, p, buf, n)) { snprintf(err, el, "read/write failed at %llu", (unsigned long long)p); free(buf); tt_close(o); return -1; }
        if (prog) prog(ud, p + n, total);
    }
    free(buf); tt_close(o);
    return 0;
}
