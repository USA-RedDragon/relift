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
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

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

#endif
