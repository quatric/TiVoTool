/* Icons for the on-screen remote. The artwork is original (tools/make_icons.py, the PNG files in resources/remote); the
 * PNG files are embedded in remote_icons_data.h and decoded here with zlib so every window can draw them. Include once
 * per program. */
#ifndef REMOTE_ICONS_H
#define REMOTE_ICONS_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "remote_icons_data.h"

/* decode an 8-bit RGBA PNG (any filter type, not interlaced); returns malloc'd w*h*4 straight-alpha bytes */
static uint8_t *ri_decode(const unsigned char *p, unsigned len, int *ow, int *oh)
{
    if (len < 33 || memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return NULL;
    unsigned w = 0, h = 0, pos = 8, zl = 0;
    unsigned char *z = malloc(len);
    int ok = 0;
    while (z && pos + 12 <= len) {
        unsigned n = (unsigned)p[pos] << 24 | p[pos + 1] << 16 | p[pos + 2] << 8 | p[pos + 3];
        const unsigned char *t = p + pos + 4, *d = p + pos + 8;
        if (pos + 12 + n > len) break;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            w = (unsigned)d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3];
            h = (unsigned)d[4] << 24 | d[5] << 16 | d[6] << 8 | d[7];
            ok = d[8] == 8 && d[9] == 6 && d[12] == 0 && w && h && w <= 4096 && h <= 4096;
        } else if (!memcmp(t, "IDAT", 4)) {
            memcpy(z + zl, d, n);
            zl += n;
        } else if (!memcmp(t, "IEND", 4))
            break;
        pos += 12 + n;
    }
    if (!ok) {
        free(z);
        return NULL;
    }
    uLongf rl = (uLongf)h * (w * 4 + 1);
    unsigned char *raw = malloc(rl);
    uint8_t *out = malloc((size_t)w * h * 4);
    if (!raw || !out || uncompress(raw, &rl, z, zl) != Z_OK || rl < (uLongf)h * (w * 4 + 1)) {
        free(z);
        free(raw);
        free(out);
        return NULL;
    }
    free(z);
    unsigned stride = w * 4;
    for (unsigned y = 0; y < h; y++) {
        unsigned char *row = raw + (size_t)y * (stride + 1), f = row[0], *cur = row + 1;
        unsigned char *prev = y ? raw + (size_t)(y - 1) * (stride + 1) + 1 : NULL;
        for (unsigned x = 0; x < stride; x++) {
            int a = x >= 4 ? cur[x - 4] : 0, b = prev ? prev[x] : 0, c = (prev && x >= 4) ? prev[x - 4] : 0, v = cur[x];
            switch (f) {
            case 1:
                v += a;
                break;
            case 2:
                v += b;
                break;
            case 3:
                v += (a + b) / 2;
                break;
            case 4: {
                int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c);
                v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                break;
            }
            }
            cur[x] = (unsigned char)v;
        }
        memcpy(out + (size_t)y * stride, cur, stride);
    }
    free(raw);
    *ow = (int)w;
    *oh = (int)h;
    return out;
}

/* the icon for a remote key, scaled to size x size (box filter) and tinted 0xRRGGBB; NULL when the key has no icon.
 * Result is size*size*4 bytes, R G B A, straight (not premultiplied) alpha. */
static uint8_t *remote_icon(const char *key, int size, unsigned tint)
{
    for (int i = 0; i < REMOTE_ICON_N; i++) {
        if (strcmp(REMOTE_ICONS[i].key, key)) continue;
        int w, h;
        uint8_t *src = ri_decode(REMOTE_ICONS[i].png, REMOTE_ICONS[i].len, &w, &h);
        if (!src) return NULL;
        uint8_t *dst = calloc((size_t)size * size, 4);
        for (int y = 0; dst && y < size; y++)
            for (int x = 0; x < size; x++) {
                int x0 = x * w / size, x1 = (x + 1) * w / size, y0 = y * h / size, y1 = (y + 1) * h / size;
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                unsigned sum = 0, n = 0;
                for (int yy = y0; yy < y1 && yy < h; yy++)
                    for (int xx = x0; xx < x1 && xx < w; xx++) {
                        sum += src[((size_t)yy * w + xx) * 4 + 3];
                        n++;
                    }
                uint8_t *o = dst + ((size_t)y * size + x) * 4;
                o[0] = (uint8_t)(tint >> 16);
                o[1] = (uint8_t)(tint >> 8);
                o[2] = (uint8_t)tint;
                o[3] = n ? (uint8_t)(sum / n) : 0;
            }
        free(src);
        return dst;
    }
    return NULL;
}
#endif
