/* Builds a tiny synthetic TiVo disk (APM + 32-bit big-endian MFS) for the test suite. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APP_START   64
#define APP_SEC     8192
#define MEDIA_START (APP_START + APP_SEC)
#define MEDIA_SEC   16384
#define TOTAL       (MEDIA_START + MEDIA_SEC)

static uint8_t *disk;
static void p16(uint8_t *p, uint32_t v)
{
    p[0] = v >> 8;
    p[1] = v;
}
static void p32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}
static uint8_t *vol(uint32_t sec)
{
    return sec < APP_SEC ? disk + (APP_START + (size_t)sec) * 512
                         : disk + (MEDIA_START + (size_t)(sec - APP_SEC)) * 512;
}

static void apm(int i, int n, uint32_t start, uint32_t cnt, const char *name, const char *type)
{
    uint8_t *e = disk + (1 + (size_t)i) * 512;
    p16(e, 0x504d);
    p32(e + 4, n);
    p32(e + 8, start);
    p32(e + 12, cnt);
    strcpy((char *)e + 16, name);
    strcpy((char *)e + 48, type);
    p32(e + 88, 0x33);
}

static uint32_t ctab[256];
static uint32_t icrc(const uint8_t *d)
{
    if (!ctab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            ctab[i] = c;
        }
    static const uint8_t pat[4] = {0xde, 0xad, 0xf0, 0x0d};
    uint32_t c = 0;
    for (int i = 0; i < 512; i++) {
        uint8_t b = (i >= 48 && i < 52) ? pat[i - 48] : d[i];
        c = ctab[(c ^ b) & 0xff] ^ ((c >> 8) & 0x00FFFFFF);
    }
    return c;
}
/* MFS checksum of size bytes with the word at off treated as 0xdeadf00d, stored big-endian at off */
static void set_crc(uint8_t *d, size_t size, size_t off)
{
    static const uint8_t pat[4] = {0xde, 0xad, 0xf0, 0x0d};
    uint32_t c = 0;
    icrc(d); /* builds the table */
    for (size_t i = 0; i < size; i++) {
        uint8_t b = (i >= off && i < off + 4) ? pat[i - off] : d[i];
        c = ctab[(c ^ b) & 0xff] ^ ((c >> 8) & 0x00FFFFFF);
    }
    p32(d + off, c);
}
static void inode_crc(uint32_t fsid)
{
    uint8_t *e = vol(64 + ((fsid * 0x106d9) & 127) * 2);
    p32(e + 48, icrc(e));
}
static void inode(uint32_t fsid, int type, uint32_t size, uint32_t flags, uint32_t nb, const uint32_t *runs,
                  uint32_t bs, uint32_t bu, int chained)
{
    uint32_t n = (fsid * 0x106d9) & 127;
    uint8_t *e = vol(64 + n * 2);
    memset(e, 0, 512);
    p32(e, fsid);
    p32(e + 4, 1);
    p32(e + 16, n);
    p32(e + 24, size);
    p32(e + 28, bs);
    p32(e + 32, bu);
    p32(e + 36, 1700000000);
    e[40] = type;
    p32(e + 44, 0x91231ebc);
    p32(e + 52, flags | (chained ? 0x80000000u : 0));
    p32(e + 56, nb);
    for (uint32_t i = 0; i < nb; i++) {
        p32(e + 60 + i * 8, runs[i * 2]);
        p32(e + 64 + i * 8, runs[i * 2 + 1]);
    }
    p32(e + 48, icrc(e));
}
static uint8_t *dirbuf(uint8_t *e, int *len)
{
    (void)e;
    (void)len;
    return NULL;
}
static int adddir(uint8_t *d, int off, uint32_t fsid, int type, const char *name)
{
    int l = (int)strlen(name) + 2 + 4 + 1;
    l = (l + 3) & ~3;
    p32(d + off, fsid);
    d[off + 4] = l;
    d[off + 5] = type;
    strcpy((char *)d + off + 6, name);
    return off + l;
}
static void inline_dir(uint32_t fsid, uint8_t *d, int len, int chained)
{
    p16(d, len);
    p16(d + 2, 0);
    inode(fsid, 4, len, 0x40000000u, 0, NULL, 0, 0, chained);
    uint32_t n = (fsid * 0x106d9) & 127;
    memcpy(vol(64 + n * 2) + 0x3c, d, len);
    inode_crc(fsid);
}

int main(int argc, char **argv)
{
    int swab = argc > 2 && !strcmp(argv[2], "--swab");
    disk = calloc(TOTAL, 512);
    p16(disk, 0x1492);
    apm(0, 3, 1, 3, "Apple", "Apple_partition_map");
    apm(1, 3, APP_START, APP_SEC, "MFS application region", "MFS");
    apm(2, 3, MEDIA_START, MEDIA_SEC, "MFS media region", "MFS");
    (void)dirbuf;

    /* volume header (state word 0, then magic) */
    uint8_t *h = vol(0);
    p32(h + 4, 0xABBAFEED);
    p32(h + 0x10, 1);
    strcpy((char *)h + 0x24, "/dev/hda2 /dev/hda3");
    p32(h + 0xa4, APP_SEC + MEDIA_SEC);
    p32(h + 0xc4, 16);
    p32(h + 0xc8, 32);
    p32(h + 0xcc, 1);
    set_crc(h, 232, 8);
    /* zone map tables: inode(16) -> app(17) -> media(18) */
    struct {
        int type;
        uint32_t first, size;
        uint32_t at, bak, next, nextbak;
    } z[3] = {{0, 64, 256, 16, 32, 17, 33}, {1, 512, 1024, 17, 33, 18, 34}, {2, APP_SEC, MEDIA_SEC, 18, 34, 0, 0}};
    for (int i = 0; i < 3; i++) {
        uint8_t *t = vol(z[i].at);
        p32(t, z[i].at);
        p32(t + 4, z[i].bak);
        p32(t + 8, 1);
        p32(t + 12, z[i].next);
        p32(t + 16, z[i].next ? z[i].nextbak : 0);
        p32(t + 20, z[i].next ? 1 : 0);
        p32(t + 32, z[i].type);
        p32(t + 44, z[i].first);
        p32(t + 52, z[i].size);
        p32(t + 60, z[i].size / 2);
        set_crc(t, 512, 40);
        memcpy(vol(z[i].bak), t, 512);
    }
    /* file fsid 2 data */
    memcpy(vol(600), "hello from tivotool\n", 20);
    /* stream fsid 4: 40960 bytes in the media zone */
    uint8_t *m = vol(APP_SEC + 100);
    for (int i = 0; i < 80 * 512; i++)
        m[i] = (uint8_t)(i % 251);
    uint32_t frun[2] = {600, 1}, srun[2] = {APP_SEC + 100, 80};
    inode(2, 1, 20, 0, 1, frun, 0, 0, 0);
    inode(4, 2, 10, 0, 1, srun, 4096, 10, 0);
    /* a small file stored inside its inode (what tt_mfs_create models new files on) */
    inode(5, 1, 4, 0x40000000u, 0, NULL, 0, 0, 0);
    memcpy(vol(64 + ((5 * 0x106d9) & 127) * 2) + 0x3c, "tiny", 4);
    inode_crc(5);
    uint8_t d[512] = {0};
    int o = 4;
    o = adddir(d, o, 2, 1, "hello.txt");
    o = adddir(d, o, 5, 1, "tiny.txt");
    o = adddir(d, o, 3, 4, "Recording");
    inline_dir(1, d, o, 0);
    memset(d, 0, sizeof d);
    o = 4;
    o = adddir(d, o, 4, 2, "stream4");
    inline_dir(3, d, o, 0);

    /* optional: byte-swap the whole disk like a Series 1 dd conv=swab dump */
    if (swab)
        for (size_t i = 0; i < (size_t)TOTAL * 512; i += 2) {
            uint8_t c = disk[i];
            disk[i] = disk[i + 1];
            disk[i + 1] = c;
        }
    FILE *f = fopen(argv[1], "wb");
    if (!f) return 1;
    fwrite(disk, 512, TOTAL, f);
    fclose(f);
    return 0;
}
