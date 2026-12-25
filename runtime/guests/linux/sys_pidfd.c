/**
 * @file sys_pidfd.c
 * @brief pidfd_open(2) and pidfd_getfd(2) for every architecture, and the
 * pidfd lookups the other system call files use (lx_pidfd_pid,
 * lx_pidfd_is_thread). A pidfd is a host descriptor that becomes readable
 * when its process ends: the host's own pidfd on Linux and Android, a
 * kqueue watching the process's exit on Apple hosts, and on other hosts or
 * for the guest's own threads a pipe that never becomes readable. Which
 * process or thread it refers to is kept by host descriptor, and follows
 * dup, dup3 and F_DUPFD. The first pidfd made sets sys_proc.h's
 * lx_pidfd_lookup, which pidfd_send_signal reads.
 */
#include "sys_fs.h"
#include "arch.h"
#include "hostfs2.h"
#include "linux_priv.h"
#include "sys_proc.h"

enum {
    PIDFD_MAX = 256,
    PIDFD_THREAD_ = 0200,
    PIDFD_NONBLOCK_ = 04000,
};

/** @brief One host descriptor of a pidfd: the pid or tid it refers to and whether it was opened for a thread. */
typedef struct pidfd_ent {
    int host;
    int32_t pid;
    bool thread;
} pidfd_ent;

static pidfd_ent ents[PIDFD_MAX];
static int ent_count;
static lx_mutex pidfd_lock = LX_MUTEX_INIT;

/** @brief The entry of host descriptor h, or NULL. Under pidfd_lock. */
static pidfd_ent *find(int h)
{
    for (int i = 0; i < ent_count; i++)
        if (ents[i].host == h)
            return &ents[i];
    return NULL;
}

/** @brief Records host descriptor h as a pidfd of pid: 0, or -ENFILE when the table is full. */
static int64_t note(int h, int32_t pid, bool thread)
{
    int64_t rc = 0;
    lx_mutex_lock(&pidfd_lock);
    pidfd_ent *e = find(h);
    if (!e && ent_count < PIDFD_MAX)
        e = &ents[ent_count++];
    if (e)
        *e = (pidfd_ent){ .host = h, .pid = pid, .thread = thread };
    else
        rc = -L_ENFILE;
    lx_mutex_unlock(&pidfd_lock);
    return rc;
}

void lx_pidfd_dup(int from, int to)
{
    lx_mutex_lock(&pidfd_lock);
    pidfd_ent *e = find(from);
    pidfd_ent copy = e ? *e : (pidfd_ent){ .host = -1 };
    lx_mutex_unlock(&pidfd_lock);
    if (copy.host >= 0)
        note(to, copy.pid, copy.thread);
}

void lx_pidfd_drop(int h)
{
    lx_mutex_lock(&pidfd_lock);
    pidfd_ent *e = find(h);
    if (e)
        *e = ents[--ent_count];
    lx_mutex_unlock(&pidfd_lock);
}

/** @brief The entry of guest descriptor guest_fd when it is a pidfd, copied to *out: true, or false when it is not open or not a pidfd. */
static bool lookup(int guest_fd, pidfd_ent *out)
{
    lx_fd *f = lx_io_fd(guest_fd);
    if (!f || f->host < 0 || f->records != LX_RECORDS_PIDFD)
        return false;
    lx_mutex_lock(&pidfd_lock);
    pidfd_ent *e = find(f->host);
    if (e)
        *out = *e;
    lx_mutex_unlock(&pidfd_lock);
    return e != NULL;
}

int32_t lx_pidfd_pid(int guest_fd)
{
    pidfd_ent e;
    return lookup(guest_fd, &e) ? e.pid : -L_EBADF;
}

bool lx_pidfd_is_thread(int guest_fd)
{
    pidfd_ent e;
    return lookup(guest_fd, &e) && e.thread;
}

/** @brief The hook sys_sig.c's pidfd_send_signal reads (lx_pidfd_lookup): lx_pidfd_pid and lx_pidfd_is_thread in one call. */
static int32_t pidfd_lookup_hook(int fd, uint32_t *flags)
{
    pidfd_ent e;
    if (!lookup(fd, &e))
        return -L_EBADF;
    *flags = e.thread ? LX_PIDFD_THREAD : 0;
    return e.pid;
}

/** @brief Whether tid is one of the guest's own threads other than the main one, which has the process's id. */
static bool own_thread(int32_t tid)
{
    bool hit = false;
    lx_mutex_lock(&lx_big);
    for (lx_thread *t = lx.threads; t && !hit; t = t->next)
        hit = t->tid == tid && !t->main;
    lx_mutex_unlock(&lx_big);
    return hit;
}

/** @brief pidfd_open(2): flags, then the pid, checked as the kernel checks them; a thread that is not the process's main one needs PIDFD_THREAD (ENOENT without it, as the kernel answers for a thread that leads no group). */
static int64_t sys_pidfd_open(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t pid = (int32_t)a[0];
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~(uint32_t)(PIDFD_NONBLOCK_ | PIDFD_THREAD_))
        return -L_EINVAL;
    if (pid <= 0)
        return -L_EINVAL;
    bool thread = (flags & PIDFD_THREAD_) != 0;
    int64_t h;
    if (pid != lx.pid && own_thread(pid)) {
        if (!thread)
            return -L_ENOENT;
        h = hio_pidfd_open(-1);
    } else {
        h = hio_pidfd_open(pid);
    }
    if (h < 0)
        return h;
    if (flags & PIDFD_NONBLOCK_)
        hio_set_nonblock((int)h, true);
    lx_pidfd_lookup = pidfd_lookup_hook;
    int64_t rc = note((int)h, pid, thread);
    if (rc < 0) {
        hio_close((int)h);
        return rc;
    }
    int64_t g = lx_fd_install((int)h, true);
    if (g < 0) {
        lx_pidfd_drop((int)h);
        return g;
    }
    lx_mutex_lock(&lx_big);
    lx.fds[g].records = LX_RECORDS_PIDFD;
    lx_mutex_unlock(&lx_big);
    return g;
}

/**
 * @brief pidfd_getfd(2): flags, then the pidfd, then the process: one that
 * has ended is ESRCH. A descriptor of the calling process is duplicated
 * with close-on-exec set, as the kernel installs it. Another process's
 * descriptor numbers are its own runtime's, which this one cannot reach,
 * so that is refused with EPERM, as the kernel refuses it when ptrace
 * access is not allowed.
 */
static int64_t sys_pidfd_getfd(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[2])
        return -L_EINVAL;
    pidfd_ent e;
    if (!lookup((int)a[0], &e))
        return -L_EBADF;
    int64_t h = hio_poll(lx_host_fd((int)a[0]), L_POLLIN, 0);
    if (h > 0 && !e.thread)
        return -L_ESRCH;
    if (e.pid != lx.pid && !own_thread(e.pid))
        return -L_EPERM;
    return lx_dup_cloexec((int)a[1]);
}

lx_sys_fn *lx_sys_pidfd_call(uint32_t nr)
{
    switch (nr) {
    case NR_pidfd_open: return sys_pidfd_open;
    case NR_pidfd_getfd: return sys_pidfd_getfd;
    default: return NULL;
    }
}
