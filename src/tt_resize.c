/* Restore with a different swap or /var size (behavior of the MFS Tools restore -S and -v options). The source is
 * never changed: a read-only view of it is built with the partitions laid out again, and that view is what gets
 * written. Partition numbers stay the same, so the boot parameters and the MFS volume list still apply. Backups taken
 * with MFS Tools leave swap and /var out, holding their places (entries 8 and 9) with empty ones; those are made. */
#include "tt.h"
#include <stdlib.h>
#include <string.h>

#define MAXP 64
#define PAGE 4096

typedef struct {
    uint64_t at, len; /* sectors in the view */
    uint64_t from;    /* sector in the source, unless zero */
    int zero;
} seg;

typedef struct {
    tt_disk *base;
    seg s[2 * MAXP + 2];
    int ns;
    uint8_t map[MAXP][512]; /* patched entries, view sectors 1..nmap */
    int nmap;
    uint8_t swap[PAGE]; /* new swap header */
    uint64_t swap_at;   /* 0: swap keeps its size */
} view;

static void put(uint8_t *p, uint64_t v, int bytes, int le)
{
    for (int i = 0; i < bytes; i++)
        p[le ? i : bytes - 1 - i] = (uint8_t)(v >> (8 * i));
}

static void add(view *v, uint64_t at, uint64_t len, uint64_t from, int zero)
{
    if (len) v->s[v->ns++] = (seg){at, len, from, zero};
}

/* entry n holds a place with nothing in it, as an MFS Tools backup leaves swap (8) and /var (9) */
static int empty_entry(const tt_disk *d, int n)
{
    return d->nparts > 9 && !d->parts[n - 1].sectors && !strcmp(d->parts[n - 1].type, "Apple_Free");
}

static int find_swap(const tt_disk *d)
{
    for (int i = 0; i < d->nparts; i++)
        if (d->parts[i].sectors && !strcmp(tt_part_kind(&d->parts[i]), "swap")) return i;
    return -1;
}

static int find_var(const tt_disk *d)
{
    for (int i = 0; i < d->nparts; i++)
        if (d->parts[i].sectors && (!strcmp(d->parts[i].name, "/var") || !strcmp(d->parts[i].name, "var"))) return i;
    return -1;
}

void tt_disk_default_sizes(const tt_disk *d, uint64_t *swap_mib, uint64_t *var_mib)
{
    if (!*swap_mib && find_swap(d) < 0 && empty_entry(d, 8)) *swap_mib = 128;
    if (!*var_mib && find_var(d) < 0 && empty_entry(d, 9)) *var_mib = 128;
}

static int view_rd(tt_src *s, uint64_t off, void *buf, size_t n)
{
    view *v = s->p;
    uint8_t *out = buf;
    while (n) {
        uint64_t sec = off / 512;
        size_t in = off % 512, take = 512 - in;
        const uint8_t *fixed = NULL;
        if (sec >= 1 && sec <= (uint64_t)v->nmap)
            fixed = v->map[sec - 1];
        else if (v->swap_at && sec >= v->swap_at && sec < v->swap_at + PAGE / 512)
            fixed = v->swap + (sec - v->swap_at) * 512;
        if (fixed) {
            if (take > n) take = n;
            memcpy(out, fixed + in, take);
        } else {
            const seg *g = NULL;
            for (int i = 0; i < v->ns && !g; i++)
                if (sec >= v->s[i].at && sec - v->s[i].at < v->s[i].len) g = &v->s[i];
            if (!g) return -1;
            uint64_t left = (g->at + g->len) * 512 - off;
            take = left < n ? (size_t)left : n;
            /* stop where patched sectors start */
            uint64_t stop[2] = {512, v->swap_at * 512};
            for (int i = 0; i < 2; i++)
                if (off < stop[i] && off + take > stop[i]) take = (size_t)(stop[i] - off);
            if (g->zero)
                memset(out, 0, take);
            else if (tt_read(v->base->src, (g->from + (sec - g->at)) * 512 + in, out, take))
                return -1;
        }
        out += take;
        off += take;
        n -= take;
    }
    return 0;
}

static void view_cl(tt_src *s)
{
    free(s->p); /* the source disk belongs to the caller */
}

/* A Linux swap header for the new size, in the same format and byte order as the old one. Without a readable old one:
 * version 1 on little endian and SQLite units (they do not take version 0), version 0 otherwise. */
static void make_swap(view *v, const tt_part *p, uint64_t sectors, int sqlite)
{
    uint8_t old[PAGE] = {0};
    int le = v->base->lsb, v1;
    if (p->sectors >= PAGE / 512 && !tt_part_read(v->base, p, 0, old, PAGE / 512) &&
        !memcmp(old + PAGE - 10, "SWAPSPACE2", 10)) {
        v1 = 1;
        le = old[1024] == 1;
    } else if (!memcmp(old + PAGE - 10, "SWAP-SPACE", 10))
        v1 = 0;
    else {
        v1 = le || sqlite;
        memset(old, 0, sizeof old);
    }
    uint64_t pages = sectors / (PAGE / 512);
    memset(v->swap, 0, PAGE);
    if (v1) {
        memcpy(v->swap + 1036, old + 1036, 32); /* uuid and label */
        put(v->swap + 1024, 1, 4, le);
        put(v->swap + 1028, pages - 1, 4, le);
        memcpy(v->swap + PAGE - 10, "SWAPSPACE2", 10);
    } else {
        /* one bit per usable page, page 0 being the header itself */
        uint64_t max = (PAGE - 10) / 4 * 32;
        if (pages > max) pages = max;
        uint32_t word = 0;
        for (uint64_t i = 1; i < pages; i++) {
            word |= 1u << (i % 32);
            if (i % 32 == 31 || i + 1 == pages) {
                put(v->swap + i / 32 * 4, word, 4, le);
                word = 0;
            }
        }
        memcpy(v->swap + PAGE - 10, "SWAP-SPACE", 10);
    }
}

tt_disk *tt_disk_resized(tt_disk *d, uint64_t swap_mib, uint64_t var_mib, char *err, size_t el)
{
    if (d->nparts < 2 || d->nparts > MAXP || d->parts[0].sectors < (uint64_t)d->nparts) {
        snprintf(err, el, "unexpected partition map (%d entries)", d->nparts);
        return NULL;
    }
    int order[MAXP], swap = find_swap(d), var = find_var(d), sqlite = 0;
    for (int i = 0; i < d->nparts; i++) {
        const tt_part *p = &d->parts[i];
        if (p->num != i + 1) {
            snprintf(err, el, "unexpected partition numbering");
            return NULL;
        }
        if (strstr(p->name, "SQLite")) sqlite = 1;
        int j = i; /* by start, an empty entry ahead of the partition that shares it */
        for (; j > 0; j--) {
            const tt_part *q = &d->parts[order[j - 1]];
            if (q->start < p->start || (q->start == p->start && (p->sectors || !q->sectors))) break;
            order[j] = order[j - 1];
        }
        order[j] = i;
    }
    int new_swap = swap_mib && swap < 0 && empty_entry(d, 8), new_var = var_mib && var < 0 && empty_entry(d, 9);
    if (new_swap) swap = 7;
    if (new_var) var = 8;
    if ((swap_mib && swap < 0) || (var_mib && var < 0)) {
        snprintf(err, el, "this drive has no %s partition", swap_mib && swap < 0 ? "swap" : "/var");
        return NULL;
    }
    if ((swap_mib && (swap_mib < 8 || swap_mib > 16384)) || (var_mib && (var_mib < 8 || var_mib > 16384))) {
        snprintf(err, el, "swap and /var sizes must be 8 to 16384 MiB");
        return NULL;
    }
    view *v = calloc(1, sizeof *v);
    tt_src *s = calloc(1, sizeof *s);
    if (!v || !s) {
        snprintf(err, el, "out of memory");
        goto fail;
    }
    v->base = d;
    v->nmap = d->nparts;
    for (int i = 0; i < d->nparts; i++)
        if (tt_read(d->src, (uint64_t)(i + 1) * 512, v->map[i], 512)) {
            snprintf(err, el, "cannot read the partition map");
            goto fail;
        }

    int64_t shift = 0; /* how far partitions from here on move */
    uint64_t old_end = 0, new_end = 0;
    for (int k = 0; k < d->nparts; k++) {
        int i = order[k];
        const tt_part *p = &d->parts[i];
        int made = (new_swap && i == swap) || (new_var && i == var);
        if (!p->sectors && !made) continue; /* an empty entry takes no room */
        if (p->start < old_end || p->start + p->sectors > d->sectors) {
            snprintf(err, el, "partition %d overlaps another or runs past the end of the source", p->num);
            goto fail;
        }
        add(v, new_end, p->start - old_end, old_end, 0); /* the gap before it */
        old_end = p->start + p->sectors;
        uint64_t start = p->start + shift, size = p->sectors;
        uint64_t want = i == swap ? swap_mib * 2048 : i == var ? var_mib * 2048 : 0;
        int resized = want && want != size;
        if (resized) {
            /* keep every later partition on the same 8 sector boundary */
            int64_t delta = (int64_t)(want - size);
            delta = (delta + (delta > 0 ? 7 : 0)) / 8 * 8;
            size += delta;
            shift += delta;
        } else if (!strcmp(p->type, "Apple_Free") && shift) {
            /* free space takes up the difference */
            if (shift < 0) {
                size += -shift;
                shift = 0;
            } else if (size > 8) {
                uint64_t cut = (uint64_t)shift < size - 8 ? (uint64_t)shift : (size - 8) / 8 * 8;
                size -= cut;
                shift -= cut;
            }
        }
        if (!p->big && (start > 0xffffffffULL || size > 0xffffffffULL || start + size > 0xffffffffULL)) {
            snprintf(err, el, "partition %d would pass the 2 TiB limit of its map entry", p->num);
            goto fail;
        }
        if (start != p->start || size != p->sectors) {
            uint8_t *e = v->map[i];
            int w = p->big ? 8 : 4;
            put(e + 8, start, w, d->lsb);
            put(e + (p->big ? 16 : 12), size, w, d->lsb);
            put(e + (p->big ? 96 : 84), size, w, d->lsb);
        }
        if (made) { /* name and type, as MFS Tools writes them */
            uint8_t *name = v->map[i] + (p->big ? 24 : 16);
            memset(name, 0, 64);
            strcpy((char *)name, i == swap ? "Linux swap" : "/var");
            strcpy((char *)name + 32, i == swap ? "Swap" : "Ext2");
        }
        if (resized) {
            /* /var is left blank for the TiVo to recreate; swap gets a new header */
            add(v, start, size, 0, 1);
            if (i == swap) {
                make_swap(v, p, size, sqlite);
                v->swap_at = start;
            }
        } else {
            uint64_t keep = size < p->sectors ? size : p->sectors;
            add(v, start, keep, p->start, !strcmp(p->type, "Apple_Free"));
            add(v, start + keep, size - keep, 0, 1);
        }
        new_end = start + size;
    }
    /* the space after the last partition takes up growth before the drive has to be larger */
    uint64_t total = new_end > d->sectors ? new_end : d->sectors;
    uint64_t tail = d->sectors - old_end;
    if (tail > total - new_end) tail = total - new_end;
    add(v, new_end, tail, old_end, 0);
    add(v, new_end + tail, total - new_end - tail, 0, 1);

    s->size = (int64_t)(total * 512);
    s->rd = view_rd;
    s->cl = view_cl;
    s->p = v;
    snprintf(s->desc, sizeof s->desc, "resized view");
    char de[200] = "";
    tt_disk *out = tt_disk_from_src(s, d->fmt, de, sizeof de); /* closes s if it fails */
    if (!out) {
        snprintf(err, el, "the new layout cannot be read back: %s", de);
        return NULL;
    }
    out->swab = d->swab;
    return out;
fail:
    free(v);
    free(s);
    return NULL;
}
