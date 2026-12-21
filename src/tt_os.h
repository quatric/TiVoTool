/* Thin OS layer: positioned file I/O, raw device sizes, time, randomness. */
#ifndef TT_OS_H
#define TT_OS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
typedef HANDLE tt_fd;
#define TT_BADFD INVALID_HANDLE_VALUE

static inline void tt_u8to16(const char *s, wchar_t *w, int n)
{
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
}
static inline tt_fd tt_fd_open(const char *path, int rw)
{
    wchar_t w[1024];
    tt_u8to16(path, w, 1024);
    return CreateFileW(w, rw ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
}
static inline tt_fd tt_fd_create(const char *path)
{
    wchar_t w[1024];
    tt_u8to16(path, w, 1024);
    return CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                       NULL);
}
static inline void tt_fd_close(tt_fd f)
{
    CloseHandle(f);
}
static inline int64_t tt_pread(tt_fd f, void *b, size_t n, uint64_t off)
{
    OVERLAPPED o = {0};
    DWORD r = 0;
    o.Offset = (DWORD)off;
    o.OffsetHigh = (DWORD)(off >> 32);
    if (n > 0x40000000) n = 0x40000000;
    if (!ReadFile(f, b, (DWORD)n, &r, &o)) return -1;
    return r;
}
static inline int64_t tt_pwrite(tt_fd f, const void *b, size_t n, uint64_t off)
{
    OVERLAPPED o = {0};
    DWORD r = 0;
    o.Offset = (DWORD)off;
    o.OffsetHigh = (DWORD)(off >> 32);
    if (n > 0x40000000) n = 0x40000000;
    if (!WriteFile(f, b, (DWORD)n, &r, &o)) return -1;
    return r;
}
static inline int tt_fd_sync(tt_fd f)
{
    return FlushFileBuffers(f) ? 0 : -1;
}
static inline int64_t tt_fd_size(tt_fd f)
{
    LARGE_INTEGER l;
    return GetFileSizeEx(f, &l) ? l.QuadPart : -1;
}
static inline int tt_fd_truncate(tt_fd f, int64_t n)
{
    LARGE_INTEGER l;
    l.QuadPart = n;
    return SetFilePointerEx(f, l, NULL, FILE_BEGIN) && SetEndOfFile(f) ? 0 : -1;
}
static inline int tt_fd_is_device(tt_fd f, int64_t *size, uint32_t *bs)
{
    DISK_GEOMETRY_EX g;
    DWORD r;
    if (GetFileType(f) == FILE_TYPE_DISK && tt_fd_size(f) > 0) return 0;
    if (DeviceIoControl(f, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &g, sizeof g, &r, NULL)) {
        *size = g.DiskSize.QuadPart;
        *bs = g.Geometry.BytesPerSector;
        return 1;
    }
    return 0;
}
static inline void tt_random(void *p, size_t n)
{
    typedef BOOLEAN(WINAPI * rf)(PVOID, ULONG);
    HMODULE m = LoadLibraryA("advapi32.dll");
    rf f = m ? (rf)GetProcAddress(m, "SystemFunction036") : NULL;
    if (f)
        f(p, (ULONG)n);
    else
        for (size_t i = 0; i < n; i++)
            ((unsigned char *)p)[i] = (unsigned char)rand();
}
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/disk.h>
#include <sys/ioctl.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
typedef int tt_fd;
#define TT_BADFD (-1)

static inline tt_fd tt_fd_open(const char *path, int rw)
{
    return open(path, rw ? O_RDWR : O_RDONLY);
}
static inline tt_fd tt_fd_create(const char *path)
{
    return open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
}
static inline void tt_fd_close(tt_fd f)
{
    close(f);
}
static inline int64_t tt_pread(tt_fd f, void *b, size_t n, uint64_t off)
{
    return pread(f, b, n, (off_t)off);
}
static inline int64_t tt_pwrite(tt_fd f, const void *b, size_t n, uint64_t off)
{
    return pwrite(f, b, n, (off_t)off);
}
static inline int tt_fd_sync(tt_fd f)
{
#ifdef __APPLE__
    if (!ioctl(f, DKIOCSYNCHRONIZECACHE)) return 0;
#endif
    return fsync(f);
}
static inline int64_t tt_fd_size(tt_fd f)
{
    struct stat st;
    return fstat(f, &st) ? -1 : (int64_t)st.st_size;
}
static inline int tt_fd_truncate(tt_fd f, int64_t n)
{
    return ftruncate(f, (off_t)n);
}
static inline int tt_fd_is_device(tt_fd f, int64_t *size, uint32_t *bs)
{
    struct stat st;
    if (fstat(f, &st) || !(S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode))) return 0;
#ifdef __APPLE__
    uint64_t cnt = 0;
    uint32_t b = 512;
    ioctl(f, DKIOCGETBLOCKSIZE, &b);
    ioctl(f, DKIOCGETBLOCKCOUNT, &cnt);
    *size = (int64_t)(cnt * b);
    *bs = b;
#elif defined(__linux__)
    uint64_t sz = 0;
    int b = 512;
    ioctl(f, BLKGETSIZE64, &sz);
    ioctl(f, BLKSSZGET, &b);
    *size = (int64_t)sz;
    *bs = (uint32_t)b;
#else
    *size = st.st_size;
    *bs = 512;
#endif
    return 1;
}
static inline void tt_random(void *p, size_t n)
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t r = fread(p, 1, n, f);
        (void)r;
        fclose(f);
    } else
        for (size_t i = 0; i < n; i++)
            ((unsigned char *)p)[i] = (unsigned char)rand();
}
#endif

static inline int64_t tt_now(void)
{
    return (int64_t)time(NULL);
}

#endif
