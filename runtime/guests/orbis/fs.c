/**
 * @file fs.c
 * @brief Guest file descriptors over host files: /app0 maps to a host
 * folder (read-only, as the console's is), descriptors 0, 1 and 2 are the
 * host's standard streams, and the libkernel POSIX wrappers that take a
 * descriptor (open, close, _write, _writev, lseek, fstat, _ioctl, poll)
 * with the FreeBSD ABI: open flags, struct stat and struct pollfd as the
 * console's FreeBSD 9 kernel lays them out, and errno through __error.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#else
#include <unistd.h>
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

enum { MAX_FDS = 1024, MAX_PATH_BYTES = 1024, IOV_MAX_GUEST = 1024 };

enum {
    FB_O_ACCMODE = 3, FB_O_WRONLY = 1, FB_O_RDWR = 2, FB_O_NONBLOCK = 4, FB_O_APPEND = 8, FB_O_CREAT = 0x200,
    FB_O_TRUNC = 0x400, FB_O_EXCL = 0x800, FB_O_DIRECTORY = 0x20000, FB_O_CLOEXEC = 0x100000
};

enum { FB_POLLIN = 1, FB_POLLPRI = 2, FB_POLLOUT = 4, FB_POLLRDNORM = 0x40, FB_POLLWRNORM = 4, FB_POLLNVAL = 0x20 };

typedef struct fd_slot {
    int host;
    bool used, sce_writable, owned, inherited, cloexec, socket, ksem, pipe;
    void *data;
    void (*drop)(void *data);
} fd_slot;

static fd_slot g_fds[MAX_FDS];
static char *g_app0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

int rl_orbis_errno_from_host(int e)
{
    switch (e) {
    case 0: return 0;
    case EPERM: return RL_ORBIS_EPERM;
    case ENOENT: return RL_ORBIS_ENOENT;
    case EINTR: return RL_ORBIS_EINTR;
    case EIO: return RL_ORBIS_EIO;
    case ENXIO: return RL_ORBIS_ENXIO;
    case EBADF: return RL_ORBIS_EBADF;
    case ENOMEM: return RL_ORBIS_ENOMEM;
    case EACCES: return RL_ORBIS_EACCES;
    case EBUSY: return RL_ORBIS_EBUSY;
    case EEXIST: return RL_ORBIS_EEXIST;
    case ENOTDIR: return RL_ORBIS_ENOTDIR;
    case EISDIR: return RL_ORBIS_EISDIR;
    case EINVAL: return RL_ORBIS_EINVAL;
    case ENFILE: return RL_ORBIS_ENFILE;
    case EMFILE: return RL_ORBIS_EMFILE;
    case ENOTTY: return RL_ORBIS_ENOTTY;
    case EFBIG: return RL_ORBIS_EFBIG;
    case ENOSPC: return RL_ORBIS_ENOSPC;
    case ESPIPE: return RL_ORBIS_ESPIPE;
    case EROFS: return RL_ORBIS_EROFS;
    case EPIPE: return RL_ORBIS_EPIPE;
    case EAGAIN: return RL_ORBIS_EAGAIN;
    case ENAMETOOLONG: return RL_ORBIS_ENAMETOOLONG;
    default: return RL_ORBIS_EIO;
    }
}

uint64_t rl_orbis_fail(int e)
{
    rl_orbis_set_errno(e);
    return RL_ORBIS_FAIL;
}

uint64_t rl_orbis_fail_host(int host_errno) { return rl_orbis_fail(rl_orbis_errno_from_host(host_errno)); }

static void pipe_mark_closed(void *data);
static void pipe_changed(void);

static fd_slot take_slot(int fd)
{
    fd_slot s = g_fds[fd];
    g_fds[fd] = (fd_slot){ .host = -1 };
    if (s.drop)
        for (int i = 0; i < MAX_FDS; i++)
            if (g_fds[i].used && g_fds[i].drop == s.drop && g_fds[i].data == s.data) {
                s.drop = NULL;
                break;
            }
    if (s.pipe && s.drop)
        pipe_mark_closed(s.data);
    return s;
}

static int drop_slot(fd_slot s)
{
    if (!s.used)
        return RL_ORBIS_EBADF;
    if (s.drop)
        s.drop(s.data);
    return s.owned && close(s.host) ? rl_orbis_errno_from_host(errno) : 0;
}

int rl_orbis_fs_init(const char *app0)
{
    rl_orbis_sce_fs_mount(app0);
    pthread_mutex_lock(&g_lock);
    free(g_app0);
    g_app0 = app0 ? strdup(app0) : NULL;
    for (int i = 0; i < MAX_FDS; i++)
        (void)drop_slot(take_slot(i));
    for (int i = 0; i < 3; i++)
        g_fds[i] = (fd_slot){ .host = i, .used = true, .sce_writable = i != 0, .inherited = true };
    pthread_mutex_unlock(&g_lock);
    pipe_changed();
    return 0;
}

void rl_orbis_fs_reset(void)
{
    rl_orbis_download_mount_configure(NULL, 0);
    rl_orbis_sce_fs_mount(NULL);
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_FDS; i++)
        (void)drop_slot(take_slot(i));
    pthread_mutex_unlock(&g_lock);
    pipe_changed();
}

static int host_fd(int fd, const char *api)
{
    if (fd < 0 || fd >= MAX_FDS)
        return -1;
    pthread_mutex_lock(&g_lock);
    const bool pipe = g_fds[fd].used && g_fds[fd].pipe;
    int h = g_fds[fd].used ? g_fds[fd].host : -1;
    pthread_mutex_unlock(&g_lock);
    if (pipe)
        rl_orbis_stop("orbis-fs", "%s: operation on a pipe is not modeled", api);
    return h;
}

static int duplicate_host(int fd)
{
#ifdef _WIN32
    return dup(fd);
#else
    return fcntl(fd, F_DUPFD_CLOEXEC, 0);
#endif
}

static int fd_dup(int fd, bool sce_write, const char *api)
{
    if (fd < 0 || fd >= MAX_FDS) {
        errno = EBADF;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    int h = -1;
    const bool pipe = g_fds[fd].used && g_fds[fd].pipe;
    if (!pipe && g_fds[fd].used && !g_fds[fd].socket && !g_fds[fd].ksem && (!sce_write || g_fds[fd].sce_writable))
        h = duplicate_host(g_fds[fd].host);
    else
        errno = EBADF;
    int saved = errno;
    pthread_mutex_unlock(&g_lock);
    if (pipe)
        rl_orbis_stop("orbis-fs", "%s: operation on a pipe is not modeled", api);
    errno = saved;
    return h;
}

int rl_orbis_fd_dup(int fd, const char *api) { return fd_dup(fd, false, api); }

int rl_orbis_fd_limit(void) { return MAX_FDS; }

int rl_orbis_fd_sync(int fd)
{
    int h = rl_orbis_fd_dup(fd, "fsync");
    if (h < 0)
        return -rl_orbis_errno_from_host(errno);
#ifdef _WIN32
    int rc = _commit(h);
#else
    int rc = fsync(h);
#endif
    int error = rc < 0 ? rl_orbis_errno_from_host(errno) : 0;
    close(h);
    return -error;
}

static int install_slot(fd_slot slot)
{
    pthread_mutex_lock(&g_lock);
    int fd = -1;
    for (int i = 0; i < MAX_FDS; i++)
        if (!g_fds[i].used) {
            g_fds[i] = slot;
            fd = i;
            break;
        }
    pthread_mutex_unlock(&g_lock);
    return fd;
}

int rl_orbis_fd_install_flags(int h, bool sce_writable, bool cloexec, void *data, void (*drop)(void *))
{
    return install_slot((fd_slot){ .host = h, .used = true, .sce_writable = sce_writable, .owned = true,
                                   .cloexec = cloexec, .data = data, .drop = drop });
}

typedef struct socket_ref {
    rl_net_sock *handle;
    atomic_uint count;
} socket_ref;

static void drop_socket(void *data)
{
    socket_ref *ref = data;
    if (atomic_fetch_sub_explicit(&ref->count, 1, memory_order_acq_rel) == 1) {
        rl_net_close(ref->handle);
        free(ref);
    }
}

int rl_orbis_fd_install_socket(rl_net_sock *socket)
{
    socket_ref *ref = malloc(sizeof *ref);
    if (!ref)
        return -RL_ORBIS_ENOMEM;
    ref->handle = socket;
    atomic_init(&ref->count, 1);
    int fd = install_slot((fd_slot){ .host = -1, .used = true, .socket = true, .data = ref, .drop = drop_socket });
    if (fd < 0) {
        free(ref);
        return -RL_ORBIS_EMFILE;
    }
    return fd;
}

int rl_orbis_fd_install(int h, bool sce_writable, void *data, void (*drop)(void *))
{
    return rl_orbis_fd_install_flags(h, sce_writable, false, data, drop);
}

int64_t rl_orbis_fd_visit(int fd, const char *api, int64_t (*visit)(int, void *, void *), void *arg)
{
    if (fd < 0 || fd >= MAX_FDS)
        return -RL_ORBIS_EBADF;
    pthread_mutex_lock(&g_lock);
    fd_slot s = g_fds[fd];
    const bool pipe = s.used && s.pipe;
    int64_t result = pipe && !api ? 0 : s.used && !s.socket && !s.ksem && !pipe ?
                     visit(s.host, s.data, arg) : -RL_ORBIS_EBADF;
    pthread_mutex_unlock(&g_lock);
    if (pipe && api)
        rl_orbis_stop("orbis-fs", "%s: operation on a pipe is not modeled", api);
    return result;
}

int64_t rl_orbis_fd_visit_socket(int fd, int64_t (*visit)(rl_net_sock *, void *), void *arg)
{
    if (fd < 0 || fd >= MAX_FDS)
        return -RL_ORBIS_EBADF;
    pthread_mutex_lock(&g_lock);
    fd_slot s = g_fds[fd];
    socket_ref *ref = s.used && s.socket ? s.data : NULL;
    if (ref)
        atomic_fetch_add_explicit(&ref->count, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g_lock);
    if (!ref)
        return s.used ? -RL_ORBIS_ENOTSOCK : -RL_ORBIS_EBADF;
    int64_t result = visit(ref->handle, arg);
    drop_socket(ref);
    return result;
}

/** @brief Maps a guest path to a host path under the /app0 folder; 0 or a FreeBSD errno. */
static int resolve(const char *path, char *out, size_t n, bool *app0)
{
    const char *rest = path;
    *app0 = false;
    if (!strncmp(path, "/app0", 5) && (path[5] == '/' || path[5] == 0)) {
        rest = path + 5;
        *app0 = true;
    } else if (path[0] == '/') {
        return RL_ORBIS_ENOENT;
    } else {
        *app0 = true;
    }
    if (!g_app0)
        return RL_ORBIS_ENOENT;
    for (const char *p = rest; *p;) {
        const char *e = p;
        while (*e && *e != '/')
            e++;
        if (e - p == 2 && p[0] == '.' && p[1] == '.')
            return RL_ORBIS_EACCES;
        p = *e ? e + 1 : e;
    }
    int w = snprintf(out, n, "%s%s%s", g_app0, rest[0] == '/' || rest[0] == 0 ? "" : "/", rest);
    return w < 0 || (size_t)w >= n ? RL_ORBIS_ENAMETOOLONG : 0;
}

uint64_t h_open(rl_orbis_call *k)
{
    char path[MAX_PATH_BYTES], host[MAX_PATH_BYTES * 2];
    if (!rl_orbis_read_cstr(k->a[0], path, sizeof path))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    int flags = (int)k->a[1];
    bool app0;
    int e = resolve(path, host, sizeof host, &app0);
    if (e)
        return rl_orbis_fail(e);
    if ((flags & FB_O_ACCMODE) == 3)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    if (app0 && ((flags & FB_O_ACCMODE) != 0 || (flags & (FB_O_CREAT | FB_O_TRUNC | FB_O_APPEND))))
        return rl_orbis_fail(RL_ORBIS_EROFS);
    int hf = O_BINARY;
    hf |= (flags & FB_O_ACCMODE) == FB_O_RDWR ? O_RDWR : (flags & FB_O_ACCMODE) == FB_O_WRONLY ? O_WRONLY : O_RDONLY;
    if (flags & FB_O_APPEND)
        hf |= O_APPEND;
    if (flags & FB_O_CREAT)
        hf |= O_CREAT;
    if (flags & FB_O_TRUNC)
        hf |= O_TRUNC;
    if (flags & FB_O_EXCL)
        hf |= O_EXCL;
#ifdef O_DIRECTORY
    if (flags & FB_O_DIRECTORY)
        hf |= O_DIRECTORY;
#endif
    int h = open(host, hf, (int)k->a[2] & 0777);
    if (h < 0)
        return rl_orbis_fail_host(errno);
    int fd = rl_orbis_fd_install(h, false, NULL, NULL);
    if (fd < 0) {
        close(h);
        return rl_orbis_fail(RL_ORBIS_EMFILE);
    }
    return (uint64_t)fd;
}

int rl_orbis_fd_close(int fd)
{
    if (fd < 0 || fd >= MAX_FDS)
        return RL_ORBIS_EBADF;
    pthread_mutex_lock(&g_lock);
    fd_slot s = take_slot(fd);
    pthread_mutex_unlock(&g_lock);
    if (s.pipe && s.drop)
        pipe_changed();
    return drop_slot(s);
}

static int64_t duplicate_guest(int source, int target, bool fixed, bool cloexec)
{
    if (source < 0 || source >= MAX_FDS || target < 0 || target >= MAX_FDS)
        return -RL_ORBIS_EBADF;
    pthread_mutex_lock(&g_lock);
    fd_slot original = g_fds[source], replaced = { 0 };
    int result = -RL_ORBIS_EBADF;
    if (original.used) {
        if (!fixed)
            while (target < MAX_FDS && g_fds[target].used)
                target++;
        if (target == MAX_FDS) {
            result = -RL_ORBIS_EMFILE;
        } else if (fixed && source == target) {
            g_fds[target].cloexec |= cloexec;
            result = target;
        } else {
            const bool hostless = original.socket || original.ksem || original.pipe;
            int host = hostless ? -1 : duplicate_host(original.host);
            if (host < 0 && !hostless) {
                result = -rl_orbis_errno_from_host(errno);
            } else {
                replaced = take_slot(target);
                original.host = host;
                original.owned = !hostless;
                original.cloexec = cloexec;
                g_fds[target] = original;
                result = target;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (replaced.pipe && replaced.drop)
        pipe_changed();
    if (replaced.used)
        (void)drop_slot(replaced);
    return result;
}

int64_t rl_orbis_sys_dup(rl_orbis_call *k, bool fixed)
{
    return duplicate_guest((int32_t)k->a[0], fixed ? (int32_t)k->a[1] : 0, fixed, false);
}

enum { PIPE_ATOMIC = 512, PIPE_QUEUE_BYTES = 16384 };

typedef struct orbis_pipe orbis_pipe;

typedef struct orbis_pipe_end {
    orbis_pipe *pair;
    unsigned side;
    uint32_t status;
} orbis_pipe_end;

struct orbis_pipe {
    orbis_pipe_end ends[2];
    atomic_uint refs;
    bool stream, closed[2];
    size_t used[2];
    uint8_t bytes[2][PIPE_QUEUE_BYTES];
};

static rl_orbis_pipe_watch *g_pipe_watches;
static pthread_mutex_t g_pipe_watch_lock = PTHREAD_MUTEX_INITIALIZER;

static void pipe_changed(void)
{
    pthread_mutex_lock(&g_pipe_watch_lock);
    for (rl_orbis_pipe_watch *watch = g_pipe_watches; watch; watch = watch->next)
        watch->notify(watch->userdata);
    pthread_mutex_unlock(&g_pipe_watch_lock);
}

static void pipe_mark_closed(void *data)
{
    const orbis_pipe_end *end = data;
    end->pair->closed[end->side] = true;
}

void rl_orbis_pipe_watch_set(rl_orbis_pipe_watch *watch, bool enable)
{
    pthread_mutex_lock(&g_pipe_watch_lock);
    if (enable) {
        watch->next = g_pipe_watches;
        g_pipe_watches = watch;
    } else {
        rl_orbis_pipe_watch **p = &g_pipe_watches;
        while (*p && *p != watch)
            p = &(*p)->next;
        if (*p)
            *p = watch->next;
    }
    pthread_mutex_unlock(&g_pipe_watch_lock);
}

void rl_orbis_pipe_put(void *data)
{
    if (!data)
        return;
    const orbis_pipe_end *end = data;
    orbis_pipe *pair = end->pair;
    if (atomic_fetch_sub_explicit(&pair->refs, 1, memory_order_acq_rel) == 1)
        free(pair);
}

void *rl_orbis_pipe_pin(int fd)
{
    if (fd < 0 || fd >= MAX_FDS)
        return NULL;
    pthread_mutex_lock(&g_lock);
    orbis_pipe_end *end = g_fds[fd].used && g_fds[fd].pipe ? g_fds[fd].data : NULL;
    if (end)
        atomic_fetch_add_explicit(&end->pair->refs, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g_lock);
    return end;
}

static unsigned pipe_watch_count(const void *end)
{
    unsigned n = 0;
    pthread_mutex_lock(&g_pipe_watch_lock);
    for (rl_orbis_pipe_watch *watch = g_pipe_watches; watch; watch = watch->next)
        n += watch->endpoint == end;
    pthread_mutex_unlock(&g_pipe_watch_lock);
    return n;
}

unsigned rl_orbis_pipe_waiters(int fd)
{
    void *end = rl_orbis_pipe_pin(fd);
    if (!end)
        return 0;
    const unsigned n = pipe_watch_count(end);
    rl_orbis_pipe_put(end);
    return n;
}

unsigned rl_orbis_pipe_readiness_waiters(void) { return pipe_watch_count(NULL); }

unsigned rl_orbis_pipe_ready(const void *data)
{
    const orbis_pipe_end *end = data;
    const orbis_pipe *pair = end->pair;
    const unsigned peer = end->side ^ 1;
    unsigned ready = 0;
    pthread_mutex_lock(&g_lock);
    if (pair->used[end->side])
        ready |= RL_ORBIS_PIPE_READ;
    if (pair->closed[peer])
        ready |= RL_ORBIS_PIPE_EOF | RL_ORBIS_PIPE_WRITE;
    else if (PIPE_QUEUE_BYTES - pair->used[peer] >= PIPE_ATOMIC)
        ready |= RL_ORBIS_PIPE_WRITE;
    pthread_mutex_unlock(&g_lock);
    return ready;
}

bool rl_orbis_fd_is_local_stream(int fd)
{
    orbis_pipe_end *end = rl_orbis_pipe_pin(fd);
    const bool stream = end && end->pair->stream;
    rl_orbis_pipe_put(end);
    return stream;
}

static int64_t install_queue_pair(uint64_t addr, uint32_t flags, bool stream)
{
    pthread_mutex_lock(&g_lock);
    uint32_t fd[2];
    unsigned count = 0;
    for (uint32_t i = 0; i < MAX_FDS && count < 2; ++i)
        if (!g_fds[i].used)
            fd[count++] = i;
    int64_t result = -RL_ORBIS_EMFILE;
    if (count == 2) {
        orbis_pipe *pair = calloc(1, sizeof *pair);
        if (!pair) {
            result = -RL_ORBIS_ENOMEM;
        } else if (!addr || !rl_orbis_guest_accessible(addr, sizeof fd, RL_VM_W) || !rl_orbis_write(addr, fd, sizeof fd)) {
            free(pair);
            result = -RL_ORBIS_EFAULT;
        } else {
            pair->stream = stream;
            atomic_init(&pair->refs, 2);
            for (unsigned i = 0; i < 2; ++i) {
                pair->ends[i] = (orbis_pipe_end){ .pair = pair, .side = i, .status = flags & FB_O_NONBLOCK };
                g_fds[fd[i]] = (fd_slot){ .host = -1, .used = true, .cloexec = (flags & FB_O_CLOEXEC) != 0,
                                          .pipe = true, .data = &pair->ends[i], .drop = rl_orbis_pipe_put };
            }
            result = 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}

const char *rl_orbis_sys_pipe2(const rl_orbis_call *k, int64_t *result)
{
    const uint32_t flags = (uint32_t)k->a[1];
    *result = flags & ~(uint32_t)(FB_O_NONBLOCK | FB_O_CLOEXEC) ? -RL_ORBIS_EINVAL :
              install_queue_pair(k->a[0], flags, false);
    return NULL;
}

const char *rl_orbis_sys_socketpair(const rl_orbis_call *k, int64_t *result)
{
    enum { BSD_AF_LOCAL = 1, BSD_SOCK_STREAM = 1, BSD_SOCK_CLOEXEC = 0x10000000, BSD_SOCK_NONBLOCK = 0x20000000 };
    const uint32_t type = (uint32_t)k->a[1];
    if ((uint32_t)k->a[0] != BSD_AF_LOCAL || (uint32_t)k->a[2] ||
        (type & ~(uint32_t)(BSD_SOCK_CLOEXEC | BSD_SOCK_NONBLOCK)) != BSD_SOCK_STREAM)
        return "socketpair: only AF_LOCAL/SOCK_STREAM with protocol 0 and CLOEXEC/NONBLOCK is modeled";
    const uint32_t flags = (type & BSD_SOCK_CLOEXEC ? FB_O_CLOEXEC : 0) |
                           (type & BSD_SOCK_NONBLOCK ? FB_O_NONBLOCK : 0);
    *result = install_queue_pair(k->a[3], flags, true);
    return NULL;
}

typedef struct pipe_io_wait {
    orbis_pipe_end *end;
    uint64_t (*iov)[2];
    uint64_t requested, progress;
    uint32_t count;
    bool output, changed, nonblock;
} pipe_io_wait;

static bool pipe_copy(pipe_io_wait *io, uint8_t *bytes, size_t n)
{
    uint64_t offset = io->progress;
    for (uint32_t i = 0; i < io->count && n; ++i) {
        const uint64_t base = io->iov[i][0], len = io->iov[i][1];
        if (offset >= len) {
            offset -= len;
            continue;
        }
        const uint64_t available = len - offset;
        const size_t part = available < n ? (size_t)available : n;
        if (offset > UINT64_MAX - base)
            return false;
        const uint64_t addr = base + offset;
        if (!rl_orbis_guest_accessible(addr, part, io->output ? RL_VM_R : RL_VM_W) ||
            !(io->output ? rl_orbis_read(addr, bytes, part) : rl_orbis_write(addr, bytes, part)))
            return false;
        bytes += part;
        n -= part;
        offset = 0;
    }
    return !n;
}

static int pipe_read_iov(pipe_io_wait *io, uint64_t addr, uint32_t count)
{
    if (count > IOV_MAX_GUEST)
        return -RL_ORBIS_EINVAL;
    if (!count)
        return 0;
    const size_t wire = (size_t)count * sizeof io->iov[0];
    io->iov = malloc(wire);
    if (!io->iov)
        return -RL_ORBIS_ENOMEM;
    if (!rl_orbis_guest_accessible(addr, wire, RL_VM_R) || !rl_orbis_read(addr, io->iov, wire))
        return -RL_ORBIS_EFAULT;
    io->count = count;
    for (uint32_t i = 0; i < count; ++i) {
        if (io->iov[i][1] > INT64_MAX - io->requested)
            return -RL_ORBIS_EINVAL;
        io->requested += io->iov[i][1];
    }
    return 0;
}

static bool pipe_try_transfer(void *arg, int64_t *result, int64_t *delay)
{
    pipe_io_wait *io = arg;
    const orbis_pipe_end *end = io->end;
    orbis_pipe *pair = end->pair;
    const unsigned peer = end->side ^ 1, queue = io->output ? peer : end->side;
    const uint64_t requested = io->requested;
    size_t *used = &pair->used[queue];
    uint8_t *bytes = pair->bytes[queue];
    *delay = -1;
    *result = 0;
    if (rl_orbis_exited(NULL)) {
        *result = -RL_ORBIS_EINTR;
        return true;
    }
    pthread_mutex_lock(&g_lock);
    const bool closed = pair->closed[peer];
    io->nonblock = (end->status & FB_O_NONBLOCK) != 0;
    bool complete = true;
    if (io->output && closed) {
        *result = io->progress ? (int64_t)io->progress : -RL_ORBIS_EPIPE;
    } else if (requested && io->output) {
        const uint64_t remaining = requested - io->progress;
        const size_t space = PIPE_QUEUE_BYTES - *used;
        const size_t n = remaining < space ? (size_t)remaining : space;
        if (!n || (!pair->stream && requested <= PIPE_ATOMIC && n < requested)) {
            if (io->nonblock)
                *result = -RL_ORBIS_EAGAIN;
            else
                complete = false;
        } else if (!pipe_copy(io, bytes + *used, n)) {
            *result = -RL_ORBIS_EFAULT;
        } else {
            *used += n;
            io->progress += n;
            io->changed = true;
            *result = (int64_t)io->progress;
        }
    } else if (requested) {
        const size_t n = requested < *used ? (size_t)requested : *used;
        if (!n) {
            if (!closed && !io->nonblock)
                complete = false;
            else
                *result = closed ? 0 : -RL_ORBIS_EAGAIN;
        } else if (!pipe_copy(io, bytes, n)) {
            *result = -RL_ORBIS_EFAULT;
        } else {
            *used -= n;
            memmove(bytes, bytes + n, *used);
            io->changed = true;
            *result = (int64_t)n;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return complete;
}

static void pipe_wake_transfer(void *arg)
{
    (void)arg;
    rl_orbis_wake_event();
}

static bool pipe_transfer(rl_orbis_call *k, bool output, bool vector, bool positional, int64_t *result)
{
    const uint32_t fd = (uint32_t)k->a[0];
    for (;;) {
        orbis_pipe_end *end = rl_orbis_pipe_pin((int32_t)fd);
        if (!end)
            return false;
        uint64_t scalar[1][2] = { { k->a[1], k->a[2] } };
        pipe_io_wait io = { .end = end, .output = output };
        if (positional)
            *result = -RL_ORBIS_ESPIPE;
        else if (vector)
            *result = pipe_read_iov(&io, k->a[1], (uint32_t)k->a[2]);
        else if (k->a[2] > INT64_MAX)
            *result = -RL_ORBIS_EINVAL;
        else {
            io.iov = scalar;
            io.count = 1;
            io.requested = k->a[2];
            *result = 0;
        }
        if (!*result) {
            do {
                int64_t delay;
                io.changed = false;
                if (!pipe_try_transfer(&io, result, &delay)) {
                    rl_orbis_pipe_watch watch = { .notify = pipe_wake_transfer, .endpoint = end };
                    rl_orbis_pipe_watch_set(&watch, true);
                    if (!output)
                        rl_orbis_wait_begin("file-read", fd);
                    *result = rl_orbis_wait_event(k, pipe_try_transfer, &io);
                    if (!output)
                        rl_orbis_wait_end();
                    rl_orbis_pipe_watch_set(&watch, false);
                }
                if (io.changed)
                    pipe_changed();
            } while (io.changed && output && !io.nonblock && io.progress < io.requested);
            if (io.progress && (*result == -RL_ORBIS_EINTR || *result == RL_ORBIS_WAIT_RESTART ||
                                *result == -RL_ORBIS_EAGAIN))
                *result = (int64_t)io.progress;
        }
        if (vector)
            free(io.iov);
        rl_orbis_pipe_put(end);
        if (*result == -RL_ORBIS_EPIPE)
            k->pipe_sigpipe = true;
        if (*result != RL_ORBIS_WAIT_RESTART || !k->wait_signal.number)
            return true;
        rl_orbis_signal_finish(k);
        if (rl_orbis_pending(k->c)) {
            *result = -RL_ORBIS_EINTR;
            return true;
        }
    }
}

enum { ORBIS_KSEM_MAX = 30 };

typedef struct orbis_ksem {
    int32_t value;
    unsigned waiters, parked;
    atomic_uint refs;
    bool dead;
    rl_orbis_ksem_stat stat;
} orbis_ksem;

static atomic_uint g_ksem_count;

static void drop_ksem(void *data)
{
    orbis_ksem *sem = data;
    if (atomic_fetch_sub_explicit(&sem->refs, 1, memory_order_acq_rel) == 1) {
        free(sem);
        atomic_fetch_sub_explicit(&g_ksem_count, 1, memory_order_relaxed);
    }
}

static void ksem_timestamp(int64_t out[2])
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
        rl_orbis_stop("orbis-ksem", "semaphore: host realtime clock unavailable");
    out[0] = (int64_t)ts.tv_sec;
    out[1] = ts.tv_nsec;
}

bool rl_orbis_ksem_stat_snapshot(int fd, rl_orbis_ksem_stat *out)
{
    pthread_mutex_lock(&g_lock);
    const orbis_ksem *sem = (unsigned)fd < MAX_FDS && g_fds[fd].used && g_fds[fd].ksem ? g_fds[fd].data : NULL;
    const bool found = sem != NULL;
    if (found)
        *out = sem->stat;
    pthread_mutex_unlock(&g_lock);
    return found;
}

static int64_t ksem_init(const rl_orbis_call *k)
{
    const uint32_t value = (uint32_t)k->a[1];
    const uint64_t addr = k->a[0];
    if (value > INT32_MAX)
        return -RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    uint64_t fd = 0;
    while (fd < MAX_FDS && g_fds[fd].used)
        ++fd;
    int64_t result = -RL_ORBIS_ENOSPC;
    if (fd < MAX_FDS) {
        if (!addr || !rl_orbis_guest_accessible(addr, sizeof fd, RL_VM_W) || !rl_orbis_write(addr, &fd, sizeof fd)) {
            result = -RL_ORBIS_EFAULT;
        } else if (atomic_load_explicit(&g_ksem_count, memory_order_relaxed) < ORBIS_KSEM_MAX) {
            orbis_ksem *sem = malloc(sizeof *sem);
            if (sem) {
                sem->value = (int32_t)value;
                sem->waiters = sem->parked = 0;
                sem->dead = false;
                atomic_init(&sem->refs, 1);
                sem->stat.mode = 0770;
                rl_orbis_proc_file_identity(&sem->stat.uid, &sem->stat.gid, &sem->stat.mode);
                sem->stat.mode |= 0100000;
                ksem_timestamp(sem->stat.birth);
                memcpy(sem->stat.access, sem->stat.birth, sizeof sem->stat.birth);
                memcpy(sem->stat.change, sem->stat.birth, sizeof sem->stat.birth);
                atomic_fetch_add_explicit(&g_ksem_count, 1, memory_order_relaxed);
                g_fds[fd] = (fd_slot){ .host = -1, .used = true, .cloexec = true, .ksem = true,
                                       .data = sem, .drop = drop_ksem };
                result = 0;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}

unsigned rl_orbis_ksem_waiters(int fd)
{
    pthread_mutex_lock(&g_lock);
    const orbis_ksem *sem = (unsigned)fd < MAX_FDS && g_fds[fd].used && g_fds[fd].ksem ? g_fds[fd].data : NULL;
    const unsigned parked = sem ? sem->parked : 0;
    pthread_mutex_unlock(&g_lock);
    return parked;
}

typedef struct ksem_wait {
    orbis_ksem *sem;
    const int64_t *deadline;
    bool parked;
} ksem_wait;

static bool ksem_try_acquire(void *arg, int64_t *result, int64_t *delay)
{
    ksem_wait *wait = arg;
    pthread_mutex_lock(&g_lock);
    const bool ready = wait->sem->value != 0;
    if (ready)
        --wait->sem->value;
    else if (!wait->parked) {
        wait->parked = true;
        ++wait->sem->parked;
    }
    pthread_mutex_unlock(&g_lock);
    if (ready) {
        *result = 0;
        return true;
    }
    if (!wait->deadline)
        return false;
    const int64_t sec = wait->deadline[0], nsec = wait->deadline[1];
    struct timespec now;
    if (timespec_get(&now, TIME_UTC) != TIME_UTC)
        rl_orbis_stop("orbis-ksem", "ksem_timedwait: host realtime clock unavailable");
    const int64_t now_sec = (int64_t)now.tv_sec;
    const int64_t ns = INT64_C(1000000000);
    if (sec < now_sec || (sec == now_sec && nsec <= now.tv_nsec)) {
        *result = -RL_ORBIS_ETIMEDOUT;
        return true;
    }
    *delay = ns;
    if (sec == now_sec)
        *delay = nsec - now.tv_nsec;
    else if (sec - 1 == now_sec && nsec < now.tv_nsec)
        *delay = ns + nsec - now.tv_nsec;
    return false;
}

static int64_t ksem_call(rl_orbis_call *k, uint32_t nr)
{
    if (nr == 404)
        return ksem_init(k);
    int64_t deadline[2];
    const bool timed = nr == 441 && k->a[1] != 0;
    bool wake = false;
    if (timed) {
        if (!rl_orbis_guest_accessible(k->a[1], sizeof deadline, RL_VM_R) ||
            !rl_orbis_read(k->a[1], deadline, sizeof deadline))
            return -RL_ORBIS_EFAULT;
        if (deadline[1] < 0 || deadline[1] >= INT64_C(1000000000))
            return -RL_ORBIS_EINVAL;
    }
    const uint32_t fd = (uint32_t)k->a[0];
    fd_slot removed = { 0 };
    int32_t value = 0;
    int64_t result = -RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    orbis_ksem *sem = fd < MAX_FDS && g_fds[fd].used && g_fds[fd].ksem ? g_fds[fd].data : NULL;
    if (sem && !sem->dead) {
        switch (nr) {
        case 401:
            if (sem->value == INT32_MAX)
                result = -RL_ORBIS_EOVERFLOW;
            else {
                ++sem->value;
                ksem_timestamp(sem->stat.change);
                wake = sem->waiters != 0;
                result = 0;
            }
            break;
        case 402: case 441:
            ksem_timestamp(sem->stat.access);
            if (sem->value) {
                --sem->value;
                result = 0;
                break;
            }
            {
                ksem_wait wait = { .sem = sem, .deadline = timed ? deadline : NULL };
                atomic_fetch_add_explicit(&sem->refs, 1, memory_order_relaxed);
                ++sem->waiters;
                pthread_mutex_unlock(&g_lock);
                rl_orbis_wait_begin("semaphore", fd);
                result = rl_orbis_wait_event(k, ksem_try_acquire, &wait);
                rl_orbis_wait_end();
                pthread_mutex_lock(&g_lock);
                if (wait.parked)
                    --sem->parked;
                --sem->waiters;
                pthread_mutex_unlock(&g_lock);
                drop_ksem(sem);
                return result;
            }
        case 403:
            ksem_timestamp(sem->stat.access);
            if (!sem->value)
                result = -RL_ORBIS_EAGAIN;
            else {
                --sem->value;
                result = 0;
            }
            break;
        case 407:
            ksem_timestamp(sem->stat.access);
            value = sem->value;
            result = 0;
            break;
        case 408:
            if (sem->waiters) {
                result = -RL_ORBIS_EBUSY;
                break;
            }
            sem->dead = true;
            removed = take_slot((int)fd);
            result = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (wake)
        rl_orbis_wake_event();
    if (removed.used)
        (void)drop_slot(removed);
    if (!result && nr == 407 && (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof value, RL_VM_W) ||
                                 !rl_orbis_write(k->a[1], &value, sizeof value)))
        return -RL_ORBIS_EFAULT;
    return result;
}

int64_t rl_orbis_sys_ksem(rl_orbis_call *k, uint32_t nr)
{
    for (;;) {
        const int64_t result = ksem_call(k, nr);
        if (result != RL_ORBIS_WAIT_RESTART)
            return result;
        rl_orbis_signal_finish(k);
        if (rl_orbis_pending(k->c))
            return -RL_ORBIS_EINTR;
    }
}

static int fd_status(fd_slot *s, int cmd, int flags)
{
    if (s->socket)
        return -RL_ORBIS_ENOTSUP;
#ifdef _WIN32
    (void)s;
    (void)cmd;
    (void)flags;
    return -RL_ORBIS_ENOTSUP;
#else
    int old = fcntl(s->host, F_GETFL);
    if (old < 0)
        return -rl_orbis_errno_from_host(errno);
    if (cmd == 3) {
        int result = (old & O_ACCMODE) == O_RDWR ? FB_O_RDWR : (old & O_ACCMODE) == O_WRONLY ? FB_O_WRONLY : 0;
        if (old & O_APPEND)
            result |= FB_O_APPEND;
        if (old & O_NONBLOCK)
            result |= FB_O_NONBLOCK;
        return result;
    }
    if (s->inherited || (flags & ~(FB_O_ACCMODE | FB_O_APPEND | FB_O_NONBLOCK)))
        return -RL_ORBIS_ENOTSUP;
    int host = old & ~(O_APPEND | O_NONBLOCK);
    if (flags & FB_O_APPEND)
        host |= O_APPEND;
    if (flags & FB_O_NONBLOCK)
        host |= O_NONBLOCK;
    return fcntl(s->host, F_SETFL, host) < 0 ? -rl_orbis_errno_from_host(errno) : 0;
#endif
}

int64_t rl_orbis_sys_fcntl(rl_orbis_call *k)
{
    int fd = (int32_t)k->a[0], cmd = (int32_t)k->a[1], arg = (int32_t)k->a[2];
    if (fd < 0 || fd >= MAX_FDS)
        return -RL_ORBIS_EBADF;
    if (cmd == 0 || cmd == 17) {
        if (arg < 0 || arg >= MAX_FDS)
            return -RL_ORBIS_EINVAL;
        return duplicate_guest(fd, arg, false, cmd == 17);
    }
    if (cmd == 10 || cmd == 18)
        return duplicate_guest(fd, arg, true, cmd == 18);
    pthread_mutex_lock(&g_lock);
    fd_slot *s = &g_fds[fd];
    int result = -RL_ORBIS_EBADF;
    bool unsupported = false, pipe_unsupported = false;
    if (s->used && s->pipe && cmd >= 3) {
        enum { PIPE_UNMODELED_FLAGS = 0x40 | 0x80 | 0x100 | FB_O_CREAT | 0x10000 };
        orbis_pipe_end *end = s->data;
        if (cmd == 3)
            result = FB_O_RDWR | end->status;
        else if (cmd == 4 && !(arg & PIPE_UNMODELED_FLAGS)) {
            end->status = (uint32_t)arg & (FB_O_NONBLOCK | FB_O_APPEND);
            result = 0;
        } else {
            pipe_unsupported = true;
        }
    } else if (s->used) {
        switch (cmd) {
        case 1: result = s->cloexec; break;
        case 2: s->cloexec = (arg & 1) != 0; result = 0; break;
        case 3: case 4: result = fd_status(s, cmd, arg); break;
        default: unsupported = cmd >= 5 && cmd <= 19; result = -RL_ORBIS_EINVAL; break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (pipe_unsupported)
        rl_orbis_stop("orbis-fcntl", "fcntl: pipe command %d is not modeled for these arguments", cmd);
    if (unsupported)
        rl_orbis_stop("orbis-fcntl", "unsupported FreeBSD fcntl command %d", cmd);
    return result;
}

uint64_t h_close(rl_orbis_call *k)
{
    int e = rl_orbis_fd_close((int)k->a[0]);
    return e ? rl_orbis_fail(e) : 0;
}

static int64_t write_all(int h, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    size_t done = 0;
    while (done < n) {
        int64_t w = write(h, p + done, n - done);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return done ? (int64_t)done : -(int64_t)rl_orbis_errno_from_host(errno);
        }
        done += (size_t)w;
    }
    return (int64_t)done;
}

static int64_t write_guest_bytes(int h, uint64_t addr, uint64_t n)
{
    uint8_t chunk[8192];
    uint64_t done = 0;
    while (done < n) {
        size_t part = n - done < sizeof chunk ? (size_t)(n - done) : sizeof chunk;
        if (!rl_orbis_read(addr + done, chunk, part))
            return done ? (int64_t)done : -RL_ORBIS_EFAULT;
        int64_t w = write_all(h, chunk, part);
        if (w < 0)
            return done ? (int64_t)done : w;
        done += (uint64_t)w;
        if ((size_t)w < part)
            break;
    }
    return (int64_t)done;
}

static int64_t guest_write(int fd, uint64_t addr, uint64_t n, const char *api)
{
    int h = host_fd(fd, api);
    return h < 0 ? -RL_ORBIS_EBADF : write_guest_bytes(h, addr, n);
}

uint64_t h_sceKernelWrite(rl_orbis_call *k)
{
    int32_t fd = (int32_t)k->a[0];
    uint64_t addr = k->a[1], n = k->a[2];
    if (n > INT_MAX)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    int h = fd_dup(fd, true, "sceKernelWrite");
    if (h < 0)
        return rl_orbis_sce_error(rl_orbis_errno_from_host(errno));
    int64_t result = n && !rl_orbis_guest_accessible(addr, (size_t)n, RL_VM_R) ? -RL_ORBIS_EFAULT :
                     write_guest_bytes(h, addr, n);
    close(h);
    return result < 0 ? rl_orbis_sce_error((int)-result) : (uint64_t)result;
}

uint64_t h__write(rl_orbis_call *k)
{
    if ((int64_t)k->a[2] < 0)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    int64_t r = guest_write((int)k->a[0], k->a[1], k->a[2], "_write");
    return r < 0 ? rl_orbis_fail((int)-r) : (uint64_t)r;
}

uint64_t h__writev(rl_orbis_call *k)
{
    int32_t cnt = (int32_t)k->a[2];
    if (cnt <= 0 || cnt > IOV_MAX_GUEST)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    int64_t total = 0;
    for (int32_t i = 0; i < cnt; i++) {
        uint64_t iov[2];
        if (!rl_orbis_read(k->a[1] + 16 * i, iov, sizeof iov))
            return total ? (uint64_t)total : rl_orbis_fail(RL_ORBIS_EFAULT);
        if ((int64_t)iov[1] < 0)
            return rl_orbis_fail(RL_ORBIS_EINVAL);
        int64_t r = guest_write((int)k->a[0], iov[0], iov[1], "_writev");
        if (r < 0)
            return total ? (uint64_t)total : rl_orbis_fail((int)-r);
        total += r;
        if ((uint64_t)r < iov[1])
            break;
    }
    return (uint64_t)total;
}

static int64_t host_seek(int fd, int64_t offset, int whence)
{
#ifdef _WIN32
    return _lseeki64(fd, offset, whence);
#else
    return lseek(fd, (off_t)offset, whence);
#endif
}

#ifdef _WIN32
static int windows_positioned_errno(DWORD error)
{
    switch (error) {
    case ERROR_INVALID_HANDLE: return EBADF;
    case ERROR_ACCESS_DENIED: return EACCES;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return EBUSY;
    case ERROR_INVALID_PARAMETER: case ERROR_NEGATIVE_SEEK: return EINVAL;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return ENOMEM;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return ENOSPC;
    case ERROR_FILE_TOO_LARGE: return EFBIG;
    case ERROR_WRITE_PROTECT: return EROFS;
    default: return EIO;
    }
}

static int64_t windows_positioned_transfer(int fd, uint8_t *buf, DWORD n, uint64_t offset, bool output)
{
    HANDLE original = (HANDLE)_get_osfhandle(fd);
    if (original == INVALID_HANDLE_VALUE || original == (HANDLE)(intptr_t)-2) {
        errno = EBADF;
        return -1;
    }
    if (GetFileType(original) != FILE_TYPE_DISK) {
        errno = ESPIPE;
        return -1;
    }
    FARPROC proc = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject");
    NTSTATUS (NTAPI *query)(HANDLE, OBJECT_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    memcpy(&query, &proc, sizeof query);
    PUBLIC_OBJECT_BASIC_INFORMATION info;
    const DWORD access = output ? FILE_WRITE_DATA : FILE_READ_DATA;
    if (!query || query(original, ObjectBasicInformation, &info, sizeof info, NULL) < 0) {
        errno = EIO;
        return -1;
    }
    if (!(info.GrantedAccess & access)) {
        errno = EBADF;
        return -1;
    }
    HANDLE independent = ReOpenFile(original, access | SYNCHRONIZE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (independent == INVALID_HANDLE_VALUE) {
        errno = windows_positioned_errno(GetLastError());
        return -1;
    }
    OVERLAPPED at = { .Offset = (DWORD)offset, .OffsetHigh = (DWORD)(offset >> 32) };
    DWORD done = 0;
    BOOL ok = output ? WriteFile(independent, buf, n, &done, &at) : ReadFile(independent, buf, n, &done, &at);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(independent);
    if (ok || (!output && error == ERROR_HANDLE_EOF))
        return done;
    errno = windows_positioned_errno(error);
    return -1;
}
#endif

static int64_t transfer_bytes(int fd, uint8_t *buf, size_t n, int64_t offset, bool output, bool positional)
{
#ifdef _WIN32
    if (n > INT_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (positional)
        return windows_positioned_transfer(fd, buf, (DWORD)n, (uint64_t)offset, output);
    return output ? write(fd, buf, (unsigned)n) : read(fd, buf, (unsigned)n);
#else
    if (positional)
        return output ? pwrite(fd, buf, n, (off_t)offset) : pread(fd, buf, n, (off_t)offset);
    return output ? write(fd, buf, n) : read(fd, buf, n);
#endif
}

static int64_t transfer_guest(rl_orbis_call *k, bool output, bool vector, bool positional, bool sce_output)
{
    int64_t pipe_result;
    if (pipe_transfer(k, output, vector, positional, &pipe_result))
        return pipe_result;
    const int32_t count = vector ? (int32_t)k->a[2] : 1;
    if (count < 0 || count > IOV_MAX_GUEST || (!vector && k->a[2] > INT64_MAX))
        return -RL_ORBIS_EINVAL;
    int64_t offset = (int64_t)k->a[3];
    const int32_t fd = (int32_t)k->a[0];
    const char *api = vector ? (output ? "writev" : "readv") : sce_output ? "sceKernelPwrite" : output ? "write" : "read";
    int h = fd_dup(fd, sce_output, api);
    if (h < 0)
        return -rl_orbis_errno_from_host(errno);
    uint64_t iov[IOV_MAX_GUEST][2] = { { k->a[1], k->a[2] } };
    size_t total = 0;
    int64_t result = 0;
    uint8_t *buf = NULL;
    if (sce_output && positional && (fd == 1 || fd == 2)) {
        result = -RL_ORBIS_ESPIPE;
        goto out;
    }
    if (positional && offset < 0) {
        result = -RL_ORBIS_EINVAL;
        goto out;
    }
    size_t wire = (size_t)count * sizeof iov[0];
    if (vector && count && (!rl_orbis_guest_accessible(k->a[1], wire, RL_VM_R) || !rl_orbis_read(k->a[1], iov, wire))) {
        result = -RL_ORBIS_EFAULT;
        goto out;
    }
    for (int i = 0; i < count; i++) {
        if (iov[i][1] > INT64_MAX - total || iov[i][1] > SIZE_MAX - total) {
            result = -RL_ORBIS_EINVAL;
            goto out;
        }
        total += (size_t)iov[i][1];
    }
    for (int i = 0; i < count; i++) {
        if (iov[i][1] && !rl_orbis_guest_accessible(iov[i][0], (size_t)iov[i][1], output ? RL_VM_R : RL_VM_W)) {
            result = -RL_ORBIS_EFAULT;
            goto out;
        }
    }
    uint8_t empty = 0;
    uint8_t *data = &empty;
    if (total) {
        buf = malloc(total);
        if (!buf) {
            result = -RL_ORBIS_ENOMEM;
            goto out;
        }
        data = buf;
    }
    size_t cursor = 0;
    if (output) {
        for (int i = 0; i < count; i++) {
            size_t part = (size_t)iov[i][1];
            if (part && !rl_orbis_read(iov[i][0], data + cursor, part)) {
                result = -RL_ORBIS_EFAULT;
                goto out;
            }
            cursor += part;
        }
    }
    if (!output && total)
        rl_orbis_wait_begin("file-read", (uint32_t)fd);
    result = transfer_bytes(h, data, total, offset, output, positional);
    if (!output && total)
        rl_orbis_wait_end();
    if (result < 0) {
        result = -rl_orbis_errno_from_host(errno);
        goto out;
    }
    if (!output) {
        size_t remain = (size_t)result;
        for (int i = 0; i < count && remain; i++) {
            size_t part = iov[i][1] < remain ? (size_t)iov[i][1] : remain;
            if (part && (!rl_orbis_guest_accessible(iov[i][0], part, RL_VM_W) ||
                         !rl_orbis_write(iov[i][0], data + cursor, part))) {
                result = cursor ? (int64_t)cursor : -RL_ORBIS_EFAULT;
                break;
            }
            cursor += part;
            remain -= part;
        }
    }
out:
    free(buf);
    close(h);
    return result;
}

int64_t rl_orbis_sys_transfer(rl_orbis_call *k, bool output, bool vector, bool positional)
{
    return transfer_guest(k, output, vector, positional, false);
}

static uint64_t sce_vector(rl_orbis_call *k, const char *name, bool output, bool positional)
{
    static atomic_bool warned[2][2];
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified vector result width");
    if (!atomic_exchange(&warned[output][positional], true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred signed 64-bit SCE vector results", name);
    int64_t result = transfer_guest(k, output, true, positional, output);
    return result < 0 ? (uint64_t)(int64_t)(int32_t)rl_orbis_sce_error((int)-result) : (uint64_t)result;
}

uint64_t h_sceKernelReadv(rl_orbis_call *k) { return sce_vector(k, "sceKernelReadv", false, false); }
uint64_t h_sceKernelPreadv(rl_orbis_call *k) { return sce_vector(k, "sceKernelPreadv", false, true); }
uint64_t h_sceKernelWritev(rl_orbis_call *k) { return sce_vector(k, "sceKernelWritev", true, false); }
uint64_t h_sceKernelPwritev(rl_orbis_call *k) { return sce_vector(k, "sceKernelPwritev", true, true); }

uint64_t h_sceKernelPwrite(rl_orbis_call *k)
{
    if (k->a[2] > INT_MAX)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    int64_t result = transfer_guest(k, true, false, true, true);
    return result < 0 ? rl_orbis_sce_error((int)-result) : (uint64_t)result;
}

static void aio_store_params(rl_orbis_call *k, const char *name, const uint32_t *words, size_t size)
{
    if (!rl_orbis_guest_accessible(k->a[0], size, RL_VM_W) || !rl_orbis_write(k->a[0], words, size))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "inaccessible AIO settings");
}

uint64_t h_sceKernelAioInitializeParam(rl_orbis_call *k)
{
    static const uint32_t defaults[3][5] = {
        { 32, 32, 1, 0x100000, 0x100000 },
        { 32, 32, 1, 0x100000, 0x100000 },
        { 32, 32, 0, 0, 0 },
    };
    aio_store_params(k, "sceKernelAioInitializeParam", defaults[0], sizeof defaults);
    return 0;
}

uint64_t h_sceKernelAioSetParam(rl_orbis_call *k)
{
    uint32_t entry[5];
    for (size_t i = 0; i < 5; i++)
        entry[i] = (uint32_t)k->a[i + 1];
    if (entry[0] > 128 || entry[1] > 128 || entry[2] > 1)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (!entry[2])
        entry[3] = entry[4] = 0;
    else if (!entry[3] || !entry[4] || entry[3] > 0x1000000 || entry[4] > 0x1000000)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    aio_store_params(k, "sceKernelAioSetParam", entry, sizeof entry);
    return 0;
}

int64_t rl_orbis_sys_ftruncate(rl_orbis_call *k)
{
    int64_t length = (int64_t)k->a[1];
    if (length < 0)
        return -RL_ORBIS_EINVAL;
    int h = rl_orbis_fd_dup((int32_t)k->a[0], "ftruncate");
    if (h < 0)
        return -rl_orbis_errno_from_host(errno);
#ifdef _WIN32
    int error = _chsize_s(h, length);
    if (error == EACCES || error == EBADF)
        error = EINVAL;
#else
    int error = 0;
    int flags = fcntl(h, F_GETFL);
    if (flags < 0)
        error = errno;
    else if ((flags & O_ACCMODE) == O_RDONLY)
        error = EINVAL;
    else if (ftruncate(h, (off_t)length) < 0)
        error = errno;
#endif
    close(h);
    return -rl_orbis_errno_from_host(error);
}

#ifdef _WIN32
static int64_t win_sparse_seek(int fd, int64_t offset, bool hole)
{
    const HANDLE file = (HANDLE)_get_osfhandle(fd);
    if (file == INVALID_HANDLE_VALUE)
        return -RL_ORBIS_EBADF;
    if (GetFileType(file) != FILE_TYPE_DISK)
        return -RL_ORBIS_ESPIPE;
    if (offset < 0)
        return -RL_ORBIS_EINVAL;
    BY_HANDLE_FILE_INFORMATION info;
    LARGE_INTEGER size;
    if (!GetFileInformationByHandle(file, &info) || !GetFileSizeEx(file, &size))
        return -RL_ORBIS_EIO;
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return -RL_ORBIS_ENOTSUP;
    const int64_t eof = size.QuadPart;
    if (offset >= eof)
        return -RL_ORBIS_ENXIO;
    int64_t target = hole ? eof : offset;
    if (info.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE) {
        int64_t at = offset;
        while (at < eof) {
            FILE_ALLOCATED_RANGE_BUFFER in = { .FileOffset.QuadPart = at, .Length.QuadPart = eof - at }, out;
            DWORD returned = 0;
            if (!DeviceIoControl(file, FSCTL_QUERY_ALLOCATED_RANGES, &in, sizeof in, &out, sizeof out, &returned, NULL)) {
                const DWORD error = GetLastError();
                if (error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED)
                    break;
                if (error != ERROR_MORE_DATA || returned != sizeof out)
                    return error == ERROR_ACCESS_DENIED ? -RL_ORBIS_EACCES : -RL_ORBIS_EIO;
            }
            if (!returned) {
                if (!hole)
                    return -RL_ORBIS_ENXIO;
                target = at;
                break;
            }
            if (returned != sizeof out)
                return -RL_ORBIS_EIO;
            const int64_t start = out.FileOffset.QuadPart, len = out.Length.QuadPart;
            if (start < 0 || len <= 0 || len > INT64_MAX - start || start + len <= at)
                return -RL_ORBIS_EIO;
            if (!hole) {
                target = start > at ? start : at;
                if (target >= eof)
                    return -RL_ORBIS_ENXIO;
                break;
            }
            if (start > at) {
                target = at;
                break;
            }
            at = start + len;
        }
    }
    const int64_t result = host_seek(fd, target, SEEK_SET);
    return result < 0 ? -rl_orbis_errno_from_host(errno) : result;
}
#endif

int64_t rl_orbis_sys_lseek(rl_orbis_call *k)
{
    int h = rl_orbis_fd_dup((int32_t)k->a[0], "lseek");
    if (h < 0)
        return -rl_orbis_errno_from_host(errno);
    const unsigned whence = (uint32_t)k->a[2];
    static const int origins[] = {
        SEEK_SET, SEEK_CUR, SEEK_END,
#if !defined(_WIN32) && defined(SEEK_DATA) && defined(SEEK_HOLE)
        SEEK_DATA, SEEK_HOLE,
#else
        -1, -1,
#endif
    };
    int64_t result = -RL_ORBIS_EINVAL;
#ifdef _WIN32
    if (whence == 3 || whence == 4) {
        result = win_sparse_seek(h, (int64_t)k->a[1], whence == 4);
        close(h);
        return result;
    }
#endif
    if (whence < sizeof origins / sizeof origins[0]) {
        if (origins[whence] < 0) {
            result = -RL_ORBIS_ENOTSUP;
        } else {
            result = host_seek(h, (int64_t)k->a[1], origins[whence]);
            if (result < 0)
                result = -rl_orbis_errno_from_host(errno);
        }
    }
    close(h);
    return result;
}

uint64_t h_lseek(rl_orbis_call *k)
{
    int h = host_fd((int)k->a[0], "lseek");
    int whence = (int)k->a[2];
    if (h < 0)
        return rl_orbis_fail(RL_ORBIS_EBADF);
    if (whence < 0 || whence > 2)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    int64_t r = lseek(h, (off_t)(int64_t)k->a[1], whence);
    return r < 0 ? rl_orbis_fail_host(errno) : (uint64_t)r;
}

int64_t rl_orbis_fd_pread(int fd, void *buf, size_t n, uint64_t off)
{
    int h = host_fd(fd, "mmap");
    if (h < 0)
        return -RL_ORBIS_EBADF;
    pthread_mutex_lock(&g_lock);
    off_t cur = lseek(h, 0, SEEK_CUR);
    int64_t done = 0;
    int e = 0;
    if (cur < 0 || lseek(h, (off_t)off, SEEK_SET) < 0) {
        e = errno;
    } else {
        while ((size_t)done < n) {
            rl_orbis_wait_begin("file-read", (uint32_t)fd);
            int64_t r = read(h, (uint8_t *)buf + done, n - (size_t)done);
            rl_orbis_wait_end();
            if (r < 0) {
                e = errno;
                break;
            }
            if (r == 0)
                break;
            done += r;
        }
        (void)lseek(h, cur, SEEK_SET);
    }
    pthread_mutex_unlock(&g_lock);
    return e && done == 0 ? -(int64_t)rl_orbis_errno_from_host(e) : done;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

uint64_t h_fstat(rl_orbis_call *k)
{
    int h = host_fd((int)k->a[0], "fstat");
    if (h < 0)
        return rl_orbis_fail(RL_ORBIS_EBADF);
    struct stat st;
    if (fstat(h, &st) != 0)
        return rl_orbis_fail_host(errno);
    uint8_t b[120] = { 0 };
    uint16_t mode = (uint16_t)(st.st_mode & 07777);
    if (S_ISREG(st.st_mode))
        mode |= 0100000;
    else if (S_ISDIR(st.st_mode))
        mode |= 040000;
    else if (S_ISCHR(st.st_mode))
        mode |= 020000;
    else
        mode |= 010000;
    put32(b + 0, (uint32_t)st.st_dev);
    put32(b + 4, (uint32_t)st.st_ino);
    memcpy(b + 8, &mode, 2);
    uint16_t nlink = (uint16_t)st.st_nlink;
    memcpy(b + 10, &nlink, 2);
    put32(b + 12, (uint32_t)st.st_uid);
    put32(b + 16, (uint32_t)st.st_gid);
    put32(b + 20, (uint32_t)st.st_rdev);
    put64(b + 24, (uint64_t)st.st_atime);
    put64(b + 40, (uint64_t)st.st_mtime);
    put64(b + 56, (uint64_t)st.st_ctime);
    put64(b + 72, (uint64_t)st.st_size);
#ifndef _WIN32
    put64(b + 80, (uint64_t)st.st_blocks);
    put32(b + 88, (uint32_t)st.st_blksize);
#endif
    put64(b + 104, (uint64_t)st.st_ctime);
    if (!rl_orbis_write(k->a[1], b, sizeof b))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    return 0;
}

uint64_t h__ioctl(rl_orbis_call *k)
{
    if (host_fd((int)k->a[0], "ioctl") < 0)
        return rl_orbis_fail(RL_ORBIS_EBADF);
    return rl_orbis_fail(RL_ORBIS_ENOTTY);
}

uint64_t h_poll(rl_orbis_call *k)
{
    const int64_t result = rl_orbis_sys_poll(k, false);
    return result < 0 ? rl_orbis_fail((int)-result) : (uint64_t)result;
}
