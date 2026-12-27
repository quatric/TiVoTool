/* Builds small drives with the partition layouts the table repairs expect, and prints one back with its own checksum
 * check. usage: mkfix make <image> s5|s4|8tb|full   |   mkfix check <image> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTORS 4096
static uint8_t img[SECTORS][512];
static int le;

static void put(uint8_t *p, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        p[le ? i : bytes - 1 - i] = (uint8_t)(v >> (8 * i));
}
static uint64_t get(const uint8_t *p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++)
        v |= (uint64_t)p[le ? i : bytes - 1 - i] << (8 * i);
    return v;
}
static uint32_t crc(const uint8_t *d, size_t n)
{
    uint8_t pat[4];
    put(pat, 0xdeadf00d, 4);
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (i >= 8 && i < 12) ? pat[i - 8] : d[i];
        for (int k = 0; k < 8; k++)
            c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1;
    }
    return c;
}
static void entry(int num, int total, uint32_t start, uint32_t size, const char *name, const char *type)
{
    uint8_t *e = img[num];
    put(e, 0x504d, 2);
    put(e + 4, (uint32_t)total, 4);
    put(e + 8, start, 4);
    put(e + 12, size, 4);
    strncpy((char *)e + 16, name, 32);
    strncpy((char *)e + 48, type, 32);
    put(e + 84, size, 4);
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "make")) {
        const char *kind = argv[3];
        le = !strcmp(kind, "s5") || !strcmp(kind, "full");
        int big8 = !strcmp(kind, "8tb"), total = big8 ? 15 : 16;
        img[0][0] = le ? 0x92 : 0x14;
        img[0][1] = le ? 0x14 : 0x92;
        entry(1, total, 1, 63, "Apple", "Apple_partition_map");
        for (int i = 2; i <= 9; i++) {
            uint32_t size = !strcmp(kind, "full") || i > 7 ? 16 : 1; /* 2..7 are placeholders */
            entry(i, total, 64 + (uint32_t)i * 16, size, "placeholder", "Ext2");
        }
        uint32_t app = 512, at = app + 64;
        entry(10, total, app, 64, "MFS application region", "MFS");
        entry(11, total, at, 64, "MFS media region", "MFS");
        entry(12, total, at + 64, 64, "MFS application region 2", "MFS");
        entry(13, total, at + 128, 64, "MFS media region 2", "MFS");
        entry(14, total, at + 192, 64, big8 || le ? "SQLite" : "SQLite", "Ext2");
        entry(15, total, 1024, 100, "new app", "MFS");
        if (!big8) entry(16, total, 1124, 200, "new media", "MFS");
        uint8_t h[512] = {0};
        put(h + (le ? 0 : 4), 0xabbafeedu | 0x40000000u, 4);
        strcpy((char *)h + 0x24, big8 ? "/dev/sda10 /dev/sda11 /dev/sda12 /dev/sda13 /dev/sda15"
                                      : "/dev/sda10 /dev/sda11 /dev/sda15 /dev/sda16");
        put(h + 8, crc(h, 280), 4);
        memcpy(img[app], h, 512);
        memcpy(img[app + 63], h, 512);
        FILE *f = fopen(argv[2], "wb");
        return !f || fwrite(img, 512, SECTORS, f) != SECTORS || fclose(f);
    }
    FILE *f = argc == 3 ? fopen(argv[2], "rb") : NULL;
    if (!f || fread(img, 512, SECTORS, f) != SECTORS) return 2;
    fclose(f);
    le = img[0][0] == 0x92;
    int n = (int)get(img[1] + 4, 4);
    printf("parts %d\n", n);
    uint64_t app = 0, size = 0;
    for (int i = 1; i <= 16; i++) {
        uint8_t *e = img[i];
        if (!get(e, 2)) continue;
        int big = get(e, 2) == 0x504e, w = big ? 8 : 4;
        uint64_t start = get(e + 8, w), cnt = get(e + 8 + w, w);
        printf("p%d %llu %llu %.32s count=%d\n", i, (unsigned long long)start, (unsigned long long)cnt,
               (char *)e + (big ? 24 : 16), (int)get(e + 4, 4));
        if (i == 10) app = start, size = cnt;
    }
    uint8_t *h = img[app];
    printf("devlist %.132s\n", (char *)h + 0x24);
    printf("header %s\n", get(h + 8, 4) == crc(h, 280) && !memcmp(h, img[app + size - 1], 512) ? "ok" : "BAD");
    return 0;
}
