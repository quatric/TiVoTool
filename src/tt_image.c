/* One entry point for anything TiVoTool can open: disk images, VHDs, zips, backups; mounts MFS and ext partitions. */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char name[80]; tt_fs *fs; } mount;
typedef struct { mount m[32]; int n; } mroot;

static int mr_split(mroot *r, const char *path, int *which, const char **rest)
{
    while (*path == '/') path++;
    const char *sl = strchr(path, '/');
    size_t l = sl ? (size_t)(sl - path) : strlen(path);
    for (int i = 0; i < r->n; i++)
        if (strlen(r->m[i].name) == l && !strncmp(r->m[i].name, path, l)) { *which = i; *rest = sl ? sl : "/"; return 0; }
    return -1;
}

static int mr_readdir(tt_fs *f, const char *path, tt_dirent **out, int *n)
{
    mroot *r = f->p;
    const char *p = path;
    while (*p == '/') p++;
    if (!*p) {
        tt_dirent *o = calloc(r->n + 1, sizeof *o);
        for (int i = 0; i < r->n; i++) { snprintf(o[i].name, sizeof o[i].name, "%s", r->m[i].name); o[i].is_dir = 1; o[i].kind = 4; }
        *out = o; *n = r->n;
        return 0;
    }
    int w; const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    return r->m[w].fs->readdir(r->m[w].fs, rest, out, n);
}
static int mr_stat(tt_fs *f, const char *path, tt_dirent *o)
{
    mroot *r = f->p;
    const char *p = path;
    while (*p == '/') p++;
    memset(o, 0, sizeof *o);
    if (!*p) { o->is_dir = 1; return 0; }
    int w; const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    if (!strcmp(rest, "/")) { snprintf(o->name, sizeof o->name, "%s", r->m[w].name); o->is_dir = 1; return 0; }
    return r->m[w].fs->stat(r->m[w].fs, rest, o);
}
static int64_t mr_read(tt_fs *f, const char *path, uint64_t off, void *buf, size_t n)
{
    mroot *r = f->p;
    int w; const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    return r->m[w].fs->read(r->m[w].fs, rest, off, buf, n);
}
static void mr_cl(tt_fs *f)
{
    mroot *r = f->p;
    for (int i = 0; i < r->n; i++) tt_fs_close(r->m[i].fs);
    free(r);
}

void tt_fs_close(tt_fs *f)
{
    if (!f) return;
    if (f->cl) f->cl(f);
    free(f);
}

static void mount_disk(tt_image *im, tt_disk *d, mroot *r)
{
    char err[160] = "";
    tt_mfs *m = tt_mfs_open(d, err, sizeof err);
    if (m) {
        r->m[r->n].fs = tt_mfs_fs(m, 1);
        snprintf(r->m[r->n].name, sizeof r->m[r->n].name, "MFS");
        r->n++;
    } else if (strcmp(err, "no MFS partitions on this disk")) {
        size_t l = strlen(im->info);
        snprintf(im->info + l, sizeof im->info - l, "%sMFS: %s", l ? "; " : "", err);
    }
    for (int i = 0; i < d->nparts && r->n < 32; i++) {
        const tt_part *p = &d->parts[i];
        const char *k = tt_part_kind(p);
        if (strcmp(k, "ext") && strcmp(k, "?")) continue;
        char e2[160];
        tt_fs *f = tt_ext_open(d, p, e2, sizeof e2);
        if (!f) continue;
        r->m[r->n].fs = f;
        snprintf(r->m[r->n].name, sizeof r->m[r->n].name, "%d-%s", p->num, p->name[0] ? p->name : "ext");
        for (char *c = r->m[r->n].name; *c; c++) if (*c == '/') *c = '_';
        r->n++;
    }
}

static tt_fs *make_root(mroot *r)
{
    tt_fs *f = calloc(1, sizeof *f);
    snprintf(f->kind, sizeof f->kind, "root");
    f->p = r; f->readdir = mr_readdir; f->stat = mr_stat; f->read = mr_read; f->cl = mr_cl;
    return f;
}

tt_image *tt_image_open(const char *path, const char *cache, char *err, size_t el)
{
    tt_image *im = calloc(1, sizeof *im);
    snprintf(im->path, sizeof im->path, "%s", path);
    uint8_t m4[4] = {0};
    tt_src *peek = tt_src_file(path, 0);
    if (!peek) { snprintf(err, el, "cannot open %s", path); free(im); return NULL; }
    int isbak = !tt_read(peek, 0, m4, 4) && (!memcmp(m4, "TBAK", 4) || !memcmp(m4, "KABT", 4) || !memcmp(m4, "TBK3", 4) || !memcmp(m4, "3KBT", 4) || !memcmp(m4, "MFSL", 4));
    tt_close(peek);
    mroot *r = calloc(1, sizeof *r);
    if (isbak) {
        im->bak = tt_bak_open(path, cache, err, el);
        if (!im->bak) { free(r); free(im); return NULL; }
        snprintf(im->fmt, sizeof im->fmt, "%s", tt_bak_version(im->bak) == 3 ? "tbk-v3" : "tbk-v1");
        tt_bak_info(im->bak, im->info, sizeof im->info);
        if (tt_bak_disk(im->bak)) mount_disk(im, tt_bak_disk(im->bak), r);
        else if (tt_bak_mfs_fs(im->bak)) { r->m[r->n].fs = tt_bak_mfs_fs(im->bak); snprintf(r->m[r->n].name, 80, "MFS"); r->n++; }
        /* the v3 mfs fs is owned by the backup; detach it from the root on teardown */
    } else {
        im->disk = tt_disk_open(path, 0, cache, err, el);
        if (!im->disk) { free(r); free(im); return NULL; }
        snprintf(im->fmt, sizeof im->fmt, "%s", im->disk->fmt);
        snprintf(im->info, sizeof im->info, "%s image%s%s, %llu sectors, %d partitions", im->disk->fmt, im->disk->swab ? ", byte swapped" : "",
                 im->disk->lsb ? ", little-endian" : "", (unsigned long long)im->disk->sectors, im->disk->nparts);
        mount_disk(im, im->disk, r);
    }
    im->root = make_root(r);
    return im;
}

void tt_image_close(tt_image *im)
{
    if (!im) return;
    if (im->bak && !tt_bak_disk(im->bak) && im->root) {
        mroot *r = im->root->p;
        for (int i = 0; i < r->n; i++) if (r->m[i].fs == tt_bak_mfs_fs(im->bak)) r->m[i].fs = NULL; /* owned by the backup */
        /* tt_fs_close on NULL is a no-op */
    }
    tt_fs_close(im->root);
    if (im->bak) tt_bak_close(im->bak);
    if (im->disk) tt_disk_close(im->disk);
    free(im);
}

void tt_fmt_size(uint64_t n, char *out, size_t sz)
{
    const char *u[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)n;
    int i = 0;
    while (v >= 1024 && i < 4) { v /= 1024; i++; }
    if (i == 0) snprintf(out, sz, "%llu B", (unsigned long long)n);
    else snprintf(out, sz, "%.1f %s", v, u[i]);
}
