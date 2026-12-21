/*
 * .TiVo (MAK-encrypted TiVoToGo download) to MPEG decryption.
 *
 * A C port of the algorithm in tivodecode-ng (Jeremy Drake, wmcbrine and others, building on the earlier tivodecode,
 * and on Qualcomm's Turing stream cipher by Greg Rose). The Turing S-box tables come from tivodecode-ng. See
 * CREDITS.md. Verified only against its own round trip, not against a real TiVoToGo download: report any file that does
 * not play.
 */
#include "tt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tt_turing_boxes.h"

/* ------------------------------------------------------------ SHA-1 / MD5 */
typedef struct {
    uint32_t h[5];
    uint64_t n;
    uint8_t b[64];
    unsigned used;
} sha1_t;
#define ROL(x, n) (((x) << ((n) & 31)) | ((x) >> ((-(unsigned)(n)) & 31)))
static void sha1_blk(sha1_t *c, const uint8_t *p)
{
    uint32_t w[80], a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4], t;
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++)
        w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & cc) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ cc ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & cc) | (b & d) | (cc & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ cc ^ d;
            k = 0xCA62C1D6;
        }
        t = ROL(a, 5) + f + e + k + w[i];
        e = d;
        d = cc;
        cc = ROL(b, 30);
        b = a;
        a = t;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
    c->h[4] += e;
}
static void sha1_init(sha1_t *c)
{
    static const uint32_t i[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    memcpy(c->h, i, sizeof i);
    c->n = 0;
    c->used = 0;
}
static void sha1_upd(sha1_t *c, const uint8_t *p, size_t n)
{
    c->n += n;
    while (n) {
        size_t k = 64 - c->used;
        if (k > n) k = n;
        memcpy(c->b + c->used, p, k);
        c->used += (unsigned)k;
        p += k;
        n -= k;
        if (c->used == 64) {
            sha1_blk(c, c->b);
            c->used = 0;
        }
    }
}
static void sha1_fin(sha1_t *c, uint8_t out[20])
{
    uint64_t bits = c->n * 8;
    uint8_t pad = 0x80, z = 0, l[8];
    sha1_upd(c, &pad, 1);
    while (c->used != 56)
        sha1_upd(c, &z, 1);
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_upd(c, l, 8);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
}

static void md5_buf(const uint8_t *msg, size_t len, uint8_t out[16])
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int R[64] = {7,  12, 17, 22, 7,  12, 17, 22, 7,  12, 17, 22, 7,  12, 17, 22, 5,  9,  14, 20, 5,  9,
                              14, 20, 5,  9,  14, 20, 5,  9,  14, 20, 4,  11, 16, 23, 4,  11, 16, 23, 4,  11, 16, 23,
                              4,  11, 16, 23, 6,  10, 15, 21, 6,  10, 15, 21, 6,  10, 15, 21, 6,  10, 15, 21};
    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    size_t total = ((len + 8) / 64 + 1) * 64;
    uint8_t *m = calloc(1, total);
    memcpy(m, msg, len);
    m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++)
        m[total - 8 + (size_t)i] = (uint8_t)(bits >> (8 * i));
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[16], a = a0, b = b0, c = c0, d = d0;
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[off + 4 * (size_t)i] | (uint32_t)m[off + 4 * (size_t)i + 1] << 8 |
                   (uint32_t)m[off + 4 * (size_t)i + 2] << 16 | (uint32_t)m[off + 4 * (size_t)i + 3] << 24;
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) & 15;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) & 15;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) & 15;
            }
            f = f + a + K[i] + w[g];
            a = d;
            d = c;
            c = b;
            b = b + ROL(f, R[i]);
        }
        a0 += a;
        b0 += b;
        c0 += c;
        d0 += d;
    }
    free(m);
    uint32_t v[4] = {a0, b0, c0, d0};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            out[4 * i + j] = (uint8_t)(v[i] >> (8 * j));
}

/* ------------------------------------------------------------------ Turing */
typedef struct {
    int keylen;
    uint32_t K[8], R[17], Sb[4][256];
} turing_t;

#define BYTEOF(x, i) (((x) >> (24 - 8 * (i))) & 0xFF)
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void put32(uint32_t w, uint8_t *b)
{
    b[0] = (uint8_t)(w >> 24);
    b[1] = (uint8_t)(w >> 16);
    b[2] = (uint8_t)(w >> 8);
    b[3] = (uint8_t)w;
}

static uint32_t fixedS(uint32_t w)
{
    uint32_t b;
    b = Sbox[w >> 24];
    w = ((w ^ Qbox[b]) & 0x00FFFFFF) | (b << 24);
    b = Sbox[(w >> 16) & 0xFF];
    w = ((w ^ ROL(Qbox[b], 8)) & 0xFF00FFFF) | (b << 16);
    b = Sbox[(w >> 8) & 0xFF];
    w = ((w ^ ROL(Qbox[b], 16)) & 0xFFFF00FF) | (b << 8);
    b = Sbox[w & 0xFF];
    w = ((w ^ ROL(Qbox[b], 24)) & 0xFFFFFF00) | b;
    return w;
}
static void PHT(uint32_t *A, uint32_t *B, uint32_t *C, uint32_t *D, uint32_t *E)
{
    *E += *A + *B + *C + *D;
    *A += *E;
    *B += *E;
    *C += *E;
    *D += *E;
}
static void mixwords(uint32_t *w, int n)
{
    uint32_t sum = 0;
    n--;
    for (int i = 0; i < n; i++)
        sum += w[i];
    w[n] += sum;
    sum = w[n];
    for (int i = 0; i < n; i++)
        w[i] += sum;
}
static void tu_key(turing_t *t, const uint8_t *key, int len)
{
    t->keylen = 0;
    for (int i = 0; i < len; i += 4)
        t->K[t->keylen++] = fixedS(get32(&key[i]));
    mixwords(t->K, t->keylen);
    for (int l = 0; l < 4; l++) {
        int sh1 = l << 3, sh2 = 24 - sh1;
        uint32_t mask = (0xffu << sh2) ^ 0xffffffffu;
        for (int j = 0; j < 256; j++) {
            uint32_t w = 0;
            int k = j;
            for (int i = 0; i < t->keylen; i++) {
                k = Sbox[BYTEOF(t->K[i], l) ^ k];
                w ^= ROL(Qbox[k], i + sh1);
            }
            t->Sb[l][j] = (w & mask) | ((uint32_t)k << sh2);
        }
    }
}
static uint32_t tu_S(turing_t *t, uint32_t w, int b)
{
    return t->Sb[0][BYTEOF(w, (0 + b) & 3)] ^ t->Sb[1][BYTEOF(w, (1 + b) & 3)] ^ t->Sb[2][BYTEOF(w, (2 + b) & 3)] ^
           t->Sb[3][BYTEOF(w, (3 + b) & 3)];
}
static void tu_iv(turing_t *t, const uint8_t *iv, int len)
{
    int i = 0, j;
    for (j = 0; j < len; j += 4)
        t->R[i++] = fixedS(get32(&iv[j]));
    for (j = 0; j < t->keylen; j++)
        t->R[i++] = t->K[j];
    t->R[i++] = ((uint32_t)t->keylen << 4) | (uint32_t)(len >> 2) | 0x01020300u;
    for (j = 0; i < 17; i++, j++)
        t->R[i] = tu_S(t, t->R[j] + t->R[i - 1], 0);
    mixwords(t->R, 17);
}
static void tu_step(turing_t *t, int z)
{
    t->R[z % 17] = t->R[(z + 15) % 17] ^ t->R[(z + 4) % 17] ^ (t->R[z % 17] << 8) ^ Multab[t->R[z % 17] >> 24];
}
static void tu_round(turing_t *t, int z, uint8_t *buf)
{
    uint32_t A, B, C, D, E;
    tu_step(t, z);
    A = t->R[z % 17];
    B = t->R[(z + 14) % 17];
    C = t->R[(z + 7) % 17];
    D = t->R[(z + 2) % 17];
    E = t->R[(z + 1) % 17];
    PHT(&A, &B, &C, &D, &E);
    A = tu_S(t, A, 0);
    B = tu_S(t, B, 1);
    C = tu_S(t, C, 2);
    D = tu_S(t, D, 3);
    E = tu_S(t, E, 0);
    PHT(&A, &B, &C, &D, &E);
    tu_step(t, z + 1);
    tu_step(t, z + 2);
    tu_step(t, z + 3);
    A += t->R[(z + 1) % 17];
    B += t->R[(z + 16) % 17];
    C += t->R[(z + 12) % 17];
    D += t->R[(z + 5) % 17];
    E += t->R[(z + 4) % 17];
    put32(A, buf);
    put32(B, buf + 4);
    put32(C, buf + 8);
    put32(D, buf + 12);
    put32(E, buf + 16);
    tu_step(t, z + 4);
}
static int tu_gen(turing_t *t, uint8_t *buf)
{
    for (int i = 0; i < 81; i += 5)
        tu_round(t, i, buf + (i << 2));
    return 17 * 20;
}

/* Per-stream keystream state, plus the shared key material (the TuringState of tivodecode-ng). */
#define MAXSTREAM 340
typedef struct tstream {
    uint8_t data[MAXSTREAM + 8];
    unsigned pos, len, block_id;
    uint8_t stream_id;
    int valid;
    turing_t t;
    struct tstream *next;
} tstream;
typedef struct {
    uint8_t key[20];
    tstream *active;
} tstate;

static void ts_decrypt(tstream *s, uint8_t *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s->pos >= s->len) {
            s->len = (unsigned)tu_gen(&s->t, s->data);
            s->pos = 0;
        }
        buf[i] ^= s->data[s->pos++];
    }
}
static void ts_skip(tstream *s, size_t n)
{
    if (s->pos + n < s->len) {
        s->pos += (unsigned)n;
        return;
    }
    do {
        n -= s->len - s->pos;
        s->len = (unsigned)tu_gen(&s->t, s->data);
        s->pos = 0;
    } while (n >= s->len);
    s->pos = (unsigned)n;
}
static void st_setup_key(tstate *st, const uint8_t *buf, size_t n, const uint8_t *mak, size_t maklen)
{
    sha1_t c;
    sha1_init(&c);
    sha1_upd(&c, mak, maklen);
    sha1_upd(&c, buf, n);
    sha1_fin(&c, st->key);
}
static void st_setup_meta_key(tstate *st, const uint8_t *buf, size_t n, const char *mak)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[256], mk[33];
    uint8_t d[16];
    snprintf(tmp, sizeof tmp, "tivo:TiVo DVR:%s", mak);
    md5_buf((const uint8_t *)tmp, strlen(tmp), d);
    for (int i = 0; i < 16; i++) {
        mk[2 * i] = hex[d[i] >> 4];
        mk[2 * i + 1] = hex[d[i] & 15];
    }
    mk[32] = 0;
    st_setup_key(st, buf, n, (const uint8_t *)mk, 32);
}
static void st_prepare_helper(tstate *st, uint8_t stream_id, int block_id)
{
    sha1_t c;
    uint8_t turkey[20], turiv[20];
    tstream *a = st->active;
    a->stream_id = stream_id;
    a->block_id = (unsigned)block_id;
    a->valid = 1;
    st->key[16] = stream_id;
    st->key[17] = (uint8_t)((block_id & 0xFF0000) >> 16);
    st->key[18] = (uint8_t)((block_id & 0x00FF00) >> 8);
    st->key[19] = (uint8_t)(block_id & 0x0000FF);
    sha1_init(&c);
    sha1_upd(&c, st->key, 17);
    sha1_fin(&c, turkey);
    sha1_init(&c);
    sha1_upd(&c, st->key, 20);
    sha1_fin(&c, turiv);
    a->pos = 0;
    tu_key(&a->t, turkey, 20);
    tu_iv(&a->t, turiv, 20);
    a->len = 0;
}
static void st_prepare(tstate *st, uint8_t stream_id, int block_id)
{
    if (st->active) {
        if (st->active->stream_id != stream_id) {
            tstream *start = st->active;
            do
                st->active = st->active->next;
            while (st->active->stream_id != stream_id && st->active != start);
            if (st->active->stream_id != stream_id) {
                tstream *n = calloc(1, sizeof *n);
                n->next = start->next;
                start->next = n;
                st->active = n;
                st_prepare_helper(st, stream_id, block_id);
            }
        }
        if (st->active->block_id != (unsigned)block_id) st_prepare_helper(st, stream_id, block_id);
    } else {
        st->active = calloc(1, sizeof *st->active);
        st->active->next = st->active;
        st_prepare_helper(st, stream_id, block_id);
    }
}
static void st_free(tstate *st)
{
    if (!st->active) return;
    tstream *s = st->active->next;
    while (s != st->active) {
        tstream *n = s->next;
        free(s);
        s = n;
    }
    free(st->active);
    st->active = NULL;
}

/* The 16-byte private header that carries the block number and four bytes of keystream check data. */
static int do_header(const uint8_t *a, int *block_no, int *crypted)
{
    *block_no = ((a[1] & 0x3f) << 0x12) | ((a[2] & 0xff) << 0xa) | ((a[3] & 0xc0) << 0x2) | ((a[3] & 0x1f) << 0x3) |
                ((a[4] & 0xe0) >> 0x5);
    *crypted = (int)(((uint32_t)(a[0xb] & 0x03) << 0x1e) | ((uint32_t)(a[0xc] & 0xff) << 0x16) |
                     ((uint32_t)(a[0xd] & 0xfc) << 0xe) | ((uint32_t)(a[0xd] & 0x01) << 0xf) |
                     ((uint32_t)(a[0xe] & 0xff) << 0x7) | ((uint32_t)(a[0xf] & 0xfe) >> 0x1));
    return (a[0] & 0x80) && (a[1] & 0x40) && (a[3] & 0x20) && (a[4] & 0x10) && (a[0xd] & 0x2) && (a[0xf] & 0x1);
}

/* -------------------------------------------------------- program stream */
typedef struct {
    int fd_unused;
    FILE *in, *out;
    tstate *st;
    int verified;
    int err;
} dec_t;

static int rd(dec_t *d, uint8_t *b, size_t n)
{
    return (int)fread(b, 1, n, d->in) == (int)n ? 1 : 0;
}

static void ps_frame_start(dec_t *d, const uint8_t *bytes, uint8_t code)
{
    int off = 6, ext = 5, again;
    do {
        again = 0;
        if (bytes[ext] & 0x20) off += 4;
        if (bytes[ext] & 0x80) {
            int block_no, crypted;
            do_header(&bytes[off], &block_no, &crypted);
            st_prepare(d->st, code, block_no);
            ts_decrypt(d->st->active, (uint8_t *)&crypted, 4);
        }
        if (bytes[ext] & 0x10) off += 2;
        if (bytes[ext] & 0x01) {
            ext = off;
            off++;
            again = 1;
        }
    } while (again);
}

enum { P_SPECIAL, P_SIMPLE, P_COMPLEX };
static int pes_kind(uint8_t c)
{
    if (c <= 0xB9 || c == 0xBA) return P_SPECIAL;
    if (c == 0xBB || c == 0xBC) return P_SIMPLE;
    if (c == 0xBD) return P_COMPLEX;
    if (c == 0xBE || c == 0xBF) return P_SIMPLE;
    if (c >= 0xC0 && c <= 0xEF) return P_COMPLEX;
    if (c >= 0xF0 && c <= 0xF2) return P_SIMPLE;
    if (c >= 0xF3 && c <= 0xF7) return P_COMPLEX;
    if (c == 0xF8) return P_SIMPLE;
    if (c == 0xF9) return P_COMPLEX;
    return P_SIMPLE;
}

/* returns 1 handled, 0 not a packet (emit the code byte), -1 error, -2 bad MAK, -3 end of file */
static int ps_process_frame(dec_t *d, uint8_t code)
{
    static uint8_t pb[65538 + 64];
    uint8_t bytes[40];
    int ahead = 0, scramble = 0, header_len = 0, length;
    int kind = pes_kind(code);
    if (kind == P_SPECIAL) return 0;
    if (kind == P_COMPLEX) {
        if (!rd(d, bytes, 5)) return -3;
        ahead = 5;
        scramble = bytes[2] & 0x30;
        header_len = 5 + bytes[4];
        if (scramble == 0x30 && (bytes[3] & 1)) {
            if (header_len > 32) return -1;
            if (!rd(d, bytes + ahead, (size_t)(header_len - ahead))) return -3;
            ahead = header_len;
            ps_frame_start(d, bytes, code);
        }
    } else {
        if (!rd(d, bytes, 2)) return -3;
        ahead = 2;
    }
    length = bytes[1] | (bytes[0] << 8);
    memcpy(pb, bytes, (size_t)ahead);
    if (length + 2 - ahead < 0) return -1;
    if (!rd(d, pb + ahead, (size_t)(length + 2 - ahead))) return -3;
    uint8_t *ptr = pb;
    size_t size;
    if (header_len) {
        ptr += header_len;
        size = (size_t)(length - header_len + 2);
    } else {
        ptr += 2;
        size = (size_t)length;
    }
    if (scramble == 0x30) {
        if (!d->st->active) return -1;
        ts_decrypt(d->st->active, ptr, size);
        pb[2] &= (uint8_t)~0x30;
        if (!d->verified && code == 0xE0) {
            int slices = 0;
            for (size_t o = 0; o + 4 < size; o++)
                if (ptr[o] == 0 && ptr[o + 1] == 0 && ptr[o + 2] == 1 && ptr[o + 3] >= 1 && ptr[o + 3] <= 0xAF &&
                    ++slices > 8) {
                    d->verified = 1;
                    break;
                }
            if (!d->verified) return -2;
        }
    } else if (code == 0xBC)
        pb[2] &= (uint8_t)~0x20;
    fputc(code, d->out);
    if (fwrite(pb, 1, (size_t)length + 2, d->out) != (size_t)length + 2) return -1;
    return 1;
}

static int decode_ps(dec_t *d)
{
    uint32_t marker = 0xFFFFFFFF;
    int first = 1, c;
    uint8_t byte = 0;
    for (;;) {
        if ((marker & 0xFFFFFF00) == 0x100) {
            int r = ps_process_frame(d, byte);
            if (r == 1)
                marker = 0xFFFFFFFF;
            else if (r == 0)
                fputc(byte, d->out);
            else if (r == -3)
                return 0;
            else
                return r;
        } else if (!first)
            fputc(byte, d->out);
        marker <<= 8;
        c = getc(d->in);
        if (c == EOF) break;
        byte = (uint8_t)c;
        marker |= byte;
        first = 0;
    }
    return 0;
}

/* -------------------------------------------------------- transport stream */
typedef struct {
    uint32_t bit;
    uint32_t hdr;
    int eof;
    const uint8_t *b;
    uint32_t len;
} mp_t;

static uint32_t mp_peek(mp_t *m, int n)
{
    if (m->bit + (uint32_t)n > m->len * 8) {
        m->eof = 1;
        return 0xFFFFFFFFu;
    }
    uint64_t v = 0;
    for (int i = 0; i < n; i++) {
        uint32_t p = m->bit + (uint32_t)i;
        v = (v << 1) | ((m->b[p >> 3] >> (7 - (p & 7))) & 1);
    }
    return (uint32_t)v;
}
static void mp_adv(mp_t *m, uint32_t n)
{
    m->bit += n;
    m->hdr += n;
    if (m->bit >= m->len * 8) m->eof = 1;
}
static void mp_next_start(mp_t *m)
{
    while (m->bit & 7)
        mp_adv(m, 1);
    while (!m->eof) {
        uint32_t v = mp_peek(m, 24);
        if (v == 1)
            break;
        else if (v == 0)
            mp_adv(m, 8);
        else
            break;
    }
}
static void mp_pes_ext(mp_t *m)
{
    int pdata = 0, pack = 0, seqc = 0, pstd = 0, flag2 = 0, extflag, ptsdts, escr, esr, addcopy, crc;
    uint32_t extlen = 0;
    mp_adv(m, 8);
    ptsdts = (int)mp_peek(m, 2);
    mp_adv(m, 2);
    escr = (int)mp_peek(m, 1);
    mp_adv(m, 1);
    esr = (int)mp_peek(m, 1);
    mp_adv(m, 1);
    mp_adv(m, 1);
    addcopy = (int)mp_peek(m, 1);
    mp_adv(m, 1);
    crc = (int)mp_peek(m, 1);
    mp_adv(m, 1);
    extflag = (int)mp_peek(m, 1);
    mp_adv(m, 1);
    mp_adv(m, 8);
    if (ptsdts == 2)
        mp_adv(m, 40);
    else if (ptsdts == 3)
        mp_adv(m, 80);
    if (escr) mp_adv(m, 48);
    if (esr) mp_adv(m, 24);
    if (addcopy) mp_adv(m, 8);
    if (crc) mp_adv(m, 16);
    if (extflag) {
        pdata = (int)mp_peek(m, 1);
        mp_adv(m, 1);
        pack = (int)mp_peek(m, 1);
        mp_adv(m, 1);
        seqc = (int)mp_peek(m, 1);
        mp_adv(m, 1);
        pstd = (int)mp_peek(m, 1);
        mp_adv(m, 1);
        mp_adv(m, 3);
        flag2 = (int)mp_peek(m, 1);
        mp_adv(m, 1);
    }
    if (pdata) mp_adv(m, 128);
    if (pack) mp_adv(m, 8);
    if (seqc) mp_adv(m, 16);
    if (pstd) mp_adv(m, 16);
    if (flag2) {
        mp_adv(m, 1);
        extlen = mp_peek(m, 7);
        mp_adv(m, 7);
        mp_adv(m, 8);
    }
    if (extlen) mp_adv(m, 8 * extlen);
    while (!m->eof && mp_peek(m, 8) == 0xFF)
        mp_adv(m, 8);
}

/* Returns the number of header bits (summed over consecutive headers), as getPesHdrLength() does. */
static uint32_t mp_header_bits(const uint8_t *buf, uint32_t len)
{
    mp_t m = {0, 0, 0, buf, len};
    uint32_t total = 0;
    int done = 0;
    while (!done && !m.eof && len > m.bit / 8) {
        if (mp_peek(&m, 24) != 1) break;
        uint32_t sc = 0x100 | (mp_peek(&m, 32) & 0xFF);
        m.hdr = 0;
        switch (sc) {
        case 0x1B5: {
            mp_adv(&m, 32);
            uint32_t t = mp_peek(&m, 4);
            if (t == 1) {
                mp_adv(&m, 12);
                mp_adv(&m, 1);
                mp_adv(&m, 1);
                mp_adv(&m, 35);
                mp_next_start(&m);
            } else if (t == 2) {
                mp_adv(&m, 7);
                uint32_t cd = mp_peek(&m, 1);
                mp_adv(&m, 1);
                if (cd == 1) mp_adv(&m, 24);
                mp_adv(&m, 30);
                mp_next_start(&m);
            } else if (t == 8) {
                mp_adv(&m, 22);
                mp_adv(&m, 2);
                mp_adv(&m, 1);
                mp_adv(&m, 1);
                mp_adv(&m, 5);
                mp_adv(&m, 1);
                mp_adv(&m, 2);
                uint32_t cdf = mp_peek(&m, 1);
                mp_adv(&m, 1);
                if (cdf == 1) mp_adv(&m, 20);
                mp_next_start(&m);
            }
            break;
        }
        case 0x1B8:
            mp_adv(&m, 59);
            mp_next_start(&m);
            break;
        case 0x1B2:
            mp_adv(&m, 32);
            while (!m.eof && mp_peek(&m, 24) != 1)
                mp_adv(&m, 8);
            mp_next_start(&m);
            break;
        case 0x100: {
            mp_adv(&m, 42);
            uint32_t pt = mp_peek(&m, 3);
            mp_adv(&m, 3);
            mp_adv(&m, 16);
            if (pt == 2 || pt == 3) mp_adv(&m, 4);
            if (pt == 3) mp_adv(&m, 4);
            while (!m.eof && mp_peek(&m, 1) == 1)
                mp_adv(&m, 9);
            break;
        }
        case 0x1B3: {
            mp_adv(&m, 44);
            mp_adv(&m, 12);
            mp_adv(&m, 38);
            uint32_t li = mp_peek(&m, 1);
            mp_adv(&m, 1);
            if (li == 1) mp_adv(&m, 8 * 64);
            uint32_t ln = mp_peek(&m, 1);
            mp_adv(&m, 1);
            if (ln == 1) mp_adv(&m, 8 * 64);
            mp_next_start(&m);
            break;
        }
        case 0x1B7:
            mp_adv(&m, 32);
            break;
        case 0x1F9:
            mp_adv(&m, 32);
            break;
        default:
            if (sc >= 0x101 && sc <= 0x1AF)
                done = 1;
            else if (sc == 0x1BD || (sc >= 0x1C0 && sc <= 0x1EF)) {
                mp_adv(&m, 24);
                uint32_t sid = mp_peek(&m, 8);
                mp_adv(&m, 8);
                int ext = sid == 0xBD || (sid >= 0xC0 && sid <= 0xEF);
                mp_adv(&m, 16);
                if (ext) mp_pes_ext(&m);
                mp_next_start(&m);
            } else
                return total;
        }
        if (m.hdr) total += m.hdr;
    }
    return total;
}

typedef struct {
    uint8_t b[188];
    uint32_t off;
    int pusi;
} tpkt;
typedef struct {
    int kind; /* 0 unknown, 1 pes, 2 tivo private, 3 pat/pmt passthrough */
    uint8_t stream_id, key[16];
    tpkt *q;
    int nq, cap;
} tpid;

static int ts_pkt_parse(tpkt *p)
{
    if (p->b[0] != 0x47) return -1;
    p->pusi = (p->b[1] & 0x40) != 0;
    int adapt = (p->b[3] & 0x20) != 0, payload = (p->b[3] & 0x10) != 0;
    p->off = 4;
    if (adapt) p->off += 1u + p->b[4];
    if (!payload || p->off > 188) p->off = 188;
    return 0;
}
static int ts_pid(const tpkt *p)
{
    return ((p->b[1] & 0x1F) << 8) | p->b[2];
}

static int ts_flush(dec_t *d, tpid *pi, uint32_t hdr_bytes)
{
    uint32_t pos = 0;
    for (int i = 0; i < pi->nq; i++) {
        tpkt *p = &pi->q[i];
        uint32_t plen = 188 - p->off, skip = hdr_bytes > pos ? hdr_bytes - pos : 0;
        if (skip > plen) skip = plen;
        if (p->b[3] & 0xC0) {
            p->b[3] &= (uint8_t)~0xC0;
            if (skip < plen) {
                int blk, cr;
                if (!do_header(pi->key, &blk, &cr)) return -1;
                st_prepare(d->st, pi->stream_id, blk);
                ts_decrypt(d->st->active, p->b + p->off + skip, plen - skip);
            }
        }
        if (fwrite(p->b, 1, 188, d->out) != 188) return -1;
        pos += plen;
    }
    pi->nq = 0;
    return 0;
}

static int decode_ts(dec_t *d)
{
    static tpid *pids[8192];
    int pmt_pid = -1;
    tpkt cur;
    int rc = 0;
    for (;;) {
        size_t n = fread(cur.b, 1, 188, d->in);
        if (n == 0) break;
        if (n != 188) break;
        if (ts_pkt_parse(&cur)) {
            rc = -1;
            break;
        }
        int pid = ts_pid(&cur);
        tpid *pi = pids[pid];
        if (!pi) {
            pi = pids[pid] = calloc(1, sizeof *pi);
        }
        if (pid == 0 && cur.pusi && cur.off < 188) {
            const uint8_t *p = cur.b + cur.off + 1; /* pointer field */
            if (p[0] == 0 && cur.off + 12 < 188) {
                unsigned sl = ((p[1] & 3) << 8) | p[2];
                const uint8_t *e = p + 3 + sl - 4, *q = p + 8;
                while (q + 4 <= e && q + 4 <= cur.b + 188) {
                    int prog = (q[0] << 8) | q[1], pp = ((q[2] & 0x1F) << 8) | q[3];
                    if (prog) pmt_pid = pp;
                    q += 4;
                }
            }
            fwrite(cur.b, 1, 188, d->out);
            continue;
        }
        if (pid == pmt_pid && cur.pusi && cur.off < 188) {
            const uint8_t *p = cur.b + cur.off + 1;
            unsigned sl = ((p[1] & 0x0F) << 8) | p[2];
            const uint8_t *q = p + 3 + 9, *e = p + 3 + sl - 4;
            unsigned pil = ((p[10] & 0x0F) << 8) | p[11];
            q = p + 12 + pil;
            while (q + 5 <= e && q + 5 <= cur.b + 188) {
                int st = q[0], spid = ((q[1] & 0x1F) << 8) | q[2];
                unsigned esl = ((q[3] & 0x0F) << 8) | q[4];
                if (!pids[spid]) pids[spid] = calloc(1, sizeof(tpid));
                pids[spid]->kind = st == 0x97 ? 2 : 1;
                q += 5 + esl;
            }
            fwrite(cur.b, 1, 188, d->out);
            continue;
        }
        if (pi->kind == 2 && cur.off < 188) {
            const uint8_t *p = cur.b + cur.off;
            if (get32(p) == 0x5469566f) {
                unsigned nbytes = p[4 + 2 + 2 + 1];
                p += 4 + 2 + 2 + 1 + 1;
                while (nbytes >= 4 + 16 && p + 20 <= cur.b + 188) {
                    int spid = (p[0] << 8) | p[1];
                    uint8_t sid = p[2];
                    if (pids[spid]) {
                        pids[spid]->stream_id = sid;
                        memcpy(pids[spid]->key, p + 4, 16);
                    }
                    p += 20;
                    nbytes -= 20;
                }
            }
            fwrite(cur.b, 1, 188, d->out);
            continue;
        }
        if (pi->kind != 1) {
            fwrite(cur.b, 1, 188, d->out);
            continue;
        }

        /* A PES stream: hold the packets until the cleartext headers have been measured. */
        if (!cur.pusi && pi->nq == 0) {
            if (pi->nq == pi->cap) {
                pi->cap = pi->cap ? pi->cap * 2 : 8;
                pi->q = tt_xrealloc(pi->q, (size_t)pi->cap * sizeof *pi->q);
            }
            pi->q[pi->nq++] = cur;
            if (ts_flush(d, pi, 0)) {
                rc = -1;
                break;
            }
            continue;
        }
        if (pi->nq == pi->cap) {
            pi->cap = pi->cap ? pi->cap * 2 : 8;
            pi->q = tt_xrealloc(pi->q, (size_t)pi->cap * sizeof *pi->q);
        }
        pi->q[pi->nq++] = cur;
        uint32_t tot = 0;
        for (int i = 0; i < pi->nq; i++)
            tot += 188 - pi->q[i].off;
        uint8_t *cat = malloc(tot + 1);
        uint32_t k = 0;
        for (int i = 0; i < pi->nq; i++) {
            memcpy(cat + k, pi->q[i].b + pi->q[i].off, 188 - pi->q[i].off);
            k += 188 - pi->q[i].off;
        }
        uint32_t hb = mp_header_bits(cat, tot) / 8;
        free(cat);
        if (hb < tot || pi->nq >= 64) {
            if (ts_flush(d, pi, hb)) {
                rc = -1;
                break;
            }
        }
    }
    for (int i = 0; i < 8192; i++)
        if (pids[i]) {
            if (pids[i]->nq) ts_flush(d, pids[i], 0);
            free(pids[i]->q);
            free(pids[i]);
            pids[i] = NULL;
        }
    return rc;
}

/* ------------------------------------------------------------------ driver */
static int read_mak_file(char *out, size_t n)
{
    const char *h = getenv("HOME");
    char p[1024];
    if (!h) return 0;
    snprintf(p, sizeof p, "%s/.tivodecode_mak", h);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    int ok = fgets(out, (int)n, f) != NULL;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
    return ok && out[0];
}

static void usage(void)
{
    fprintf(stderr, "usage: tivotool decrypt <in.TiVo> <out.mpg|-> [--mak KEY] [--meta DIR]\n"
                    "  KEY is your TiVo's Media Access Key (TiVo Central > Account & System Info). It can also be\n"
                    "  set in $TIVO_MAK or in ~/.tivodecode_mak. --meta writes the XML metadata chunks into DIR.\n"
                    "  Output is the original MPEG program or transport stream. No transcoding.\n");
}

int tt_decrypt_main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL, *metadir = NULL;
    char mak[128] = "";
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--mak") && i + 1 < argc)
            snprintf(mak, sizeof mak, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--meta") && i + 1 < argc)
            metadir = argv[++i];
        else if (!in)
            in = argv[i];
        else if (!out)
            out = argv[i];
        else {
            usage();
            return 2;
        }
    }
    if (!mak[0] && getenv("TIVO_MAK")) snprintf(mak, sizeof mak, "%s", getenv("TIVO_MAK"));
    if (!mak[0]) read_mak_file(mak, sizeof mak);
    if (!in || !out || !mak[0]) {
        usage();
        return 2;
    }

    FILE *fi = strcmp(in, "-") ? fopen(in, "rb") : stdin;
    if (!fi) {
        perror(in);
        return 1;
    }
    uint8_t h[16];
    if (fread(h, 1, 16, fi) != 16 || memcmp(h, "TiVo", 4)) {
        fprintf(stderr, "tivotool: %s is not a .TiVo file\n", in);
        if (fi != stdin) fclose(fi);
        return 1;
    }
    unsigned flags = (unsigned)(h[6] << 8 | h[7]);
    uint32_t mpeg_off = get32(h + 10);
    unsigned chunks = (unsigned)(h[14] << 8 | h[15]);

    tstate st, meta;
    memset(&st, 0, sizeof st);
    memset(&meta, 0, sizeof meta);
    int have_key = 0;
    int64_t pos = 16, meta_pos = 0;
    for (unsigned i = 0; i < chunks; i++) {
        uint8_t ch[12];
        if (fread(ch, 1, 12, fi) != 12) {
            fprintf(stderr, "tivotool: truncated chunk header\n");
            if (fi != stdin) fclose(fi);
            return 1;
        }
        uint32_t csize = get32(ch), dsize = get32(ch + 4);
        unsigned id = (unsigned)(ch[8] << 8 | ch[9]), type = (unsigned)(ch[10] << 8 | ch[11]);
        int64_t start = pos + 12;
        if (csize < 12) {
            fprintf(stderr, "tivotool: bad chunk\n");
            if (fi != stdin) fclose(fi);
            return 1;
        }
        uint8_t *data = malloc(csize - 12 + 1);
        if (!data) {
            fprintf(stderr, "tivotool: out of memory\n");
            if (fi != stdin) fclose(fi);
            return 1;
        }
        if (fread(data, 1, csize - 12, fi) != csize - 12) {
            fprintf(stderr, "tivotool: truncated chunk\n");
            free(data);
            if (fi != stdin) fclose(fi);
            return 1;
        }
        pos = start + (csize - 12);
        if (dsize > csize - 12) dsize = csize - 12;
        if (type == 0) {
            st_setup_key(&st, data, dsize, (const uint8_t *)mak, strlen(mak));
            st_setup_meta_key(&meta, data, dsize, mak);
            have_key = 1;
        } else if (type == 1) {
            uint16_t off = (uint16_t)(start - meta_pos);
            st_prepare(&meta, 0, 0);
            ts_skip(meta.active, off);
            ts_decrypt(meta.active, data, dsize);
            meta_pos = start + dsize;
        } else {
            fprintf(stderr, "tivotool: unknown chunk type %u\n", type);
            free(data);
            if (fi != stdin) fclose(fi);
            return 1;
        }
        if (metadir) {
            char p[1200];
            snprintf(p, sizeof p, "%s/chunk-%02u-%04x.xml", metadir, i, id);
            FILE *mf = fopen(p, "wb");
            if (mf) {
                fwrite(data, 1, dsize, mf);
                fclose(mf);
            }
        }
        free(data);
    }
    if (!have_key) {
        fprintf(stderr, "tivotool: no key chunk found\n");
        return 1;
    }
    if (pos > (int64_t)mpeg_off) {
        fprintf(stderr, "tivotool: bad header\n");
        return 1;
    }
    while (pos < (int64_t)mpeg_off) {
        if (getc(fi) == EOF) return 1;
        pos++;
    }

    FILE *fo = strcmp(out, "-") ? fopen(out, "wb") : stdout;
    if (!fo) {
        perror(out);
        return 1;
    }
    dec_t d = {0, fi, fo, &st, 0, 0};
    int rc = (flags & 0x20) ? decode_ts(&d) : decode_ps(&d);
    if (rc == -2)
        fprintf(stderr, "tivotool: no video slices found after decrypting: the MAK is probably wrong\n");
    else if (rc)
        fprintf(stderr, "tivotool: decrypt failed (code %d)\n", rc);
    fflush(fo);
    if (fo != stdout) fclose(fo);
    st_free(&st);
    st_free(&meta);
    return rc ? 1 : 0;
}
