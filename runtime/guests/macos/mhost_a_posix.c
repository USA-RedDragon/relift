/**
 * @file mhost_a_posix.c
 * @brief mhost_a.h over POSIX: Linux, Android, macOS and iOS.
 */
#if !defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_a.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#if defined(__APPLE__)
#include <sys/xattr.h>
#else
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/xattr.h>
#endif
#include <sys/mman.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#endif
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <grp.h>
#include <stdio.h>
#endif

static int64_t fail(void) { return -(int64_t)mac_errno(errno); }

int64_t mh_dup(int fd)
{
    int h = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    return h < 0 ? fail() : h;
}

int64_t mh_pipe(int fds[2])
{
    if (pipe(fds) != 0)
        return fail();
    for (int i = 0; i < 2; i++) {
        if (fds[i] < 3) {
            int h = fcntl(fds[i], F_DUPFD_CLOEXEC, 3);
            close(fds[i]);
            fds[i] = h;
        } else {
            fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        }
    }
    return 0;
}

int64_t mh_fsync(int fd, bool data)
{
#if defined(__APPLE__)
    (void)data;
    return fsync(fd) == 0 ? 0 : fail();
#else
    return (data ? fdatasync(fd) : fsync(fd)) == 0 ? 0 : fail();
#endif
}

int64_t mh_ftruncate(int fd, int64_t len) { return ftruncate(fd, (off_t)len) == 0 ? 0 : fail(); }

int64_t mh_truncate(int dir, const char *path, int64_t len)
{
    if (dir == MH_CWD || path[0] == '/')
        return truncate(path, (off_t)len) == 0 ? 0 : fail();
    int fd = openat(dir, path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return fail();
    int64_t rc = ftruncate(fd, (off_t)len) == 0 ? 0 : fail();
    close(fd);
    return rc;
}

int64_t mh_flock(int fd, int op)
{
    int o = (op & 1 ? LOCK_SH : 0) | (op & 2 ? LOCK_EX : 0) | (op & 4 ? LOCK_NB : 0) | (op & 8 ? LOCK_UN : 0);
    return flock(fd, o) == 0 ? 0 : fail();
}

uint32_t mh_umask(uint32_t mask) { return (uint32_t)umask((mode_t)(mask & 0777)); }

int64_t mh_readv(int fd, const mh_iov *v, int n)
{
    ssize_t k = readv(fd, (const struct iovec *)v, n);
    return k < 0 ? fail() : k;
}

int64_t mh_writev(int fd, const mh_iov *v, int n)
{
    ssize_t k = writev(fd, (const struct iovec *)v, n);
    return k < 0 ? fail() : k;
}

int64_t mh_fd_access(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0)
        return fail();
    return (fl & O_ACCMODE) == O_RDWR ? 2 : (fl & O_ACCMODE) == O_WRONLY ? 1 : 0;
}

void mh_sync(void) { sync(); }

int64_t mh_getpgid(uint32_t pid)
{
    pid_t g = getpgid((pid_t)pid);
    return g < 0 ? fail() : g;
}

int64_t mh_setpgid(uint32_t pid, uint32_t pgid) { return setpgid((pid_t)pid, (pid_t)pgid) == 0 ? 0 : fail(); }


int64_t mh_setsid(void)
{
    pid_t s = setsid();
    return s < 0 ? fail() : s;
}

int64_t mh_getgroups(uint32_t *g, size_t max)
{
    int n = getgroups(0, NULL);
    if (n < 0)
        return fail();
    gid_t *all = malloc(sizeof *all * (size_t)(n ? n : 1));
    if (!all)
        return -12;
    n = getgroups(n, all);
    if (n < 0) {
        free(all);
        return fail();
    }
    for (int i = 0; i < n && (size_t)i < max; i++)
        g[i] = (uint32_t)all[i];
    free(all);
    return n;
}

int64_t mh_login(char *buf, size_t n)
{
    const char *name = getlogin();
    if (!name) {
        struct passwd *pw = getpwuid(geteuid());
        name = pw ? pw->pw_name : NULL;
    }
    if (!name)
        name = getenv("LOGNAME");
    if (!name)
        name = "";
    if (strlen(name) >= n)
        return -34;
    memcpy(buf, name, strlen(name) + 1);
    return 0;
}

int64_t mh_getpriority(int which, uint32_t who, int *prio)
{
    errno = 0;
    int p = getpriority(which, (id_t)who);
    if (p == -1 && errno)
        return fail();
    *prio = p;
    return 0;
}

int64_t mh_setpriority(int which, uint32_t who, int prio) { return setpriority(which, (id_t)who, prio) == 0 ? 0 : fail(); }

int64_t mh_rusage(bool children, mh_usage *out)
{
    struct rusage u;
    if (getrusage(children ? RUSAGE_CHILDREN : RUSAGE_SELF, &u) != 0)
        return fail();
    out->utime_us = (int64_t)u.ru_utime.tv_sec * 1000000 + u.ru_utime.tv_usec;
    out->stime_us = (int64_t)u.ru_stime.tv_sec * 1000000 + u.ru_stime.tv_usec;
#if defined(__APPLE__)
    int64_t rss = u.ru_maxrss;
#else
    int64_t rss = (int64_t)u.ru_maxrss * 1024;
#endif
    const long c[14] = { 0, u.ru_ixrss, u.ru_idrss, u.ru_isrss, u.ru_minflt, u.ru_majflt, u.ru_nswap,
                         u.ru_inblock, u.ru_oublock, u.ru_msgsnd, u.ru_msgrcv, u.ru_nsignals, u.ru_nvcsw, u.ru_nivcsw };
    for (int i = 0; i < 14; i++)
        out->counts[i] = c[i];
    out->counts[0] = rss;
    return 0;
}

static int host_resource(int res)
{
    static const int map[9] = { RLIMIT_CPU, RLIMIT_FSIZE, RLIMIT_DATA, RLIMIT_STACK, RLIMIT_CORE,
                                RLIMIT_AS, RLIMIT_MEMLOCK, RLIMIT_NPROC, RLIMIT_NOFILE };
    return res >= 0 && res < 9 ? map[res] : -1;
}

static uint64_t to_mac(rlim_t v) { return v == RLIM_INFINITY || (uint64_t)v > MH_RLIM_INFINITY ? MH_RLIM_INFINITY : (uint64_t)v; }

int64_t mh_getrlimit(int res, uint64_t out[2])
{
    int h = host_resource(res);
    struct rlimit l;
    if (h < 0)
        return -22;
    if (getrlimit(h, &l) != 0)
        return fail();
    out[0] = to_mac(l.rlim_cur);
    out[1] = to_mac(l.rlim_max);
    return 0;
}

int64_t mh_setrlimit(int res, const uint64_t lim[2])
{
    if (res != 0 && res != 1 && res != 4)
        return 0;
    struct rlimit l = { lim[0] == MH_RLIM_INFINITY ? RLIM_INFINITY : (rlim_t)lim[0],
                        lim[1] == MH_RLIM_INFINITY ? RLIM_INFINITY : (rlim_t)lim[1] };
    return setrlimit(host_resource(res), &l) == 0 ? 0 : fail();
}


int64_t mh_settime(int64_t sec, int32_t usec)
{
    struct timeval tv = { (time_t)sec, (suseconds_t)usec };
    return settimeofday(&tv, NULL) == 0 ? 0 : fail();
}

int64_t mh_adjtime(int64_t delta_us, int64_t *old)
{
#if defined(__ANDROID__)
    (void)delta_us;
    (void)old;
    return -1;
#else
    struct timeval d = { (time_t)(delta_us / 1000000), (suseconds_t)(delta_us % 1000000) }, o;
    if (adjtime(&d, &o) != 0)
        return fail();
    *old = (int64_t)o.tv_sec * 1000000 + o.tv_usec;
    return 0;
#endif
}

int64_t mh_cred_get(mh_identity *out)
{
    (void)out;
    return -78;
}

int64_t mh_setres(bool gid, int64_t r, int64_t e, int64_t s)
{
#if defined(__APPLE__)
    (void)s;
    int rc = 0;
    if (gid) {
        if (r >= 0)
            rc = setregid(r >= 0 ? (gid_t)r : (gid_t)-1, e >= 0 ? (gid_t)e : (gid_t)-1);
        else if (e >= 0)
            rc = setegid((gid_t)e);
    } else {
        if (r >= 0)
            rc = setreuid(r >= 0 ? (uid_t)r : (uid_t)-1, e >= 0 ? (uid_t)e : (uid_t)-1);
        else if (e >= 0)
            rc = seteuid((uid_t)e);
    }
    return rc == 0 ? 0 : fail();
#else
    int rc = gid ? setresgid(r >= 0 ? (gid_t)r : (gid_t)-1, e >= 0 ? (gid_t)e : (gid_t)-1, s >= 0 ? (gid_t)s : (gid_t)-1)
                 : setresuid(r >= 0 ? (uid_t)r : (uid_t)-1, e >= 0 ? (uid_t)e : (uid_t)-1, s >= 0 ? (uid_t)s : (uid_t)-1);
    return rc == 0 ? 0 : fail();
#endif
}

int64_t mh_setgroups(const uint32_t *g, size_t n)
{
    gid_t h[16];
    for (size_t i = 0; i < n && i < 16; i++)
        h[i] = (gid_t)g[i];
    return setgroups((int)n, h) == 0 ? 0 : fail();
}

int64_t mh_chroot(const char *path) { return chroot(path) == 0 ? 0 : fail(); }

int64_t mh_host_uuid(uint8_t out[16])
{
#if defined(__APPLE__)
    struct timespec t = { 1, 0 };
    return gethostuuid(out, &t) == 0 ? 0 : fail();
#else
    char hex[64] = { 0 };
    FILE *f = fopen("/etc/machine-id", "r");
    if (!f)
        f = fopen("/var/lib/dbus/machine-id", "r");
    if (!f)
        return -35;
    size_t k = fread(hex, 1, sizeof hex - 1, f);
    fclose(f);
    if (k < 32)
        return -35;
    for (int i = 0; i < 16; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1)
            return -35;
        out[i] = (uint8_t)v;
    }
    return 0;
#endif
}

int64_t mh_native_statfs(const char *path, void *buf)
{
#if defined(__APPLE__)
    return statfs(path, buf) == 0 ? 0 : fail();
#else
    (void)path;
    (void)buf;
    return MH_NOT_NATIVE;
#endif
}

int64_t mh_pathconf(int fd, const char *path, int name, int64_t *out)
{
    static const int map[] = { -1, _PC_LINK_MAX, _PC_MAX_CANON, _PC_MAX_INPUT, _PC_NAME_MAX, _PC_PATH_MAX, _PC_PIPE_BUF,
                               _PC_CHOWN_RESTRICTED, _PC_NO_TRUNC, _PC_VDISABLE };
#if defined(__APPLE__)
    int h = name;
#else
    int h = name >= 1 && name <= 9 ? map[name] : name == 18 ? _PC_FILESIZEBITS : name == 24 ? _PC_SYMLINK_MAX : name == 16 ? _PC_ALLOC_SIZE_MIN : name == 20 ? _PC_REC_INCR_XFER_SIZE : name == 21 ? _PC_REC_MAX_XFER_SIZE : name == 22 ? _PC_REC_MIN_XFER_SIZE : name == 23 ? _PC_REC_XFER_ALIGN : -1;
    (void)map;
    if (h < 0)
        return -22;
#endif
#if defined(__APPLE__)
    (void)map;
#endif
    errno = 0;
    long v = fd >= 0 ? fpathconf(fd, h) : pathconf(path, h);
    if (v == -1 && errno)
        return fail();
    *out = v;
    return 0;
}

bool mh_resident(const void *p, size_t n)
{
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    uintptr_t lo = (uintptr_t)p & ~(uintptr_t)(pg - 1), hi = ((uintptr_t)p + n + pg - 1) & ~(uintptr_t)(pg - 1);
#if defined(__APPLE__)
    char v[64];
#else
    unsigned char v[64];
#endif
    size_t k = (hi - lo) / pg;
    if (k > sizeof v)
        k = sizeof v;
    if (mincore((void *)lo, k * pg, v) != 0)
        return false;
    for (size_t i = 0; i < k; i++)
        if (v[i] & 1)
            return true;
    return false;
}

static int64_t xfail(void)
{
#if defined(__APPLE__)
    if (errno == ENOATTR)
        return -93;
    if (errno == ENOTSUP)
        return -45;
#else
    if (errno == ENODATA)
        return -93;
    if (errno == EOPNOTSUPP)
        return -45;
#endif
    return fail();
}

#if defined(__APPLE__)
int64_t mh_xattr(int op, int fd, const char *path, bool nofollow, const char *name, void *buf, size_t n, uint32_t flags)
{
    int o = nofollow ? XATTR_NOFOLLOW : 0;
    ssize_t k;
    switch (op) {
    case MH_XATTR_GET:
        k = fd >= 0 ? fgetxattr(fd, name, buf, n, 0, o) : getxattr(path, name, buf, n, 0, o);
        break;
    case MH_XATTR_SET:
        k = fd >= 0 ? fsetxattr(fd, name, buf, n, 0, o | (int)flags) : setxattr(path, name, buf, n, 0, o | (int)flags);
        break;
    case MH_XATTR_REMOVE:
        k = fd >= 0 ? fremovexattr(fd, name, o) : removexattr(path, name, o);
        break;
    default:
        k = fd >= 0 ? flistxattr(fd, buf, n, o) : listxattr(path, buf, n, o);
        break;
    }
    return k < 0 ? xfail() : k;
}
#else
static const char user_prefix[] = "user.";

int64_t mh_xattr(int op, int fd, const char *path, bool nofollow, const char *name, void *buf, size_t n, uint32_t flags)
{
    char full[sizeof user_prefix + 256];
    if (name)
        snprintf(full, sizeof full, "%s%s", user_prefix, name);
    ssize_t k;
    switch (op) {
    case MH_XATTR_GET:
        k = fd >= 0 ? fgetxattr(fd, full, buf, n) : nofollow ? lgetxattr(path, full, buf, n) : getxattr(path, full, buf, n);
        return k < 0 ? xfail() : k;
    case MH_XATTR_SET: {
        int o = (flags & 2 ? XATTR_CREATE : 0) | (flags & 4 ? XATTR_REPLACE : 0);
        int rc = fd >= 0 ? fsetxattr(fd, full, buf, n, o) : nofollow ? lsetxattr(path, full, buf, n, o) : setxattr(path, full, buf, n, o);
        return rc < 0 ? xfail() : 0;
    }
    case MH_XATTR_REMOVE: {
        int rc = fd >= 0 ? fremovexattr(fd, full) : nofollow ? lremovexattr(path, full) : removexattr(path, full);
        return rc < 0 ? xfail() : 0;
    }
    default:
        break;
    }
    ssize_t all = fd >= 0 ? flistxattr(fd, NULL, 0) : nofollow ? llistxattr(path, NULL, 0) : listxattr(path, NULL, 0);
    if (all < 0)
        return xfail();
    char *names = malloc((size_t)all + 1);
    if (!names)
        return -12;
    all = fd >= 0 ? flistxattr(fd, names, (size_t)all) : nofollow ? llistxattr(path, names, (size_t)all) : listxattr(path, names, (size_t)all);
    if (all < 0) {
        free(names);
        return xfail();
    }
    size_t out = 0;
    for (ssize_t at = 0; at < all;) {
        size_t len = strlen(names + at);
        if (strncmp(names + at, user_prefix, sizeof user_prefix - 1) == 0) {
            size_t k2 = len - (sizeof user_prefix - 1) + 1;
            if (buf && out + k2 <= n)
                memcpy((char *)buf + out, names + at + sizeof user_prefix - 1, k2);
            out += k2;
        }
        at += (ssize_t)len + 1;
    }
    free(names);
    if (buf && out > n)
        return -34;
    return (int64_t)out;
}
#endif

int64_t mh_chflags(int fd, const char *path, uint32_t flags)
{
#if defined(__APPLE__)
    return (fd >= 0 ? fchflags(fd, flags) : chflags(path, flags)) == 0 ? 0 : fail();
#else
    if (flags & ~1u)
        return -45;
    int h = fd >= 0 ? fd : open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (h < 0)
        return fail();
    int f = 0;
    int64_t rc = 0;
    if (ioctl(h, FS_IOC_GETFLAGS, &f) != 0) {
        rc = errno == ENOTTY || errno == EOPNOTSUPP || errno == EINVAL ? (flags ? -45 : 0) : fail();
    } else {
        f = (f & ~FS_NODUMP_FL) | (flags & 1 ? FS_NODUMP_FL : 0);
        if (ioctl(h, FS_IOC_SETFLAGS, &f) != 0)
            rc = errno == ENOTTY || errno == EOPNOTSUPP ? -45 : fail();
    }
    if (fd < 0)
        close(h);
    return rc;
#endif
}

int64_t mh_utimes(int fd, const char *path, const int64_t *t)
{
    struct timespec ts[2];
    if (t) {
        ts[0].tv_sec = (time_t)t[0];
        ts[0].tv_nsec = (long)t[1];
        ts[1].tv_sec = (time_t)t[2];
        ts[1].tv_nsec = (long)t[3];
    }
    int rc = fd >= 0 ? futimens(fd, t ? ts : NULL) : utimensat(AT_FDCWD, path, t ? ts : NULL, 0);
    return rc == 0 ? 0 : fail();
}

int64_t mh_revoke(const char *path)
{
#if defined(__APPLE__)
    return revoke(path) == 0 ? 0 : fail();
#else
    (void)path;
    return -45;
#endif
}

#endif
