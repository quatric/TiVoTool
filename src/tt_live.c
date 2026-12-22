/* Working on a drive that is plugged in: getting at it, keeping what an edit replaces, and listing drives on Linux
 * and Windows (macOS lists them in tt_io.c). */
#include "tt.h"
#include "tt_os.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

int tt_elevate_drives; /* set by the GUIs: a drive that needs more rights asks the system's password prompt */

int tt_is_drive_path(const char *p)
{
#ifdef _WIN32
    return !strncmp(p, "\\\\.\\", 4);
#else
    return !strncmp(p, "/dev/", 5);
#endif
}

#ifdef _WIN32
int tt_fd_from_helper(char *const argv[])
{
    (void)argv;
    return -1;
}
#else
/* Run a privileged helper that opens a device and passes the descriptor back over its stdout socket */
int tt_fd_from_helper(char *const argv[])
{
    int sv[2], fd = -1, st = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    if (!pid) {
        dup2(sv[1], 1);
        close(sv[0]);
        close(sv[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(sv[1]);
    char byte[64];
    union
    {
        struct cmsghdr h;
        char space[CMSG_SPACE(sizeof(int))];
    } ctl;
    struct iovec iov = {byte, sizeof byte};
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl.space;
    m.msg_controllen = sizeof ctl.space;
    ssize_t k;
    while ((k = recvmsg(sv[0], &m, 0)) < 0 && errno == EINTR)
        ;
    if (k >= 0)
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(c), sizeof fd);
    close(sv[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return fd;
}

/* the other end, for "tivotool openfd <device>" run through pkexec */
int tt_fd_pass(const char *path)
{
    struct stat st;
    if (!tt_is_drive_path(path)) return 1;
    int fd = open(path, O_RDWR);
    if (fd < 0 || fstat(fd, &st) || !(S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode))) return 1;
    char byte = 0;
    union
    {
        struct cmsghdr h;
        char space[CMSG_SPACE(sizeof(int))];
    } ctl;
    struct iovec iov = {&byte, 1};
    struct msghdr m;
    memset(&m, 0, sizeof m);
    memset(&ctl, 0, sizeof ctl);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl.space;
    m.msg_controllen = sizeof ctl.space;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    return sendmsg(1, &m, 0) < 0;
}

/* One password prompt per drive: the descriptor is kept and duplicated for each later open */
int tt_elevated_fd(const char *path)
{
    static struct {
        char path[64];
        int fd;
    } kept[8];
    static int n;
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(kept[i].path, path)) {
            char probe[4096];
            if (kept[i].fd >= 0 && pread(kept[i].fd, probe, sizeof probe, 0) == (ssize_t)sizeof probe)
                return dup(kept[i].fd);
            if (kept[i].fd >= 0) close(kept[i].fd); /* unplugged since */
            kept[i].fd = -1;                        /* the number will be reused */
            break;
        }
#ifdef __APPLE__
    char *argv[] = {"/usr/libexec/authopen", "-stdoutpipe", "-o", "2" /* O_RDWR */, (char *)path, NULL};
#else
    char self[1024], cli[1100];
    ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1);
    if (k <= 0) return -1;
    self[k] = 0;
    char *slash = strrchr(self, '/');
    if (!slash) return -1;
    *slash = 0;
    snprintf(cli, sizeof cli, "%s/tivotool", self);
    char *argv[] = {"/usr/bin/pkexec", cli, "openfd", (char *)path, NULL};
#endif
    int fd = tt_fd_from_helper(argv);
    if (fd < 0) return -1;
    if (i == n && n < 8) n++;
    if (i >= 8) return fd;
    snprintf(kept[i].path, sizeof kept[i].path, "%s", path);
    kept[i].fd = fd;
    return dup(fd);
}
#endif

/* Keep the contents an edit is about to replace; returns the file's path in out */
int tt_save_undo(const char *mfs_path, const void *data, size_t len, char *out, size_t n)
{
    static unsigned seq;
    const char *h = getenv("HOME");
    if (!h) h = getenv("USERPROFILE");
    char dir[900];
    snprintf(dir, sizeof dir, "%s/.tivotool", h ? h : ".");
#ifdef _WIN32
    _mkdir(dir);
    strcat(dir, "/undo");
    _mkdir(dir);
#else
    mkdir(dir, 0700);
    strncat(dir, "/undo", sizeof dir - strlen(dir) - 1);
    mkdir(dir, 0700);
#endif
    char name[200];
    size_t j = 0;
    for (const char *p = mfs_path; *p && j < sizeof name - 1; p++)
        name[j++] = strchr("/\\:*?\"<>|", *p) ? '_' : *p;
    name[j] = 0;
    snprintf(out, n, "%s/%lld-%u%s", dir, (long long)time(NULL), seq++, name);
    FILE *f = fopen(out, "wb");
    if (!f) return -1;
    int bad = len && fwrite(data, 1, len, f) != len;
    bad |= fclose(f) != 0;
    return bad ? -1 : 0;
}

#ifdef __linux__
/* whole disks with nothing mounted or used as swap */
static int in_use(const char *dev)
{
    const char *files[] = {"/proc/mounts", "/proc/swaps"};
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(files[i], "r");
        char line[1024];
        if (!f) continue;
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, dev, strlen(dev))) {
                fclose(f);
                return 1;
            }
        fclose(f);
    }
    return 0;
}
static void sys_line(const char *disk, const char *what, char *out, size_t n)
{
    char p[200];
    snprintf(p, sizeof p, "/sys/block/%s/%s", disk, what);
    out[0] = 0;
    FILE *f = fopen(p, "r");
    if (!f) return;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == ' '))
        out[--l] = 0;
}
int tt_list_drives(tt_drive *d, int max)
{
    int cnt = 0;
    for (int i = 0; i < 26 && cnt < max; i++) {
        char disk[8], dev[16], sz[32];
        snprintf(disk, sizeof disk, "sd%c", 'a' + i);
        snprintf(dev, sizeof dev, "/dev/%s", disk);
        sys_line(disk, "size", sz, sizeof sz);
        if (!sz[0] || !strtoull(sz, NULL, 10) || in_use(dev)) continue;
        tt_drive *x = &d[cnt++];
        memset(x, 0, sizeof *x);
        snprintf(x->path, sizeof x->path, "%s", dev);
        sys_line(disk, "device/model", x->name, sizeof x->name);
        x->size = strtoull(sz, NULL, 10) * 512;
    }
    return cnt;
}
#endif
#ifdef _WIN32
int tt_list_drives(tt_drive *d, int max)
{
    int cnt = 0;
    for (int i = 0; i < 16 && cnt < max; i++) {
        tt_drive *x = &d[cnt];
        memset(x, 0, sizeof *x);
        snprintf(x->path, sizeof x->path, "\\\\.\\PhysicalDrive%d", i);
        tt_src *s = tt_src_file(x->path, 0); /* needs administrator rights */
        if (!s) continue;
        x->size = s->size > 0 ? (uint64_t)s->size : 0;
        tt_close(s);
        cnt++;
    }
    return cnt;
}
#endif
