/*
 * TiVoTool core: image containers, Apple partition map, MFS, ext2/3/4,
 * mfstools backups, a unified virtual file system, and helpers.
 */
#ifndef TT_H
#define TT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef TT_VERSION
#define TT_VERSION "0.0.0-dev"
#endif
#define TT_NAME "TiVoTool"

/* ---------------------------------------------------------------- sources */
/* A random-access byte source. rd returns 0 when all n bytes were read. */
typedef struct tt_src tt_src;
struct tt_src {
    int64_t size; /* bytes; -1 unknown */
    int (*rd)(tt_src *, uint64_t off, void *buf, size_t n);
    int (*wr)(tt_src *, uint64_t off, const void *buf, size_t n); /* NULL if read-only */
    void (*cl)(tt_src *);
    void *p;
    char desc[160];
};

int tt_read(tt_src *s, uint64_t off, void *buf, size_t n);
int tt_write(tt_src *s, uint64_t off, const void *buf, size_t n);
void tt_close(tt_src *s);
/* realloc that ends the program with a message when memory runs out, so callers need not check */
static inline void *tt_xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fprintf(stderr, "Out of memory\n");
        exit(1);
    }
    return q;
}

tt_src *tt_src_file(const char *path, int rw);         /* regular file or raw device */
tt_src *tt_src_create(const char *path, int64_t size); /* new/truncated file */
tt_src *tt_src_swab(tt_src *under);                    /* 16-bit byte swap (dd conv=swab); takes ownership */
tt_src *tt_src_slice(tt_src *under, uint64_t off, uint64_t len, int own);
/* zlib stream (skip a 2 byte header), gzip, or raw deflate, readable at any offset. mode: 0 zlib 1 raw 2 gzip */
tt_src *tt_src_inflate(tt_src *under, uint64_t start, uint64_t end, int mode, int64_t usize);
tt_src *tt_src_vhd(tt_src *under);                        /* fixed or dynamic VHD; takes ownership */
tt_src *tt_src_zip(tt_src *under, char *name, size_t nl); /* first entry of a ZIP (deflate or stored) */

/* ------------------------------------------------------------ partitions */
typedef struct {
    int num; /* 1-based map entry */
    char name[40], type[40];
    uint64_t start; /* sectors */
    uint64_t sectors;
    int big; /* TiVo 64-bit entry */
} tt_part;

typedef struct tt_disk {
    tt_src *src; /* the raw (de-swabbed) disk */
    int swab;    /* source was byte-swapped */
    int lsb;     /* partition map is little endian (Roamio+) */
    tt_part *parts;
    int nparts;
    uint64_t sectors;
    char fmt[48]; /* "raw", "vhd", "zip", ... */
} tt_disk;

tt_disk *tt_disk_open(const char *path, int rw, const char *cache, char *err, size_t el);
tt_disk *tt_disk_from_src(tt_src *s, const char *fmt, char *err, size_t el);
void tt_disk_close(tt_disk *d);
int tt_apm_parse(tt_disk *d);
/* for sizes left at 0: 128 MiB where d has only the empty entry an MFS Tools backup leaves for swap or /var */
void tt_disk_default_sizes(const tt_disk *d, uint64_t *swap_mib, uint64_t *var_mib);
/* a read-only view of d with swap and /var at new sizes (0 keeps one); close it before d */
tt_disk *tt_disk_resized(tt_disk *d, uint64_t swap_mib, uint64_t var_mib, char *err, size_t el);
/* partition-relative sector access */
int tt_part_read(tt_disk *d, const tt_part *p, uint64_t sec, void *buf, size_t nsec);
int tt_part_write(tt_disk *d, const tt_part *p, uint64_t sec, const void *buf, size_t nsec);
const char *tt_part_kind(const tt_part *p); /* "MFS", "ext", "boot", "swap", "apm", "?" */
void tt_ext_mount_name(const tt_part *p, char *out, size_t n);
int tt_ext_write(tt_disk *d, const char *path, const void *data, size_t len, int create, char *err, size_t el);

/* ------------------------------------------------------------ virtual FS */
#define TT_MAX_NAME 256
typedef struct {
    char name[TT_MAX_NAME];
    int is_dir;
    int kind; /* MFS: 1 file 2 stream 4 dir 8 db; ext: 0 */
    uint64_t size;
    uint32_t id; /* fsid or inode */
    uint32_t mtime;
} tt_dirent;

typedef struct tt_fs tt_fs;
struct tt_fs {
    char kind[16];
    char label[64];
    int (*readdir)(tt_fs *, const char *path, tt_dirent **out, int *n);
    int (*stat)(tt_fs *, const char *path, tt_dirent *out);
    int64_t (*read)(tt_fs *, const char *path, uint64_t off, void *buf, size_t n);
    void (*cl)(tt_fs *);
    void *p;
};
void tt_dirents_free(tt_dirent *d);
void tt_fs_close(tt_fs *f);

/* ------------------------------------------------------------------ MFS */
typedef struct tt_mfs tt_mfs;
typedef struct {
    uint32_t fsid, refcount, size, blocksize, blockused, mtime, flags, numblocks;
    int type;     /* 1 file 2 stream 4 dir 8 db */
    uint64_t aux; /* backend private (v3 backups: stream offset) */
    uint8_t raw[512];
} tt_inode;

/* Backends other than a mounted volume set (v3 backups) plug in here. */
typedef struct {
    int (*inode)(void *ctx, uint32_t fsid, tt_inode *out);
    int64_t (*read)(void *ctx, const tt_inode *in, uint64_t off, void *buf, size_t n);
    int (*foreach)(void *ctx, int (*cb)(const tt_inode *, void *), void *ud);
    int lsb, is64;
} tt_mfs_hooks;
tt_mfs *tt_mfs_open_hooks(const tt_mfs_hooks *h, void *ctx);
tt_mfs *tt_mfs_open_disks(tt_disk **d, int nd, char *err, size_t el);
int tt_mfs_foreach_inode(tt_mfs *m, int (*cb)(const tt_inode *, void *), void *ud);
int tt_inode_parse(const uint8_t raw[512], int lsb, int is64, tt_inode *out);

tt_mfs *tt_mfs_open(tt_disk *d, char *err, size_t el);
void tt_mfs_close(tt_mfs *m);
int tt_mfs_is64(tt_mfs *m);
int tt_mfs_partial(tt_mfs *m); /* 1 when the image lacks some partitions of the volume set */
int tt_mfs_lsb(tt_mfs *m);
uint64_t tt_mfs_sectors(tt_mfs *m, int zone_type); /* 0 inode 1 app 2 media: total sectors */
uint64_t tt_mfs_free(tt_mfs *m, int zone_type);
const char *tt_mfs_volumes(tt_mfs *m);
uint32_t tt_mfs_inode_count(tt_mfs *m);
int tt_mfs_inode_by_num(tt_mfs *m, uint32_t n, tt_inode *out);
int tt_mfs_inode(tt_mfs *m, uint32_t fsid, tt_inode *out);
uint64_t tt_inode_bytes(const tt_inode *in);
int64_t tt_mfs_read(tt_mfs *m, const tt_inode *in, uint64_t off, void *buf, size_t n);
uint32_t tt_mfs_resolve(tt_mfs *m, const char *path);
tt_fs *tt_mfs_fs(tt_mfs *m, int own);
/* zones, volume set and data runs (for backups and expansion) */
int tt_mfs_nzones(tt_mfs *m);
int tt_mfs_zone_info(tt_mfs *m, int i, int *type, uint64_t *first, uint64_t *size, uint64_t *free_);
uint64_t tt_mfs_total_sectors(tt_mfs *m);
int tt_mfs_nvols(tt_mfs *m);
int tt_mfs_vol_info(tt_mfs *m, int i, int *partno, uint64_t *start, uint64_t *sectors);
int tt_mfs_runs(tt_mfs *m, const tt_inode *in, int (*cb)(uint64_t sector, uint64_t count, void *), void *ud);
/* MFS object database (schema-less dump of attributes) */
int tt_mfs_dump_object(tt_mfs *m, uint32_t fsid, char *out, size_t n);
/* title/summary of a recording stream fsid, best effort; returns 0 if known */
int tt_mfs_recording_title(tt_mfs *m, uint32_t stream_fsid, char *title, size_t n);

/* mfsadd / mfsexpand planning and execution (writes only with commit=1) */
typedef struct {
    uint64_t app_sectors, media_sectors, free_sectors;
    int can_expand;
    char msg[256];
} tt_expand_plan;
int tt_mfs_expand_plan(tt_disk *d, tt_expand_plan *out);
int tt_apm_add(tt_disk *d, const char *name, const char *type, uint64_t start, uint64_t sectors, char *err,
               size_t el); /* returns the new partition number */
int tt_mfs_expand_apply(tt_disk *d, int dry, char *msg, size_t n);
int tt_mfs_zone_selftest(tt_mfs *m, char *msg, size_t n);
int tt_mfs_create(tt_mfs *m, const char *path, const void *data, size_t len, char *err,
                  size_t el); /* EXPERIMENTAL: new small file (<= 452 bytes) in a folder */
int tt_mfs_replace(tt_mfs *m, const char *path, const void *data, size_t len, char *err,
                   size_t el);                                /* edit a file in place (must fit its allocation) */
int tt_mfs_zone_rebuild_test(tt_mfs *m, char *msg, size_t n); /* decode free space, rebuild each zone map, compare */
int tt_zone_map_bytes(uint64_t blocks, int is64);
int tt_mfs_header(tt_mfs *m, uint8_t out[512]);                       /* the volume header sector */
int tt_mfs_vol_read(tt_mfs *m, uint64_t sec, void *buf, size_t nsec); /* volume-relative sectors */
int tt_mfs_zone_table(tt_mfs *m, int i, uint32_t *len, uint32_t *type, uint32_t *stamp, uint32_t *minalloc,
                      uint64_t *size);
/* Build a whole zone map (used: one flag per block, NULL = all free); chain fields point at the next map (0 when last).
 */
int tt_zone_build(uint8_t *buf, int zsectors, int is64, int le, uint64_t sector, uint64_t backup, uint64_t first,
                  uint64_t size, uint32_t minalloc, uint32_t type, uint32_t logstamp, uint32_t fsmem_base,
                  const uint8_t *used, uint64_t nsec, uint64_t nbak, uint32_t nlen, uint64_t nsize, uint32_t nmin);
int tt_mfs_verify(tt_mfs *m, char *msg, size_t n); /* >0: bad checksums, <0: unsupported */
int tt_mfs_add_pair(tt_disk *d, int app_num, int media_num, unsigned minalloc, int dry, char *err, size_t el);
/* mfssupersize: patched copy of the active disk configuration record (caller frees *out); returns MaxDiskSize count or
 * <0 */
int tt_mfs_supersize_plan(tt_mfs *m, uint32_t value, uint8_t **out, size_t *outlen, uint32_t *oldv, char *msg,
                          size_t n);

/* ---------------------------------------------------------------- ext2/3/4 */
tt_fs *tt_ext_open(tt_disk *d, const tt_part *p, char *err, size_t el);

/* ------------------------------------------------------------ backups */
typedef struct tt_bak tt_bak;
tt_bak *tt_bak_open(const char *path, const char *cache, char *err, size_t el);
void tt_bak_close(tt_bak *b);
int tt_bak_version(tt_bak *b); /* 1 or 3 */
void tt_bak_info(tt_bak *b, char *out, size_t n);
tt_disk *tt_bak_disk(tt_bak *b); /* v1: reconstructed virtual disk; v3: NULL */
tt_disk *tt_bak_restore_disk(
    tt_bak *b, char *err,
    size_t el); /* the disk a backup was taken from: v1/live as tt_bak_disk, v3 rebuilt on demand (original layout) */
tt_fs *tt_bak_mfs_fs(tt_bak *b); /* explorable MFS (v1 via disk, v3 via inode index) */
int tt_bak_extract_raw(tt_bak *b, const char *outpath, void (*prog)(void *, uint64_t, uint64_t), void *ud, char *err,
                       size_t el);

/* ------------------------------------------------------------ unified image */
typedef struct tt_image {
    char path[1024];
    char fmt[48];
    tt_disk *disk;
    tt_bak *bak;
    tt_fs *root; /* merged: /MFS, /<ext partitions> */
    char info[512];
    char osver[512]; /* TiVo software version summary (empty when it cannot be found) */
} tt_image;
tt_image *tt_image_open(const char *path, const char *cache, char *err, size_t el);
void tt_image_close(tt_image *i);
/* TiVo OS (software) version, from the MFS /SwSystem records and each root partition's /etc/build-version */
typedef struct {
    char version[64]; /* 11.0n.K1 */
    char model[16];   /* 652 (TCD652), from the SwSystem entry name */
    char full[112];   /* 11.0n.K1-01-2-652 */
    char build[160];  /* b-11-0-mr @964432 2016.12.05-1750 release-mips */
    char date[32];    /* 2016.12.05-1750 */
    char source[64];  /* where it was read */
    int platform;     /* the digit in -01-N: 1 Series 1, 2 Series 2 and later; 0 unknown */
    int active;       /* the running software (MFS ACTIVE record, or the root partition named in the boot parameters) */
} tt_osver;
int tt_os_versions(tt_image *im, tt_osver *out, int max);
/* boot parameters from block 0 ("root=/dev/hda4 brev=0x1041 ..."); returns 0 and fills out, or -1 */
int tt_image_bootparams(tt_image *im, char *out, size_t n);

/* ------------------------------------------------------------ imaging */
typedef enum { TT_OUT_RAW, TT_OUT_VHD, TT_OUT_BAK, TT_OUT_TBK, TT_OUT_LIVE, TT_OUT_TBK3 } tt_outfmt;
typedef struct {
    tt_outfmt fmt;
    int swab_out; /* write byte-swapped output: 1 yes, 0 no, -1 follow the source */
    int force;    /* allow writing to a raw device */
    int level;    /* zlib level for .bak/.tbk (default 6) */
    int compress; /* for raw output: zlib-compress is not offered; used for bak/tbk */
    int swab_in;  /* force-treat the source as byte swapped */
    void (*progress)(void *ud, uint64_t done, uint64_t total);
    void *ud;
    volatile int *cancel;
    int truncate; /* raw .img only: stop after the last non-zero data (a smaller file; it reads back like the full
                     image) */
    uint64_t swap_mib, var_mib; /* restore only: new partition sizes; 0 keeps the source's, or makes a missing one */
} tt_copy_opts;
/* Back up a source (raw device / raw image / vhd / zip) to a file. */
int tt_backup(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el);
/* Restore an image/backup onto a target file or device. */
int tt_restore(const char *src, const char *dst, const tt_copy_opts *o, char *err, size_t el);

int tt_vhd_footer(uint64_t size, uint8_t out[512]);

/* Editing. The warning every front end shows before an edit, word for word. */
#define TT_EDIT_WARNING                                                                                                \
    "Later Series 2 and up need a modification to the PROM chip in order to load some of the modified assets. Are you sure you want to do this?"
/* Replace the contents of a file inside an image or drive (MFS, or a Linux partition). Images and drives are edited
 * in place. A .tbk/.bak backup is restored once to "<name>-edited.img", which is edited and can then be edited again
 * in place; with out_backup a new backup is written there instead. The original is never overwritten. The edited
 * file's path is copied to done_path. */
int tt_edit_file(const char *image, const char *mfs_path, const void *data, size_t len, const char *out_backup,
                 char *done_path, size_t dn, char *err, size_t el);
/* Same, but creates a NEW small file (up to 452 bytes) at mfs_path instead of replacing one. Experimental. */
int tt_create_file(const char *image, const char *mfs_path, const void *data, size_t len, const char *out_backup,
                   char *done_path, size_t dn, char *err, size_t el);
/* tiny settings file (~/.tivotool/settings, key=value); used for "don't show this warning again" */
int tt_pref_get(const char *key, char *out, size_t n); /* 1 when set */
int tt_pref_set(const char *key, const char *val);     /* 0 on success; NULL val removes the key */

/* ------------------------------------------------------------ extras */
int tt_http_serve(tt_image *img, int port, const char *bindaddr, volatile int *stop, char *err, size_t el);
int tt_fuse_main(int argc, char **argv);
void tt_fmt_size(uint64_t n, char *out, size_t sz);

/* Whole drives that can be backed up or restored onto (macOS: /dev/rdiskN, internal IDE/SATA ones too, but not a disk
 * with a mounted volume). */
typedef struct {
    char path[32];
    char name[96];
    uint64_t size;
} tt_drive;
int tt_list_drives(tt_drive *d, int max);
/* tt_live.c: working on a plugged-in drive */
extern int tt_elevate_drives; /* GUIs: ask for the password when a drive needs it */
#define TT_DRIVE_WARNING                                                                                               \
    "This writes to the drive itself. A mistake or an unplug can leave the TiVo unable to start, so "                  \
    "back the whole drive up first. The old contents of a replaced file are saved for undo; a new "                    \
    "file cannot be removed again."
int tt_is_drive_path(const char *path);
int tt_fd_from_helper(char *const argv[]);
int tt_fd_pass(const char *path);
int tt_elevated_fd(const char *path);
int tt_save_undo(const char *mfs_path, const void *data, size_t len, char *out, size_t n);
const char *tt_last_undo(void); /* where the last drive edit kept the old contents, or "" */
/* macOS: raw drives need root. tt_priv_needed says so; tt_priv_copy asks for the administrator's password and runs the
 * bundled tivotool-cli backup/restore with those rights (progress as pct/100; 0 ok, -2 cancelled, -1 error). */
int tt_priv_needed(const char *a, const char *b);
int tt_priv_copy(int restore, const char *src, const char *dst, int fmt, int truncate, volatile int *cancel,
                 void (*progress)(void *, uint64_t, uint64_t), void *ud, char *err, size_t el);
/* Ask the OS not to cache a big sequential file written by us (macOS), so a multi-GB backup does not swamp the machine.
 */
void tt_src_nocache(tt_src *s);
/* Discord Rich Presence + webhook (best effort, never fatal) */
void tt_discord_presence(const char *state, const char *details);
int tt_discord_webhook(const char *message);
/* TiVo network: discovery, remote control, Now Playing, downloads, HMO server (tt_tivonet.c) */
typedef struct {
    char name[64], ip[48], platform[48], tsn[24];
    int port;
} tt_tivo;
typedef struct {
    char title[160], episode[160], url[512], date[24];
    uint64_t size;
    uint32_t secs;
    int folder, in_progress, protected_;
} tt_np_item;
int tt_tivo_discover(tt_tivo *out, int max, int ms);
const char *tt_tivo_key_list(void);
int tt_tivo_remote_legacy(const char *ip, const char *const *keys, int n, int delay_ms, char *err, size_t el);
int tt_tivo_remote_rpc(const char *ip, const char *mak, const char *cert, const char *const *keys, int n, int delay_ms,
                       char *err, size_t el);
int tt_tivo_rpc(const char *ip, const char *mak, const char *cert, const char *type, const char *fields, char *out,
                size_t on, char *err, size_t el);
int tt_tivo_nowplaying(const char *ip, const char *mak, tt_np_item **out, int *n, char *err, size_t el);
int tt_tivo_download(const char *ip, const char *mak, const char *url, const char *out, int ts, char *err, size_t el);
/* download a recording and decrypt it to a plain .mpg (the encrypted copy is removed); 0 on success */
int tt_tivo_extract(const char *ip, const char *mak, const char *url, const char *out_mpg, char *err, size_t el);
/* "Title - Episode [date]" with characters that are not allowed in file names replaced, plus ext (like ".mpg") */
void tt_np_filename(const tt_np_item *it, const char *ext, char *out, size_t n);
int tt_decrypt_main(int argc, char **argv);
/* ask account.tivodatabase.com what service state a TiVo has (the TSN is the only thing sent); out gets e.g. "Product
 * Lifetime Service" */
int tt_tivo_status(const char *tsn, char *out, size_t on, char *err, size_t el);
int tt_hmo_serve(const char *dir, int port, const char *name, volatile int *stop, char *err, size_t el);
/* mobipeg (quatric/mobipeg) fetch for .ty viewing: returns 0 and the path of the binary */
int tt_mobipeg_get(char *path, size_t n, char *err, size_t el);
/* download if needed, then open file in mobipeg */
int tt_mobipeg_open(const char *file, char *err, size_t el);
/* sound effects (off by default) */
enum { TT_SFX_CLICK, TT_SFX_OPEN, TT_SFX_DONE, TT_SFX_ERROR, TT_SFX_STARTUP, TT_SFX_COUNT };
void tt_sfx_enable(int on);
int tt_sfx_enabled(void);
void tt_sfx(int id);

/* repairs: boot block, eSATA divorce, cleanup mark, SD-H400 capacity lock */
/* lists problems through out(); returns how many, -1 when this source cannot be checked */
int tt_mfs_fsck(tt_mfs *m, void (*out)(void *, const char *), void *ud, uint64_t *purge, int apply);
/* (purge: also count, and with apply zero, the free sectors of a volume that has no problems) */
char *tt_mfs_recording_xml(tt_mfs *m, uint32_t fsid, uint32_t subid, uint32_t *parts, int maxp, int *nparts);
int tt_mfs_stream_recording(tt_mfs *m, uint32_t stream_fsid, uint32_t *fsid, uint32_t *subid);
int tt_mfs_stream_import(tt_mfs *m, uint32_t fsid, uint64_t len, int (*src)(void *, uint8_t *, size_t), void *ud,
                         int apply, char *msg, size_t n);
enum { TT_FIX_MFSADD, TT_FIX_APM, TT_FIX_8TB };
/* 0 done (or possible, without apply), 1 nothing to do, -1 refused or failed */
int tt_apm_repair(tt_disk *d, int op, int drop, int apply, const char *save, char *msg, size_t n);
int tt_mfs_header_devlist(uint8_t h[512], int le, const char *from, const char *to, char *msg, size_t n);
int tt_bootfix_block(uint8_t b[512], char *msg, size_t n);
int tt_mfs_divorce_header(uint8_t h[512], int is64, int le, char *msg, size_t n);
int tt_mfs_header_op(tt_disk *d, int op, int apply, uint8_t before[512], char *msg, size_t n);
int tt_mfs_caplock_patch(uint8_t *b, size_t len, int le, uint32_t clips, uint32_t user, uint32_t old[2], char *msg,
                         size_t n);
int tt_mfs_caplock_plan(tt_mfs *m, uint32_t clips, uint32_t user, uint8_t **out, size_t *outlen, uint32_t old[2],
                        char *msg, size_t n);

/* qunlock: the ATA task file the DOS qunlock.exe writes, sent to a Quantum drive */
typedef struct {
    uint8_t features, count, lbal, lbam, lbah, device, command;
} tt_ata_tf;
void tt_qunlock_taskfile(tt_ata_tf *tf);
void tt_qunlock_identify_parse(const uint8_t id[512], char model[41], uint32_t *sectors);
int tt_qunlock_is_quantum(const char *model);
int tt_qunlock_identify(const char *drive, char model[41], uint32_t *sectors, char *err, size_t el);
int tt_qunlock_send(const char *drive, char *err, size_t el);

#endif
