/* Opening disk images of every flavour and reading the TiVo Apple partition map. */
#include "tt.h"
#include "tt_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const unsigned char *p, int le)
{
    return le ? (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]
              : (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static uint64_t rd64(const unsigned char *p, int le)
{
    uint64_t a = rd32(p, le), b = rd32(p + 4, le);
    return le ? (b << 32 | a) : (a << 32 | b);
}
static uint16_t rd16(const unsigned char *p, int le)
{
    return le ? p[1] << 8 | p[0] : p[0] << 8 | p[1];
}

static void seterr(char *e, size_t n, const char *m)
{
    if (e && n) snprintf(e, n, "%s", m);
}

/* Decide whether the raw bytes look like a TiVo APM, returning the byte-swap and endian state. */
static int sniff_apm(tt_src *s, int *swab, int *lsb, int *big)
{
    unsigned char b[512];
    if (s->size >= 0 && s->size < 1024) return 0;
    if (tt_read(s, 512, b, 512)) return 0;
    *swab = *lsb = *big = 0;
    if (b[0] == 'P' && (b[1] == 'M' || b[1] == 'N')) {
        *big = b[1] == 'N';
        return 1;
    }
    if (b[1] == 'P' && (b[0] == 'M' || b[0] == 'N')) {
        *big = b[0] == 'N';
        /* Either byte-swapped big endian (Series 1) or little endian native (Roamio+). */
        uint32_t as_le = rd32(b + 4, 1);
        uint32_t as_sw = (uint32_t)b[5] << 24 | b[4] << 16 | b[7] << 8 | b[6];
        if (as_le && as_le < 4096) {
            *lsb = 1;
            return 1;
        }
        if (as_sw && as_sw < 4096) {
            *swab = 1;
            return 1;
        }
    }
    return 0;
}

int tt_apm_parse(tt_disk *d)
{
    unsigned char b[512];
    free(d->parts);
    d->parts = NULL;
    d->nparts = 0;
    if (tt_read(d->src, 512, b, 512)) return -1;
    int big = (b[0] == 'P' || b[1] == 'P') ? (b[0] == 'N' || b[1] == 'N') : 0;
    int le = d->lsb;
    if (b[0] != 'P' && !(le && b[0] == 'P')) { /* little endian tables store "MP" */
    }
    uint32_t count = rd32(b + 4, le);
    if (count == 0 || count > 256) return -1;
    d->parts = calloc(count, sizeof(tt_part));
    if (!d->parts) return -1;
    for (uint32_t i = 0; i < count; i++) {
        if (tt_read(d->src, 512 + (uint64_t)i * 512, b, 512)) break;
        int ebig = le ? (b[1] == 'N' || b[0] == 'N') : (b[1] == 'N');
        int ok = le ? (rd16(b, 1) == 0x504d || rd16(b, 1) == 0x504e) : (rd16(b, 0) == 0x504d || rd16(b, 0) == 0x504e);
        if (!ok) break;
        tt_part *p = &d->parts[d->nparts];
        p->num = (int)i + 1;
        p->big = ebig;
        if (ebig) {
            p->start = rd64(b + 8, le);
            p->sectors = rd64(b + 16, le);
            memcpy(p->name, b + 24, 32);
            memcpy(p->type, b + 56, 32);
        } else {
            p->start = rd32(b + 8, le);
            p->sectors = rd32(b + 12, le);
            memcpy(p->name, b + 16, 32);
            memcpy(p->type, b + 48, 32);
        }
        p->name[32] = p->type[32] = 0;
        d->nparts++;
    }
    (void)big;
    return d->nparts ? 0 : -1;
}

tt_disk *tt_disk_from_src(tt_src *s, const char *fmt, char *err, size_t el)
{
    unsigned char m[8] = {0};
    tt_src *cur = s;
    char f[48];
    snprintf(f, sizeof f, "%s", fmt && *fmt ? fmt : "raw");
    if (!tt_read(cur, 0, m, 4)) {
        if (m[0] == 'P' && m[1] == 'K' && m[2] == 3 && m[3] == 4) {
            char nm[256] = {0};
            tt_src *z = tt_src_zip(cur, nm, sizeof nm);
            if (!z) {
                seterr(err, el, "unsupported zip (need a stored or deflated image)");
                tt_close(cur);
                return NULL;
            }
            cur = z;
            snprintf(f, sizeof f, "zip");
        } else if (m[0] == 0x1f && m[1] == 0x8b) {
            tt_src *z = tt_src_inflate(cur, 0, (uint64_t)cur->size, 2, -1);
            if (!z) {
                seterr(err, el, "bad gzip header");
                tt_close(cur);
                return NULL;
            }
            cur = z;
            snprintf(f, sizeof f, "gzip");
        }
    }
    if (strcmp(f, "vhd")) {
        unsigned char c[8];
        int isvhd = cur->size > 1024 && ((!tt_read(cur, cur->size - 512, c, 8) && !memcmp(c, "conectix", 8)) ||
                                         (!tt_read(cur, 0, c, 8) && !memcmp(c, "conectix", 8)));
        if (isvhd) {
            tt_src *v = tt_src_vhd(cur);
            if (!v) {
                seterr(err, el, "unsupported VHD (differencing disks are not supported)");
                tt_close(cur);
                return NULL;
            }
            cur = v;
            snprintf(f, sizeof f, "%s", !strcmp(f, "raw") ? "vhd" : "vhd in zip/gzip");
        }
    }
    int swab = 0, lsb = 0, big = 0;
    if (!sniff_apm(cur, &swab, &lsb, &big)) {
        seterr(err, el, "no TiVo partition map found");
        tt_close(cur);
        return NULL;
    }
    if (swab) {
        tt_src *sw = tt_src_swab(cur);
        if (!sw) {
            tt_close(cur);
            return NULL;
        }
        cur = sw;
    }
    tt_disk *d = calloc(1, sizeof *d);
    if (!d) {
        tt_close(cur);
        return NULL;
    }
    d->src = cur;
    d->swab = swab;
    d->lsb = lsb;
    d->sectors = cur->size >= 0 ? (uint64_t)cur->size / 512 : 0;
    snprintf(d->fmt, sizeof d->fmt, "%s", f);
    if (tt_apm_parse(d)) {
        seterr(err, el, "partition map unreadable");
        tt_disk_close(d);
        return NULL;
    }
    return d;
}

tt_disk *tt_disk_open(const char *path, int rw, const char *cache, char *err, size_t el)
{
    (void)cache;
    tt_src *s = tt_src_file(path, rw);
    if (!s) {
        if (err) snprintf(err, el, "cannot open %s", path);
        return NULL;
    }
    return tt_disk_from_src(s, "raw", err, el);
}

void tt_disk_close(tt_disk *d)
{
    if (!d) return;
    tt_close(d->src);
    free(d->parts);
    free(d);
}

int tt_part_read(tt_disk *d, const tt_part *p, uint64_t sec, void *buf, size_t nsec)
{
    if (nsec > p->sectors || sec > p->sectors - nsec) return -1;
    return tt_read(d->src, (p->start + sec) * 512, buf, nsec * 512);
}
int tt_part_write(tt_disk *d, const tt_part *p, uint64_t sec, const void *buf, size_t nsec)
{
    if (nsec > p->sectors || sec > p->sectors - nsec) return -1;
    return tt_write(d->src, (p->start + sec) * 512, buf, nsec * 512);
}

const char *tt_part_kind(const tt_part *p)
{
    if (!strcmp(p->type, "MFS")) return "MFS";
    if (!strcmp(p->type, "Apple_partition_map")) return "apm";
    if (!strncmp(p->type, "Ext", 3) || !strncmp(p->type, "ext", 3)) return "ext";
    if (!strncmp(p->type, "Swap", 4) || !strncmp(p->name, "Linux swap", 10)) return "swap";
    if (!strncmp(p->type, "Image", 5) || !strncmp(p->name, "Bootstrap", 9) || !strncmp(p->name, "Kernel", 6))
        return "boot";
    return "?";
}

#include "tt_apm.h"
static void w16(uint8_t *p, uint32_t v, int le)
{
    if (le) {
        p[0] = v;
        p[1] = v >> 8;
    } else {
        p[0] = v >> 8;
        p[1] = v;
    }
}
static void w32(uint8_t *p, uint32_t v, int le)
{
    w16(le ? p + 2 : p, v >> 16, le);
    w16(le ? p : p + 2, v, le);
}
static void w64(uint8_t *p, uint64_t v, int le)
{
    if (le) {
        w32(p, (uint32_t)v, 1);
        w32(p + 4, (uint32_t)(v >> 32), 1);
    } else {
        w32(p, (uint32_t)(v >> 32), 0);
        w32(p + 4, (uint32_t)v, 0);
    }
}

int tt_apm_build(const tt_part *p, int n, int le, uint8_t *out)
{
    memset(out, 0, (size_t)n * 512);
    for (int i = 0; i < n; i++) {
        uint8_t *e = out + (size_t)i * 512;
        int big = p[i].big || p[i].start > 0xffffffffULL || p[i].sectors > 0xffffffffULL;
        w16(e, big ? 0x504e : 0x504d, le);
        w32(e + 4, (uint32_t)n, le);
        if (big) {
            w64(e + 8, p[i].start, le);
            w64(e + 16, p[i].sectors, le);
            memcpy(e + 24, p[i].name, strnlen(p[i].name, 32));
            memcpy(e + 56, p[i].type, strnlen(p[i].type, 32));
            w64(e + 88, 0, le);
            w64(e + 96, p[i].sectors, le);
            w32(e + 152, 0x33, le);
        } else {
            w32(e + 8, (uint32_t)p[i].start, le);
            w32(e + 12, (uint32_t)p[i].sectors, le);
            memcpy(e + 16, p[i].name, strnlen(p[i].name, 32));
            memcpy(e + 48, p[i].type, strnlen(p[i].type, 32));
            w32(e + 80, 0, le);
            w32(e + 84, (uint32_t)p[i].sectors, le);
            w32(e + 88, 0x33, le);
        }
    }
    return n;
}

/* Append a partition to the Apple partition map in place (or take over a trailing Apple_Free entry). */
int tt_apm_add(tt_disk *d, const char *name, const char *type, uint64_t start, uint64_t sectors, char *err, size_t el)
{
    int n = d->nparts;
    if (n < 1) {
        snprintf(err, el, "no partition map");
        return -1;
    }
    int slot = n; /* 0-based slot to write */
    int total = n + 1;
    const tt_part *last = &d->parts[n - 1];
    if (!strcmp(last->type, "Apple_Free") && last->start <= start && last->start + last->sectors >= start + sectors) {
        slot = n - 1;
        total = n;
    } else if ((uint64_t)total > d->parts[0].sectors) {
        snprintf(err, el, "the partition map has no free slot (%d of %llu used)", n,
                 (unsigned long long)d->parts[0].sectors);
        return -1;
    }
    for (int i = 0; i < n; i++)
        if (i != slot && strcmp(d->parts[i].type, "Apple_partition_map") && d->parts[i].start < start + sectors &&
            start < d->parts[i].start + d->parts[i].sectors) {
            snprintf(err, el, "new partition would overlap partition %d", d->parts[i].num);
            return -1;
        }
    if (start + sectors > 0xffffffffULL) {
        snprintf(err, el, "32-bit partition map entries cannot address that far");
        return -1;
    }
    uint8_t e[512];
    tt_part np;
    memset(&np, 0, sizeof np);
    snprintf(np.name, sizeof np.name, "%s", name);
    snprintf(np.type, sizeof np.type, "%s", type);
    np.start = start;
    np.sectors = sectors;
    tt_apm_build(&np, 1, d->lsb, e);
    w32(e + 4, (uint32_t)total, d->lsb);
    if (tt_write(d->src, (uint64_t)(1 + slot) * 512, e, 512)) {
        snprintf(err, el, "cannot write the partition map");
        return -1;
    }
    for (int i = 0; i < total; i++) {
        if (i == slot) continue;
        if (tt_read(d->src, (uint64_t)(1 + i) * 512, e, 512)) return -1;
        w32(e + 4, (uint32_t)total, d->lsb);
        if (tt_write(d->src, (uint64_t)(1 + i) * 512, e, 512)) {
            snprintf(err, el, "cannot write the partition map");
            return -1;
        }
    }
    return tt_apm_parse(d) ? -1 : slot + 1;
}
