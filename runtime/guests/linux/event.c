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

#include <stdio.h>
#include <stdlib.h>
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

typedef struct lx_timerfd {
    struct lx_timerfd *next;
    unsigned refs;
    int writer;
    bool wall_clock, realtime, cancel_on_set, canceled;
    uint64_t offset;
    int64_t due, interval;
    uint64_t count;
} lx_timerfd;

static lx_mutex timer_lock = LX_MUTEX_INIT;
static lx_timerfd *timers;

static int64_t timer_ns(int64_t sec, int64_t nsec)
{
    return sec > (INT64_MAX - nsec) / 1000000000 ? INT64_MAX : sec * 1000000000 + nsec;
}

static int64_t timer_now(lx_timerfd *t)
{
    if (!t->realtime)
        return (int64_t)rl_clock_ns();
    if (!t->cancel_on_set)
        return hio_realtime_ns();
    uint64_t start = rl_clock_ns();
    int64_t wall = hio_realtime_ns();
    uint64_t end = rl_clock_ns();
    if (end - start <= 1000000) {
        uint64_t offset = (uint64_t)wall - (start + (end - start) / 2);
        if (t->offset && offset - t->offset > 5000000 && t->offset - offset > 5000000) {
            uint8_t marker = 1;
            if (!t->count && hio_write(t->writer, &marker, 1) != 1)
                return wall;
            t->count = 1;
            t->canceled = true;
        }
        t->offset = offset;
    }
    return wall;
}

static void expire(lx_timerfd *t, int64_t now)
{
    if (!t->due || now < t->due)
        return;
    uint8_t one = 1;
    if (!t->count && hio_write(t->writer, &one, 1) != 1)
        return;
    int64_t late = now - t->due;
    t->count++;
    if (!t->interval) {
        t->due = 0;
        return;
    }
    t->count += (uint64_t)(late / t->interval);
    int64_t left = t->interval - late % t->interval;
    t->due = left > INT64_MAX - now ? INT64_MAX : now + left;
}

int64_t lx_timerfd_run(int64_t left)
{
    lx_mutex_lock(&timer_lock);
    for (lx_timerfd *t = timers; t; t = t->next) {
        if ((!t->due && !t->cancel_on_set) || t->count)
            continue;
        int64_t now = timer_now(t);
        expire(t, now);
        if (t->count)
            continue;
        int64_t limit = t->cancel_on_set ? 100000000 : 1000000000;
        int64_t wait = !t->due ? limit : t->due > now ? t->due - now : 1000000;
        if (wait > limit)
            wait = limit;
        if (left < 0 || wait < left)
            left = wait;
    }
    lx_mutex_unlock(&timer_lock);
    return left;
}

lx_timerfd *lx_timerfd_ref(lx_timerfd *t)
{
    if (t)
        t->refs++;
    return t;
}

void lx_timerfd_drop(lx_timerfd *t)
{
    if (!t || --t->refs)
        return;
    lx_mutex_lock(&timer_lock);
    lx_timerfd **link = &timers;
    while (*link != t)
        link = &(*link)->next;
    *link = t->next;
    lx_mutex_unlock(&timer_lock);
    hio_close(t->writer);
    free(t);
}

static int64_t timer_pipe(int clock, uint32_t flags, int restore)
{
    if (clock == 8 || clock == 9)
        return -L_EPERM;
    if (clock != L_CLOCK_REALTIME && clock != L_CLOCK_MONOTONIC && clock != L_CLOCK_BOOTTIME)
        return -L_EINVAL;
    int p[2];
    int64_t rc = hio_pipe(p);
    if (rc < 0)
        return rc;
    rc = hio_set_nonblock(p[1], true);
    if (rc >= 0 && (flags & TFD_NONBLOCK))
        rc = hio_set_nonblock(p[0], true);
    lx_timerfd *t = rc < 0 ? NULL : calloc(1, sizeof *t);
    if (!t) {
        hio_close(p[0]);
        hio_close(p[1]);
        return rc < 0 ? rc : -L_ENOMEM;
    }
    int64_t fd = restore;
    if (restore < 0) {
        fd = lx_fd_install_records_locked(p[0], (flags & TFD_CLOEXEC) != 0, LX_RECORDS_U64);
    } else {
        hio_close(lx.fds[restore].host);
        lx.fds[restore].host = p[0];
        lx.fds[restore].records = LX_RECORDS_U64;
    }
    if (fd < 0) {
        hio_close(p[1]);
        free(t);
        return fd;
    }
    t->refs = 1;
    t->writer = p[1];
    t->wall_clock = clock == L_CLOCK_REALTIME;
    lx.fds[fd].timer = t;
    lx_mutex_lock(&timer_lock);
    t->next = timers;
    timers = t;
    lx_mutex_unlock(&timer_lock);
    return fd;
}

int lx_timerfd_save(char *state, size_t cap)
{
    size_t at = 0;
    lx_mutex_lock(&timer_lock);
    for (int i = 0; i < LX_MAX_FDS && at < cap; i++) {
        lx_timerfd *t = lx.fds[i].timer;
        if (!t || lx.fds[i].cloexec)
            continue;
        int first = 0;
        while (first < i && (lx.fds[first].timer != t || lx.fds[first].cloexec))
            first++;
        at += (size_t)snprintf(state + at, cap - at, "%s%x:%x", at ? "," : ";tfd=", (unsigned)i, (unsigned)first);
        if (i == first && at < cap)
            at += (size_t)snprintf(state + at, cap - at, ":%x:%llx:%llx:%llx:%llx",
                                   (unsigned)t->wall_clock + 2u * t->realtime + 4u * t->cancel_on_set + 8u * t->canceled,
                                   (unsigned long long)t->due, (unsigned long long)t->interval,
                                   (unsigned long long)t->count, (unsigned long long)t->offset);
    }
    lx_mutex_unlock(&timer_lock);
    return at < cap ? (int)at : -L_E2BIG;
}

static bool timer_field(const char **s, uint64_t *value)
{
    const char *p = *s;
    uint64_t v = 0;
    while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')) {
        if (p - *s >= 16)
            return false;
        v = v * 16 + (unsigned)(*p >= 'a' ? *p - 'a' + 10 : *p - '0');
        p++;
    }
    if (p == *s)
        return false;
    *s = p;
    *value = v;
    return true;
}

bool lx_timerfd_restore(const char *p)
{
    if (!p)
        return true;
    p += 5;
    for (;;) {
        uint64_t fd, first;
        if (!timer_field(&p, &fd) || fd >= LX_MAX_FDS || *p++ != ':' || !timer_field(&p, &first) || first > fd)
            return false;
        lx_fd *file = &lx.fds[fd];
        if (file->host < 0 || file->timer || file->records)
            return false;
        if (first != fd) {
            if (!lx.fds[first].timer)
                return false;
            int64_t h = hio_dup(lx.fds[first].host, 16);
            if (h < 0)
                return false;
            hio_close(file->host);
            file->host = (int)h;
            file->timer = lx_timerfd_ref(lx.fds[first].timer);
            file->records = LX_RECORDS_U64;
        } else {
            uint64_t mode, due, interval, count, offset;
            if (*p++ != ':' || !timer_field(&p, &mode) ||
                (mode != 0 && mode != 1 && mode != 3 && mode != 7 && mode != 15) ||
                *p++ != ':' || !timer_field(&p, &due) || due > INT64_MAX ||
                *p++ != ':' || !timer_field(&p, &interval) || interval > INT64_MAX ||
                *p++ != ':' || !timer_field(&p, &count) || (mode == 15 && !count) ||
                *p++ != ':' || !timer_field(&p, &offset))
                return false;
            int64_t flags = hio_get_status_flags(file->host);
            if (flags < 0 || timer_pipe(mode ? L_CLOCK_REALTIME : L_CLOCK_MONOTONIC,
                                        flags & L_O_NONBLOCK ? TFD_NONBLOCK : 0, (int)fd) < 0)
                return false;
            lx_timerfd *t = file->timer;
            t->realtime = (mode & 2) != 0;
            t->cancel_on_set = (mode & 4) != 0;
            t->canceled = (mode & 8) != 0;
            t->offset = offset;
            t->due = (int64_t)due;
            t->interval = (int64_t)interval;
            t->count = count;
            uint8_t marker = 1;
            if (count && hio_write(t->writer, &marker, 1) != 1)
                return false;
            expire(t, timer_now(t));
        }
        if (*p != ',')
            break;
        p++;
    }
    return !strncmp(p, ";mnt=", 5);
}

static int64_t timer_change(const lx_fd *file, uint32_t flags, const int64_t *nv, int64_t old[4])
{
    lx_timerfd *t = file->timer;
    if (nv && (nv[0] < 0 || nv[2] < 0))
        return -L_EINVAL;
    lx_mutex_lock(&timer_lock);
    int64_t now = timer_now(t);
    expire(t, now);
    int64_t left = t->due > now ? t->due - now : 0;
    old[0] = t->interval / 1000000000;
    old[1] = t->interval % 1000000000;
    old[2] = left / 1000000000;
    old[3] = left % 1000000000;
    bool canceled = false;
    if (nv) {
        uint8_t marker;
        if (t->count && hio_read(file->host, &marker, 1) != 1) {
            lx_mutex_unlock(&timer_lock);
            return -L_EIO;
        }
        t->count = 0;
        t->realtime = t->wall_clock && (flags & TFD_TIMER_ABSTIME);
        t->cancel_on_set = t->realtime && (flags & TFD_TIMER_CANCEL_ON_SET);
        canceled = t->canceled && t->cancel_on_set && (nv[2] || nv[3]);
        t->canceled = false;
        t->offset = 0;
        now = timer_now(t);
        t->interval = timer_ns(nv[0], nv[1]);
        t->due = timer_ns(nv[2], nv[3]);
        if (t->due && !(flags & TFD_TIMER_ABSTIME))
            t->due = t->due > INT64_MAX - now ? INT64_MAX : now + t->due;
        expire(t, now);
    }
    lx_mutex_unlock(&timer_lock);
    if (nv)
        lx_helper_kick();
    return canceled ? -L_ECANCELED : 0;
}

int64_t lx_timerfd_read(const lx_fd *file, uint64_t *word)
{
    lx_timerfd *t = file->timer;
    for (;;) {
        lx_mutex_lock(&timer_lock);
        expire(t, timer_now(t));
        if (t->count) {
            uint8_t marker;
            int64_t rc = hio_read(file->host, &marker, 1);
            *word = t->count;
            bool canceled = t->canceled;
            if (rc == 1) {
                t->count = 0;
                t->canceled = false;
            }
            lx_mutex_unlock(&timer_lock);
            lx_helper_kick();
            return rc != 1 ? -L_EIO : canceled ? -L_ECANCELED : 8;
        }
        lx_mutex_unlock(&timer_lock);
        int64_t flags = hio_get_status_flags(file->host);
        if (flags < 0 || (flags & L_O_NONBLOCK))
            return flags < 0 ? flags : -L_EAGAIN;
        int64_t rc = lx_wait(file->host, L_POLLIN, -1);
        if (rc < 0)
            return rc == -L_EINTR ? -L_ERESTARTSYS : rc;
    }
}

static int64_t sys_timerfd_create(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~(uint32_t)(TFD_NONBLOCK | TFD_CLOEXEC))
        return -L_EINVAL;
    int64_t host = hio_timerfd_create((int)a[0], flags);
    if (host == -L_ENOSYS)
        return timer_pipe((int)a[0], flags, -1);
    return lx_fd_install_records_locked(host, (flags & TFD_CLOEXEC) != 0, LX_RECORDS_U64);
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
    const lx_fd *file = lx_io_fd((int)a[0]);
    int64_t r = file->timer ? timer_change(file, (uint32_t)a[1], nv, old) : hio_timerfd_settime(h, (uint32_t)a[1], nv, a[3] ? old : NULL);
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
    const lx_fd *file = lx_io_fd((int)a[0]);
    int64_t r = file->timer ? timer_change(file, 0, NULL, v) : hio_timerfd_gettime(h, v);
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
    const lx_fd *target = lx_io_fd((int)a[2]);
    if (target && target->timer)
        events &= ~(uint32_t)L_POLLOUT;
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
