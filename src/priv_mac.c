/*
 * Raw drives (/dev/rdiskN) can only be opened by root on macOS. This asks for the administrator's password
 * (the standard Authorization prompt) and runs the bundled command line tool, tivotool-cli, with those rights.
 * Its output comes back over the authorization pipe: progress as "NN%" and a final "TTEXIT:<status>". Writing a
 * line to the pipe, or closing it, tells the tool to stop (--watch-stdin). Works from Mac OS X 10.3 on.
 */
#include "tt.h"

#include <Security/Authorization.h>
#include <Security/AuthorizationTags.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#ifdef __clang__
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

extern int _NSGetExecutablePath(char *, unsigned *);

int tt_priv_needed(const char *a, const char *b)
{
    return geteuid() != 0 && ((a && !strncmp(a, "/dev/", 5)) || (b && !strncmp(b, "/dev/", 5)));
}

int tt_priv_copy(int restore, const char *src, const char *dst, int fmt, int truncate, volatile int *cancel,
                 void (*progress)(void *, uint64_t, uint64_t), void *ud, char *err, size_t el)
{
    char exe[1024], tool[1100];
    unsigned n = sizeof exe;
    if (_NSGetExecutablePath(exe, &n)) {
        snprintf(err, el, "cannot find the program");
        return -1;
    }
    char *s = strrchr(exe, '/');
    if (s) *s = 0;
    snprintf(tool, sizeof tool, "%s/tivotool-cli", exe);
    if (access(tool, X_OK)) {
        snprintf(err, el, "the command line tool %s is missing", tool);
        return -1;
    }

    AuthorizationRef auth = NULL;
    if (AuthorizationCreate(NULL, kAuthorizationEmptyEnvironment, kAuthorizationFlagDefaults, &auth) !=
        errAuthorizationSuccess) {
        snprintf(err, el, "cannot ask for permission");
        return -1;
    }
    AuthorizationItem item = {kAuthorizationRightExecute, strlen(tool), tool, 0};
    AuthorizationRights rights = {1, &item};
    OSStatus st = AuthorizationCopyRights(
        auth, &rights, kAuthorizationEmptyEnvironment,
        kAuthorizationFlagInteractionAllowed | kAuthorizationFlagExtendRights | kAuthorizationFlagPreAuthorize, NULL);
    if (st != errAuthorizationSuccess) {
        AuthorizationFree(auth, kAuthorizationFlagDefaults);
        snprintf(err, el, "Administrator permission was not given.");
        return st == errAuthorizationCanceled ? -2 : -1;
    }
    const char *f = fmt == TT_OUT_VHD    ? "vhd"
                    : fmt == TT_OUT_TBK  ? "tbk"
                    : fmt == TT_OUT_TBK3 ? "tbk3"
                    : fmt == TT_OUT_BAK  ? "bak"
                    : fmt == TT_OUT_LIVE ? "live"
                                         : "raw";
    char owner[40];
    snprintf(owner, sizeof owner, "%u:%u", (unsigned)getuid(), (unsigned)getgid());
    /* sh runs the tool with stderr merged in, then reports its exit status */
    char *args[20];
    int k = 0;
    args[k++] = "-c";
    args[k++] = "\"$0\" \"$@\" 2>&1; echo \"TTEXIT:$?\"";
    args[k++] = tool;
    args[k++] = restore ? "restore" : "backup";
    args[k++] = (char *)src;
    args[k++] = (char *)dst;
    args[k++] = "-f";
    args[k++] = (char *)f;
    args[k++] = "--yes";
    args[k++] = "--watch-stdin";
    args[k++] = "--owner";
    args[k++] = owner;
    if (truncate) args[k++] = "--truncate";
    args[k] = NULL;
    FILE *pipe = NULL;
    st = AuthorizationExecuteWithPrivileges(auth, "/bin/sh", kAuthorizationFlagDefaults, args, &pipe);
    if (st != errAuthorizationSuccess || !pipe) {
        AuthorizationFree(auth, kAuthorizationFlagDefaults);
        snprintf(err, el, "could not start the tool with administrator rights (error %d)", (int)st);
        return -1;
    }
    int fd = fileno(pipe), rc = -1, sent = 0, exit_code = -1;
    char line[512];
    size_t ll = 0;
    char last[512] = "";
    for (;;) {
        if (cancel && *cancel && !sent) {
            sent = 1;
            fputs("stop\n", pipe);
            fflush(pipe);
        }
        fd_set fs;
        struct timeval tv = {0, 200000};
        FD_ZERO(&fs);
        FD_SET(fd, &fs);
        int r = select(fd + 1, &fs, NULL, NULL, &tv);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        char c;
        ssize_t got = read(fd, &c, 1);
        if (got <= 0) break;
        if (c == '%') {
            int pct = 0;
            size_t i = ll;
            while (i > 0 && isdigit((unsigned char)line[i - 1]))
                i--;
            if (i < ll) {
                line[ll] = 0;
                pct = atoi(line + i);
                if (progress) progress(ud, (uint64_t)pct, 100);
            }
            ll = 0;
        } else if (c == '\r' || c == '\n') {
            line[ll] = 0;
            if (!strncmp(line, "TTEXIT:", 7))
                exit_code = atoi(line + 7);
            else if (ll)
                snprintf(last, sizeof last, "%s", line);
            ll = 0;
        } else if (ll < sizeof line - 1)
            line[ll++] = c;
    }
    fclose(pipe);
    AuthorizationFree(auth, kAuthorizationFlagDefaults);
    if (exit_code == 0)
        rc = 0;
    else if (cancel && *cancel) {
        snprintf(err, el, "cancelled");
        rc = -2;
    } else {
        snprintf(err, el, "%s", last[0] ? last : "the tool stopped without saying why");
        rc = -1;
    }
    return rc;
}
