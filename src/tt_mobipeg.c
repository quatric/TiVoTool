/* Fetches the newest quatric/mobipeg GUI release (checksum verified) and opens .ty files in it. */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
int tt_mobipeg_get(char *path, size_t n, char *err, size_t el)
{
    (void)path;
    (void)n;
    snprintf(err, el, "mobipeg download is not in the Windows build yet; get it from github.com/quatric/mobipeg");
    return -1;
}
int tt_mobipeg_open(const char *f, char *err, size_t el)
{
    (void)f;
    return tt_mobipeg_get(NULL, 0, err, el);
}
#else
#include <sys/utsname.h>
#include <unistd.h>

static int run(const char *cmd)
{
    return system(cmd);
}
static int capture(const char *cmd, char *out, size_t n)
{
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t r = fread(out, 1, n - 1, p);
    out[r] = 0;
    pclose(p);
    return 0;
}
/* a path or name that is safe to place inside single quotes */
static int safe(const char *s)
{
    for (; *s; s++)
        if (*s == '\'' || *s == '\n' || *s == '\r') return 0;
    return 1;
}

static int asset_name(char *out, size_t n)
{
#ifdef __APPLE__
    snprintf(out, n, "mobipeg-gui-macos-universal.zip");
    return 0;
#else
    struct utsname u;
    uname(&u);
    const char *a = !strcmp(u.machine, "x86_64") || !strcmp(u.machine, "amd64")          ? "x86_64"
                    : !strcmp(u.machine, "aarch64") || !strcmp(u.machine, "arm64")       ? "arm64"
                    : !strncmp(u.machine, "armv7", 5) || !strncmp(u.machine, "armv6", 5) ? "armhf"
                    : (u.machine[0] == 'i' && u.machine[2] == '8')                       ? "x86"
                                                                                         : NULL;
    if (!a) return -1;
    snprintf(out, n, "mobipeg-gui-linux-%s.tar.gz", a);
    return 0;
#endif
}

static void base_dir(char *b, size_t n)
{
    const char *h = getenv("TIVOTOOL_HOME");
    if (h && *h)
        snprintf(b, n, "%s/mobipeg", h);
    else
        snprintf(b, n, "%s/.tivotool/mobipeg", getenv("HOME") ? getenv("HOME") : ".");
}

static int find_launchable(const char *dir, char *out, size_t n)
{
    char cmd[1200], res[800] = "";
#ifdef __APPLE__
    snprintf(cmd, sizeof cmd, "find '%s' -maxdepth 2 -name '*.app' -type d | head -n 1", dir);
#else
    snprintf(cmd, sizeof cmd, "find '%s' -maxdepth 3 -type f -perm -u+x -name 'mobipeg*gui*' | head -n 1", dir);
#endif
    capture(cmd, res, sizeof res);
    res[strcspn(res, "\n")] = 0;
    if (!res[0]) return -1;
    snprintf(out, n, "%s", res);
    return 0;
}

int tt_mobipeg_get(char *path, size_t n, char *err, size_t el)
{
    char base[600], asset[96], cmd[2400], buf[1 << 15];
    base_dir(base, sizeof base);
    if (!safe(base)) {
        snprintf(err, el, "unsafe characters in %s", base);
        return -1;
    }
    if (asset_name(asset, sizeof asset)) {
        snprintf(err, el, "no mobipeg build for this CPU");
        return -1;
    }
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", base);
    if (run(cmd)) {
        snprintf(err, el, "cannot create %s", base);
        return -1;
    }

    char tag[64] = "";
    snprintf(
        cmd, sizeof cmd,
        "curl -fsSL -m 20 -H 'Accept: application/vnd.github+json' https://api.github.com/repos/quatric/mobipeg/releases/latest");
    if (!capture(cmd, buf, sizeof buf)) {
        char *t = strstr(buf, "\"tag_name\"");
        if (t && (t = strchr(t + 10, '"'))) {
            t++;
            snprintf(tag, sizeof tag, "%.*s", (int)strcspn(t, "\""), t);
        }
    }
    char dir[760];
    if (!tag[0]) { /* offline: newest one already downloaded */
        snprintf(cmd, sizeof cmd, "ls -1d '%s'/v* 2>/dev/null | sort -V | tail -n 1", base);
        capture(cmd, buf, sizeof buf);
        buf[strcspn(buf, "\n")] = 0;
        if (!buf[0] || find_launchable(buf, path, n)) {
            snprintf(err, el, "cannot reach GitHub and no mobipeg is downloaded yet");
            return -1;
        }
        return 0;
    }
    for (const char *c = tag; *c; c++)
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '.' ||
              *c == '-' || *c == '_')) {
            snprintf(err, el, "unexpected release tag");
            return -1;
        }
    snprintf(dir, sizeof dir, "%s/%s", base, tag);
    if (!find_launchable(dir, path, n)) return 0;

    fprintf(stderr, "downloading mobipeg %s (%s) from github.com/quatric/mobipeg ...\n", tag, asset);
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", dir, dir);
    run(cmd);
    char url[400];
    snprintf(url, sizeof url, "https://github.com/quatric/mobipeg/releases/download/%s", tag);
    snprintf(cmd, sizeof cmd,
             "curl -fSL -m 900 -o '%s/%s' '%s/%s' && curl -fsSL -m 30 -o '%s/SHA256SUMS.txt' '%s/SHA256SUMS.txt'", dir,
             asset, url, asset, dir, url);
    if (run(cmd)) {
        snprintf(err, el, "download failed");
        return -1;
    }
    /* verify against the release's checksum list */
    snprintf(cmd, sizeof cmd, "cd '%s' && (shasum -a 256 '%s' 2>/dev/null || sha256sum '%s') | cut -d' ' -f1", dir,
             asset, asset);
    char got[128] = "";
    capture(cmd, got, sizeof got);
    got[strcspn(got, "\n ")] = 0;
    snprintf(cmd, sizeof cmd, "grep -F '%s' '%s/SHA256SUMS.txt' | grep -c '%s'", asset, dir,
             got[0] ? got : "no-digest");
    capture(cmd, buf, sizeof buf);
    if (!got[0] || atoi(buf) < 1) {
        snprintf(err, el, "checksum mismatch for %s; not installing", asset);
        return -1;
    }
#ifdef __APPLE__
    snprintf(cmd, sizeof cmd, "cd '%s' && ditto -x -k '%s' .", dir, asset);
#elif 1
    snprintf(cmd, sizeof cmd, "cd '%s' && tar -xzf '%s'", dir, asset);
#endif
    if (run(cmd) || find_launchable(dir, path, n)) {
        snprintf(err, el, "could not unpack the mobipeg download");
        return -1;
    }
    return 0;
}

int tt_mobipeg_open(const char *file, char *err, size_t el)
{
    char app[800];
    if (!safe(file)) {
        snprintf(err, el, "unsafe characters in the file name");
        return -1;
    }
    if (tt_mobipeg_get(app, sizeof app, err, el)) return -1;
    char cmd[2000];
#ifdef __APPLE__
    snprintf(cmd, sizeof cmd, "open -a '%s' '%s'", app, file);
#else
    snprintf(cmd, sizeof cmd, "'%s' '%s' &", app, file);
#endif
    if (run(cmd)) {
        snprintf(err, el, "could not start mobipeg");
        return -1;
    }
    return 0;
}
#endif
