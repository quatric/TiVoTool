/* Read-only ext2/ext3/ext4 (little or big endian, as found on TiVo root and /var partitions). */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
        unsigned rl = e16(e, buf + p + 4), len = buf[p + 6];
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
        unsigned rl = e16(e, buf + p + 4), len = buf[p + 6];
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
