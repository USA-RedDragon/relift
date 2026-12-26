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

#include "mhost.h"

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
/** @brief The process's ids where the host keeps none of its own (Windows): the ones the layer keeps. */
int64_t mh_cred_get(mh_identity *out);
/** @brief setresuid (gid false) or setresgid (gid true); -1 keeps an id. */
int64_t mh_setres(bool gid, int64_t r, int64_t e, int64_t s);
/** @brief setgroups(2). */
int64_t mh_setgroups(const uint32_t *g, size_t n);
/** @brief chroot(2). */
int64_t mh_chroot(const char *path);
/** @brief The host's platform UUID (16 bytes): the Mac's IOPlatformUUID, /etc/machine-id on Linux, the
 * MachineGuid on Windows. */
int64_t mh_host_uuid(uint8_t out[16]);
/** @brief settimeofday(2) to sec and usec. */
int64_t mh_settime(int64_t sec, int32_t usec);
/** @brief adjtime(2) by delta microseconds; the adjustment still pending before in *old. */
int64_t mh_adjtime(int64_t delta_us, int64_t *old);
/** @brief statfs64 of host path path into the 2168 bytes at buf on a Mac host; MH_NOT_NATIVE elsewhere. */
int64_t mh_native_statfs(const char *path, void *buf);
/** @brief pathconf (fd < 0) or fpathconf of Darwin name; the host's value, -1 with no limit, or minus the errno. */
int64_t mh_pathconf(int fd, const char *path, int name, int64_t *out);
/** @brief Whether any host page of the n bytes at p is resident. */
bool mh_resident(const void *p, size_t n);
/** @brief The operations of mh_xattr. */
enum { MH_XATTR_GET, MH_XATTR_SET, MH_XATTR_REMOVE, MH_XATTR_LIST };
/**
 * @brief An extended-attribute operation on host descriptor fd, or on host path path when fd is negative (nofollow:
 * the link itself), with the Darwin attribute name: get (n bytes into buf, NULL for the size), set (n bytes from buf,
 * flags XATTR_CREATE 2 or XATTR_REPLACE 4), remove, or list (the names, each NUL-terminated, NULL for the size). The
 * size, or minus the Darwin errno (ENOATTR 93 for a missing one).
 */
int64_t mh_xattr(int op, int fd, const char *path, bool nofollow, const char *name, void *buf, size_t n, uint32_t flags);
/** @brief chflags (fd negative) or fchflags with Darwin flags. */
int64_t mh_chflags(int fd, const char *path, uint32_t flags);
/** @brief utimes (fd negative) or futimes: access and modification seconds and nanoseconds, or now when t is NULL. */
int64_t mh_utimes(int fd, const char *path, const int64_t *t);
/** @brief revoke(2) of a terminal or device at path. */
int64_t mh_revoke(const char *path);
#endif
