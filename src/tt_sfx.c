/* Sound effects, off by default. Uses the TiVo interface sound set (raw 32 kHz stereo 16-bit big-endian PCM,
 * packed as in GodModeWii's res/tivo.bin) found next to the program. Played through the OS, nothing is linked. */
#include "tt.h"
#include "tt_os.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static int g_sfx;
void tt_sfx_enable(int on)
{
    g_sfx = on;
}
int tt_sfx_enabled(void)
{
    return g_sfx;
}

/* index in tivo.bin */
enum {
    TV_SELECT,
    TV_DESELECT,
    TV_PAGEUP,
    TV_PAGEDOWN,
    TV_UPDOWN,
    TV_THUMBSUP,
    TV_THUMBSDOWN,
    TV_BONK,
    TV_ERROR,
    TV_ALERT,
    TV_TAGUP,
    TV_TIVO
};
static const int map[TT_SFX_COUNT] = {TV_SELECT, TV_PAGEDOWN, TV_TAGUP, TV_BONK, TV_TIVO};

static unsigned char *g_bin;
static size_t g_len;

static void exe_dir(char *out, size_t n)
{
    out[0] = 0;
#ifdef __APPLE__
    extern int _NSGetExecutablePath(char *, unsigned *);
    char p[1024];
    unsigned l = sizeof p;
    if (!_NSGetExecutablePath(p, &l)) {
        char *s = strrchr(p, '/');
        if (s) {
            *s = 0;
            snprintf(out, n, "%s", p);
        }
    }
#elif defined(__linux__)
    char p[1024];
    ssize_t l = readlink("/proc/self/exe", p, sizeof p - 1);
    if (l > 0) {
        p[l] = 0;
        char *s = strrchr(p, '/');
        if (s) {
            *s = 0;
            snprintf(out, n, "%s", p);
        }
    }
#elif defined(_WIN32)
    char p[1024];
    DWORD l = GetModuleFileNameA(NULL, p, sizeof p);
    if (l) {
        char *s = strrchr(p, '\\');
        if (s) {
            *s = 0;
            snprintf(out, n, "%s", p);
        }
    }
#endif
}

static int load(void)
{
    if (g_bin) return 0;
    char dir[1024], path[1200];
    const char *cands[6];
    int nc = 0;
    const char *e = getenv("TIVOTOOL_SFX");
    if (e) cands[nc++] = e;
    exe_dir(dir, sizeof dir);
    char c1[1200], c2[1200], c3[1200];
    snprintf(c1, sizeof c1, "%s/tivo.bin", dir);
    snprintf(c2, sizeof c2, "%s/../Resources/tivo.bin", dir);
    snprintf(c3, sizeof c3, "%s/../share/tivotool/tivo.bin", dir);
    cands[nc++] = c1;
    cands[nc++] = c2;
    cands[nc++] = c3;
    cands[nc++] = "resources/tivo.bin";
    for (int i = 0; i < nc; i++) {
        FILE *f = fopen(cands[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        g_bin = malloc((size_t)n);
        if (g_bin && fread(g_bin, 1, (size_t)n, f) == (size_t)n && n > 8 && !memcmp(g_bin, "SFX0", 4)) {
            g_len = (size_t)n;
            fclose(f);
            (void)path;
            return 0;
        }
        free(g_bin);
        g_bin = NULL;
        fclose(f);
    }
    return -1;
}
static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* A WAV (little endian) of one sound, or NULL. Caller frees. */
static unsigned char *make_wav(int tv, size_t *outlen)
{
    if (load()) return NULL;
    uint32_t count = be32(g_bin + 4);
    if ((uint32_t)tv >= count) return NULL;
    uint32_t off = be32(g_bin + 8 + tv * 8), len = be32(g_bin + 12 + tv * 8);
    if ((size_t)off + len > g_len) return NULL;
    unsigned char *w = malloc(44 + len);
    if (!w) return NULL;
    memcpy(w, "RIFF", 4);
    uint32_t v = 36 + len;
    w[4] = v;
    w[5] = v >> 8;
    w[6] = v >> 16;
    w[7] = v >> 24;
    memcpy(w + 8, "WAVEfmt ", 8);
    uint32_t hdr[4] = {16, 0, 0, 0};
    (void)hdr;
    w[16] = 16;
    w[17] = w[18] = w[19] = 0;
    w[20] = 1;
    w[21] = 0;
    w[22] = 2;
    w[23] = 0; /* PCM, stereo */
    w[24] = 0x00;
    w[25] = 0x7d;
    w[26] = 0;
    w[27] = 0; /* 32000 Hz */
    w[28] = 0x00;
    w[29] = 0xf4;
    w[30] = 1;
    w[31] = 0; /* byte rate 128000 */
    w[32] = 4;
    w[33] = 0;
    w[34] = 16;
    w[35] = 0;
    memcpy(w + 36, "data", 4);
    w[40] = len;
    w[41] = len >> 8;
    w[42] = len >> 16;
    w[43] = len >> 24;
    for (uint32_t i = 0; i + 1 < len; i += 2) {
        w[44 + i] = g_bin[off + i + 1];
        w[45 + i] = g_bin[off + i];
    }
    *outlen = 44 + len;
    return w;
}

#ifndef _WIN32
/* mkdir -p without a shell, so a quote in $HOME cannot break (or inject into) the command */
static int mkdir_p(const char *path)
{
    char t[800];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(t, 0755) && access(t, F_OK)) return -1;
        *p = '/';
    }
    return mkdir(t, 0755) && access(t, F_OK) ? -1 : 0;
}
#endif

void tt_sfx(int id)
{
    if (!g_sfx || id < 0 || id >= TT_SFX_COUNT) return;
    size_t n;
    unsigned char *w = make_wav(map[id], &n);
    if (!w) return;
#ifdef _WIN32
    PlaySoundA((LPCSTR)w, NULL, SND_MEMORY | SND_ASYNC);
    /* the buffer must outlive the async play: leak the last one deliberately */
    return;
#else
    const char *base = getenv("TIVOTOOL_HOME");
    char dir[700], path[800];
    if (base)
        snprintf(dir, sizeof dir, "%s/sfx", base);
    else
        snprintf(dir, sizeof dir, "%s/.tivotool/sfx", getenv("HOME") ? getenv("HOME") : ".");
    if (mkdir_p(dir)) {
        free(w);
        return;
    }
    snprintf(path, sizeof path, "%s/%d.wav", dir, id);
    if (access(path, R_OK)) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(w, 1, n, f);
            fclose(f);
        }
    }
    free(w);
    pid_t p = fork();
    if (p == 0) {
        setsid();
        close(1);
        close(2);
#ifdef __APPLE__
        execlp("afplay", "afplay", path, (char *)NULL);
#else
        execlp("paplay", "paplay", path, (char *)NULL);
        execlp("aplay", "aplay", "-q", path, (char *)NULL);
#endif
        _exit(0);
    }
#endif
}
