/* Talking to a TiVo over the network: discovery (mDNS), remote control (network remote on 31339 and MindRPC on 1413),
 * Now Playing and downloads (TiVoConnect over HTTPS with the Media Access Key), and an HMO server that shows a folder
 * of MPEG files in the TiVo's My Shows. Protocols follow pyTivo, tivohmo, kmttg and the arantius MindRPC notes (see
 * CREDITS). */
#define _FILE_OFFSET_BITS 64
#include "tt.h"
#include "tt_os.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define CLOSESOCK    closesocket
#define SLEEP_MS(ms) Sleep(ms)
#define POPEN        _popen
#define PCLOSE       _pclose
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>
typedef int sock_t;
#define CLOSESOCK       close
#define HAVE_STRCASESTR 1
#define INVALID_SOCKET  (-1)
#define SLEEP_MS(ms)    usleep((ms) * 1000)
#define POPEN           popen
#define PCLOSE          pclose
#endif

#ifdef _WIN32
#include <strings.h>
static const char *strcasestr_(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, l)) return h;
    return NULL;
}
#define strcasestr strcasestr_
#endif
static void net_init(void)
{
#ifdef _WIN32
    static int done;
    if (!done) {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
        done = 1;
    }
#endif
}
static void seterr(char *e, size_t n, const char *fmt, const char *a)
{
    if (e && n) snprintf(e, n, fmt, a ? a : "");
}

/* ----------------------------------------------------------------- shell quoting for curl */
static void shq(const char *s, char *o, size_t n)
{
    size_t k = 0;
#ifdef _WIN32
    if (k + 1 < n) o[k++] = '"';
    for (; *s && k + 3 < n; s++) {
        if (*s == '"') o[k++] = '\\';
        o[k++] = *s;
    }
    if (k + 1 < n) o[k++] = '"';
#else
    if (k + 1 < n) o[k++] = '\'';
    for (; *s && k + 5 < n; s++) {
        if (*s == '\'') {
            memcpy(o + k, "'\\''", 4);
            k += 4;
        } else
            o[k++] = *s;
    }
    if (k + 1 < n) o[k++] = '\'';
#endif
    o[k] = 0;
}
static int valid_host(const char *h)
{
    if (!*h || strlen(h) > 253) return 0;
    for (; *h; h++)
        if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-' && *h != ':' && *h != '_') return 0;
    return 1;
}

/* ------------------------------------------------------------------------- mDNS discovery */
static int dn_name(const uint8_t *b, size_t len, size_t off, char *out, size_t on, size_t *next)
{
    size_t o = 0, jumps = 0;
    int jumped = 0;
    out[0] = 0;
    for (;;) {
        if (off >= len) return -1;
        unsigned c = b[off];
        if (!c) {
            off++;
            break;
        }
        if ((c & 0xC0) == 0xC0) {
            if (off + 1 >= len || ++jumps > 20) return -1;
            size_t p = ((c & 0x3F) << 8) | b[off + 1];
            if (!jumped) *next = off + 2;
            jumped = 1;
            off = p;
            continue;
        }
        off++;
        if (off + c > len) return -1;
        if (o && o + 1 < on) out[o++] = '.';
        for (unsigned i = 0; i < c && o + 1 < on; i++)
            out[o++] = (char)b[off + i];
        off += c;
    }
    out[o] = 0;
    if (!jumped) *next = off;
    return 0;
}
static void dn_put(uint8_t *p, size_t *o, const char *name)
{
    while (*name) {
        const char *d = strchr(name, '.');
        size_t l = d ? (size_t)(d - name) : strlen(name);
        p[(*o)++] = (uint8_t)l;
        memcpy(p + *o, name, l);
        *o += l;
        name += l + (d ? 1 : 0);
    }
    p[(*o)++] = 0;
}

int tt_tivo_discover(tt_tivo *out, int max, int ms)
{
    net_init();
    static const char *svc[] = {"_tivo-device._tcp.local", "_tivo-mindrpc._tcp.local", "_tivo-videos._tcp.local",
                                "_tivo-remote._tcp.local"};
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return -1;
    struct sockaddr_in me = {0}, mc = {0};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    me.sin_port = 0;
    if (bind(s, (struct sockaddr *)&me, sizeof me)) {
        CLOSESOCK(s);
        return -1;
    }
    mc.sin_family = AF_INET;
    mc.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &mc.sin_addr);
    uint8_t q[512];
    size_t o = 12;
    memset(q, 0, 12);
    q[5] = (uint8_t)(sizeof svc / sizeof *svc);
    for (size_t i = 0; i < sizeof svc / sizeof *svc; i++) {
        dn_put(q, &o, svc[i]);
        q[o++] = 0;
        q[o++] = 12;
        q[o++] = 0x80;
        q[o++] = 1;
    } /* PTR, class IN + unicast-response */
    sendto(s, (const char *)q, (int)o, 0, (struct sockaddr *)&mc, sizeof mc);
    int n = 0;
    time_t end = time(NULL) + (ms + 999) / 1000;
    while (time(NULL) <= end && n < max) {
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(s, &fs);
        struct timeval tv = {0, 300000};
        if (select((int)s + 1, &fs, NULL, NULL, &tv) <= 0) continue;
        uint8_t b[2048];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int r = (int)recvfrom(s, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (r < 12 || !(b[2] & 0x80)) continue;
        char ip[48];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        unsigned an = (b[6] << 8 | b[7]) + (b[8] << 8 | b[9]) + (b[10] << 8 | b[11]);
        size_t off = 12;
        for (unsigned i = (b[4] << 8 | b[5]); i && off < (size_t)r; i--) {
            char nm[256];
            if (dn_name(b, (size_t)r, off, nm, sizeof nm, &off)) break;
            off += 4;
        }
        char inst[128] = "", plat[48] = "", tsn[24] = "";
        int port = 0, istivo = 0;
        for (unsigned i = 0; i < an && off + 10 <= (size_t)r; i++) {
            char nm[256];
            size_t nx;
            if (dn_name(b, (size_t)r, off, nm, sizeof nm, &nx)) break;
            off = nx;
            if (off + 10 > (size_t)r) break;
            unsigned type = b[off] << 8 | b[off + 1], rl = b[off + 8] << 8 | b[off + 9];
            size_t rd = off + 10;
            if (rd + rl > (size_t)r) break;
            if (strstr(nm, "_tivo-")) istivo = 1;
            if (type == 12) {
                char t[256];
                size_t x;
                if (!dn_name(b, (size_t)r, rd, t, sizeof t, &x) && strstr(t, "._tivo-")) {
                    snprintf(inst, sizeof inst, "%.*s", (int)(strstr(t, "._tivo-") - t), t);
                    istivo = 1;
                }
            } else if (type == 33 && rl >= 6)
                port = b[rd + 4] << 8 | b[rd + 5];
            else if (type == 16) {
                for (size_t p = rd; p < rd + rl;) {
                    unsigned l = b[p++];
                    if (p + l > rd + rl) break;
                    char kv[96];
                    snprintf(kv, sizeof kv, "%.*s", (int)(l < 95 ? l : 95), (const char *)b + p);
                    if (!strncasecmp(kv, "platform=", 9))
                        snprintf(plat, sizeof plat, "%s", kv + 9);
                    else if (!strncasecmp(kv, "TSN=", 4))
                        snprintf(tsn, sizeof tsn, "%s", kv + 4);
                    p += l;
                }
            }
            off = rd + rl;
        }
        if (!istivo) continue;
        int k;
        for (k = 0; k < n; k++)
            if (!strcmp(out[k].ip, ip)) break;
        if (k == n) {
            memset(&out[n], 0, sizeof out[n]);
            snprintf(out[n].ip, sizeof out[n].ip, "%s", ip);
            n++;
        }
        if (inst[0] && !out[k].name[0]) snprintf(out[k].name, sizeof out[k].name, "%s", inst);
        if (plat[0]) snprintf(out[k].platform, sizeof out[k].platform, "%s", plat);
        if (tsn[0]) snprintf(out[k].tsn, sizeof out[k].tsn, "%s", tsn);
        if (port && !out[k].port) out[k].port = port;
    }
    CLOSESOCK(s);
    return n;
}

/* ------------------------------------------------------------ network remote (port 31339) */
static const struct {
    const char *key, *ir;
} IRMAP[] = {
    {"tivo", "TIVO"},
    {"livetv", "LIVETV"},
    {"guide", "GUIDE"},
    {"info", "INFO"},
    {"exit", "EXIT"},
    {"up", "UP"},
    {"down", "DOWN"},
    {"left", "LEFT"},
    {"right", "RIGHT"},
    {"select", "SELECT"},
    {"thumbsup", "THUMBSUP"},
    {"thumbsdown", "THUMBSDOWN"},
    {"channelup", "CHANNELUP"},
    {"channeldown", "CHANNELDOWN"},
    {"record", "RECORD"},
    {"display", "DISPLAY"},
    {"directv", "DIRECTV"},
    {"enter", "ENTER"},
    {"clear", "CLEAR"},
    {"play", "PLAY"},
    {"pause", "PAUSE"},
    {"slow", "SLOW"},
    {"forward", "FORWARD"},
    {"reverse", "REVERSE"},
    {"standby", "STANDBY"},
    {"nowshowing", "NOWSHOWING"},
    {"replay", "REPLAY"},
    {"advance", "ADVANCE"},
    {"actiona", "ACTION_A"},
    {"actionb", "ACTION_B"},
    {"actionc", "ACTION_C"},
    {"actiond", "ACTION_D"},
    {"zoom", "ASPECT"},
    {"0", "NUM0"},
    {"1", "NUM1"},
    {"2", "NUM2"},
    {"3", "NUM3"},
    {"4", "NUM4"},
    {"5", "NUM5"},
    {"6", "NUM6"},
    {"7", "NUM7"},
    {"8", "NUM8"},
    {"9", "NUM9"},
};
const char *tt_tivo_key_list(void)
{
    return "tivo livetv guide info exit up down left right select thumbsup thumbsdown channelup channeldown record display enter clear play pause "
           "slow forward reverse replay advance standby nowshowing actiona actionb actionc actiond zoom 0-9, ch:<number> (tune), teleport:<tivo|livetv|guide|nowplaying>, "
           "text:<letters> (types into search boxes)";
}

static sock_t tcp_connect(const char *host, int port, int timeout_s)
{
    net_init();
    char ps[16];
    snprintf(ps, sizeof ps, "%d", port);
    struct addrinfo hints = {0}, *ai = NULL;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (getaddrinfo(host, ps, &hints, &ai) || !ai) return INVALID_SOCKET;
    sock_t s = INVALID_SOCKET;
    for (struct addrinfo *a = ai; a; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        struct timeval tv = {timeout_s, 0};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);
        if (!connect(s, a->ai_addr, (int)a->ai_addrlen)) break;
        CLOSESOCK(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(ai);
    return s;
}

static int legacy_cmd(sock_t s, const char *line, char *reply, size_t rn)
{
    char buf[200];
    int l = snprintf(buf, sizeof buf, "%s\r", line);
    if (l < 0) return -1;
    if ((size_t)l >= sizeof buf) l = (int)sizeof buf - 1;
    if (send(s, buf, l, 0) != l) return -1;
    int r = (int)recv(s, reply, (int)rn - 1, 0);
    if (r > 0) {
        reply[r] = 0;
        return 0;
    }
    reply[0] = 0;
    return 0; /* some commands answer nothing */
}

int tt_tivo_remote_legacy(const char *ip, const char *const *keys, int n, int delay_ms, char *err, size_t el)
{
    if (!valid_host(ip)) {
        seterr(err, el, "bad address %s", ip);
        return -1;
    }
    const char *rp = getenv("TT_TIVO_REMOTE_PORT"); /* tests only */
    char host[128];
    snprintf(host, sizeof host, "%s", ip);
    char *colon = strchr(host, ':');
    if (colon && !strchr(colon + 1, ':'))
        *colon = 0; /* an address pasted with a web port still reaches the remote port */
    int port = rp ? atoi(rp) : 31339;
    sock_t s = tcp_connect(host, port, 5);
    if (s == INVALID_SOCKET) {
        if (err && el)
            snprintf(err, el,
                     "cannot reach %s on port %d (enable Settings > Remote > Network Remote Control on the TiVo)", host,
                     port);
        return -1;
    }
    char rep[256];
    recv(s, rep, sizeof rep - 1, 0); /* banner, if any */
    for (int i = 0; i < n; i++) {
        char k[128], line[200];
        snprintf(k, sizeof k, "%s", keys[i]);
        for (char *c = k; *c; c++)
            *c = (char)tolower((unsigned char)*c);
        line[0] = 0;
        if (!strncmp(k, "ch:", 3))
            snprintf(line, sizeof line, "SETCH %d", atoi(k + 3));
        else if (!strncmp(k, "forcech:", 8))
            snprintf(line, sizeof line, "FORCECH %d", atoi(k + 8));
        else if (!strncmp(k, "teleport:", 9)) {
            const char *t = k + 9;
            snprintf(line, sizeof line, "TELEPORT %s",
                     !strcmp(t, "nowplaying") ? "NOWPLAYING"
                     : !strcmp(t, "livetv")   ? "LIVETV"
                     : !strcmp(t, "guide")    ? "GUIDE"
                                              : "TIVO");
        } else if (!strncmp(k, "text:", 5)) {
            for (const char *c = k + 5; *c; c++) {
                snprintf(line, sizeof line, "KEYBOARD %c", toupper((unsigned char)*c));
                if (legacy_cmd(s, line, rep, sizeof rep)) {
                    CLOSESOCK(s);
                    seterr(err, el, "connection to %s dropped", ip);
                    return -1;
                }
                SLEEP_MS(delay_ms);
            }
            continue;
        } else if (strlen(k) == 1 && isalpha((unsigned char)k[0])) {
            snprintf(line, sizeof line, "KEYBOARD %c", toupper((unsigned char)k[0]));
        } else {
            for (size_t j = 0; j < sizeof IRMAP / sizeof *IRMAP; j++)
                if (!strcmp(IRMAP[j].key, k)) {
                    snprintf(line, sizeof line, "IRCODE %s", IRMAP[j].ir);
                    break;
                }
        }
        if (!line[0]) {
            CLOSESOCK(s);
            seterr(err, el, "unknown key '%s'", keys[i]);
            return -1;
        }
        if (legacy_cmd(s, line, rep, sizeof rep)) {
            CLOSESOCK(s);
            seterr(err, el, "connection to %s dropped", ip);
            return -1;
        }
        if (!strncmp(rep, "INVALID", 7)) {
            CLOSESOCK(s);
            seterr(err, el, "the TiVo rejected '%s'", keys[i]);
            return -1;
        }
        SLEEP_MS(delay_ms);
    }
    CLOSESOCK(s);
    return 0;
}

/* ------------------------------------------------------- MindRPC (TLS 1413) through openssl s_client */
#ifndef _WIN32
static const char *rpc_event_name(const char *k, char *buf, size_t n)
{
    static const struct {
        const char *in, *out;
    } M[] = {
        {"tivo", "tivo"},           {"livetv", "liveTv"},
        {"guide", "guide"},         {"info", "info"},
        {"exit", "exit"},           {"up", "up"},
        {"down", "down"},           {"left", "left"},
        {"right", "right"},         {"select", "select"},
        {"thumbsup", "thumbsUp"},   {"thumbsdown", "thumbsDown"},
        {"channelup", "channelUp"}, {"channeldown", "channelDown"},
        {"record", "record"},       {"enter", "enter"},
        {"clear", "clear"},         {"play", "play"},
        {"pause", "pause"},         {"slow", "slow"},
        {"forward", "forward"},     {"reverse", "reverse"},
        {"replay", "replay"},       {"advance", "advance"},
        {"actiona", "actionA"},     {"actionb", "actionB"},
        {"actionc", "actionC"},     {"actiond", "actionD"},
        {"zoom", "zoom"},           {"nowshowing", "nowShowing"},
        {"standby", "standby"},
    };
    for (size_t i = 0; i < sizeof M / sizeof *M; i++)
        if (!strcmp(M[i].in, k)) {
            snprintf(buf, n, "%s", M[i].out);
            return buf;
        }
    return NULL;
}

#define RPC_BUF (2u << 20)
typedef struct {
    int wfd, rfd;
    pid_t pid;
    int rpc_id;
    char *buf;
    size_t have;
} rpcconn;

static int rpc_send(rpcconn *c, const char *type, const char *body_fields)
{
    char body[4096], hdr[1024], frame[6144];
    snprintf(body, sizeof body, "{\"type\":\"%s\"%s%s}\n", type, body_fields && *body_fields ? "," : "",
             body_fields ? body_fields : "");
    c->rpc_id++;
    int hl = snprintf(
        hdr, sizeof hdr,
        "Type: request\r\nRpcId: %d\r\nSchemaVersion: 7\r\nContent-Type: application/json\r\nRequestType: %s\r\nResponseCount: single\r\nBodyId: \r\n"
        "X-ApplicationName: Quicksilver\r\nX-ApplicationVersion: 1.2\r\nX-ApplicationSessionId: 0x27%04x\r\n",
        c->rpc_id, type, (unsigned)(getpid() & 0xffff));
    int fl = snprintf(frame, sizeof frame, "MRPC/2 %d %d\r\n%s\r\n%s", hl + 2, (int)strlen(body), hdr, body);
    return write(c->wfd, frame, (size_t)fl) == fl ? 0 : -1;
}
/* read one MRPC/2 frame; the body lands in out */
static int rpc_read(rpcconn *c, char *out, size_t on, int timeout_s)
{
    time_t end = time(NULL) + timeout_s;
    for (;;) {
        c->buf[c->have] = 0;
        int hl = 0, bl = 0, sl = 0;
        if (c->have > 8 && sscanf(c->buf, "MRPC/2 %d %d%n", &hl, &bl, &sl) == 2) {
            if (hl < 0 || bl < 0) return -1;
            char *nl = strstr(c->buf, "\r\n");
            if (nl) {
                size_t total = (size_t)(nl - c->buf) + 2 + (size_t)hl + (size_t)bl;
                if (total <= c->have) {
                    size_t bo = total - (size_t)bl;
                    snprintf(out, on, "%.*s", bl < (int)on ? bl : (int)on - 1, c->buf + bo);
                    memmove(c->buf, c->buf + total, c->have - total);
                    c->have -= total;
                    return 0;
                }
            }
        }
        if (c->have >= RPC_BUF - 1) return -1;
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(c->rfd, &fs);
        struct timeval tv = {1, 0};
        int r = select(c->rfd + 1, &fs, NULL, NULL, &tv);
        if (r > 0) {
            ssize_t n = read(c->rfd, c->buf + c->have, RPC_BUF - 1 - c->have);
            if (n <= 0) return -1;
            c->have += (size_t)n;
        } else if (time(NULL) > end)
            return -1;
    }
}
static int rpc_open(rpcconn *c, const char *ip, const char *cert, char *err, size_t el)
{
    int in[2], outp[2];
    memset(c, 0, sizeof *c);
    c->buf = malloc(RPC_BUF);
    if (!c->buf) return -1;
    if (pipe(in)) {
        free(c->buf);
        c->buf = NULL;
        seterr(err, el, "pipe failed%s", "");
        return -1;
    }
    if (pipe(outp)) {
        close(in[0]);
        close(in[1]);
        free(c->buf);
        c->buf = NULL;
        seterr(err, el, "pipe failed%s", "");
        return -1;
    }
    char host[300];
    snprintf(host, sizeof host, "%s:1413", ip);
    const char *ossl = getenv("TT_OPENSSL");
    if (!ossl) ossl = "openssl";
    c->pid = fork();
    if (c->pid < 0) {
        close(in[0]);
        close(in[1]);
        close(outp[0]);
        close(outp[1]);
        free(c->buf);
        c->buf = NULL;
        return -1;
    }
    if (!c->pid) {
        dup2(in[0], 0);
        dup2(outp[1], 1);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) dup2(dn, 2);
        close(in[1]);
        close(outp[0]);
        if (cert && *cert)
            execlp(ossl, ossl, "s_client", "-quiet", "-connect", host, "-cert", cert, "-key", cert, (char *)NULL);
        else
            execlp(ossl, ossl, "s_client", "-quiet", "-connect", host, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(outp[1]);
    c->wfd = in[1];
    c->rfd = outp[0];
    signal(SIGPIPE, SIG_IGN);
    return 0;
}
static void rpc_close(rpcconn *c)
{
    close(c->wfd);
    close(c->rfd);
    kill(c->pid, SIGTERM);
    waitpid(c->pid, NULL, 0);
    free(c->buf);
    c->buf = NULL;
}
#endif

int tt_tivo_remote_rpc(const char *ip, const char *mak, const char *cert, const char *const *keys, int n, int delay_ms,
                       char *err, size_t el)
{
#ifdef _WIN32
    (void)ip;
    (void)mak;
    (void)cert;
    (void)keys;
    (void)n;
    (void)delay_ms;
    seterr(err, el, "MindRPC needs openssl and is only available on macOS and Linux builds; use the network remote%s",
           "");
    return -1;
#else
    if (!valid_host(ip) || strchr(mak, '"') || strchr(mak, '\\')) {
        seterr(err, el, "bad address or key%s", "");
        return -1;
    }
    rpcconn c;
    if (rpc_open(&c, ip, cert, err, el)) return -1;
    char fields[256], rep[4096];
    snprintf(fields, sizeof fields, "\"credential\":{\"type\":\"makCredential\",\"key\":\"%s\"}", mak);
    if (rpc_send(&c, "bodyAuthenticate", fields) || rpc_read(&c, rep, sizeof rep, 8)) {
        rpc_close(&c);
        seterr(
            err, el,
            "no MindRPC answer from %s (is openssl installed? newer TiVos also want a client certificate: --cert file.pem)",
            ip);
        return -1;
    }
    if (!strstr(rep, "\"success\"")) {
        rpc_close(&c);
        seterr(err, el, "the TiVo refused the Media Access Key (%s)", rep);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        char k[128], ev[64];
        snprintf(k, sizeof k, "%s", keys[i]);
        for (char *p = k; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        if (!strncmp(k, "text:", 5)) {
            for (const char *p = k + 5; *p; p++) {
                snprintf(fields, sizeof fields, "\"event\":\"ascii\",\"value\":%d", (unsigned char)*p);
                if (rpc_send(&c, "keyEventSend", fields) || rpc_read(&c, rep, sizeof rep, 5)) {
                    rpc_close(&c);
                    seterr(err, el, "MindRPC connection dropped%s", "");
                    return -1;
                }
                SLEEP_MS(delay_ms);
            }
            continue;
        }
        if (!strncmp(k, "ch:", 3)) { /* type the digits, then enter */
            for (const char *p = k + 3; *p; p++)
                if (isdigit((unsigned char)*p)) {
                    snprintf(fields, sizeof fields, "\"event\":\"num%c\"", *p);
                    if (rpc_send(&c, "keyEventSend", fields) || rpc_read(&c, rep, sizeof rep, 5)) {
                        rpc_close(&c);
                        seterr(err, el, "MindRPC connection dropped%s", "");
                        return -1;
                    }
                    SLEEP_MS(delay_ms);
                }
            snprintf(fields, sizeof fields, "\"event\":\"enter\"");
        } else if (strlen(k) == 1 && isdigit((unsigned char)k[0]))
            snprintf(fields, sizeof fields, "\"event\":\"num%c\"", k[0]);
        else if (strlen(k) == 1 && isalpha((unsigned char)k[0]))
            snprintf(fields, sizeof fields, "\"event\":\"ascii\",\"value\":%d", (unsigned char)k[0]);
        else if (rpc_event_name(k, ev, sizeof ev))
            snprintf(fields, sizeof fields, "\"event\":\"%s\"", ev);
        else {
            rpc_close(&c);
            seterr(err, el, "unknown key '%s'", keys[i]);
            return -1;
        }
        if (rpc_send(&c, "keyEventSend", fields) || rpc_read(&c, rep, sizeof rep, 5)) {
            rpc_close(&c);
            seterr(err, el, "MindRPC connection dropped%s", "");
            return -1;
        }
        if (!strstr(rep, "\"success\"")) {
            rpc_close(&c);
            seterr(err, el, "the TiVo rejected the key: %s", rep);
            return -1;
        }
        SLEEP_MS(delay_ms);
    }
    rpc_close(&c);
    return 0;
#endif
}

/* one authenticated MindRPC request; the JSON body of the answer goes to out. Request types as used by kmttg
 * (recordingSearch, recordingUpdate, subscriptionSearch, ...). */
int tt_tivo_rpc(const char *ip, const char *mak, const char *cert, const char *type, const char *fields, char *out,
                size_t on, char *err, size_t el)
{
#ifdef _WIN32
    (void)ip;
    (void)mak;
    (void)cert;
    (void)type;
    (void)fields;
    (void)out;
    (void)on;
    seterr(err, el, "MindRPC needs openssl and is only available on macOS and Linux builds%s", "");
    return -1;
#else
    if (!valid_host(ip) || strchr(mak, '"') || strchr(mak, '\\')) {
        seterr(err, el, "bad address or key%s", "");
        return -1;
    }
    for (const char *t = type; *t; t++)
        if (!isalnum((unsigned char)*t)) {
            seterr(err, el, "bad request type%s", "");
            return -1;
        }
    rpcconn c;
    if (rpc_open(&c, ip, cert, err, el)) return -1;
    char f[512], *rep = malloc(RPC_BUF);
    if (!rep) {
        rpc_close(&c);
        seterr(err, el, "out of memory%s", "");
        return -1;
    }
    snprintf(f, sizeof f, "\"credential\":{\"type\":\"makCredential\",\"key\":\"%s\"}", mak);
    if (rpc_send(&c, "bodyAuthenticate", f) || rpc_read(&c, rep, 4096, 8)) {
        rpc_close(&c);
        free(rep);
        seterr(err, el, "no MindRPC answer from %s (is openssl installed? newer TiVos want --cert file.pem)", ip);
        return -1;
    }
    if (!strstr(rep, "\"success\"")) {
        rpc_close(&c);
        free(rep);
        seterr(err, el, "the TiVo refused the Media Access Key%s", "");
        return -1;
    }
    int rc = 0;
    if (rpc_send(&c, type, fields) || rpc_read(&c, rep, RPC_BUF, 30)) {
        seterr(err, el, "MindRPC request '%s' got no answer", type);
        rc = -1;
    } else
        snprintf(out, on, "%s", rep);
    rpc_close(&c);
    free(rep);
    return rc;
#endif
}

/* ----------------------------------------------------------------- Now Playing and downloads */
#ifdef TT_NATIVE_HTTP
int tt_http_native(const char *url, const char *user, const char *pass, const char *post_key, const char *post_val,
                   const char *outfile, int fail_http, int total_secs, char **body, size_t *len);
#endif
static char *run_capture(const char *cmd, size_t *len)
{
    FILE *p = POPEN(cmd, "r");
    if (!p) return NULL;
    size_t cap = 65536, n = 0;
    char *b = malloc(cap);
    size_t r;
    while (b && (r = fread(b + n, 1, cap - n - 1, p)) > 0) {
        n += r;
        if (n + 1 >= cap) {
            cap *= 2;
            b = realloc(b, cap);
        }
    }
    PCLOSE(p);
    if (b) b[n] = 0;
    if (len) *len = n;
    return b;
}
static void xml_unesc(char *s)
{
    char *w = s;
    while (*s) {
        if (*s == '&') {
            if (!strncmp(s, "&amp;", 5)) {
                *w++ = '&';
                s += 5;
            } else if (!strncmp(s, "&lt;", 4)) {
                *w++ = '<';
                s += 4;
            } else if (!strncmp(s, "&gt;", 4)) {
                *w++ = '>';
                s += 4;
            } else if (!strncmp(s, "&quot;", 6)) {
                *w++ = '"';
                s += 6;
            } else if (!strncmp(s, "&apos;", 6)) {
                *w++ = '\'';
                s += 6;
            } else
                *w++ = *s++;
        } else
            *w++ = *s++;
    }
    *w = 0;
}
/* text of <tag>...</tag> inside [from,to) */
static int xml_tag(const char *from, const char *to, const char *tag, char *out, size_t on)
{
    char open[64], close[64];
    snprintf(open, sizeof open, "<%s>", tag);
    snprintf(close, sizeof close, "</%s>", tag);
    const char *a = strstr(from, open);
    if (!a || a >= to) return -1;
    a += strlen(open);
    const char *b = strstr(a, close);
    if (!b || b > to) return -1;
    size_t l = (size_t)(b - a);
    if (l >= on) l = on - 1;
    memcpy(out, a, l);
    out[l] = 0;
    xml_unesc(out);
    return 0;
}

int tt_tivo_nowplaying(const char *ip, const char *mak, tt_np_item **out, int *n, char *err, size_t el)
{
    *out = NULL;
    *n = 0;
    if (!valid_host(ip)) {
        seterr(err, el, "bad address %s", ip);
        return -1;
    }
    char qm[400];
    shq(mak, qm, sizeof qm);
    int cap = 0, total = -1, offset = 0;
    tt_np_item *v = NULL;
    while (total < 0 || offset < total) {
        char cmd[1200];
        char url[300];
        const char *scheme = getenv("TT_TIVO_SCHEME"); /* tests point this at a plain-HTTP fake */
        snprintf(
            url, sizeof url,
            "%s://%s/TiVoConnect?Command=QueryContainer&Container=%%2FNowPlaying&Recurse=Yes&ItemCount=32&AnchorOffset=%d",
            scheme ? scheme : "https", ip, offset);
        char qu[400];
        shq(url, qu, sizeof qu);
        char qa[460];
        {
            char up[420];
            snprintf(up, sizeof up, "tivo:%s", mak);
            shq(up, qa, sizeof qa);
        }
        (void)qm;
        snprintf(cmd, sizeof cmd, "curl -ksS -m 40 --digest -u %s %s", qa, qu);
        size_t len = 0;
        char *xml = NULL;
#ifdef TT_NATIVE_HTTP
        {
            char up[420];
            snprintf(up, sizeof up, "%s", mak);
            if (tt_http_native(url, "tivo", up, NULL, NULL, NULL, 0, 40, &xml, &len)) xml = NULL;
        }
#else
        xml = run_capture(cmd, &len);
#endif
        if (!xml || !strstr(xml, "<TiVoContainer")) {
            seterr(err, el,
                   "no Now Playing list from %s (check the address, the Media Access Key and that curl is installed)",
                   ip);
            free(xml);
            free(v);
            return -1;
        }
        char tmp[64];
        if (total < 0) {
            total = !xml_tag(xml, xml + len, "TotalItems", tmp, sizeof tmp) ? atoi(tmp) : 0;
        }
        const char *p = xml;
        int got = 0;
        while ((p = strstr(p, "<Item>"))) {
            const char *e = strstr(p, "</Item>");
            if (!e) break;
            got++;
            if (*n == cap) {
                cap = cap ? cap * 2 : 64;
                v = tt_xrealloc(v, (size_t)cap * sizeof *v);
            }
            tt_np_item *it = &v[*n];
            memset(it, 0, sizeof *it);
            char t[512];
            xml_tag(p, e, "Title", it->title, sizeof it->title);
            xml_tag(p, e, "EpisodeTitle", it->episode, sizeof it->episode);
            if (!xml_tag(p, e, "SourceSize", t, sizeof t)) it->size = strtoull(t, NULL, 10);
            if (!xml_tag(p, e, "Duration", t, sizeof t)) it->secs = (uint32_t)(strtoull(t, NULL, 10) / 1000);
            if (!xml_tag(p, e, "CaptureDate", t, sizeof t)) {
                time_t ts = (time_t)strtoul(t, NULL, 16);
                struct tm *tmv = localtime(&ts);
                if (tmv) strftime(it->date, sizeof it->date, "%Y-%m-%d %H:%M", tmv);
            }
            if (!xml_tag(p, e, "ContentType", t, sizeof t) && strstr(t, "x-tivo-container")) it->folder = 1;
            const char *lk = strstr(p, "<Content>");
            if (lk && lk < e) xml_tag(lk, e, "Url", it->url, sizeof it->url);
            if (!xml_tag(p, e, "InProgress", t, sizeof t) && !strcasecmp(t, "Yes")) it->in_progress = 1;
            if (!xml_tag(p, e, "CopyProtected", t, sizeof t) && !strcasecmp(t, "Yes")) it->protected_ = 1;
            if (!it->folder) (*n)++;
            p = e + 7;
        }
        free(xml);
        if (!got) break;
        offset += got;
    }
    *out = v;
    return 0;
}

int tt_tivo_download(const char *ip, const char *mak, const char *url, const char *out, int ts, char *err, size_t el)
{
    if (!valid_host(ip) || strncmp(url, "http", 4)) {
        seterr(err, el, "bad address or url%s", "");
        return -1;
    }
    char full[1200];
    snprintf(full, sizeof full, "%s%s", url, ts && !strstr(url, "Format=") ? "&Format=video/x-tivo-mpeg-ts" : "");
    char tmpjar[600];
    snprintf(tmpjar, sizeof tmpjar, "%s.cookies", out);
    char qu[1300], qo[700], qj[700], qa[460], up[420], cmd[3400];
    shq(full, qu, sizeof qu);
    shq(out, qo, sizeof qo);
    shq(tmpjar, qj, sizeof qj);
    snprintf(up, sizeof up, "tivo:%s", mak);
    shq(up, qa, sizeof qa);
    snprintf(cmd, sizeof cmd,
             "curl -ksSfL --retry 4 --retry-delay 2 --digest -u %s -c %s -b %s --progress-bar -o %s %s", qa, qj, qj, qo,
             qu);
    int r;
#ifdef TT_NATIVE_HTTP
    r = -1;
    for (int attempt = 0; attempt < 5 && r; attempt++) {
        if (attempt) sleep(2);
        r = tt_http_native(full, "tivo", mak, NULL, NULL, out, 1, 0, NULL, NULL);
    }
    (void)cmd;
#else
    r = system(cmd);
#endif
    remove(tmpjar);
    if (r) {
        seterr(err, el, "download failed (the TiVo may refuse copy-protected shows or be busy)%s", "");
        return -1;
    }
    return 0;
}

int tt_tivo_extract(const char *ip, const char *mak, const char *url, const char *out_mpg, char *err, size_t el)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.TiVo.part", out_mpg);
    if (tt_tivo_download(ip, mak, url, tmp, 0, err, el)) {
        remove(tmp);
        return -1;
    }
    char *a[] = {tmp, (char *)out_mpg, "--mak", (char *)mak};
    int rc = tt_decrypt_main(4, a);
    remove(tmp);
    if (rc) {
        remove(out_mpg);
        seterr(err, el,
               "downloaded, but decrypting failed (check the Media Access Key, or the show is copy protected)%s", "");
        return -1;
    }
    return 0;
}
void tt_np_filename(const tt_np_item *it, const char *ext, char *out, size_t n)
{
    snprintf(out, n, "%s%s%s [%s]%s", it->title, it->episode[0] ? " - " : "", it->episode, it->date, ext);
    for (char *q = out; *q; q++)
        if (strchr("/\\:*?\"<>|", *q) || (unsigned char)*q < 32) *q = '_';
}

int tt_tivo_status(const char *tsn, char *out, size_t on, char *err, size_t el)
{
    size_t l = strlen(tsn);
    if (l < 8 || l > 24) {
        seterr(err, el, "a TSN is the 15 or 16 digit service number on the sticker at the back of the TiVo%s", "");
        return -1;
    }
    for (const char *c = tsn; *c; c++)
        if (!isalnum((unsigned char)*c)) {
            seterr(err, el, "a TSN has only letters and digits (remove dashes and spaces)%s", "");
            return -1;
        }
    const char *url = getenv("TT_TSN_URL"); /* tests point this at a fake */
    char cmd[400], qu[300];
    shq(url ? url : "https://account.tivodatabase.com/", qu, sizeof qu);
    snprintf(cmd, sizeof cmd, "curl -sS -m 25 -L --data-urlencode form_key=%s %s", tsn, qu);
    size_t len = 0;
    char *html = NULL;
#ifdef TT_NATIVE_HTTP
    if (tt_http_native(url ? url : "https://account.tivodatabase.com/", NULL, NULL, "form_key", tsn, NULL, 0, 25, &html,
                       &len))
        html = NULL;
#else
    html = run_capture(cmd, &len);
#endif
    if (!html || !len) {
        free(html);
        seterr(err, el,
               "no answer from account.tivodatabase.com (check the internet connection and that curl is installed)%s",
               "");
        return -1;
    }
    char *p = strstr(html, "id=\"type\"");
    char *gt = p ? strchr(p, '>') : NULL, *end = gt ? strstr(gt, "</p>") : NULL;
    if (!end) {
        free(html);
        seterr(err, el, "the TiVo account site did not return a result (it may have changed)%s", "");
        return -1;
    }
    *end = 0;
    snprintf(out, on, "%s", gt + 1);
    xml_unesc(out);
    free(html);
    return 0;
}

/* ---------------------------------------------------------------------- HMO server */
typedef struct {
    char root[1024], name[64];
    int port;
    volatile int *stop;
    char uuid[48], host[64];
} hmo;
#ifdef _WIN32
#define THREAD_RET DWORD WINAPI
#else
#define THREAD_RET void *
#endif

static void hmo_beacon_packet(const hmo *h, char *o, size_t n)
{
    snprintf(
        o, n,
        "tivoconnect=1\nmethod=broadcast\nidentity={%s}\nmachine=%s\nplatform=pc/tivotool\nservices=TiVoMediaServer:%d/http\nswversion=%s\n",
        h->uuid, h->name, h->port, TT_VERSION);
}
static void send_beacon(const hmo *h)
{
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET;
    to.sin_port = htons(2190);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    char p[512];
    hmo_beacon_packet(h, p, sizeof p);
    sendto(s, p, (int)strlen(p), 0, (struct sockaddr *)&to, sizeof to);
    CLOSESOCK(s);
}
static THREAD_RET beacon_thread(void *a)
{
    hmo *h = a;
    while (!*h->stop) {
        send_beacon(h);
        for (int i = 0; i < 100 && !*h->stop; i++)
            SLEEP_MS(100);
    }
    return 0;
}

#ifdef _WIN32
#define FSEEK64 _fseeki64 /* long is 32-bit on Windows: shared videos are often over 2 GB */
#define FTELL64 _ftelli64
#else
#define FSEEK64(f, o, w) fseeko((f), (off_t)(o), (w))
#define FTELL64(f)       ((long long)ftello(f))
#endif
static int h_send(sock_t s, const void *b, size_t n)
{
    const char *p = b;
    while (n) {
        int r = (int)send(s, p, (int)n, 0);
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}
static void urldec(char *s)
{
    char *w = s;
    while (*s) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = {s[1], s[2], 0};
            *w++ = (char)strtol(h, NULL, 16);
            s += 3;
        } else if (*s == '+') {
            *w++ = ' ';
            s++;
        } else
            *w++ = *s++;
    }
    *w = 0;
}
static void urlenc(const char *s, char *o, size_t n)
{
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        if (isalnum((unsigned char)*s) || strchr("-_.~/", *s))
            o[k++] = *s;
        else
            k += (size_t)snprintf(o + k, n - k, "%%%02X", (unsigned char)*s);
    }
    o[k] = 0;
}
static void xml_esc(const char *s, char *o, size_t n)
{
    size_t k = 0;
    for (; *s && k + 7 < n; s++) {
        if (*s == '&') {
            memcpy(o + k, "&amp;", 5);
            k += 5;
        } else if (*s == '<') {
            memcpy(o + k, "&lt;", 4);
            k += 4;
        } else if (*s == '>') {
            memcpy(o + k, "&gt;", 4);
            k += 4;
        } else
            o[k++] = *s;
    }
    o[k] = 0;
}
static int path_ok(const char *rel)
{
    if (strstr(rel, "..") || strchr(rel, '\\') || strchr(rel, ':')) return 0;
    return 1;
}
/* media kinds the TiVo can play without transcoding: 1 video, 2 music, 3 photo (bit masks 1, 2, 4) */
static const struct {
    const char *ext;
    int kind;
    const char *mime;
} MEDIA[] = {
    {".mpg", 1, "video/x-tivo-mpeg"}, {".mpeg", 1, "video/x-tivo-mpeg"}, {".ts", 1, "video/x-tivo-mpeg"},
    {".vob", 1, "video/x-tivo-mpeg"}, {".tivo", 1, "video/x-tivo-mpeg"}, {".m2ts", 1, "video/x-tivo-mpeg"},
    {".mp4", 1, "video/x-tivo-mpeg"}, {".mp3", 2, "audio/mpeg"},         {".m4a", 2, "audio/mp4"},
    {".aac", 2, "audio/aac"},         {".wav", 2, "audio/x-wav"},        {".wma", 2, "audio/x-ms-wma"},
    {".jpg", 3, "image/jpeg"},        {".jpeg", 3, "image/jpeg"},        {".png", 3, "image/png"},
    {".gif", 3, "image/gif"},
};
static int media_idx(const char *n)
{
    const char *d = strrchr(n, '.');
    if (!d) return -1;
    for (size_t i = 0; i < sizeof MEDIA / sizeof *MEDIA; i++)
        if (!strcasecmp(d, MEDIA[i].ext)) return (int)i;
    return -1;
}
static int media_kind(const char *n)
{
    int i = media_idx(n);
    return i < 0 ? 0 : MEDIA[i].kind;
}
static int mask_ok(const char *n, int mask)
{
    int k = media_kind(n);
    return k && (mask & (1 << (k - 1)));
}
/* Filter= from the TiVo, e.g. folder, audio or image types: which kinds to list */
static int filter_mask(const char *f)
{
    if (!f || !*f) return 7;
    int m = 0;
    if (strstr(f, "video") || strstr(f, "*/*")) m |= 1;
    if (strstr(f, "audio") || strstr(f, "*/*")) m |= 2;
    if (strstr(f, "image") || strstr(f, "*/*")) m |= 4;
    return m ? m : 7;
}
static const char *qparam(const char *q, const char *key, char *out, size_t on)
{
    size_t kl = strlen(key);
    for (const char *p = q; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t l = strcspn(v, "&");
            snprintf(out, on, "%.*s", (int)(l < on - 1 ? l : on - 1), v);
            urldec(out);
            return out;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return NULL;
}

typedef struct {
    char name[256];
    int dir;
    uint64_t size;
    time_t mtime;
} hent;
static int hent_cmp(const void *a, const void *b)
{
    const hent *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}
static int list_dir(const char *path, int mask, hent **out, int *n)
{
    *out = NULL;
    *n = 0;
#ifdef _WIN32
    char pat[1100];
    snprintf(pat, sizeof pat, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int cap = 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        int dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!dir && !mask_ok(fd.cFileName, mask)) continue;
        if (*n == cap) {
            cap = cap ? cap * 2 : 64;
            *out = tt_xrealloc(*out, (size_t)cap * sizeof **out);
        }
        hent *e = &(*out)[(*n)++];
        snprintf(e->name, sizeof e->name, "%s", fd.cFileName);
        e->dir = dir;
        e->size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e->mtime = (time_t)((((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime) /
                             10000000ULL) -
                            11644473600ULL);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *de;
    int cap = 0;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[2200];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, de->d_name);
        if (stat(full, &st)) continue;
        int dir = S_ISDIR(st.st_mode);
        if (!dir && !mask_ok(de->d_name, mask)) continue;
        if (*n == cap) {
            cap = cap ? cap * 2 : 64;
            *out = tt_xrealloc(*out, (size_t)cap * sizeof **out);
        }
        hent *e = &(*out)[(*n)++];
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        e->dir = dir;
        e->size = (uint64_t)st.st_size;
        e->mtime = st.st_mtime;
    }
    closedir(d);
#endif
    if (*n) qsort(*out, (size_t)*n, sizeof **out, hent_cmp);
    return 0;
}

/* snprintf that reports what was actually stored, so a truncated item can never push the write offset past the buffer
 */
static size_t xadd(char *dst, size_t room, const char *fmt, ...)
{
    if (room < 2) return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(dst, room, fmt, ap);
    va_end(ap);
    if (r < 0) return 0;
    return (size_t)r >= room ? room - 1 : (size_t)r;
}

static void hmo_container(hmo *h, sock_t c, const char *container, const char *q, const char *hostport)
{
    char rel[1024] = "", tmp[64];
    snprintf(rel, sizeof rel, "%s", container);
    if (!path_ok(rel)) {
        h_send(c, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 66);
        return;
    }
    while (rel[0] == '/')
        memmove(rel, rel + 1, strlen(rel));
    char full[2200];
    snprintf(full, sizeof full, "%s%s%s", h->root, rel[0] ? "/" : "", rel);
    hent *ents;
    int n;
    char filt[200];
    qparam(q, "Filter", filt, sizeof filt);
    if (list_dir(full, filter_mask(strstr(q, "Filter=") ? filt : NULL), &ents, &n)) {
        h_send(c, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 64);
        return;
    }
    int start = qparam(q, "AnchorOffset", tmp, sizeof tmp) ? atoi(tmp) : 0,
        count = qparam(q, "ItemCount", tmp, sizeof tmp) ? atoi(tmp) : 50;
    if (start < 0) start = 0;
    if (count <= 0 || count > 500) count = 50;
    if (start > n) start = n;
    int end = start + count > n ? n : start + count;
    size_t cap = 4096 + (size_t)(end - start) * 1800;
    char *x = malloc(cap);
    size_t o = 0;
    if (!x) {
        free(ents);
        h_send(c, "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 76);
        return;
    }
    char title[300];
    xml_esc(rel[0] ? rel : h->name, title, sizeof title);
    o += xadd(
        x + o, cap - o,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<TiVoContainer><Details><Title>%s</Title><ContentType>x-tivo-container/folder</ContentType>"
        "<SourceFormat>x-tivo-container/folder</SourceFormat><TotalItems>%d</TotalItems></Details><ItemStart>%d</ItemStart><ItemCount>%d</ItemCount>\n",
        title, n, start, end - start);
    for (int i = start; i < end; i++) {
        char nm[600], enc[1400], sub[1100], t[400];
        snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", ents[i].name);
        urlenc(sub, enc, sizeof enc);
        char base[300];
        snprintf(base, sizeof base, "%s", ents[i].name);
        if (!ents[i].dir) {
            char *d = strrchr(base, '.');
            if (d) *d = 0;
        }
        xml_esc(base, nm, sizeof nm);
        if (ents[i].dir) {
            o += xadd(
                x + o, cap - o,
                "<Item><Details><Title>%s</Title><ContentType>x-tivo-container/folder</ContentType><SourceFormat>x-tivo-container/folder</SourceFormat></Details>"
                "<Links><Content><Url>/TiVoConnect?Command=QueryContainer&amp;Container=/%s</Url><ContentType>x-tivo-container/folder</ContentType></Content></Links></Item>\n",
                nm, enc);
        } else {
            snprintf(t, sizeof t, "%lx", (unsigned long)ents[i].mtime);
            int mi = media_idx(ents[i].name);
            const char *mime = MEDIA[mi].mime;
            const char *src = MEDIA[mi].kind == 1 ? "video/mpeg" : mime;
            o += xadd(
                x + o, cap - o,
                "<Item><Details><Title>%s</Title><ContentType>%s</ContentType><SourceFormat>%s</SourceFormat><SourceSize>%llu</SourceSize>"
                "<CaptureDate>0x%s</CaptureDate></Details><Links><Content><ContentType>%s</ContentType><Url>http://%s/files/%s</Url></Content></Links></Item>\n",
                nm, mime, src, (unsigned long long)ents[i].size, t, mime, hostport, enc);
        }
    }
    if (!rel[0] && strstr(q, "hme"))
        o += xadd(
            x + o, cap - o,
            "<Item><Details><ContentType>application/x-hme</ContentType><SourceFormat>x-container/folder</SourceFormat><Title>TiVoTool Player</Title></Details>"
            "<Links><Content><ContentType>application/x-hme</ContentType><Url>/hme/player</Url></Content></Links></Item>\n");
    o += xadd(x + o, cap - o, "</TiVoContainer>");
    char hd[256];
    int hl =
        snprintf(hd, sizeof hd,
                 "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", o);
    h_send(c, hd, (size_t)hl);
    h_send(c, x, o);
    free(x);
    free(ents);
}

static void hmo_file(hmo *h, sock_t c, const char *rel, const char *range)
{
    if (!path_ok(rel)) {
        h_send(c, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 66);
        return;
    }
    char full[2200];
    snprintf(full, sizeof full, "%s/%s", h->root, rel);
    FILE *f = fopen(full, "rb");
    int mi = media_idx(rel);
    if (!f || mi < 0) {
        if (f) fclose(f);
        h_send(c, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 64);
        return;
    }
    FSEEK64(f, 0, SEEK_END);
    long long size = FTELL64(f), from = 0, to = size - 1;
    if (size < 0) {
        fclose(f);
        h_send(c, "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 76);
        return;
    }
    if (range && !strncmp(range, "bytes=", 6)) {
        from = atoll(range + 6);
        const char *d = strchr(range, '-');
        if (d && d[1]) to = atoll(d + 1);
        if (from < 0 || from >= size) {
            fclose(f);
            h_send(c, "HTTP/1.1 416 Range Not Satisfiable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 76);
            return;
        }
        if (to >= size) to = size - 1;
        if (to < from) {
            fclose(f);
            h_send(c, "HTTP/1.1 416 Range Not Satisfiable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 76);
            return;
        }
    }
    char hd[400];
    int hl =
        range
            ? snprintf(
                  hd, sizeof hd,
                  "HTTP/1.1 206 Partial Content\r\nContent-Type: %s\r\nContent-Range: bytes %lld-%lld/%lld\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\nConnection: close\r\n\r\n",
                  MEDIA[mi].mime, from, to, size, to - from + 1)
            : snprintf(
                  hd, sizeof hd,
                  "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\nConnection: close\r\n\r\n",
                  MEDIA[mi].mime, size);
    h_send(c, hd, (size_t)hl);
    FSEEK64(f, from, SEEK_SET);
    char *buf = malloc(1 << 20);
    if (!buf) {
        fclose(f);
        return;
    }
    long long left = to - from + 1;
    while (left > 0 && !*h->stop) {
        size_t r = fread(buf, 1, left < (1 << 20) ? (size_t)left : (1 << 20), f);
        if (r == 0 || h_send(c, buf, r)) break;
        left -= (long long)r;
    }
    free(buf);
    fclose(f);
}

/* ------------------------------------------------------------------------- HME player app
 * A small TiVo HME (Home Media Extensions) application: the TiVo opens http://host:port/hme/player, the connection
 * turns into the binary HME stream ("SBTV" handshake, chunked commands and events; layout from hmeforpython/the HME
 * SDK), and the app tells the TiVo to play the shared videos as a stream resource, with play/pause/skip from the TiVo
 * remote. */
typedef struct {
    uint8_t b[4096];
    size_t n;
} hbuf;
static void hb_vuint(hbuf *x, uint64_t v)
{
    while (v > 0x7f) {
        x->b[x->n++] = (uint8_t)(v & 0x7f);
        v >>= 7;
    }
    x->b[x->n++] = (uint8_t)(v | 0x80);
}
static void hb_vint(hbuf *x, int64_t v)
{
    int neg = v < 0;
    if (neg) v = -v;
    while (v > 0x3f) {
        x->b[x->n++] = (uint8_t)(v & 0x7f);
        v >>= 7;
    }
    if (neg) v |= 0x40;
    x->b[x->n++] = (uint8_t)(v | 0x80);
}
static void hb_str(hbuf *x, const char *s)
{
    size_t l = strlen(s);
    hb_vuint(x, l);
    memcpy(x->b + x->n, s, l);
    x->n += l;
}
static void hb_float(hbuf *x, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    x->b[x->n++] = (uint8_t)(u >> 24);
    x->b[x->n++] = (uint8_t)(u >> 16);
    x->b[x->n++] = (uint8_t)(u >> 8);
    x->b[x->n++] = (uint8_t)u;
}
static int hb_send(sock_t c, const hbuf *x)
{
    uint8_t hd[2] = {(uint8_t)(x->n >> 8), (uint8_t)x->n};
    if (h_send(c, hd, 2) || h_send(c, x->b, x->n)) return -1;
    return h_send(c, "\0\0", 2);
}
static void hb_cmd(hbuf *x, int cmd, int id)
{
    x->n = 0;
    hb_vint(x, cmd);
    hb_vint(x, id);
}
static int hme_recv(sock_t c, uint8_t *b, size_t n)
{
    while (n) {
        int r = (int)recv(c, (char *)b, (int)n, 0);
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}
/* one chunked event; returns its length or -1 */
static int hme_event(sock_t c, uint8_t *out, size_t on)
{
    size_t tot = 0;
    for (;;) {
        uint8_t l2[2];
        if (hme_recv(c, l2, 2)) return -1;
        size_t l = (size_t)(l2[0] << 8 | l2[1]);
        if (!l) return (int)tot;
        if (tot + l > on) return -1;
        if (hme_recv(c, out + tot, l)) return -1;
        tot += l;
    }
}
static int64_t he_vint(const uint8_t *b, size_t n, size_t *o)
{
    int64_t v = 0;
    int sh = 0;
    uint8_t ch = 0;
    while (*o < n) {
        ch = b[(*o)++];
        if (ch & 0x80) break;
        if (sh < 56) v += (int64_t)ch << sh;
        sh += 7;
    }
    if (sh < 57) v += (int64_t)(ch & 0x3f) << sh;
    return (ch & 0x40) ? -v : v;
}
#define HME_STREAM_BASE 2048
#define HME_ROWS        10
enum { C_BG = 3000, C_FG, C_HI, F_MAIN, V_TITLE = 3100, V_ROW0 = 3110, V_SUB = 3200 };
/* ---- subtitles (.srt next to the video) and resume positions (.tivotool-resume in the shared folder) */
typedef struct {
    uint32_t a, b;
    char *t;
} cue;
static int64_t now_ms(void)
{
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}
static int srt_time(const char *p, uint32_t *ms)
{
    int h, m, s2, x;
    if (sscanf(p, "%d:%d:%d%*[,.]%d", &h, &m, &s2, &x) != 4) return -1;
    *ms = (uint32_t)(((h * 60 + m) * 60 + s2) * 1000 + x);
    return 0;
}
static int srt_load(const char *videopath, cue **out)
{
    char path[2300];
    snprintf(path, sizeof path, "%s", videopath);
    char *d = strrchr(path, '.');
    if (!d) return 0;
    snprintf(d, sizeof path - (size_t)(d - path), ".srt");
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(d, sizeof path - (size_t)(d - path), ".SRT");
        f = fopen(path, "rb");
    }
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (8 << 20)) {
        fclose(f);
        return 0;
    }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return 0;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    cue *c = NULL;
    int n = 0, cap = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *arrow = strstr(line, "-->");
        if (arrow) {
            uint32_t a, b;
            if (!srt_time(line, &a) && !srt_time(arrow + 3, &b)) {
                char text[1024] = "";
                size_t tl = 0;
                line = nl ? nl + 1 : NULL;
                while (line && *line) { /* text lines up to the blank one */
                    nl = strchr(line, '\n');
                    if (nl) *nl = 0;
                    size_t ll = strlen(line);
                    while (ll && (line[ll - 1] == '\r'))
                        line[--ll] = 0;
                    if (!ll) {
                        line = nl ? nl + 1 : NULL;
                        break;
                    }
                    if (tl + ll + 2 < sizeof text) {
                        memcpy(text + tl, line, ll);
                        tl += ll;
                        text[tl++] = '\n';
                    }
                    line = nl ? nl + 1 : NULL;
                }
                if (tl) text[tl - 1] = 0;
                /* strip <i> style tags */
                char clean[1024];
                size_t k = 0;
                int tag = 0;
                for (const char *q = text; *q && k + 1 < sizeof clean; q++) {
                    if (*q == '<')
                        tag = 1;
                    else if (*q == '>')
                        tag = 0;
                    else if (!tag)
                        clean[k++] = *q;
                }
                clean[k] = 0;
                if (n == cap) {
                    cap = cap ? cap * 2 : 256;
                    c = tt_xrealloc(c, (size_t)cap * sizeof *c);
                }
                c[n].a = a;
                c[n].b = b;
                c[n].t = strdup(clean);
                n++;
                continue;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    *out = c;
    return n;
}
static int cue_at(const cue *c, int n, int64_t ms)
{
    for (int i = 0; i < n; i++)
        if (ms >= (int64_t)c[i].a && ms < (int64_t)c[i].b) return i;
    return -1;
}
static void resume_path(const hmo *h, char *o, size_t n)
{
    snprintf(o, n, "%s/.tivotool-resume", h->root);
}
static int64_t resume_get(const hmo *h, const char *rel)
{
    char p[1200];
    resume_path(h, p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char line[2300];
    int64_t ms = 0;
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(tab + 1, rel)) {
            *tab = 0;
            ms = atoll(line);
        }
    }
    fclose(f);
    return ms;
}
static void resume_put(const hmo *h, const char *rel, int64_t ms) /* ms <= 0 forgets the entry */
{
    char p[1200], tmp[1300];
    resume_path(h, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *in = fopen(p, "r"), *out = fopen(tmp, "w");
    if (!out) {
        if (in) fclose(in);
        return;
    }
    char line[2300];
    if (in) {
        while (fgets(line, sizeof line, in)) {
            char cp[2300];
            snprintf(cp, sizeof cp, "%s", line);
            cp[strcspn(cp, "\r\n")] = 0;
            char *tab = strchr(cp, '\t');
            if (tab && !strcmp(tab + 1, rel)) continue;
            fputs(line, out);
        }
        fclose(in);
    }
    if (ms > 0) fprintf(out, "%lld\t%s\n", (long long)ms, rel);
    fclose(out);
    remove(p);
    rename(tmp, p);
}
static uint64_t he_vuint(const uint8_t *b, size_t n, size_t *o)
{
    uint64_t v = 0;
    int sh = 0;
    uint8_t ch = 0;
    while (*o < n) {
        ch = b[(*o)++];
        if (ch & 0x80) break;
        if (sh < 64) v += (uint64_t)ch << sh;
        sh += 7;
    }
    return sh < 64 ? v + ((uint64_t)(ch & 0x7f) << sh) : v;
}
static int he_string(const uint8_t *b, size_t n, size_t *o, char *out, size_t on)
{
    uint64_t l = he_vuint(b, n, o);
    if (l > n - *o) return -1; /* this way round, so a huge length can't wrap */
    snprintf(out, on, "%.*s", (int)(l < on - 1 ? l : on - 1), (const char *)b + *o);
    *o += (size_t)l;
    return 0;
}
static int hme_wait(sock_t c, int ms)
{
    fd_set fs;
    FD_ZERO(&fs);
    FD_SET(c, &fs);
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    return select((int)c + 1, &fs, NULL, NULL, &tv) > 0;
}

static void hme_stream(sock_t c, const char *hostport, const char *rel, int id)
{
    char enc[1400], url[1600];
    hbuf x;
    urlenc(rel, enc, sizeof enc);
    snprintf(url, sizeof url, "http://%s/files/%s", hostport, enc);
    hb_cmd(&x, 26, id);
    hb_str(&x, url);
    hb_str(&x, "video/mpeg");
    x.b[x.n++] = 1;
    x.b[x.n++] = 0x80; /* ADD_STREAM: url, mime, play, empty params dict */
    hb_send(c, &x);
    hb_cmd(&x, 8, 2);
    hb_vint(&x, id);
    hb_vint(&x, 0);
    hb_send(c, &x); /* root view shows the stream */
}
static void hme_color(sock_t c, int id, uint32_t argb)
{
    hbuf x;
    hb_cmd(&x, 20, id);
    x.b[x.n++] = (uint8_t)(argb >> 24);
    x.b[x.n++] = (uint8_t)(argb >> 16);
    x.b[x.n++] = (uint8_t)(argb >> 8);
    x.b[x.n++] = (uint8_t)argb;
    hb_send(c, &x);
}
static void hme_text_f(sock_t c, int view, int *tid, const char *txt, int color, int flags)
{
    hbuf x;
    int id = (*tid)++;
    hb_cmd(&x, 23, id);
    hb_vint(&x, F_MAIN);
    hb_vint(&x, color);
    hb_str(&x, txt);
    hb_send(c, &x); /* ADD_TEXT: font, color, text */
    hb_cmd(&x, 8, view);
    hb_vint(&x, id);
    hb_vint(&x, flags);
    hb_send(c, &x);
}
static void hme_text(sock_t c, int view, int *tid, const char *txt, int color)
{
    hme_text_f(c, view, tid, txt, color, 1);
} /* left-aligned */
typedef struct {
    char name[256];
    int dir;
} hitem;
static int hme_load(hmo *h, const char *rel, hitem *out, int max)
{
    char full[2200];
    hent *e;
    int cnt, n = 0;
    snprintf(full, sizeof full, "%s%s%s", h->root, rel[0] ? "/" : "", rel);
    if (list_dir(full, 1, &e, &cnt)) return 0;
    for (int i = 0; i < cnt && n < max; i++) {
        snprintf(out[n].name, sizeof out[n].name, "%s", e[i].name);
        out[n].dir = e[i].dir;
        n++;
    }
    free(e);
    return n;
}
static void hme_menu(sock_t c, const char *rel, const hitem *it, int n, int sel, int *tid, const char *name)
{
    char t[300];
    int top = sel - sel % HME_ROWS;
    snprintf(t, sizeof t, "%s%s%s", name, rel[0] ? " / " : "", rel);
    hme_text(c, V_TITLE, tid, t, C_HI);
    for (int r = 0; r < HME_ROWS; r++) {
        int i = top + r;
        if (i < n) {
            snprintf(t, sizeof t, "%s%s", it[i].dir ? "[ " : "", it[i].name);
            if (it[i].dir)
                strncat(t, " ]", sizeof t - strlen(t) - 1);
            else {
                char *d = strrchr(t, '.');
                if (d) *d = 0;
            }
            hme_text(c, V_ROW0 + r, tid, t, i == sel ? C_HI : C_FG);
        } else
            hme_text(c, V_ROW0 + r, tid, " ", C_FG);
    }
}
typedef struct {
    int on;             /* a video is playing */
    int id;             /* its stream resource */
    char rel[1100];     /* path relative to the share */
    int64_t base, wall; /* playback clock: position at wall time, advanced at speed */
    float speed;
    cue *cues;
    int ncues, shown; /* subtitles and the cue on screen (-1 none, -2 nothing drawn yet) */
    int subs;         /* subtitles switched on */
    int64_t saved;    /* wall time of the last resume save */
} hplay;
static int64_t hp_pos(const hplay *p)
{
    return p->base + (int64_t)((now_ms() - p->wall) * p->speed);
}
static void hp_set(hplay *p, int64_t pos, float speed)
{
    p->base = pos;
    p->wall = now_ms();
    p->speed = speed;
}
static void hp_sub(sock_t c, hplay *p, int *tid)
{
    int want = p->subs && p->on && p->ncues ? cue_at(p->cues, p->ncues, hp_pos(p)) : -1;
    if (want == p->shown) return;
    p->shown = want;
    hme_text_f(c, V_SUB, tid, want >= 0 ? p->cues[want].t : " ", C_FG, 0x122); /* centred, wrapped */
}
static void hp_begin(hmo *h, sock_t c, hplay *p, const char *hostport, const char *rel, int id, int *tid)
{
    hbuf x;
    char full[2300];
    free(p->cues);
    memset(p, 0, sizeof *p); /* keeps nothing from the last video */
    p->on = 1;
    p->id = id;
    p->speed = 1.0f;
    p->shown = -2;
    p->subs = 1;
    snprintf(p->rel, sizeof p->rel, "%s", rel);
    snprintf(full, sizeof full, "%s/%s", h->root, rel);
    p->ncues = srt_load(full, &p->cues);
    hme_stream(c, hostport, rel, id);
    int64_t r = resume_get(h, rel);
    if (r > 5000) {
        hb_cmd(&x, 41, id);
        hb_vint(&x, r);
        hb_send(c, &x);
        hp_set(p, r, 1.0f);
    } /* resume where it stopped */
    else
        hp_set(p, 0, 1.0f);
    hb_cmd(&x, 6, V_SUB);
    x.b[x.n++] = 1;
    hb_vint(&x, 0);
    hb_send(c, &x);
    hp_sub(c, p, tid);
    p->saved = now_ms();
}
static void hp_end(hmo *h, hplay *p, int finished) /* remember (or forget, at the end) the position, free the cues */
{
    if (!p->on) return;
    int64_t pos = hp_pos(p);
    resume_put(h, p->rel, finished || pos < 5000 ? 0 : pos);
    for (int i = 0; i < p->ncues; i++)
        free(p->cues[i].t);
    free(p->cues);
    p->cues = NULL;
    p->ncues = 0;
    p->on = 0;
}
static void hme_session(hmo *h, sock_t c, const char *hostport)
{
    /* one list per connection: each has its own thread, and two TiVos may browse at once */
    hitem *items = calloc(1024, sizeof *items);
    if (!items) return;
    char rel[1024] = "";
    int n = hme_load(h, rel, items, 1024), sel = 0, tid = 4000;
    struct timeval tv = {3600, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
    h_send(c, "HTTP/1.1 200 OK\r\nContent-Type: application/x-hme\r\nConnection: close\r\n\r\n", 71);
    h_send(c, "SBTV\0\0\0\x31", 8); /* protocol 0.49 */
    uint8_t ans[8];
    if (hme_recv(c, ans, 8) || memcmp(ans, "SBTV", 4)) {
        free(items);
        return;
    }
    hbuf x;
    hme_color(c, C_BG, 0xFF101018u);
    hme_color(c, C_FG, 0xFFFFFFFFu);
    hme_color(c, C_HI, 0xFFFFC800u);
    hb_cmd(&x, 22, F_MAIN);
    hb_vint(&x, 10);
    hb_vint(&x, 0);
    hb_float(&x, 26.0f);
    hb_vint(&x, 0);
    hb_send(c, &x); /* ADD_FONT: default TTF, plain, 26 */
    hb_cmd(&x, 8, 2);
    hb_vint(&x, C_BG);
    hb_vint(&x, 0);
    hb_send(c, &x); /* root view: dark background */
    hb_cmd(&x, 1, V_TITLE);
    hb_vint(&x, 2);
    hb_vint(&x, 40);
    hb_vint(&x, 20);
    hb_vint(&x, 560);
    hb_vint(&x, 36);
    x.b[x.n++] = 1;
    hb_send(c, &x);
    for (int r = 0; r < HME_ROWS; r++) {
        hb_cmd(&x, 1, V_ROW0 + r);
        hb_vint(&x, 2);
        hb_vint(&x, 40);
        hb_vint(&x, 70 + r * 38);
        hb_vint(&x, 560);
        hb_vint(&x, 34);
        x.b[x.n++] = 1;
        hb_send(c, &x);
    }
    hb_cmd(&x, 1, V_SUB);
    hb_vint(&x, 2);
    hb_vint(&x, 40);
    hb_vint(&x, 380);
    hb_vint(&x, 560);
    hb_vint(&x, 80);
    x.b[x.n++] = 0;
    hb_send(c, &x); /* subtitle band, hidden */
    hb_cmd(&x, 6, 2);
    x.b[x.n++] = 1;
    hb_vint(&x, 0);
    hb_send(c, &x); /* root view visible */
    hme_menu(c, rel, items, n, sel, &tid, h->name);
    int sid = HME_STREAM_BASE, cur = -1; /* cur: index in items of the playing video */
    hplay pl;
    memset(&pl, 0, sizeof pl);
    uint8_t ev[4096];
    while (!*h->stop) {
        if (!hme_wait(c, 250)) { /* idle tick: subtitles follow the clock, position saved every 10 s */
            if (pl.on) {
                hp_sub(c, &pl, &tid);
                if (now_ms() - pl.saved > 10000) {
                    resume_put(h, pl.rel, hp_pos(&pl) > 5000 ? hp_pos(&pl) : 0);
                    pl.saved = now_ms();
                }
            }
            continue;
        }
        int l = hme_event(c, ev, sizeof ev);
        if (l < 0) break;
        size_t o = 0;
        int64_t evn = he_vint(ev, (size_t)l, &o);
        int64_t res = he_vint(ev, (size_t)l, &o);
        int next = 0, back = 0, redraw = 0, quit = 0, finished = 0; /* next: +1/-1 video; back: leave playback */
        if (evn == 4) {                                             /* key */
            int64_t act = he_vint(ev, (size_t)l, &o), key = he_vint(ev, (size_t)l, &o);
            if (act == 1 || act == 2) {
                if (cur < 0) { /* browsing */
                    if (key == 2 && n) {
                        sel = (sel + n - 1) % n;
                        redraw = 1;
                    } else if (key == 3 && n) {
                        sel = (sel + 1) % n;
                        redraw = 1;
                    } else if (act == 1 && (key == 6 || key == 5 || key == 7) && n) {
                        if (items[sel].dir) {
                            size_t rl = strlen(rel);
                            snprintf(rel + rl, sizeof rel - rl, "%s%s", rl ? "/" : "", items[sel].name);
                            n = hme_load(h, rel, items, 1024);
                            sel = 0;
                            redraw = 1;
                        } else {
                            cur = sel;
                            sid++;
                            hb_cmd(&x, 6, 2);
                            x.b[x.n++] = 1;
                            hb_vint(&x, 0);
                            hb_send(c, &x);
                            for (int r = 0; r <= HME_ROWS; r++) {
                                hb_cmd(&x, 6, r ? V_ROW0 + r - 1 : V_TITLE);
                                x.b[x.n++] = 0;
                                hb_vint(&x, 0);
                                hb_send(c, &x);
                            }
                            char full[1100];
                            snprintf(full, sizeof full, "%s%s%s", rel, rel[0] ? "/" : "", items[cur].name);
                            hp_begin(h, c, &pl, hostport, full, sid, &tid);
                        }
                    } else if (act == 1 && (key == 4 || key == 28)) {
                        char *sl = strrchr(rel, '/');
                        if (rel[0]) {
                            if (sl)
                                *sl = 0;
                            else
                                rel[0] = 0;
                            n = hme_load(h, rel, items, 1024);
                            sel = 0;
                            redraw = 1;
                        } else
                            quit = 1;
                    }
                } else if (act == 1)
                    switch (key) { /* playing */
                    case 7:
                        hb_cmd(&x, 42, sid);
                        hb_float(&x, 1.0f);
                        hb_send(c, &x);
                        hp_set(&pl, hp_pos(&pl), 1.0f);
                        break;
                    case 8:
                        hb_cmd(&x, 42, sid);
                        hb_float(&x, 0.0f);
                        hb_send(c, &x);
                        hp_set(&pl, hp_pos(&pl), 0.0f);
                        break;
                    case 6: {
                        float ns = pl.speed == 0.0f ? 1.0f : 0.0f;
                        hb_cmd(&x, 42, sid);
                        hb_float(&x, ns);
                        hb_send(c, &x);
                        hp_set(&pl, hp_pos(&pl), ns);
                        break;
                    }
                    case 11:
                        hb_cmd(&x, 42, sid);
                        hb_float(&x, 3.0f);
                        hb_send(c, &x);
                        hp_set(&pl, hp_pos(&pl), 3.0f);
                        break;
                    case 10:
                        hb_cmd(&x, 42, sid);
                        hb_float(&x, -3.0f);
                        hb_send(c, &x);
                        hp_set(&pl, hp_pos(&pl), -3.0f);
                        break;
                    case 25:
                        pl.subs = !pl.subs;
                        pl.shown = -2;
                        hp_sub(c, &pl, &tid);
                        break; /* info: subtitles on/off */
                    case 13:
                        next = 1;
                        break;
                    case 12:
                        next = -1;
                        break;
                    case 28:
                    case 4:
                        back = 1;
                        break;
                    default:
                        break;
                    }
            }
        } else if (evn == 5) {
            hb_cmd(&x, 60, 1);
            x.b[x.n++] = 0;
            hb_send(c, &x);
        } else if (evn == 8) { /* resolution info: keep the current one */
            int64_t fc = he_vint(ev, (size_t)l, &o), r[4];
            for (int i = 0; i < 4; i++)
                r[i] = he_vint(ev, (size_t)l, &o);
            (void)fc;
            hb_cmd(&x, 62, 1);
            for (int i = 0; i < 4; i++)
                hb_vint(&x, r[i]);
            hb_send(c, &x);
        } else if (evn == 3 && res == sid && cur >= 0) { /* stream status */
            int64_t st = he_vint(ev, (size_t)l, &o), cnt = he_vint(ev, (size_t)l, &o);
            for (int64_t i = 0; i < cnt && o < (size_t)l;
                 i++) { /* key/value strings: a position, if the TiVo reports one, corrects the clock */
                char k[48], v[96];
                if (he_string(ev, (size_t)l, &o, k, sizeof k) || he_string(ev, (size_t)l, &o, v, sizeof v)) break;
                if (!strcasecmp(k, "position") || !strcasecmp(k, "pos")) hp_set(&pl, atoll(v), pl.speed);
            }
            if (st == 9 || st == 11) {
                next = 1;
                finished = 1;
            }
        }
        if (quit) {
            hb_cmd(&x, 40, 1);
            x.b[x.n++] = 0;
            hb_send(c, &x);
            break;
        }
        if (next && cur >= 0) { /* next or previous video in this folder */
            int k = cur, tries = 0;
            do {
                k = (k + next + n) % n;
                tries++;
            } while (items[k].dir && tries <= n);
            hp_end(h, &pl, finished);
            hb_cmd(&x, 46, sid);
            hb_send(c, &x);
            cur = k;
            sel = k;
            sid++;
            char full[1100];
            snprintf(full, sizeof full, "%s%s%s", rel, rel[0] ? "/" : "", items[cur].name);
            hp_begin(h, c, &pl, hostport, full, sid, &tid);
        }
        if (back) { /* stop playback, show the menu again */
            hp_end(h, &pl, 0);
            hb_cmd(&x, 6, V_SUB);
            x.b[x.n++] = 0;
            hb_vint(&x, 0);
            hb_send(c, &x);
            hb_cmd(&x, 46, sid);
            hb_send(c, &x);
            hb_cmd(&x, 8, 2);
            hb_vint(&x, C_BG);
            hb_vint(&x, 0);
            hb_send(c, &x);
            for (int r = 0; r <= HME_ROWS; r++) {
                hb_cmd(&x, 6, r ? V_ROW0 + r - 1 : V_TITLE);
                x.b[x.n++] = 1;
                hb_vint(&x, 0);
                hb_send(c, &x);
            }
            cur = -1;
            redraw = 1;
        }
        if (redraw) hme_menu(c, rel, items, n, sel, &tid, h->name);
    }
    hp_end(h, &pl, 0); /* the TiVo left mid-video: keep the position */
    free(items);
}

/* announce and answer for _tivo-hme._tcp so the app shows up in the TiVo's list of HME applications */
static void put_rr(uint8_t *p, size_t *o, const char *name, int type, const uint8_t *rd, size_t rl)
{
    dn_put(p, o, name);
    p[(*o)++] = (uint8_t)(type >> 8);
    p[(*o)++] = (uint8_t)type;
    p[(*o)++] = 0x80;
    p[(*o)++] = 1; /* class IN, cache flush */
    p[(*o)++] = 0;
    p[(*o)++] = 0;
    p[(*o)++] = 0;
    p[(*o)++] = 120;
    p[(*o)++] = (uint8_t)(rl >> 8);
    p[(*o)++] = (uint8_t)rl;
    memcpy(p + *o, rd, rl);
    *o += rl;
}
static size_t hme_mdns_packet(const hmo *h, uint8_t *p)
{
    char inst[200], hostn[100], nm[64];
    snprintf(nm, sizeof nm, "%s", h->name);
    for (char *q = nm; *q; q++)
        if (*q == '.') *q = '-';
    snprintf(inst, sizeof inst, "%s player._tivo-hme._tcp.local", nm);
    snprintf(hostn, sizeof hostn, "tivotool-%s.local", h->uuid + 24);
    size_t o = 12;
    memset(p, 0, 12);
    p[2] = 0x84;
    p[7] = 4;
    uint8_t rd[256];
    size_t rl = 0;
    dn_put(rd, &rl, inst);
    put_rr(p, &o, "_tivo-hme._tcp.local", 12, rd, rl);
    rl = 0;
    rd[rl++] = 0;
    rd[rl++] = 0;
    rd[rl++] = 0;
    rd[rl++] = 0;
    rd[rl++] = (uint8_t)(h->port >> 8);
    rd[rl++] = (uint8_t)h->port;
    dn_put(rd, &rl, hostn);
    put_rr(p, &o, inst, 33, rd, rl);
    rl = 0;
    const char *t1 = "path=/hme/player", *t2 = "version=0.49";
    rd[rl++] = (uint8_t)strlen(t1);
    memcpy(rd + rl, t1, strlen(t1));
    rl += strlen(t1);
    rd[rl++] = (uint8_t)strlen(t2);
    memcpy(rd + rl, t2, strlen(t2));
    rl += strlen(t2);
    put_rr(p, &o, inst, 16, rd, rl);
    struct in_addr ia;
    inet_pton(AF_INET, h->host, &ia);
    put_rr(p, &o, hostn, 1, (const uint8_t *)&ia, 4);
    return o;
}
static THREAD_RET mdns_thread(void *a)
{
    hmo *h = a;
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return 0;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#ifdef SO_REUSEPORT
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char *)&on, sizeof on);
#endif
    struct sockaddr_in me = {0}, mc = {0};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    me.sin_port = htons(5353);
    mc.sin_family = AF_INET;
    mc.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &mc.sin_addr);
    if (bind(s, (struct sockaddr *)&me, sizeof me)) {
        CLOSESOCK(s);
        return 0;
    }
    struct ip_mreq mr;
    mr.imr_multiaddr = mc.sin_addr;
    mr.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&mr, sizeof mr);
    uint8_t pk[1024];
    size_t pl = hme_mdns_packet(h, pk);
    time_t last = 0;
    while (!*h->stop) {
        if (time(NULL) - last >= 60) {
            sendto(s, (const char *)pk, (int)pl, 0, (struct sockaddr *)&mc, sizeof mc);
            last = time(NULL);
        }
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(s, &fs);
        struct timeval tv = {0, 300000};
        if (select((int)s + 1, &fs, NULL, NULL, &tv) <= 0) continue;
        uint8_t b[1500];
        int r = (int)recvfrom(s, (char *)b, sizeof b, 0, NULL, NULL);
        if (r < 12 || (b[2] & 0x80) || !(b[4] << 8 | b[5])) continue;
        char q[256];
        size_t nx;
        if (!dn_name(b, (size_t)r, 12, q, sizeof q, &nx) && !strcasecmp(q, "_tivo-hme._tcp.local"))
            sendto(s, (const char *)pk, (int)pl, 0, (struct sockaddr *)&mc, sizeof mc);
    }
    CLOSESOCK(s);
    return 0;
}

typedef struct {
    hmo *h;
    sock_t c;
    char peer[64];
} hconn;
static THREAD_RET conn_thread(void *a)
{
    hconn *k = a;
    hmo *h = k->h;
    sock_t c = k->c;
    char req[4096];
    int n = 0;
    struct timeval tv = {15, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
    while (n < (int)sizeof req - 1) {
        int r = (int)recv(c, req + n, (int)sizeof req - 1 - n, 0);
        if (r <= 0) break;
        n += r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = 0;
    char path[2000] = "";
    if (sscanf(req, "GET %1999s", path) != 1 && sscanf(req, "HEAD %1999s", path) != 1) {
        h_send(c, "HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 73);
        goto done;
    }
    char hostport[128] = "";
    const char *hp = strcasestr(req, "\r\nHost:");
    if (hp) {
        hp += 7;
        while (*hp == ' ')
            hp++;
        snprintf(hostport, sizeof hostport, "%.*s", (int)strcspn(hp, "\r\n"), hp);
    } else
        snprintf(hostport, sizeof hostport, "%s:%d", h->host, h->port);
    const char *rg = strcasestr(req, "\r\nRange:");
    char range[64] = "";
    if (rg) {
        rg += 8;
        while (*rg == ' ')
            rg++;
        snprintf(range, sizeof range, "%.*s", (int)strcspn(rg, "\r\n"), rg);
    }
    if (!strncmp(path, "/TiVoConnect?", 13)) {
        const char *q = path + 13;
        char cmd[64] = "", cont[1024] = "/";
        qparam(q, "Command", cmd, sizeof cmd);
        qparam(q, "Container", cont, sizeof cont);
        if (!strcmp(cmd, "QueryServer")) {
            char x[800];
            int l = snprintf(
                x, sizeof x,
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<TiVoServer><Version>1.6</Version><InternalName>%s</InternalName><InternalVersion>%s</InternalVersion>"
                "<Organization>quatric</Organization><Comment>TiVoTool</Comment></TiVoServer>",
                h->name, TT_VERSION);
            char hd[200];
            int hl = snprintf(
                hd, sizeof hd,
                "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", l);
            h_send(c, hd, (size_t)hl);
            h_send(c, x, (size_t)l);
        } else if (!strcmp(cmd, "QueryFormats")) {
            char sf[100] = "video";
            qparam(q, "SourceFormat", sf, sizeof sf);
            char xb[400];
            if (!strncmp(sf, "video", 5))
                snprintf(
                    xb, sizeof xb,
                    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<TiVoFormats><Format><ContentType>video/x-tivo-mpeg</ContentType><Description/></Format></TiVoFormats>");
            else
                snprintf(
                    xb, sizeof xb,
                    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<TiVoFormats><Format><ContentType>%.80s</ContentType><Description/></Format></TiVoFormats>",
                    sf);
            const char *x = xb;
            char hd[200];
            int hl = snprintf(
                hd, sizeof hd,
                "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                strlen(x));
            h_send(c, hd, (size_t)hl);
            h_send(c, x, strlen(x));
        } else if (!strcmp(cmd, "QueryContainer"))
            hmo_container(h, c, cont, q, hostport);
        else
            h_send(c, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 64);
    } else if (!strncmp(path, "/hme/player", 11)) {
        hme_session(h, c, hostport);
    } else if (!strncmp(path, "/files/", 7)) {
        char rel[2000];
        snprintf(rel, sizeof rel, "%s", path + 7);
        char *qm = strchr(rel, '?');
        if (qm) *qm = 0;
        urldec(rel);
        hmo_file(h, c, rel, range[0] ? range : NULL);
    } else
        h_send(c, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 64);
done:
    CLOSESOCK(c);
    free(k);
    return 0;
}

static void local_ip(char *o, size_t n)
{
    snprintf(o, n, "127.0.0.1");
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return;
    struct sockaddr_in a = {0}, me;
    socklen_t ml = sizeof me;
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    if (!connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&me, &ml))
        inet_ntop(AF_INET, &me.sin_addr, o, (socklen_t)n);
    CLOSESOCK(s);
}

int tt_hmo_serve(const char *dir, int port, const char *name, volatile int *stop, char *err, size_t el)
{
    net_init();
    hmo *h = calloc(1, sizeof *h);
    snprintf(h->root, sizeof h->root, "%s", dir);
    size_t l = strlen(h->root);
    while (l > 1 && (h->root[l - 1] == '/' || h->root[l - 1] == '\\'))
        h->root[--l] = 0;
    snprintf(h->name, sizeof h->name, "%s", name && *name ? name : "TiVoTool");
    h->port = port;
    h->stop = stop;
    uint8_t r[16];
    tt_random(r, sizeof r);
    snprintf(h->uuid, sizeof h->uuid, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0],
             r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    local_ip(h->host, sizeof h->host);
    sock_t ls = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (ls == INVALID_SOCKET || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 16)) {
        seterr(err, el, "cannot listen on port %s", "(in use?)");
        free(h);
        return -1;
    }
#ifdef _WIN32
    CreateThread(NULL, 0, beacon_thread, h, 0, NULL);
#else
    pthread_t bt;
    pthread_create(&bt, NULL, beacon_thread, h);
    pthread_detach(bt);
#endif
#ifdef _WIN32
    CreateThread(NULL, 0, mdns_thread, h, 0, NULL);
#else
    pthread_t mt;
    pthread_create(&mt, NULL, mdns_thread, h);
    pthread_detach(mt);
#endif
    fprintf(
        stderr,
        "HMO: sharing %s as \"%s\" on %s:%d, announcing on UDP 2190 (look under Now Playing > Music, Photos & More on the TiVo)\n",
        h->root, h->name, h->host, port);
    while (!*stop) {
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(ls, &fs);
        struct timeval tv = {0, 300000};
        if (select((int)ls + 1, &fs, NULL, NULL, &tv) <= 0) continue;
        sock_t c = accept(ls, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        hconn *k = calloc(1, sizeof *k);
        k->h = h;
        k->c = c;
#ifdef _WIN32
        CreateThread(NULL, 0, conn_thread, k, 0, NULL);
#else
        pthread_t t;
        pthread_create(&t, NULL, conn_thread, k);
        pthread_detach(t);
#endif
    }
    CLOSESOCK(ls);
    SLEEP_MS(400);
    return 0;
}
