/**
 * @file hostfsx_wasi.c
 * @brief Ownership, fchmod, locks, memfd and extended attributes on a WASI
 * host. WASI files have one fixed owner and no permission bits to change;
 * the process is the only one, so a lock never conflicts with another
 * process's. Each call answers as Linux does on a file system with those
 * limits (vfat's fixed owner, no extended attributes).
 */
#include "hostio.h"

#if defined(__wasi__)

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wasi/api.h>

int lx_errno(int e);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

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
    l_stat st;
    (void)mode;
    int64_t rc = hio_fstat(fd, &st);
    return rc < 0 ? rc : -L_EPERM;
}

int64_t hio_lock(int fd, bool get, bool ofd, int16_t *type, int16_t whence, int64_t *start, int64_t *len, int32_t *pid)
{
    (void)whence;
    (void)start;
    (void)len;
    (void)pid;
    if (ofd)
        return -L_EINVAL;
    l_stat st;
    int64_t rc = hio_fstat(fd, &st);
    if (rc < 0)
        return rc;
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

int64_t hio_memfd(const char *name, uint32_t flags)
{
    (void)name;
    (void)flags;
    const char *dir = getenv("TMPDIR");
    char path[4096];
    for (int attempt = 0; attempt < 100; attempt++) {
        uint32_t r;
        if (__wasi_random_get((uint8_t *)&r, sizeof r) != 0)
            return -L_ENOSYS;
        snprintf(path, sizeof path, "%s/relift-memfd-%08x", dir && *dir ? dir : "/tmp", (unsigned)r);
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            unlink(path);
            return fd;
        }
        if (errno != EEXIST)
            return fail();
    }
    return -L_EEXIST;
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
