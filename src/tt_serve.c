/* Minimal HTTP file server over the virtual file system (range requests, directory listings). */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define CLOSESOCK      close
#define INVALID_SOCKET (-1)
#endif

static int send_all(sock_t s, const void *b, size_t n)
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

static void urldecode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && s[1] && s[2]) {
            char h[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else if (*s == '+')
            *o++ = ' ';
        else
            *o++ = *s;
    }
    *o = 0;
}
static void html_esc(const char *s, char *o, size_t n)
{
    size_t k = 0;
    for (; *s && k + 7 < n; s++) {
        if (*s == '<') {
            memcpy(o + k, "&lt;", 4);
            k += 4;
        } else if (*s == '>') {
            memcpy(o + k, "&gt;", 4);
            k += 4;
        } else if (*s == '&') {
            memcpy(o + k, "&amp;", 5);
            k += 5;
        } else if (*s == '"') {
            memcpy(o + k, "&quot;", 6);
            k += 6;
        } else
            o[k++] = *s;
    }
    o[k] = 0;
}
static void urlenc(const char *s, char *o, size_t n)
{
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("-_.~/", c))
            o[k++] = (char)c;
        else
            k += (size_t)snprintf(o + k, n - k, "%%%02X", c);
    }
    o[k] = 0;
}

static void handle(tt_image *im, sock_t c)
{
    char req[4096];
    int r = (int)recv(c, req, sizeof req - 1, 0);
    if (r <= 0) return;
    req[r] = 0;
    char method[8], path[2048];
    if (sscanf(req, "%7s %2047s", method, path) != 2) return;
    char *q = strchr(path, '?');
    if (q) *q = 0;
    urldecode(path);
    int head = !strcmp(method, "HEAD");
    if (strcmp(method, "GET") && !head) {
        send_all(c, "HTTP/1.0 405 Method Not Allowed\r\n\r\n", 35);
        return;
    }
    if (strstr(path, "/../") || strstr(path, "/..") == path + strlen(path) - 3) {
        send_all(c, "HTTP/1.0 400 Bad Request\r\n\r\n", 28);
        return;
    }
    tt_dirent st;
    if (im->root->stat(im->root, path, &st)) {
        send_all(c, "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n", 44);
        return;
    }
    char buf[8192];
    if (st.is_dir) {
        tt_dirent *d;
        int n;
        if (im->root->readdir(im->root, path, &d, &n)) {
            send_all(c, "HTTP/1.0 500 Error\r\n\r\n", 22);
            return;
        }
        size_t cap = 4096 + (size_t)n * 700, len = 0;
        char *body = malloc(cap);
        char ep[1200];
        html_esc(path, ep, sizeof ep);
        len += (size_t)snprintf(
            body + len, cap - len,
            "<!doctype html><meta charset=utf-8><title>%s</title><body style=\"font:14px system-ui;margin:2em\"><h2>%s</h2><ul>",
            ep, ep);
        if (strcmp(path, "/")) len += (size_t)snprintf(body + len, cap - len, "<li><a href=\"../\">..</a>");
        for (int i = 0; i < n; i++) {
            char en[1200], un[1500], sz[32];
            html_esc(d[i].name, en, sizeof en);
            urlenc(d[i].name, un, sizeof un);
            tt_fmt_size(d[i].size, sz, sizeof sz);
            len += (size_t)snprintf(body + len, cap - len, "<li><a href=\"%s%s\">%s%s</a> <small>%s</small>", un,
                                    d[i].is_dir ? "/" : "", en, d[i].is_dir ? "/" : "", d[i].is_dir ? "" : sz);
        }
        len += (size_t)snprintf(body + len, cap - len, "</ul><p><small>" TT_NAME " " TT_VERSION "</small>");
        int h =
            snprintf(buf, sizeof buf,
                     "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n\r\n", len);
        send_all(c, buf, (size_t)h);
        if (!head) send_all(c, body, len);
        free(body);
        tt_dirents_free(d);
        return;
    }
    uint64_t a = 0, b = st.size ? st.size - 1 : 0;
    int partial = 0;
    const char *rg = strstr(req, "Range: bytes=");
    if (rg) {
        unsigned long long x = 0, y = 0;
        int got = sscanf(rg + 13, "%llu-%llu", &x, &y);
        if (got >= 1) {
            a = x;
            partial = 1;
            if (got == 2 && y < st.size) b = y;
        }
        if (a >= st.size && st.size) {
            send_all(c, "HTTP/1.0 416 Range Not Satisfiable\r\n\r\n", 38);
            return;
        }
    }
    uint64_t len = st.size ? b - a + 1 : 0;
    const char *ct = "application/octet-stream";
    size_t pl = strlen(path);
    if (pl > 3 && !strcmp(path + pl - 3, ".ty")) ct = "video/x-tivo-ty";
    int h =
        partial
            ? snprintf(
                  buf, sizeof buf,
                  "HTTP/1.0 206 Partial Content\r\nContent-Range: bytes %llu-%llu/%llu\r\nContent-Type: %s\r\nContent-Length: %llu\r\nAccept-Ranges: bytes\r\n\r\n",
                  (unsigned long long)a, (unsigned long long)b, (unsigned long long)st.size, ct,
                  (unsigned long long)len)
            : snprintf(buf, sizeof buf,
                       "HTTP/1.0 200 OK\r\nContent-Type: %s\r\nContent-Length: %llu\r\nAccept-Ranges: bytes\r\n\r\n",
                       ct, (unsigned long long)len);
    send_all(c, buf, (size_t)h);
    if (head) return;
    uint8_t *data = malloc(1 << 20);
    for (uint64_t off = a; off < a + len;) {
        size_t n = a + len - off < (1 << 20) ? (size_t)(a + len - off) : (1 << 20);
        int64_t rd = im->root->read(im->root, path, off, data, n);
        if (rd <= 0 || send_all(c, data, (size_t)rd)) break;
        off += (uint64_t)rd;
    }
    free(data);
}

int tt_http_serve(tt_image *im, int port, const char *bind_addr, volatile int *stop, char *err, size_t el)
{
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        snprintf(err, el, "socket failed");
        return -1;
    }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1) {
        snprintf(err, el, "bad address %s", bind_addr);
        CLOSESOCK(s);
        return -1;
    }
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) {
        snprintf(err, el, "cannot listen on %s:%d", bind_addr, port);
        CLOSESOCK(s);
        return -1;
    }
    while (!stop || !*stop) {
        fd_set fds;
        struct timeval tv = {0, 250000};
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        if (select((int)s + 1, &fds, NULL, NULL, &tv) <= 0) continue;
        sock_t c = accept(s, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        handle(im, c);
        CLOSESOCK(c);
    }
    CLOSESOCK(s);
    return 0;
}
