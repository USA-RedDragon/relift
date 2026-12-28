/**
 * @file hostfs2_win.c
 * @brief hostfs2.h on a Windows host. Its file systems hold no device or
 * socket nodes, so a node is refused with EPERM, as the Linux kernel refuses
 * one on a file system without them, after the checks the kernel makes
 * first. A flush writes the file's buffers (FlushFileBuffers); a flush of
 * every file or a whole file system needs administrator rights on Windows,
 * so sync and syncfs flush the file given, or nothing. Space is allocated
 * with the file's allocation size where the file system takes one (a file
 * system that has none still grows the file), holes and zeroed ranges are written as
 * zeros, an exchange of two names goes through a third name, and a
 * descriptor's access is read from its attributes.
 */
#include "hostfs2.h"

#if defined(_WIN32)

#include "abi.h"

#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

#define PATH_MAX_W 32768

enum { FL_KEEP = 1, FL_PUNCH = 2, FL_ZERO = 0x10 };

static HANDLE handle_of(int fd) { return (HANDLE)_get_osfhandle(fd); }

static int64_t win_error(void)
{
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return -L_ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return -L_EACCES;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return -L_EEXIST;
    case ERROR_DIRECTORY:
        return -L_ENOTDIR;
    case ERROR_INVALID_HANDLE:
        return -L_EBADF;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return -L_ENOSPC;
    case ERROR_NOT_SAME_DEVICE:
        return -L_EXDEV;
    case ERROR_DIR_NOT_EMPTY:
        return -L_ENOTEMPTY;
    default:
        return -L_EIO;
    }
}

int64_t hio_mknod(int dir, const char *path, uint32_t mode, uint32_t major, uint32_t minor)
{
    (void)mode;
    (void)major;
    (void)minor;
    l_stat st;
    int64_t rc = hio_stat(dir, path, true, &st);
    if (rc == 0)
        return -L_EEXIST;
    if (rc != -L_ENOENT)
        return rc;
    char parent[4096];
    size_t n = strlen(path);
    if (n >= sizeof parent)
        return -L_ENAMETOOLONG;
    memcpy(parent, path, n + 1);
    while (n > 0 && (parent[n - 1] == '/' || parent[n - 1] == '\\'))
        parent[--n] = 0;
    while (n > 0 && parent[n - 1] != '/' && parent[n - 1] != '\\')
        n--;
    if (n == 0)
        return -L_EPERM;
    parent[n] = 0;
    rc = hio_stat(dir, parent, false, &st);
    if (rc < 0)
        return rc;
    return (st.st_mode & L_S_IFMT) == L_S_IFDIR ? -L_EPERM : -L_ENOTDIR;
}

int64_t hio_fchdir(int fd)
{
    wchar_t w[PATH_MAX_W];
    DWORD n = GetFinalPathNameByHandleW(handle_of(fd), w, PATH_MAX_W, FILE_NAME_NORMALIZED);
    if (n == 0 || n >= PATH_MAX_W)
        return -L_EBADF;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(handle_of(fd), &info))
        return win_error();
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return -L_ENOTDIR;
    return SetCurrentDirectoryW(w) ? 0 : win_error();
}

void hio_sync(void) {}

int64_t hio_syncfs(int fd)
{
    FlushFileBuffers(handle_of(fd));
    return 0;
}

int64_t hio_sync_range(int fd, int64_t off, int64_t n, uint32_t flags)
{
    (void)off;
    (void)n;
    if (flags & 6)
        FlushFileBuffers(handle_of(fd));
    return 0;
}

/** @brief Writes zeros over [off, end) of h: 0 or -errno. */
static int64_t write_zeros(HANDLE h, int64_t off, int64_t end)
{
    static const char zeros[65536];
    while (off < end) {
        DWORD n = end - off < (int64_t)sizeof zeros ? (DWORD)(end - off) : (DWORD)sizeof zeros, w = 0;
        OVERLAPPED o;
        memset(&o, 0, sizeof o);
        o.Offset = (DWORD)off;
        o.OffsetHigh = (DWORD)(off >> 32);
        if (!WriteFile(h, zeros, n, &w, &o))
            return win_error();
        off += w;
    }
    return 0;
}

int64_t hio_fallocate(int fd, uint32_t mode, int64_t off, int64_t len)
{
    HANDLE h = handle_of(fd);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size))
        return win_error();
    int64_t end = off + len, cur = size.QuadPart;
    int64_t rc = 0;
    switch (mode & ~(uint32_t)FL_KEEP) {
    case 0:
        if (end > cur) {
            FILE_ALLOCATION_INFO a;
            a.AllocationSize.QuadPart = end;
            if (!SetFileInformationByHandle(h, FileAllocationInfo, &a, sizeof a)) {
                DWORD e = GetLastError();
                if (e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL || e == ERROR_ACCESS_DENIED || e == ERROR_INVALID_HANDLE)
                    return win_error();
            }
        }
        break;
    case FL_PUNCH:
        return write_zeros(h, off, end < cur ? end : cur);
    case FL_ZERO:
        rc = write_zeros(h, off, end < cur ? end : cur);
        break;
    default:
        return -L_ENOTSUP;
    }
    if (rc == 0 && !(mode & FL_KEEP) && end > cur) {
        FILE_END_OF_FILE_INFO e;
        e.EndOfFile.QuadPart = end;
        if (!SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e))
            rc = win_error();
    }
    return rc;
}

/** @brief The wide path of path under dir: 0 or -errno. */
static int64_t wide_at(int dir, const char *path, wchar_t *out)
{
    wchar_t rel[PATH_MAX_W];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, rel, PATH_MAX_W))
        return -L_ENAMETOOLONG;
    bool abs = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
    if (dir == HIO_CWD || abs) {
        wcscpy(out, rel);
        return 0;
    }
    DWORD n = GetFinalPathNameByHandleW(handle_of(dir), out, PATH_MAX_W, FILE_NAME_NORMALIZED);
    if (n == 0 || n + wcslen(rel) + 2 >= PATH_MAX_W)
        return -L_EBADF;
    wcscat(out, L"\\");
    wcscat(out, rel);
    return 0;
}

int64_t hio_rename2(int od, const char *op, int nd, const char *np, uint32_t flags)
{
    wchar_t a[PATH_MAX_W], b[PATH_MAX_W];
    int64_t rc = wide_at(od, op, a);
    if (rc == 0)
        rc = wide_at(nd, np, b);
    if (rc < 0)
        return rc;
    if (GetFileAttributesW(a) == INVALID_FILE_ATTRIBUTES)
        return win_error();
    if (flags & 4)
        return -L_EINVAL;
    if (flags & 1)
        return MoveFileExW(a, b, 0) ? 0 : win_error();
    if (!(flags & 2))
        return MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0 : win_error();
    if (GetFileAttributesW(b) == INVALID_FILE_ATTRIBUTES)
        return win_error();
    wchar_t t[PATH_MAX_W + 16];
    if (wcslen(b) + 16 >= PATH_MAX_W)
        return -L_ENAMETOOLONG;
    wcscpy(t, b);
    wcscat(t, L".relift-swap");
    if (!MoveFileExW(b, t, 0))
        return win_error();
    if (!MoveFileExW(a, b, 0)) {
        rc = win_error();
        MoveFileExW(t, b, 0);
        return rc;
    }
    return MoveFileExW(t, a, 0) ? 0 : win_error();
}

int64_t hio_access_fd(int fd, uint32_t mode)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(handle_of(fd), &info))
        return win_error();
    if ((mode & 2) && (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return -L_EACCES;
    return 0;
}

int64_t hio_ustat(uint32_t dev, uint64_t *bfree, uint64_t *ffree)
{
    wchar_t drives[512];
    DWORD n = GetLogicalDriveStringsW(512, drives);
    for (wchar_t *d = drives; n && d < drives + n && *d; d += wcslen(d) + 1) {
        DWORD serial = 0;
        if (!GetVolumeInformationW(d, NULL, 0, &serial, NULL, NULL, NULL, 0) || serial != dev)
            continue;
        ULARGE_INTEGER avail, total, freeb;
        if (!GetDiskFreeSpaceExW(d, &avail, &total, &freeb))
            return win_error();
        *bfree = freeb.QuadPart / 4096;
        *ffree = 0;
        return 0;
    }
    return -L_EINVAL;
}

int64_t hio_setfsid(bool group, uint32_t id)
{
    (void)id;
    return group ? (int64_t)hio_gid() : (int64_t)hio_uid();
}

int64_t hio_rw2(int fd, bool write, const hio_iov *v, int n, int64_t off, uint32_t flags)
{
    if (flags & 0xc0)
        return -L_ENOTSUP;
    HANDLE h = handle_of(fd);
    if ((flags & 0x10) && write) {
        LARGE_INTEGER size;
        if (!GetFileSizeEx(h, &size))
            return win_error();
        if (off != -1)
            off = size.QuadPart;
        else if (hio_lseek(fd, 0, 2) < 0)
            return win_error();
    }
    int64_t done = 0, rc = 0;
    for (int i = 0; i < n; i++) {
        if (!v[i].len)
            continue;
        int64_t r;
        if (off == -1)
            r = write ? hio_write(fd, v[i].base, v[i].len) : hio_read(fd, v[i].base, v[i].len);
        else
            r = write ? hio_pwrite(fd, v[i].base, v[i].len, (uint64_t)(off + done)) : hio_pread(fd, v[i].base, v[i].len, (uint64_t)(off + done));
        if (r < 0) {
            rc = r;
            break;
        }
        done += r;
        if ((size_t)r < v[i].len)
            break;
    }
    if (write && done > 0 && (flags & 6))
        FlushFileBuffers(h);
    return done ? done : rc;
}

int64_t hio_fd_path(int fd, char *buf, size_t cap)
{
    wchar_t w[PATH_MAX_W];
    DWORD n = GetFinalPathNameByHandleW(handle_of(fd), w, PATH_MAX_W, FILE_NAME_NORMALIZED);
    if (n == 0 || n >= PATH_MAX_W)
        return -L_EBADF;
    const wchar_t *s = wcsncmp(w, L"\\\\?\\", 4) == 0 ? w + 4 : w;
    int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, (int)cap, NULL, NULL);
    if (len <= 0)
        return -L_ENAMETOOLONG;
    for (char *p = buf; *p; p++)
        if (*p == '\\')
            *p = '/';
    return len - 1;
}

/** @brief tee by PeekNamedPipe, which reads an anonymous pipe's bytes without taking them. */
int64_t hio_tee(int in, int out, int in_writer, uint64_t len, uint32_t flags)
{
    (void)in_writer;
    (void)flags;
    static char buf[65536];
    DWORD want = len < sizeof buf ? (DWORD)len : (DWORD)sizeof buf, got = 0, avail = 0;
    if (!PeekNamedPipe(handle_of(in), buf, want, &got, &avail, NULL))
        return win_error();
    if (!got)
        return 0;
    return hio_write(out, buf, got);
}

int64_t hio_eventfd_set_nonblock(int fd, bool on)
{
    (void)fd;
    (void)on;
    return -L_ENOSYS;
}

int64_t hio_eventfd_get_nonblock(int fd)
{
    (void)fd;
    return -L_ENOSYS;
}

bool hio_is_eventfd(int fd)
{
    (void)fd;
    return false;
}

int64_t hio_ioprio(bool set, int which, int32_t who, uint32_t v)
{
    (void)set;
    (void)which;
    (void)who;
    (void)v;
    return -L_ENOSYS;
}

/** @brief A Windows host runs only the guest's own process (no fork), so any other pid is ESRCH; the process's own pidfd is a pipe's read end, which stays unreadable while the process lives. */
int64_t hio_pidfd_open(int32_t pid)
{
    if (pid >= 0 && pid != (int32_t)hio_pid())
        return -L_ESRCH;
    int fds[2];
    int64_t rc = hio_pipe(fds);
    return rc < 0 ? rc : fds[0];
}

int64_t hio_lock_byte(int fd, uint32_t byte, hio_byte_op op)
{
    (void)fd;
    (void)byte;
    (void)op;
    return -L_ENOSYS;
}

void *hio_shared_alloc(size_t n, int *fd) { return *fd < 0 ? calloc(1, n) : NULL; }

void *hio_shared_registry(size_t n, int *fd) { return hio_shared_alloc(n, fd); }

int64_t hio_aio_owner(int fd)
{
    (void)fd;
    return -L_ENOSYS;
}

int64_t hio_aio_ledger(int fd, bool create, void **pages)
{
    (void)fd;
    (void)create;
    (void)pages;
    return -L_ENOSYS;
}

void hio_shared_free(void *p, size_t n)
{
    (void)n;
    free(p);
}

void hio_yield(void) { SwitchToThread(); }

bool hio_pid_alive(int32_t pid)
{
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!p)
        return GetLastError() == ERROR_ACCESS_DENIED;
    bool alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    CloseHandle(p);
    return alive;
}

#endif
