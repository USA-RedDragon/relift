/**
 * @file hostfs2_posix.c
 * @brief hostfs2.h on a POSIX host. Linux and Android hosts run each call
 * as the host kernel's own (mknodat, fchdir, sync, syncfs, sync_file_range,
 * fallocate, renameat2, faccessat2), so the answers are the kernel's. Other
 * hosts make a socket node by binding a unix socket to the path and devices
 * with mknod; flush with fsync and sync; allocate space with F_PREALLOCATE
 * where the host has it and write zeros for a punched hole or a zeroed
 * range; swap and no-replace renames with renameatx_np on Apple hosts.
 */
#include "hostfs2.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include "abi.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/fsuid.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#endif
#if defined(__APPLE__)
#include <sys/event.h>
#include <sys/mount.h>
#include <sys/param.h>
#endif

int lx_errno(int e);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

static int dirfd_of(int dir) { return dir == HIO_CWD ? AT_FDCWD : dir; }

int64_t hio_lock_byte(int fd, uint32_t byte, hio_byte_op op)
{
#if defined(__linux__)
    struct flock f = {
        .l_type = op == HIO_BYTE_UNLOCK ? F_UNLCK : F_WRLCK,
        .l_whence = SEEK_SET, .l_start = (off_t)byte, .l_len = 1,
    };
    int cmd = op == HIO_BYTE_BUSY ? F_OFD_GETLK : op == HIO_BYTE_LOCK ? F_OFD_SETLKW : F_OFD_SETLK;
    int rc;
    do {
        rc = fcntl(fd, cmd, &f);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 ? fail() : op == HIO_BYTE_BUSY && f.l_type != F_UNLCK;
#else
    (void)fd;
    (void)byte;
    (void)op;
    return -L_ENOSYS;
#endif
}

#if defined(__linux__) && defined(RELIFT_LINUX_IO_URING_TEST_BUILD) && RELIFT_LINUX_IO_URING_TEST_BUILD == 1
int64_t hio_uring_lock(int fd, bool acquire)
{
    struct flock f = {
        .l_type = acquire ? F_WRLCK : F_UNLCK,
        .l_whence = SEEK_SET, .l_start = 0, .l_len = 1,
    };
    int rc;
    do {
        rc = fcntl(fd, acquire ? F_SETLKW : F_SETLK, &f);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 ? fail() : 0;
}
#endif

int64_t hio_aio_owner(int fd)
{
#if defined(__linux__)
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    int owner = open(path, O_RDWR | O_CLOEXEC);
    return owner < 0 ? fail() : owner;
#else
    (void)fd;
    return -L_ENOSYS;
#endif
}

int64_t hio_aio_ledger(int fd, bool create, void **pages)
{
    const off_t extent = HIO_AIO_LEDGER_OFFSET + HIO_AIO_LEDGER_SIZE;
    struct stat st;
    if (fstat(fd, &st) != 0)
        return fail();
    if (st.st_size != extent) {
        if (st.st_size > HIO_AIO_LEDGER_OFFSET)
            return -L_EIO;
        if (!create)
            return 1;
        if (ftruncate(fd, extent) != 0)
            return fail();
    }
    void *p = mmap(NULL, HIO_AIO_LEDGER_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, HIO_AIO_LEDGER_OFFSET);
    if (p == MAP_FAILED)
        return fail();
    *pages = p;
    return 0;
}

static void *shared_alloc(size_t n, int *fd, bool registry)
{
    int h = *fd;
    if (h < 0) {
        int64_t created = hio_memfd("relift-mount", 0);
        if (created < 0)
            return NULL;
        h = (int)created;
        if (h < 3) {
            int moved = fcntl(h, F_DUPFD_CLOEXEC, 3);
            close(h);
            if (moved < 0)
                return NULL;
            h = moved;
        }
        if (ftruncate(h, (off_t)n) < 0) {
            close(h);
            return NULL;
        }
    } else {
        struct stat st;
        if (fstat(h, &st) || !S_ISREG(st.st_mode) || st.st_nlink ||
            (st.st_size != (off_t)n && (!registry || st.st_size != HIO_AIO_LEDGER_OFFSET + HIO_AIO_LEDGER_SIZE)) ||
            fcntl(h, F_SETFD, FD_CLOEXEC) < 0)
            return NULL;
    }
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, h, 0);
    if (p == MAP_FAILED) {
        if (*fd < 0)
            close(h);
        return NULL;
    }
    *fd = h;
    return p;
}

void *hio_shared_alloc(size_t n, int *fd) { return shared_alloc(n, fd, false); }
void *hio_shared_registry(size_t n, int *fd) { return shared_alloc(n, fd, true); }

void hio_shared_free(void *p, size_t n)
{
    if (p)
        munmap(p, n);
}

void hio_yield(void) { sched_yield(); }

bool hio_pid_alive(int32_t pid) { return kill((pid_t)pid, 0) == 0 || errno == EPERM; }

enum { FL_KEEP = 1, FL_PUNCH = 2, FL_ZERO = 0x10, SFR_WAIT_BEFORE = 1, SFR_WRITE = 2, SFR_WAIT_AFTER = 4 };

/** @brief The free blocks and inodes of the file system mounted at dir: 0 or -errno. */
static int64_t free_at(const char *dir, uint64_t *bfree, uint64_t *ffree)
{
    struct statvfs v;
    if (statvfs(dir, &v) < 0)
        return fail();
    *bfree = (uint64_t)v.f_bfree;
    *ffree = (uint64_t)v.f_ffree;
    return 0;
}

#if defined(__linux__)

/** @brief Undoes the octal escapes (\040 for a space) of a mount point in /proc/self/mountinfo, in place. */
static void unescape(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (p[0] == '\\' && p[1] >= '0' && p[1] <= '3' && p[2] >= '0' && p[2] <= '7' && p[3] >= '0' && p[3] <= '7') {
            *o++ = (char)((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0'));
            p += 3;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

int64_t hio_ustat(uint32_t dev, uint64_t *bfree, uint64_t *ffree)
{
    unsigned want_major = (dev & 0xfff00) >> 8, want_minor = (dev & 0xff) | ((dev >> 12) & 0xfff00);
    FILE *f = fopen("/proc/self/mountinfo", "re");
    if (!f)
        return -L_EINVAL;
    char line[4096], mnt[4096];
    int64_t rc = -L_EINVAL;
    while (fgets(line, sizeof line, f)) {
        unsigned maj, min;
        if (sscanf(line, "%*s %*s %u:%u %*s %4095s", &maj, &min, mnt) != 3 || maj != want_major || min != want_minor)
            continue;
        unescape(mnt);
        rc = free_at(mnt, bfree, ffree);
        break;
    }
    fclose(f);
    return rc;
}

int64_t hio_fsid(bool group) { return group ? setfsgid((gid_t)-1) : setfsuid((uid_t)-1); }

#else

int64_t hio_ustat(uint32_t dev, uint64_t *bfree, uint64_t *ffree)
{
#if defined(__APPLE__)
    struct statfs *m;
    int n = getmntinfo(&m, MNT_NOWAIT);
    for (int i = 0; i < n; i++) {
        struct stat st;
        if (stat(m[i].f_mntonname, &st) < 0)
            continue;
        uint64_t major = (uint64_t)major(st.st_dev), minor = (uint64_t)minor(st.st_dev);
        uint32_t ld = (uint32_t)((minor & 0xff) | ((major & 0xfff) << 8) | ((minor & ~0xffull) << 12));
        if (ld == dev)
            return free_at(m[i].f_mntonname, bfree, ffree);
    }
#else
    (void)dev;
    (void)bfree;
    (void)ffree;
#endif
    return -L_EINVAL;
}

/** @brief The host keeps no separate file system ids, so they are the effective ids, which an unprivileged process may only set to themselves. */
int64_t hio_fsid(bool group)
{
    return group ? (int64_t)getegid() : (int64_t)geteuid();
}

#endif

int64_t hio_fchdir(int fd) { return fchdir(fd) < 0 ? fail() : 0; }

void hio_sync(void) { sync(); }

#if defined(__linux__)

int64_t hio_mknod(int dir, const char *path, uint32_t mode, uint32_t major, uint32_t minor)
{
    return mknodat(dirfd_of(dir), path, (mode_t)mode, makedev(major, minor)) < 0 ? fail() : 0;
}

int64_t hio_syncfs(int fd) { return syncfs(fd) < 0 ? fail() : 0; }

int64_t hio_sync_range(int fd, int64_t off, int64_t n, uint32_t flags)
{
    return sync_file_range(fd, (off_t)off, (off_t)n, flags) < 0 ? fail() : 0;
}

int64_t hio_fallocate(int fd, uint32_t mode, int64_t off, int64_t len)
{
    return fallocate(fd, (int)mode, (off_t)off, (off_t)len) < 0 ? fail() : 0;
}

int64_t hio_rename2(int od, const char *op, int nd, const char *np, uint32_t flags)
{
    return syscall(SYS_renameat2, dirfd_of(od), op, dirfd_of(nd), np, flags) < 0 ? fail() : 0;
}

int64_t hio_access_fd(int fd, uint32_t mode) { return syscall(439, fd, "", (int)mode, 0x1000) < 0 ? fail() : 0; }

int64_t hio_rw2(int fd, bool write, const hio_iov *v, int n, int64_t off, uint32_t flags)
{
    struct iovec iv[1024];
    for (int i = 0; i < n; i++) {
        iv[i].iov_base = v[i].base;
        iv[i].iov_len = v[i].len;
    }
    long r = syscall(write ? SYS_pwritev2 : SYS_preadv2, fd, iv, n, (long)off, 0L, (int)flags);
    return r < 0 ? fail() : r;
}

/** @brief Linux eventfds have no fasync handler; the description's signal number is only a guest flag here. */
enum { EFD_GUEST_BLOCKING = 63, EFD_GUEST_NONBLOCKING = 64 };

int64_t hio_eventfd_set_nonblock(int fd, bool on)
{
    return fcntl(fd, F_SETSIG, on ? EFD_GUEST_NONBLOCKING : EFD_GUEST_BLOCKING) < 0 ? fail() : 0;
}

int64_t hio_eventfd_get_nonblock(int fd)
{
    int state = fcntl(fd, F_GETSIG);
    if (state < 0)
        return fail();
    if (state != EFD_GUEST_BLOCKING && state != EFD_GUEST_NONBLOCKING)
        return -L_ENOENT;
    return state == EFD_GUEST_NONBLOCKING;
}

bool hio_is_eventfd(int fd)
{
    char link[64], target[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, target, sizeof target - 1);
    if (n < 0)
        return false;
    target[n] = 0;
    return strcmp(target, "anon_inode:[eventfd]") == 0;
}

int64_t hio_ioprio(bool set, int which, int32_t who, uint32_t v)
{
    long r = set ? syscall(SYS_ioprio_set, which, who, v) : syscall(SYS_ioprio_get, which, who);
    return r < 0 ? fail() : r;
}

int64_t hio_pidfd_open(int32_t pid)
{
    if (pid >= 0) {
        long r = syscall(SYS_pidfd_open, pid, 0);
        if (r >= 0) {
            fcntl((int)r, F_SETFD, FD_CLOEXEC);
            return r;
        }
        if (errno != ENOSYS)
            return fail();
        if (kill((pid_t)pid, 0) < 0 && errno == ESRCH)
            return -L_ESRCH;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0)
        return fail();
    return fds[0];
}

int64_t hio_tee(int in, int out, int in_writer, uint64_t len, uint32_t flags)
{
    (void)in_writer;
    ssize_t r = tee(in, out, (size_t)len, (unsigned)flags | SPLICE_F_NONBLOCK);
    return r < 0 ? fail() : r;
}

int64_t hio_fd_path(int fd, char *buf, size_t cap)
{
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t r = readlink(link, buf, cap - 1);
    if (r < 0)
        return fail();
    buf[r] = 0;
    return r;
}

#else

/** @brief The path a dir-relative path names, for calls without an at form: 0 or -errno. */
static int64_t full_path(int dir, const char *path, char *out, size_t cap)
{
    if (dir == HIO_CWD || path[0] == '/') {
        if (strlen(path) >= cap)
            return -L_ENAMETOOLONG;
        strcpy(out, path);
        return 0;
    }
#if defined(F_GETPATH)
    char base[PATH_MAX];
    if (fcntl(dir, F_GETPATH, base) < 0)
        return fail();
    if ((size_t)snprintf(out, cap, "%s/%s", base, path) >= cap)
        return -L_ENAMETOOLONG;
    return 0;
#else
    return -L_ENOTSUP;
#endif
}

int64_t hio_mknod(int dir, const char *path, uint32_t mode, uint32_t major, uint32_t minor)
{
    char p[PATH_MAX];
    int64_t rc = full_path(dir, path, p, sizeof p);
    if (rc < 0)
        return rc;
    struct stat st;
    if (lstat(p, &st) == 0)
        return -L_EEXIST;
    if ((mode & L_S_IFMT) != L_S_IFSOCK)
        return mknod(p, (mode_t)mode, makedev(major, minor)) < 0 ? fail() : 0;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    if (strlen(p) >= sizeof sa.sun_path)
        return -L_ENAMETOOLONG;
    strcpy(sa.sun_path, p);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0)
        return fail();
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) < 0) {
        rc = errno == EADDRINUSE ? -L_EEXIST : fail();
        close(s);
        return rc;
    }
    close(s);
    return chmod(p, (mode_t)(mode & 07777)) < 0 ? fail() : 0;
}

int64_t hio_syncfs(int fd)
{
    (void)fd;
    sync();
    return 0;
}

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

/** @brief Writes zeros over [off, end) of fd: 0 or -errno. */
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
    case 0: {
#if defined(F_PREALLOCATE)
        if (end > size) {
            fstore_t fs = { F_ALLOCATECONTIG, F_PEOFPOSMODE, 0, (off_t)(end - size), 0 };
            if (fcntl(fd, F_PREALLOCATE, &fs) < 0) {
                fs.fst_flags = F_ALLOCATEALL;
                if (fcntl(fd, F_PREALLOCATE, &fs) < 0)
                    return fail();
            }
        }
#endif
        if (!(mode & FL_KEEP) && end > size && ftruncate(fd, (off_t)end) < 0)
            return fail();
        return 0;
    }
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
    if (flags & 4)
        return -L_EINVAL;
#if defined(__APPLE__)
    unsigned how = (flags & 1) ? RENAME_EXCL : (flags & 2) ? RENAME_SWAP : 0;
    return renameatx_np(dirfd_of(od), op, dirfd_of(nd), np, how) < 0 ? fail() : 0;
#else
    if (flags & 2)
        return -L_EINVAL;
    if (fstatat(dirfd_of(nd), np, &st, AT_SYMLINK_NOFOLLOW) == 0)
        return -L_EEXIST;
    return renameat(dirfd_of(od), op, dirfd_of(nd), np) < 0 ? fail() : 0;
#endif
}

enum { RWF_DSYNC_ = 2, RWF_SYNC_ = 4, RWF_APPEND_ = 0x10, RWF_NOAPPEND_ = 0x20, RWF_ATOMIC_ = 0x40, RWF_DONTCACHE_ = 0x80 };

/** @brief The host has neither atomic nor uncached writes, as a Linux file system without them: EOPNOTSUPP. Appends go at the end without moving the position; a no-append transfer on an appending descriptor clears O_APPEND for its length. */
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

/**
 * @brief tee without a host tee: what the input pipe holds is read out,
 * the first len bytes copied to the output and everything put back in its
 * order through the process's own write end of the input. Another writer
 * of the input in that moment could put its bytes between; with no write
 * end to put them back through, nothing is taken and the answer is EINVAL.
 */
int64_t hio_tee(int in, int out, int in_writer, uint64_t len, uint32_t flags)
{
    (void)flags;
    if (in_writer < 0)
        return -L_EINVAL;
    enum { CAP = 65536 };
    static char buf[CAP];
    int fl = fcntl(in, F_GETFL);
    if (fl < 0)
        return fail();
    fcntl(in, F_SETFL, fl | O_NONBLOCK);
    size_t have = 0;
    for (ssize_t r; have < CAP && (r = read(in, buf + have, CAP - have)) > 0;)
        have += (size_t)r;
    fcntl(in, F_SETFL, fl);
    if (!have)
        return 0;
    size_t want = len < have ? (size_t)len : have;
    int ofl = fcntl(out, F_GETFL);
    fcntl(out, F_SETFL, ofl | O_NONBLOCK);
    ssize_t w = write(out, buf, want);
    int64_t rc = w < 0 ? fail() : w;
    fcntl(out, F_SETFL, ofl);
    for (size_t put = 0; put < have;) {
        ssize_t r = write(in_writer, buf + put, have - put);
        if (r <= 0)
            break;
        put += (size_t)r;
    }
    return rc;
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

/**
 * @brief Without host pidfds: a kqueue that reports the process's exit on
 * Apple hosts. A process that has ended but is not reaped yet (a zombie:
 * kill still finds it, kqueue does not) gets a pipe whose write end is
 * closed, which reads as ready at once, as its pidfd would.
 */
int64_t hio_pidfd_open(int32_t pid)
{
    if (pid >= 0 && kill((pid_t)pid, 0) < 0 && errno == ESRCH)
        return -L_ESRCH;
    bool ended = false;
#if defined(__APPLE__)
    if (pid >= 0) {
        int kq = kqueue();
        if (kq < 0)
            return fail();
        struct kevent ev;
        EV_SET(&ev, (uintptr_t)pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
        if (kevent(kq, &ev, 1, NULL, 0, NULL) == 0) {
            fcntl(kq, F_SETFD, FD_CLOEXEC);
            return kq;
        }
        int64_t rc = fail();
        close(kq);
        if (rc != -L_ESRCH)
            return rc;
        ended = true;
    }
#endif
    int fds[2];
    if (pipe(fds) < 0)
        return fail();
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    if (ended)
        close(fds[1]);
    return fds[0];
}

int64_t hio_fd_path(int fd, char *buf, size_t cap)
{
#if defined(F_GETPATH)
    char p[PATH_MAX];
    if (fcntl(fd, F_GETPATH, p) < 0)
        return fail();
    size_t n = strlen(p);
    if (n >= cap)
        return -L_ENAMETOOLONG;
    memcpy(buf, p, n + 1);
    return (int64_t)n;
#else
    (void)fd;
    (void)buf;
    (void)cap;
    return -L_ENOTSUP;
#endif
}

int64_t hio_access_fd(int fd, uint32_t mode)
{
#if defined(F_GETPATH)
    char p[PATH_MAX];
    if (fcntl(fd, F_GETPATH, p) < 0)
        return fail();
    return access(p, (int)mode) < 0 ? fail() : 0;
#else
    struct stat st;
    if (fstat(fd, &st) < 0)
        return fail();
    unsigned bits = st.st_uid == getuid() ? (st.st_mode >> 6) & 7 : st.st_gid == getgid() ? (st.st_mode >> 3) & 7 : st.st_mode & 7;
    if (getuid() == 0)
        bits |= 6 | ((st.st_mode & 0111) || S_ISDIR(st.st_mode) ? 1 : 0);
    return (mode & ~bits) ? -L_EACCES : 0;
#endif
}

#endif

#endif
