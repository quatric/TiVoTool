/* Byte sources: files/devices, byte swap, seekable inflate, VHD, ZIP. */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include "tt.h"
#include "tt_os.h"

#include <errno.h>
#ifndef _WIN32
#include <pthread.h>
#endif
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

int tt_read(tt_src *s, uint64_t off, void *buf, size_t n)
{
    if (!n) return 0;
    if (s->size >= 0 && off + n > (uint64_t)s->size) return -1;
    return s->rd(s, off, buf, n);
}
int tt_write(tt_src *s, uint64_t off, const void *buf, size_t n)
{
    if (!s->wr) return -1;
    return s->wr(s, off, buf, n);
}
void tt_close(tt_src *s)
{
    if (!s) return;
    if (s->cl) s->cl(s);
    free(s);
}

/* ------------------------------------------------------------------ file */
/* A plugged-in drive is read uncached, and walking a filesystem asks for one small block at a time: keep recently
 * read stretches and read ahead. Images are cached by the OS already. */
#define CBLK  (128u << 10)
#define CSLOT 64
#ifdef _WIN32
typedef CRITICAL_SECTION tt_lock;
#define lock_init(l) InitializeCriticalSection(l)
#define lock(l)      EnterCriticalSection(l)
#define unlock(l)    LeaveCriticalSection(l)
#define lock_free(l) DeleteCriticalSection(l)
#else
typedef pthread_mutex_t tt_lock;
#define lock_init(l) pthread_mutex_init(l, NULL)
#define lock(l)      pthread_mutex_lock(l)
#define unlock(l)    pthread_mutex_unlock(l)
#define lock_free(l) pthread_mutex_destroy(l)
#endif
typedef struct {
    uint64_t at, used;
    size_t len; /* 0: empty */
    unsigned char *p;
} cslot;
typedef struct {
    tt_fd fd;
    int dev;
    uint32_t bs; /* device block size */
    tt_lock lk;
    uint64_t tick;
    cslot c[CSLOT];
} fsrc;

static int raw_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    fsrc *f = s->p;
    unsigned char *b = buf;
    if (!f->dev) {
        while (n) {
            int64_t r = tt_pread(f->fd, b, n, off);
            if (r <= 0) return -1;
            b += r;
            off += r;
            n -= (size_t)r;
        }
        return 0;
    }
    /* raw devices want aligned I/O */
    uint32_t bs = f->bs ? f->bs : 512;
    uint64_t a0 = off / bs * bs, a1 = (off + n + bs - 1) / bs * bs;
    size_t chunk = 1 << 20;
    unsigned char *tmp = malloc(chunk);
    if (!tmp) return -1;
    int rc = 0;
    for (uint64_t a = a0; a < a1 && !rc;) {
        size_t len = a1 - a < chunk ? (size_t)(a1 - a) : chunk;
        int64_t r = tt_pread(f->fd, tmp, len, a);
        if (r != (int64_t)len) {
            rc = -1;
            break;
        }
        uint64_t lo = a > off ? a : off, hi = a + len < off + n ? a + len : off + n;
        if (hi > lo) memcpy(b + (lo - off), tmp + (lo - a), hi - lo);
        a += len;
    }
    free(tmp);
    return rc;
}
/* the cached stretch starting at "at", read if need be; NULL when the drive will not give the whole of it */
static cslot *cached(tt_src *s, uint64_t at)
{
    fsrc *f = s->p;
    cslot *old = &f->c[0];
    for (int i = 0; i < CSLOT; i++) {
        cslot *c = &f->c[i];
        if (c->len && c->at == at) {
            c->used = ++f->tick;
            return c;
        }
        if (!c->len || (old->len && c->used < old->used)) old = c;
    }
    size_t len = CBLK;
    if (s->size > 0 && at + len > (uint64_t)s->size) len = (size_t)((uint64_t)s->size - at);
    if (!old->p) old->p = malloc(CBLK);
    old->len = 0;
    if (!old->p || raw_rd(s, at, old->p, len)) return NULL;
    old->at = at;
    old->len = len;
    old->used = ++f->tick;
    return old;
}
static int dev_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    fsrc *f = s->p;
    if (n >= CBLK || (s->size > 0 && (off > (uint64_t)s->size || n > (uint64_t)s->size - off)))
        return raw_rd(s, off, buf, n); /* big reads are efficient as they are */
    unsigned char *b = buf;
    int rc = 0;
    lock(&f->lk);
    while (n && !rc) {
        uint64_t at = off - off % CBLK;
        size_t in = (size_t)(off - at), take = CBLK - in < n ? CBLK - in : n;
        cslot *c = cached(s, at);
        if (c && in + take <= c->len)
            memcpy(b, c->p + in, take);
        else
            rc = raw_rd(s, off, b, take); /* a bad sector nearby must not fail this read */
        b += take;
        off += take;
        n -= take;
    }
    unlock(&f->lk);
    return rc;
}
static int file_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    return ((fsrc *)s->p)->dev ? dev_rd(s, off, buf, n) : raw_rd(s, off, buf, n);
}
/* forget what a write is about to change */
static void uncache(fsrc *f, uint64_t off, size_t n)
{
    lock(&f->lk);
    for (int i = 0; i < CSLOT; i++)
        if (f->c[i].len && f->c[i].at < off + n && off < f->c[i].at + f->c[i].len) f->c[i].len = 0;
    unlock(&f->lk);
}
static int file_wr(tt_src *s, uint64_t off, const void *buf, size_t n)
{
    fsrc *f = s->p;
    const unsigned char *b = buf;
    if (f->dev) {
        uint32_t bs = f->bs ? f->bs : 512;
        if (off % bs || n % bs) {
            /* MFS writes 512-byte sectors; a 4K drive needs the whole block around them rewritten */
            uint64_t a0 = off - off % bs, a1 = (off + n + bs - 1) / bs * bs;
            unsigned char *t = malloc((size_t)(a1 - a0));
            int rc = -1;
            if (t && !file_rd(s, a0, t, (size_t)(a1 - a0))) {
                memcpy(t + (off - a0), buf, n);
                rc = file_wr(s, a0, t, (size_t)(a1 - a0));
            }
            free(t);
            return rc;
        }
    }
    /* cleared again afterwards: another thread may have cached the old bytes while they were being written */
    if (f->dev) uncache(f, off, n);
    uint64_t at = off;
    size_t all = n;
    int rc = 0;
    while (n) {
        int64_t r = tt_pwrite(f->fd, b, n, off);
        if (r <= 0) {
            rc = -1;
            break;
        }
        b += r;
        off += r;
        n -= (size_t)r;
    }
    if (f->dev) uncache(f, at, all);
    return rc;
}
static void file_cl(tt_src *s)
{
    fsrc *f = s->p;
    tt_fd_close(f->fd);
    for (int i = 0; i < CSLOT; i++)
        free(f->c[i].p);
    lock_free(&f->lk);
    free(f);
}
void tt_src_nocache(tt_src *s)
{
#if defined(__APPLE__) && !defined(_WIN32)
    if (s && s->rd == file_rd) fcntl(((fsrc *)s->p)->fd, F_NOCACHE, 1);
#else
    (void)s;
#endif
}
tt_src *tt_src_file(const char *path, int rw)
{
    tt_fd fd = tt_fd_open(path, rw);
#ifndef _WIN32
    if (fd == TT_BADFD && tt_elevate_drives && (errno == EACCES || errno == EPERM) && tt_is_drive_path(path))
        fd = tt_elevated_fd(path);
#endif
    if (fd == TT_BADFD) return NULL;
    fsrc *f = calloc(1, sizeof *f);
    lock_init(&f->lk);
    tt_src *s = calloc(1, sizeof *s);
    f->fd = fd;
    f->dev = tt_fd_is_device(fd, &s->size, &f->bs);
    if (!f->dev) s->size = tt_fd_size(fd);
    s->p = f;
    s->rd = file_rd;
    s->wr = rw ? file_wr : NULL;
    s->cl = file_cl;
    snprintf(s->desc, sizeof s->desc, "%s", path);
    return s;
}
tt_src *tt_src_create(const char *path, int64_t size)
{
    tt_fd fd = tt_fd_create(path);
    if (fd == TT_BADFD) return NULL;
    if (size > 0) tt_fd_truncate(fd, size);
    fsrc *f = calloc(1, sizeof *f);
    lock_init(&f->lk);
    tt_src *s = calloc(1, sizeof *s);
    f->fd = fd;
    s->size = size > 0 ? size : (int64_t)tt_fd_size(fd);
    if (size <= 0) s->size = -1;
    s->p = f;
    s->rd = file_rd;
    s->wr = file_wr;
    s->cl = file_cl;
    snprintf(s->desc, sizeof s->desc, "%s", path);
    return s;
}

/* ------------------------------------------------------------------ slice */
typedef struct {
    tt_src *u;
    uint64_t off;
    int own;
} slice;
static int sl_rd(tt_src *s, uint64_t off, void *b, size_t n)
{
    slice *x = s->p;
    return tt_read(x->u, x->off + off, b, n);
}
static int sl_wr(tt_src *s, uint64_t off, const void *b, size_t n)
{
    slice *x = s->p;
    return tt_write(x->u, x->off + off, b, n);
}
static void sl_cl(tt_src *s)
{
    slice *x = s->p;
    if (x->own) tt_close(x->u);
    free(x);
}
tt_src *tt_src_slice(tt_src *u, uint64_t off, uint64_t len, int own)
{
    slice *x = calloc(1, sizeof *x);
    tt_src *s = calloc(1, sizeof *s);
    x->u = u;
    x->off = off;
    x->own = own;
    s->size = (int64_t)len;
    s->p = x;
    s->rd = sl_rd;
    s->wr = u->wr ? sl_wr : NULL;
    s->cl = sl_cl;
    snprintf(s->desc, sizeof s->desc, "slice of %s", u->desc);
    return s;
}

/* ------------------------------------------------------------------ swab */
static int sw_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    tt_src *u = s->p;
    unsigned char *b = buf;
    uint64_t a0 = off & ~1ULL, a1 = (off + n + 1) & ~1ULL;
    size_t len = (size_t)(a1 - a0);
    unsigned char *t = malloc(len);
    if (!t) return -1;
    int64_t avail = u->size >= 0 ? u->size : -1;
    int rc;
    if (avail >= 0 && a1 > (uint64_t)avail) { /* odd tail: read what exists, pad */
        memset(t, 0, len);
        rc = tt_read(u, a0, t, (size_t)(avail - (int64_t)a0));
    } else
        rc = tt_read(u, a0, t, len);
    if (!rc) {
        for (size_t i = 0; i + 1 < len; i += 2) {
            unsigned char c = t[i];
            t[i] = t[i + 1];
            t[i + 1] = c;
        }
        memcpy(b, t + (off - a0), n);
    }
    free(t);
    return rc;
}
static int sw_wr(tt_src *s, uint64_t off, const void *buf, size_t n)
{
    tt_src *u = s->p;
    if ((off | n) & 1) return -1;
    unsigned char *t = malloc(n);
    if (!t) return -1;
    const unsigned char *b = buf;
    for (size_t i = 0; i < n; i += 2) {
        t[i] = b[i + 1];
        t[i + 1] = b[i];
    }
    int rc = tt_write(u, off, t, n);
    free(t);
    return rc;
}
static void sw_cl(tt_src *s)
{
    tt_close(s->p);
}
tt_src *tt_src_swab(tt_src *u)
{
    tt_src *s = calloc(1, sizeof *s);
    s->size = u->size;
    s->p = u;
    s->rd = sw_rd;
    s->wr = u->wr ? sw_wr : NULL;
    s->cl = sw_cl;
    snprintf(s->desc, sizeof s->desc, "swab(%s)", u->desc);
    return s;
}

/* ------------------------------------------------- seekable inflate (zran) */
#define WIN 32768
typedef struct {
    uint64_t out, in;
    int bits;
    int wlen;
    unsigned char *win;
} zpt;
typedef struct {
    tt_src *u;
    uint64_t start, end;
    int mode;
    zpt *pts;
    int npts, cap;
    uint64_t span, last_pt;
    z_stream zs;
    int live, eof;
    uint64_t cur_out, in_base;
    unsigned char in[65536];
    unsigned char hist[WIN * 2];
    int hlen;
    unsigned char outb[WIN];
    int64_t total;
    uint64_t hdr; /* bytes of header skipped */
} zr;

static int zr_header(zr *z)
{
    unsigned char h[64];
    size_t avail = z->end - z->start;
    size_t want = avail < sizeof h ? avail : sizeof h;
    if (z->mode == 1) {
        z->hdr = 0;
        return 0;
    }
    if (tt_read(z->u, z->start, h, want)) return -1;
    if (z->mode == 0) {
        if (want < 2 || (h[0] & 0x0f) != 8 || ((h[0] << 8) | h[1]) % 31) return -1;
        z->hdr = 2 + ((h[1] & 0x20) ? 4 : 0);
        return 0;
    }
    /* gzip */
    if (want < 10 || h[0] != 0x1f || h[1] != 0x8b) return -1;
    uint64_t p = 10;
    int fl = h[3];
    unsigned char b[2];
    if (fl & 4) {
        if (tt_read(z->u, z->start + p, b, 2)) return -1;
        p += 2 + (b[0] | (b[1] << 8));
    }
    for (int k = 0; k < 2; k++)
        if (fl & (k ? 16 : 8)) {
            unsigned char c;
            do {
                if (tt_read(z->u, z->start + p++, &c, 1)) return -1;
            } while (c);
        }
    if (fl & 2) p += 2;
    z->hdr = p;
    return 0;
}
static int zr_start(zr *z, const zpt *pt)
{
    if (z->live) inflateEnd(&z->zs);
    memset(&z->zs, 0, sizeof z->zs);
    if (inflateInit2(&z->zs, -15) != Z_OK) return -1;
    z->live = 1;
    z->eof = 0;
    uint64_t in = z->start + z->hdr;
    z->hlen = 0;
    z->cur_out = 0;
    if (pt) {
        in = pt->in;
        z->cur_out = pt->out;
        if (pt->bits) {
            unsigned char c;
            if (tt_read(z->u, in - 1, &c, 1)) return -1;
            inflatePrime(&z->zs, pt->bits, c >> (8 - pt->bits));
        }
        if (pt->wlen) {
            inflateSetDictionary(&z->zs, pt->win + (WIN - pt->wlen), pt->wlen);
            memcpy(z->hist, pt->win + (WIN - pt->wlen), pt->wlen);
            z->hlen = pt->wlen;
        }
    }
    z->in_base = in;
    z->zs.avail_in = 0;
    z->zs.next_in = z->in;
    return 0;
}
static void zr_addpt(zr *z)
{
    if (z->npts == z->cap) {
        z->cap = z->cap ? z->cap * 2 : 64;
        z->pts = tt_xrealloc(z->pts, z->cap * sizeof *z->pts);
    }
    zpt *p = &z->pts[z->npts++];
    p->out = z->cur_out;
    p->in = z->in_base + (z->zs.next_in - z->in);
    p->bits = z->zs.data_type & 7;
    p->wlen = z->hlen < WIN ? z->hlen : WIN;
    p->win = tt_xrealloc(NULL, WIN);
    memset(p->win, 0, WIN);
    memcpy(p->win + (WIN - p->wlen), z->hist + (z->hlen - p->wlen), p->wlen);
    z->last_pt = z->cur_out;
    if (z->npts > 4096) { /* thin: double the span */
        z->span *= 2;
        int k = 0;
        for (int i = 0; i < z->npts; i++) {
            if (i % 2 == 0)
                z->pts[k++] = z->pts[i];
            else
                free(z->pts[i].win);
        }
        z->npts = k;
    }
}
/* inflate forward until cur_out >= end_out, copying [from,end_out) into dst */
static int zr_run(zr *z, uint64_t from, uint64_t end_out, unsigned char *dst)
{
    while (z->cur_out < end_out && !z->eof) {
        if (!z->zs.avail_in) {
            uint64_t abs = z->in_base + (z->zs.next_in - z->in);
            if (abs >= z->end) {
                z->eof = 1;
                break;
            }
            uint64_t len = z->end - abs;
            if (len > sizeof z->in) len = sizeof z->in;
            if (tt_read(z->u, abs, z->in, (size_t)len)) return -1;
            z->in_base = abs;
            z->zs.next_in = z->in;
            z->zs.avail_in = (uInt)len;
        }
        z->zs.next_out = z->outb;
        z->zs.avail_out = WIN;
        int r = inflate(&z->zs, Z_BLOCK);
        if (r == Z_NEED_DICT || r == Z_MEM_ERROR || r == Z_DATA_ERROR || r == Z_STREAM_ERROR) return -1;
        unsigned got = WIN - z->zs.avail_out;
        uint64_t o = z->cur_out;
        if (got) {
            if (z->hlen + got > sizeof z->hist) {
                memmove(z->hist, z->hist + z->hlen - WIN, WIN);
                z->hlen = WIN;
            }
            memcpy(z->hist + z->hlen, z->outb, got);
            z->hlen += got;
            z->cur_out += got;
            if (dst) {
                uint64_t lo = o > from ? o : from, hi = o + got < end_out ? o + got : end_out;
                if (hi > lo) memcpy(dst + (lo - from), z->outb + (lo - o), hi - lo);
            }
        }
        if (r == Z_STREAM_END) {
            z->eof = 1;
            z->total = (int64_t)z->cur_out;
            break;
        }
        if ((z->zs.data_type & 128) && !(z->zs.data_type & 64) && z->cur_out && z->cur_out - z->last_pt >= z->span)
            zr_addpt(z);
    }
    return 0;
}
static int zr_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    zr *z = s->p;
    /* the part of the request that the last inflate step already produced is still in the history window */
    if (z->live && (uint64_t)z->hlen <= z->cur_out && off >= z->cur_out - (uint64_t)z->hlen && off < z->cur_out) {
        size_t k = (size_t)(z->cur_out - off) < n ? (size_t)(z->cur_out - off) : n;
        memcpy(buf, z->hist + (off - (z->cur_out - (uint64_t)z->hlen)), k);
        buf = (unsigned char *)buf + k;
        off += k;
        n -= k;
        if (!n) return 0;
    }
    uint64_t want = off + n;
    /* choose a start: continue the live stream if it is behind us and no better point exists */
    const zpt *best = NULL;
    for (int i = 0; i < z->npts; i++)
        if (z->pts[i].out <= off) best = &z->pts[i];
    int restart = !z->live || off < z->cur_out - (z->hlen > 0 ? 0 : 0);
    if (!restart && best && best->out > z->cur_out) restart = 1;
    if (off < z->cur_out) restart = 1;
    if (restart && zr_start(z, best)) return -1;
    if (zr_run(z, off, want, buf)) return -1;
    if (z->cur_out < want) return -1; /* ran off the end */
    return 0;
}
static void zr_cl(tt_src *s)
{
    zr *z = s->p;
    if (z->live) inflateEnd(&z->zs);
    for (int i = 0; i < z->npts; i++)
        free(z->pts[i].win);
    free(z->pts);
    tt_close(z->u);
    free(z);
}
tt_src *tt_src_inflate(tt_src *under, uint64_t start, uint64_t end, int mode, int64_t usize)
{
    zr *z = calloc(1, sizeof *z);
    z->u = under;
    z->start = start;
    z->end = end;
    z->mode = mode;
    z->span = (usize > 0 && usize <= (1LL << 30))
                  ? (256u << 10)
                  : (4u << 20); /* small partitions: dense checkpoints make random reads (inodes) cheap */
    z->total = usize;
    if (zr_header(z)) {
        free(z);
        return NULL;
    }
    tt_src *s = calloc(1, sizeof *s);
    s->p = z;
    s->rd = zr_rd;
    s->cl = zr_cl;
    s->size = usize;
    snprintf(s->desc, sizeof s->desc, "inflate(%s)", under->desc);
    return s;
}

/* ------------------------------------------------------------------- VHD */
static uint64_t be64(const unsigned char *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}
static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

typedef struct {
    tt_src *u;
    int dynamic;
    uint64_t vsize, bsz, bm; /* block size, bitmap bytes */
    uint32_t *bat;
    uint32_t nbat;
} vhd;
static int vhd_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    vhd *v = s->p;
    unsigned char *b = buf;
    if (!v->dynamic) return tt_read(v->u, off, buf, n);
    while (n) {
        uint64_t bi = off / v->bsz, bo = off % v->bsz;
        size_t len = v->bsz - bo < n ? (size_t)(v->bsz - bo) : n;
        if (bi >= v->nbat || v->bat[bi] == 0xFFFFFFFFu)
            memset(b, 0, len);
        else if (tt_read(v->u, (uint64_t)v->bat[bi] * 512 + v->bm + bo, b, len))
            return -1;
        b += len;
        off += len;
        n -= len;
    }
    return 0;
}
static void vhd_cl(tt_src *s)
{
    vhd *v = s->p;
    tt_close(v->u);
    free(v->bat);
    free(v);
}
tt_src *tt_src_vhd(tt_src *u)
{
    unsigned char f[512];
    if (u->size < 1024) return NULL;
    if (tt_read(u, u->size - 512, f, 512) || memcmp(f, "conectix", 8)) {
        if (tt_read(u, 0, f, 512) || memcmp(f, "conectix", 8)) return NULL;
    }
    uint32_t type = be32(f + 60);
    vhd *v = calloc(1, sizeof *v);
    v->u = u;
    v->vsize = be64(f + 48);
    if (type == 2)
        v->dynamic = 0;
    else if (type == 3 || type == 4) {
        unsigned char h[1024];
        if (type == 4) {
            free(v);
            return NULL;
        } /* differencing disks need their parent */
        if (tt_read(u, be64(f + 16), h, 1024) || memcmp(h, "cxsparse", 8)) {
            free(v);
            return NULL;
        }
        v->dynamic = 1;
        uint64_t table = be64(h + 16);
        v->nbat = be32(h + 28);
        v->bsz = be32(h + 32);
        v->bm = ((v->bsz / 512 + 7) / 8 + 511) / 512 * 512;
        v->bat = malloc((size_t)v->nbat * 4);
        unsigned char *raw = malloc((size_t)v->nbat * 4);
        if (!v->bat || !raw || tt_read(u, table, raw, (size_t)v->nbat * 4)) {
            free(raw);
            free(v->bat);
            free(v);
            return NULL;
        }
        for (uint32_t i = 0; i < v->nbat; i++)
            v->bat[i] = be32(raw + i * 4);
        free(raw);
    } else {
        free(v);
        return NULL;
    }
    tt_src *s = calloc(1, sizeof *s);
    s->p = v;
    s->rd = vhd_rd;
    s->cl = vhd_cl;
    s->size = (int64_t)v->vsize;
    snprintf(s->desc, sizeof s->desc, "vhd(%s)", u->desc);
    return s;
}

int tt_vhd_footer(uint64_t size, uint8_t f[512])
{
    memset(f, 0, 512);
    memcpy(f, "conectix", 8);
    f[11] = 2; /* features: reserved bit */
    f[13] = 1; /* file format version 1.0 */
    for (int i = 0; i < 8; i++)
        f[16 + i] = 0xff; /* fixed disk: data offset all ones */
    uint32_t ts = (uint32_t)(tt_now() - 946684800);
    f[24] = ts >> 24;
    f[25] = ts >> 16;
    f[26] = ts >> 8;
    f[27] = ts;
    memcpy(f + 28, "tivt", 4);
    f[33] = 1;
    f[35] = 0;
    memcpy(f + 36, "Wi2k", 4);
    for (int i = 0; i < 8; i++) {
        f[40 + i] = size >> (56 - 8 * i);
        f[48 + i] = size >> (56 - 8 * i);
    }
    /* CHS per the VHD spec */
    uint64_t sec = size / 512;
    if (sec > 65535ULL * 16 * 255) sec = 65535ULL * 16 * 255;
    uint32_t spt, heads, cth;
    if (sec >= 65535ULL * 16 * 63) {
        spt = 255;
        heads = 16;
        cth = (uint32_t)(sec / spt);
    } else {
        spt = 17;
        cth = (uint32_t)(sec / spt);
        heads = (cth + 1023) / 1024;
        if (heads < 4) heads = 4;
        if (cth >= heads * 1024 || heads > 16) {
            spt = 31;
            heads = 16;
            cth = (uint32_t)(sec / spt);
        }
        if (cth >= heads * 1024) {
            spt = 63;
            heads = 16;
            cth = (uint32_t)(sec / spt);
        }
    }
    uint32_t cyl = cth / heads;
    f[56] = cyl >> 8;
    f[57] = cyl;
    f[58] = heads;
    f[59] = spt;
    f[63] = 2; /* fixed */
    uint8_t id[16];
    tt_random(id, 16);
    id[6] = (id[6] & 0x0f) | 0x40;
    id[8] = (id[8] & 0x3f) | 0x80;
    memcpy(f + 68, id, 16);
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++)
        sum += f[i];
    sum = ~sum;
    f[64] = sum >> 24;
    f[65] = sum >> 16;
    f[66] = sum >> 8;
    f[67] = sum;
    return 0;
}

/* ------------------------------------------------------------------- ZIP */
static uint16_t le16(const unsigned char *p)
{
    return p[0] | p[1] << 8;
}
static uint32_t le32(const unsigned char *p)
{
    return p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t le64(const unsigned char *p)
{
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

tt_src *tt_src_zip(tt_src *u, char *name, size_t nl)
{
    if (u->size < 22) return NULL;
    size_t tail = u->size < 70000 ? (size_t)u->size : 70000;
    unsigned char *t = malloc(tail);
    if (!t || tt_read(u, u->size - tail, t, tail)) {
        free(t);
        return NULL;
    }
    long e = -1;
    for (long i = (long)tail - 22; i >= 0; i--)
        if (t[i] == 'P' && t[i + 1] == 'K' && t[i + 2] == 5 && t[i + 3] == 6) {
            e = i;
            break;
        }
    if (e < 0) {
        free(t);
        return NULL;
    }
    uint64_t cdoff = le32(t + e + 16);
    uint64_t eoff = u->size - tail + e;
    if (cdoff == 0xffffffffu && e >= 20 && le32(t + e - 20) == 0x07064b50) {
        unsigned char z64[56];
        uint64_t loc = le64(t + e - 20 + 8);
        if (tt_read(u, loc, z64, 56) || le32(z64) != 0x06064b50) {
            free(t);
            return NULL;
        }
        cdoff = le64(z64 + 48);
    }
    free(t);
    (void)eoff;
    unsigned char ch[46];
    if (tt_read(u, cdoff, ch, 46) || le32(ch) != 0x02014b50) return NULL;
    uint64_t csize = le32(ch + 20), usize = le32(ch + 24), lho = le32(ch + 42);
    int method = le16(ch + 10);
    unsigned nlen = le16(ch + 28), xlen = le16(ch + 30);
    char nm[512] = {0};
    if (nlen >= sizeof nm) nlen = sizeof nm - 1;
    if (tt_read(u, cdoff + 46, nm, nlen)) return NULL;
    if (xlen) {
        unsigned char *x = malloc(xlen);
        if (x && !tt_read(u, cdoff + 46 + le16(ch + 28), x, xlen)) {
            for (unsigned i = 0; i + 4 <= xlen;) {
                unsigned id = le16(x + i), sz = le16(x + i + 2);
                if (id == 1) {
                    unsigned o = i + 4;
                    if (usize == 0xffffffffu && o + 8 <= xlen) {
                        usize = le64(x + o);
                        o += 8;
                    }
                    if (csize == 0xffffffffu && o + 8 <= xlen) {
                        csize = le64(x + o);
                        o += 8;
                    }
                    if (lho == 0xffffffffu && o + 8 <= xlen) {
                        lho = le64(x + o);
                    }
                }
                i += 4 + sz;
            }
        }
        free(x);
    }
    unsigned char lh[30];
    if (tt_read(u, lho, lh, 30) || le32(lh) != 0x04034b50) return NULL;
    uint64_t data = lho + 30 + le16(lh + 26) + le16(lh + 28);
    if (name) snprintf(name, nl, "%s", nm);
    if (method == 0) return tt_src_slice(u, data, usize, 1);
    if (method == 8) return tt_src_inflate(u, data, data + csize, 1, (int64_t)usize);
    return NULL;
}

/* ---------------------------------------------------------------- drive list */
#ifdef __APPLE__
#include <sys/mount.h>
/* "diskutil info /dev/diskN" (text, present since Mac OS X 10.3): the media name, and whether it is an internal
 * disk. An IDE or SATA drive in the Mac itself counts as internal, so that is only a label, not a reason to hide it. */
static void drive_info(int n, char *name, size_t nn, int *internal, uint64_t *size)
{
    char cmd[80], line[256];
    snprintf(cmd, sizeof cmd, "diskutil info /dev/disk%d 2>/dev/null", n);
    FILE *f = popen(cmd, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *c = strchr(line, ':');
        if (!c) continue;
        *c = 0;
        c++;
        while (*c == ' ')
            c++;
        c[strcspn(c, "\r\n")] = 0;
        char *key = line;
        while (*key == ' ')
            key++;
        char *paren = strchr(c, '(');
        unsigned long long by;
        if ((!strcmp(key, "Disk Size") || !strcmp(key, "Total Size")) && paren && sscanf(paren, "(%llu", &by) == 1)
            *size = by;
        if (!strcmp(key, "Internal") && !strncmp(c, "Yes", 3)) *internal = 1;             /* Mac OS X 10.3 to 10.4 */
        if (!strcmp(key, "Device Location") && !strncmp(c, "Internal", 8)) *internal = 1; /* later */
        if ((!strcmp(key, "Device / Media Name") || !strcmp(key, "Media Name")) && !name[0])
            snprintf(name, nn, "%s", c);
    }
    pclose(f);
}
/* disk numbers that hold a mounted volume (the startup disk and anything in use): not offered */
static unsigned long long mounted_disks(void)
{
    unsigned long long m = 0;
    int cnt = getfsstat(NULL, 0, MNT_NOWAIT);
    if (cnt <= 0) return 0;
    struct statfs *fs = malloc((size_t)cnt * sizeof *fs);
    if (!fs) return 0;
    cnt = getfsstat(fs, (int)((size_t)cnt * sizeof *fs), MNT_NOWAIT);
    for (int i = 0; i < cnt; i++) {
        int n;
        if (sscanf(fs[i].f_mntfromname, "/dev/disk%d", &n) != 1 || n < 0 || n >= 64) continue;
        m |= 1ULL << n;
        /* an APFS volume lives in a container on a physical disk: that disk is in use too */
        char cmd[96], line[256];
        snprintf(cmd, sizeof cmd, "diskutil info /dev/disk%d 2>/dev/null", n);
        FILE *f = popen(cmd, "r");
        if (!f) continue;
        while (fgets(line, sizeof line, f)) {
            char *k = strstr(line, "APFS Physical Store:");
            int pn;
            if (k && (k = strstr(k, "disk")) && sscanf(k, "disk%d", &pn) == 1 && pn >= 0 && pn < 64) m |= 1ULL << pn;
        }
        pclose(f);
    }
    free(fs);
    return m;
}
int tt_list_drives(tt_drive *d, int max)
{
    int cnt = 0;
    unsigned long long busy = mounted_disks();
    for (int i = 0; i < 32 && cnt < max; i++) {
        char p[32];
        struct stat st;
        snprintf(p, sizeof p, "/dev/rdisk%d", i);
        if (stat(p, &st) || (busy >> i & 1)) continue;
        tt_drive *x = &d[cnt];
        memset(x, 0, sizeof *x);
        snprintf(x->path, sizeof x->path, "%s", p);
        int internal = 0;
        drive_info(i, x->name, sizeof x->name, &internal, &x->size);
        if (internal) {
            size_t l = strlen(x->name);
            snprintf(x->name + l, sizeof x->name - l, "%s(internal)", l ? " " : "");
        }
        tt_fd f = tt_fd_open(p, 0);
        if (f != TT_BADFD) {
            int64_t sz = 0;
            uint32_t bs = 512;
            if (tt_fd_is_device(f, &sz, &bs)) x->size = (uint64_t)sz;
            tt_fd_close(f);
        }
        cnt++;
    }
    return cnt;
}
#endif
