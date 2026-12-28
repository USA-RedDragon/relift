/**
 * @file hostfs2_wasi.c
 * @brief hostfs2.h on a WASI host: files and directories only. There are no
 * device or socket nodes, no pipes, no other processes and no kernel
 * synchronisation calls, so each call answers as a Linux kernel does when the
 * facility is not there; the path of a directory descriptor is the one
 * hostio_wasi.c noted when it opened it.
 */
#include "hostfs2.h"

#if defined(__wasi__)

#include "hostwasi.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <wasi/api.h>

int lx_errno(int e);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

static int dirfd_of(int dir) { return dir == HIO_CWD ? AT_FDCWD : dir; }

enum { FL_KEEP = 1, FL_PUNCH = 2, FL_ZERO = 0x10, SFR_WRITE = 2, SFR_WAIT_AFTER = 4 };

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

void hio_yield(void)
{
    if (__wasi_sched_yield() != 0)
        return;
}

bool hio_pid_alive(int32_t pid) { return pid == hio_pid(); }

int64_t hio_ustat(uint32_t dev, uint64_t *bfree, uint64_t *ffree)
{
    (void)dev;
    (void)bfree;
    (void)ffree;
    return -L_EINVAL;
}

int64_t hio_setfsid(bool group, uint32_t id)
{
    (void)id;
    return group ? (int64_t)hio_gid() : (int64_t)hio_uid();
}

int64_t hio_fchdir(int fd)
{
    const char *p = hwasi_fd_path(fd);
    struct stat st;
    if (fstat(fd, &st) < 0)
        return fail();
    if (!S_ISDIR(st.st_mode))
        return -L_ENOTDIR;
    if (!p)
        return -L_ENOSYS;
    return chdir(p) < 0 ? fail() : 0;
}

void hio_sync(void) {}

int64_t hio_mknod(int dir, const char *path, uint32_t mode, uint32_t major, uint32_t minor)
{
    (void)major;
    (void)minor;
    uint32_t type = mode & L_S_IFMT;
    if (type != 0 && type != L_S_IFREG)
        return -L_EPERM;
    int fd = openat(dirfd_of(dir), path, O_WRONLY | O_CREAT | O_EXCL, (mode_t)(mode & 07777));
    if (fd < 0)
        return fail();
    close(fd);
    return 0;
}

int64_t hio_syncfs(int fd) { return fsync(fd) < 0 ? fail() : 0; }

int64_t hio_sync_range(int fd, int64_t off, int64_t n, uint32_t flags)
{
    (void)off;
    (void)n;
    if (!(flags & (SFR_WRITE | SFR_WAIT_AFTER)))
        return 0;
    if (fsync(fd) < 0 && errno != EBADF && errno != EINVAL)
        return fail();
    return 0;
}

static int64_t write_zeros(int fd, int64_t off, int64_t end)
{
    static const char zeros[65536];
    while (off < end) {
        size_t n = end - off < (int64_t)sizeof zeros ? (size_t)(end - off) : sizeof zeros;
        ssize_t w = pwrite(fd, zeros, n, (off_t)off);
        if (w < 0)
            return fail();
        off += w;
    }
    return 0;
}

int64_t hio_fallocate(int fd, uint32_t mode, int64_t off, int64_t len)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return fail();
    int64_t end = off + len, size = (int64_t)st.st_size;
    switch (mode & ~(uint32_t)FL_KEEP) {
    case 0:
        if (!(mode & FL_KEEP) && end > size && ftruncate(fd, (off_t)end) < 0)
            return fail();
        return 0;
    case FL_PUNCH:
        return write_zeros(fd, off, end < size ? end : size);
    case FL_ZERO: {
        int64_t rc = write_zeros(fd, off, end < size ? end : size);
        if (rc == 0 && !(mode & FL_KEEP) && end > size && ftruncate(fd, (off_t)end) < 0)
            rc = fail();
        return rc;
    }
    default:
        return -L_ENOTSUP;
    }
}

int64_t hio_rename2(int od, const char *op, int nd, const char *np, uint32_t flags)
{
    struct stat st;
    if (fstatat(dirfd_of(od), op, &st, AT_SYMLINK_NOFOLLOW) < 0)
        return fail();
    if (flags & 6)
        return -L_EINVAL;
    if (fstatat(dirfd_of(nd), np, &st, AT_SYMLINK_NOFOLLOW) == 0)
        return -L_EEXIST;
    return renameat(dirfd_of(od), op, dirfd_of(nd), np) < 0 ? fail() : 0;
}

enum { RWF_DSYNC_ = 2, RWF_SYNC_ = 4, RWF_APPEND_ = 0x10, RWF_NOAPPEND_ = 0x20, RWF_ATOMIC_ = 0x40, RWF_DONTCACHE_ = 0x80 };

int64_t hio_rw2(int fd, bool write, const hio_iov *v, int n, int64_t off, uint32_t flags)
{
    if (flags & (RWF_ATOMIC_ | RWF_DONTCACHE_))
        return -L_ENOTSUP;
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0)
        return fail();
    bool cleared = false;
    if (write && (flags & RWF_APPEND_) && !(fl & O_APPEND)) {
        struct stat st;
        if (fstat(fd, &st) < 0)
            return fail();
        if (off != -1)
            off = (int64_t)st.st_size;
        else if (lseek(fd, 0, SEEK_END) < 0)
            return fail();
    }
    if (write && (flags & RWF_NOAPPEND_) && (fl & O_APPEND) && off != -1) {
        if (fcntl(fd, F_SETFL, fl & ~O_APPEND) < 0)
            return fail();
        cleared = true;
    }
    int64_t done = 0, rc = 0;
    for (int i = 0; i < n; i++) {
        if (!v[i].len)
            continue;
        ssize_t r;
        if (off == -1)
            r = write ? writev(fd, &(struct iovec){ v[i].base, v[i].len }, 1) : readv(fd, &(struct iovec){ v[i].base, v[i].len }, 1);
        else
            r = write ? pwrite(fd, v[i].base, v[i].len, (off_t)(off + done)) : pread(fd, v[i].base, v[i].len, (off_t)(off + done));
        if (r < 0) {
            rc = fail();
            break;
        }
        done += r;
        if ((size_t)r < v[i].len)
            break;
    }
    if (cleared)
        fcntl(fd, F_SETFL, fl);
    if (write && done > 0 && (flags & (RWF_DSYNC_ | RWF_SYNC_)))
        fsync(fd);
    return done ? done : rc;
}

int64_t hio_tee(int in, int out, int in_writer, uint64_t len, uint32_t flags)
{
    (void)in;
    (void)out;
    (void)in_writer;
    (void)len;
    (void)flags;
    return -L_EINVAL;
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

int64_t hio_pidfd_open(int32_t pid)
{
    if (pid >= 0 && pid != hio_pid())
        return -L_ESRCH;
    return -L_ENOSYS;
}

int64_t hio_fd_path(int fd, char *buf, size_t cap)
{
    const char *p = hwasi_fd_path(fd);
    if (!p) {
        struct stat st;
        return fstat(fd, &st) < 0 ? fail() : -L_ENOTSUP;
    }
    size_t n = strlen(p);
    if (n >= cap)
        return -L_ENAMETOOLONG;
    memcpy(buf, p, n + 1);
    return (int64_t)n;
}

int64_t hio_access_fd(int fd, uint32_t mode)
{
    (void)mode;
    struct stat st;
    return fstat(fd, &st) < 0 ? fail() : 0;
}

#endif
