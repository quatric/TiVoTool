/* Discord presence/webhook, mobipeg download, sound effects, expansion planning, credits. */
#include "tt.h"
#include "tt_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#endif

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ----------------------------------------------------------- expansion */
int tt_mfs_expand_plan(tt_disk *d, tt_expand_plan *o)
{
    memset(o, 0, sizeof *o);
    uint64_t end = 0;
    for (int i = 0; i < d->nparts; i++) {
        uint64_t e = d->parts[i].start + d->parts[i].sectors;
        if (e > end) end = e;
    }
    if (!d->sectors || d->sectors <= end) {
        snprintf(o->msg, sizeof o->msg, "No unpartitioned space after the last partition (%llu of %llu sectors used).",
                 (unsigned long long)end, (unsigned long long)d->sectors);
        return 0;
    }
    uint64_t free_s = d->sectors - end;
    o->free_sectors = free_s;
    uint64_t bits = free_s / 2048, bytes = (bits + 7) / 8 * 11 / 10;
    uint64_t app = (2 + 4 * ((bytes + 511) / 512) + 1023) & ~1023ULL;
    if (free_s < app + 2048 * 1024ULL) {
        snprintf(o->msg, sizeof o->msg,
                 "%llu free sectors after the last partition: too little to add an MFS pair (needs at least 1 GB).",
                 (unsigned long long)free_s);
        return 0;
    }
    o->app_sectors = app;
    o->media_sectors = (free_s - app) & ~1023ULL;
    o->can_expand = 1;
    char a[32], m[32];
    tt_fmt_size(o->app_sectors * 512, a, sizeof a);
    tt_fmt_size(o->media_sectors * 512, m, sizeof m);
    snprintf(
        o->msg, sizeof o->msg,
        "Free space after the last partition would hold a new MFS pair: application %s, media %s (estimate; applying it is not implemented).",
        a, m);
    return 0;
}

int tt_mfs_expand_apply(tt_disk *d, int dry, char *msg, size_t n)
{
    tt_expand_plan pl;
    tt_mfs_expand_plan(d, &pl);
    if (!pl.can_expand) {
        snprintf(msg, n, "%s", pl.msg);
        return -1;
    }
    uint64_t end = 0;
    for (int i = 0; i < d->nparts; i++) {
        if (!strcmp(d->parts[i].type, "Apple_Free")) continue;
        uint64_t e = d->parts[i].start + d->parts[i].sectors;
        if (e > end) end = e;
    }
    end = (end + 63) & ~63ULL;
    uint64_t app = pl.app_sectors, media = ((d->sectors - end - app) & ~1023ULL);
    if (dry) {
        snprintf(
            msg, n,
            "would add an MFS application partition of %llu sectors and a media partition of %llu sectors at sector %llu",
            (unsigned long long)app, (unsigned long long)media, (unsigned long long)end);
        return 0;
    }
    int a = tt_apm_add(d, "MFS application region", "MFS", end, app, msg, n);
    if (a < 0) return -1;
    int b = tt_apm_add(d, "MFS media region", "MFS", end + app, media, msg, n);
    if (b < 0) return -1;
    return tt_mfs_add_pair(d, a, b, 0, 0, msg, n);
}

/* ------------------------------------------------------------- credits */
void tt_print_credits(void)
{
    puts(TT_NAME " is built on the work of many people and projects (details and licences in CREDITS.md):\n"
                 "  MFS Tools: Steven Lang (Tiger), Mike Wiese (macOS port), and the thess / TiVo Community Forum\n"
                 "             maintainers of mfstools 3.x - MFS, partition map, .bak/.tbk and restore formats\n"
                 "  mfs-utils, jmfs (krbaker), tivo4tiny, WinMFS, DvrBARS, mfsr - MFS and restore tools studied\n"
                 "  tivodecode / tivodecode-ng (Jeremy Drake, Kees Cook, William McBrine, Greg Rose's Turing cipher)\n"
                 "  tivolibre, kmttg, cTiVo, pyTivo, Archivo, ovit, tivo-remote, tivoremote, tivo.py, TivoTools,\n"
                 "  tivo-control-server - TiVo network and file formats\n"
                 "  TiVoRPCPlus and TiVoRPC - Discord Rich Presence for TiVo\n"
                 "  zlib (Jean-loup Gailly, Mark Adler)\n"
                 "  mobipeg, GodModeWii and DazzleRecorder (quatric)\n"
                 "  MarioCube TiVo restore image repository - test images\n"
                 "  The TiVo name and logo belong to their owners; TiVoTool is not affiliated with TiVo.");
}

/* -------------------------------------------------------------- discord */
static int env_webhook(char *out, size_t n)
{
    const char *e = getenv("TIVOTOOL_DISCORD_WEBHOOK");
    if (e && *e) {
        snprintf(out, n, "%s", e);
        return 0;
    }
    FILE *f = fopen(".env.local", "r");
    if (!f) return -1;
    char line[600];
    int ok = -1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "TIVOTOOL_DISCORD_WEBHOOK=", 25)) {
            snprintf(out, n, "%s", line + 25);
            out[strcspn(out, "\r\n")] = 0;
            ok = out[0] ? 0 : -1;
        }
    }
    fclose(f);
    return ok;
}

int tt_discord_webhook(const char *message)
{
#ifdef _WIN32
    (void)message;
    return -1;
#else
    char url[600];
    if (env_webhook(url, sizeof url) || strncmp(url, "https://discord.com/api/webhooks/", 33)) return -1;
    /* the message is JSON-escaped by hand; the URL is only ever passed in an argv, never through a shell */
    char json[1024];
    size_t k = 0;
    k += (size_t)snprintf(json + k, sizeof json - k, "{\"username\":\"TiVoTool\",\"content\":\"");
    for (const char *p = message; *p && k + 8 < sizeof json; p++) {
        if (*p == '"' || *p == '\\') json[k++] = '\\';
        if ((unsigned char)*p >= 32) json[k++] = *p;
    }
    k += (size_t)snprintf(json + k, sizeof json - k, "\"}");
    pid_t pid = fork();
    if (pid == 0) {
        execlp("curl", "curl", "-fsS", "-m", "10", "-H", "Content-Type: application/json", "-d", json, url,
               (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st = 0;
    waitpid(pid, &st, 0);
    return st == 0 ? 0 : -1;
#endif
}

#ifndef _WIN32
static int g_ipc = -1;
static int ipc_connect(void)
{
    const char *dirs[4] = {getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), "/tmp", NULL};
    for (int d = 0; d < 3; d++) {
        if (!dirs[d] || !dirs[d][0]) continue;
        for (int i = 0; i < 10; i++) {
            struct sockaddr_un a;
            memset(&a, 0, sizeof a);
            a.sun_family = AF_UNIX;
            snprintf(a.sun_path, sizeof a.sun_path, "%s%sdiscord-ipc-%d", dirs[d],
                     dirs[d][strlen(dirs[d]) - 1] == '/' ? "" : "/", i);
            int s = socket(AF_UNIX, SOCK_STREAM, 0);
            if (s < 0) continue;
            if (!connect(s, (struct sockaddr *)&a, sizeof a)) return s;
            close(s);
        }
    }
    return -1;
}
static int ipc_send(int s, uint32_t op, const char *json)
{
    uint32_t h[2] = {op, (uint32_t)strlen(json)};
    uint8_t hb[8];
    for (int i = 0; i < 2; i++) {
        hb[i * 4] = h[i];
        hb[i * 4 + 1] = h[i] >> 8;
        hb[i * 4 + 2] = h[i] >> 16;
        hb[i * 4 + 3] = h[i] >> 24;
    }
    if (write(s, hb, 8) != 8) return -1;
    return write(s, json, h[1]) == (ssize_t)h[1] ? 0 : -1;
}
static void ipc_drain(int s)
{
    char b[2048];
    ssize_t r = read(s, b, sizeof b); /* the ready/ack frame; contents are not needed */
    (void)r;
}
#endif

void tt_discord_presence(const char *state, const char *details)
{
#ifndef _WIN32
    if (g_ipc < 0) {
        g_ipc = ipc_connect();
        if (g_ipc < 0) return;
        if (ipc_send(g_ipc, 0, "{\"v\":1,\"client_id\":\"993635110333198449\"}")) {
            close(g_ipc);
            g_ipc = -1;
            return;
        }
        ipc_drain(g_ipc);
    }
    char js[1024];
    snprintf(
        js, sizeof js,
        "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%ld\",\"args\":{\"pid\":%d,\"activity\":{\"state\":\"%.100s\",\"details\":\"%.100s\","
        "\"assets\":{\"large_image\":\"tivologo\",\"large_text\":\"TiVoTool\"}}}}",
        (long)tt_now(), (int)getpid(), state ? state : "", details ? details : "");
    if (ipc_send(g_ipc, 1, js)) {
        close(g_ipc);
        g_ipc = -1;
        return;
    }
    ipc_drain(g_ipc);
#else
    (void)state;
    (void)details;
#endif
}


/* ------------------------------------------------------------ settings file */
static void pref_path(char *o, size_t n)
{
    const char *h = getenv("TIVOTOOL_HOME");
    if (h) {
        snprintf(o, n, "%s/settings", h);
        return;
    }
    h = getenv("HOME");
    if (!h) h = getenv("USERPROFILE");
    snprintf(o, n, "%s/.tivotool/settings", h ? h : ".");
}
int tt_pref_get(const char *key, char *out, size_t n)
{
    char p[1100], line[400];
    pref_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t kl = strlen(key);
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, n, "%s", line + kl + 1);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}
int tt_pref_set(const char *key, const char *val)
{
    char p[1100], line[400], old[8192] = "", dir[1100];
    pref_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    size_t kl = strlen(key), ol = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, key, kl) && line[kl] == '=') continue;
        if (ol + strlen(line) < sizeof old) {
            strcpy(old + ol, line);
            ol += strlen(line);
        }
    }
    if (f) fclose(f);
    snprintf(dir, sizeof dir, "%s", p);
    char *sl = strrchr(dir, '/');
    if (sl) {
        *sl = 0;
#ifdef _WIN32
        _mkdir(dir);
#else
        mkdir(dir, 0755);
#endif
    }
    f = fopen(p, "w");
    if (!f) return -1;
    fputs(old, f);
    if (val) fprintf(f, "%s=%s\n", key, val);
    fclose(f);
    return 0;
}
