/**
 * @file mhost_a.h
 * @brief More host calls of the macOS layer (descriptors, file sizes, locks, process groups, priorities, resource
 * use and limits), in mhost.h's style: Darwin values in and out, the negative Darwin errno on failure.
 * mhost_a_posix.c serves POSIX hosts, mhost_a_win.c Windows.
 */
#ifndef RL_MACOS_MHOST_A_H
#define RL_MACOS_MHOST_A_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief One buffer of a vectored read or write, in host memory. */
typedef struct mh_iov {
    void *base;
    size_t len;
} mh_iov;

/** @brief A process's resource use, the Mac's struct rusage fields: times in microseconds, ru_maxrss in bytes. */
typedef struct mh_usage {
    int64_t utime_us;
    int64_t stime_us;
    int64_t counts[14];
} mh_usage;

/** @brief Darwin's RLIM_INFINITY. */
#define MH_RLIM_INFINITY 0x7fffffffffffffffull

/** @brief dup(2): a new host descriptor for the open file of fd. */
int64_t mh_dup(int fd);
/** @brief pipe(2): the read end in fds[0], the write end in fds[1]. */
int64_t mh_pipe(int fds[2]);
/** @brief fsync(2), or fdatasync(2) when data is set. */
int64_t mh_fsync(int fd, bool data);
/** @brief ftruncate(2). */
int64_t mh_ftruncate(int fd, int64_t len);
/** @brief truncate(2) of path relative to dir (MH_CWD or a host descriptor). */
int64_t mh_truncate(int dir, const char *path, int64_t len);
/** @brief flock(2) with Darwin's LOCK_SH 1, LOCK_EX 2, LOCK_NB 4, LOCK_UN 8. */
int64_t mh_flock(int fd, int op);
/** @brief umask(2): sets the host's creation mask, returns the old one. */
uint32_t mh_umask(uint32_t mask);
/** @brief readv(2). */
int64_t mh_readv(int fd, const mh_iov *v, int n);
/** @brief writev(2). */
int64_t mh_writev(int fd, const mh_iov *v, int n);
/** @brief The access mode fd is open with: 0 read, 1 write, 2 both. */
int64_t mh_fd_access(int fd);
/** @brief sync(2). */
void mh_sync(void);
/** @brief The process group of pid (0: this process). */
int64_t mh_getpgid(uint32_t pid);
/** @brief setpgid(2). */
int64_t mh_setpgid(uint32_t pid, uint32_t pgid);
/** @brief setsid(2): the new session's id. */
int64_t mh_setsid(void);
/** @brief The supplementary groups, at most max into g; how many there are. */
int64_t mh_getgroups(uint32_t *g, size_t max);
/** @brief The login name of the session, NUL-terminated in buf. */
int64_t mh_login(char *buf, size_t n);
/** @brief The nice value of a process (which 0), a process group (1) or a user (2) into *prio. */
int64_t mh_getpriority(int which, uint32_t who, int *prio);
/** @brief Sets the nice value. */
int64_t mh_setpriority(int which, uint32_t who, int prio);
/** @brief The resource use of this process, or of its waited-for children. */
int64_t mh_rusage(bool children, mh_usage *out);
/** @brief The host's limit of Darwin resource res (RLIMIT_CPU 0 to RLIMIT_NOFILE 8) as Darwin values. */
int64_t mh_getrlimit(int res, uint64_t out[2]);
/** @brief Sets the host's limit of Darwin resource res where the host enforces it for the guest (CPU, FSIZE, CORE). */
int64_t mh_setrlimit(int res, const uint64_t lim[2]);
#endif
