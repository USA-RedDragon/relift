#include "orbis_int.h"
#include "hle_handlers.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <time.h>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
typedef struct pollfd host_pollfd;
#else
#include <io.h>
#include <windows.h>
typedef struct { int fd; uint16_t ready; } host_pollfd;
#endif

enum { NS_PER_SECOND = 1000000000, NS_PER_MS = 1000000, BSD_SIGSET_BYTES = 16 };

typedef struct wait_time {
    int64_t sec;
    int64_t nsec;
    uint64_t start;
    rl_orbis_call *signals;
} wait_time;

static int timed_argument(uint64_t ptr, bool timeval, bool pselect, wait_time *t)
{
    int64_t guest[2];
    if (!ptr)
        return 0;
    if (!rl_orbis_read(ptr, guest, sizeof guest))
        return -RL_ORBIS_EFAULT;
    if (pselect)
        guest[1] /= 1000;
    if (guest[0] < 0 || guest[1] < 0 || guest[1] >= (timeval || pselect ? 1000000 : NS_PER_SECOND))
        return -RL_ORBIS_EINVAL;
    t->sec = guest[0];
    t->nsec = guest[1] * (timeval || pselect ? 1000 : 1);
    return 0;
}

static int wait_mask(uint64_t ptr)
{
    uint8_t guest[BSD_SIGSET_BYTES];
    if (!ptr)
        return 0;
    return rl_orbis_read(ptr, guest, sizeof guest) ? -RL_ORBIS_ENOSYS : -RL_ORBIS_EFAULT;
}

static struct timespec remaining(wait_time t)
{
    const uint64_t elapsed = rl_clock_ns() - t.start;
    int64_t sec = t.sec - (int64_t)(elapsed / NS_PER_SECOND);
    int64_t ns = t.nsec - (int64_t)(elapsed % NS_PER_SECOND);
    if (ns < 0) {
        ns += NS_PER_SECOND;
        sec--;
    }
    if (sec < 0)
        return (struct timespec){0};
    if (sec >= INT_MAX / 1000)
        return (struct timespec){ .tv_sec = INT_MAX / 1000 };
    return (struct timespec){ .tv_sec = (time_t)sec, .tv_nsec = (long)ns };
}

#ifdef _WIN32
static int timeout_only(wait_time t)
{
    if (t.sec < 0)
        return -RL_ORBIS_ENOSYS;
    t.start = rl_clock_ns();
    for (;;) {
        const struct timespec left = remaining(t);
        if (left.tv_sec == 0 && left.tv_nsec == 0)
            return 0;
        rl_sleep_ns((uint64_t)left.tv_sec * NS_PER_SECOND + (uint64_t)left.tv_nsec);
    }
}
#endif

static bool wait_expired(wait_time t)
{
    if (t.sec < 0)
        return false;
    const struct timespec left = remaining(t);
    return !left.tv_sec && !left.tv_nsec;
}

enum {
    BSD_IN = 0x001, BSD_PRI = 0x002, BSD_OUT = 0x004, BSD_ERR = 0x008,
    BSD_HUP = 0x010, BSD_NVAL = 0x020, BSD_RDNORM = 0x040, BSD_RDBAND = 0x080,
    BSD_WRBAND = 0x100, BSD_INIGNEOF = 0x2000,
};

typedef struct guest_pollfd {
    int32_t fd;
    uint16_t events, revents;
} guest_pollfd;
_Static_assert(sizeof(guest_pollfd) == 8 && offsetof(guest_pollfd, revents) == 6, "BSD pollfd layout");

static int64_t select_present(int host, void *data, void *arg)
{
    (void)host;
    (void)data;
    (void)arg;
    return 0;
}

#ifdef _WIN32
static int host_wait(host_pollfd *host, uint32_t n, wait_time t)
{
    (void)host;
    return n ? -RL_ORBIS_ENOSYS : timeout_only(t);
}

static int64_t regular_host_fd(int host, void *data, void *arg)
{
    (void)data;
    (void)arg;
    if (host < 0)
        return -RL_ORBIS_ENOSYS;
    const HANDLE handle = (HANDLE)_get_osfhandle(host);
    BY_HANDLE_FILE_INFORMATION info;
    if (handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return -RL_ORBIS_ENOSYS;
    return 1;
}

static int readiness_pin_host(host_pollfd *ref, int fd, uint16_t events, const char *api)
{
    (void)api;
    const int64_t regular = rl_orbis_fd_visit(fd, NULL, regular_host_fd, NULL);
    if (regular != 1)
        return regular < 0 ? (int)regular : -RL_ORBIS_ENOSYS;
    ref->ready = events & (BSD_IN | BSD_RDNORM | BSD_OUT);
    return 0;
}

static void readiness_unpin_host(host_pollfd *ref) { (void)ref; }
static uint16_t readiness_host_events(const host_pollfd *ref, uint16_t wanted)
{
    return ref->fd == -2 ? BSD_NVAL : ref->ready & wanted;
}
#else
static short poll_events(uint16_t events)
{
    short host = 0;
    if (events & BSD_IN) host |= POLLIN;
    if (events & BSD_RDNORM) host |= POLLRDNORM;
    if (events & BSD_OUT) host |= POLLOUT | POLLWRNORM;
    if (events & (BSD_PRI | BSD_RDBAND)) host |= POLLPRI | POLLRDBAND;
    if (events & BSD_WRBAND) host |= POLLWRBAND;
    return host;
}

static uint16_t poll_revents(short host, uint16_t requested)
{
    uint16_t guest = 0;
    if (host & POLLIN) guest |= BSD_IN;
    if (host & POLLRDNORM) guest |= BSD_RDNORM;
    if (host & (POLLOUT | POLLWRNORM)) guest |= BSD_OUT;
    if (host & (POLLPRI | POLLRDBAND)) guest |= BSD_PRI | BSD_RDBAND;
    if (host & POLLWRBAND) guest |= BSD_WRBAND;
    guest &= requested;
    if (host & POLLERR) guest |= BSD_ERR;
    if (host & POLLHUP) guest = (uint16_t)((guest & (uint16_t)~BSD_OUT) | BSD_HUP);
    if (host & POLLNVAL) guest |= BSD_NVAL;
    return guest;
}

static int readiness_pin_host(host_pollfd *ref, int fd, uint16_t events, const char *api)
{
    int h = rl_orbis_fd_dup(fd, api);
    if (h < 0)
        return -rl_orbis_errno_from_host(errno);
    *ref = (host_pollfd){ .fd = h, .events = poll_events(events) };
    return 0;
}

static void readiness_unpin_host(host_pollfd *ref)
{
    if (ref->fd >= 0)
        close(ref->fd);
    ref->fd = -1;
}

static uint16_t readiness_host_events(const host_pollfd *ref, uint16_t wanted)
{
    return ref->fd == -2 ? BSD_NVAL : poll_revents(ref->revents, wanted);
}

static int host_poll(host_pollfd *host, nfds_t n, wait_time t)
{
    for (;;) {
        struct timespec left = {0};
        if (t.sec >= 0)
            left = remaining(t);
#if defined(__linux__) && !defined(__ANDROID__)
        const int rc = ppoll(host, n, t.sec < 0 ? NULL : &left, NULL);
#else
        const int ms = t.sec < 0 ? -1 : (int)(left.tv_sec * 1000 + (left.tv_nsec + NS_PER_MS - 1) / NS_PER_MS);
        const int rc = poll(host, n, ms);
#endif
        if (rc < 0)
            return -rl_orbis_errno_from_host(errno);
        if (rc || left.tv_sec < INT_MAX / 1000)
            return rc;
    }
}

static void notify_wait(void *arg)
{
    const int fd = *(const int *)arg;
    const uint8_t byte = 1;
    const int saved_errno = errno;
    ssize_t rc;
    do {
        rc = write(fd, &byte, sizeof byte);
    } while (rc < 0 && errno == EINTR);
    errno = saved_errno;
}

static int wake_pipe(int fd[2])
{
    if (pipe(fd) < 0)
        return -rl_orbis_errno_from_host(errno);
    for (unsigned i = 0; i < 2; ++i) {
        if (fcntl(fd[i], F_SETFL, O_NONBLOCK) < 0 || fcntl(fd[i], F_SETFD, FD_CLOEXEC) < 0) {
            const int error = -rl_orbis_errno_from_host(errno);
            close(fd[0]);
            close(fd[1]);
            return error;
        }
    }
    return 0;
}

static int host_wait(host_pollfd *host, nfds_t n, wait_time t)
{
    if (!t.signals)
        return host_poll(host, n, t);

    const wait_time now = { .start = rl_clock_ns() };
    int result = host_poll(host, n, now);
    if (result != 0 && result != -RL_ORBIS_EINTR)
        return result;
    if (rl_orbis_signal_take(t.signals))
        return -RL_ORBIS_EINTR;
    if (wait_expired(t))
        return 0;

    int fd[2];
    result = wake_pipe(fd);
    if (result)
        return result;
    host[n] = (struct pollfd){ .fd = fd[0], .events = POLLIN };
    rl_orbis_signal_watch(notify_wait, &fd[1]);
    for (;;) {
        if (rl_orbis_signal_take(t.signals)) {
            result = -RL_ORBIS_EINTR;
            break;
        }
        result = host_poll(host, n + 1, t);
        if (result == -RL_ORBIS_EINTR)
            continue;
        if (result <= 0 || !host[n].revents)
            break;
        uint8_t bytes[128];
        ssize_t got;
        do {
            got = read(fd[0], bytes, sizeof bytes);
        } while (got < 0 && errno == EINTR);
        if (--result || wait_expired(t))
            break;
    }
    rl_orbis_signal_watch(NULL, NULL);
    close(fd[0]);
    close(fd[1]);
    return result;
}
#endif

typedef struct pipe_probe {
    void *end;
    uint16_t events, revents;
} pipe_probe;

static int scan_pipes(pipe_probe *pipes, uint32_t n, bool selecting)
{
    int count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        pipe_probe *p = &pipes[i];
        if (!p->end)
            continue;
        const unsigned ready = rl_orbis_pipe_ready(p->end);
        const bool eof = (ready & RL_ORBIS_PIPE_EOF) && !(p->events & BSD_INIGNEOF);
        const bool report_hup = eof && (!selecting || (p->events & (BSD_RDNORM | BSD_OUT)));
        uint16_t flags = report_hup ? BSD_HUP : 0;
        if (eof || (ready & RL_ORBIS_PIPE_READ))
            flags |= p->events & (BSD_IN | BSD_RDNORM);
        if ((!eof || selecting) && (ready & RL_ORBIS_PIPE_WRITE))
            flags |= p->events & BSD_OUT;
        p->revents = flags;
        count += flags != 0;
    }
    return count;
}

#ifdef _WIN32
typedef struct pipe_readiness_wait {
    pipe_probe *pipes;
    uint32_t n;
    wait_time time;
    bool selecting;
} pipe_readiness_wait;

static bool probe_pipe_readiness(void *arg, int64_t *result, int64_t *delay)
{
    const pipe_readiness_wait *w = arg;
    *result = scan_pipes(w->pipes, w->n, w->selecting);
    if (*result)
        return true;
    if (rl_orbis_exited(NULL)) {
        *result = -RL_ORBIS_EINTR;
        return true;
    }
    *delay = -1;
    if (w->time.sec < 0)
        return false;
    const struct timespec left = remaining(w->time);
    *delay = (int64_t)left.tv_sec * NS_PER_SECOND + left.tv_nsec;
    return !*delay;
}

static void notify_pipe_readiness(void *arg)
{
    (void)arg;
    rl_orbis_wake_event();
}

static int descriptor_wait(host_pollfd *host, pipe_probe *pipes, uint32_t n, wait_time t, bool selecting)
{
    int regular_ready = 0;
    for (uint32_t i = 0; i < n; ++i)
        regular_ready += host[i].ready != 0;
    if (regular_ready)
        return regular_ready + scan_pipes(pipes, n, selecting);
    if (wait_expired(t)) {
        const int ready = scan_pipes(pipes, n, selecting);
        return !ready && t.signals && rl_orbis_signal_take(t.signals) ? -RL_ORBIS_EINTR : ready;
    }
    pipe_readiness_wait probe = { .pipes = pipes, .n = n, .time = t, .selecting = selecting };
    rl_orbis_pipe_watch watch = { .notify = notify_pipe_readiness };
    rl_orbis_call no_signals = {0};
    rl_orbis_pipe_watch_set(&watch, true);
    const int64_t result = rl_orbis_wait_event(t.signals ? t.signals : &no_signals, probe_pipe_readiness, &probe);
    rl_orbis_pipe_watch_set(&watch, false);
    return result == RL_ORBIS_WAIT_RESTART && t.signals && t.signals->wait_signal.number ? -RL_ORBIS_EINTR : (int)result;
}
#else
static int descriptor_wait(host_pollfd *host, pipe_probe *pipes, uint32_t n, wait_time t, bool selecting)
{
    uint32_t i = 0;
    while (i < n && !pipes[i].end)
        ++i;
    if (i == n)
        return host_wait(host, n, t);
    if (wait_expired(t)) {
        const int ready = scan_pipes(pipes, n, selecting);
        const int host_ready = ready ? host_poll(host, n, t) : host_wait(host, n, t);
        return host_ready < 0 ? host_ready : host_ready + ready;
    }
    int fd[2];
    int result = wake_pipe(fd);
    if (result)
        return result;
    host[n] = (struct pollfd){ .fd = fd[0], .events = POLLIN };
    rl_orbis_pipe_watch watch = { .notify = notify_wait, .userdata = &fd[1] };
    rl_orbis_pipe_watch_set(&watch, true);
    for (;;) {
        const int pipe_count = scan_pipes(pipes, n, selecting);
        if (pipe_count) {
            const wait_time now = { .start = rl_clock_ns() };
            result = host_poll(host, n, now);
            if (result == -RL_ORBIS_EINTR)
                continue;
            if (result >= 0)
                result += pipe_count;
            break;
        }
        result = host_wait(host, n + 1, t);
        if (result < 0)
            break;
        if (result && host[n].revents) {
            uint8_t bytes[128];
            ssize_t got;
            do {
                got = read(fd[0], bytes, sizeof bytes);
            } while (got < 0 && errno == EINTR);
            --result;
        }
        result += scan_pipes(pipes, n, selecting);
        if (result || wait_expired(t))
            break;
    }
    rl_orbis_pipe_watch_set(&watch, false);
    close(fd[0]);
    close(fd[1]);
    return result;
}
#endif

static int poll_descriptors(uint64_t addr, uint32_t n, wait_time t, const char *api)
{
    if (!n) {
        host_pollfd wake;
        t.start = rl_clock_ns();
        return host_wait(&wake, 0, t);
    }
    guest_pollfd *guest = malloc(n * sizeof *guest);
    host_pollfd *host = malloc((n + 2) * sizeof *host);
    pipe_probe *pipes = calloc(n, sizeof *pipes);
    int result = -RL_ORBIS_ENOMEM;
    uint32_t pinned = 0;
    bool invalid = false;
    if (!guest || !host || !pipes)
        goto done;
    if (!rl_orbis_read(addr, guest, n * sizeof *guest)) {
        result = -RL_ORBIS_EFAULT;
        goto done;
    }
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t revents = addr + i * sizeof *guest + offsetof(guest_pollfd, revents);
        if (!rl_orbis_guest_accessible(revents, sizeof guest[i].revents, RL_VM_W)) {
            result = -RL_ORBIS_EFAULT;
            goto done;
        }
        host[i] = (host_pollfd){ .fd = -1 };
        if (guest[i].fd >= 0)
            pipes[i] = (pipe_probe){ .end = rl_orbis_pipe_pin(guest[i].fd), .events = guest[i].events };
        if (guest[i].fd >= 0 && !pipes[i].end) {
            if (guest[i].events & BSD_INIGNEOF) {
                result = -RL_ORBIS_EOPNOTSUPP;
                goto done;
            }
            result = readiness_pin_host(&host[i], guest[i].fd, guest[i].events, api);
            if (result == -RL_ORBIS_EBADF) {
                host[i].fd = -2;
                invalid = true;
            } else if (result) {
                goto done;
            }
        }
        ++pinned;
    }
    if (invalid)
        t = (wait_time){0};
    t.start = rl_clock_ns();
    result = descriptor_wait(host, pipes, n, t, false);
    if (result < 0)
        goto done;
    result = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint16_t revents = pipes[i].end ? pipes[i].revents :
                                 readiness_host_events(&host[i], guest[i].events);
        if (!rl_orbis_write(addr + i * sizeof *guest + offsetof(guest_pollfd, revents), &revents, sizeof revents)) {
            result = -RL_ORBIS_EFAULT;
            goto done;
        }
        result += revents != 0;
    }
done:
    for (uint32_t i = 0; i < pinned; ++i) {
        readiness_unpin_host(&host[i]);
        rl_orbis_pipe_put(pipes[i].end);
    }
    free(pipes);
    free(host);
    free(guest);
    return result;
}

static int select_tail(uint64_t addr, int span, int nd)
{
    if (!addr || span == nd)
        return 0;
    const size_t end = ((size_t)nd + 7) / 8;
    if (!rl_orbis_guest_accessible(addr, end, RL_VM_R))
        return -RL_ORBIS_EFAULT;
    for (size_t off = (size_t)span / 8; off < end;) {
        uint8_t bytes[128];
        const size_t n = end - off < sizeof bytes ? end - off : sizeof bytes;
        if (!rl_orbis_read(addr + off, bytes, n))
            return -RL_ORBIS_EFAULT;
        if (off == (size_t)span / 8)
            bytes[0] &= (uint8_t)(UINT8_MAX << (span % 8));
        if (off + n == end && nd % 8)
            bytes[n - 1] &= (uint8_t)((1u << (nd % 8)) - 1);
        for (size_t i = 0; i < n; ++i)
            if (bytes[i])
                return -RL_ORBIS_EBADF;
        off += n;
    }
    return 0;
}

static int select_descriptors(int nd, const uint64_t addr[3], wait_time t)
{
    host_pollfd wake;
    t.start = rl_clock_ns();
    if (!nd || !(addr[0] || addr[1] || addr[2]))
        return host_wait(&wake, 0, t);
    const int limit = rl_orbis_fd_limit();
    int span = nd < limit ? nd : limit;
    while (span > 0 && rl_orbis_fd_visit(span - 1, NULL, select_present, NULL) < 0)
        --span;
    for (int i = 0; i < 3; ++i) {
        const int err = select_tail(addr[i], span, nd);
        if (err)
            return err;
    }
    if (!span)
        return host_wait(&wake, 0, t);
    const size_t width = ((size_t)span + 63) / 64 * 8;
    uint8_t *in = calloc(3, width), *out = calloc(3, width);
    host_pollfd *host = malloc(((size_t)span + 2) * sizeof *host);
    pipe_probe *pipes = calloc((size_t)span, sizeof *pipes);
    int result = -RL_ORBIS_ENOMEM;
    int pinned = 0;
    if (!in || !out || !host || !pipes)
        goto done;
    for (int i = 0; i < 3; ++i)
        if (addr[i] && (!rl_orbis_read(addr[i], in + i * width, width) ||
                        !rl_orbis_guest_accessible(addr[i], width, RL_VM_W))) {
            result = -RL_ORBIS_EFAULT;
            goto done;
        }
    static const uint16_t events[] = { BSD_RDNORM, BSD_OUT, BSD_RDBAND };
    for (int fd = 0; fd < span; ++fd) {
        uint16_t wanted = 0;
        const unsigned bit = 1u << (fd % 8);
        for (int i = 0; i < 3; ++i)
            if (in[i * width + fd / 8] & bit)
                wanted |= events[i];
        host[fd] = (host_pollfd){ .fd = -1 };
        if (wanted) {
            pipes[fd] = (pipe_probe){ .end = rl_orbis_pipe_pin(fd), .events = wanted };
            if (!pipes[fd].end) {
                const uint16_t host_wanted = wanted | ((wanted & BSD_RDNORM) ? BSD_IN : 0);
                result = readiness_pin_host(&host[fd], fd, host_wanted, "select");
                if (result)
                    goto done;
            }
        }
        ++pinned;
    }
    t.start = rl_clock_ns();
    for (;;) {
        result = descriptor_wait(host, pipes, (uint32_t)span, t, true);
        if (result < 0)
            goto done;
        if (!result)
            break;
        result = 0;
        for (int fd = 0; fd < span; ++fd) {
            const uint16_t got = pipes[fd].end ? pipes[fd].revents : readiness_host_events(&host[fd], UINT16_MAX);
            if (got & BSD_NVAL) {
                result = -RL_ORBIS_EBADF;
                goto done;
            }
            if (!got)
                continue;
            const uint8_t bit = (uint8_t)(1u << (fd % 8));
            bool ready = false;
            for (int i = 0; i < 3; ++i) {
                const size_t index = i * width + fd / 8;
                const uint16_t report = events[i] | BSD_ERR | (i < 2 ? BSD_HUP : 0) |
                                        (i == 0 ? BSD_IN : i == 2 ? BSD_PRI : 0);
                if ((in[index] & bit) && (got & report)) {
                    out[index] |= bit;
                    ++result;
                    ready = true;
                }
            }
            if (!ready)
                readiness_unpin_host(&host[fd]);
        }
        if (result)
            break;
    }
    for (int i = 0; i < 3; ++i)
        if (addr[i] && !rl_orbis_write(addr[i], out + i * width, width)) {
            result = -RL_ORBIS_EFAULT;
            goto done;
        }
done:
    for (int i = 0; i < pinned; ++i) {
        readiness_unpin_host(&host[i]);
        rl_orbis_pipe_put(pipes[i].end);
    }
    free(pipes);
    free(host);
    free(out);
    free(in);
    return result;
}

int64_t rl_orbis_sys_poll(rl_orbis_call *k, bool ppoll)
{
    wait_time t = { .sec = -1, .signals = k->raw ? k : NULL };
    if (ppoll) {
        int err = timed_argument(k->a[2], false, false, &t);
        if (!err)
            err = wait_mask(k->a[3]);
        if (err)
            return err;
    } else {
        const int32_t ms = (int32_t)k->a[2];
        if (ms < -1)
            return -RL_ORBIS_EINVAL;
        if (ms >= 0) {
            t.sec = ms / 1000;
            t.nsec = (ms % 1000) * NS_PER_MS;
        }
    }
    const uint32_t n = (uint32_t)k->a[1];
    if (n > (uint32_t)rl_orbis_fd_limit())
        return -RL_ORBIS_EINVAL;
    return poll_descriptors(k->a[0], n, t, ppoll ? "ppoll" : "poll");
}

int64_t rl_orbis_sys_select(rl_orbis_call *k, bool pselect)
{
    wait_time t = { .sec = -1, .signals = k->raw ? k : NULL };
    int err = timed_argument(k->a[4], !pselect, pselect, &t);
    if (!err && pselect)
        err = wait_mask(k->a[5]);
    if (err)
        return err;
    const int32_t nd = (int32_t)k->a[0];
    if (nd < 0)
        return -RL_ORBIS_EINVAL;
    return select_descriptors(nd, &k->a[1], t);
}
