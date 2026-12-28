/**
 * @file hostfsx_win.c
 * @brief Ownership and extended attributes on a Windows host: the host has
 * neither in the POSIX sense, so ownership changes succeed when they keep
 * the ids and fail with EPERM otherwise, as on a Linux file system with one
 * fixed owner, and the attribute calls find the file first, then list no
 * attributes and report ENOTSUP for the rest, as Linux answers on vfat.
 * A mode change keeps only the write bit (the read-only attribute), and a
 * memfd is a temporary file removed when its last handle closes.
 */
#include "hostio.h"

#if defined(_WIN32)

#include <fcntl.h>
#include <io.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>

/** @brief An ownership change on a file system with one fixed owner, as Linux answers on vfat: keeping the ids is allowed, any other id EPERM. */
static int64_t fixed_owner(int64_t uid, int64_t gid)
{
    if ((uid != -1 && uid != (int64_t)hio_uid()) || (gid != -1 && gid != (int64_t)hio_gid()))
        return -L_EPERM;
    return 0;
}

int64_t hio_chown(int dir, const char *path, int64_t uid, int64_t gid, bool nofollow)
{
    l_stat st;
    int64_t rc = hio_stat(dir, path, nofollow, &st);
    return rc < 0 ? rc : fixed_owner(uid, gid);
}

int64_t hio_fchown(int fd, int64_t uid, int64_t gid)
{
    l_stat st;
    int64_t rc = hio_fstat(fd, &st);
    return rc < 0 ? rc : fixed_owner(uid, gid);
}

/** @brief The only mode bit a Windows file keeps is whether it may be written (FILE_ATTRIBUTE_READONLY), set from the owner's write bit as hio_chmod sets it. */
int64_t hio_fchmod(int fd, uint32_t mode)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -L_EBADF;
    FILE_BASIC_INFO b;
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b))
        return 0;
    DWORD a = (mode & 0222) ? (b.FileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY) : (b.FileAttributes | FILE_ATTRIBUTE_READONLY);
    if (a == b.FileAttributes)
        return 0;
    b.FileAttributes = a ? a : FILE_ATTRIBUTE_NORMAL;
    memset(&b.CreationTime, 0, sizeof b.CreationTime);
    memset(&b.LastAccessTime, 0, sizeof b.LastAccessTime);
    memset(&b.LastWriteTime, 0, sizeof b.LastWriteTime);
    memset(&b.ChangeTime, 0, sizeof b.ChangeTime);
    return SetFileInformationByHandle(h, FileBasicInfo, &b, sizeof b) ? 0 : -L_EACCES;
}

int64_t hio_lock(int fd, bool get, bool ofd, int16_t *type, int16_t whence, int64_t *start, int64_t *len, int32_t *pid)
{
    (void)fd;
    (void)ofd;
    (void)whence;
    (void)start;
    (void)len;
    (void)pid;
    if (get)
        *type = 2;
    return 0;
}

int64_t hio_flock(int fd, int op)
{
    (void)op;
    l_stat st;
    int64_t rc = hio_fstat(fd, &st);
    return rc < 0 ? rc : -L_ENOSYS;
}

/** @brief An anonymous file: a temporary file in the user's temporary folder, removed when its last handle closes (FILE_FLAG_DELETE_ON_CLOSE), so it holds no name the guest can reach. */
int64_t hio_memfd(const char *name, uint32_t flags)
{
    (void)name;
    (void)flags;
    wchar_t dir[MAX_PATH + 1], path[MAX_PATH + 1];
    if (!GetTempPathW(MAX_PATH + 1, dir) || !GetTempFileNameW(dir, L"rlm", 0, path))
        return -L_ENFILE;
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DeleteFileW(path);
        return -L_ENFILE;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return -L_EMFILE;
    }
    return fd;
}

int64_t hio_seals(int fd, bool add, uint32_t seals)
{
    (void)fd;
    (void)add;
    (void)seals;
    return -L_EINVAL;
}

int64_t hio_xattr(char what, int fd, const char *path, bool nofollow, const char *name, void *value, size_t size, int flags)
{
    (void)name;
    (void)value;
    (void)size;
    (void)flags;
    l_stat st;
    int64_t rc = path ? hio_stat(HIO_CWD, path, nofollow, &st) : hio_fstat(fd, &st);
    if (rc < 0)
        return rc;
    return what == 'l' ? 0 : -L_ENOTSUP;
}

#endif
