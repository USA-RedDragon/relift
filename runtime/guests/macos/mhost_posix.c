/**
 * @file mhost_posix.c
 * @brief mhost.h's file calls over POSIX: Linux, Android, macOS and iOS.
 */
#if !defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/sysmacros.h>
#endif

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

static int dir_of(int dir) { return dir == MH_CWD ? AT_FDCWD : dir; }

static int host_flags(uint32_t f)
{
    int o = (f & MH_O_RDWR) ? O_RDWR : (f & MH_O_WRONLY) ? O_WRONLY : O_RDONLY;
    if (f & MH_O_NONBLOCK)
        o |= O_NONBLOCK;
    if (f & MH_O_APPEND)
        o |= O_APPEND;
    if (f & MH_O_NOFOLLOW)
        o |= O_NOFOLLOW;
    if (f & MH_O_CREAT)
        o |= O_CREAT;
    if (f & MH_O_TRUNC)
        o |= O_TRUNC;
    if (f & MH_O_EXCL)
        o |= O_EXCL;
    if (f & MH_O_DIRECTORY)
        o |= O_DIRECTORY;
    return o | O_CLOEXEC;
}

static void from_host(const struct stat *s, mh_file *st)
{
    memset(st, 0, sizeof *st);
    st->dev = (uint64_t)s->st_dev;
    st->ino = (uint64_t)s->st_ino;
    st->rdev = (uint64_t)s->st_rdev;
    st->size = (uint64_t)s->st_size;
    st->blocks = (uint64_t)s->st_blocks;
    st->mode = (uint32_t)s->st_mode;
    st->nlink = (uint32_t)s->st_nlink;
    st->uid = (uint32_t)s->st_uid;
    st->gid = (uint32_t)s->st_gid;
    st->blksize = (uint32_t)s->st_blksize;
#if defined(__APPLE__)
    st->flags = (uint32_t)s->st_flags;
    const struct timespec *t[4] = { &s->st_atimespec, &s->st_mtimespec, &s->st_ctimespec, &s->st_birthtimespec };
#else
    const struct timespec *t[4] = { &s->st_atim, &s->st_mtim, &s->st_ctim, &s->st_ctim };
#endif
    int64_t *o[4] = { st->atime, st->mtime, st->ctime, st->btime };
    for (int i = 0; i < 4; i++) {
        o[i][0] = (int64_t)t[i]->tv_sec;
        o[i][1] = (int64_t)t[i]->tv_nsec;
    }
}

int64_t mh_open(int dir, const char *path, uint32_t flags, uint32_t mode)
{
    int fd = openat(dir_of(dir), path, host_flags(flags), (mode_t)mode);
    return fd < 0 ? fail() : fd;
}

int64_t mh_close(int fd) { return close(fd) == 0 ? 0 : fail(); }

int64_t mh_read(int fd, void *buf, size_t n)
{
    ssize_t k = read(fd, buf, n);
    return k < 0 ? fail() : k;
}

int64_t mh_write(int fd, const void *buf, size_t n)
{
    ssize_t k = write(fd, buf, n);
    return k < 0 ? fail() : k;
}

int64_t mh_pread(int fd, void *buf, size_t n, uint64_t off)
{
    ssize_t k = pread(fd, buf, n, (off_t)off);
    return k < 0 ? fail() : k;
}

int64_t mh_lseek(int fd, int64_t off, int whence)
{
    off_t o = lseek(fd, (off_t)off, whence);
    return o < 0 ? fail() : o;
}

int64_t mh_fstat(int fd, mh_file *st)
{
    struct stat s;
    if (fstat(fd, &s) != 0)
        return fail();
    from_host(&s, st);
    return 0;
}

int64_t mh_stat(int dir, const char *path, bool nofollow, mh_file *st)
{
    struct stat s;
    if (fstatat(dir_of(dir), path, &s, nofollow ? AT_SYMLINK_NOFOLLOW : 0) != 0)
        return fail();
    from_host(&s, st);
    return 0;
}

int64_t mh_access(int dir, const char *path, int mode) { return faccessat(dir_of(dir), path, mode, 0) == 0 ? 0 : fail(); }

int64_t mh_chdir(const char *path) { return chdir(path) == 0 ? 0 : fail(); }

int64_t mh_fchdir(int fd) { return fchdir(fd) == 0 ? 0 : fail(); }

bool mh_isatty(int fd) { return isatty(fd) != 0; }

int64_t mh_realpath(const char *path, char *buf, size_t n)
{
    char real[PATH_MAX];
    if (!realpath(path, real))
        return fail();
    if (strlen(real) >= n)
        return -63;
    memcpy(buf, real, strlen(real) + 1);
    return 0;
}

uint32_t mh_pid(void) { return (uint32_t)getpid(); }

int64_t mh_pwrite(int fd, const void *buf, size_t n, uint64_t off)
{
    ssize_t k = pwrite(fd, buf, n, (off_t)off);
    return k < 0 ? fail() : k;
}

int64_t mh_chmod(int dir, const char *path, uint32_t mode, bool nofollow)
{
    return fchmodat(dir_of(dir), path, (mode_t)(mode & 07777), nofollow ? AT_SYMLINK_NOFOLLOW : 0) == 0 ? 0 : fail();
}

int64_t mh_fchmod(int fd, uint32_t mode) { return fchmod(fd, (mode_t)(mode & 07777)) == 0 ? 0 : fail(); }

int64_t mh_chown(int dir, const char *path, uint32_t uid, uint32_t gid, bool nofollow)
{
    return fchownat(dir_of(dir), path, (uid_t)uid, (gid_t)gid, nofollow ? AT_SYMLINK_NOFOLLOW : 0) == 0 ? 0 : fail();
}

int64_t mh_fchown(int fd, uint32_t uid, uint32_t gid) { return fchown(fd, (uid_t)uid, (gid_t)gid) == 0 ? 0 : fail(); }

int64_t mh_link(int fromdir, const char *from, int todir, const char *to, bool follow)
{
    return linkat(dir_of(fromdir), from, dir_of(todir), to, follow ? AT_SYMLINK_FOLLOW : 0) == 0 ? 0 : fail();
}

int64_t mh_unlink(int dir, const char *path, bool rmdir)
{
    if (unlinkat(dir_of(dir), path, rmdir ? AT_REMOVEDIR : 0) == 0)
        return 0;
    return !rmdir && errno == EISDIR ? -(int64_t)EPERM : fail();
}

int64_t mh_readlink(int dir, const char *path, char *buf, size_t n)
{
    ssize_t k = readlinkat(dir_of(dir), path, buf, n);
    return k < 0 ? fail() : k;
}

int64_t mh_symlink(const char *target, int dir, const char *path)
{
    return symlinkat(target, dir_of(dir), path) == 0 ? 0 : fail();
}

int64_t mh_mkdir(int dir, const char *path, uint32_t mode)
{
    return mkdirat(dir_of(dir), path, (mode_t)(mode & 07777)) == 0 ? 0 : fail();
}

int64_t mh_mknod(int dir, const char *path, uint32_t mode, uint32_t dev)
{
    if ((mode & S_IFMT) == S_IFIFO)
        return mkfifoat(dir_of(dir), path, (mode_t)(mode & 07777)) == 0 ? 0 : fail();
    dev_t d = makedev((dev >> 24) & 0xff, dev & 0xffffff);
    return mknodat(dir_of(dir), path, (mode_t)mode, d) == 0 ? 0 : fail();
}

int64_t mh_cpu_times(bool thread, uint64_t *user_us, uint64_t *sys_us)
{
    struct rusage ru;
#if defined(RUSAGE_THREAD)
    int who = thread ? RUSAGE_THREAD : RUSAGE_SELF;
#else
    int who = RUSAGE_SELF;
    if (thread) {
        struct timespec ts;
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
            return -errno;
        *user_us = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
        *sys_us = 0;
        return 0;
    }
#endif
    if (getrusage(who, &ru) != 0)
        return -errno;
    *user_us = (uint64_t)ru.ru_utime.tv_sec * 1000000u + (uint64_t)ru.ru_utime.tv_usec;
    *sys_us = (uint64_t)ru.ru_stime.tv_sec * 1000000u + (uint64_t)ru.ru_stime.tv_usec;
    return 0;
}

#endif
