/**
 * @file event.c
 * @brief eventfd, timerfd, inotify and epoll: a runtime with its own scheduler (Go's
 * netpoller and timers) sleeps in an epoll wait and is woken through an
 * eventfd or a timerfd. Each call forwards to the host layer (hostio.h),
 * which gives the host's own object where it has one.
 */
#include "hostio.h"
#include "hostfs2.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"
#include "sys_fs.h"

#include <string.h>

enum {
    EFD_NONBLOCK = 04000,
    EFD_CLOEXEC = 02000000,
    EFD_SEMAPHORE = 1,
    TFD_NONBLOCK = 04000,
    TFD_CLOEXEC = 02000000,
    TFD_TIMER_ABSTIME = 1,
    TFD_TIMER_CANCEL_ON_SET = 2,
    EPOLL_CLOEXEC = 02000000,
    IN_NONBLOCK = 04000,
    IN_CLOEXEC = 02000000,
    IN_DONT_FOLLOW = 0x02000000,
    EP_MAX_EVENTS = 1024
};

void lx_event_received(lx_fd *file)
{
    if (file->host < 0 || !hio_is_eventfd(file->host))
        return;
    file->records = LX_RECORDS_U64;
    int64_t flags = hio_get_status_flags(file->host);
    file->managed_eventfd = flags >= 0 && (flags & L_O_NONBLOCK) && hio_eventfd_get_nonblock(file->host) >= 0;
    if (!file->managed_eventfd)
        rl_report_unknown(0x4c58454644494eull, "linux", "external eventfd uses host blocking state");
}

static int64_t sys_eventfd2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~(uint32_t)(EFD_NONBLOCK | EFD_CLOEXEC | EFD_SEMAPHORE))
        return -L_EINVAL;
    int64_t host = hio_eventfd((uint32_t)a[0], flags | EFD_NONBLOCK);
    if (host < 0)
        return host;
    int64_t rc = hio_eventfd_set_nonblock((int)host, (flags & EFD_NONBLOCK) != 0);
    if (rc < 0) {
        hio_close((int)host);
        rl_report_unknown(0x4c584546445442ull, "linux", "cannot store eventfd guest flags on host description");
        return rc;
    }
    int64_t fd = lx_fd_install_records_locked(host, (flags & EFD_CLOEXEC) != 0, LX_RECORDS_U64);
    if (fd >= 0)
        lx.fds[fd].managed_eventfd = true;
    return fd;
}

static int64_t sys_timerfd_create(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~(uint32_t)(TFD_NONBLOCK | TFD_CLOEXEC))
        return -L_EINVAL;
    return lx_fd_install_records_locked(hio_timerfd_create((int)a[0], flags), (flags & TFD_CLOEXEC) != 0, LX_RECORDS_U64);
}

static int64_t sys_timerfd_settime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    if ((uint32_t)a[1] & ~(uint32_t)(TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET))
        return -L_EINVAL;
    int64_t nv[4], old[4];
    if (!lx_get_timespec2(a[2], nv))
        return -L_EFAULT;
    if (nv[1] < 0 || nv[1] >= 1000000000 || nv[3] < 0 || nv[3] >= 1000000000)
        return -L_EINVAL;
    int64_t r = hio_timerfd_settime(h, (uint32_t)a[1], nv, a[3] ? old : NULL);
    if (r < 0)
        return r;
    if (a[3] && !(lx_put_timespec(a[3], old[0], old[1]) && lx_put_timespec(a[3] + lx_timespec_bytes(), old[2], old[3])))
        return -L_EFAULT;
    return 0;
}

static int64_t sys_timerfd_gettime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    int64_t v[4];
    int64_t r = hio_timerfd_gettime(h, v);
    if (r < 0)
        return r;
    return lx_put_timespec(a[1], v[0], v[1]) && lx_put_timespec(a[1] + lx_timespec_bytes(), v[2], v[3]) ? 0 : -L_EFAULT;
}

static int64_t sys_epoll_create1(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[0] & ~(uint32_t)EPOLL_CLOEXEC)
        return -L_EINVAL;
    return lx_fd_install_records_locked(hio_epoll_create(), ((uint32_t)a[0] & EPOLL_CLOEXEC) != 0, LX_RECORDS_BYTES);
}

static int64_t sys_epoll_ctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int ep = lx_host_fd((int)a[0]), h = lx_host_fd((int)a[2]);
    if (ep < 0 || h < 0)
        return -L_EBADF;
    uint32_t events = 0;
    uint64_t data = 0;
    if ((int)a[1] != 2 && !lx_get_epoll_event(a[3], &events, &data))
        return -L_EFAULT;
    return hio_epoll_ctl(ep, (int)a[1], h, events, data);
}

static int64_t sys_epoll_pwait(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int64_t ms = (int32_t)a[3];
    (void)c;
    (void)mem;
    return lx_epoll_run(a, ms < 0 ? -1 : ms * 1000000);
}

/** @brief inotify_init1(2): the host's inotify object, whose events read as Linux records on a Linux host. */
static int64_t sys_inotify_init1(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[0];
    if (flags & ~(uint32_t)(IN_NONBLOCK | IN_CLOEXEC))
        return -L_EINVAL;
    return lx_fd_install_records_locked(hio_inotify_init1(flags), (flags & IN_CLOEXEC) != 0, LX_RECORDS_INOTIFY);
}

/** @brief inotify_add_watch(2) on the guest path, mapped as every path call maps it. */
static int64_t sys_inotify_add_watch(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    char path[4096], hp[4096];
    int64_t rc = lx_cstr(a[1], path, sizeof path);
    if (rc < 0)
        return rc;
    rc = lx_host_path_at(path, hp, sizeof hp, ((uint32_t)a[2] & IN_DONT_FOLLOW) == 0);
    return rc < 0 ? rc : hio_inotify_add_watch(h, hp, (uint32_t)a[2]);
}

static int64_t sys_inotify_rm_watch(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    return h < 0 ? -L_EBADF : hio_inotify_rm_watch(h, (int)a[1]);
}

lx_sys_fn *lx_event_call(uint32_t nr)
{
    /* coverage:region linux/syscalls-arm64 */
    switch (nr) {
    case NR_inotify_init1: return sys_inotify_init1;
    case NR_inotify_add_watch: return sys_inotify_add_watch;
    case NR_inotify_rm_watch: return sys_inotify_rm_watch;
    case NR_eventfd2: return sys_eventfd2;
    case NR_epoll_create1: return sys_epoll_create1;
    case NR_epoll_ctl: return sys_epoll_ctl;
    case NR_epoll_pwait: return sys_epoll_pwait;
    case NR_timerfd_create: return sys_timerfd_create;
    case NR_timerfd_settime: return sys_timerfd_settime;
    case NR_timerfd_gettime: return sys_timerfd_gettime;
    default: return NULL;
    }
    /* coverage:end */
}
