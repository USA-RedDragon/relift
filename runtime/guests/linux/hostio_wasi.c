/**
 * @file hostio_wasi.c
 * @brief hostio.h over WASI preview 1 through wasi-libc. The host has one
 * process and one thread and no users, permissions, pipes, sockets, epoll,
 * eventfd, timerfd or inotify: each of those answers as a Linux kernel
 * without the facility does. Descriptors cannot be duplicated (preview 1 has
 * only a renumber), so dup and dup2 answer ENOSYS except dup2 onto itself.
 * The process's identity is the Linux layer's own (uid and gid 1000, parent
 * process 0).
 */
#if defined(__wasi__)

#include "hostio.h"
#include "hostwasi.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wasi/api.h>

int lx_errno(int e);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

static int dirfd_of(int dir) { return dir == HIO_CWD ? AT_FDCWD : dir; }

enum { MAX_TRACKED = 1024 };

static char *g_paths[MAX_TRACKED];

const char *hwasi_fd_path(int fd) { return fd >= 0 && fd < MAX_TRACKED ? g_paths[fd] : NULL; }

static void note_path(int fd, int dir, const char *path)
{
    if (fd < 0 || fd >= MAX_TRACKED)
        return;
    free(g_paths[fd]);
    g_paths[fd] = NULL;
    char base[PATH_MAX];
    const char *b = NULL;
    if (path[0] != '/') {
        if (dir == HIO_CWD)
            b = getcwd(base, sizeof base);
        else
            b = hwasi_fd_path(dir);
        if (!b)
            return;
    }
    size_t n = strlen(path) + (b ? strlen(b) + 2 : 1);
    char *p = malloc(n);
    if (!p)
        return;
    if (b)
        snprintf(p, n, "%s/%s", b, path);
    else
        strcpy(p, path);
    g_paths[fd] = p;
}

void hio_init(void) {}

int64_t hio_open(int dir, const char *path, uint32_t lf, uint32_t mode)
{
    int f = 0;
    switch (lf & L_O_ACCMODE) {
    case L_O_RDONLY:
        f = O_RDONLY;
        break;
    case L_O_WRONLY:
        f = O_WRONLY;
        break;
    case L_O_RDWR:
        f = O_RDWR;
        break;
    default:
        return -L_EINVAL;
    }
    if ((lf & L_O_TMPFILE) == L_O_TMPFILE || (lf & L_O_PATH))
        return -L_EINVAL;
    if (lf & L_O_CREAT)
        f |= O_CREAT;
    if (lf & L_O_EXCL)
        f |= O_EXCL;
    if (lf & L_O_TRUNC)
        f |= O_TRUNC;
    if (lf & L_O_APPEND)
        f |= O_APPEND;
    if (lf & L_O_NONBLOCK)
        f |= O_NONBLOCK;
    if (lf & L_O_DIRECTORY)
        f |= O_DIRECTORY;
    if (lf & L_O_NOFOLLOW)
        f |= O_NOFOLLOW;
    if ((lf & L_O_SYNC) == L_O_SYNC)
        f |= O_SYNC;
    else if (lf & L_O_DSYNC)
        f |= O_DSYNC;
    int fd = openat(dirfd_of(dir), path, f, (mode_t)mode);
    if (fd < 0)
        return fail();
    note_path(fd, dir, path);
    return fd;
}

int64_t hio_close(int fd)
{
    if (close(fd) < 0)
        return fail();
    if (fd >= 0 && fd < MAX_TRACKED) {
        free(g_paths[fd]);
        g_paths[fd] = NULL;
    }
    return 0;
}

int64_t hio_read(int fd, void *buf, size_t n)
{
    ssize_t r = read(fd, buf, n);
    return r < 0 ? fail() : r;
}

int64_t hio_write(int fd, const void *buf, size_t n)
{
    ssize_t r = write(fd, buf, n);
    return r < 0 ? fail() : r;
}

int64_t hio_pread(int fd, void *buf, size_t n, uint64_t off)
{
    ssize_t r = pread(fd, buf, n, (off_t)off);
    return r < 0 ? fail() : r;
}

int64_t hio_pwrite(int fd, const void *buf, size_t n, uint64_t off)
{
    ssize_t r = pwrite(fd, buf, n, (off_t)off);
    return r < 0 ? fail() : r;
}

int64_t hio_lseek(int fd, int64_t off, int whence)
{
    int w;
    switch (whence) {
    case L_SEEK_SET:
        w = SEEK_SET;
        break;
    case L_SEEK_CUR:
        w = SEEK_CUR;
        break;
    case L_SEEK_END:
        w = SEEK_END;
        break;
    default:
        return -L_EINVAL;
    }
    off_t r = lseek(fd, (off_t)off, w);
    return r < 0 ? fail() : (int64_t)r;
}

static void convert(const struct stat *s, l_stat *o)
{
    memset(o, 0, sizeof *o);
    o->st_dev = (uint64_t)s->st_dev;
    o->st_ino = (uint64_t)s->st_ino;
    o->st_mode = (uint32_t)s->st_mode;
    o->st_nlink = (uint32_t)s->st_nlink;
    o->st_uid = hio_uid();
    o->st_gid = hio_gid();
    o->st_size = (int64_t)s->st_size;
    o->st_blksize = 4096;
    o->st_blocks = ((int64_t)s->st_size + 511) / 512;
    o->st_atime_sec = (int64_t)s->st_atim.tv_sec;
    o->st_atime_ns = (uint64_t)s->st_atim.tv_nsec;
    o->st_mtime_sec = (int64_t)s->st_mtim.tv_sec;
    o->st_mtime_ns = (uint64_t)s->st_mtim.tv_nsec;
    o->st_ctime_sec = (int64_t)s->st_ctim.tv_sec;
    o->st_ctime_ns = (uint64_t)s->st_ctim.tv_nsec;
}

int64_t hio_fstat(int fd, l_stat *st)
{
    struct stat s;
    if (fstat(fd, &s) < 0)
        return fail();
    convert(&s, st);
    return 0;
}

int64_t hio_stat(int dir, const char *path, bool nofollow, l_stat *st)
{
    struct stat s;
    if (fstatat(dirfd_of(dir), path, &s, nofollow ? AT_SYMLINK_NOFOLLOW : 0) < 0)
        return fail();
    convert(&s, st);
    return 0;
}

int64_t hio_ftruncate(int fd, uint64_t len) { return ftruncate(fd, (off_t)len) < 0 ? fail() : 0; }

int64_t hio_fsync(int fd) { return fsync(fd) < 0 ? fail() : 0; }

int64_t hio_dup(int fd, int min)
{
    (void)fd;
    (void)min;
    return -L_ENOSYS;
}

int64_t hio_dup2(int fd, int target)
{
    struct stat s;
    if (fstat(fd, &s) < 0)
        return fail();
    return fd == target ? target : -L_ENOSYS;
}

int64_t hio_pipe(int fds[2])
{
    (void)fds;
    return -L_ENOSYS;
}

int64_t hio_mkdir(int dir, const char *path, uint32_t mode) { return mkdirat(dirfd_of(dir), path, (mode_t)mode) < 0 ? fail() : 0; }

int64_t hio_symlink(const char *target, int dir, const char *path) { return symlinkat(target, dirfd_of(dir), path) < 0 ? fail() : 0; }

int64_t hio_link(int od, const char *op, int nd, const char *np, bool follow)
{
    return linkat(dirfd_of(od), op, dirfd_of(nd), np, follow ? AT_SYMLINK_FOLLOW : 0) < 0 ? fail() : 0;
}

int64_t hio_mkfifo(int dir, const char *path, uint32_t mode)
{
    (void)dir;
    (void)path;
    (void)mode;
    return -L_EPERM;
}

int64_t hio_statfs(int fd, const char *path, l_statfs *out)
{
    struct statvfs v;
    if ((path ? statvfs(path, &v) : fstatvfs(fd, &v)) < 0)
        return fail();
    memset(out, 0, sizeof *out);
    out->f_type = 0xef53;
    out->f_bsize = (int64_t)v.f_bsize;
    out->f_frsize = (int64_t)(v.f_frsize ? v.f_frsize : v.f_bsize);
    out->f_blocks = v.f_blocks;
    out->f_bfree = v.f_bfree;
    out->f_bavail = v.f_bavail;
    out->f_files = v.f_files;
    out->f_ffree = v.f_ffree;
    out->f_namelen = (int64_t)v.f_namemax;
    out->f_flags = (v.f_flag & ST_RDONLY) ? 1 : 0;
    return 0;
}

int64_t hio_unlink(int dir, const char *path, bool remove_dir)
{
    return unlinkat(dirfd_of(dir), path, remove_dir ? AT_REMOVEDIR : 0) < 0 ? fail() : 0;
}

int64_t hio_rename(int od, const char *op, int nd, const char *np)
{
    return renameat(dirfd_of(od), op, dirfd_of(nd), np) < 0 ? fail() : 0;
}

int64_t hio_access(int dir, const char *path, uint32_t mode)
{
    struct stat s;
    if (fstatat(dirfd_of(dir), path, &s, 0) < 0)
        return fail();
    (void)mode;
    return 0;
}

int64_t hio_readlink(int dir, const char *path, char *buf, size_t n)
{
    ssize_t r = readlinkat(dirfd_of(dir), path, buf, n);
    return r < 0 ? fail() : r;
}

int64_t hio_getcwd(char *buf, size_t n)
{
    if (!getcwd(buf, n))
        return fail();
    return (int64_t)strlen(buf) + 1;
}

int64_t hio_chdir(const char *path) { return chdir(path) < 0 ? fail() : 0; }

int64_t hio_chmod(int dir, const char *path, uint32_t mode)
{
    struct stat s;
    (void)mode;
    if (fstatat(dirfd_of(dir), path, &s, 0) < 0)
        return fail();
    return -L_EPERM;
}

int64_t hio_utimens(int dir, const char *path, const int64_t t[4], bool nofollow)
{
    struct timespec ts[2];
    for (int i = 0; i < 2; i++) {
        ts[i].tv_sec = (time_t)t[2 * i];
        if (t[2 * i + 1] == 0x3fffffff)
            ts[i].tv_nsec = UTIME_NOW;
        else if (t[2 * i + 1] == 0x3ffffffe)
            ts[i].tv_nsec = UTIME_OMIT;
        else
            ts[i].tv_nsec = (long)t[2 * i + 1];
    }
    if (!path[0] && dir != HIO_CWD)
        return futimens(dir, ts) < 0 ? fail() : 0;
    return utimensat(dirfd_of(dir), path, ts, nofollow ? AT_SYMLINK_NOFOLLOW : 0) < 0 ? fail() : 0;
}

bool hio_isatty(int fd) { return isatty(fd) == 1; }

int64_t hio_winsize(int fd, uint16_t ws[4])
{
    (void)ws;
    struct stat s;
    if (fstat(fd, &s) < 0)
        return fail();
    return -L_ENOTTY;
}

int64_t hio_nread(int fd, int32_t *n)
{
    struct stat s;
    if (fstat(fd, &s) < 0)
        return fail();
    if (!S_ISREG(s.st_mode))
        return -L_ENOTTY;
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0)
        return fail();
    int64_t left = (int64_t)s.st_size - (int64_t)pos;
    *n = left < 0 ? 0 : left > INT32_MAX ? INT32_MAX : (int32_t)left;
    return 0;
}

int64_t hio_ioctl(int fd, unsigned long req, void *buf)
{
    (void)req;
    (void)buf;
    struct stat s;
    if (fstat(fd, &s) < 0)
        return fail();
    return -L_ENOTTY;
}

int64_t hio_set_nonblock(int fd, bool on)
{
    int f = fcntl(fd, F_GETFL);
    if (f < 0)
        return fail();
    f = on ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK);
    return fcntl(fd, F_SETFL, f) < 0 ? fail() : 0;
}

int64_t hio_get_status_flags(int fd)
{
    int f = fcntl(fd, F_GETFL);
    if (f < 0)
        return fail();
    int64_t r = 0;
    switch (f & O_ACCMODE) {
    case O_WRONLY:
        r |= L_O_WRONLY;
        break;
    case O_RDWR:
        r |= L_O_RDWR;
        break;
    default:
        break;
    }
    if (f & O_APPEND)
        r |= L_O_APPEND;
    if (f & O_NONBLOCK)
        r |= L_O_NONBLOCK;
    return r;
}

int64_t hio_set_status_flags(int fd, uint32_t lf)
{
    int f = fcntl(fd, F_GETFL);
    if (f < 0)
        return fail();
    f &= ~(O_APPEND | O_NONBLOCK);
    if (lf & L_O_APPEND)
        f |= O_APPEND;
    if (lf & L_O_NONBLOCK)
        f |= O_NONBLOCK;
    return fcntl(fd, F_SETFL, f) < 0 ? fail() : 0;
}

static uint32_t from_revents(short rev)
{
    uint32_t out = 0;
    if (rev & POLLIN)
        out |= L_POLLIN;
    if (rev & POLLOUT)
        out |= L_POLLOUT;
    if (rev & POLLERR)
        out |= L_POLLERR;
    if (rev & POLLHUP)
        out |= L_POLLHUP;
    if (rev & POLLNVAL)
        out |= L_POLLNVAL;
    return out;
}

int64_t hio_poll(int fd, uint32_t events, int64_t timeout_ns)
{
    struct pollfd p = { .fd = fd, .events = 0, .revents = 0 };
    if (events & L_POLLIN)
        p.events |= POLLIN;
    if (events & L_POLLOUT)
        p.events |= POLLOUT;
    int ms = timeout_ns < 0 ? -1 : (int)((timeout_ns + 999999) / 1000000);
    int r = poll(&p, 1, ms);
    if (r < 0)
        return fail();
    return from_revents(p.revents);
}

void *hio_waker_new(void) { return calloc(1, sizeof(int)); }

void hio_waker_free(void *w) { free(w); }

void hio_waker_kick(void *w)
{
    if (w)
        __atomic_store_n((int *)w, 1, __ATOMIC_RELEASE);
}

void hio_waker_clear(void *w)
{
    if (w)
        __atomic_store_n((int *)w, 0, __ATOMIC_RELEASE);
}

int64_t hio_wait(int fd, uint32_t events, int64_t timeout_ns, void *waker)
{
    int *kick = waker;
    struct pollfd p = { .fd = fd, .events = 0 };
    if (events & L_POLLIN)
        p.events |= POLLIN;
    if (events & L_POLLOUT)
        p.events |= POLLOUT;
    int ms = timeout_ns < 0 ? -1 : (int)((timeout_ns + 999999) / 1000000);
    if (kick && __atomic_load_n(kick, __ATOMIC_ACQUIRE) && fd < 0)
        return -L_EINTR;
    int r = poll(&p, 1, ms);
    if (r < 0)
        return fail();
    uint32_t out = from_revents(p.revents);
    if (out)
        return out;
    if (kick && __atomic_load_n(kick, __ATOMIC_ACQUIRE))
        return -L_EINTR;
    return 0;
}

void *hio_dir_open(int fd) { return fdopendir(fd); }

void hio_dir_close(void *dir) { closedir(dir); }

int64_t hio_dir_next(void *dir, char name[256], uint64_t *ino, uint8_t *type)
{
    errno = 0;
    struct dirent *e = readdir(dir);
    if (!e)
        return errno ? fail() : 0;
    size_t n = strlen(e->d_name);
    if (n > 255)
        n = 255;
    memcpy(name, e->d_name, n);
    name[n] = 0;
    *ino = (uint64_t)e->d_ino;
    switch (e->d_type) {
    case DT_REG:
        *type = L_DT_REG;
        break;
    case DT_DIR:
        *type = L_DT_DIR;
        break;
    case DT_LNK:
        *type = L_DT_LNK;
        break;
    case DT_CHR:
        *type = L_DT_CHR;
        break;
    case DT_BLK:
        *type = L_DT_BLK;
        break;
    default:
        *type = L_DT_UNKNOWN;
        break;
    }
    return 1;
}

void hio_dir_rewind(void *dir) { rewinddir(dir); }

int64_t hio_realtime_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
}

int64_t hio_cputime_ns(void)
{
    __wasi_timestamp_t t;
    if (__wasi_clock_time_get(__WASI_CLOCKID_PROCESS_CPUTIME_ID, 1, &t) != 0)
        return 0;
    return (int64_t)t;
}

int32_t hio_pid(void) { return (int32_t)getpid(); }

int32_t hio_ppid(void) { return 0; }

uint32_t hio_uid(void) { return 1000; }

uint32_t hio_gid(void) { return 1000; }

void hio_nodename(char *buf, size_t n)
{
    if (n == 0)
        return;
    strncpy(buf, "localhost", n);
    buf[n - 1] = 0;
}

uint32_t hio_cpu_count(void) { return 1; }

uint32_t hio_umask(uint32_t mask)
{
    static uint32_t current = 022;
    uint32_t old = current;
    current = mask & 0777;
    return old;
}

int64_t hio_epoll_create(void) { return -L_ENOSYS; }

int64_t hio_epoll_ctl(int ep, int op, int fd, uint32_t events, uint64_t data)
{
    (void)ep;
    (void)op;
    (void)fd;
    (void)events;
    (void)data;
    return -L_EBADF;
}

int64_t hio_epoll_wait(int ep, hio_epoll_event *out, int max, int64_t timeout_ns, void *waker)
{
    (void)ep;
    (void)out;
    (void)max;
    (void)timeout_ns;
    (void)waker;
    return -L_EBADF;
}

int64_t hio_eventfd(uint32_t init, uint32_t flags)
{
    (void)init;
    (void)flags;
    return -L_ENOSYS;
}

int64_t hio_inotify_init1(uint32_t flags)
{
    (void)flags;
    return -L_ENOSYS;
}

int64_t hio_inotify_add_watch(int fd, const char *path, uint32_t mask)
{
    (void)fd;
    (void)path;
    (void)mask;
    return -L_ENOSYS;
}

int64_t hio_inotify_rm_watch(int fd, int wd)
{
    (void)fd;
    (void)wd;
    return -L_ENOSYS;
}

int64_t hio_timerfd_create(int clock, uint32_t flags)
{
    (void)clock;
    (void)flags;
    return -L_ENOSYS;
}

int64_t hio_timerfd_settime(int fd, uint32_t flags, const int64_t nv[4], int64_t old[4])
{
    (void)fd;
    (void)flags;
    (void)nv;
    (void)old;
    return -L_EBADF;
}

int64_t hio_timerfd_gettime(int fd, int64_t v[4])
{
    (void)fd;
    (void)v;
    return -L_EBADF;
}

#endif
