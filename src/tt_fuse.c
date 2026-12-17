/* FUSE driver (libfuse 2 API: macFUSE, fuse-t, Linux libfuse). Read-only view of the same virtual tree the app shows.
 */
#include "tt.h"

#ifdef HAVE_FUSE
#define FUSE_USE_VERSION  26
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fuse.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static tt_image *g_img;

static int x_getattr(const char *path, struct stat *st)
{
    tt_dirent e;
    memset(st, 0, sizeof *st);
    if (g_img->root->stat(g_img->root, path, &e)) return -ENOENT;
    st->st_mode = e.is_dir ? S_IFDIR | 0555 : S_IFREG | 0444;
    st->st_nlink = e.is_dir ? 2 : 1;
    st->st_size = (off_t)e.size;
    st->st_mtime = e.mtime;
    st->st_atime = e.mtime;
    st->st_ctime = e.mtime;
    return 0;
}
static int x_readdir(const char *path, void *buf, fuse_fill_dir_t fill, off_t off, struct fuse_file_info *fi)
{
    (void)off;
    (void)fi;
    tt_dirent *d;
    int n;
    if (g_img->root->readdir(g_img->root, path, &d, &n)) return -ENOENT;
    fill(buf, ".", NULL, 0);
    fill(buf, "..", NULL, 0);
    for (int i = 0; i < n; i++)
        fill(buf, d[i].name, NULL, 0);
    tt_dirents_free(d);
    return 0;
}
static int x_open(const char *path, struct fuse_file_info *fi)
{
    tt_dirent e;
    if (g_img->root->stat(g_img->root, path, &e)) return -ENOENT;
    if ((fi->flags & O_ACCMODE) != O_RDONLY) return -EROFS;
    return 0;
}
static int x_read(const char *path, char *buf, size_t size, off_t off, struct fuse_file_info *fi)
{
    (void)fi;
    int64_t r = g_img->root->read(g_img->root, path, (uint64_t)off, buf, size);
    return r < 0 ? -EIO : (int)r;
}
static struct fuse_operations ops = {.getattr = x_getattr, .readdir = x_readdir, .open = x_open, .read = x_read};

int tt_fuse_main(int argc, char **argv)
{
    /* argv: tivotool <image> <mountpoint> [fuse options] */
    if (argc < 3) {
        fprintf(stderr, "usage: tivotool mount <image> <mountpoint> [-f] [-o opts]\n");
        return 2;
    }
    char e[256] = "";
    g_img = tt_image_open(argv[1], NULL, e, sizeof e);
    if (!g_img) {
        fprintf(stderr, "tivotool: %s: %s\n", argv[1], e);
        return 1;
    }
    char *fargv[16];
    int fargc = 0;
    fargv[fargc++] = argv[0];
    for (int i = 2; i < argc && fargc < 14; i++)
        fargv[fargc++] = argv[i];
    fargv[fargc++] = "-o";
    fargv[fargc++] = "ro,fsname=tivotool,volname=TiVo";
    fargv[fargc] = NULL;
    int rc = fuse_main(fargc, fargv, &ops, NULL);
    tt_image_close(g_img);
    return rc;
}
#else
#include <stdio.h>
int tt_fuse_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    fprintf(
        stderr,
        "tivotool: this build has no FUSE support. Install macFUSE/fuse-t or libfuse and rebuild with 'make FUSE=1'.\n");
    return 1;
}
#endif
