/* One entry point for anything TiVoTool can open: disk images, VHDs, zips, backups; mounts MFS and ext partitions. */
#include "tt.h"
#include <ctype.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char name[80];
    tt_fs *fs;
} mount;
typedef struct {
    mount m[32];
    int n;
} mroot;

static int mr_split(mroot *r, const char *path, int *which, const char **rest)
{
    while (*path == '/')
        path++;
    const char *sl = strchr(path, '/');
    size_t l = sl ? (size_t)(sl - path) : strlen(path);
    for (int i = 0; i < r->n; i++)
        if (strlen(r->m[i].name) == l && !strncmp(r->m[i].name, path, l)) {
            *which = i;
            *rest = sl ? sl : "/";
            return 0;
        }
    return -1;
}

static int mr_readdir(tt_fs *f, const char *path, tt_dirent **out, int *n)
{
    mroot *r = f->p;
    const char *p = path;
    while (*p == '/')
        p++;
    if (!*p) {
        tt_dirent *o = calloc(r->n + 1, sizeof *o);
        if (!o) return -1;
        for (int i = 0; i < r->n; i++) {
            snprintf(o[i].name, sizeof o[i].name, "%s", r->m[i].name);
            o[i].is_dir = 1;
            o[i].kind = 4;
        }
        *out = o;
        *n = r->n;
        return 0;
    }
    int w;
    const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    return r->m[w].fs->readdir(r->m[w].fs, rest, out, n);
}
static int mr_stat(tt_fs *f, const char *path, tt_dirent *o)
{
    mroot *r = f->p;
    const char *p = path;
    while (*p == '/')
        p++;
    memset(o, 0, sizeof *o);
    if (!*p) {
        o->is_dir = 1;
        return 0;
    }
    int w;
    const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    if (!strcmp(rest, "/")) {
        snprintf(o->name, sizeof o->name, "%s", r->m[w].name);
        o->is_dir = 1;
        return 0;
    }
    return r->m[w].fs->stat(r->m[w].fs, rest, o);
}
static int64_t mr_read(tt_fs *f, const char *path, uint64_t off, void *buf, size_t n)
{
    mroot *r = f->p;
    int w;
    const char *rest;
    if (mr_split(r, path, &w, &rest)) return -1;
    return r->m[w].fs->read(r->m[w].fs, rest, off, buf, n);
}
static void mr_cl(tt_fs *f)
{
    mroot *r = f->p;
    for (int i = 0; i < r->n; i++)
        tt_fs_close(r->m[i].fs);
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
        for (char *c = r->m[r->n].name; *c; c++)
            if (*c == '/') *c = '_';
        r->n++;
    }
}

static tt_fs *make_root(mroot *r)
{
    tt_fs *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    snprintf(f->kind, sizeof f->kind, "root");
    f->p = r;
    f->readdir = mr_readdir;
    f->stat = mr_stat;
    f->read = mr_read;
    f->cl = mr_cl;
    return f;
}


/* ---------------------------------------------------------------- TiVo OS version */
static int read_small(tt_fs *f, const char *path, char *buf, size_t max)
{
    tt_dirent st;
    if (f->stat(f, path, &st) || st.is_dir || !st.size || st.size > max - 1) return -1;
    int64_t n = f->read(f, path, 0, buf, (size_t)st.size);
    if (n <= 0) return -1;
    buf[n] = 0;
    return (int)n;
}

/* "11.0n.K1-01-2-652" -> version 11.0n.K1, platform 2, model 652 (the version itself can contain a
 * hyphen: 9.3.2c.2016.09.10-1318) */
static void parse_swname(const char *name, tt_osver *o)
{
    snprintf(o->full, sizeof o->full, "%s", name);
    snprintf(o->version, sizeof o->version, "%s", name);
    const char *h[3] = {0};
    int nh = 0;
    for (const char *c = name + strlen(name); c > name && nh < 3; c--)
        if (c[-1] == '-') h[nh++] = c - 1;
    if (nh == 3 && h[0][1] && h[1][1]) {
        snprintf(o->model, sizeof o->model, "%s", h[0] + 1);
        o->platform = atoi(h[1] + 1);
        snprintf(o->version, sizeof o->version, "%.*s", (int)(h[2] - name), name);
    }
}

int tt_image_bootparams(tt_image *im, char *out, size_t n)
{
    tt_disk *d = im->disk ? im->disk : (im->bak ? tt_bak_disk(im->bak) : NULL);
    uint8_t b[512];
    if (!d || tt_read(d->src, 0, b, 512) || b[0] != 0x14 || b[1] != 0x92) return -1;
    size_t w = 0;
    for (size_t i = 4; i < 508 && w + 2 < n;) { /* NUL separated strings, ended by an empty one */
        if (!b[i]) {
            if (!b[i + 1]) break;
            if (w && out[w - 1] != ' ') out[w++] = ' ';
            i++;
            continue;
        }
        if (b[i] == ' ' && (!w || out[w - 1] == ' ')) {
            i++;
            continue;
        }
        out[w++] = isprint(b[i]) ? (char)b[i] : '?';
        i++;
    }
    out[w] = 0;
    return w ? 0 : -1;
}

int tt_os_versions(tt_image *im, tt_osver *out, int max)
{
    int n = 0;
    tt_fs *f = im->root;
    if (!f) return 0;
    tt_dirent *de = NULL;
    int nd = 0;
    char buf[4096], act[4096];
    /* 1. MFS: /SwSystem/ACTIVE is a copy of the record named after the running version */
    if (!f->readdir(f, "/MFS/SwSystem", &de, &nd)) {
        int alen = read_small(f, "/MFS/SwSystem/ACTIVE", act, sizeof act), pick = -1;
        for (int i = 0; i < nd && alen > 0; i++) {
            if (!strcmp(de[i].name, "ACTIVE") || de[i].is_dir || de[i].size != (uint64_t)alen) continue;
            char path[320];
            snprintf(path, sizeof path, "/MFS/SwSystem/%s", de[i].name);
            int l = read_small(f, path, buf, sizeof buf);
            if (l == alen && !memcmp(buf, act, (size_t)l)) {
                if (pick < 0) pick = i;
            }
        }
        int only = -1, others = 0;
        for (int i = 0; i < nd; i++)
            if (strcmp(de[i].name, "ACTIVE") && !de[i].is_dir) {
                only = i;
                others++;
            }
        if (pick < 0 && others == 1) pick = only;
        for (int i = 0; i < nd && n < max; i++) {
            if (!strcmp(de[i].name, "ACTIVE") || de[i].is_dir) continue;
            if (i != pick && others > 4)
                continue; /* multi-model images list a record per model: show only the active one */
            tt_osver *o = &out[n++];
            memset(o, 0, sizeof *o);
            parse_swname(de[i].name, o);
            snprintf(o->source, sizeof o->source, "MFS /SwSystem");
            o->active = i == pick;
        }
        tt_dirents_free(de);
    }
    /* 2. every root partition's /etc/build-version */
    char bp[256] = "";
    int rootnum = 0;
    if (!tt_image_bootparams(im, bp, sizeof bp)) {
        const char *r = strstr(bp, "root=/dev/hd");
        if (r) rootnum = atoi(r + 13);
    }
    de = NULL;
    nd = 0;
    if (!f->readdir(f, "/", &de, &nd)) {
        for (int i = 0; i < nd && n < max; i++) {
            if (!de[i].is_dir || !strcmp(de[i].name, "MFS") || !isdigit((unsigned char)de[i].name[0])) continue;
            char path[320];
            snprintf(path, sizeof path, "/%s/etc/build-version", de[i].name);
            if (read_small(f, path, buf, sizeof buf) < 0) continue;
            tt_osver *o = &out[n++];
            memset(o, 0, sizeof *o);
            char *nl = strchr(buf, '\n');
            char l1[512], l2[512] = "";
            snprintf(l1, sizeof l1, "%.*s", nl ? (int)(nl - buf) : (int)strlen(buf), buf);
            if (nl) snprintf(l2, sizeof l2, "%.*s", (int)strcspn(nl + 1, "\r\n"), nl + 1);
            /* line 1: branch @changelist date flavor [] features...   keep up to the flavor */
            {
                char a[64] = "", b2[64] = "", c2[64] = "", d2[64] = "";
                sscanf(l1, "%63s %63s %63s %63s", a, b2, c2, d2);
                snprintf(o->build, sizeof o->build, "%s %s %s %s", a, b2, c2, d2);
            }
            {
                char t1[64] = "", t2[64] = "", t3[64] = "";
                sscanf(l1, "%63s %63s %63s", t1, t2, t3);
                snprintf(o->date, sizeof o->date, "%s", t3);
            }
            /* line 2: tokens; the version is the longest one that ends in -NN-N */
            size_t best = 0;
            for (char *tok = strtok(l2, " \t"); tok; tok = strtok(NULL, " \t")) {
                size_t l = strlen(tok);
                if (l > 5 && tok[l - 2] == '-' && isdigit((unsigned char)tok[l - 1]) && tok[l - 5] == '-' &&
                    isdigit((unsigned char)tok[l - 4]) && isdigit((unsigned char)tok[l - 3]) && l > best) {
                    best = l;
                    snprintf(o->full, sizeof o->full, "%s", tok);
                    snprintf(o->version, sizeof o->version, "%.*s", (int)(l - 5), tok);
                    o->platform = tok[l - 1] - '0';
                }
            }
            if (!o->version[0]) snprintf(o->version, sizeof o->version, "unknown");
            snprintf(o->source, sizeof o->source, "%s", de[i].name);
            int pn = atoi(de[i].name);
            o->active = rootnum && pn == rootnum;
        }
        tt_dirents_free(de);
    }
    return n;
}

static void fill_osver(tt_image *im)
{
    tt_osver v[16];
    int n = tt_os_versions(im, v, 16);
    im->osver[0] = 0;
    size_t w = 0;
    for (int i = 0; i < n && w < sizeof im->osver - 2; i++) {
        const tt_osver *o = &v[i];
        w += (size_t)snprintf(im->osver + w, sizeof im->osver - w, "%sTiVo software %s%s%s%s%s%s%s [%s]%s",
                              i ? "\n" : "", o->version, o->model[0] ? " (TCD" : "", o->model, o->model[0] ? ")" : "",
                              o->platform ? (o->platform == 1 ? ", Series 1" : ", Series 2 or later") : "",
                              o->date[0] ? ", built " : "", o->date, o->source, o->active ? " active" : "");
    }
}

tt_image *tt_image_open(const char *path, const char *cache, char *err, size_t el)
{
    tt_image *im = calloc(1, sizeof *im);
    snprintf(im->path, sizeof im->path, "%s", path);
    uint8_t m4[4] = {0};
    tt_src *peek = tt_src_file(path, 0);
    if (!peek) {
        snprintf(err, el, "cannot open %s", path);
        free(im);
        return NULL;
    }
    int isbak =
        !tt_read(peek, 0, m4, 4) && (!memcmp(m4, "TBAK", 4) || !memcmp(m4, "KABT", 4) || !memcmp(m4, "TBK3", 4) ||
                                     !memcmp(m4, "3KBT", 4) || !memcmp(m4, "MFSL", 4));
    tt_close(peek);
    mroot *r = calloc(1, sizeof *r);
    if (isbak) {
        im->bak = tt_bak_open(path, cache, err, el);
        if (!im->bak) {
            free(r);
            free(im);
            return NULL;
        }
        snprintf(im->fmt, sizeof im->fmt, "%s", tt_bak_version(im->bak) == 3 ? "tbk-v3" : "tbk-v1");
        tt_bak_info(im->bak, im->info, sizeof im->info);
        if (tt_bak_disk(im->bak))
            mount_disk(im, tt_bak_disk(im->bak), r);
        else if (tt_bak_mfs_fs(im->bak)) {
            r->m[r->n].fs = tt_bak_mfs_fs(im->bak);
            snprintf(r->m[r->n].name, 80, "MFS");
            r->n++;
        }
        /* the v3 mfs fs is owned by the backup; detach it from the root on teardown */
    } else {
        im->disk = tt_disk_open(path, 0, cache, err, el);
        if (!im->disk) {
            free(r);
            free(im);
            return NULL;
        }
        snprintf(im->fmt, sizeof im->fmt, "%s", im->disk->fmt);
        snprintf(im->info, sizeof im->info, "%s image%s%s, %llu sectors, %d partitions", im->disk->fmt,
                 im->disk->swab ? ", byte swapped" : "", im->disk->lsb ? ", little-endian" : "",
                 (unsigned long long)im->disk->sectors, im->disk->nparts);
        mount_disk(im, im->disk, r);
    }
    im->root = make_root(r);
    fill_osver(im);
    return im;
}

void tt_image_close(tt_image *im)
{
    if (!im) return;
    if (im->bak && !tt_bak_disk(im->bak) && im->root) {
        mroot *r = im->root->p;
        for (int i = 0; i < r->n; i++)
            if (r->m[i].fs == tt_bak_mfs_fs(im->bak)) r->m[i].fs = NULL; /* owned by the backup */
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
    while (v >= 1024 && i < 4) {
        v /= 1024;
        i++;
    }
    if (i == 0)
        snprintf(out, sz, "%llu B", (unsigned long long)n);
    else
        snprintf(out, sz, "%.1f %s", v, u[i]);
}
