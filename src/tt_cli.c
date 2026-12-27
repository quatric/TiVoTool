/* tivotool: command line front end. */
#include "tt.h"
#include "tt_os.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <signal.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

int tt_decrypt_main(int argc, char **argv);
#ifdef _WIN32
#include <strings.h>
static const char *strcasestr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, l)) return h;
    return NULL;
}
#endif
static volatile int g_stop;
static int g_owner_set;
static unsigned g_owner_uid, g_owner_gid;
static void on_sig(int s)
{
    (void)s;
    g_stop = 1;
}

static char g_bakerr[256];
static tt_disk *bakdisk(tt_bak *b)
{
    g_bakerr[0] = 0;
    return tt_bak_restore_disk(b, g_bakerr, sizeof g_bakerr);
}

static void usage(void)
{
    fputs(
        TT_NAME
        " " TT_VERSION " - TiVo disk, MFS and backup tool\n\n"
        "usage: tivotool <command> [options]\n\n"
        "  info <image>                      partitions, MFS and ext summary\n"
        "  ls <image> [path]                 list files (paths start with /MFS or /<n>-<partition>)\n"
        "  put <image> <mfs path> <file> [--new]   replace an MFS file's contents (--new: create a small file, up to 452 bytes, experimental) (img, fixed vhd in place; tbk/bak are restored once to <name>-edited.img, edit that from then on; --out writes a backup); --yes skips the warning\n"
        "  cat <image> <path>                write a file to stdout\n"
        "  qunlock <drive> [--yes] [--force] [--dry-run]   unlock a capacity-locked Quantum drive (Linux, Windows)\n"
        "  bootfix <disk> [--apply]          repair the boot partition bytes of a Series 5+ drive\n"
        "  divorce <disk> [--apply]          drop the eSATA expander mark from a 64-bit volume header\n"
        "  markclean <disk> [--apply]        have the TiVo clean up recordings with missing video (Series 2+)\n"
        "  capunlock <image> [--apply]       lift the Toshiba SD-H400 capacity lock\n"
        "  export <image> <recording> <out>  save a recording as TMF (showing.xml and video), or --xml\n"
        "  import <disk> <stream id> <file>  overwrite an existing stream's video (with --apply)\n"
        "  mfspurge <disk>                   zero unused space so images compress well (with --apply)\n"
        "  mfsck <disk>                      check MFS zone maps, inodes and block ownership (read only)\n"
        "  mfsstate <disk> --state <name>    set the volume state the TiVo sees at boot (with --apply)\n"
        "  mfsaddfix <disk> [--apply]       fold partitions added by MFS Tools back in (Series 5+)\n"
        "  apmfix <disk> [--apply]           merge partitions 15 and 16 (Series 4)\n"
        "  8tbprep <disk> [--apply]          free a partition slot for an 8 TB upgrade (Series 4)\n"
        "  dumpobj <image> <path|fsid>       print an MFS database object\n"
        "  drives                            list plugged-in drives (ls, get and put work on them; needs root/admin)\n"
        "  get <image> <path> [out]          copy a file or folder out of the image\n"
        "  backup <disk> <out> [-f raw|vhd|tbk|tbk3|live] [--swab|--no-swab] [--truncate]   (--truncate: raw only, stop after the last used data)\n"
        "                                    image a drive (device, raw, vhd, zip) to .img/.vhd/.tbk/.bak\n"
        "  restore <in> <disk> [--yes] [--swab|--no-swab] [--swap MiB] [--var MiB]\n"
        "                                    write an image or .tbk/.bak onto a drive or file\n"
        "  mfsexpand <image> [--apply]       show (or add) unused space as an extra MFS pair\n"
        "  mfsadd <disk> <app#> <media#> [--apply]   add two existing MFS partitions to the volume set\n"
        "  mfscopy <source> <dest> [--expand] [--supersize] [--yes]   copy a TiVo drive or image to another, optionally using the extra space\n"
        "  mfssupersize <image> [--size N] [--apply] [--yes] [--out new-backup]   set the disk configuration MaxDiskSize (default max) so the TiVo can use the whole drive; dry run unless --apply\n"
        "  verify <image> [--zones]          check volume header and zone map checksums (and zone map rebuild)\n"
        "  titles <image>                    list recording titles stored in the MFS database\n"
        "  osver <image>                     TiVo software version (MFS SwSystem records, /etc/build-version, boot parameters)\n"
        "  serve <image> [--port N] [--bind ADDR]   share the contents over HTTP\n"
        "  mount <image> <dir>               FUSE mount (builds with FUSE only)\n"
        "  decrypt <in.TiVo> <out> --mak KEY decrypt a downloaded .TiVo file to .ty\n"
        "  view <file.ty>                    open with mobipeg (downloaded on first use)\n"
        "  tivo discover                     find TiVos on the network (mDNS)\n"
        "  tivo remote <ip> <key>... [--rpc --mak KEY [--cert pem]] [--delay ms]\n"
        "                                    press remote keys (network remote on port 31339, or MindRPC with --rpc)\n"
        "  tivo nowplaying <ip> [--mak KEY]  list the recordings on a TiVo\n"
        "  tivo rpc <ip> <type> [json fields]   MindRPC request; tivo todo|seasonpasses <ip>; tivo delete|undelete <ip> <id>  [--mak KEY] [--cert pem]\n"
        "  tivo pull <ip> <number|text> <out> [--mak KEY] [--ts] [--decrypt out.mpg]\n"
        "                                    download a recording (TiVoToGo) and optionally decrypt it\n"
        "  tivo hmo <folder> [--port N] [--name NAME]   show a folder of MPEG files in the TiVo's My Shows (HMO)\n"
        "  credits                           what this project is built on\n"
        "  version\n",
        stderr);
}

static void prog(void *ud, uint64_t done, uint64_t total)
{
    (void)ud;
    static int last = -1;
    int pct = total ? (int)(done * 100 / total) : 0;
    if (pct != last) {
        last = pct;
        fprintf(stderr, "\r%3d%%", pct);
        if (pct >= 100) fputc('\n', stderr);
        fflush(stderr);
    }
}

static tt_image *open_img(const char *p)
{
    char e[256] = "";
    tt_image *im = tt_image_open(p, NULL, e, sizeof e);
    if (!im) fprintf(stderr, "tivotool: %s: %s\n", p, e);
    return im;
}

static int cmd_info(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    printf("%s\n%s\n%s%s\n", im->path, im->info, im->osver, im->osver[0] ? "\n" : "");
    tt_disk *d = im->disk ? im->disk : (im->bak ? tt_bak_disk(im->bak) : NULL);
    if (d) {
        printf(" #  %-28s %-20s %12s %12s  kind\n", "name", "type", "start", "sectors");
        for (int i = 0; i < d->nparts; i++) {
            char sz[32];
            tt_fmt_size(d->parts[i].sectors * 512, sz, sizeof sz);
            printf("%2d  %-28s %-20s %12llu %12llu  %s (%s)\n", d->parts[i].num, d->parts[i].name, d->parts[i].type,
                   (unsigned long long)d->parts[i].start, (unsigned long long)d->parts[i].sectors,
                   tt_part_kind(&d->parts[i]), sz);
        }
    }
    tt_dirent *top;
    int n;
    if (!im->root->readdir(im->root, "/", &top, &n)) {
        printf("\nmounted:");
        for (int i = 0; i < n; i++)
            printf(" /%s", top[i].name);
        printf("\n");
        tt_dirents_free(top);
    }
    if (im->disk) {
        char e[128];
        tt_mfs *m = tt_mfs_open(im->disk, e, sizeof e);
        if (m) {
            const char *z[] = {"inode", "application", "media"};
            printf("\nMFS: %s, %s endian, volumes: %s\n", tt_mfs_is64(m) ? "64-bit" : "32-bit",
                   tt_mfs_lsb(m) ? "little" : "big", tt_mfs_volumes(m));
            for (int t = 0; t < 3; t++) {
                char a[32], b[32];
                tt_fmt_size(tt_mfs_sectors(m, t) * 512, a, sizeof a);
                tt_fmt_size(tt_mfs_free(m, t) * 512, b, sizeof b);
                printf("  %-12s %10s total, %10s free\n", z[t], a, b);
            }
            tt_mfs_close(m);
        }
    }
    tt_image_close(im);
    return 0;
}

static int cmd_ls(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    const char *path = argc > 1 ? argv[1] : "/";
    tt_dirent *d;
    int n;
    if (im->root->readdir(im->root, path, &d, &n)) {
        fprintf(stderr, "tivotool: cannot list %s\n", path);
        tt_image_close(im);
        return 1;
    }
    for (int i = 0; i < n; i++) {
        char sz[32], when[32] = "-";
        tt_fmt_size(d[i].size, sz, sizeof sz);
        if (d[i].mtime) {
            time_t t = d[i].mtime;
            strftime(when, sizeof when, "%Y-%m-%d %H:%M", gmtime(&t));
        }
        printf("%c %10s  %s  %s%s\n", d[i].is_dir ? 'd' : '-', d[i].is_dir ? "" : sz, when, d[i].name,
               d[i].is_dir ? "/" : "");
    }
    tt_dirents_free(d);
    tt_image_close(im);
    return 0;
}

static int copy_file(tt_image *im, const char *path, FILE *out, uint64_t size)
{
    uint8_t *buf = malloc(1 << 20);
    uint64_t off = 0;
    while (off < size || size == 0) {
        int64_t r = im->root->read(im->root, path, off, buf, 1 << 20);
        if (r < 0) {
            free(buf);
            return -1;
        }
        if (r == 0) break;
        if (fwrite(buf, 1, (size_t)r, out) != (size_t)r) {
            free(buf);
            return -1;
        }
        off += (uint64_t)r;
        if (g_stop) break;
    }
    free(buf);
    return 0;
}

static int cmd_cat(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    tt_dirent st;
    if (im->root->stat(im->root, argv[1], &st)) {
        fprintf(stderr, "tivotool: %s: not found\n", argv[1]);
        tt_image_close(im);
        return 1;
    }
    int rc = copy_file(im, argv[1], stdout, st.size);
    tt_image_close(im);
    return rc ? 1 : 0;
}

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0755)
#endif

static int get_tree(tt_image *im, const char *path, const char *out)
{
    tt_dirent st;
    if (im->root->stat(im->root, path, &st)) return -1;
    if (!st.is_dir) {
        FILE *f = fopen(out, "wb");
        if (!f) {
            fprintf(stderr, "tivotool: cannot create %s\n", out);
            return -1;
        }
        fprintf(stderr, "%s\n", path);
        int rc = copy_file(im, path, f, st.size);
        fclose(f);
        return rc;
    }
    MKDIR(out);
    tt_dirent *d;
    int n;
    if (im->root->readdir(im->root, path, &d, &n)) return -1;
    int rc = 0;
    for (int i = 0; i < n && !g_stop; i++) {
        char sp[2048], dp[2048];
        snprintf(sp, sizeof sp, "%s%s%s", path, strcmp(path, "/") ? "/" : "", d[i].name);
        snprintf(dp, sizeof dp, "%s/%s", out, d[i].name);
        if (get_tree(im, sp, dp)) rc = -1;
    }
    tt_dirents_free(d);
    return rc;
}

static int cmd_get(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    const char *base = strrchr(argv[1], '/');
    const char *out = argc > 2 ? argv[2] : (base && base[1] ? base + 1 : "out");
    int rc = get_tree(im, argv[1], out);
    tt_image_close(im);
    return rc ? 1 : 0;
}

#ifndef _WIN32
#include <pthread.h>
static void *watch_main(void *p)
{
    char c;
    (void)p;
    if (read(0, &c, 1) >= 0) g_stop = 1;
    return NULL;
}
static void watch_stdin(void)
{
    pthread_t t;
    if (!pthread_create(&t, NULL, watch_main, NULL)) pthread_detach(t);
}
#else
static void watch_stdin(void) {}
#endif
/* a file made while running as root belongs to whoever asked */
static void give_back(const char *path)
{
#ifndef _WIN32
    if (g_owner_set && strncmp(path, "/dev/", 5)) (void)!chown(path, g_owner_uid, g_owner_gid);
#else
    (void)path;
#endif
}
static int copy_opts(int argc, char **argv, int first, tt_copy_opts *o)
{
    memset(o, 0, sizeof *o);
    o->swab_out = -1;
    o->level = 6;
    o->progress = prog;
    o->cancel = &g_stop;
    for (int i = first; i < argc; i++) {
        if (!strcmp(argv[i], "--swab"))
            o->swab_out = 1;
        else if (!strcmp(argv[i], "--no-swab"))
            o->swab_out = 0;
        else if (!strcmp(argv[i], "--yes"))
            o->force = 1;
        else if ((!strcmp(argv[i], "--swap") || !strcmp(argv[i], "--var")) && i + 1 < argc) {
            uint64_t *size = argv[i][2] == 's' ? &o->swap_mib : &o->var_mib;
            char *end;
            *size = strtoull(argv[++i], &end, 10);
            if (*end || !*size) {
                fprintf(stderr, "tivotool: %s takes a size in MiB\n", argv[i - 1]);
                return -1;
            }
        } else if (!strcmp(argv[i], "--truncate"))
            o->truncate = 1;
        else if (!strcmp(argv[i], "--watch-stdin"))
            watch_stdin(); /* used by the app: a line or EOF on stdin stops the job */
        else if (!strcmp(argv[i], "--owner") && i + 1 < argc)
            g_owner_set = sscanf(argv[++i], "%u:%u", &g_owner_uid, &g_owner_gid) == 2;
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) {
            i++;
            o->fmt = !strcmp(argv[i], "vhd")    ? TT_OUT_VHD
                     : !strcmp(argv[i], "tbk")  ? TT_OUT_TBK
                     : !strcmp(argv[i], "live") ? TT_OUT_LIVE
                     : !strcmp(argv[i], "bak")  ? TT_OUT_BAK
                     : !strcmp(argv[i], "tbk3") ? TT_OUT_TBK3
                                                : TT_OUT_RAW;
        } else if (!strcmp(argv[i], "-z") && i + 1 < argc)
            o->level = atoi(argv[++i]);
        else {
            fprintf(stderr, "tivotool: unknown option %s\n", argv[i]);
            return -1;
        }
    }
    return 0;
}

static int cmd_backup(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    tt_copy_opts o;
    if (copy_opts(argc, argv, 2, &o)) return 2;
    char e[256] = "";
    int rc = tt_backup(argv[0], argv[1], &o, e, sizeof e);
    if (rc)
        fprintf(stderr, "tivotool: backup failed: %s\n", e);
    else
        give_back(argv[1]);
    return rc ? 1 : 0;
}
static int cmd_restore(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    tt_copy_opts o;
    if (copy_opts(argc, argv, 2, &o)) return 2;
    char e[256] = "";
    int rc = tt_restore(argv[0], argv[1], &o, e, sizeof e);
    if (rc)
        fprintf(stderr, "tivotool: restore failed: %s\n", e);
    else
        give_back(argv[1]);
    return rc ? 1 : 0;
}

static int cmd_mfsexpand(int argc, char **argv)
{
    /* mfsexpand <disk> [--apply]            use the free space after the last partition
     * mfsadd    <disk> <app#> <media#> [--apply]   add two existing MFS partitions to the volume set */
    if (argc < 1) {
        usage();
        return 2;
    }
    int apply = 0, nums[2], nn = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (nn < 2 && argv[i][0] >= '0' && argv[i][0] <= '9')
            nums[nn++] = atoi(argv[i]);
    }
    char e[256] = "";
    tt_disk *d = tt_disk_open(argv[0], apply, NULL, e, sizeof e);
    if (!d) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    int rc;
    if (nn == 2)
        rc = tt_mfs_add_pair(d, nums[0], nums[1], 0, !apply, e, sizeof e);
    else
        rc = tt_mfs_expand_apply(d, !apply, e, sizeof e);
    printf("%s\n", e);
    if (!rc && !apply)
        printf("dry run only: nothing was written. Re-run with --apply to change the disk (back it up first).\n");
    tt_disk_close(d);
    return rc ? 1 : 0;
}

static int cmd_put(int argc, char **argv)
{
    /* put <image|vhd|tbk|bak> <mfs path> <local file> [--yes] [--out new-backup]: replace an MFS file's contents */
    const char *pos[3];
    int np = 0, yes = 0, create = 0;
    const char *out = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (!strcmp(argv[i], "--new"))
            create = 1;
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            out = argv[++i];
        else if (np < 3)
            pos[np++] = argv[i];
    }
    if (np < 3) {
        fprintf(stderr,
                "usage: tivotool put <image|vhd|tbk|bak> <mfs path> <local file> [--yes] [--new] [--out new-backup]\n");
        return 2;
    }
    char pref[16] = "";
    int drive = tt_is_drive_path(pos[0]); /* "don't tell me again" does not cover writing to a drive */
    if (!yes && (drive || !(tt_pref_get("edit_warning", pref, sizeof pref) && !strcmp(pref, "off")))) {
        if (drive) fprintf(stderr, "%s\n", TT_DRIVE_WARNING);
        fprintf(stderr, "%s [y/N] ", TT_EDIT_WARNING);
        char a[16] = "";
        if (!fgets(a, sizeof a, stdin) || (a[0] != 'y' && a[0] != 'Y')) {
            fprintf(stderr, "tivotool: not changed\n");
            return 1;
        }
    }
    FILE *f = fopen(pos[2], "rb");
    if (!f) {
        fprintf(stderr, "tivotool: cannot open %s\n", pos[2]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(l > 0 ? (size_t)l : 1);
    if (!d || (l > 0 && fread(d, 1, (size_t)l, f) != (size_t)l)) {
        fclose(f);
        free(d);
        fprintf(stderr, "tivotool: cannot read %s\n", pos[2]);
        return 1;
    }
    fclose(f);
    char e[300] = "", done[1100] = "";
    int rc = create ? tt_create_file(pos[0], pos[1], d, (size_t)l, out, done, sizeof done, e, sizeof e)
                    : tt_edit_file(pos[0], pos[1], d, (size_t)l, out, done, sizeof done, e, sizeof e);
    free(d);
    if (rc) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("%s %s (%ld bytes) in %s\n", create ? "created" : "replaced", pos[1], l, done);
    if (tt_last_undo()[0])
        printf("old contents saved; to undo: tivotool put %s %s \"%s\"\n", pos[0], pos[1], tt_last_undo());
    return 0;
}

static int cmd_mfssupersize(int argc, char **argv)
{
    /* mfssupersize <image|vhd|tbk|bak> [--size N] [--apply] [--yes] [--out new-backup]
     * Sets the disk configuration's MaxDiskSize (default 2147483647, the largest value) so the TiVo can use the whole
     * drive. Dry run unless --apply. */
    const char *path = NULL, *out = NULL;
    uint32_t size = 0x7fffffffu;
    int apply = 0, yes = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (!strcmp(argv[i], "--size") && i + 1 < argc)
            size = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            out = argv[++i];
        else if (!path)
            path = argv[i];
    }
    if (!path) {
        fprintf(stderr,
                "usage: tivotool mfssupersize <image|vhd|tbk|bak> [--size N] [--apply] [--yes] [--out new-backup]\n");
        return 2;
    }
    char e[300] = "";
    tt_image *im = tt_image_open(path, NULL, e, sizeof e);
    if (!im) {
        fprintf(stderr, "tivotool: %s: %s\n", path, e);
        return 1;
    }
    tt_disk *d = im->disk ? im->disk : (im->bak ? tt_bak_disk(im->bak) : NULL);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    if (!m) {
        fprintf(stderr, "tivotool: %s: %s\n", path, d ? e : "no MFS volume found");
        tt_image_close(im);
        return 1;
    }
    uint8_t *buf = NULL;
    size_t len = 0;
    uint32_t oldv = 0;
    int nfound = tt_mfs_supersize_plan(m, size, &buf, &len, &oldv, e, sizeof e);
    tt_mfs_close(m);
    tt_image_close(im);
    if (nfound <= 0) {
        fprintf(stderr, "tivotool: %s\n", e);
        free(buf);
        return 1;
    }
    printf("MaxDiskSize: %u -> %u (%d DiskConfiguration value%s)\n", oldv, size, nfound, nfound == 1 ? "" : "s");
    if (oldv == size) {
        printf("already set to %u; nothing to change\n", size);
        free(buf);
        return 0;
    }
    if (!apply) {
        free(buf);
        printf("dry run only: nothing was written. Re-run with --apply to change the disk (back it up first).\n");
        return 0;
    }
    char pref[16] = "";
    int drive = tt_is_drive_path(path);
    if (!yes && (drive || !(tt_pref_get("edit_warning", pref, sizeof pref) && !strcmp(pref, "off")))) {
        if (drive) fprintf(stderr, "%s\n", TT_DRIVE_WARNING);
        fprintf(stderr, "%s [y/N] ", TT_EDIT_WARNING);
        char a[16] = "";
        if (!fgets(a, sizeof a, stdin) || (a[0] != 'y' && a[0] != 'Y')) {
            free(buf);
            fprintf(stderr, "tivotool: not changed\n");
            return 1;
        }
    }
    char done[1100] = "";
    int rc = tt_edit_file(path, "/MFS/Config/DiskConfigurations/Active", buf, len, out, done, sizeof done, e, sizeof e);
    free(buf);
    if (rc) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("MaxDiskSize set to %u in %s\n", size, done);
    if (tt_last_undo()[0])
        printf("old contents saved; to undo: tivotool put %s %s \"%s\"\n", path,
               "/MFS/Config/DiskConfigurations/Active", tt_last_undo());
    return 0;
}

static int cmd_mfscopy(int argc, char **argv)
{
    /* mfscopy <source> <dest> [--expand] [--supersize] [--yes] [--swab|--no-swab]
     * Copy a TiVo drive (or image/backup) to another drive or image, optionally adding an MFS pair in the new drive's
     * extra space and raising MaxDiskSize. */
    char *pass[16];
    int np = 0, expand = 0, super = 0, yes = 0;
    if (argc < 2) {
        fprintf(stderr,
                "usage: tivotool mfscopy <source> <dest> [--expand] [--supersize] [--yes] [--swab|--no-swab]\n");
        return 2;
    }
    if (!strcmp(argv[0], argv[1])) {
        fprintf(stderr, "tivotool: the source and destination are the same\n");
        return 2;
    }
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--expand"))
            expand = 1;
        else if (!strcmp(argv[i], "--supersize"))
            super = 1;
        else if (np < 16) {
            if (!strcmp(argv[i], "--yes")) yes = 1;
            pass[np++] = argv[i];
        }
    }
    int rc = cmd_restore(np, pass);
    if (rc) return rc;
    if (expand) {
        char apply[] = "--apply";
        char *a[] = {argv[1], apply};
        if ((rc = cmd_mfsexpand(2, a))) {
            fprintf(stderr, "tivotool: the copy succeeded but the volume was not expanded\n");
            return rc;
        }
    }
    if (super) {
        char apply[] = "--apply", y[] = "--yes";
        char *a[] = {argv[1], apply, y};
        if ((rc = cmd_mfssupersize(yes ? 3 : 2, a))) {
            fprintf(stderr, "tivotool: the copy succeeded but MaxDiskSize was not changed\n");
            return rc;
        }
    }
    return 0;
}

static int cmd_qunlock(int argc, char **argv)
{
    /* qunlock <drive> [--yes] [--force] [--dry-run] */
    const char *drive = NULL;
    int yes = 0, force = 0, dry = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--dry-run"))
            dry = 1;
        else if (argv[i][0] != '-' && !drive)
            drive = argv[i];
        else {
            fprintf(stderr, "tivotool: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!drive) {
        fprintf(stderr, "usage: tivotool qunlock <drive> [--yes] [--force] [--dry-run]\n");
        return 2;
    }
    if (dry) {
        tt_ata_tf t;
        tt_qunlock_taskfile(&t);
        printf("would send to %s: command %02x count %02x lba %02x %02x %02x device %02x (nothing sent)\n", drive,
               t.command, t.count, t.lbal, t.lbam, t.lbah, t.device);
        return 0;
    }
    if (!tt_is_drive_path(drive)) {
        fprintf(stderr, "tivotool: %s is not a drive; qunlock only works on a real drive\n", drive);
        return 2;
    }
    char e[256] = "", model[41] = "";
    uint32_t sectors = 0;
    if (tt_qunlock_identify(drive, model, &sectors, e, sizeof e)) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("%s: %s, %u sectors (%.1f GB)\n", drive, model, sectors, sectors * 512.0 / 1e9);
    if (!tt_qunlock_is_quantum(model) && !force) {
        fprintf(stderr, "tivotool: not a Quantum drive; the command is vendor specific, so nothing was sent "
                        "(--force to send it anyway)\n");
        return 1;
    }
    if (!yes) {
        fprintf(stderr, "send the Quantum unlock command to this drive? [y/N] ");
        char a[16] = "";
        if (!fgets(a, sizeof a, stdin) || (a[0] != 'y' && a[0] != 'Y')) {
            fprintf(stderr, "tivotool: not sent\n");
            return 1;
        }
    }
    if (tt_qunlock_send(drive, e, sizeof e)) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("unlock command sent; power the drive off and on, then check its capacity\n");
    return 0;
}

/* confirmation shared by the commands that change a disk in place */
static int confirm_write(const char *path, int yes)
{
    if (yes) return 1;
    if (tt_is_drive_path(path)) fprintf(stderr, "%s\n", TT_DRIVE_WARNING);
    fprintf(stderr, "%s [y/N] ", TT_EDIT_WARNING);
    char a[16] = "";
    if (fgets(a, sizeof a, stdin) && (a[0] == 'y' || a[0] == 'Y')) return 1;
    fprintf(stderr, "tivotool: not changed\n");
    return 0;
}

/* keep the sector that is about to be overwritten; never replaces an existing file */
static int save_sector(const char *file, const uint8_t b[512])
{
    FILE *f = fopen(file, "rb");
    if (f) {
        fclose(f);
        fprintf(stderr, "tivotool: %s already exists; move it or name another with --save\n", file);
        return -1;
    }
    f = fopen(file, "wb");
    int ok = f && fwrite(b, 1, 512, f) == 512;
    if (f && fclose(f)) ok = 0;
    if (!ok) fprintf(stderr, "tivotool: cannot save the old sector to %s; nothing changed\n", file);
    return ok ? 0 : -1;
}

static int cmd_fix(const char *cmd, int argc, char **argv)
{
    /* bootfix|divorce|markclean <disk> [--apply] [--yes] [--save file]; mfsstate <disk> --state <name> ... */
    const char *path = NULL, *save = NULL;
    int apply = 0, yes = 0;
    int op = !strcmp(cmd, "markclean"); /* tt_mfs_header_op: 0 divorce, 1 clean */
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc)
            save = argv[++i];
        else if (!strcmp(cmd, "mfsstate") && !strcmp(argv[i], "--state") && i + 1 < argc) {
            static const char *const names[] = {"clean", "ok", "fschk", "logchk", "dbchk"};
            const char *v = argv[++i];
            for (int k = 0; k < 5; k++)
                if (!strcmp(v, names[k])) op = k + 1;
            if (!op) {
                fprintf(stderr, "tivotool: --state takes clean, ok, fschk, logchk or dbchk\n");
                return 2;
            }
        } else if (argv[i][0] != '-' && !path)
            path = argv[i];
        else {
            fprintf(stderr, "tivotool: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!path || (!strcmp(cmd, "mfsstate") && !op)) {
        fprintf(stderr, "usage: tivotool %s <disk> %s[--apply] [--yes] [--save file]\n", cmd,
                !strcmp(cmd, "mfsstate") ? "--state clean|ok|fschk|logchk|dbchk " : "");
        return 2;
    }
    if (!save) save = !strcmp(cmd, "bootfix") ? "block0-backup.bin" : "volume-header-backup.bin";
    char e[256] = "";
    tt_disk *d = tt_disk_open(path, apply, NULL, e, sizeof e);
    if (!d) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    uint8_t before[512], b[512];
    int rc;
    if (!strcmp(cmd, "bootfix")) {
        if (tt_read(d->src, 0, b, 512)) {
            snprintf(e, sizeof e, "cannot read the boot block");
            rc = -1;
        } else {
            memcpy(before, b, 512);
            rc = tt_bootfix_block(b, e, sizeof e);
        }
    } else
        rc = tt_mfs_header_op(d, op, 0, before, e, sizeof e);
    if (rc < 0) {
        fprintf(stderr, "tivotool: %s\n", e);
        tt_disk_close(d);
        return 1;
    }
    printf("%s\n", e);
    if (rc == 1 || !apply) {
        if (rc == 0) printf("dry run only: nothing was written. Re-run with --apply to change the disk.\n");
        tt_disk_close(d);
        return 0;
    }
    if (!confirm_write(path, yes) || save_sector(save, before)) {
        tt_disk_close(d);
        return 1;
    }
    if (!strcmp(cmd, "bootfix"))
        rc = tt_write(d->src, 0, b, 512) ? -1 : 0;
    else
        rc = tt_mfs_header_op(d, op, 1, before, e, sizeof e);
    tt_disk_close(d);
    if (rc) {
        fprintf(stderr, "tivotool: writing failed; the old sector is in %s\n", save);
        return 1;
    }
    printf("written; the old sector is saved in %s\n", save);
    return 0;
}

static int cmd_apmfix(const char *cmd, int argc, char **argv)
{
    /* mfsaddfix|apmfix|8tbprep <disk> [--apply] [--yes] [--save file] [--drop-added] */
    const char *path = NULL, *save = "partition-map-backup.bin";
    int apply = 0, yes = 0, drop = 0;
    int op = !strcmp(cmd, "mfsaddfix") ? TT_FIX_MFSADD : !strcmp(cmd, "apmfix") ? TT_FIX_APM : TT_FIX_8TB;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (op == TT_FIX_MFSADD && !strcmp(argv[i], "--drop-added"))
            drop = 1;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc)
            save = argv[++i];
        else if (argv[i][0] != '-' && !path)
            path = argv[i];
        else {
            fprintf(stderr, "tivotool: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!path) {
        fprintf(stderr, "usage: tivotool %s <disk> [--apply] [--yes] [--save file]%s\n", cmd,
                op == TT_FIX_MFSADD ? " [--drop-added]" : "");
        return 2;
    }
    char e[256] = "";
    tt_disk *d = tt_disk_open(path, apply, NULL, e, sizeof e);
    if (!d) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    int rc = tt_apm_repair(d, op, drop, 0, save, e, sizeof e);
    if (rc == 0 && apply) {
        printf("%s\n", e);
        if (!confirm_write(path, yes)) {
            tt_disk_close(d);
            return 1;
        }
        rc = tt_apm_repair(d, op, drop, 1, save, e, sizeof e);
        if (!rc) printf("written; the old sectors are saved in %s\n", save);
    } else if (rc >= 0) {
        printf("%s\n", e);
        if (!rc) printf("dry run only: nothing was written. Re-run with --apply to change the disk.\n");
    }
    if (rc < 0) fprintf(stderr, "tivotool: %s\n", e);
    tt_disk_close(d);
    return rc < 0;
}

static int cmd_capunlock(int argc, char **argv)
{
    /* capunlock <image> [--clips-kb N] [--user-kb N] [--apply] [--yes] [--out new-backup] */
    const char *path = NULL, *out = NULL;
    uint32_t clips = 10000000u, user = 0xffffffffu;
    int apply = 0, yes = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (!strcmp(argv[i], "--clips-kb") && i + 1 < argc)
            clips = (uint32_t)strtoll(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--user-kb") && i + 1 < argc)
            user = (uint32_t)strtoll(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            out = argv[++i];
        else if (argv[i][0] != '-' && !path)
            path = argv[i];
        else {
            fprintf(stderr, "tivotool: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!path) {
        fprintf(stderr, "usage: tivotool capunlock <image|vhd|tbk|bak> [--clips-kb N] [--user-kb N] [--apply] [--yes] "
                        "[--out new-backup]\n");
        return 2;
    }
    char e[300] = "";
    tt_image *im = tt_image_open(path, NULL, e, sizeof e);
    if (!im) {
        fprintf(stderr, "tivotool: %s: %s\n", path, e);
        return 1;
    }
    tt_disk *d = im->disk ? im->disk : (im->bak ? tt_bak_disk(im->bak) : NULL);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    if (!m) {
        fprintf(stderr, "tivotool: %s: %s\n", path, d ? e : "no MFS volume found");
        tt_image_close(im);
        return 1;
    }
    uint8_t *buf = NULL;
    size_t len = 0;
    uint32_t old[2] = {0, 0};
    int rc = tt_mfs_caplock_plan(m, clips, user, &buf, &len, old, e, sizeof e);
    tt_mfs_close(m);
    tt_image_close(im);
    if (rc) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("clips area: %d -> %d KB\nuser area: %d -> %d KB (-1: all that is left)\n", (int)old[0], (int)clips,
           (int)old[1], (int)user);
    if ((old[0] == clips && old[1] == user) || !apply) {
        free(buf);
        printf(apply ? "already set; nothing to change\n"
                     : "dry run only: nothing was written. Re-run with --apply to change the disk.\n");
        return 0;
    }
    if (!confirm_write(path, yes)) {
        free(buf);
        return 1;
    }
    char done[1100] = "";
    rc = tt_edit_file(path, "/MFS/Config/DiskConfigurations/Active", buf, len, out, done, sizeof done, e, sizeof e);
    free(buf);
    if (rc) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    printf("capacity lock changed in %s\n", done);
    if (tt_last_undo()[0])
        printf("old contents saved; to undo: tivotool put %s /MFS/Config/DiskConfigurations/Active \"%s\"\n", path,
               tt_last_undo());
    return 0;
}

static int cmd_dumpobj(int argc, char **argv)
{
    /* dumpobj <image> <mfs path|fsid>: print the attributes of a database object */
    if (argc != 2) {
        fprintf(stderr, "usage: tivotool dumpobj <image> <mfs path|fsid>\n");
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    char e[256] = "";
    tt_disk *d = im->disk ? im->disk : (im->bak ? tt_bak_disk(im->bak) : NULL);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    int rc = 1;
    if (!m)
        fprintf(stderr, "tivotool: %s\n", d ? e : "no MFS volume found");
    else {
        const char *p = argv[1];
        if (!strncmp(p, "/MFS/", 5)) p += 4;
        uint32_t fsid = tt_mfs_resolve(m, p);
        size_t cap = 1 << 20;
        char *out = tt_xrealloc(NULL, cap);
        out[0] = 0;
        if (!fsid || tt_mfs_dump_object(m, fsid, out, cap) < 0)
            fprintf(stderr, "tivotool: %s is not a database object\n", argv[1]);
        else {
            fputs(out, stdout);
            rc = 0;
        }
        free(out);
        tt_mfs_close(m);
    }
    tt_image_close(im);
    return rc;
}

static int cmd_drives(void)
{
    tt_drive d[32];
    int n = tt_list_drives(d, 32);
    for (int i = 0; i < n; i++) {
        char sz[32];
        tt_fmt_size(d[i].size, sz, sizeof sz);
        printf("%-22s %10s  %s\n", d[i].path, sz, d[i].name);
    }
    if (!n) puts("no drives found (on Windows, run from an administrator prompt)");
    return 0;
}

static int cmd_verify(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    tt_disk *d = im->disk ? im->disk : (im->bak ? bakdisk(im->bak) : NULL);
    char e[256] = "", msg[1024] = "";
    if (!d) {
        fprintf(stderr, "tivotool: no disk layout to check%s%s\n", g_bakerr[0] ? ": " : "", g_bakerr);
        tt_image_close(im);
        return 1;
    }
    tt_mfs *m = tt_mfs_open(d, e, sizeof e);
    if (!m) {
        fprintf(stderr, "tivotool: %s\n", e);
        tt_image_close(im);
        return 1;
    }
    int bad = tt_mfs_verify(m, msg, sizeof msg);
    printf("%s\n", msg);
    if (argc > 1 && !strcmp(argv[1], "--zones")) {
        int b2 = tt_mfs_zone_selftest(m, msg, sizeof msg);
        printf("%s\n", msg);
        if (b2 > 0) bad = b2;
        b2 = tt_mfs_zone_rebuild_test(m, msg, sizeof msg);
        printf("%s\n", msg);
        if (b2 > 0) bad = b2;
    }
    tt_mfs_close(m);
    tt_image_close(im);
    return bad ? 1 : 0;
}

static void fsck_line(void *ud, const char *s)
{
    (void)ud;
    puts(s);
}

static int cmd_mfsck(int argc, char **argv)
{
    if (argc != 1) {
        fprintf(stderr, "usage: tivotool mfsck <disk>\n");
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 2;
    char e[256] = "no disk layout to check";
    tt_disk *d = im->disk ? im->disk : (im->bak ? bakdisk(im->bak) : NULL);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    int bad = m ? tt_mfs_fsck(m, fsck_line, NULL, NULL, 0) : -1;
    if (bad < 0) fprintf(stderr, "tivotool: %s\n", m ? "this source cannot be checked" : e);
    if (m) tt_mfs_close(m);
    tt_image_close(im);
    return bad < 0 ? 2 : bad != 0;
}

/* ustar entry header; sizes past 8 GiB use GNU's base-256 */
static void tar_header(uint8_t h[512], const char *name, uint64_t size)
{
    memset(h, 0, 512);
    snprintf((char *)h, 100, "%s", name);
    memcpy(h + 100, "0000644", 8);
    memcpy(h + 108, "0000000", 8);
    memcpy(h + 116, "0000000", 8);
    if (size < (1ull << 33))
        snprintf((char *)h + 124, 12, "%011llo", (unsigned long long)size);
    else {
        h[124] = 0x80;
        for (int i = 0; i < 8; i++)
            h[135 - i] = (uint8_t)(size >> (8 * i));
    }
    memcpy(h + 136, "00000000000", 12);
    h[156] = '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
}

static int tar_pad(FILE *f, uint64_t size)
{
    static const uint8_t z[512];
    size_t n = (size_t)((512 - size % 512) % 512);
    return fwrite(z, 1, n, f) == n ? 0 : -1;
}

static int write_tmf(tt_mfs *m, const char *xml, const uint32_t *parts, int np, FILE *f)
{
    uint8_t h[512];
    uint64_t len = strlen(xml);
    tar_header(h, "showing.xml", len);
    if (fwrite(h, 1, 512, f) != 512 || fwrite(xml, 1, len, f) != len || tar_pad(f, len)) return -1;
    size_t cap = 1 << 20;
    uint8_t *buf = malloc(cap);
    int rc = buf ? 0 : -1;
    for (int i = 0; !rc && i < np; i++) {
        tt_inode in;
        if (tt_mfs_inode(m, parts[i], &in) || in.type != 2) {
            fprintf(stderr, "tivotool: stream %u of this recording is missing\n", parts[i]);
            rc = -1;
            break;
        }
        uint64_t size = tt_inode_bytes(&in);
        char name[32];
        snprintf(name, sizeof name, "part%02d.ty", i);
        tar_header(h, name, size);
        if (fwrite(h, 1, 512, f) != 512) rc = -1;
        for (uint64_t off = 0; !rc && off < size;) {
            size_t n = size - off < cap ? (size_t)(size - off) : cap;
            if (tt_mfs_read(m, &in, off, buf, n) != (int64_t)n || fwrite(buf, 1, n, f) != n) rc = -1;
            off += n;
        }
        if (!rc) rc = tar_pad(f, size);
    }
    free(buf);
    memset(h, 0, 512);
    if (!rc && (fwrite(h, 1, 512, f) != 512 || fwrite(h, 1, 512, f) != 512)) rc = -1;
    return rc;
}

static int cmd_export(int argc, char **argv)
{
    /* export <image> <stream fsid|recording path or fsid> <out.tmf|out.xml> [--xml] */
    const char *pos[3] = {0};
    int np_ = 0, xmlonly = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--xml"))
            xmlonly = 1;
        else if (np_ < 3 && argv[i][0] != '-')
            pos[np_++] = argv[i];
        else
            np_ = 4;
    }
    if (np_ != 3) {
        fprintf(stderr, "usage: tivotool export <image> <recording> <out.tmf> [--xml]\n"
                        "  <recording> is a stream id from 'titles', or a recording's /MFS path or id\n");
        return 2;
    }
    tt_image *im = open_img(pos[0]);
    if (!im) return 1;
    char e[256] = "no disk layout";
    tt_disk *d = im->disk ? im->disk : (im->bak ? bakdisk(im->bak) : NULL);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    int rc = 1;
    char *xml = NULL;
    if (!m) {
        fprintf(stderr, "tivotool: %s\n", e);
        goto out;
    }
    const char *spec = pos[1];
    if (!strncmp(spec, "/MFS/", 5)) spec += 4;
    uint32_t id = spec[0] == '/' ? tt_mfs_resolve(m, spec) : (uint32_t)strtoul(spec, NULL, 10);
    uint32_t sub = 0xffffffffu, parts[16];
    tt_inode in;
    if (!id || tt_mfs_inode(m, id, &in) || (in.type == 2 && tt_mfs_stream_recording(m, id, &id, &sub))) {
        fprintf(stderr, "tivotool: no recording for %s\n", pos[1]);
        goto out;
    }
    int n = 0;
    xml = tt_mfs_recording_xml(m, id, sub, parts, 16, &n);
    if (!xml || (!xmlonly && !n)) {
        fprintf(stderr, "tivotool: %s is not a recording with video\n", pos[1]);
        goto out;
    }
    FILE *f = fopen(pos[2], "rb");
    if (f) {
        fclose(f);
        fprintf(stderr, "tivotool: %s already exists\n", pos[2]);
        goto out;
    }
    f = fopen(pos[2], "wb");
    if (!f) {
        fprintf(stderr, "tivotool: cannot create %s\n", pos[2]);
        goto out;
    }
    int bad = xmlonly ? fputs(xml, f) < 0 : write_tmf(m, xml, parts, n, f) != 0;
    if (fclose(f) || bad) {
        fprintf(stderr, "tivotool: export failed\n");
        remove(pos[2]);
        goto out;
    }
    printf("wrote %s (%d part%s)\n", pos[2], n, n == 1 ? "" : "s");
    rc = 0;
out:
    free(xml);
    if (m) tt_mfs_close(m);
    tt_image_close(im);
    return rc;
}

static int import_read(void *ud, uint8_t *buf, size_t n)
{
    return fread(buf, 1, n, (FILE *)ud) == n ? 0 : -1;
}

/* import <disk> <stream fsid> <file> | mfspurge <disk> */
static int cmd_mfswrite(const char *cmd, int argc, char **argv)
{
    int import = !strcmp(cmd, "import"), apply = 0, yes = 0, np = 0, want = import ? 3 : 1;
    const char *pos[3] = {0};
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--apply"))
            apply = 1;
        else if (!strcmp(argv[i], "--yes"))
            yes = 1;
        else if (np < want && argv[i][0] != '-')
            pos[np++] = argv[i];
        else {
            np = -1;
            break;
        }
    }
    if (np != want) {
        fprintf(stderr, "usage: tivotool %s <disk>%s [--apply] [--yes]\n", cmd, import ? " <stream id> <file>" : "");
        return 2;
    }
    char e[256] = "";
    FILE *f = NULL;
    uint64_t len = 0;
    if (import) {
        f = fopen(pos[2], "rb");
        if (!f || fseeko(f, 0, SEEK_END) || ftello(f) < 0) {
            fprintf(stderr, "tivotool: cannot read %s\n", pos[2]);
            if (f) fclose(f);
            return 1;
        }
        len = (uint64_t)ftello(f);
        rewind(f);
    }
    tt_disk *d = tt_disk_open(pos[0], apply, NULL, e, sizeof e);
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    int rc = 1;
    if (!m) {
        fprintf(stderr, "tivotool: %s\n", e);
    } else if (import) {
        uint32_t id = (uint32_t)strtoul(pos[1], NULL, 10);
        if (tt_mfs_stream_import(m, id, len, import_read, f, 0, e, sizeof e) ||
            (apply &&
             (!confirm_write(pos[0], yes) || tt_mfs_stream_import(m, id, len, import_read, f, 1, e, sizeof e)))) {
            fprintf(stderr, "tivotool: %s\n", e);
        } else {
            printf("%s\n", e);
            rc = 0;
        }
    } else {
        uint64_t sectors = 0;
        int bad = tt_mfs_fsck(m, fsck_line, NULL, &sectors, 0);
        if (bad) {
            fprintf(stderr, "tivotool: not purging a volume with problems\n");
        } else if (!apply) {
            printf("%llu free sectors would be zeroed\n", (unsigned long long)sectors);
            rc = 0;
        } else if (confirm_write(pos[0], yes) && !tt_mfs_fsck(m, fsck_line, NULL, &sectors, 1)) {
            printf("%llu free sectors zeroed\n", (unsigned long long)sectors);
            rc = 0;
        }
    }
    if (rc == 0 && !apply) printf("dry run only: nothing was written. Re-run with --apply to change the disk.\n");
    if (f) fclose(f);
    if (m) tt_mfs_close(m);
    if (d) tt_disk_close(d);
    return rc;
}

static int title_cb(const tt_inode *in, void *ud)
{
    tt_mfs *m = ud;
    if (in->type != 2) return 0;
    char t[400] = "";
    if (tt_mfs_recording_title(m, in->fsid, t, sizeof t)) snprintf(t, sizeof t, "(untitled)");
    char sz[32];
    tt_fmt_size(tt_inode_bytes(in), sz, sizeof sz);
    printf("%10u  %10s  %s\n", in->fsid, sz, t);
    return 0;
}

static int cmd_osver(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    tt_osver v[16];
    int n = tt_os_versions(im, v, 16);
    char bp[256];
    if (!tt_image_bootparams(im, bp, sizeof bp)) printf("boot parameters: %s\n", bp);
    if (!n) printf("no TiVo software version found (no /MFS/SwSystem and no readable root partition)\n");
    for (int i = 0; i < n; i++) {
        printf("%s%s  %s", v[i].version, v[i].active ? "  [active]" : "", v[i].source);
        if (v[i].model[0]) printf("  model TCD%s", v[i].model);
        if (v[i].platform)
            printf("  platform %d (%s)", v[i].platform, v[i].platform == 1 ? "Series 1" : "Series 2 or later");
        if (v[i].full[0]) printf("  %s", v[i].full);
        if (v[i].build[0]) printf("\n    build: %s", v[i].build);
        printf("\n");
    }
    tt_image_close(im);
    return n ? 0 : 1;
}
static int cmd_titles(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    tt_disk *d = im->disk ? im->disk : (im->bak ? bakdisk(im->bak) : NULL);
    char e[256] = "";
    tt_mfs *m = d ? tt_mfs_open(d, e, sizeof e) : NULL;
    if (!m) {
        fprintf(stderr, "tivotool: %s\n", d ? e : "no disk layout");
        tt_image_close(im);
        return 1;
    }
    tt_mfs_foreach_inode(m, title_cb, m);
    tt_mfs_close(m);
    tt_image_close(im);
    return 0;
}


static int read_mak(char *mak, size_t n)
{
    const char *e = getenv("TIVO_MAK");
    if (e && *e) {
        snprintf(mak, n, "%s", e);
        return 0;
    }
    const char *h = getenv("HOME");
#ifdef _WIN32
    if (!h) h = getenv("USERPROFILE");
#endif
    char p[600];
    snprintf(p, sizeof p, "%s/.tivodecode_mak", h ? h : ".");
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    if (!fgets(mak, (int)n, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    mak[strcspn(mak, "\r\n \t")] = 0;
    return mak[0] ? 0 : -1;
}

static int cmd_tivo(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    const char *sub = argv[0];
    argc--;
    argv++;
    char mak[64] = "", e[400] = "", certp[512] = "";
    int delay = 150, rpc = 0, ts = 0, port = 7288;
    const char *decrypt_out = NULL, *name = NULL, *pos[16];
    int np = 0, secs = 4;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--mak") && i + 1 < argc)
            snprintf(mak, sizeof mak, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--cert") && i + 1 < argc)
            snprintf(certp, sizeof certp, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--delay") && i + 1 < argc)
            delay = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--rpc"))
            rpc = 1;
        else if (!strcmp(argv[i], "--ts"))
            ts = 1;
        else if (!strcmp(argv[i], "--decrypt") && i + 1 < argc)
            decrypt_out = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc)
            port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--name") && i + 1 < argc)
            name = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            secs = atoi(argv[++i]);
        else if (np < 16)
            pos[np++] = argv[i];
    }
    if (!strcmp(sub, "discover")) {
        tt_tivo t[16];
        int n = tt_tivo_discover(t, 16, secs * 1000);
        if (n <= 0) {
            puts(
                "no TiVo answered (mDNS can be blocked by Wi-Fi isolation or a firewall; try the address from the TiVo's network settings)");
            return 1;
        }
        for (int i = 0; i < n; i++)
            printf("%-16s %-24s %-14s %s\n", t[i].ip, t[i].name, t[i].platform, t[i].tsn);
        return 0;
    }
    if (!strcmp(sub, "remote")) {
        if (np < 2) {
            fprintf(stderr, "usage: tivotool tivo remote <ip> <key>...\nkeys: %s\n", tt_tivo_key_list());
            return 2;
        }
        int rc;
        if (rpc) {
            if (!mak[0]) read_mak(mak, sizeof mak);
            if (!mak[0]) {
                fprintf(stderr, "tivotool: --rpc needs the Media Access Key (--mak, $TIVO_MAK or ~/.tivodecode_mak)\n");
                return 2;
            }
            rc = tt_tivo_remote_rpc(pos[0], mak, certp[0] ? certp : NULL, pos + 1, np - 1, delay, e, sizeof e);
        } else
            rc = tt_tivo_remote_legacy(pos[0], pos + 1, np - 1, delay, e, sizeof e);
        if (rc) {
            fprintf(stderr, "tivotool: %s\n", e);
            return 1;
        }
        return 0;
    }
    if (!strcmp(sub, "status")) { /* tivotool tivo status <TSN> */
        if (np < 1) {
            fprintf(stderr, "usage: tivotool tivo status <TSN>   (the service number on the back of the TiVo)\n");
            return 2;
        }
        char st[300];
        if (tt_tivo_status(pos[0], st, sizeof st, e, sizeof e)) {
            fprintf(stderr, "tivotool: %s\n", e);
            return 1;
        }
        printf("%s\n", st);
        return 0;
    }
    if (!strcmp(sub, "nowplaying") || !strcmp(sub, "pull")) {
        if (np < 1) {
            usage();
            return 2;
        }
        if (!mak[0]) read_mak(mak, sizeof mak);
        if (!mak[0]) {
            fprintf(stderr, "tivotool: the Media Access Key is needed (--mak, $TIVO_MAK or ~/.tivodecode_mak)\n");
            return 2;
        }
        tt_np_item *it;
        int n;
        if (tt_tivo_nowplaying(pos[0], mak, &it, &n, e, sizeof e)) {
            fprintf(stderr, "tivotool: %s\n", e);
            return 1;
        }
        if (!strcmp(sub, "nowplaying")) {
            for (int i = 0; i < n; i++) {
                char sz[32];
                tt_fmt_size(it[i].size, sz, sizeof sz);
                printf("%3d  %-16s %9s %3u min  %s%s%s%s%s\n", i + 1, it[i].date, sz, it[i].secs / 60, it[i].title,
                       it[i].episode[0] ? " - " : "", it[i].episode, it[i].in_progress ? "  [recording]" : "",
                       it[i].protected_ ? "  [copy protected]" : "");
            }
            free(it);
            return 0;
        }
        if (np < 3) {
            fprintf(stderr, "usage: tivotool tivo pull <ip> <number|text|all> <out file or folder>\n");
            free(it);
            return 2;
        }
        if (!strcmp(pos[1],
                    "all")) { /* every finished recording into the folder pos[2], skipping files already there */
            int bad = 0;
            for (int i = 0; i < n; i++) {
                if (it[i].in_progress) continue;
                char fn[900], nm[300];
                tt_np_filename(&it[i], decrypt_out ? ".mpg" : ".TiVo", nm,
                               sizeof nm); /* --decrypt: extract to plain .mpg */
                snprintf(fn, sizeof fn, "%s/%s", pos[2], nm);
                FILE *ex = fopen(fn, "rb");
                if (ex) {
                    fclose(ex);
                    fprintf(stderr, "have %s\n", nm);
                    continue;
                }
                fprintf(stderr, "%s %d/%d: %s\n", decrypt_out ? "extracting" : "downloading", i + 1, n, nm);
                int r2 = decrypt_out ? tt_tivo_extract(pos[0], mak, it[i].url, fn, e, sizeof e)
                                     : tt_tivo_download(pos[0], mak, it[i].url, fn, ts, e, sizeof e);
                if (r2) {
                    fprintf(stderr, "tivotool: %s\n", e);
                    remove(fn);
                    bad++;
                }
            }
            free(it);
            return bad ? 1 : 0;
        }
        int pick = -1;
        if (atoi(pos[1]) > 0 && atoi(pos[1]) <= n)
            pick = atoi(pos[1]) - 1;
        else
            for (int i = 0; i < n && pick < 0; i++)
                if (strcasestr(it[i].title, pos[1]) || strcasestr(it[i].episode, pos[1])) pick = i;
        if (pick < 0) {
            fprintf(stderr, "tivotool: nothing on the TiVo matches '%s'\n", pos[1]);
            free(it);
            return 1;
        }
        fprintf(stderr, "downloading: %s%s%s\n", it[pick].title, it[pick].episode[0] ? " - " : "", it[pick].episode);
        int rc = tt_tivo_download(pos[0], mak, it[pick].url, pos[2], ts, e, sizeof e);
        free(it);
        if (rc) {
            fprintf(stderr, "tivotool: %s\n", e);
            return 1;
        }
        if (decrypt_out) {
            char *a[] = {(char *)pos[2], (char *)decrypt_out, "--mak", mak};
            return tt_decrypt_main(4, a);
        }
        return 0;
    }
    if (!strcmp(sub, "rpc") || !strcmp(sub, "todo") || !strcmp(sub, "seasonpasses") || !strcmp(sub, "delete") ||
        !strcmp(sub, "undelete")) {
        /* kmttg-style account and recording management over MindRPC (TLS 1413) */
        if (np < 1) {
            usage();
            return 2;
        }
        if (!mak[0]) read_mak(mak, sizeof mak);
        if (!mak[0]) {
            fprintf(stderr, "tivotool: the Media Access Key is needed (--mak, $TIVO_MAK or ~/.tivodecode_mak)\n");
            return 2;
        }
        const char *type = NULL;
        char fields[1024] = "";
        int summary = 0;
        if (!strcmp(sub, "rpc")) {
            if (np < 2) {
                fprintf(
                    stderr,
                    "usage: tivotool tivo rpc <ip> <requestType> ['\"field\":value,...'] [--mak KEY] [--cert file.pem]\n");
                return 2;
            }
            type = pos[1];
            if (np > 2) snprintf(fields, sizeof fields, "%s", pos[2]);
        } else if (!strcmp(sub, "todo")) {
            type = "recordingSearch";
            summary = 1;
            snprintf(
                fields, sizeof fields,
                "\"state\":[\"scheduled\",\"inprogress\"],\"bodyId\":\"-\",\"levelOfDetail\":\"medium\",\"count\":200");
        } else if (!strcmp(sub, "seasonpasses")) {
            type = "subscriptionSearch";
            summary = 1;
            snprintf(fields, sizeof fields, "\"bodyId\":\"-\",\"levelOfDetail\":\"medium\",\"count\":200");
        } else {
            if (np < 2) {
                fprintf(
                    stderr,
                    "usage: tivotool tivo %s <ip> <recordingId> (ids come from `tivo rpc <ip> recordingSearch ...`)\n",
                    sub);
                return 2;
            }
            for (const char *q = pos[1]; *q; q++)
                if (!isalnum((unsigned char)*q) && *q != '-' && *q != '_') {
                    fprintf(stderr, "tivotool: bad recording id\n");
                    return 2;
                }
            type = "recordingUpdate";
            snprintf(fields, sizeof fields, "\"recordingId\":[\"%s\"],\"state\":\"%s\"", pos[1],
                     !strcmp(sub, "delete") ? "deleted" : "complete");
        }
        char *out = malloc(2u << 20);
        if (tt_tivo_rpc(pos[0], mak, certp[0] ? certp : NULL, type, fields, out, 2u << 20, e, sizeof e)) {
            fprintf(stderr, "tivotool: %s\n", e);
            free(out);
            return 1;
        }
        if (summary) { /* titles (and episode titles) from the JSON, one per line */
            int cnt = 0;
            for (const char *q = out; (q = strstr(q, "\"title\":\""));) {
                q += 9;
                const char *en = strchr(q, '"');
                if (!en) break;
                printf("%.*s", (int)(en - q), q);
                const char *nx = strstr(en, "\"title\":\""), *st = strstr(en, "\"subtitle\":\"");
                if (st && (!nx || st < nx)) {
                    st += 12;
                    const char *se = strchr(st, '"');
                    if (se) printf(" - %.*s", (int)(se - st), st);
                }
                putchar('\n');
                cnt++;
                q = en;
            }
            if (!cnt) printf("%s\n", out);
        } else
            printf("%s\n", out);
        free(out);
        return 0;
    }
    if (!strcmp(sub, "hmo")) {
        if (np < 1) {
            usage();
            return 2;
        }
        int rc = tt_hmo_serve(pos[0], port, name, &g_stop, e, sizeof e);
        if (rc) {
            fprintf(stderr, "tivotool: %s\n", e);
            return 1;
        }
        return 0;
    }
    usage();
    return 2;
}

static int cmd_serve(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    int port = 8080;
    const char *bind = "127.0.0.1";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc)
            port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bind") && i + 1 < argc)
            bind = argv[++i];
    }
    tt_image *im = open_img(argv[0]);
    if (!im) return 1;
    char e[200] = "";
    fprintf(stderr, "serving %s on http://%s:%d/ (Ctrl-C to stop)\n", argv[0], bind, port);
    int rc = tt_http_serve(im, port, bind, &g_stop, e, sizeof e);
    if (rc) fprintf(stderr, "tivotool: %s\n", e);
    tt_image_close(im);
    return rc ? 1 : 0;
}

static int cmd_view(int argc, char **argv)
{
    if (argc < 1) {
        usage();
        return 2;
    }
    char e[256] = "";
    if (tt_mobipeg_open(argv[0], e, sizeof e)) {
        fprintf(stderr, "tivotool: %s\n", e);
        return 1;
    }
    return 0;
}

extern int tt_decrypt_main(int argc, char **argv);
extern void tt_print_credits(void);

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY); /* cat and decrypt write raw bytes */
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    signal(SIGINT, on_sig);
    const char *c = argv[1];
    argc -= 2;
    argv += 2;
    if (!strcmp(c, "info")) return cmd_info(argc, argv);
    if (!strcmp(c, "ls")) return cmd_ls(argc, argv);
    if (!strcmp(c, "cat")) return cmd_cat(argc, argv);
    if (!strcmp(c, "get")) return cmd_get(argc, argv);
    if (!strcmp(c, "backup")) return cmd_backup(argc, argv);
    if (!strcmp(c, "restore") || !strcmp(c, "convert")) return cmd_restore(argc, argv);
    if (!strcmp(c, "mfsexpand") || !strcmp(c, "mfsadd")) return cmd_mfsexpand(argc, argv);
    if (!strcmp(c, "put")) return cmd_put(argc, argv);
    if (!strcmp(c, "mfssupersize")) return cmd_mfssupersize(argc, argv);
    if (!strcmp(c, "mfscopy")) return cmd_mfscopy(argc, argv);
    if (!strcmp(c, "drives")) return cmd_drives();
    if (!strcmp(c, "qunlock")) return cmd_qunlock(argc, argv);
    if (!strcmp(c, "bootfix") || !strcmp(c, "divorce") || !strcmp(c, "markclean") || !strcmp(c, "mfsstate"))
        return cmd_fix(c, argc, argv);
    if (!strcmp(c, "capunlock")) return cmd_capunlock(argc, argv);
    if (!strcmp(c, "mfsaddfix") || !strcmp(c, "apmfix") || !strcmp(c, "8tbprep")) return cmd_apmfix(c, argc, argv);
    if (!strcmp(c, "dumpobj")) return cmd_dumpobj(argc, argv);
#ifndef _WIN32
    if (!strcmp(c, "openfd") && argc == 1) return tt_fd_pass(argv[0]); /* for the GUI, through pkexec */
#endif
    if (!strcmp(c, "osver")) return cmd_osver(argc, argv);
    if (!strcmp(c, "serve")) return cmd_serve(argc, argv);
    if (!strcmp(c, "mfsck")) return cmd_mfsck(argc, argv);
    if (!strcmp(c, "export")) return cmd_export(argc, argv);
    if (!strcmp(c, "import") || !strcmp(c, "mfspurge")) return cmd_mfswrite(c, argc, argv);
    if (!strcmp(c, "verify")) return cmd_verify(argc, argv);
    if (!strcmp(c, "tivo")) return cmd_tivo(argc, argv);
    if (!strcmp(c, "titles")) return cmd_titles(argc, argv);
    if (!strcmp(c, "view")) return cmd_view(argc, argv);
    if (!strcmp(c, "decrypt")) return tt_decrypt_main(argc, argv);
    if (!strcmp(c, "mount")) {
        char *a[8] = {"tivotool"};
        int n = 1;
        for (int i = 0; i < argc && n < 7; i++)
            a[n++] = argv[i];
        return tt_fuse_main(n, a);
    }
    if (!strcmp(c, "credits")) {
        tt_print_credits();
        return 0;
    }
    if (!strcmp(c, "version") || !strcmp(c, "--version")) {
        puts(TT_NAME " " TT_VERSION);
        return 0;
    }
    usage();
    return 2;
}
