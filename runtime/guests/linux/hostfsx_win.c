/**
 * @file hostfsx_win.c
 * @brief Ownership and extended attributes on a Windows host: the host has
 * neither in the POSIX sense, so ownership changes succeed when they keep
 * the ids and fail with EPERM otherwise, as on a Linux file system with one
 * fixed owner, and the attribute calls report ENOTSUP.
 */
#include "hostio.h"

#if defined(_WIN32)

#include <io.h>
#include <sys/stat.h>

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

int64_t hio_fchmod(int fd, uint32_t mode)
{
    (void)fd;
    (void)mode;
    return 0;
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
    (void)fd;
    (void)op;
    return 0;
}

int64_t hio_memfd(const char *name, uint32_t flags)
{
    (void)name;
    (void)flags;
    return -L_ENOSYS;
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
    (void)what;
    (void)fd;
    (void)path;
    (void)nofollow;
    (void)name;
    (void)value;
    (void)size;
    (void)flags;
    return -L_ENOTSUP;
}

#endif
