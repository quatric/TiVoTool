/* Read-only ext2/ext3/ext4 (little or big endian, as found on TiVo root and /var partitions). */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    tt_disk *d;
    tt_part part;
    int le;
    uint32_t bsize, ipg, bpg, isize, first_data, ngroups, incompat, gdsize;
    uint64_t blocks;
} ext;

static uint16_t e16(ext *e, const uint8_t *p)
{
    return e->le ? p[1] << 8 | p[0] : p[0] << 8 | p[1];
}
static uint32_t e32(ext *e, const uint8_t *p)
{
    return e->le ? (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]
                 : (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static int rdbytes(ext *e, uint64_t off, void *buf, size_t n)
{
    /* partition relative byte read via sectors */
    uint8_t *b = buf;
    uint64_t s0 = off / 512;
    size_t head = (size_t)(off % 512);
    size_t total = head + n;
    size_t nsec = (total + 511) / 512;
    uint8_t *t = malloc(nsec * 512);
    if (!t) return -1;
    int rc = tt_part_read(e->d, &e->part, s0, t, nsec);
    if (!rc) memcpy(b, t + head, n);
    free(t);
    return rc;
}
static int rdblock(ext *e, uint64_t blk, void *buf)
{
    return rdbytes(e, blk * e->bsize, buf, e->bsize);
}

typedef struct {
    uint16_t mode;
    uint64_t size;
    uint32_t mtime, flags;
    uint8_t blk[60];
} einode;

static int get_inode(ext *e, uint32_t ino, einode *o)
{
    if (ino == 0) return -1;
    uint32_t g = (ino - 1) / e->ipg, idx = (ino - 1) % e->ipg;
    uint8_t gd[64];
    uint64_t gdoff = ((uint64_t)e->first_data + 1) * e->bsize + (uint64_t)g * e->gdsize;
    if (g >= e->ngroups || rdbytes(e, gdoff, gd, e->gdsize < 64 ? e->gdsize : 64)) return -1;
    uint64_t itab = e32(e, gd + 8);
    if (e->gdsize >= 64) itab |= (uint64_t)e32(e, gd + 0x28) << 32;
    uint8_t raw[256];
    if (rdbytes(e, itab * e->bsize + (uint64_t)idx * e->isize, raw, e->isize < 256 ? e->isize : 256)) return -1;
    o->mode = e16(e, raw);
    o->size = e32(e, raw + 4);
    if ((o->mode & 0xF000) == 0x8000) o->size |= (uint64_t)e32(e, raw + 108) << 32;
    o->mtime = e32(e, raw + 16);
    o->flags = e32(e, raw + 32);
    memcpy(o->blk, raw + 40, 60);
    return 0;
}

/* map a file block number to a device block (0 = hole) */
static uint64_t extent_map(ext *e, const uint8_t *node, uint32_t lblk, int depth)
{
    if (e16(e, node) != 0xF30A || depth > 5) return 0;
    unsigned entries = e16(e, node + 2), d = e16(e, node + 6);
    if (d == 0) {
        for (unsigned i = 0; i < entries; i++) {
            const uint8_t *x = node + 12 + i * 12;
            uint32_t first = e32(e, x);
            unsigned len = e16(e, x + 4);
            if (len > 32768) len -= 32768;
            if (lblk >= first && lblk < first + len)
                return ((uint64_t)e16(e, x + 6) << 32 | e32(e, x + 8)) + (lblk - first);
        }
        return 0;
    }
    int pick = -1;
    for (unsigned i = 0; i < entries; i++) {
        const uint8_t *x = node + 12 + i * 12;
        if (e32(e, x) <= lblk) pick = (int)i;
    }
    if (pick < 0) return 0;
    const uint8_t *x = node + 12 + pick * 12;
    uint64_t child = e32(e, x + 4) | (uint64_t)e16(e, x + 8) << 32;
    uint8_t *buf = malloc(e->bsize);
    if (!buf || rdblock(e, child, buf)) {
        free(buf);
        return 0;
    }
    uint64_t r = extent_map(e, buf, lblk, depth + 1);
    free(buf);
    return r;
}
static uint64_t indmap(ext *e, uint64_t blk, uint32_t idx, int lvl, uint32_t per)
{
    if (!blk) return 0;
    uint8_t *buf = malloc(e->bsize);
    if (!buf || rdblock(e, blk, buf)) {
        free(buf);
        return 0;
    }
    uint64_t r;
    if (lvl == 0)
        r = e32(e, buf + idx * 4);
    else {
        uint32_t span = 1;
        for (int i = 0; i < lvl; i++)
            span *= per;
        uint64_t nxt = e32(e, buf + (idx / span) * 4);
        r = indmap(e, nxt, idx % span, lvl - 1, per);
    }
    free(buf);
    return r;
}
static uint64_t bmap(ext *e, const einode *in, uint32_t lblk)
{
    if (in->flags & 0x80000) return extent_map(e, in->blk, lblk, 0);
    uint32_t per = e->bsize / 4;
    if (lblk < 12) return e32(e, in->blk + lblk * 4);
    lblk -= 12;
    if (lblk < per) return indmap(e, e32(e, in->blk + 48), lblk, 0, per);
    lblk -= per;
    if (lblk < per * per) return indmap(e, e32(e, in->blk + 52), lblk, 1, per);
    lblk -= per * per;
    return indmap(e, e32(e, in->blk + 56), lblk, 2, per);
}
static int64_t read_inode(ext *e, const einode *in, uint64_t off, void *buf, size_t n)
{
    if (off >= in->size) return 0;
    if (off + n > in->size) n = (size_t)(in->size - off);
    if ((in->mode & 0xF000) == 0xA000 && in->size < 60 && !(in->flags & 0x80000)) { /* fast symlink */
        memcpy(buf, in->blk + off, n);
        return (int64_t)n;
    }
    uint8_t *out = buf, *tmp = malloc(e->bsize);
    if (!tmp) return -1;
    size_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t lb = (uint32_t)(pos / e->bsize), bo = (uint32_t)(pos % e->bsize);
        size_t take = e->bsize - bo;
        if (take > n - done) take = n - done;
        uint64_t pb = bmap(e, in, lb);
        if (!pb)
            memset(out + done, 0, take);
        else {
            if (rdblock(e, pb, tmp)) {
                free(tmp);
                return done ? (int64_t)done : -1;
            }
            memcpy(out + done, tmp + bo, take);
        }
        done += take;
    }
    free(tmp);
    return (int64_t)done;
}

static unsigned name_len(ext *e, const uint8_t *d)
{
    return (e->incompat & 2) ? d[6] : e16(e, d + 6);
}

static int lookup(ext *e, uint32_t dir, const char *name, uint32_t *ino)
{
    einode di;
    if (get_inode(e, dir, &di) || (di.mode & 0xF000) != 0x4000) return -1;
    uint8_t *buf = malloc((size_t)di.size + 8);
    if (!buf) return -1;
    if (read_inode(e, &di, 0, buf, (size_t)di.size) < 0) {
        free(buf);
        return -1;
    }
    size_t nl = strlen(name);
    for (size_t p = 0; p + 8 <= di.size;) {
        uint32_t i = e32(e, buf + p);
        unsigned rl = e16(e, buf + p + 4), len = name_len(e, buf + p);
        if (rl < 8) break;
        if (i && len == nl && !memcmp(buf + p + 8, name, nl)) {
            *ino = i;
            free(buf);
            return 0;
        }
        p += rl;
    }
    free(buf);
    return -1;
}
static int resolve(ext *e, const char *path, uint32_t *ino)
{
    uint32_t cur = 2;
    char *dup = strdup(path), *save = NULL;
    for (char *t = strtok_r(dup, "/", &save); t; t = strtok_r(NULL, "/", &save))
        if (lookup(e, cur, t, &cur)) {
            free(dup);
            return -1;
        }
    free(dup);
    *ino = cur;
    return 0;
}

static int x_readdir(tt_fs *f, const char *path, tt_dirent **out, int *n)
{
    ext *e = f->p;
    uint32_t ino;
    einode di;
    *out = NULL;
    *n = 0;
    if (resolve(e, path, &ino) || get_inode(e, ino, &di) || (di.mode & 0xF000) != 0x4000) return -1;
    uint8_t *buf = malloc((size_t)di.size + 8);
    if (!buf || read_inode(e, &di, 0, buf, (size_t)di.size) < 0) {
        free(buf);
        return -1;
    }
    int cap = 32, k = 0;
    tt_dirent *o = tt_xrealloc(NULL, cap * sizeof *o);
    for (size_t p = 0; p + 8 <= di.size;) {
        uint32_t i = e32(e, buf + p);
        unsigned rl = e16(e, buf + p + 4), len = name_len(e, buf + p);
        if (rl < 8) break;
        if (i && len && !(len == 1 && buf[p + 8] == '.') && !(len == 2 && buf[p + 8] == '.' && buf[p + 9] == '.')) {
            if (k == cap) {
                cap *= 2;
                o = tt_xrealloc(o, cap * sizeof *o);
            }
            einode ci;
            memset(&o[k], 0, sizeof o[k]);
            size_t cl = len < TT_MAX_NAME ? len : TT_MAX_NAME - 1;
            memcpy(o[k].name, buf + p + 8, cl);
            o[k].id = i;
            if (!get_inode(e, i, &ci)) {
                o[k].is_dir = (ci.mode & 0xF000) == 0x4000;
                o[k].size = ci.size;
                o[k].mtime = ci.mtime;
            }
            k++;
        }
        p += rl;
    }
    free(buf);
    *out = o;
    *n = k;
    return 0;
}
static int x_stat(tt_fs *f, const char *path, tt_dirent *o)
{
    ext *e = f->p;
    uint32_t ino;
    einode in;
    memset(o, 0, sizeof *o);
    if (resolve(e, path, &ino) || get_inode(e, ino, &in)) return -1;
    const char *b = strrchr(path, '/');
    snprintf(o->name, sizeof o->name, "%s", b ? b + 1 : path);
    o->id = ino;
    o->is_dir = (in.mode & 0xF000) == 0x4000;
    o->size = in.size;
    o->mtime = in.mtime;
    return 0;
}
static int64_t x_read(tt_fs *f, const char *path, uint64_t off, void *buf, size_t n)
{
    ext *e = f->p;
    uint32_t ino;
    einode in;
    if (resolve(e, path, &ino) || get_inode(e, ino, &in)) return -1;
    return read_inode(e, &in, off, buf, n);
}
static void x_cl(tt_fs *f)
{
    free(f->p);
}

tt_fs *tt_ext_open(tt_disk *d, const tt_part *p, char *err, size_t el)
{
    uint8_t sb[1024];
    if (p->sectors < 4 || tt_part_read(d, p, 2, sb, 2)) {
        snprintf(err, el, "cannot read superblock");
        return NULL;
    }
    ext *e = calloc(1, sizeof *e);
    e->d = d;
    e->part = *p;
    if (sb[56] == 0x53 && sb[57] == 0xEF)
        e->le = 1;
    else if (sb[56] == 0xEF && sb[57] == 0x53)
        e->le = 0;
    else {
        snprintf(err, el, "no ext superblock");
        free(e);
        return NULL;
    }
    uint32_t lbs = e32(e, sb + 24);
    if (lbs > 6) {
        snprintf(err, el, "bad ext block size");
        free(e);
        return NULL;
    }
    e->bsize = 1024u << lbs;
    e->blocks = e32(e, sb + 4);
    e->first_data = e32(e, sb + 20);
    e->bpg = e32(e, sb + 32);
    e->ipg = e32(e, sb + 40);
    uint32_t rev = e32(e, sb + 76);
    e->isize = rev ? e16(e, sb + 88) : 128;
    e->incompat = rev ? e32(e, sb + 96) : 0;
    e->gdsize = (e->incompat & 0x80) ? e16(e, sb + 254) : 32;
    if (e->gdsize < 32) e->gdsize = 32;
    if (!e->bpg || !e->ipg || e->isize < 128) {
        snprintf(err, el, "corrupt ext superblock");
        free(e);
        return NULL;
    }
    e->ngroups = (uint32_t)((e->blocks - e->first_data + e->bpg - 1) / e->bpg);
    tt_fs *f = calloc(1, sizeof *f);
    snprintf(f->kind, sizeof f->kind, "ext");
    snprintf(f->label, sizeof f->label, "%s", p->name);
    f->p = e;
    f->readdir = x_readdir;
    f->stat = x_stat;
    f->read = x_read;
    f->cl = x_cl;
    return f;
}

/* ---------------------------------------------------------------- writing
 * Replace a regular file's contents or add a file to a folder. ext2 and cleanly closed ext3; anything this code
 * does not fully understand (journal to replay, checksums, 64 bit, extents) is refused before a byte is written. */

typedef struct {
    ext *e;
    uint8_t sb[1024];
    uint32_t inodes, first_ino;
    uint8_t *gd; /* the group descriptor table */
    uint8_t **bbm, **ibm;
    uint8_t *dirty;  /* per group: 1 block bitmap, 2 inode bitmap */
    uint8_t *used;   /* one bit per block that some inode points at, whatever the bitmap says */
    uint32_t cursor; /* where the last free block was found */
    int filetype;
    int marked; /* the superblock says "not cleanly closed" while we work */
    uint16_t state;
    uint32_t *freed;
    size_t nfreed, capfreed;
    char *err;
    size_t el;
} exw;

static void w16(ext *e, uint8_t *p, uint32_t v)
{
    p[e->le ? 0 : 1] = (uint8_t)v;
    p[e->le ? 1 : 0] = (uint8_t)(v >> 8);
}
static void w32(ext *e, uint8_t *p, uint32_t v)
{
    w16(e, p + (e->le ? 0 : 2), v & 0xffff);
    w16(e, p + (e->le ? 2 : 0), v >> 16);
}
static int fail_(exw *w, const char *msg)
{
    snprintf(w->err, w->el, "%s", msg);
    return -1;
}
static int wrbytes(ext *e, uint64_t off, const void *buf, size_t n)
{
    uint64_t s0 = off / 512;
    size_t head = (size_t)(off % 512), nsec = (head + n + 511) / 512;
    uint8_t *t = malloc(nsec * 512);
    if (!t) return -1;
    int rc = (head || n % 512) ? tt_part_read(e->d, &e->part, s0, t, nsec) : 0;
    if (!rc) {
        memcpy(t + head, buf, n);
        rc = tt_part_write(e->d, &e->part, s0, t, nsec);
    }
    free(t);
    return rc;
}
static int wrblock(ext *e, uint64_t blk, const void *buf)
{
    return wrbytes(e, blk * e->bsize, buf, e->bsize);
}
static int bit_get(const uint8_t *m, uint32_t i)
{
    return m[i / 8] >> (i % 8) & 1;
}
static void bit_put(uint8_t *m, uint32_t i, int v)
{
    uint8_t x = (uint8_t)(1u << (i % 8));
    m[i / 8] = v ? m[i / 8] | x : m[i / 8] & (uint8_t)~x;
}
static uint8_t *gdesc(exw *w, uint32_t g)
{
    return w->gd + (size_t)g * w->e->gdsize;
}
static uint64_t ino_off(exw *w, uint32_t ino)
{
    ext *e = w->e;
    uint32_t g = (ino - 1) / e->ipg, i = (ino - 1) % e->ipg;
    return (uint64_t)e32(e, gdesc(w, g) + 8) * e->bsize + (uint64_t)i * e->isize;
}
static int blk_ok(const ext *e, uint32_t b)
{
    return b > e->first_data && b < e->blocks;
}
static void mark_used(exw *w, uint32_t b)
{
    if (blk_ok(w->e, b)) w->used[b / 8] |= (uint8_t)(1u << (b % 8));
}
static int mark_tree(exw *w, uint32_t blk, int lvl)
{
    ext *e = w->e;
    if (!blk_ok(e, blk)) return 0;
    mark_used(w, blk);
    if (lvl < 0) return 0;
    uint8_t *b = malloc(e->bsize);
    if (!b || rdblock(e, blk, b)) {
        free(b);
        return -1;
    }
    int rc = 0;
    for (uint32_t i = 0; i < e->bsize / 4 && !rc; i++)
        rc = mark_tree(w, e32(e, b + i * 4), lvl - 1);
    free(b);
    return rc;
}

static void exw_close(exw *w)
{
    for (uint32_t g = 0; w->e && g < w->e->ngroups; g++) {
        if (w->bbm) free(w->bbm[g]);
        if (w->ibm) free(w->ibm[g]);
    }
    free(w->bbm);
    free(w->ibm);
    free(w->gd);
    free(w->dirty);
    free(w->used);
    free(w->freed);
}

/* Load the descriptors and bitmaps and note every block any inode points at */
static int exw_open(exw *w)
{
    ext *e = w->e;
    if (!e->le) return fail_(w, "big-endian Linux partitions cannot be written yet; nothing was changed");
    if (rdbytes(e, 1024, w->sb, sizeof w->sb)) return fail_(w, "cannot read the superblock");
    uint32_t rev = e32(e, w->sb + 76);
    uint32_t incompat = rev ? e32(e, w->sb + 96) : 0, ro = rev ? e32(e, w->sb + 100) : 0;
    w->inodes = e32(e, w->sb);
    w->first_ino = rev ? e32(e, w->sb + 84) : 11;
    w->filetype = (incompat & 2) != 0;
    if (incompat & 4) return fail_(w, "the journal has unwritten changes (run e2fsck first); nothing was changed");
    /* filetype, extents (files using them are refused one by one), flex_bg */
    if ((incompat & ~(uint32_t)(0x2 | 0x40 | 0x200)) || (ro & ~(uint32_t)(0x1 | 0x2 | 0x8 | 0x20 | 0x40)))
        return fail_(w, "this filesystem uses features that cannot be written yet; nothing was changed");
    if (e->gdsize != 32 || !w->inodes || e->ipg > e->bsize * 8 || e->bpg > e->bsize * 8 || !e->ngroups ||
        e->blocks > 0xffffffffu)
        return fail_(w, "unexpected filesystem layout; nothing was changed");
    size_t gn = (size_t)e->ngroups * 32;
    w->gd = malloc(gn);
    w->bbm = calloc(e->ngroups, sizeof *w->bbm);
    w->ibm = calloc(e->ngroups, sizeof *w->ibm);
    w->dirty = calloc(e->ngroups, 1);
    w->used = calloc((size_t)(e->blocks / 8 + 1), 1);
    if (!w->gd || !w->bbm || !w->ibm || !w->dirty || !w->used ||
        rdbytes(e, ((uint64_t)e->first_data + 1) * e->bsize, w->gd, gn))
        return fail_(w, "cannot read the group descriptors");
    for (uint32_t g = 0; g < e->ngroups; g++) {
        w->bbm[g] = malloc(e->bsize);
        w->ibm[g] = malloc(e->bsize);
        if (!w->bbm[g] || !w->ibm[g] || rdblock(e, e32(e, gdesc(w, g)), w->bbm[g]) ||
            rdblock(e, e32(e, gdesc(w, g) + 4), w->ibm[g]))
            return fail_(w, "cannot read the bitmaps");
    }
    uint32_t r = 0;
    while (r < 10 && bit_get(w->ibm[0], r))
        r++; /* the reserved inodes are always in use */
    if (r != 10) return fail_(w, "cannot make sense of the inode bitmap; nothing was changed");

    uint8_t raw[128];
    for (uint32_t ino = 1; ino <= w->inodes; ino++) {
        if ((ino - 1) / e->ipg >= e->ngroups) break;
        if (rdbytes(e, ino_off(w, ino), raw, sizeof raw)) return fail_(w, "cannot read the inode tables");
        uint16_t mode = e16(e, raw), type = mode & 0xF000;
        if (e32(e, raw + 104)) mark_used(w, e32(e, raw + 104)); /* extended attributes */
        if (!e16(e, raw + 26) && ino != 7) continue;            /* deleted; 7 holds the resize blocks */
        if (e32(e, raw + 32) & 0x80000) continue;               /* extents: their bitmap bits are trusted */
        if (type != 0x8000 && type != 0x4000 && !(type == 0xA000 && e32(e, raw + 28))) continue;
        for (int i = 0; i < 15; i++)
            if (mark_tree(w, e32(e, raw + 40 + i * 4), i - 12)) return fail_(w, "cannot read an indirect block");
    }
    return 0;
}

static uint32_t group_blocks(const ext *e, uint32_t g)
{
    uint64_t left = e->blocks - e->first_data - (uint64_t)g * e->bpg;
    return left < e->bpg ? (uint32_t)left : e->bpg;
}
static uint32_t alloc_block(exw *w)
{
    ext *e = w->e;
    uint32_t total = (uint32_t)(e->blocks - e->first_data);
    for (uint32_t k = 0; k < total; k++) {
        uint32_t rel = (w->cursor + k) % total, g = rel / e->bpg, i = rel % e->bpg, b = e->first_data + rel;
        if (bit_get(w->bbm[g], i) || (w->used[b / 8] >> (b % 8) & 1)) continue;
        bit_put(w->bbm[g], i, 1);
        w->dirty[g] |= 1;
        mark_used(w, b);
        w16(e, gdesc(w, g) + 12, e16(e, gdesc(w, g) + 12) - 1);
        w32(e, w->sb + 12, e32(e, w->sb + 12) - 1);
        w->cursor = rel + 1;
        return b;
    }
    return 0;
}
static void free_block(exw *w, uint32_t b)
{
    ext *e = w->e;
    if (!blk_ok(e, b)) return;
    uint32_t rel = b - e->first_data, g = rel / e->bpg, i = rel % e->bpg;
    if (i >= group_blocks(e, g) || !bit_get(w->bbm[g], i)) return;
    bit_put(w->bbm[g], i, 0);
    w->dirty[g] |= 1;
    w16(e, gdesc(w, g) + 12, e16(e, gdesc(w, g) + 12) + 1);
    w32(e, w->sb + 12, e32(e, w->sb + 12) + 1);
}
static int flush_meta(exw *w)
{
    ext *e = w->e;
    for (uint32_t g = 0; g < e->ngroups; g++) {
        if ((w->dirty[g] & 1) && wrblock(e, e32(e, gdesc(w, g)), w->bbm[g])) return -1;
        if ((w->dirty[g] & 2) && wrblock(e, e32(e, gdesc(w, g) + 4), w->ibm[g])) return -1;
    }
    if (wrbytes(e, ((uint64_t)e->first_data + 1) * e->bsize, w->gd, (size_t)e->ngroups * 32)) return -1;
    return wrbytes(e, 1024, w->sb, sizeof w->sb);
}

/* Until the last write the filesystem says it needs checking, so an interrupted edit is not trusted */
static int mark_open(exw *w)
{
    if (w->marked) return 0;
    w->state = e16(w->e, w->sb + 58);
    w16(w->e, w->sb + 58, w->state & ~1u);
    w->marked = 1;
    return wrbytes(w->e, 1024, w->sb, sizeof w->sb);
}
static void free_later(exw *w, uint32_t b)
{
    if (w->nfreed == w->capfreed) {
        w->capfreed = w->capfreed ? w->capfreed * 2 : 64;
        w->freed = tt_xrealloc(w->freed, w->capfreed * sizeof *w->freed);
    }
    w->freed[w->nfreed++] = b;
}
/* after the inodes are written: give back the old blocks and say the filesystem is as clean as it was */
static int finish(exw *w)
{
    for (size_t i = 0; i < w->nfreed; i++)
        free_block(w, w->freed[i]);
    if (flush_meta(w)) return -1;
    w16(w->e, w->sb + 58, w->state);
    return wrbytes(w->e, 1024, w->sb, sizeof w->sb);
}

/* A file's blocks as a list of data blocks, and the indirect blocks that hold the list */
typedef struct {
    uint32_t *data, *meta;
    uint32_t n, nmeta, cap, next_meta;
} blist;

static int old_tree(exw *w, blist *old, uint32_t blk, int lvl, uint32_t *lb, uint32_t n)
{
    ext *e = w->e;
    uint32_t per = e->bsize / 4, span = 1;
    for (int i = 0; i <= lvl; i++)
        span *= per;
    if (lvl < 0) {
        if (*lb < n) old->data[*lb] = blk_ok(e, blk) ? blk : 0;
        (*lb)++;
        return 0;
    }
    if (!blk_ok(e, blk)) {
        *lb += span;
        return 0;
    }
    if (old->nmeta == old->cap) {
        old->cap = old->cap ? old->cap * 2 : 16;
        old->meta = tt_xrealloc(old->meta, old->cap * sizeof *old->meta);
    }
    old->meta[old->nmeta++] = blk;
    uint8_t *b = malloc(e->bsize);
    if (!b || rdblock(e, blk, b)) {
        free(b);
        return -1;
    }
    int rc = 0;
    for (uint32_t i = 0; i < per && !rc && *lb < n; i++)
        rc = old_tree(w, old, e32(e, b + i * 4), lvl - 1, lb, n);
    free(b);
    return rc;
}

/* an indirect block at level lvl covering data[*at...]; 0 when the disk is full */
static uint32_t new_tree(exw *w, blist *nw, int lvl, uint32_t *at)
{
    ext *e = w->e;
    uint32_t me = nw->next_meta < nw->nmeta ? nw->meta[nw->next_meta++] : 0; /* reserved by the caller */
    uint8_t *b = calloc(1, e->bsize);
    if (!me || !b) {
        free(b);
        return 0;
    }
    for (uint32_t i = 0; i < e->bsize / 4 && *at < nw->n; i++) {
        uint32_t c = lvl ? new_tree(w, nw, lvl - 1, at) : nw->data[(*at)++];
        if (!c) {
            free(b);
            return 0;
        }
        w32(e, b + i * 4, c);
    }
    if (wrblock(e, me, b)) me = 0;
    free(b);
    return me;
}

/* indirect blocks needed to list n data blocks */
static uint32_t meta_blocks(const ext *e, uint32_t n)
{
    uint32_t per = e->bsize / 4;
    if (n <= 12) return 0;
    return n <= 12 + per ? 1 : 2 + (n - 12 - per + per - 1) / per;
}

/* Give the inode in raw the new contents: its old blocks are reused, more are taken or the rest given back */
static int set_contents(exw *w, uint8_t *raw, const uint8_t *data, size_t len)
{
    ext *e = w->e;
    uint32_t per = e->bsize / 4;
    uint64_t old_size = e32(e, raw + 4);
    uint32_t on = (uint32_t)((old_size + e->bsize - 1) / e->bsize);
    uint32_t nn = (uint32_t)(((uint64_t)len + e->bsize - 1) / e->bsize);
    if ((e16(e, raw) & 0xF000) == 0x8000 && e32(e, raw + 108))
        return fail_(w, "files of 4 GB or more cannot be replaced; nothing was changed");
    if (nn >= 12 + per + (uint64_t)per * per || len > 0x7fffffffu) return fail_(w, "the file is too large");
    blist old = {0}, nw = {0};
    old.data = calloc(on ? on : 1, 4);
    nw.data = calloc(nn ? nn : 1, 4);
    uint8_t *tmp = malloc(e->bsize);
    int rc = -1;
    if (!old.data || !nw.data || !tmp) {
        fail_(w, "out of memory");
        goto done;
    }
    uint32_t lb = 0;
    for (int i = 0; i < 15 && lb < on; i++)
        if (old_tree(w, &old, e32(e, raw + 40 + i * 4), i - 12, &lb, on)) {
            fail_(w, "cannot read the file's block list");
            goto done;
        }
    for (uint32_t i = 0; i < nn; i++) {
        nw.data[i] = i < on && old.data[i] ? old.data[i] : alloc_block(w);
        if (!nw.data[i]) {
            fail_(w, "not enough room on this partition; nothing was changed");
            goto done;
        }
    }
    nw.n = nn;
    nw.meta = old.meta;
    nw.nmeta = old.nmeta;

    uint32_t metas = meta_blocks(e, nn);
    while (nw.nmeta < metas) {
        uint32_t m = alloc_block(w);
        if (!m) {
            fail_(w, "not enough room on this partition; nothing was changed");
            goto done;
        }
        if (nw.nmeta == old.cap) {
            old.cap = old.cap ? old.cap * 2 : 16;
            old.meta = tt_xrealloc(old.meta, old.cap * sizeof *old.meta);
            nw.meta = old.meta;
        }
        nw.meta[nw.nmeta++] = m;
    }
    if (mark_open(w)) {
        fail_(w, "write failed");
        goto done;
    }
    for (uint32_t i = 0; i < nn; i++) {
        size_t off = (size_t)i * e->bsize, take = len - off < e->bsize ? len - off : e->bsize;
        memset(tmp, 0, e->bsize);
        memcpy(tmp, data + off, take);
        if (wrblock(e, nw.data[i], tmp)) {
            fail_(w, "write failed");
            goto done;
        }
    }
    uint8_t blk[60] = {0};
    uint32_t at = 0;
    for (; at < nn && at < 12; at++)
        w32(e, blk + at * 4, nw.data[at]);
    for (int lvl = 0; lvl < 2 && at < nn; lvl++) {
        uint32_t t = new_tree(w, &nw, lvl, &at);
        if (!t) {
            fail_(w, "write failed");
            goto done;
        }
        w32(e, blk + (12 + lvl) * 4, t);
    }
    for (uint32_t i = nn; i < on; i++)
        free_later(w, old.data[i]);
    for (uint32_t i = nw.next_meta; i < nw.nmeta; i++)
        free_later(w, nw.meta[i]);

    memcpy(raw + 40, blk, 60);
    w32(e, raw + 4, (uint32_t)len);
    w32(e, raw + 28, (nn + metas + (e32(e, raw + 104) ? 1 : 0)) * (e->bsize / 512));
    uint32_t now = (uint32_t)time(NULL);
    w32(e, raw + 12, now);
    w32(e, raw + 16, now);
    rc = 0;
done:
    free(old.data);
    free(old.meta);
    free(nw.data);
    free(tmp);
    return rc;
}

static uint32_t alloc_inode(exw *w, uint32_t near)
{
    ext *e = w->e;
    for (uint32_t k = 0; k < e->ngroups; k++) {
        uint32_t g = ((near - 1) / e->ipg + k) % e->ngroups;
        for (uint32_t i = 0; i < e->ipg; i++) {
            uint32_t ino = g * e->ipg + i + 1;
            uint8_t raw[32];
            if (ino < w->first_ino || ino > w->inodes || bit_get(w->ibm[g], i)) continue;
            if (rdbytes(e, ino_off(w, ino), raw, sizeof raw) || e16(e, raw + 26)) continue; /* linked after all */
            bit_put(w->ibm[g], i, 1);
            w->dirty[g] |= 2;
            w16(e, gdesc(w, g) + 14, e16(e, gdesc(w, g) + 14) - 1);
            w32(e, w->sb + 16, e32(e, w->sb + 16) - 1);
            return ino;
        }
    }
    return 0;
}

static void put_dirent(exw *w, uint8_t *p, uint32_t ino, unsigned rec, const char *name)
{
    ext *e = w->e;
    size_t nl = strlen(name);
    w32(e, p, ino);
    w16(e, p + 4, rec);
    if (w->filetype) {
        p[6] = (uint8_t)nl;
        p[7] = 1; /* a regular file */
    } else
        w16(e, p + 6, (uint32_t)nl);
    memcpy(p + 8, name, nl);
}

/* the first folder entry with room for need more bytes: where it starts and how much of it is taken */
static int find_slot(exw *w, const uint8_t *buf, size_t size, unsigned need, size_t *at, unsigned *taken)
{
    ext *e = w->e;
    for (size_t p = 0; p + 8 <= size;) {
        unsigned rl = e16(e, buf + p + 4), nl = w->filetype ? buf[p + 6] : e16(e, buf + p + 6);
        if (rl < 8 || p + rl > size) break;
        unsigned have = e32(e, buf + p) ? (8 + nl + 3) & ~3u : 0;
        if (rl >= have + need) {
            *at = p;
            *taken = have;
            return 1;
        }
        p += rl;
    }
    return 0;
}

static unsigned entry_size(const char *name)
{
    return (unsigned)(8 + strlen(name) + 3) & ~3u;
}

/* Everything that can refuse a new file, asked before the first write */
static int can_add(exw *w, uint32_t dino, const char *name, size_t len)
{
    ext *e = w->e;
    uint8_t raw[128];
    einode di;
    if (get_inode(e, dino, &di) || rdbytes(e, ino_off(w, dino), raw, sizeof raw))
        return fail_(w, "cannot read the folder");
    uint32_t flags = e32(e, raw + 32);
    if (flags & 0x10) return fail_(w, "this folder is marked unchangeable; nothing was changed");
    size_t size = (size_t)di.size, at;
    uint8_t *buf = malloc(size + 8);
    if (!buf || read_inode(e, &di, 0, buf, size) != (int64_t)size) {
        free(buf);
        return fail_(w, "cannot read the folder");
    }
    unsigned taken;
    int room = find_slot(w, buf, size, entry_size(name), &at, &taken);
    free(buf);

    uint32_t nn = (uint32_t)(((uint64_t)len + e->bsize - 1) / e->bsize);
    uint64_t need = (uint64_t)nn + meta_blocks(e, nn), avail = 0;
    if (!room) {
        if (flags & 0x80000) return fail_(w, "this folder is full and uses extents; nothing was changed");
        uint32_t dn = (uint32_t)(size / e->bsize);
        need += 1 + meta_blocks(e, dn + 1) - meta_blocks(e, dn);
    }
    for (uint32_t b = e->first_data; b < e->blocks && avail < need; b++) {
        uint32_t rel = b - e->first_data;
        avail += !bit_get(w->bbm[rel / e->bpg], rel % e->bpg) && !(w->used[b / 8] >> (b % 8) & 1);
    }
    return avail < need ? fail_(w, "not enough room on this partition; nothing was changed") : 0;
}

/* Add name to the folder: in the slack of an existing entry, else in a new block at the folder's end */
static int link_name(exw *w, uint32_t dino, uint32_t ino, const char *name, const uint8_t *file)
{
    ext *e = w->e;
    uint8_t raw[128];
    einode di;
    if (get_inode(e, dino, &di) || rdbytes(e, ino_off(w, dino), raw, sizeof raw))
        return fail_(w, "cannot read the folder");
    size_t size = (size_t)di.size;
    uint8_t *buf = calloc(1, size + e->bsize);
    if (!buf || read_inode(e, &di, 0, buf, size) != (int64_t)size) {
        free(buf);
        return fail_(w, "cannot read the folder");
    }
    int rc = -1;
    /* a hashed index would not know the new name: the folder becomes a plain list, which every kernel reads */
    w32(e, raw + 32, e32(e, raw + 32) & ~0x1000u);
    size_t p;
    unsigned have;
    if (find_slot(w, buf, size, entry_size(name), &p, &have)) {
        unsigned rl = e16(e, buf + p + 4);
        if (have) w16(e, buf + p + 4, have);
        put_dirent(w, buf + p + have, ino, rl - have, name);
        size_t b0 = p / e->bsize * e->bsize;
        uint64_t pb = bmap(e, &di, (uint32_t)(p / e->bsize));
        if (!pb || mark_open(w) || flush_meta(w) || wrbytes(e, ino_off(w, ino), file, e->isize) ||
            wrblock(e, pb, buf + b0))
            fail_(w, "cannot write the folder");
        else if (wrbytes(e, ino_off(w, dino), raw, sizeof raw))
            fail_(w, "cannot write the folder");
        else
            rc = 0;
        free(buf);
        return rc;
    }
    put_dirent(w, buf + size, ino, e->bsize, name);
    if (!set_contents(w, raw, buf, size + e->bsize)) {
        if (flush_meta(w) || wrbytes(e, ino_off(w, ino), file, e->isize) ||
            wrbytes(e, ino_off(w, dino), raw, sizeof raw))
            fail_(w, "cannot write the folder");
        else
            rc = 0;
    }
    free(buf);
    return rc;
}

static int write_file(exw *w, const char *path, const void *data, size_t len, int create)
{
    ext *e = w->e;
    uint32_t ino, dino;
    einode in;
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    if (!*name) return fail_(w, "no file name");
    int exists = !resolve(e, path, &ino);
    uint8_t raw[128];
    if (!create) {
        if (!exists || get_inode(e, ino, &in)) return fail_(w, "no such file");
        if ((in.mode & 0xF000) != 0x8000)
            return fail_(w, "not a regular file (for a link, replace the file it points to)");
        if (rdbytes(e, ino_off(w, ino), raw, sizeof raw)) return fail_(w, "cannot read the inode");
        if (e32(e, raw + 32) & (0x80000 | 0x10 | 0x20))
            return fail_(w, "this file uses extents or is marked unchangeable; nothing was changed");
        if (set_contents(w, raw, data, len)) return -1;
        if (flush_meta(w) || wrbytes(e, ino_off(w, ino), raw, sizeof raw) || finish(w)) return fail_(w, "write failed");
        return 0;
    }
    if (exists) return fail_(w, "that file already exists");
    if (strlen(name) > 255) return fail_(w, "the name is too long");
    char *parent = strdup(path);
    parent[slash ? slash - path : 0] = 0;
    int missing = resolve(e, parent, &dino) || get_inode(e, dino, &in) || (in.mode & 0xF000) != 0x4000;
    free(parent);
    if (missing) return fail_(w, "no such folder");
    if (can_add(w, dino, name, len)) return -1;
    ino = alloc_inode(w, dino);
    if (!ino) return fail_(w, "no free inodes on this partition; nothing was changed");
    uint8_t *full = calloc(1, e->isize);
    if (!full) return fail_(w, "out of memory");
    w16(e, full, 0100755);
    w16(e, full + 26, 1);
    w32(e, full + 8, (uint32_t)time(NULL));
    if (set_contents(w, full, data, len)) {
        free(full);
        return -1;
    }
    int rc = link_name(w, dino, ino, name, full);
    free(full);
    if (rc) return -1;
    return finish(w) ? fail_(w, "write failed") : 0;
}

void tt_ext_mount_name(const tt_part *p, char *out, size_t n)
{
    snprintf(out, n, "%d-%s", p->num, p->name[0] ? p->name : "ext");
    for (char *c = out; *c; c++)
        if (*c == '/') *c = '_';
}

/* path as the browser shows it, "/<partition>/folder/file". 1: not on an ext partition, 0: written, -1: error */
int tt_ext_write(tt_disk *d, const char *path, const void *data, size_t len, int create, char *err, size_t el)
{
    while (*path == '/')
        path++;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        const char *k = tt_part_kind(p);
        if (strcmp(k, "ext") && strcmp(k, "?")) continue;
        char m[80];
        tt_ext_mount_name(p, m, sizeof m);
        size_t ml = strlen(m);
        if (strncmp(path, m, ml) || path[ml] != '/') continue;
        tt_fs *f = tt_ext_open(d, p, err, el);
        if (!f) return -1;
        exw w;
        memset(&w, 0, sizeof w);
        w.e = f->p;
        w.err = err;
        w.el = el;
        int rc = exw_open(&w) ? -1 : write_file(&w, path + ml + 1, data, len, create);
        exw_close(&w);
        f->cl(f);
        free(f);
        return rc;
    }
    return 1;
}
