/* Partition table repairs for drives grown by MFS Tools on Series 4 and later units (behavior of mfsaddfix, apmfix and
 * 8TBprep). The TiVo reformats or divorces a drive whose added partitions sit past entry 14, so these fold them back.
 * Only the partition map and the volume header change; no partition data is moved. The whole result is built and
 * checked in memory before the first sector is written. */
#include "tt.h"
#include <stdlib.h>
#include <string.h>

#define MAXP 64

static uint32_t g32(const uint8_t *p, int le)
{
    return le ? (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24
              : (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static void s32(uint8_t *p, uint32_t v, int le)
{
    for (int i = 0; i < 4; i++)
        p[le ? i : 3 - i] = (uint8_t)(v >> (8 * i));
}
static void s64(uint8_t *p, uint64_t v, int le)
{
    s32(p + (le ? 0 : 4), (uint32_t)v, le);
    s32(p + (le ? 4 : 0), (uint32_t)(v >> 32), le);
}

/* working copy of the map: e[i] is partition i+1 */
typedef struct {
    uint8_t e[MAXP][512];
    tt_part p[MAXP];
    int n, le;
} apmw;

static int is_type(const tt_part *p, const char *t)
{
    return !strncmp(p->type, t, strlen(t));
}

/* 32-bit entry to TiVo's 64-bit layout */
static void widen(apmw *m, int i)
{
    if (m->p[i].big) return;
    uint8_t in[512], *o = m->e[i];
    int le = m->le;
    memcpy(in, o, 512);
    memset(o, 0, 512);
    memcpy(o, in, 8);
    o[le ? 0 : 1] = 'N';
    s64(o + 8, g32(in + 8, le), le);
    s64(o + 16, g32(in + 12, le), le);
    memcpy(o + 24, in + 16, 64);
    s64(o + 88, g32(in + 80, le), le);
    s64(o + 96, g32(in + 84, le), le);
    memcpy(o + 156, in + 88, 512 - 156);
    m->p[i].big = 1;
}

/* entry i takes over sectors more sectors and a new name */
static void resize(apmw *m, int i, uint64_t sectors, const char *name)
{
    m->p[i].sectors = sectors;
    s64(m->e[i] + 16, sectors, m->le);
    s64(m->e[i] + 96, sectors, m->le);
    memset(m->e[i] + 24, 0, 32);
    memcpy(m->e[i] + 24, name, strlen(name));
}

/* partitions a and a+1 (0-based) must be adjacent MFS partitions that fit 32 bits together */
static int can_merge(const apmw *m, int a, char *msg, size_t n)
{
    const tt_part *x = &m->p[a], *y = &m->p[a + 1];
    if (!is_type(x, "MFS") || !is_type(y, "MFS")) {
        snprintf(msg, n, "partitions %d and %d are not both MFS", a + 1, a + 2);
        return 0;
    }
    if (x->start + x->sectors != y->start) {
        snprintf(msg, n, "partitions %d and %d are not contiguous on the drive", a + 1, a + 2);
        return 0;
    }
    if (x->sectors + y->sectors > 0xffffffffULL) {
        snprintf(msg, n, "partitions %d and %d together pass 2 TiB; shrink the media partition first", a + 1, a + 2);
        return 0;
    }
    return 1;
}

int tt_apm_repair(tt_disk *d, int op, int drop, int apply, const char *save, char *msg, size_t n)
{
    int rc = -1;
    apmw *m = calloc(1, sizeof *m);
    if (!m) {
        snprintf(msg, n, "out of memory");
        return -1;
    }
    m->le = d->lsb;
    uint8_t b0[512], hdr[512], was[512];
    if (tt_read(d->src, 0, b0, 512)) {
        snprintf(msg, n, "cannot read the boot block");
        goto out;
    }
    /* mfsaddfix is for little endian units (Series 5+), the other two for big endian ones (Series 4) */
    if (op == TT_FIX_MFSADD ? !(d->lsb && b0[0] == 0x92 && b0[1] == 0x14)
                            : !(!d->lsb && b0[0] == 0x14 && b0[1] == 0x92)) {
        snprintf(msg, n, "not a Series %s TiVo drive", op == TT_FIX_MFSADD ? "5 or later" : "4");
        goto out;
    }
    if (d->nparts < 14 || d->nparts > MAXP || d->parts[0].sectors < (uint64_t)d->nparts) {
        snprintf(msg, n, "unexpected partition map (%d entries)", d->nparts);
        goto out;
    }
    m->n = d->nparts;
    for (int i = 0; i < m->n; i++) {
        m->p[i] = d->parts[i];
        if (tt_read(d->src, 512 + (uint64_t)i * 512, m->e[i], 512)) {
            snprintf(msg, n, "cannot read the partition map");
            goto out;
        }
    }
    int orig = m->n;
    if (op != TT_FIX_MFSADD && !is_type(&m->p[13], "SQLite") && strncmp(m->p[13].name, "SQLite", 6)) {
        snprintf(msg, n, "partition 14 is not SQLite, so this is not a Series 4 layout");
        goto out;
    }
    int floor = op == TT_FIX_8TB ? 15 : op == TT_FIX_APM ? 16 : 13;
    while (m->n > floor && is_type(&m->p[m->n - 1], "Apple_Free"))
        m->n--;

    int want = op == TT_FIX_8TB ? 15 : 16;
    if (m->n != want) {
        snprintf(msg, n, "need exactly %d partitions, this drive has %d; nothing to fix this way", want, m->n);
        rc = 1;
        goto out;
    }
    for (int i = 1; i < m->n; i++)
        widen(m, i);

    const char *from, *to = "";
    char tobuf[48];
    if (op == TT_FIX_APM) {
        if (!can_merge(m, 14, msg, n)) goto out;
        int has4 = !strncmp(m->p[11].name, "MFS application/media", 21);
        resize(m, 14, m->p[14].sectors + m->p[15].sectors,
               has4 ? "MFS application/media region 4" : "MFS application/media region 3");
        m->n = 15;
        from = " /dev/sda16";
        snprintf(msg, n, "partitions 15 and 16 merged into 15");
    } else if (op == TT_FIX_8TB) {
        if (!can_merge(m, 11, msg, n)) goto out;
        if (!is_type(&m->p[14], "MFS")) {
            snprintf(msg, n, "partition 15 is not MFS");
            goto out;
        }
        resize(m, 11, m->p[11].sectors + m->p[12].sectors, "MFS application/media region 2");
        memcpy(m->e[12], m->e[14], 512);
        m->p[12] = m->p[14];
        m->n = 14;
        from = " /dev/sda15";
        snprintf(msg, n, "partitions 12 and 13 merged into 12, partition 15 moved to 13");
    } else {
        if (!is_type(&m->p[14], "MFS") || !is_type(&m->p[15], "MFS")) {
            snprintf(msg, n, "partitions 15 and 16 are not both MFS");
            goto out;
        }
        char why[128];
        int merge = can_merge(m, 14, why, sizeof why), need = merge ? 1 : 2, slot = -1;
        /* free slots are the tiny placeholder partitions among entries 2..7 */
        for (int i = 1, run = 0; i < 7 && slot < 0; i++) {
            run = m->p[i].sectors <= 8 ? run + 1 : 0;
            if (run == need) slot = i - need + 1;
        }
        from = " /dev/sda15 /dev/sda16";
        if (slot < 0) {
            if (!drop) {
                snprintf(msg, n,
                         "no free placeholder partition to move 15 and 16 into. --drop-added removes them from the map "
                         "so the TiVo divorces them; anything stored only there is lost");
                goto out;
            }
            from = NULL;
            snprintf(msg, n, "partitions 15 and 16 removed from the map");
        } else if (merge) {
            resize(m, 14, m->p[14].sectors + m->p[15].sectors, "MFS application/media region");
            memcpy(m->e[slot], m->e[14], 512);
            snprintf(tobuf, sizeof tobuf, " /dev/sda%d", slot + 1);
            to = tobuf;
            snprintf(msg, n, "partitions 15 and 16 merged and moved to %d", slot + 1);
        } else {
            memcpy(m->e[slot], m->e[14], 512);
            memcpy(m->e[slot + 1], m->e[15], 512);
            snprintf(tobuf, sizeof tobuf, " /dev/sda%d /dev/sda%d", slot + 1, slot + 2);
            to = tobuf;
            snprintf(msg, n, "partitions 15 and 16 moved to %d and %d", slot + 1, slot + 2);
        }
        m->n = 14;
    }
    for (int i = 0; i < m->n; i++)
        s32(m->e[i] + 4, (uint32_t)m->n, m->le);

    /* partition 10 starts with the volume header and ends with its copy */
    const tt_part *app = &d->parts[9];
    if (from) {
        char why[160];
        if (!app->sectors || tt_part_read(d, app, 0, hdr, 1)) {
            snprintf(msg, n, "cannot read the volume header in partition 10");
            goto out;
        }
        memcpy(was, hdr, 512);
        if (tt_mfs_header_devlist(hdr, m->le, from, to, why, sizeof why)) {
            snprintf(msg, n, "%s", why);
            goto out;
        }
    }
    rc = 0;
    if (!apply) goto out;

    /* backup: sector 0, the whole map, then the old volume header */
    int mapn = orig < 63 ? 63 : orig;
    FILE *f = fopen(save, "rb");
    if (f) {
        fclose(f);
        snprintf(msg, n, "%s already exists; move it or name another with --save", save);
        rc = -1;
        goto out;
    }
    f = fopen(save, "wb");
    int ok = f != NULL;
    for (int i = 0; ok && i <= mapn; i++) {
        uint8_t s[512];
        ok = !tt_read(d->src, (uint64_t)i * 512, s, 512) && fwrite(s, 1, 512, f) == 512;
    }
    if (ok && from) ok = fwrite(was, 1, 512, f) == 512;
    if (f && fclose(f)) ok = 0;
    if (!ok) {
        snprintf(msg, n, "cannot write the backup %s; nothing changed", save);
        rc = -1;
        goto out;
    }
    if (from && (tt_part_write(d, app, 0, hdr, 1) || tt_part_write(d, app, app->sectors - 1, hdr, 1))) rc = -1;
    uint8_t zero[512] = {0};
    for (int i = 0; !rc && i < orig; i++)
        if (tt_write(d->src, 512 + (uint64_t)i * 512, i < m->n ? m->e[i] : zero, 512)) rc = -1;
    if (rc)
        snprintf(msg, n, "writing failed; the old sectors are in %s", save);
    else if (tt_apm_parse(d)) {
        snprintf(msg, n, "the new partition map does not parse; restore %s", save);
        rc = -1;
    }
out:
    free(m);
    return rc;
}
