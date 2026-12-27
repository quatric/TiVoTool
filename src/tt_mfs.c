/* MFS, the TiVo media file system: volume sets, zone maps, inodes, directories. */
#include <stdarg.h>
#include "tt.h"
#include "tt_os.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MFS_FSID_HASH   0x106d9
#define INODE_CHAINED   0x80000000u
#define INODE_DATA      0x40000000u
#define INODE_DATA2     0x2u
#define MFS_MAGIC_OK    0xABBAFEEDu
#define MFS_MAGIC_64BIT 0x40000000u
#define VOL_ROUND       1024

typedef struct {
    const tt_part *p;
    tt_disk *d;
    uint64_t start, sectors;
} mvol;
typedef struct {
    int type;
    uint64_t first, size, free;
} mzone;
typedef struct {
    uint32_t fsid, id, file;
} rpart;
typedef struct {
    uint32_t fsid, id, show_fsid, show_id;
    uint32_t nparts;
    uint32_t pf[8], pid[8];
    uint32_t start, stop;
} rrec;
typedef struct {
    uint32_t file;
    int rec;
} rmap;
struct recidx {
    rpart *parts;
    int np, cp;
    rrec *recs;
    int nr, cr;
    rmap *map;
    int nm;
};

struct tt_mfs {
    int lsb, is64;
    mvol vols[32];
    int nvols;
    uint64_t total;
    char names[160];
    mzone *zones;
    int nzones;
    uint64_t zsize[3], zfree[3];
    uint8_t hdr[512];
    uint32_t root_fsid;
    uint32_t inodes;
    const tt_mfs_hooks *hk;
    void *hctx;
    tt_disk **disks;
    int ndisks;
    int partial; /* volume set is incomplete: later partitions are not in this image */
    struct recidx *ri;
};

static uint16_t g16(const uint8_t *p, int le)
{
    return le ? p[1] << 8 | p[0] : p[0] << 8 | p[1];
}
static uint32_t g32(const uint8_t *p, int le)
{
    return le ? (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]
              : (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static uint64_t g64(const uint8_t *p, int le)
{
    /* MFS stores 64-bit sectors big-endian, or on LSB volumes as two little-endian words, hi word first in memory order
     * swapped */
    uint64_t a = g32(p, le), b = g32(p + 4, le);
    if (!le) return a << 32 | b;
    return b << 32 | a; /* little endian native */
}
static uint64_t gsec64(const uint8_t *p, int le)
{
    /* sectorswap64: on LSB the hi and lo halves are reversed relative to a plain LE u64 */
    uint64_t v = g64(p, le);
    if (le) v = v >> 32 | v << 32;
    return v;
}

static int vol_read(tt_mfs *m, uint64_t sec, void *buf, size_t nsec)
{
    uint8_t *b = buf;
    while (nsec) {
        int i;
        for (i = 0; i < m->nvols; i++)
            if (sec >= m->vols[i].start && sec < m->vols[i].start + m->vols[i].sectors) break;
        if (i == m->nvols) return -1;
        mvol *v = &m->vols[i];
        uint64_t rel = sec - v->start, n = v->sectors - rel;
        if (n > nsec) n = nsec;
        if (tt_part_read(v->d, v->p, rel, b, (size_t)n)) return -1;
        b += n * 512;
        sec += n;
        nsec -= (size_t)n;
    }
    return 0;
}

int tt_inode_parse(const uint8_t r[512], int le, int is64, tt_inode *o)
{
    (void)is64;
    memset(o, 0, sizeof *o);
    memcpy(o->raw, r, 512);
    o->fsid = g32(r, le);
    o->refcount = g32(r + 4, le);
    o->size = g32(r + 24, le);
    o->blocksize = g32(r + 28, le);
    o->blockused = g32(r + 32, le);
    o->mtime = g32(r + 36, le);
    o->type = r[40];
    o->flags = g32(r + 52, le);
    o->numblocks = g32(r + 56, le);
    return 0;
}

uint64_t tt_inode_bytes(const tt_inode *in)
{
    if (in->type == 2 && !(in->flags & (INODE_DATA | INODE_DATA2))) return (uint64_t)in->blockused * in->blocksize;
    return in->size;
}

static uint64_t inode_sector(tt_mfs *m, uint32_t n)
{
    uint64_t sec = (uint64_t)n * 2;
    for (int i = 0; i < m->nzones; i++) {
        if (m->zones[i].type != 0) continue;
        if (sec < m->zones[i].size) return sec + m->zones[i].first;
        sec -= m->zones[i].size;
    }
    return 0;
}

uint32_t tt_mfs_inode_count(tt_mfs *m)
{
    return m->hk ? 0 : m->inodes;
}

int tt_mfs_inode_by_num(tt_mfs *m, uint32_t n, tt_inode *out)
{
    uint8_t b[512];
    uint64_t s = inode_sector(m, n);
    if (!s || vol_read(m, s, b, 1)) return -1;
    return tt_inode_parse(b, m->lsb, m->is64, out);
}

int tt_mfs_inode(tt_mfs *m, uint32_t fsid, tt_inode *out)
{
    if (m->hk) return m->hk->inode(m->hctx, fsid, out);
    if (!m->inodes) return -1;
    uint32_t base = (uint32_t)((uint64_t)fsid * MFS_FSID_HASH) & (m->inodes - 1), n = base;
    do {
        if (tt_mfs_inode_by_num(m, n, out)) return -1;
        if (out->fsid == fsid && out->refcount) return 0;
        if (!(out->flags & INODE_CHAINED)) return -1;
        n = (n + 1) % m->inodes;
    } while (n != base);
    return -1;
}

int tt_mfs_foreach_inode(tt_mfs *m, int (*cb)(const tt_inode *, void *), void *ud)
{
    if (m->hk) return m->hk->foreach ? m->hk->foreach (m->hctx, cb, ud) : -1;
    /* walk the inode zones in big reads */
    tt_inode in;
    uint8_t *buf = malloc(512 * 2048);
    if (!buf) return -1;
    for (int i = 0; i < m->nzones; i++) {
        if (m->zones[i].type != 0) continue;
        for (uint64_t s = 0; s < m->zones[i].size; s += 2048) {
            uint64_t n = m->zones[i].size - s < 2048 ? m->zones[i].size - s : 2048;
            if (vol_read(m, m->zones[i].first + s, buf, (size_t)n)) {
                free(buf);
                return -1;
            }
            for (uint64_t k = 0; k + 1 < n; k += 2) {
                tt_inode_parse(buf + k * 512, m->lsb, m->is64, &in);
                if (!in.fsid && !in.refcount) continue;
                if (cb(&in, ud)) {
                    free(buf);
                    return 0;
                }
            }
        }
    }
    free(buf);
    return 0;
}

int64_t tt_mfs_read(tt_mfs *m, const tt_inode *in, uint64_t off, void *buf, size_t n)
{
    if (m->hk) return m->hk->read(m->hctx, in, off, buf, n);
    uint64_t total = tt_inode_bytes(in);
    if (off >= total) return 0;
    if (off + n > total) n = (size_t)(total - off);
    uint8_t *out = buf;
    size_t done = 0;
    if (in->flags & (INODE_DATA | INODE_DATA2)) {
        size_t sz = in->size > 512 - 0x3c ? 512 - 0x3c : in->size;
        if (off >= sz) return 0;
        if (off + n > sz) n = sz - (size_t)off;
        memcpy(buf, in->raw + 0x3c + off, n);
        return (int64_t)n;
    }
    uint64_t pos = 0; /* byte position at the start of the current run */
    uint8_t *sec = malloc(512);
    if (!sec) return -1;
    for (uint32_t i = 0; i < in->numblocks && done < n; i++) {
        uint64_t rs, rc;
        if (m->is64) {
            const uint8_t *e = in->raw + 0x3c + (size_t)i * 12;
            if (0x3c + (size_t)(i + 1) * 12 > 512) break;
            rs = gsec64(e, m->lsb);
            rc = g32(e + 8, m->lsb);
        } else {
            const uint8_t *e = in->raw + 0x3c + (size_t)i * 8;
            if (0x3c + (size_t)(i + 1) * 8 > 512) break;
            rs = g32(e, m->lsb);
            rc = g32(e + 4, m->lsb);
        }
        uint64_t rbytes = rc * 512;
        if (off + done >= pos + rbytes) {
            pos += rbytes;
            continue;
        }
        uint64_t within = off + done - pos;
        while (within < rbytes && done < n) {
            uint64_t s0 = rs + within / 512;
            size_t head = (size_t)(within % 512);
            size_t want = n - done;
            if (head == 0 && want >= 512) {
                uint64_t nsec = want / 512;
                if (nsec > (rbytes - within) / 512) nsec = (rbytes - within) / 512;
                if (nsec > 4096) nsec = 4096;
                if (vol_read(m, s0, out + done, (size_t)nsec)) {
                    free(sec);
                    return done ? (int64_t)done : -1;
                }
                done += (size_t)nsec * 512;
                within += nsec * 512;
            } else {
                if (vol_read(m, s0, sec, 1)) {
                    free(sec);
                    return done ? (int64_t)done : -1;
                }
                size_t take = 512 - head;
                if (take > want) take = want;
                memcpy(out + done, sec + head, take);
                done += take;
                within += take;
            }
        }
        pos += rbytes;
    }
    free(sec);
    return (int64_t)done;
}

/* ------------------------------------------------------------- directories */
typedef struct {
    uint32_t fsid;
    int type;
    char name[TT_MAX_NAME];
} mdent;

static int dir_read(tt_mfs *m, uint32_t fsid, mdent **out, int *count, int depth)
{
    tt_inode in;
    *out = NULL;
    *count = 0;
    if (depth > 4 || tt_mfs_inode(m, fsid, &in)) return -1;
    if (in.type != 4) return -1;
    uint64_t sz = tt_inode_bytes(&in);
    if (sz < 4 || sz > (64u << 20)) return -1;
    uint8_t *buf = malloc((size_t)((sz + 511) & ~511ULL) + 512);
    if (!buf) return -1;
    int64_t r = tt_mfs_read(m, &in, 0, buf, (size_t)sz);
    if (r < 4) {
        free(buf);
        return -1;
    }
    int le = m->lsb;
    uint32_t dsize = g16(buf, le), dflags = g16(buf + 2, le);
    if (dsize > r) dsize = (uint32_t)r;
    int cap = 16, n = 0;
    mdent *e = tt_xrealloc(NULL, cap * sizeof *e);
    uint32_t p = 4;
    while (p + 8 <= dsize) {
        const uint8_t *s = buf + p + 4;
        unsigned elen = s[0];
        if (elen < 8) break;
        if (n == cap) {
            cap *= 2;
            e = tt_xrealloc(e, cap * sizeof *e);
        }
        e[n].fsid = g32(buf + p, le);
        e[n].type = s[1];
        size_t nl = strnlen((const char *)s + 2, elen > 6 ? elen - 6 : 0);
        if (nl >= TT_MAX_NAME) nl = TT_MAX_NAME - 1;
        memcpy(e[n].name, s + 2, nl);
        e[n].name[nl] = 0;
        n++;
        p += (elen + 3) & ~3u;
    }
    free(buf);
    if (dflags == 0x200) { /* meta directory: concatenation of the directories it lists */
        mdent *all = NULL;
        int na = 0;
        for (int i = 0; i < n; i++) {
            if (e[i].type != 4) continue;
            mdent *sub = NULL;
            int ns = 0;
            if (dir_read(m, e[i].fsid, &sub, &ns, depth + 1) || !ns) {
                free(sub);
                continue;
            }
            all = tt_xrealloc(all, (na + ns) * sizeof *all);
            memcpy(all + na, sub, ns * sizeof *sub);
            na += ns;
            free(sub);
        }
        free(e);
        *out = all;
        *count = na;
        return 0;
    }
    *out = e;
    *count = n;
    return 0;
}

uint32_t tt_mfs_resolve(tt_mfs *m, const char *path)
{
    if (path[0] != '/') return (uint32_t)atoi(path);
    uint32_t fsid = m->root_fsid ? m->root_fsid : 1;
    char *dup = strdup(path), *save = NULL;
    for (char *tok = strtok_r(dup, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        mdent *d;
        int n;
        if (dir_read(m, fsid, &d, &n, 0)) {
            free(dup);
            return 0;
        }
        int i;
        for (i = 0; i < n; i++)
            if (!strcmp(d[i].name, tok)) break;
        if (i == n) {
            free(d);
            free(dup);
            return 0;
        }
        fsid = d[i].fsid;
        int type = d[i].type;
        free(d);
        if (type != 4 && strtok_r(NULL, "/", &save)) {
            free(dup);
            return 0;
        }
    }
    free(dup);
    return fsid;
}

/* ------------------------------------------------------------- fs adapter */
void tt_dirents_free(tt_dirent *d)
{
    free(d);
}

static int is_streams_path(const char *p)
{
    return !strncmp(p, "/@streams", 9) && (p[9] == 0 || p[9] == '/');
}

typedef struct {
    tt_dirent *v;
    int n, cap;
    tt_mfs *m;
} slist;
static int stream_cb(const tt_inode *in, void *ud)
{
    slist *l = ud;
    if (in->type != 2 || !in->refcount) return 0;
    uint64_t sz = tt_inode_bytes(in);
    if (sz < 65536) return 0;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = tt_xrealloc(l->v, l->cap * sizeof *l->v);
    }
    tt_dirent *e = &l->v[l->n++];
    memset(e, 0, sizeof *e);
    char title[160];
    if (!tt_mfs_recording_title(l->m, in->fsid, title, sizeof title))
        snprintf(e->name, sizeof e->name, "%s [%u].ty", title, in->fsid);
    else
        snprintf(e->name, sizeof e->name, "%u.ty", in->fsid);
    for (char *c = e->name; *c; c++)
        if (*c == '/' || *c == ':') *c = '-';
    e->size = sz;
    e->id = in->fsid;
    e->kind = 2;
    e->mtime = in->mtime;
    return 0;
}

static uint32_t stream_fsid_from_name(const char *name)
{
    const char *b = strrchr(name, '[');
    if (b) return (uint32_t)strtoul(b + 1, NULL, 10);
    return (uint32_t)strtoul(name, NULL, 10);
}

static int mfs_fs_readdir(tt_fs *f, const char *path, tt_dirent **out, int *n)
{
    tt_mfs *m = f->p;
    *out = NULL;
    *n = 0;
    if (!strcmp(path, "/@streams") || !strcmp(path, "/@streams/")) {
        slist l = {0};
        l.m = m;
        tt_mfs_foreach_inode(m, stream_cb, &l);
        *out = l.v;
        *n = l.n;
        return 0;
    }
    uint32_t fsid = strcmp(path, "/") ? tt_mfs_resolve(m, path) : (m->root_fsid ? m->root_fsid : 1);
    if (!fsid) return -1;
    mdent *d;
    int cnt;
    if (dir_read(m, fsid, &d, &cnt, 0)) return -1;
    int extra = !strcmp(path, "/") ? 1 : 0;
    tt_dirent *o = calloc(cnt + extra + 1, sizeof *o);
    int k = 0;
    if (extra) {
        snprintf(o[k].name, sizeof o[k].name, "@streams");
        o[k].is_dir = 1;
        o[k].kind = 4;
        k++;
    }
    for (int i = 0; i < cnt; i++) {
        tt_inode in;
        snprintf(o[k].name, sizeof o[k].name, "%s", d[i].name);
        o[k].id = d[i].fsid;
        o[k].kind = d[i].type;
        o[k].is_dir = d[i].type == 4;
        if (!tt_mfs_inode(m, d[i].fsid, &in)) {
            o[k].size = tt_inode_bytes(&in);
            o[k].mtime = in.mtime;
        }
        k++;
    }
    free(d);
    *out = o;
    *n = k;
    return 0;
}

static int mfs_fs_stat(tt_fs *f, const char *path, tt_dirent *o)
{
    tt_mfs *m = f->p;
    memset(o, 0, sizeof *o);
    if (!strcmp(path, "/") || !strcmp(path, "/@streams")) {
        o->is_dir = 1;
        o->kind = 4;
        snprintf(o->name, sizeof o->name, "%s", path + 1);
        return 0;
    }
    if (is_streams_path(path)) {
        uint32_t id = stream_fsid_from_name(path + 10);
        tt_inode in;
        if (!id || tt_mfs_inode(m, id, &in) || in.type != 2) return -1;
        o->id = id;
        o->kind = 2;
        o->size = tt_inode_bytes(&in);
        o->mtime = in.mtime;
        snprintf(o->name, sizeof o->name, "%s", path + 10);
        return 0;
    }
    uint32_t fsid = tt_mfs_resolve(m, path);
    tt_inode in;
    if (!fsid || tt_mfs_inode(m, fsid, &in)) return -1;
    const char *b = strrchr(path, '/');
    snprintf(o->name, sizeof o->name, "%s", b ? b + 1 : path);
    o->id = fsid;
    o->kind = in.type;
    o->is_dir = in.type == 4;
    o->size = tt_inode_bytes(&in);
    o->mtime = in.mtime;
    return 0;
}

static int64_t mfs_fs_read(tt_fs *f, const char *path, uint64_t off, void *buf, size_t n)
{
    tt_mfs *m = f->p;
    tt_inode in;
    uint32_t fsid = is_streams_path(path) ? stream_fsid_from_name(path + 10) : tt_mfs_resolve(m, path);
    if (!fsid || tt_mfs_inode(m, fsid, &in)) return -1;
    return tt_mfs_read(m, &in, off, buf, n);
}

static void mfs_fs_cl(tt_fs *f)
{
    if (f->label[0] == '*') tt_mfs_close(f->p); /* owned */
}

tt_fs *tt_mfs_fs(tt_mfs *m, int own)
{
    tt_fs *f = calloc(1, sizeof *f);
    snprintf(f->kind, sizeof f->kind, "mfs");
    snprintf(f->label, sizeof f->label, "%sMFS", own ? "*" : "");
    f->p = m;
    f->readdir = mfs_fs_readdir;
    f->stat = mfs_fs_stat;
    f->read = mfs_fs_read;
    f->cl = mfs_fs_cl;
    return f;
}

/* ------------------------------------------------------------- opening */
static int parse_zone_chain(tt_mfs *m, char *err, size_t el)
{
    int le = m->lsb;
    uint64_t sec, bak, len;
    const uint8_t *h = m->hdr;
    /* zone map pointer inside the volume header (volume_header_32 / _64 in mfstools) */
    if (m->is64) {
        sec = g64(h + 0xd0, le);
        bak = g64(h + 0xd8, le);
        len = g64(h + 0xe0, le);
    } else {
        sec = g32(h + 0xc4, le);
        bak = g32(h + 0xc8, le);
        len = g32(h + 0xcc, le);
    }
    int guard = 0;
    while (sec && len && len < 4096 && guard++ < 256) {
        uint8_t *z = malloc((size_t)len * 512);
        if (!z) return -1;
        if (vol_read(m, sec, z, (size_t)len)) {
            if (!bak || bak == 0xdeadbeef || vol_read(m, bak, z, (size_t)len)) {
                free(z);
                if (m->nzones && m->partial) break; /* the rest lives in partitions this image lacks */
                snprintf(err, el, "zone map unreadable");
                return -1;
            }
        }
        mzone zn;
        uint64_t nsec, nbak, nlen;
        if (m->is64) { /* packed zone_header_64 */
            nsec = g64(z + 16, le);
            nbak = g64(z + 24, le);
            zn.first = g64(z + 40, le);
            zn.size = g64(z + 56, le);
            zn.free = g64(z + 64, le);
            nlen = g32(z + 72, le);
            zn.type = (int)g32(z + 92, le);
        } else {
            nsec = g32(z + 12, le);
            nbak = g32(z + 16, le);
            nlen = g32(z + 20, le);
            zn.type = (int)g32(z + 32, le);
            zn.first = g32(z + 44, le);
            zn.size = g32(z + 52, le);
            zn.free = g32(z + 60, le);
        }
        free(z);
        if (zn.type < 0 || zn.type > 2) {
            snprintf(err, el, "bad zone map type %d", zn.type);
            return -1;
        }
        m->zones = tt_xrealloc(m->zones, (m->nzones + 1) * sizeof *m->zones);
        m->zones[m->nzones++] = zn;
        m->zsize[zn.type] += zn.size;
        m->zfree[zn.type] += zn.free;
        sec = nsec;
        bak = nbak;
        len = nlen;
        if (bak == 0xdeadbeef) break;
    }
    m->inodes = (uint32_t)(m->zsize[0] / 2);
    if (!m->nzones) {
        snprintf(err, el, "no zone maps");
        return -1;
    }
    return 0;
}

static const tt_part *find_part_by_num(tt_disk *d, int num)
{
    for (int i = 0; i < d->nparts; i++)
        if (d->parts[i].num == num) return &d->parts[i];
    return NULL;
}

tt_mfs *tt_mfs_open_disks(tt_disk **disks, int nd, char *err, size_t el)
{
    if (!nd || !disks[0]) return NULL;
    tt_disk *d0 = disks[0];
    tt_mfs *m = calloc(1, sizeof *m);
    m->disks = disks;
    m->ndisks = nd;
    const tt_part *first = NULL;
    for (int i = 0; i < d0->nparts; i++)
        if (!strcmp(d0->parts[i].type, "MFS")) {
            first = &d0->parts[i];
            break;
        }
    if (!first) {
        snprintf(err, el, "no MFS partitions on this disk");
        free(m);
        return NULL;
    }
    m->vols[0].p = first;
    m->vols[0].d = d0;
    m->vols[0].start = 0;
    m->vols[0].sectors = first->sectors & ~(uint64_t)(VOL_ROUND - 1);
    m->nvols = 1;
    if (!m->vols[0].sectors) {
        snprintf(err, el, "MFS partition too small");
        free(m);
        return NULL;
    }
    if (vol_read(m, 0, m->hdr, 1)) {
        snprintf(err, el, "cannot read MFS volume header");
        free(m);
        return NULL;
    }
    uint32_t a = g32(m->hdr, 0), b = g32(m->hdr + 4, 0);
    uint32_t magic;
    /* mfsLSB detection from mfstools: one of the first two words is zero (state) */
    if (a || b) {
        if (a && !b) { /* big endian: state first, magic second? mfstools: magicLSB!=0 && magicMSB==0 -> LSB */
            m->lsb = 1;
            magic = g32(m->hdr, 1);
        } else if (!a && b) {
            m->lsb = 0;
            magic = g32(m->hdr + 4, 0);
        } else {
            snprintf(err, el, "unexpected MFS header state/magic %08x %08x", a, b);
            free(m);
            return NULL;
        }
    } else {
        snprintf(err, el, "blank MFS volume header");
        free(m);
        return NULL;
    }
    m->is64 = (magic & MFS_MAGIC_64BIT) != 0;
    uint32_t base = magic & ~MFS_MAGIC_64BIT;
    if (base != MFS_MAGIC_OK && base != 0x37353033 && base != 0x37353134 && base != 0x37353135 && base != 0x37353136) {
        snprintf(err, el, "not an MFS volume (magic %08x)", magic);
        free(m);
        return NULL;
    }
    m->root_fsid = g32(m->hdr + 0x10, m->lsb);
    const char *names = (const char *)m->hdr + 0x24;
    snprintf(m->names, sizeof m->names, "%.131s", names);
    /* attach the rest of the volume set */
    const char *p = names + strcspn(names, " \t\r\n");
    p += strspn(p, " \t\r\n");
    uint64_t cum = m->vols[0].sectors;
    while (*p && m->nvols < 32) {
        int ds = -1, num = 0;
        if (!strncmp(p, "/dev/hd", 7) || !strncmp(p, "/dev/sd", 7)) {
            ds = p[7] - 'a';
            if (ds == 2) ds = 1; /* mfstools maps hdc to the second drive */
            num = atoi(p + 8);
        }
        if (ds < 0 || ds >= nd || !disks[ds]) {
            snprintf(err, el, "volume set needs another drive (%.*s): pass its image too", (int)strcspn(p, " \t\r\n"),
                     p);
            free(m);
            return NULL;
        }
        const tt_part *pp = find_part_by_num(disks[ds], num);
        /* a backup of an expanded drive can omit later pairs: carry on with what is there (partial) */
        if (!pp || !pp->sectors) {
            if (m->nvols < 2) {
                snprintf(err, el, "partition %d missing on drive %c", num, 'a' + ds);
                free(m);
                return NULL;
            }
            m->partial = 1;
            break;
        }
        mvol *v = &m->vols[m->nvols++];
        v->p = pp;
        v->d = disks[ds];
        v->start = cum;
        v->sectors = pp->sectors & ~(uint64_t)(VOL_ROUND - 1);
        cum += v->sectors;
        p += strcspn(p, " \t\r\n");
        p += strspn(p, " \t\r\n");
    }
    m->total = cum;
    if (parse_zone_chain(m, err, el)) {
        tt_mfs_close(m);
        return NULL;
    }
    return m;
}

tt_mfs *tt_mfs_open(tt_disk *d, char *err, size_t el)
{
    static tt_disk *one[1];
    one[0] = d;
    return tt_mfs_open_disks(one, 1, err, el);
}

tt_mfs *tt_mfs_open_hooks(const tt_mfs_hooks *h, void *ctx)
{
    tt_mfs *m = calloc(1, sizeof *m);
    m->hk = h;
    m->hctx = ctx;
    m->lsb = h->lsb;
    m->is64 = h->is64;
    m->root_fsid = 1;
    return m;
}

void tt_mfs_close(tt_mfs *m)
{
    if (!m) return;
    free(m->zones);
    if (m->ri) {
        free(m->ri->parts);
        free(m->ri->recs);
        free(m->ri->map);
        free(m->ri);
    }
    free(m);
}
int tt_mfs_is64(tt_mfs *m)
{
    return m->is64;
}
int tt_mfs_partial(tt_mfs *m)
{
    return m->partial;
}
int tt_mfs_lsb(tt_mfs *m)
{
    return m->lsb;
}
uint64_t tt_mfs_sectors(tt_mfs *m, int t)
{
    return t >= 0 && t < 3 ? m->zsize[t] : 0;
}
uint64_t tt_mfs_free(tt_mfs *m, int t)
{
    return t >= 0 && t < 3 ? m->zfree[t] : 0;
}
const char *tt_mfs_volumes(tt_mfs *m)
{
    return m->names;
}

/* ---------------------------------------------------- MFS database objects
 * A db inode holds an 8 byte header (u32, u32 length) and then sub-objects: u16 length, u16 length,
 * u16 type, u16 flags, u16, u16, u32 id, followed by attributes (u8 valuetype<<5, u8 id, u16 length
 * including these 4 bytes, data padded to 4). Type ids and attribute ids come from the MFS schema
 * (jmfs schema): Recording 14, Showing 7, Program 3, RecordingPart 39. */
enum { OT_PROGRAM = 3, OT_SHOWING = 7, OT_RECORDING = 14, OT_PART = 39 };

static const uint8_t *attr_find(const uint8_t *a, const uint8_t *end, int id, int le, size_t *len)
{
    while (a + 4 <= end) {
        unsigned l = g16(a + 2, le);
        if (l < 4 || a + l > end) break;
        if (a[1] == id) {
            *len = l - 4;
            return a + 4;
        }
        a += (l + 3) & ~3u;
    }
    return NULL;
}
typedef int (*sub_cb)(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *attrs, const uint8_t *end);
static void db_walk(const uint8_t *b, size_t n, uint32_t fsid, int le, sub_cb cb, void *ud)
{
    if (n < 24) return;
    size_t total = g32(b + 4, le);
    if (total > n || total < 24) total = n;
    size_t pos = 8;
    while (pos + 16 <= total) {
        unsigned sl = g16(b + pos, le);
        if (sl < 16 || pos + sl > total) break;
        if (cb(ud, fsid, g16(b + pos + 4, le), g32(b + pos + 12, le), b + pos + 16, b + pos + sl)) return;
        pos += (sl + 3) & ~3u;
    }
}
static int idx_cb(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *a, const uint8_t *end)
{
    tt_mfs *m = ud;
    struct recidx *r = m->ri;
    int le = m->lsb;
    size_t l;
    if (type == OT_PART) {
        const uint8_t *f = attr_find(a, end, 18, le, &l);
        if (f && l >= 4) {
            if (r->np == r->cp) {
                r->cp = r->cp ? r->cp * 2 : 256;
                r->parts = tt_xrealloc(r->parts, r->cp * sizeof *r->parts);
            }
            r->parts[r->np].fsid = fsid;
            r->parts[r->np].id = id;
            r->parts[r->np].file = g32(f, le);
            r->np++;
        }
    } else if (type == OT_RECORDING) {
        if (r->nr == r->cr) {
            r->cr = r->cr ? r->cr * 2 : 128;
            r->recs = tt_xrealloc(r->recs, r->cr * sizeof *r->recs);
        }
        rrec *x = &r->recs[r->nr++];
        memset(x, 0, sizeof *x);
        x->fsid = fsid;
        x->id = id;
        const uint8_t *v = attr_find(a, end, 17, le, &l);
        if (v && l >= 8) {
            x->show_fsid = g32(v, le);
            x->show_id = g32(v + 4, le);
        }
        v = attr_find(a, end, 34, le, &l);
        for (size_t o = 0; v && o + 8 <= l && x->nparts < 8; o += 8) {
            x->pf[x->nparts] = g32(v + o, le);
            x->pid[x->nparts] = g32(v + o + 4, le);
            x->nparts++;
        }
    }
    return 0;
}
static int idx_inode(const tt_inode *in, void *ud)
{
    tt_mfs *m = ud;
    if (in->type != 8) return 0;
    uint64_t sz = tt_inode_bytes(in);
    if (sz < 24 || sz > 1 << 20) return 0;
    uint8_t *b = malloc((size_t)sz);
    if (b && tt_mfs_read(m, in, 0, b, (size_t)sz) == (int64_t)sz) db_walk(b, (size_t)sz, in->fsid, m->lsb, idx_cb, m);
    free(b);
    return 0;
}
typedef struct {
    uint32_t want_id;
    unsigned want_type;
    const uint8_t *a, *end;
    uint8_t *buf;
} subfind;
static int sub_cb_find(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *a, const uint8_t *end)
{
    subfind *f = ud;
    (void)fsid;
    if (f->want_id == 0xffffffffu ? type != f->want_type : id != f->want_id) return 0;
    f->a = a;
    f->end = end;
    return 1;
}
/* load object (fsid, subid) and return its attribute area; caller frees *bufp */
static int load_sub(tt_mfs *m, uint32_t fsid, uint32_t subid, unsigned type, uint8_t **bufp, const uint8_t **a,
                    const uint8_t **end)
{
    tt_inode in;
    if (tt_mfs_inode(m, fsid, &in) || in.type != 8) return -1;
    uint64_t sz = tt_inode_bytes(&in);
    if (sz < 24 || sz > 1 << 20) return -1;
    uint8_t *b = malloc((size_t)sz);
    if (!b || tt_mfs_read(m, &in, 0, b, (size_t)sz) != (int64_t)sz) {
        free(b);
        return -1;
    }
    subfind f = {subid, type, NULL, NULL, b};
    db_walk(b, (size_t)sz, fsid, m->lsb, sub_cb_find, &f);
    if (!f.a) {
        free(b);
        return -1;
    }
    *bufp = b;
    *a = f.a;
    *end = f.end;
    return 0;
}
static int get_str(const uint8_t *a, const uint8_t *end, int id, int le, char *out, size_t n)
{
    size_t l;
    const uint8_t *v = attr_find(a, end, id, le, &l);
    if (!v) return -1;
    size_t k = 0;
    while (k < l && k + 1 < n && v[k]) {
        out[k] = (char)v[k];
        k++;
    }
    out[k] = 0;
    return 0;
}

typedef struct {
    uint32_t fsid, id;
    int rec;
} pref_t;
static int pref_cmp(const void *a, const void *b)
{
    const uint32_t *x = a, *y = b;
    return x[0] != y[0] ? (x[0] < y[0] ? -1 : 1) : x[1] != y[1] ? (x[1] < y[1] ? -1 : 1) : 0;
}
static int rmap_cmp(const void *a, const void *b)
{
    uint32_t x = ((const rmap *)a)->file, y = ((const rmap *)b)->file;
    return x < y ? -1 : x > y;
}

int tt_mfs_recording_title(tt_mfs *m, uint32_t stream_fsid, char *title, size_t n)
{
    if (m->hk || !n) return -1;
    if (!m->ri) {
        m->ri = calloc(1, sizeof *m->ri);
        /* recordings are listed under /Recording/...: index just those, a full inode scan is far slower */
        static const char *dirs[] = {"/Recording/Active", "/Recording/Complete", "/Recording/NowShowing",
                                     "/Recording/InProgress", "/Recording/ByUser"};
        for (size_t k = 0; k < sizeof dirs / sizeof *dirs; k++) {
            uint32_t df = tt_mfs_resolve(m, dirs[k]);
            mdent *de;
            int dc;
            if (!df || dir_read(m, df, &de, &dc, 0)) continue;
            for (int q = 0; q < dc; q++) {
                tt_inode in;
                if (!tt_mfs_inode(m, de[q].fsid, &in)) idx_inode(&in, m);
            }
            free(de);
        }
    }
    struct recidx *r = m->ri;
    if (!r->map) {
        /* resolve every recording's parts to stream ids once, then binary search */
        r->map = malloc((size_t)(r->np + 1) * sizeof *r->map);
        typedef struct {
            uint32_t fsid, id;
            int rec;
        } pref;
        size_t cnt = 0, cap = 0;
        pref *pr = NULL;
        for (int i = 0; i < r->nr; i++)
            for (uint32_t k = 0; k < r->recs[i].nparts; k++) {
                if (cnt == cap) {
                    cap = cap ? cap * 2 : 256;
                    pr = tt_xrealloc(pr, cap * sizeof *pr);
                }
                pr[cnt].fsid = r->recs[i].pf[k];
                pr[cnt].id = r->recs[i].pid[k];
                pr[cnt++].rec = i;
            }
        qsort(pr, cnt, sizeof *pr, pref_cmp);
        for (int j = 0; j < r->np; j++) {
            pref key = {r->parts[j].fsid, r->parts[j].id, 0};
            pref *h = bsearch(&key, pr, cnt, sizeof *pr, pref_cmp);
            if (h) {
                r->map[r->nm].file = r->parts[j].file;
                r->map[r->nm++].rec = h->rec;
            }
        }
        free(pr);
        qsort(r->map, (size_t)r->nm, sizeof *r->map, rmap_cmp);
    }
    {
        rmap key = {stream_fsid, 0}, *f = bsearch(&key, r->map, (size_t)r->nm, sizeof *r->map, rmap_cmp);
        if (!f) return -1;
        rrec *x = &r->recs[f->rec];
        uint8_t *b1 = NULL, *b2 = NULL;
        const uint8_t *a, *e;
        char t[200] = "", ep[200] = "";
        if (!load_sub(m, x->show_fsid, x->show_id, OT_SHOWING, &b1, &a, &e)) {
            size_t l;
            const uint8_t *pr = attr_find(a, e, 16, m->lsb, &l);
            if (pr && l >= 8) {
                uint32_t pf = g32(pr, m->lsb), pid = g32(pr + 4, m->lsb);
                if (!load_sub(m, pf, pid, OT_PROGRAM, &b2, &a, &e)) {
                    get_str(a, e, 17, m->lsb, t, sizeof t);
                    get_str(a, e, 29, m->lsb, ep, sizeof ep);
                }
            }
        }
        free(b1);
        free(b2);
        if (!t[0]) return -1;
        if (ep[0])
            snprintf(title, n, "%s - %s", t, ep);
        else
            snprintf(title, n, "%s", t);
        return 0;
    }
}
static const char *xname(unsigned type, unsigned attr);
static const char *xtype(unsigned type);
typedef struct {
    char *out;
    size_t n, w;
    int le;
} dump_ctx;

static void dump_put(dump_ctx *c, const char *fmt, ...)
{
    if (c->w + 1 >= c->n) return;
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(c->out + c->w, c->n - c->w, fmt, ap);
    va_end(ap);
    if (r > 0) c->w += (size_t)r < c->n - c->w ? (size_t)r : c->n - c->w - 1;
}

/* attribute: u8 value type in the top two bits (int, string, object, file), u8 id, u16 length including these 4 */
static int dump_cb(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *a, const uint8_t *end)
{
    dump_ctx *c = ud;
    dump_put(c, "object %u/%u type %u %s\n", fsid, id, type, xtype(type) ? xtype(type) : "");
    while (a + 4 <= end) {
        unsigned l = g16(a + 2, c->le);
        if (l < 4 || a + l > end) break;
        unsigned vt = a[0] >> 6;
        const uint8_t *v = a + 4;
        size_t vl = l - 4;
        dump_put(c, "  %u %s %s:", a[1], xname(type, a[1]) ? xname(type, a[1]) : "",
                 vt == 0   ? "int"
                 : vt == 1 ? "string"
                 : vt == 2 ? "object"
                           : "file");
        if (vt == 1) {
            for (size_t i = 0; i < vl && v[i];) {
                size_t k = 0;
                while (i + k < vl && v[i + k])
                    k++;
                dump_put(c, " \"");
                for (size_t j = 0; j < k; j++)
                    dump_put(c, "%c", v[i + j] >= 32 && v[i + j] < 127 ? v[i + j] : '?');
                dump_put(c, "\"");
                i += k + 1;
            }
        } else if (vt == 2) {
            for (size_t i = 0; i + 8 <= vl; i += 8)
                dump_put(c, " %u/%u", g32(v + i, c->le), g32(v + i + 4, c->le));
        } else {
            for (size_t i = 0; i + 4 <= vl; i += 4)
                dump_put(c, " %d", (int)g32(v + i, c->le));
        }
        dump_put(c, "\n");
        a += (l + 3) & ~3u;
    }
    return 0;
}

int tt_mfs_dump_object(tt_mfs *m, uint32_t fsid, char *out, size_t n)
{
    if (!n) return -1;
    out[0] = 0;
    tt_inode in;
    if (tt_mfs_inode(m, fsid, &in) || in.type != 8) return -1;
    uint64_t sz = tt_inode_bytes(&in);
    if (sz < 24 || sz > 1 << 20) return -1;
    uint8_t *b = malloc((size_t)sz);
    if (!b || tt_mfs_read(m, &in, 0, b, (size_t)sz) != (int64_t)sz) {
        free(b);
        return -1;
    }
    dump_ctx c = {out, n, 0, m->lsb};
    db_walk(b, (size_t)sz, fsid, m->lsb, dump_cb, &c);
    free(b);
    return 0;
}

int tt_mfs_nzones(tt_mfs *m)
{
    return m->nzones;
}
int tt_mfs_zone_info(tt_mfs *m, int i, int *type, uint64_t *first, uint64_t *size, uint64_t *fr)
{
    if (i < 0 || i >= m->nzones) return -1;
    *type = m->zones[i].type;
    *first = m->zones[i].first;
    *size = m->zones[i].size;
    *fr = m->zones[i].free;
    return 0;
}
uint64_t tt_mfs_total_sectors(tt_mfs *m)
{
    return m->total;
}
int tt_mfs_header(tt_mfs *m, uint8_t out[512])
{
    memcpy(out, m->hdr, 512);
    return 0;
}
int tt_mfs_vol_read(tt_mfs *m, uint64_t sec, void *buf, size_t nsec)
{
    return vol_read(m, sec, buf, nsec);
}
/* the i-th zone map's own fields, as the v3 backup zone table keeps them */
int tt_mfs_zone_table(tt_mfs *m, int i, uint32_t *len, uint32_t *type, uint32_t *stamp, uint32_t *minalloc,
                      uint64_t *size)
{
    int le = m->lsb, is64 = m->is64;
    uint64_t sec, bak, l;
    if (is64) {
        sec = g64(m->hdr + 0xd0, le);
        bak = g64(m->hdr + 0xd8, le);
        l = g64(m->hdr + 0xe0, le);
    } else {
        sec = g32(m->hdr + 0xc4, le);
        bak = g32(m->hdr + 0xc8, le);
        l = g32(m->hdr + 0xcc, le);
    }
    for (int k = 0; sec && l && l < 4096 && k < 256; k++) {
        uint8_t *z = malloc((size_t)l * 512);
        if (!z) return -1;
        if (vol_read(m, sec, z, (size_t)l) && (!bak || bak == 0xdeadbeef || vol_read(m, bak, z, (size_t)l))) {
            free(z);
            return -1;
        }
        uint64_t nsec, nbak, nlen;
        if (is64) {
            nsec = g64(z + 16, le);
            nbak = g64(z + 24, le);
            nlen = g32(z + 72, le);
        } else {
            nsec = g32(z + 12, le);
            nbak = g32(z + 16, le);
            nlen = g32(z + 20, le);
        }
        if (k == i) {
            *len = (uint32_t)l;
            if (is64) {
                *type = g32(z + 92, le);
                *stamp = g32(z + 88, le);
                *minalloc = g32(z + 80, le);
                *size = g64(z + 56, le);
            } else {
                *type = g32(z + 32, le);
                *stamp = g32(z + 36, le);
                *minalloc = g32(z + 56, le);
                *size = g32(z + 52, le);
            }
            free(z);
            return 0;
        }
        free(z);
        sec = nsec;
        bak = nbak;
        l = nlen;
        if (bak == 0xdeadbeef) break;
    }
    return -1;
}
int tt_mfs_nvols(tt_mfs *m)
{
    return m->nvols;
}
int tt_mfs_vol_info(tt_mfs *m, int i, int *partno, uint64_t *start, uint64_t *sectors)
{
    if (i < 0 || i >= m->nvols) return -1;
    *partno = m->vols[i].p->num;
    *start = m->vols[i].start;
    *sectors = m->vols[i].sectors;
    return 0;
}
int tt_mfs_runs(tt_mfs *m, const tt_inode *in, int (*cb)(uint64_t, uint64_t, void *), void *ud)
{
    if (m->hk || (in->flags & (INODE_DATA | INODE_DATA2))) return 0;
    for (uint32_t i = 0; i < in->numblocks; i++) {
        uint64_t rs, rc;
        if (m->is64) {
            if (0x3c + (size_t)(i + 1) * 12 > 512) break;
            const uint8_t *e = in->raw + 0x3c + (size_t)i * 12;
            rs = gsec64(e, m->lsb);
            rc = g32(e + 8, m->lsb);
        } else {
            if (0x3c + (size_t)(i + 1) * 8 > 512) break;
            const uint8_t *e = in->raw + 0x3c + (size_t)i * 8;
            rs = g32(e, m->lsb);
            rc = g32(e + 4, m->lsb);
        }
        if (cb(rs, rc, ud)) return 1;
    }
    return 0;
}

/* ======================================================================
 * Adding volumes: a port of mfstools' mfs_new_zone_map / mfs_add_volume_pair (32-bit big-endian
 * volumes only: Series 1, 2, 3 and TiVo HD). Checksums are verified against real volumes by
 * tt_mfs_verify() before and after.
 * ==================================================================== */
static uint32_t crc_tab[256];
static void crc_init(void)
{
    if (crc_tab[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
}
/* MFS checksum over data[0..size) with the 32-bit word at byte offset `off` standing in as 0xdeadf00d */
static uint32_t mfs_crc(const uint8_t *data, size_t size, size_t off, int le)
{
    static const uint8_t be_pat[4] = {0xde, 0xad, 0xf0, 0x0d}, le_pat[4] = {0x0d, 0xf0, 0xad, 0xde};
    const uint8_t *pat = le ? le_pat : be_pat;
    uint32_t c = 0;
    crc_init();
    for (size_t i = 0; i < size; i++) {
        uint8_t b = (i >= off && i < off + 4) ? pat[i - off] : data[i];
        c = crc_tab[(c ^ b) & 0xff] ^ ((c >> 8) & 0x00FFFFFF);
    }
    return c;
}
static void p32(uint8_t *p, uint32_t v, int le)
{
    if (le) {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        p[2] = (uint8_t)(v >> 16);
        p[3] = (uint8_t)(v >> 24);
    } else {
        p[0] = (uint8_t)(v >> 24);
        p[1] = (uint8_t)(v >> 16);
        p[2] = (uint8_t)(v >> 8);
        p[3] = (uint8_t)v;
    }
}
static void p64(uint8_t *p, uint64_t v, int le)
{
    if (le) {
        p32(p, (uint32_t)v, 1);
        p32(p + 4, (uint32_t)(v >> 32), 1);
    } else {
        p32(p, (uint32_t)(v >> 32), 0);
        p32(p + 4, (uint32_t)v, 0);
    }
}
static int crc_ok(const uint8_t *d, size_t size, size_t off, int le)
{
    return g32(d + off, le) == mfs_crc(d, size, off, le);
}
static void crc_set(uint8_t *d, size_t size, size_t off, int le)
{
    p32(d + off, mfs_crc(d, size, off, le), le);
}

#define VH32_SIZE 232
#define ZH32_SIZE 72
#define VH64_SIZE 280
#define ZH64_SIZE 108

static int vol_write(tt_mfs *m, uint64_t sec, const void *buf, size_t nsec)
{
    const uint8_t *b = buf;
    while (nsec) {
        int i;
        for (i = 0; i < m->nvols; i++)
            if (sec >= m->vols[i].start && sec < m->vols[i].start + m->vols[i].sectors) break;
        if (i == m->nvols) return -1;
        mvol *v = &m->vols[i];
        uint64_t rel = sec - v->start, n = v->sectors - rel;
        if (n > nsec) n = nsec;
        if (tt_part_write(v->d, v->p, rel, b, (size_t)n)) return -1;
        b += n * 512;
        sec += n;
        nsec -= (size_t)n;
    }
    return 0;
}

/* Check the volume header and every zone map checksum. Returns the number of bad ones, -1 if unsupported. */
int tt_mfs_verify(tt_mfs *m, char *msg, size_t n)
{
    int bad = 0, le = m->lsb;
    size_t vh = m->is64 ? 280 : VH32_SIZE, zoff = m->is64 ? 96 : 40;
    if (!crc_ok(m->hdr, vh, 8, le)) {
        bad++;
        snprintf(msg, n, "volume header checksum mismatch");
    }
    uint64_t sec, len;
    if (m->is64) {
        sec = g64(m->hdr + 0xd0, le);
        len = g64(m->hdr + 0xe0, le);
    } else {
        sec = g32(m->hdr + 0xc4, le);
        len = g32(m->hdr + 0xcc, le);
    }
    int idx = 0;
    while (sec && len && len < 4096 && idx < 256) {
        uint8_t *z = malloc((size_t)len * 512);
        if (vol_read(m, sec, z, (size_t)len)) {
            free(z);
            if (m->partial && idx) {
                if (!bad)
                    snprintf(msg, n,
                             "%d zone map checksums are correct; the rest are in partitions missing from this image",
                             idx);
                return bad;
            }
            snprintf(msg, n, "zone map %d unreadable", idx);
            return bad + 1;
        }
        if (!crc_ok(z, (size_t)len * 512, zoff, le)) {
            bad++;
            snprintf(msg, n, "zone map %d checksum mismatch", idx);
        }
        if (m->is64) {
            sec = g64(z + 16, le);
            len = g32(z + 72, le);
        } else {
            sec = g32(z + 12, le);
            len = g32(z + 20, le);
        }
        free(z);
        idx++;
    }
    if (!bad) snprintf(msg, n, "volume header and %d zone map checksums are correct", idx);
    return bad;
}

static int zone_map_bytes(uint64_t blocks, int is64)
{
    int order = 0;
    while ((1ULL << order) < blocks)
        order++;
    order++;
    int size = 4 + 28 + (is64 ? ZH64_SIZE : ZH32_SIZE);
    size += (16 + 8) *
            order; /* as mfstools: sizeof(bitmap_header)+sizeof(pointer) on a 64-bit host; never smaller than needed */
    for (int o = order; o--;)
        size += (int)((((1ULL << o) + 57) / 32) * 4);
    return size;
}

/* Build a fresh zone map into buf (zone_bytes rounded up to sectors); returns sectors used. */
static int new_zone_map(uint8_t *buf, int zsectors, uint32_t sector, uint32_t backup, uint32_t first, uint32_t size,
                        uint32_t minalloc, uint32_t type, uint32_t logstamp, uint32_t fsmem_base, int le)
{
    uint32_t blocks = size / minalloc;
    size -= size % minalloc;
    memset(buf, 0xaa, (size_t)zsectors * 512);
    int order = 0;
    while ((1u << order) < blocks)
        order++;
    order++;
    p32(buf + 0, sector, le);
    p32(buf + 4, backup, le);
    p32(buf + 8, (uint32_t)zsectors, le);
    p32(buf + 12, 0, le);
    p32(buf + 16, 0, le);
    p32(buf + 20, 0, le);
    p32(buf + 24, 0, le);
    p32(buf + 28, 0, le);
    p32(buf + 32, type, le);
    p32(buf + 36, logstamp, le);
    p32(buf + 40, 0xdeadf00d, le);
    p32(buf + 44, first, le);
    p32(buf + 48, first + size - 1, le);
    p32(buf + 52, size, le);
    p32(buf + 56, minalloc, le);
    p32(buf + 60, size, le);
    p32(buf + 64, 0, le);
    p32(buf + 68, (uint32_t)order, le);
    uint8_t *ptrs = buf + ZH32_SIZE;
    uint8_t *cur = ptrs + 4 * order;
    int ord = order;
    for (int loop = 0; ord-- > 0; loop++, blocks /= 2) {
        uint32_t nbits = 1u << ord, nints = (nbits + 31) / 32;
        p32(ptrs + 4 * loop, fsmem_base + (uint32_t)(cur - buf), le);
        p32(cur + 0, nbits, le);
        p32(cur + 12, nints, le);
        memset(cur + 16, 0, (size_t)nints * 4);
        if (blocks & 1) {
            p32(cur + 4, 1, le);
            p32(cur + 16 + 4 * ((blocks - 1) / 32), 1u << (31 - (blocks - 1) % 32), le);
        } else
            p32(cur + 4, 0, le);
        p32(cur + 8, 0, le);
        cur += 16 + (size_t)((nbits + 57) / 32) * 4;
    }
    crc_set(buf, (size_t)zsectors * 512, 40, le);
    return zsectors;
}

/* The 64-bit (Roamio and later) zone map: packed zone_header_64, same bitmap pyramid as the 32-bit one. */
static int new_zone_map64(uint8_t *buf, int zsectors, uint64_t sector, uint64_t backup, uint64_t first, uint64_t size,
                          uint32_t minalloc, uint32_t type, uint32_t logstamp, uint32_t fsmem_base, int le)
{
    uint64_t blocks = size / minalloc;
    size -= size % minalloc;
    memset(buf, 0xaa, (size_t)zsectors * 512);
    int order = 0;
    while ((1ULL << order) < blocks)
        order++;
    order++;
    p64(buf + 0, sector, le);
    p64(buf + 8, backup, le);
    p64(buf + 16, 0, le);
    p64(buf + 24, 0, le);
    p64(buf + 32, 0, le);
    p64(buf + 40, first, le);
    p64(buf + 48, first + size - 1, le);
    p64(buf + 56, size, le);
    p64(buf + 64, size, le);
    p32(buf + 72, 0, le);
    p32(buf + 76, (uint32_t)zsectors, le);
    p32(buf + 80, minalloc, le);
    p32(buf + 84, 0, le);
    p32(buf + 88, logstamp, le);
    p32(buf + 92, type, le);
    p32(buf + 96, 0xdeadf00d, le);
    p32(buf + 100, 0, le);
    p32(buf + 104, (uint32_t)order, le);
    uint8_t *ptrs = buf + ZH64_SIZE;
    uint8_t *cur = ptrs + 4 * order;
    int ord = order;
    for (int loop = 0; ord-- > 0; loop++, blocks /= 2) {
        uint64_t nbits = 1ULL << ord, nints = (nbits + 31) / 32;
        p32(ptrs + 4 * loop, fsmem_base + (uint32_t)(cur - buf), le);
        p32(cur + 0, (uint32_t)nbits, le);
        p32(cur + 12, (uint32_t)nints, le);
        memset(cur + 16, 0, (size_t)nints * 4);
        if (blocks & 1) {
            p32(cur + 4, 1, le);
            p32(cur + 16 + 4 * ((blocks - 1) / 32), 1u << (31 - (blocks - 1) % 32), le);
        } else
            p32(cur + 4, 0, le);
        p32(cur + 8, 0, le);
        cur += 16 + (size_t)((nbits + 57) / 32) * 4;
    }
    crc_set(buf, (size_t)zsectors * 512, 96, le);
    return zsectors;
}

/* ---- free space pyramid ----
 * Each level L of a zone map holds one bit per 2^L blocks. A bit is set when that whole chunk is free and its buddy
 * chunk is not (or does not exist); a chunk whose buddy is free too is represented one level up. Bits are numbered MSB
 * first inside each word. */
static uint8_t *zone_levels(uint8_t *buf, int is64, int le, uint32_t *order_out)
{
    uint32_t order = g32(buf + (is64 ? 104 : 68), le);
    *order_out = order;
    return buf + (is64 ? ZH64_SIZE : ZH32_SIZE) + 4 * order;
}

/* Rewrite the pyramid from per-block used flags (NULL: all free). Returns the number of free blocks. */
static uint64_t zone_set_pyramid(uint8_t *buf, int is64, int le, uint64_t blocks, const uint8_t *used)
{
    uint32_t order;
    uint8_t *cur = zone_levels(buf, is64, le, &order);
    uint8_t *fl = malloc(blocks ? (size_t)blocks : 1);
    uint64_t freeb = 0;
    if (!fl) return 0;
    for (uint64_t i = 0; i < blocks; i++) {
        fl[i] = !(used && used[i]);
        freeb += fl[i];
    }
    uint64_t n = blocks;
    for (uint32_t L = 0; L < order; L++) {
        uint32_t nbits = g32(cur, le), nints = g32(cur + 12, le), cnt = 0;
        memset(cur + 16, 0, (size_t)nints * 4);
        for (uint64_t i = 0; i < n && i < nbits; i++) {
            if (!fl[i]) continue;
            if ((i ^ 1) < n && fl[i ^ 1]) continue; /* merged into the next level */
            uint8_t *w = cur + 16 + 4 * (i / 32);
            p32(w, g32(w, le) | 1u << (31 - i % 32), le);
            cnt++;
        }
        p32(cur + 4, cnt, le);
        p32(cur + 8, 0, le);
        for (uint64_t i = 0; i < n / 2; i++)
            fl[i] = fl[2 * i] && fl[2 * i + 1];
        n /= 2;
        cur += 16 + (size_t)((nbits + 57) / 32) * 4;
    }
    free(fl);
    return freeb;
}

/* Inverse: which blocks are used according to the pyramid. */
static void zone_get_used(const uint8_t *buf, int is64, int le, uint64_t blocks, uint8_t *used)
{
    uint32_t order;
    const uint8_t *cur = zone_levels((uint8_t *)buf, is64, le, &order);
    memset(used, 1, (size_t)blocks);
    for (uint32_t L = 0; L < order; L++) {
        uint32_t nbits = g32(cur, le);
        for (uint64_t i = 0; i < nbits; i++) {
            if (!(g32(cur + 16 + 4 * (i / 32), le) & 1u << (31 - i % 32))) continue;
            for (uint64_t b = i << L; b < (i + 1) << L && b < blocks; b++)
                used[b] = 0;
        }
        cur += 16 + (size_t)((nbits + 57) / 32) * 4;
    }
}

int tt_zone_map_bytes(uint64_t blocks, int is64)
{
    return zone_map_bytes(blocks, is64);
}

/* A complete zone map for the backup restore path: layout, chain to the next zone map, and free space from `used`. */
int tt_zone_build(uint8_t *buf, int zsectors, int is64, int le, uint64_t sector, uint64_t backup, uint64_t first,
                  uint64_t size, uint32_t minalloc, uint32_t type, uint32_t logstamp, uint32_t fsmem_base,
                  const uint8_t *used, uint64_t nsec, uint64_t nbak, uint32_t nlen, uint64_t nsize, uint32_t nmin)
{
    if (!minalloc || !size) return -1;
    { /* the map must hold the header, the pointer table and every level of the pyramid */
        uint64_t blocks = size / minalloc;
        int order = 0;
        while ((1ULL << order) < blocks)
            order++;
        order++;
        size_t need = (is64 ? ZH64_SIZE : ZH32_SIZE) + 4 * (size_t)order;
        for (int o = order; o--;)
            need += 16 + (size_t)((((1ULL << o) + 57) / 32) * 4);
        if ((size_t)zsectors * 512 < need) return -1;
    }
    if (is64)
        new_zone_map64(buf, zsectors, sector, backup, first, size, minalloc, type, logstamp, fsmem_base, le);
    else
        new_zone_map(buf, zsectors, (uint32_t)sector, (uint32_t)backup, (uint32_t)first, (uint32_t)size, minalloc, type,
                     logstamp, fsmem_base, le);
    uint64_t freeb = zone_set_pyramid(buf, is64, le, size / minalloc, used);
    if (is64) {
        p64(buf + 64, freeb * minalloc, le);
        p64(buf + 16, nsec, le);
        p64(buf + 24, nbak, le);
        p64(buf + 32, nsize, le);
        p32(buf + 72, nlen, le);
        p32(buf + 84, nmin, le);
        crc_set(buf, (size_t)zsectors * 512, 96, le);
    } else {
        p32(buf + 60, (uint32_t)(freeb * minalloc), le);
        p32(buf + 12, (uint32_t)nsec, le);
        p32(buf + 16, (uint32_t)nbak, le);
        p32(buf + 20, nlen, le);
        p32(buf + 24, (uint32_t)nsize, le);
        p32(buf + 28, nmin, le);
        crc_set(buf, (size_t)zsectors * 512, 40, le);
    }
    return 0;
}

/* Self-test on a real volume: decode every zone map's free space, rebuild the map from it and compare byte for byte
 * (apart from the per-level search hints, which are run-time state). Returns the number of maps that differ. */
int tt_mfs_zone_rebuild_test(tt_mfs *m, char *msg, size_t n)
{
    int is64 = m->is64, le = m->lsb;
    if (!is64 && le) {
        snprintf(msg, n, "not for little-endian 32-bit volumes");
        return -1;
    }
    uint64_t sec, len;
    if (is64) {
        sec = g64(m->hdr + 0xd0, le);
        len = g64(m->hdr + 0xe0, le);
    } else {
        sec = g32(m->hdr + 0xc4, 0);
        len = g32(m->hdr + 0xcc, 0);
    }
    int idx = 0, bad = 0;
    while (sec && len && len < 4096 && idx < 256) {
        size_t zb = (size_t)len * 512;
        uint8_t *z = malloc(zb), *r = calloc(1, zb);
        if (!z || !r || vol_read(m, sec, z, (size_t)len)) {
            free(z);
            free(r);
            break;
        }
        uint64_t bak, first, size, nsec, nbak, nsize;
        uint32_t minalloc, type, stamp, nlen, nmin;
        if (is64) {
            bak = g64(z + 8, le);
            nsec = g64(z + 16, le);
            nbak = g64(z + 24, le);
            nsize = g64(z + 32, le);
            first = g64(z + 40, le);
            size = g64(z + 56, le);
            nlen = g32(z + 72, le);
            minalloc = g32(z + 80, le);
            nmin = g32(z + 84, le);
            stamp = g32(z + 88, le);
            type = g32(z + 92, le);
        } else {
            bak = g32(z + 4, 0);
            nsec = g32(z + 12, 0);
            nbak = g32(z + 16, 0);
            nlen = g32(z + 20, 0);
            nsize = g32(z + 24, 0);
            nmin = g32(z + 28, 0);
            type = g32(z + 32, 0);
            stamp = g32(z + 36, 0);
            first = g32(z + 44, 0);
            size = g32(z + 52, 0);
            minalloc = g32(z + 56, 0);
        }
        uint64_t blocks = minalloc ? size / minalloc : 0;
        uint8_t *used = calloc(blocks ? (size_t)blocks : 1, 1);
        if (!used) {
            free(z);
            free(r);
            break;
        }
        zone_get_used(z, is64, le, blocks, used);
        uint32_t order, ro;
        uint8_t *lv = zone_levels(z, is64, le, &order);
        size_t zh = is64 ? ZH64_SIZE : ZH32_SIZE;
        uint32_t base = g32(z + zh, le) - (uint32_t)(zh + order * 4);
        int same = 0;
        if (!tt_zone_build(r, (int)len, is64, le, sec, bak, first, size, minalloc, type, stamp, base, used, nsec, nbak,
                           nlen, nsize, nmin)) {
            uint8_t *rl = zone_levels(r, is64, le, &ro);
            size_t off = 0;
            for (uint32_t L = 0; L < order; L++) { /* copy the hints over, then compare */
                uint32_t nbits = g32(lv + off, le), nints = g32(lv + off + 12, le), words = (nbits + 57) / 32;
                memcpy(rl + off + 8, lv + off + 8, 4);
                if (words > nints)
                    memcpy(rl + off + 16 + (size_t)nints * 4, lv + off + 16 + (size_t)nints * 4,
                           (size_t)(words - nints) * 4); /* guard filler */
                off += 16 + (size_t)words * 4;
            }
            size_t used_bytes = (size_t)(lv - z) + off;
            if (used_bytes < zb)
                memcpy(r + used_bytes, z + used_bytes, zb - used_bytes); /* filler after the last level */
            crc_set(r, zb, is64 ? 96 : 40, le);
            same = !memcmp(z, r, zb);
        }
        if (!same) {
            size_t k = 0;
            while (k < zb && z[k] == r[k])
                k++;
            bad++;
            snprintf(msg, n,
                     "zone map %d (type %u) does not rebuild identically (first difference at byte %zu: %02x vs %02x)",
                     idx, type, k, k < zb ? z[k] : 0, k < zb ? r[k] : 0);
            {
                size_t e = snprintf(msg + strlen(msg), n - strlen(msg), " real:");
                for (size_t q = k > 8 ? k - 8 : 0; q < k + 24 && q < zb && e + 4 < n; q++)
                    snprintf(msg + strlen(msg), n - strlen(msg), " %02x", z[q]);
                snprintf(msg + strlen(msg), n - strlen(msg), " mine:");
                for (size_t q = k > 8 ? k - 8 : 0; q < k + 24 && q < zb; q++)
                    snprintf(msg + strlen(msg), n - strlen(msg), " %02x", r[q]);
            }
        }
        free(used);
        free(z);
        free(r);
        sec = nsec;
        len = nlen;
        idx++;
    }
    if (!bad) snprintf(msg, n, "%d zone maps rebuild byte for byte from their free space", idx);
    return bad;
}

int tt_mfs_add_pair(tt_disk *d, int app_num, int media_num, unsigned minalloc, int dry, char *err, size_t el)
{
    if (!minalloc) minalloc = 0x800;
    tt_mfs *m = tt_mfs_open(d, err, el);
    if (!m) return -1;
    int rc = -1;
    uint8_t *lastz = NULL, *newz = NULL;
    int is64 = m->is64, le = m->lsb;
    if (!is64 && le) {
        snprintf(err, el, "adding volumes is not implemented for little-endian 32-bit volumes");
        goto out;
    }
    char msg[200];
    if (tt_mfs_verify(m, msg, sizeof msg) > 0) {
        snprintf(err, el, "refusing to change a volume with bad checksums: %s", msg);
        goto out;
    }
    const tt_part *pa = find_part_by_num(d, app_num), *pm = find_part_by_num(d, media_num);
    if (!pa || !pm) {
        snprintf(err, el, "partition %d or %d does not exist on this disk", app_num, media_num);
        goto out;
    }
    if (strcmp(pa->type, "MFS") || strcmp(pm->type, "MFS")) {
        snprintf(err, el, "partitions %d and %d must both be of type MFS", app_num, media_num);
        goto out;
    }
    for (int i = 0; i < m->nvols; i++)
        if (m->vols[i].p->num == app_num || m->vols[i].p->num == media_num) {
            snprintf(err, el, "partition %d is already part of this volume set", m->vols[i].p->num);
            goto out;
        }
    /* names like /dev/hda12 follow the first volume's naming */
    const char *first = m->names;
    size_t plen = strcspn(first, " ");
    size_t k = plen;
    while (k > 0 && isdigit((unsigned char)first[k - 1]))
        k--;
    char app[40], media[40];
    snprintf(app, sizeof app, "%.*s%d", (int)k, first, app_num);
    snprintf(media, sizeof media, "%.*s%d", (int)k, first, media_num);
    if (strlen(m->names) + strlen(app) + strlen(media) + 3 >= (size_t)(is64 ? 132 : 128)) {
        snprintf(err, el, "no room in the volume list for two more partitions");
        goto out;
    }
    uint64_t appsize = pa->sectors & ~(uint64_t)(VOL_ROUND - 1), mediasize = pm->sectors & ~(uint64_t)(VOL_ROUND - 1);
    uint64_t appstart = m->total, mediastart = appstart + appsize;
    if (!is64 && mediastart + mediasize > 0xffffffffULL) {
        snprintf(err, el, "volume set would exceed 2 TB, which 32-bit MFS cannot address");
        goto out;
    }
    uint32_t zbytes = (uint32_t)zone_map_bytes(mediasize / minalloc, is64);
    uint32_t zsec = (zbytes + 511) / 512;
    if ((uint64_t)zsec * 2 + 2 > appsize) {
        snprintf(err, el, "application partition too small: needs %llu more bytes",
                 (unsigned long long)(((uint64_t)zsec * 2 + 2 - appsize) * 512));
        goto out;
    }

    /* the last zone map in the chain */
    uint64_t sec, len, lsec = 0, llen = 0;
    if (is64) {
        sec = g64(m->hdr + 0xd0, le);
        len = g64(m->hdr + 0xe0, le);
    } else {
        sec = g32(m->hdr + 0xc4, 0);
        len = g32(m->hdr + 0xcc, 0);
    }
    int guard = 0;
    while (sec && len && guard++ < 256) {
        free(lastz);
        lastz = malloc((size_t)len * 512);
        if (vol_read(m, sec, lastz, (size_t)len)) {
            snprintf(err, el, "cannot read zone map");
            goto out;
        }
        lsec = sec;
        llen = len;
        if (is64) {
            sec = g64(lastz + 16, le);
            len = g32(lastz + 72, le);
        } else {
            sec = g32(lastz + 12, 0);
            len = g32(lastz + 20, 0);
        }
    }
    if (!lastz) {
        snprintf(err, el, "no zone maps");
        goto out;
    }
    uint64_t lbak = is64 ? g64(lastz + 8, le) : g32(lastz + 4, 0);
    uint32_t fsmem_base, logstamp;
    if (is64) {
        fsmem_base =
            g32(lastz + ZH64_SIZE, le) - (ZH64_SIZE + g32(lastz + 104, le) * 4) + (uint32_t)llen * 512 + 512 + 8;
        logstamp = g32(lastz + 88, le);
    } else {
        fsmem_base = g32(lastz + ZH32_SIZE, 0) - (ZH32_SIZE + g32(lastz + 68, 0) * 4) + (uint32_t)llen * 512 + 512 + 8;
        logstamp = g32(m->hdr + 180, 0);
    }
    uint64_t nsec = appstart + 1, nbak = appstart + appsize - zsec - 1;
    newz = malloc((size_t)zsec * 512);
    if (is64)
        new_zone_map64(newz, (int)zsec, nsec, nbak, mediastart, mediasize, minalloc, 2, logstamp, fsmem_base, le);
    else
        new_zone_map(newz, (int)zsec, (uint32_t)nsec, (uint32_t)nbak, (uint32_t)mediastart, (uint32_t)mediasize,
                     minalloc, 2, logstamp, fsmem_base, 0);

    if (dry) {
        snprintf(
            err, el,
            "ok: would add %s (application, %llu sectors) and %s (media, %llu sectors); new zone map at sector %llu, %u sectors",
            app, (unsigned long long)appsize, media, (unsigned long long)mediasize, (unsigned long long)nsec, zsec);
        rc = 0;
        goto out;
    }

    /* link the previous last zone map to the new one */
    uint64_t trunc = mediasize - (mediasize % minalloc);
    if (is64) {
        p64(lastz + 16, nsec, le);
        p64(lastz + 24, nbak, le);
        p64(lastz + 32, trunc, le);
        p32(lastz + 72, zsec, le);
        p32(lastz + 84, minalloc, le);
        crc_set(lastz, (size_t)llen * 512, 96, le);
    } else {
        p32(lastz + 12, (uint32_t)nsec, 0);
        p32(lastz + 16, (uint32_t)nbak, 0);
        p32(lastz + 20, zsec, 0);
        p32(lastz + 24, (uint32_t)trunc, 0);
        p32(lastz + 28, minalloc, 0);
        crc_set(lastz, (size_t)llen * 512, 40, 0);
    }
    /* extend the volume set so the new sectors are addressable */
    mvol *va = &m->vols[m->nvols++];
    va->p = pa;
    va->d = d;
    va->start = appstart;
    va->sectors = appsize;
    mvol *vm = &m->vols[m->nvols++];
    vm->p = pm;
    vm->d = d;
    vm->start = mediastart;
    vm->sectors = mediasize;
    if (vol_write(m, nsec, newz, zsec) || vol_write(m, nbak, newz, zsec) || vol_write(m, lsec, lastz, (size_t)llen) ||
        vol_write(m, lbak, lastz, (size_t)llen)) {
        snprintf(err, el, "write failed (is the disk open read-write?)");
        goto out;
    }
    uint8_t hdr[512];
    memcpy(hdr, m->hdr, 512);
    char list[200];
    snprintf(list, sizeof list, "%s %s %s", m->names, app, media);
    memset(hdr + 0x24, 0, is64 ? 132 : 128);
    memcpy(hdr + 0x24, list, strlen(list));
    if (is64) {
        p64(hdr + 0xa8, mediastart + mediasize, le);
        crc_set(hdr, VH64_SIZE, 8, le);
    } else {
        p32(hdr + 0xa4, (uint32_t)(mediastart + mediasize), 0);
        crc_set(hdr, VH32_SIZE, 8, 0);
    }
    uint64_t v0 = m->vols[0].sectors;
    if (vol_write(m, 0, hdr, 1) || vol_write(m, v0 - 1, hdr, 1)) {
        snprintf(err, el, "could not write the volume header");
        goto out;
    }
    snprintf(err, el, "added %s and %s", app, media);
    rc = 0;
out:
    free(lastz);
    free(newz);
    tt_mfs_close(m);
    return rc;
}

/* Rebuild each real zone map's layout with new_zone_map and compare everything except allocation state. */
int tt_mfs_zone_selftest(tt_mfs *m, char *msg, size_t n)
{
    int is64 = m->is64, le = m->lsb;
    if (!is64 && le) {
        snprintf(msg, n, "not for little-endian 32-bit volumes");
        return -1;
    }
    uint64_t sec, len;
    if (is64) {
        sec = g64(m->hdr + 0xd0, le);
        len = g64(m->hdr + 0xe0, le);
    } else {
        sec = g32(m->hdr + 0xc4, 0);
        len = g32(m->hdr + 0xcc, 0);
    }
    int idx = 0, bad = 0;
    size_t zh = is64 ? ZH64_SIZE : ZH32_SIZE;
    while (sec && len && len < 4096 && idx < 256) {
        uint8_t *z = malloc((size_t)len * 512), *g = malloc((size_t)len * 512 + 4096);
        if (vol_read(m, sec, z, (size_t)len)) {
            free(z);
            free(g);
            return -1;
        }
        uint64_t minalloc, size, first, type, order, zsec, zbak;
        uint32_t logst;
        if (is64) {
            zsec = g64(z, le);
            zbak = g64(z + 8, le);
            first = g64(z + 40, le);
            size = g64(z + 56, le);
            minalloc = g32(z + 80, le);
            logst = g32(z + 88, le);
            type = g32(z + 92, le);
            order = g32(z + 104, le);
        } else {
            zsec = g32(z, 0);
            zbak = g32(z + 4, 0);
            first = g32(z + 44, 0);
            size = g32(z + 52, 0);
            minalloc = g32(z + 56, 0);
            logst = g32(z + 36, 0);
            type = g32(z + 32, 0);
            order = g32(z + 68, 0);
        }
        uint32_t base = g32(z + zh, le) - (uint32_t)(zh + order * 4);
        uint32_t want = (uint32_t)zone_map_bytes(size / minalloc, is64);
        int ok = (want + 511) / 512 >= (uint32_t)len;
        if (is64)
            new_zone_map64(g, (int)len, zsec, zbak, first, size, (uint32_t)minalloc, (uint32_t)type, logst, base, le);
        else
            new_zone_map(g, (int)len, (uint32_t)zsec, (uint32_t)zbak, (uint32_t)first, (uint32_t)size,
                         (uint32_t)minalloc, (uint32_t)type, logst, base, 0);
        /* header words except the next-zone pointer, the checksum and the free count */
        for (size_t off = 0; off < zh + 4 * order && ok; off += 4) {
            int skip;
            if (is64)
                skip = (off >= 16 && off < 40) || (off >= 64 && off < 76) || off == 84 || off == 96 ||
                       (off >= 40 && off < 64 && 0);
            else
                skip = (off >= 12 && off < 32) || off == 40 || off == 60;
            if (skip) continue;
            if (memcmp(z + off, g + off, 4)) {
                ok = 0;
                fprintf(stderr, "zone %d: header word at %zu differs\n", idx, off);
            }
        }
        uint32_t o = (uint32_t)(zh + order * 4);
        for (uint32_t i = 0; i < order && ok; i++) {
            if (memcmp(z + o, g + o, 4) || memcmp(z + o + 12, g + o + 12, 4)) {
                ok = 0;
                fprintf(stderr, "zone %d bitmap %u layout differs\n", idx, i);
            }
            o += 16 + ((g32(z + o, le) + 57) / 32) * 4;
        }
        if (!ok) bad++;
        if (is64) {
            sec = g64(z + 16, le);
            len = g32(z + 72, le);
        } else {
            sec = g32(z + 12, 0);
            len = g32(z + 20, 0);
        }
        free(z);
        free(g);
        idx++;
    }
    snprintf(msg, n, "%d zone maps rebuilt, %d with a different layout", idx, bad);
    return bad;
}

/* ------------------------------------------------------------ mfssupersize
 * The active disk configuration record (/Config/DiskConfigurations/Active) holds DiskConfiguration objects (schema
 * type 112) whose MaxDiskSize attribute (id 20, int) limits how far the TiVo will let the media region grow. Setting it
 * to the maximum lets the TiVo use the whole drive. The record is patched in place (same size), so nothing else moves.
 */
#define MFS_DISKCONF_PATH    "/Config/DiskConfigurations/Active"
#define MFS_DISKCONF_TYPE    112
#define MFS_MAXDISKSIZE_ATTR 20

typedef struct {
    uint8_t *base;
    int le;
    uint32_t value;
    uint32_t old[16];
    int n;
} supersize_ctx;

static int supersize_cb(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *a, const uint8_t *end)
{
    supersize_ctx *c = ud;
    size_t l = 0;
    (void)fsid;
    (void)id;
    if (type != MFS_DISKCONF_TYPE || c->n >= 16) return 0;
    const uint8_t *v = attr_find(a, end, MFS_MAXDISKSIZE_ATTR, c->le, &l);
    if (!v || l != 4) return 0;
    c->old[c->n++] = g32(v, c->le);
    p32(c->base + (size_t)(v - c->base), c->value, c->le);
    return 0;
}

/* Build the patched copy of the active disk configuration record with MaxDiskSize = value. Returns the number of
 * MaxDiskSize values found (0 or less means failure; msg says why). *out is malloc'd and must be freed by the caller.
 * *oldv receives the first value found before the change. */
int tt_mfs_supersize_plan(tt_mfs *m, uint32_t value, uint8_t **out, size_t *outlen, uint32_t *oldv, char *msg, size_t n)
{
    uint32_t fsid = tt_mfs_resolve(m, MFS_DISKCONF_PATH);
    tt_inode in;
    if (!fsid || tt_mfs_inode(m, fsid, &in) || in.type != 8) {
        snprintf(msg, n, "%s not found or not a database object", MFS_DISKCONF_PATH);
        return -1;
    }
    uint64_t sz = tt_inode_bytes(&in);
    if (sz < 24 || sz > 1 << 20) {
        snprintf(msg, n, "%s has an unexpected size (%llu bytes)", MFS_DISKCONF_PATH, (unsigned long long)sz);
        return -1;
    }
    uint8_t *b = malloc((size_t)sz);
    if (!b || tt_mfs_read(m, &in, 0, b, (size_t)sz) != (int64_t)sz) {
        free(b);
        snprintf(msg, n, "cannot read %s", MFS_DISKCONF_PATH);
        return -1;
    }
    supersize_ctx c = {b, m->lsb, value, {0}, 0};
    db_walk(b, (size_t)sz, fsid, m->lsb, supersize_cb, &c);
    if (c.n == 0) {
        free(b);
        snprintf(msg, n, "no DiskConfiguration/MaxDiskSize in %s", MFS_DISKCONF_PATH);
        return -1;
    }
    *out = b;
    *outlen = (size_t)sz;
    *oldv = c.old[0];
    return c.n;
}

/* ---------------------------------------------- repairs known from mfstools and mfs-utils */

/* Boot block (sector 0) of Series 5 and later drives: bytes 2 and 3 name the boot partitions (3/6 or 6/3). When they
 * are lost, the "root=/dev/sdaN" string in the boot parameters still says which one was in use (from mfstools'
 * bootsectorfix). b is changed in place. Returns 0 fixed, 1 nothing to do, -1 cannot tell. */
int tt_bootfix_block(uint8_t b[512], char *msg, size_t n)
{
    if (b[0] != 0x92 || b[1] != 0x14) {
        snprintf(msg, n, "not a Series 5 or later boot block (signature %02x%02x)", b[0], b[1]);
        return -1;
    }
    if ((b[2] == 3 && b[3] == 6) || (b[2] == 6 && b[3] == 3)) {
        snprintf(msg, n, "the boot partition is already set to %u; nothing to change", b[2]);
        return 1;
    }
    int at = 4;
    while (at < 64 && memcmp(b + at, "sda", 3))
        at++;
    if (at >= 64) {
        snprintf(msg, n, "no root partition found in the boot parameters");
        return -1;
    }
    if (at < 14 || memcmp(b + at - 9, "oot=/dev/", 9)) {
        snprintf(msg, n, "the boot parameters are not in the expected form");
        return -1;
    }
    char part = (char)b[at + 3];
    if (part != '4' && part != '7') {
        snprintf(msg, n, "the root partition sda%c is not one of the two standard ones (4 or 7)", part);
        return -1;
    }
    b[2] = part == '4' ? 3 : 6;
    b[3] = part == '4' ? 6 : 3;
    b[at - 10] = 'r';
    snprintf(msg, n, "root is sda%c: boot partition set to %u", part, b[2]);
    return 0;
}

/* Replace the trailing partition names `from` in a volume header's device list with `to` (shorter or empty). */
int tt_mfs_header_devlist(uint8_t h[512], int le, const char *from, const char *to, char *msg, size_t n)
{
    int is64 = (g32(h + (le ? 0 : 4), le) & MFS_MAGIC_64BIT) != 0;
    size_t vh = is64 ? VH64_SIZE : VH32_SIZE, max = is64 ? 132 : 128;
    if (!crc_ok(h, vh, 8, le)) {
        snprintf(msg, n, "the volume header checksum does not verify; refusing to write");
        return -1;
    }
    char list[133] = "";
    memcpy(list, h + 0x24, max);
    size_t len = strlen(list), fl = strlen(from);
    if (len < fl || strcmp(list + len - fl, from) || strlen(to) > fl) {
        snprintf(msg, n, "the volume header does not end with \"%s\"", from + 1);
        return -1;
    }
    memset(h + 0x24 + len - fl, 0, fl);
    memcpy(h + 0x24 + len - fl, to, strlen(to));
    crc_set(h, vh, 8, le);
    return 0;
}

/* Volume header of a unit that had TiVo's approved eSATA expander: mfstools rewrites these two fields so the TiVo stops
 * expecting the external drive. h is changed in place. Returns 0 changed, 1 nothing to do, -1 not supported. */
int tt_mfs_divorce_header(uint8_t h[512], int is64, int le, char *msg, size_t n)
{
    if (!is64) {
        snprintf(msg, n, "only 64-bit volumes carry the external storage mark (this one is 32-bit)");
        return -1;
    }
    if (memcmp(h + 0x0c, "TiVo", 4)) {
        snprintf(msg, n, "no external storage mark in the volume header; nothing to change");
        return 1;
    }
    memcpy(h + 0x0c, "Dish", 4);
    memset(h + 0x14, 0xff, 4);
    crc_set(h, VH64_SIZE, 8, le);
    snprintf(msg, n, "external storage mark removed");
    return 0;
}

/* Set the volume state word (mfstools' mfsck -m). "Clean" has the TiVo remove recordings whose video is missing, as
 * mfstools does after a shrunk restore; the others are the states that start a repair pass at boot. Series 2 and later.
 */
static int state_header(uint8_t h[512], int is64, int le, int state, char *msg, size_t n)
{
    static const uint32_t word[] = {0x37353136u, 0xABBAFEEDu, 0x37353033u, 0x37353134u, 0x37353135u};
    static const char *const name[] = {"clean", "ok", "fschk", "logchk", "dbchk"};
    if (state < 0 || state >= 5) return -1;
    uint32_t magic = word[state] | (is64 ? MFS_MAGIC_64BIT : 0);
    size_t at = le ? 0 : 4;
    if (g32(h + at, le) == magic) {
        snprintf(msg, n, "the volume is already marked %s", name[state]);
        return 1;
    }
    p32(h + at, magic, le);
    crc_set(h, is64 ? VH64_SIZE : VH32_SIZE, 8, le);
    snprintf(msg, n, "volume marked %s for the next boot", name[state]);
    return 0;
}

/* op 0 divorce, 1 + state otherwise (1 = clean). Writes the header and its copy; before receives the old header sector.
 */
int tt_mfs_header_op(tt_disk *d, int op, int apply, uint8_t before[512], char *msg, size_t n)
{
    tt_mfs *m = tt_mfs_open(d, msg, n);
    if (!m) return -1;
    int rc = -1;
    uint8_t h[512];
    memcpy(h, m->hdr, 512);
    memcpy(before, m->hdr, 512);
    if (!crc_ok(h, m->is64 ? VH64_SIZE : VH32_SIZE, 8, m->lsb)) {
        snprintf(msg, n, "the volume header checksum does not verify; refusing to write");
        goto out;
    }
    if (op && d->swab) {
        snprintf(msg, n, "Series 1 drives do not accept volume state marks");
        goto out;
    }
    rc = op == 0 ? tt_mfs_divorce_header(h, m->is64, m->lsb, msg, n) : state_header(h, m->is64, m->lsb, op - 1, msg, n);
    if (rc == 0 && apply && (vol_write(m, 0, h, 1) || vol_write(m, m->vols[0].sectors - 1, h, 1))) {
        snprintf(msg, n, "could not write the volume header");
        rc = -1;
    }
out:
    tt_mfs_close(m);
    return rc;
}

/* Capacity lock of the Toshiba SD-H400 (behavior of mfs-utils' sd-h400_unlock): the active disk configuration holds
 * DiskPartition objects (schema type 111, Id 16, SizeInKb 17). Id 11 is the clips area, Id 10 the user area; -1 means
 * "use what is left". Exactly one of each must be there. */
typedef struct {
    uint8_t *base;
    int le;
    uint32_t clips, user, oldclips, olduser;
    int nclips, nuser;
} caplock_ctx;

static int caplock_cb(void *ud, uint32_t fsid, unsigned type, uint32_t id, const uint8_t *a, const uint8_t *end)
{
    caplock_ctx *c = ud;
    size_t li = 0, ls = 0;
    (void)fsid;
    (void)id;
    if (type != 111) return 0;
    const uint8_t *pid = attr_find(a, end, 16, c->le, &li);
    const uint8_t *size = attr_find(a, end, 17, c->le, &ls);
    if (!pid || li != 4 || !size || ls != 4) return 0;
    uint32_t which = g32(pid, c->le);
    if (which == 11) {
        c->nclips++;
        c->oldclips = g32(size, c->le);
        p32(c->base + (size_t)(size - c->base), c->clips, c->le);
    } else if (which == 10) {
        c->nuser++;
        c->olduser = g32(size, c->le);
        p32(c->base + (size_t)(size - c->base), c->user, c->le);
    }
    return 0;
}

int tt_mfs_caplock_patch(uint8_t *b, size_t len, int le, uint32_t clips, uint32_t user, uint32_t old[2], char *msg,
                         size_t n)
{
    caplock_ctx c = {b, le, clips, user, 0, 0, 0, 0};
    db_walk(b, len, 0, le, caplock_cb, &c);
    if (c.nclips != 1 || c.nuser != 1) {
        snprintf(msg, n,
                 "the disk configuration has no matching clips and user partitions; this disk has no such lock");
        return -1;
    }
    old[0] = c.oldclips;
    old[1] = c.olduser;
    return 0;
}

int tt_mfs_caplock_plan(tt_mfs *m, uint32_t clips, uint32_t user, uint8_t **out, size_t *outlen, uint32_t old[2],
                        char *msg, size_t n)
{
    uint32_t fsid = tt_mfs_resolve(m, MFS_DISKCONF_PATH);
    tt_inode in;
    if (!fsid || tt_mfs_inode(m, fsid, &in) || in.type != 8) {
        snprintf(msg, n, "%s not found or not a database object", MFS_DISKCONF_PATH);
        return -1;
    }
    uint64_t sz = tt_inode_bytes(&in);
    uint8_t *b = sz >= 24 && sz <= 1 << 20 ? malloc((size_t)sz) : NULL;
    if (!b || tt_mfs_read(m, &in, 0, b, (size_t)sz) != (int64_t)sz) {
        free(b);
        snprintf(msg, n, "cannot read %s", MFS_DISKCONF_PATH);
        return -1;
    }
    if (tt_mfs_caplock_patch(b, (size_t)sz, m->lsb, clips, user, old, msg, n)) {
        free(b);
        return -1;
    }
    *out = b;
    *outlen = (size_t)sz;
    return 0;
}

/* ------------------------------------------------------------------ editing */
/* Replace the contents of an existing MFS file in place. The new data must fit the file's current allocation (growing a
 * file is not supported). The data sectors are written first, then the inode (and its mirror sector) with a fresh
 * checksum. The transaction log is not touched. The disk must have been opened for writing. */
int tt_mfs_replace(tt_mfs *m, const char *path, const void *data, size_t len, char *err, size_t el)
{
    int le = m->lsb;
    if (m->hk) {
        snprintf(err, el, "this image is not editable (backup stream)");
        return -1;
    }
    if (!strncmp(path, "/MFS/", 5)) path += 4;
    uint32_t fsid = tt_mfs_resolve(m, path);
    if (!fsid) {
        snprintf(err, el, "no such file in MFS: %s", path);
        return -1;
    }
    /* find the inode number as well as the inode */
    uint32_t base = (uint32_t)((uint64_t)fsid * MFS_FSID_HASH) & (m->inodes - 1), n = base;
    tt_inode in;
    int found = 0;
    do {
        if (tt_mfs_inode_by_num(m, n, &in)) break;
        if (in.fsid == fsid && in.refcount) {
            found = 1;
            break;
        }
        if (!(in.flags & INODE_CHAINED)) break;
        n = (n + 1) % m->inodes;
    } while (n != base);
    if (!found) {
        snprintf(err, el, "inode for %s not found", path);
        return -1;
    }
    if (in.type != 1 && in.type != 8) {
        snprintf(err, el, "%s is not a file (type %d); only files and database objects can be replaced", path, in.type);
        return -1;
    }
    if (!crc_ok(in.raw, 512, 48, le)) {
        snprintf(err, el, "the inode checksum does not verify; refusing to write");
        return -1;
    }
    uint64_t sec = inode_sector(m, n);
    uint8_t raw[512];
    memcpy(raw, in.raw, 512);
    if (in.flags & (INODE_DATA | INODE_DATA2)) {
        if (len > 512 - 0x3c) {
            snprintf(err, el, "the file is stored inside its inode and holds at most %d bytes", 512 - 0x3c);
            return -1;
        }
        memset(raw + 0x3c, 0, 512 - 0x3c);
        memcpy(raw + 0x3c, data, len);
    } else {
        uint64_t cap = 0;
        for (uint32_t i = 0; i < in.numblocks; i++) {
            size_t esz = m->is64 ? 12 : 8;
            if (0x3c + (size_t)(i + 1) * esz > 512) break;
            const uint8_t *e = in.raw + 0x3c + (size_t)i * esz;
            cap += (uint64_t)g32(e + (m->is64 ? 8 : 4), le) * 512;
        }
        if (len > cap) {
            snprintf(
                err, el,
                "the new data (%llu bytes) does not fit the file's allocation (%llu bytes); growing a file is not supported",
                (unsigned long long)len, (unsigned long long)cap);
            return -1;
        }
        const uint8_t *src = data;
        size_t left = len;
        uint8_t zero[512];
        for (uint32_t i = 0; i < in.numblocks && left; i++) {
            size_t esz = m->is64 ? 12 : 8;
            const uint8_t *e = in.raw + 0x3c + (size_t)i * esz;
            uint64_t rs = m->is64 ? gsec64(e, le) : g32(e, le), rc = g32(e + (m->is64 ? 8 : 4), le);
            for (uint64_t k = 0; k < rc && left; k++) {
                if (left >= 512) {
                    if (vol_write(m, rs + k, src, 1)) {
                        snprintf(err, el, "write failed");
                        return -1;
                    }
                    src += 512;
                    left -= 512;
                } else {
                    memset(zero, 0, 512);
                    memcpy(zero, src, left);
                    if (vol_write(m, rs + k, zero, 1)) {
                        snprintf(err, el, "write failed");
                        return -1;
                    }
                    left = 0;
                }
            }
        }
    }
    p32(raw + 24, (uint32_t)len, le);
    crc_set(raw, 512, 48, le);
    uint8_t two[1024];
    memcpy(two, raw, 512);
    memcpy(two + 512, raw, 512);
    if (vol_write(m, sec, two, 2)) {
        snprintf(err, el, "writing the inode failed");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ creating a small file
 * EXPERIMENTAL. A new file of up to 452 bytes is stored inside its own inode (as many of the TiVo's small files are),
 * so no data blocks and no zone bitmaps are touched: it takes a free inode slot (hash chain, as tt_mfs_inode walks it),
 * a directory entry, and nothing else. The new inode is modelled on an existing small file of the volume. The fsid is
 * well above every fsid in use so the TiVo's own counter is unlikely to reach it. The transaction log is not touched.
 * Checked by reading the file back through the directory; not tested on a TiVo. */
#define SMALL_MAX (512 - 0x3c)

static int find_inode_num(tt_mfs *m, uint32_t fsid, uint32_t *num, tt_inode *out)
{
    uint32_t base = (uint32_t)((uint64_t)fsid * MFS_FSID_HASH) & (m->inodes - 1), n = base;
    do {
        if (tt_mfs_inode_by_num(m, n, out)) return -1;
        if (out->fsid == fsid && out->refcount) {
            *num = n;
            return 0;
        }
        if (!(out->flags & INODE_CHAINED)) return -1;
        n = (n + 1) % m->inodes;
    } while (n != base);
    return -1;
}
static int put_inode(tt_mfs *m, uint32_t n, uint8_t raw[512])
{
    uint8_t two[1024];
    uint64_t sec = inode_sector(m, n);
    if (!sec) return -1;
    crc_set(raw, 512, 48, m->lsb);
    memcpy(two, raw, 512);
    memcpy(two + 512, raw, 512);
    return vol_write(m, sec, two, 2);
}
/* write bytes into an inode's data runs (not for embedded data) */
static int poke_runs(tt_mfs *m, const tt_inode *in, uint64_t off, const uint8_t *data, size_t len)
{
    int le = m->lsb;
    size_t esz = m->is64 ? 12 : 8;
    uint64_t pos = 0;
    for (uint32_t i = 0; i < in->numblocks && len; i++) {
        if (0x3c + (size_t)(i + 1) * esz > 512) break;
        const uint8_t *e = in->raw + 0x3c + (size_t)i * esz;
        uint64_t rs = m->is64 ? gsec64(e, le) : g32(e, le), rc = g32(e + (m->is64 ? 8 : 4), le), rb = rc * 512;
        while (len && off >= pos && off < pos + rb) {
            uint64_t within = off - pos, sec = rs + within / 512;
            size_t head = (size_t)(within % 512), take = 512 - head;
            uint8_t s[512];
            if (take > len) take = len;
            if (take < 512 && vol_read(m, sec, s, 1)) return -1;
            memcpy(s + head, data, take);
            if (vol_write(m, sec, s, 1)) return -1;
            data += take;
            off += take;
            len -= take;
        }
        pos += rb;
    }
    return len ? -1 : 0;
}
typedef struct {
    uint32_t maxfsid;
    tt_inode tmpl;
    int have;
} cscan;
static int create_cb(const tt_inode *in, void *ud)
{
    cscan *c = ud;
    if (in->fsid > c->maxfsid && in->fsid < 0x70000000u) c->maxfsid = in->fsid;
    if (in->refcount && (in->flags & (INODE_DATA | INODE_DATA2)) && (in->type == 1 || (in->type == 8 && !c->have))) {
        if (!c->have || (in->type == 1 && c->tmpl.type != 1)) {
            c->tmpl = *in;
            c->have = 1;
        }
    }
    return 0;
}

int tt_mfs_create(tt_mfs *m, const char *path, const void *data, size_t len, char *err, size_t el)
{
    int le = m->lsb;
    if (m->hk) {
        snprintf(err, el, "this image is not editable (backup stream)");
        return -1;
    }
    if (len > SMALL_MAX) {
        snprintf(err, el,
                 "new files can hold at most %d bytes for now (the data is stored inside the inode); %zu is too big",
                 SMALL_MAX, len);
        return -1;
    }
    char vmsg[200];
    if (tt_mfs_verify(m, vmsg, sizeof vmsg) > 0) {
        snprintf(err, el, "refusing to change a volume with bad checksums: %s", vmsg);
        return -1;
    }
    if (!strncmp(path, "/MFS/", 5)) path += 4;
    char dirp[600], name[300];
    const char *sl = strrchr(path, '/');
    if (path[0] != '/' || !sl || !sl[1]) {
        snprintf(err, el, "give the full path of the new file, like /Folder/name");
        return -1;
    }
    snprintf(name, sizeof name, "%s", sl + 1);
    snprintf(dirp, sizeof dirp, "%.*s", (int)(sl - path), path);
    size_t nl = strlen(name);
    if (nl > 120 || strchr(name, '/')) {
        snprintf(err, el, "bad file name");
        return -1;
    }
    if (tt_mfs_resolve(m, path)) {
        snprintf(err, el, "%s already exists; use Replace to change it", path);
        return -1;
    }
    uint32_t dfsid = dirp[0] ? tt_mfs_resolve(m, dirp) : (m->root_fsid ? m->root_fsid : 1);
    if (!dfsid) {
        snprintf(err, el, "no such folder in MFS: %s", dirp[0] ? dirp : "/");
        return -1;
    }
    uint32_t dnum;
    tt_inode din;
    if (find_inode_num(m, dfsid, &dnum, &din) || din.type != 4) {
        snprintf(err, el, "%s is not a folder", dirp[0] ? dirp : "/");
        return -1;
    }
    if (!crc_ok(din.raw, 512, 48, le)) {
        snprintf(err, el, "the folder's inode checksum does not verify; refusing to write");
        return -1;
    }

    /* the folder's contents */
    uint64_t dsz = tt_inode_bytes(&din);
    if (dsz < 4 || dsz > (1u << 20)) {
        snprintf(err, el, "unusual folder size; refusing");
        return -1;
    }
    uint8_t *buf = calloc(1, (size_t)dsz + 1024);
    if (!buf) return -1;
    int rc = -1;
    if (tt_mfs_read(m, &din, 0, buf, (size_t)dsz) < 4) {
        snprintf(err, el, "cannot read the folder");
        goto out;
    }
    uint32_t dsize = g16(buf, le), dflags = g16(buf + 2, le);
    if (dflags == 0x200) {
        snprintf(err, el, "this folder is a meta directory; pick one of the folders it lists");
        goto out;
    }
    if (dsize < 4 || dsize > dsz) {
        snprintf(err, el, "folder data looks wrong; refusing");
        goto out;
    }
    uint64_t cap = 0;
    int dembedded = (din.flags & (INODE_DATA | INODE_DATA2)) != 0;
    if (dembedded)
        cap = SMALL_MAX;
    else {
        size_t esz = m->is64 ? 12 : 8;
        for (uint32_t i = 0; i < din.numblocks && 0x3c + (size_t)(i + 1) * esz <= 512; i++)
            cap += (uint64_t)g32(din.raw + 0x3c + (size_t)i * esz + (m->is64 ? 8 : 4), le) * 512;
    }
    /* where the entry goes: sorted position if the folder is sorted, else the end */
    uint32_t at = dsize, p = 4;
    int sorted = 1, placed = 0;
    char prev[TT_MAX_NAME] = "";
    while (p + 8 <= dsize) {
        const uint8_t *s = buf + p + 4;
        unsigned elen = s[0];
        if (elen < 8) break;
        char nm[TT_MAX_NAME];
        size_t k = strnlen((const char *)s + 2, elen > 6 ? elen - 6 : 0);
        if (k >= TT_MAX_NAME) k = TT_MAX_NAME - 1;
        memcpy(nm, s + 2, k);
        nm[k] = 0;
        if (strcmp(prev, nm) > 0) sorted = 0;
        if (!placed && strcmp(nm, name) > 0) {
            at = p;
            placed = 1;
        }
        snprintf(prev, sizeof prev, "%s", nm);
        p += (elen + 3) & ~3u;
    }
    if (!sorted) at = dsize;
    unsigned elen = 6 + (unsigned)nl + 1, adv = (elen + 3) & ~3u;
    if ((uint64_t)dsize + adv > cap) {
        snprintf(err, el, "the folder is full (%llu bytes of room); growing a folder is not supported",
                 (unsigned long long)cap);
        goto out;
    }

    /* a free inode slot, a new fsid and an existing small file to model the inode on */
    cscan cs;
    memset(&cs, 0, sizeof cs);
    tt_mfs_foreach_inode(m, create_cb, &cs);
    if (!cs.have) {
        snprintf(err, el, "this volume has no small file to model the new inode on");
        goto out;
    }
    if (cs.maxfsid > 0x6ff00000u) {
        snprintf(err, el, "fsids are nearly used up; refusing");
        goto out;
    }
    uint32_t nfsid = cs.maxfsid + 0x100000u, base = (uint32_t)((uint64_t)nfsid * MFS_FSID_HASH) & (m->inodes - 1),
             n = base, slot = 0, touched[64];
    int nt = 0, found = 0;
    for (uint32_t step = 0; step < m->inodes; step++, n = (n + 1) % m->inodes) {
        tt_inode x;
        if (tt_mfs_inode_by_num(m, n, &x)) {
            snprintf(err, el, "cannot read the inode table");
            goto out;
        }
        if (!x.fsid && !x.refcount) {
            found = 1;
            slot = n;
            break;
        }
        if (!(x.flags & INODE_CHAINED)) {
            if (nt == 64) break;
            touched[nt++] = n;
        }
    }
    if (!found) {
        snprintf(err, el, "no free inode slot nearby (hash chain too long); refusing");
        goto out;
    }
    tt_inode fr;
    tt_mfs_inode_by_num(m, slot, &fr);
    uint8_t nr[512];
    memcpy(nr, cs.tmpl.raw, 512);
    memset(nr + 0x3c, 0, SMALL_MAX);
    p32(nr, nfsid, le);
    p32(nr + 4, 1, le);
    p32(nr + 16, slot, le);
    p32(nr + 24, (uint32_t)len, le);
    p32(nr + 32, 0, le);
    p32(nr + 36, (uint32_t)time(NULL), le);
    nr[40] = 1;
    p32(nr + 52, (cs.tmpl.flags & ~INODE_CHAINED) | (fr.flags & INODE_CHAINED), le);
    p32(nr + 56, 0, le);
    memcpy(nr + 0x3c, data, len);

    /* the folder with the new entry */
    uint8_t *nb = calloc(1, (size_t)dsize + adv + 4);
    if (!nb) goto out;
    memcpy(nb, buf, at);
    p32(nb + at, nfsid, le);
    nb[at + 4] = (uint8_t)elen;
    nb[at + 5] = 1;
    memcpy(nb + at + 6, name, nl);
    memcpy(nb + at + adv, buf + at, dsize - at);
    uint32_t ndsize = dsize + adv;
    if (le) {
        nb[0] = (uint8_t)ndsize;
        nb[1] = (uint8_t)(ndsize >> 8);
    } else {
        nb[0] = (uint8_t)(ndsize >> 8);
        nb[1] = (uint8_t)ndsize;
    }
    nb[2] = buf[2];
    nb[3] = buf[3];

    /* write: chain flags, the new inode, the folder data, the folder's inode last */
    for (int i = 0; i < nt; i++) {
        tt_inode x;
        uint8_t r[512];
        tt_mfs_inode_by_num(m, touched[i], &x);
        memcpy(r, x.raw, 512);
        p32(r + 52, x.flags | INODE_CHAINED, le);
        if (put_inode(m, touched[i], r)) {
            snprintf(err, el, "writing an inode failed");
            free(nb);
            goto out;
        }
    }
    if (put_inode(m, slot, nr)) {
        snprintf(err, el, "writing the new inode failed");
        free(nb);
        goto out;
    }
    uint8_t dr[512];
    memcpy(dr, din.raw, 512);
    if (dembedded) {
        memcpy(dr + 0x3c, nb, ndsize);
    } else if (poke_runs(m, &din, 0, nb, ndsize)) {
        snprintf(err, el, "writing the folder failed");
        free(nb);
        goto out;
    }
    uint32_t osz = din.size;
    p32(dr + 24, osz == dsize || osz < ndsize ? ndsize : osz, le);
    free(nb);
    if (put_inode(m, dnum, dr)) {
        snprintf(err, el, "writing the folder inode failed");
        goto out;
    }

    /* read it back through the folder */
    {
        uint8_t *chk = malloc(len ? len : 1);
        tt_inode ci;
        int ok = chk && tt_mfs_resolve(m, path) == nfsid && !tt_mfs_inode(m, nfsid, &ci) &&
                 tt_inode_bytes(&ci) == len && (len == 0 || tt_mfs_read(m, &ci, 0, chk, len) == (int64_t)len) &&
                 (len == 0 || !memcmp(chk, data, len));
        free(chk);
        if (!ok) {
            snprintf(err, el, "the new file did not read back correctly; restore your backup");
            goto out;
        }
    }
    rc = 0;
out:
    free(buf);
    return rc;
}

/* ======================================================================
 * Consistency check: the tests of mfstools' mfsck (zone map chain and bitmaps, inodes, block ownership). Read only. */
typedef struct {
    uint64_t first, last, min, blocks, freesec;
    int type;
    uint8_t *used;   /* per the zone map */
    uint32_t *owner; /* fsid of the inode that claims each block */
} fz;

typedef struct {
    tt_mfs *m;
    void (*out)(void *, const char *);
    void *ud;
    int bad;
    fz z[256];
    int nz;
} fsck_ctx;

static void fsck_say(fsck_ctx *c, int problem, const char *fmt, ...)
{
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    c->bad += problem;
    if (!problem || c->bad <= 200) c->out(c->ud, line);
}

#define U64 (unsigned long long)

static void fsck_zones(fsck_ctx *c)
{
    tt_mfs *m = c->m;
    int le = m->lsb, w = m->is64;
    const uint8_t *h = m->hdr;
    uint64_t sec = w ? g64(h + 0xd0, le) : g32(h + 0xc4, le);
    uint64_t bak = w ? g64(h + 0xd8, le) : g32(h + 0xc8, le);
    uint64_t len = w ? g64(h + 0xe0, le) : g32(h + 0xcc, le);
    uint64_t nsize = 0, nmin = 0;
    for (int k = 0; sec && len && len < 4096 && k < 256; k++) {
        uint8_t *z = malloc((size_t)len * 512);
        if (!z) return;
        if (vol_read(m, sec, z, (size_t)len)) {
            if (!(m->partial && k)) fsck_say(c, 1, "zone %d is unreadable", k);
            free(z);
            return;
        }
        uint64_t zsec = w ? g64(z, le) : g32(z, le), zbak = w ? g64(z + 8, le) : g32(z + 4, le);
        uint64_t zlen = w ? g32(z + 76, le) : g32(z + 8, le);
        fz *f = &c->z[c->nz];
        f->first = w ? g64(z + 40, le) : g32(z + 44, le);
        f->last = w ? g64(z + 48, le) : g32(z + 48, le);
        f->min = w ? g32(z + 80, le) : g32(z + 56, le);
        f->freesec = w ? g64(z + 64, le) : g32(z + 60, le);
        f->type = (int)g32(z + (w ? 92 : 32), le);
        uint64_t size = w ? g64(z + 56, le) : g32(z + 52, le);
        uint32_t order = g32(z + (w ? 104 : 68), le);
        if (zsec != sec) fsck_say(c, 1, "zone %d sector %llu differs from the pointer %llu", k, U64 zsec, U64 sec);
        if (zbak != bak)
            fsck_say(c, 1, "zone %d backup sector %llu differs from the pointer %llu", k, U64 zbak, U64 bak);
        if (zlen != len) fsck_say(c, 1, "zone %d length %llu differs from the pointer %llu", k, U64 zlen, U64 len);
        if (k && size != nsize) fsck_say(c, 1, "zone %d size differs from the previous zone's pointer", k);
        if (k && f->min != nmin) fsck_say(c, 1, "zone %d block size differs from the previous zone's pointer", k);
        if (f->first > f->last || size != f->last - f->first + 1)
            fsck_say(c, 1, "zone %d size %llu does not match sectors %llu-%llu", k, U64 size, U64 f->first,
                     U64 f->last);
        if (f->last >= m->total && !m->partial) fsck_say(c, 1, "zone %d ends past the volume set", k);
        for (int j = 0; j < c->nz; j++)
            if (f->first <= c->z[j].last && f->last >= c->z[j].first) fsck_say(c, 1, "zones %d and %d overlap", j, k);
        if (!f->min || size % f->min) fsck_say(c, 1, "zone %d size is not a multiple of its block size", k);
        f->blocks = f->min ? size / f->min : 0;
        if (f->blocks > (1u << 28) || order > 40) {
            fsck_say(c, 1, "zone %d has an impossible size", k);
            free(z);
            return;
        }
        f->used = malloc(f->blocks ? (size_t)f->blocks : 1);
        f->owner = calloc(f->blocks ? (size_t)f->blocks : 1, 4);
        if (!f->used || !f->owner) {
            free(z);
            free(f->used);
            free(f->owner);
            return;
        }
        memset(f->used, 1, (size_t)f->blocks);
        c->nz++;
        const uint8_t *cur = z + (w ? ZH64_SIZE : ZH32_SIZE) + 4 * (size_t)order, *end = z + len * 512;
        uint64_t freeb = 0, levelbits = f->blocks;
        for (uint32_t L = 0; L < order; L++, levelbits /= 2) {
            if (cur + 16 > end || cur + 16 + (size_t)g32(cur + 12, le) * 4 > end) {
                fsck_say(c, 1, "zone %d bitmap %u runs past the zone map", k, L);
                break;
            }
            uint64_t nbits = g32(cur, le), nints = g32(cur + 12, le), cnt = 0;
            if (nbits < levelbits) fsck_say(c, 1, "zone %d bitmap %u has too few bits", k, L);
            if (nbits > nints * 32) {
                fsck_say(c, 1, "zone %d bitmap %u has more bits than words", k, L);
                nbits = nints * 32;
            }
            for (uint64_t i = 0; i < nbits; i++) {
                if (!(g32(cur + 16 + 4 * (i / 32), le) & 1u << (31 - i % 32))) continue;
                cnt++;
                if ((i + 1) << L > f->blocks) {
                    fsck_say(c, 1, "zone %d bitmap %u frees space beyond the zone", k, L);
                    continue;
                }
                freeb += 1ull << L;
                for (uint64_t b = i << L; b < (i + 1) << L; b++) {
                    if (!f->used[b]) fsck_say(c, 1, "zone %d block %llu is free twice", k, U64 b);
                    f->used[b] = 0;
                }
            }
            if (cnt != g32(cur + 4, le)) fsck_say(c, 1, "zone %d bitmap %u free count is wrong", k, L);
            cur += 16 + (size_t)((g32(cur, le) + 57) / 32) * 4;
        }
        if (freeb * f->min != f->freesec)
            fsck_say(c, 1, "zone %d free space %llu does not match the header's %llu", k, U64(freeb * f->min),
                     U64 f->freesec);
        if (w) {
            sec = g64(z + 16, le);
            bak = g64(z + 24, le);
            nsize = g64(z + 32, le);
            len = g32(z + 72, le);
            nmin = g32(z + 84, le);
        } else {
            sec = g32(z + 12, le);
            bak = g32(z + 16, le);
            len = g32(z + 20, le);
            nsize = g32(z + 24, le);
            nmin = g32(z + 28, le);
        }
        free(z);
        if (bak == 0xdeadbeef) break;
    }
}

typedef struct {
    fsck_ctx *c;
    uint32_t fsid, num;
    int type;
    uint64_t total;
} fsck_run;

static int fsck_extent(uint64_t start, uint64_t count, void *ud)
{
    fsck_run *r = ud;
    fsck_ctx *c = r->c;
    r->total += count;
    fz *f = NULL;
    for (int i = 0; i < c->nz; i++)
        if (start >= c->z[i].first && start <= c->z[i].last) f = &c->z[i];
    if (!f) {
        if (!c->m->partial)
            fsck_say(c, 1, "inode %u fsid %u: extent at %llu is not in any zone", r->num, r->fsid, U64 start);
        return 0;
    }
    if (f->type != (r->type == 2 ? 2 : 1))
        fsck_say(c, 1, "inode %u fsid %u: extent at %llu is in the wrong kind of zone", r->num, r->fsid, U64 start);
    if (!f->min || (start - f->first) % f->min || count % f->min) {
        fsck_say(c, 1, "inode %u fsid %u: extent at %llu is not aligned to the zone block size", r->num, r->fsid,
                 U64 start);
        return 0;
    }
    uint64_t b = (start - f->first) / f->min, n = count / f->min;
    if (b + n > f->blocks) {
        fsck_say(c, 1, "inode %u fsid %u: extent at %llu runs past its zone", r->num, r->fsid, U64 start);
        return 0;
    }
    int overlap = 0, isfree = 0;
    uint32_t other = 0;
    for (uint64_t i = b; i < b + n; i++) {
        if (f->owner[i]) overlap = 1, other = f->owner[i];
        if (!f->used[i]) isfree = 1;
        f->owner[i] = r->fsid;
    }
    if (overlap) fsck_say(c, 1, "inode %u fsid %u: extent at %llu overlaps fsid %u", r->num, r->fsid, U64 start, other);
    if (isfree)
        fsck_say(c, 1, "inode %u fsid %u: extent at %llu is marked free in the zone map", r->num, r->fsid, U64 start);
    return 0;
}

int tt_mfs_fsck(tt_mfs *m, void (*out)(void *, const char *), void *ud, uint64_t *purge, int apply)
{
    if (m->hk) return -1;
    fsck_ctx *c = calloc(1, sizeof *c);
    uint8_t *chain = c && m->inodes ? calloc(1, m->inodes) : NULL; /* bit 0 flag needed, bit 1 flag set */
    if (!chain) {
        free(c);
        return -1;
    }
    c->m = m;
    c->out = out;
    c->ud = ud;
    int le = m->lsb;
    char msg[256];
    if (tt_mfs_verify(m, msg, sizeof msg) > 0) fsck_say(c, 1, "%s", msg);
    if (m->partial) fsck_say(c, 0, "note: partitions are missing from this image; their zones are not checked");
    fsck_zones(c);

    uint32_t usedinodes = 0, sig = m->is64 ? 0xD1231EBCu : 0x91231EBCu;
    for (uint32_t n = 0; n < m->inodes; n++) {
        tt_inode in;
        if (tt_mfs_inode_by_num(m, n, &in)) {
            fsck_say(c, 1, "inode %u is unreadable", n);
            continue;
        }
        const uint8_t *r = in.raw;
        if (g32(r + 44, le) != sig) {
            fsck_say(c, 1, "inode %u has signature %08x", n, g32(r + 44, le));
            continue;
        }
        if (!crc_ok(r, 512, 48, le)) fsck_say(c, 1, "inode %u checksum mismatch", n);
        if (in.flags & INODE_CHAINED) chain[n] |= 2;
        if (!in.fsid) {
            if (in.refcount) fsck_say(c, 1, "inode %u has %u references and no fsid", n, in.refcount);
            if (in.numblocks) fsck_say(c, 1, "inode %u is free but still has data blocks", n);
            continue;
        }
        usedinodes++;
        uint32_t home = (uint32_t)((uint64_t)in.fsid * MFS_FSID_HASH) % m->inodes;
        for (uint32_t i = home; i != n; i = (i + 1) % m->inodes)
            chain[i] |= 1;
        if (g32(r + 16, le) != n)
            fsck_say(c, 1, "inode %u fsid %u records inode number %u", n, in.fsid, g32(r + 16, le));
        if (!in.refcount) fsck_say(c, 1, "inode %u fsid %u has no references", n, in.fsid);
        int stream = in.type == 2, incore = (in.flags & (INODE_DATA | INODE_DATA2)) != 0;
        uint32_t total_bs = g32(r + 20, le);
        if (!stream && in.type != 1 && in.type != 4 && in.type != 8)
            fsck_say(c, 1, "inode %u fsid %u has unknown type %d", n, in.fsid, in.type);
        if (stream) {
            if (in.blocksize != total_bs) fsck_say(c, 1, "inode %u fsid %u stream block sizes differ", n, in.fsid);
            if (in.size < in.blockused)
                fsck_say(c, 1, "inode %u fsid %u stream uses more blocks than it has", n, in.fsid);
        } else if (in.blocksize || in.blockused || total_bs)
            fsck_say(c, 1, "inode %u fsid %u is not a stream but has stream block sizes", n, in.fsid);
        if (r[41] != (stream ? 1 : 2)) fsck_say(c, 1, "inode %u fsid %u is marked for data type %d", n, in.fsid, r[41]);
        /* a stream only has to cover what was written: its reserved size is often trimmed after recording */
        uint64_t bytes = stream ? (uint64_t)in.blockused * in.blocksize : in.size;
        if (incore) {
            if (stream) fsck_say(c, 1, "inode %u fsid %u is a stream with data in the inode", n, in.fsid);
            if (in.numblocks) fsck_say(c, 1, "inode %u fsid %u has inline data and extents", n, in.fsid);
            if (in.size > 512 - 0x3c) fsck_say(c, 1, "inode %u fsid %u inline data is too large", n, in.fsid);
            continue;
        }
        if (in.numblocks > (512 - 0x3c) / (m->is64 ? 12u : 8u))
            fsck_say(c, 1, "inode %u fsid %u has too many extents", n, in.fsid);
        fsck_run run = {c, in.fsid, n, in.type, 0};
        tt_mfs_runs(m, &in, fsck_extent, &run);
        if (run.total * 512 < bytes)
            fsck_say(c, 1, "inode %u fsid %u is %llu bytes but only %llu are allocated", n, in.fsid, U64 bytes,
                     U64(run.total * 512));
    }
    for (uint32_t n = 0; n < m->inodes; n++)
        if (chain[n] == 1) fsck_say(c, 1, "inode %u needs the chained flag", n);

    for (int k = 0; k < c->nz; k++) {
        fz *f = &c->z[k];
        if (f->type)
            for (uint64_t i = 0, s = 0; i <= f->blocks; i++) {
                int lost = i < f->blocks && f->used[i] && !f->owner[i];
                if (lost)
                    s++;
                else if (s) {
                    fsck_say(c, 1, "zone %d: %llu sectors at %llu are allocated but belong to no inode", k,
                             U64(s * f->min), U64(f->first + (i - s) * f->min));
                    s = 0;
                }
            }
    }
    if (purge) *purge = 0;
    if (purge && (c->bad || m->partial)) apply = 0;
    uint8_t *zero = purge && apply ? calloc(2048, 512) : NULL;
    if (purge && apply && !zero) fsck_say(c, 1, "out of memory");
    for (int k = 0; purge && !c->bad && k < c->nz; k++) {
        fz *f = &c->z[k];
        for (uint64_t i = 0, s = 0; f->type && i <= f->blocks; i++) {
            if (i < f->blocks && !f->used[i] && !f->owner[i]) {
                s++;
                continue;
            }
            uint64_t at = f->first + (i - s) * f->min, left = s * f->min;
            *purge += left;
            while (zero && left) {
                size_t n = left < 2048 ? (size_t)left : 2048;
                if (vol_write(m, at, zero, n)) {
                    fsck_say(c, 1, "write failed at sector %llu", U64 at);
                    break;
                }
                at += n;
                left -= n;
            }
            s = 0;
        }
    }
    free(zero);
    for (int k = 0; k < c->nz; k++) {
        free(c->z[k].used);
        free(c->z[k].owner);
    }
    if (c->bad > 200) fsck_say(c, 0, "(%d more not shown)", c->bad - 200);
    fsck_say(c, 0, "%u of %u inodes used, %d zones, %d problems", usedinodes, m->inodes, c->nz, c->bad);
    int bad = c->bad;
    free(chain);
    free(c);
    return bad;
}
#undef U64

/* ======================================================================
 * Recording export (the showing.xml of TiVo's TMF files, as mfs-utils' mfs_uberexport writes it) and stream import.
 * Attribute numbers are TiVo's database schema. */
typedef struct xdesc {
    uint8_t type, attr;
    const char *name;
    uint8_t child; /* object type of a referenced object, 0 otherwise */
} xdesc;

static const xdesc xschema[] = {
    {14, 21, "BitRate", 0},
    {14, 34, "Part", 39},
    {14, 40, "RecordQuality", 0},
    {14, 18, "SelectionType", 0},
    {14, 17, "Showing", 7},
    {14, 24, "StartDate", 0},
    {14, 25, "StartTime", 0},
    {14, 26, "StopDate", 0},
    {14, 27, "StopTime", 0},
    {14, 38, "DeletionDate", 0},
    {14, 19, "ExpirationDate", 0},
    {14, 20, "ExpirationTime", 0},
    {14, 54, "StreamFileSize", 0},
    {14, 60, "SubPriority", 0},
    {14, 58, "UsedBy", 0},
    {39, 16, "Begin", 0},
    {39, 20, "CommercialSkipOffset", 0},
    {39, 17, "End", 0},
    {39, 18, "File", 0},
    {7, 25, "Bits", 0},
    {7, 18, "Date", 0},
    {7, 20, "Duration", 0},
    {7, 16, "Program", 3},
    {7, 26, "Reason", 0},
    {7, 17, "Station", 5},
    {7, 19, "Time", 0},
    {7, 28, "TvRating", 0},
    {3, 31, "Actor", 0},
    {3, 30, "Advisory", 0},
    {3, 40, "ColorCode", 0},
    {3, 20, "DescLanguage", 0},
    {3, 19, "Description", 0},
    {3, 33, "Director", 0},
    {3, 41, "EpisodeNum", 0},
    {3, 29, "EpisodeTitle", 0},
    {3, 39, "Genre", 0},
    {3, 45, "IsEpisode", 0},
    {3, 25, "MovieRunTime", 0},
    {3, 22, "MovieYear", 0},
    {3, 23, "MpaaRating", 0},
    {3, 49, "OriginalAirDate", 0},
    {3, 50, "RootServerId", 0},
    {3, 18, "Series", 4},
    {3, 8, "ServerId", 0},
    {3, 9, "ServerVersion", 0},
    {3, 21, "ShowType", 0},
    {3, 28, "SourceType", 0},
    {3, 17, "Title", 0},
    {3, 16, "TmsId", 0},
    {3, 36, "Writer", 0},
    {4, 22, "Episodic", 0},
    {4, 20, "Genre", 0},
    {4, 8, "ServerId", 0},
    {4, 9, "ServerVersion", 0},
    {4, 23, "ThumbData", 0},
    {4, 17, "Title", 0},
    {4, 16, "TmsId", 0},
    {5, 23, "Affiliation", 0},
    {5, 28, "AffiliationIndex", 0},
    {5, 18, "CallSign", 0},
    {5, 19, "City", 0},
    {5, 22, "Country", 0},
    {5, 25, "DmaNum", 0},
    {5, 17, "Name", 0},
    {5, 8, "ServerId", 0},
    {5, 9, "ServerVersion", 0},
    {5, 16, "TmsId", 0},
    {5, 21, "ZipCode", 0},
};

static const char *xname(unsigned type, unsigned attr)
{
    for (size_t i = 0; i < sizeof xschema / sizeof *xschema; i++)
        if (xschema[i].type == type && xschema[i].attr == attr) return xschema[i].name;
    return NULL;
}

static const char *xtype(unsigned type)
{
    return type == 14   ? "Recording"
           : type == 39 ? "RecordingPart"
           : type == 7  ? "Showing"
           : type == 3  ? "Program"
           : type == 4  ? "Series"
           : type == 5  ? "Station"
                        : NULL;
}

typedef struct {
    tt_mfs *m;
    char *s;
    size_t len, cap;
    uint32_t *parts;
    int np, maxp;
} xbuf;

static void xput(xbuf *x, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (x->len + (size_t)n + 1 > x->cap) {
        x->cap = (x->len + (size_t)n + 1) * 2;
        x->s = tt_xrealloc(x->s, x->cap);
    }
    va_start(ap, fmt);
    vsnprintf(x->s + x->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    x->len += (size_t)n;
}

static void xtext(xbuf *x, const uint8_t *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '&')
            xput(x, "&amp;");
        else if (s[i] == '<')
            xput(x, "&lt;");
        else if (s[i] == '>')
            xput(x, "&gt;");
        else if (s[i] >= 32 || s[i] == '\t' || s[i] == '\n')
            xput(x, "%c", s[i]);
    }
}

static void xobject(xbuf *x, uint32_t fsid, uint32_t subid, unsigned type, int depth)
{
    uint8_t *buf;
    const uint8_t *a, *end;
    int le = x->m->lsb;
    if (depth > 4 || load_sub(x->m, fsid, subid, type, &buf, &a, &end)) return;
    for (size_t i = 0; i < sizeof xschema / sizeof *xschema; i++) {
        const xdesc *d = &xschema[i];
        if (d->type != type) continue;
        size_t l;
        const uint8_t *v = attr_find(a, end, d->attr, le, &l);
        if (!v) continue;
        unsigned vt = v[-4] >> 6;
        if (vt == 1) {
            for (size_t o = 0; o < l && v[o];) {
                size_t k = 0;
                while (o + k < l && v[o + k])
                    k++;
                xput(x, "%*s<%s>", depth * 2, "", d->name);
                xtext(x, v + o, k);
                xput(x, "</%s>\n", d->name);
                o += k + 1;
            }
        } else if (vt == 2 && d->child) {
            /* parts and showings live inside the recording's object; the rest are objects of their own */
            const char *el = d->child == 39 || d->child == 7 ? "SubObject" : "Object";
            for (size_t o = 0; o + 8 <= l; o += 8) {
                uint32_t cf = g32(v + o, le), cs = g32(v + o + 4, le);
                xput(x, "%*s<%s type=\"%s\" id=\"%s\">\n", depth * 2, "", el, xtype(d->child), d->name);
                xobject(x, cf, cs, d->child, depth + 1);
                xput(x, "%*s</%s>\n", depth * 2, "", el);
            }
        } else {
            for (size_t o = 0; o + 4 <= l; o += 4) {
                xput(x, "%*s<%s>%d</%s>\n", depth * 2, "", d->name, (int)g32(v + o, le), d->name);
                if (vt == 3 && type == 39 && x->np < x->maxp) x->parts[x->np++] = g32(v + o, le);
            }
        }
    }
    free(buf);
}

/* showing.xml of the recording object fsid/subid (subid 0xffffffff: its first recording). parts receives the stream
 * fsids in order. The caller frees the result. */
char *tt_mfs_recording_xml(tt_mfs *m, uint32_t fsid, uint32_t subid, uint32_t *parts, int maxp, int *nparts)
{
    uint8_t *buf;
    const uint8_t *a, *end;
    if (load_sub(m, fsid, subid, OT_RECORDING, &buf, &a, &end)) return NULL;
    free(buf);
    xbuf x = {m, NULL, 0, 0, parts, 0, maxp};
    xput(&x, "<?xml version=\"1.1\" encoding=\"ISO-8859-1\"?>\n<Object type=\"Recording\" id=\"_top\">\n");
    xobject(&x, fsid, subid, OT_RECORDING, 1);
    xput(&x, "</Object>\n");
    *nparts = x.np;
    return x.s;
}

/* The recording object that holds a stream: 0 found, -1 not */
int tt_mfs_stream_recording(tt_mfs *m, uint32_t stream_fsid, uint32_t *fsid, uint32_t *subid)
{
    char t[8];
    tt_mfs_recording_title(m, stream_fsid, t, sizeof t); /* builds the index */
    struct recidx *r = m->ri;
    if (!r || !r->map) return -1;
    rmap key = {stream_fsid, 0};
    rmap *h = bsearch(&key, r->map, (size_t)r->nm, sizeof *r->map, rmap_cmp);
    if (!h) return -1;
    *fsid = r->recs[h->rec].fsid;
    *subid = r->recs[h->rec].id;
    return 0;
}

typedef struct {
    tt_mfs *m;
    int (*src)(void *, uint8_t *, size_t);
    void *ud;
    uint64_t left;
    int apply, err;
} simport;

static int import_run(uint64_t start, uint64_t count, void *ud)
{
    simport *s = ud;
    uint8_t buf[64 * 512];
    while (count && s->left) {
        size_t n = count < 64 ? (size_t)count : 64;
        uint64_t bytes = n * 512ull;
        if (bytes > s->left) bytes = s->left;
        n = (size_t)((bytes + 511) / 512);
        /* keep what lies past the end of the input in the last sector */
        if (vol_read(s->m, start, buf, n) || s->src(s->ud, buf, (size_t)bytes) ||
            (s->apply && vol_write(s->m, start, buf, n))) {
            s->err = 1;
            return 1;
        }
        s->left -= bytes;
        start += n;
        count -= n;
    }
    return !s->left;
}

/* Overwrite the start of an existing stream with len bytes from src, like mfs-utils' mfs_import. The inode is not
 * changed, so the data must fit what is allocated. */
int tt_mfs_stream_import(tt_mfs *m, uint32_t fsid, uint64_t len, int (*src)(void *, uint8_t *, size_t), void *ud,
                         int apply, char *msg, size_t n)
{
    tt_inode in;
    if (m->hk || tt_mfs_inode(m, fsid, &in) || in.type != 2) {
        snprintf(msg, n, "%u is not a stream on a disk or raw image", fsid);
        return -1;
    }
    uint64_t room = tt_inode_bytes(&in);
    if (!len || len > room) {
        snprintf(msg, n, "the stream holds %llu bytes; the file is %llu", (unsigned long long)room,
                 (unsigned long long)len);
        return -1;
    }
    simport s = {m, src, ud, len, apply, 0};
    if (apply) {
        tt_mfs_runs(m, &in, import_run, &s);
        if (s.err || s.left) {
            snprintf(msg, n, "writing stopped with %llu bytes left", (unsigned long long)s.left);
            return -1;
        }
    }
    snprintf(msg, n, "%llu of %llu bytes of stream %u %s", (unsigned long long)len, (unsigned long long)room, fsid,
             apply ? "written" : "would be overwritten");
    return 0;
}
