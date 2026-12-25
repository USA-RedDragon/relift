/**
 * @file mhost_k_linux.c
 * @brief mhost.h's readiness set on Linux and Android: an inner epoll instance holding a duplicate of
 * every watched descriptor (epoll takes a descriptor once, a duplicate is its own entry) armed edge-triggered for its
 * direction, an inotify instance for regular files (epoll refuses them) and for EVFILT_VNODE, and a pidfd per watched
 * process (polled with kill and waitid where the kernel has no pidfd); an outer epoll instance holds the inner one
 * and an eventfd for wakes, so waiting on the outer one leaves the inner one's events for mh_kset_take. inotify's events become Darwin's NOTE_* bits by
 * comparing the file's size and link count before and after: a modification is NOTE_WRITE, with NOTE_EXTEND when the
 * size grew; an attribute change that moved the link count is NOTE_LINK, with NOTE_DELETE at zero links, else
 * NOTE_ATTRIB; deletion and rename of the file itself are NOTE_DELETE and NOTE_RENAME.
 */
#if defined(__linux__)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_k.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<linux/sockios.h>)
#include <linux/sockios.h>
#endif
#endif

enum {
    D_ESRCH = 3,
    D_ENOMEM = 12,
    D_EACCES = 13,
    D_EINVAL = 22,
    D_NOTE_DELETE = 0x1,
    D_NOTE_WRITE = 0x2,
    D_NOTE_EXTEND = 0x4,
    D_NOTE_ATTRIB = 0x8,
    D_NOTE_LINK = 0x10,
    D_NOTE_RENAME = 0x20,
    D_NOTE_EXITSTATUS = 0x04000000,
    KEY_WAKE = 0,
    KEY_INOTIFY = 1,
    POLL_NS = 20000000,
};

#define D_NOTE_EXIT 0x80000000u

typedef struct watch {
    uint64_t key;
    int kind;
    int fd;
    int wd;
    int32_t pid;
    bool polled;
    bool done;
    int64_t size;
    uint32_t nlink;
} watch;

struct mh_kset {
    int ep;
    int inner;
    int wake;
    int ino;
    pthread_mutex_t lock;
    watch *w;
    size_t n, cap;
};

int64_t mhk_sock_outq(int fd)
{
#if defined(SIOCOUTQ)
    int n = 0;
    return ioctl(fd, SIOCOUTQ, &n) == 0 ? n : 0;
#else
    (void)fd;
    return 0;
#endif
}

mh_kset *mh_kset_new(void)
{
    mh_kset *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->ino = -1;
    s->ep = epoll_create1(EPOLL_CLOEXEC);
    s->inner = epoll_create1(EPOLL_CLOEXEC);
    s->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    struct epoll_event e = { .events = EPOLLIN, .data.u64 = KEY_WAKE };
    struct epoll_event i = { .events = EPOLLIN, .data.u64 = KEY_INOTIFY };
    if (s->ep < 0 || s->inner < 0 || s->wake < 0 || epoll_ctl(s->ep, EPOLL_CTL_ADD, s->wake, &e) != 0 ||
        epoll_ctl(s->ep, EPOLL_CTL_ADD, s->inner, &i) != 0) {
        if (s->ep >= 0)
            close(s->ep);
        if (s->inner >= 0)
            close(s->inner);
        if (s->wake >= 0)
            close(s->wake);
        free(s);
        return NULL;
    }
    pthread_mutex_init(&s->lock, NULL);
    return s;
}

static void unwatch(mh_kset *s, watch *w)
{
    if (w->wd >= 0) {
        bool shared = false;
        for (size_t i = 0; i < s->n; i++)
            if (&s->w[i] != w && s->w[i].wd == w->wd)
                shared = true;
        if (!shared)
            inotify_rm_watch(s->ino, w->wd);
    }
    if (w->fd >= 0) {
        epoll_ctl(s->inner, EPOLL_CTL_DEL, w->fd, NULL);
        close(w->fd);
    }
}

void mh_kset_free(mh_kset *s)
{
    if (!s)
        return;
    for (size_t i = 0; i < s->n; i++)
        unwatch(s, &s->w[i]);
    close(s->ep);
    close(s->inner);
    close(s->wake);
    if (s->ino >= 0)
        close(s->ino);
    pthread_mutex_destroy(&s->lock);
    free(s->w);
    free(s);
}

static watch *slot(mh_kset *s)
{
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 16;
        watch *w = realloc(s->w, cap * sizeof *w);
        if (!w)
            return NULL;
        s->w = w;
        s->cap = cap;
    }
    watch *w = &s->w[s->n];
    memset(w, 0, sizeof *w);
    w->fd = w->wd = -1;
    return w;
}

static int inotify_on(mh_kset *s, int fd, uint32_t mask)
{
    if (s->ino < 0) {
        s->ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        struct epoll_event e = { .events = EPOLLIN, .data.u64 = KEY_INOTIFY };
        if (s->ino < 0 || epoll_ctl(s->inner, EPOLL_CTL_ADD, s->ino, &e) != 0)
            return -1;
    }
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    return inotify_add_watch(s->ino, path, mask | IN_MASK_ADD);
}

static bool anonymous_pipe(int fd)
{
    char path[64], link[32];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t k = readlink(path, link, sizeof link - 1);
    return k >= 5 && memcmp(link, "pipe:", 5) == 0;
}

static int64_t add_locked(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags)
{
    watch *w = slot(s);
    if (!w)
        return -D_ENOMEM;
    w->key = key;
    w->kind = kind;
    int fd = (int)target;
    if (kind == MH_K_PROC) {
        w->pid = (int32_t)target;
        if (kill(w->pid, 0) != 0) {
            if (errno == ESRCH)
                return -D_ESRCH;
            if (fflags & D_NOTE_EXITSTATUS)
                return -D_EACCES;
        }
#if defined(SYS_pidfd_open)
        w->fd = (int)syscall(SYS_pidfd_open, w->pid, 0);
#endif
        if (w->fd >= 0) {
            fcntl(w->fd, F_SETFD, FD_CLOEXEC);
            struct epoll_event e = { .events = EPOLLIN | EPOLLET, .data.u64 = key };
            if (epoll_ctl(s->inner, EPOLL_CTL_ADD, w->fd, &e) != 0) {
                close(w->fd);
                w->fd = -1;
            }
        }
        w->polled = w->fd < 0;
        s->n++;
        return 0;
    }
    struct stat st;
    if (fstat(fd, &st) != 0)
        return -(int64_t)mac_errno(errno);
    if (kind == MH_K_VNODE) {
        if (S_ISSOCK(st.st_mode) || (S_ISFIFO(st.st_mode) && anonymous_pipe(fd)))
            return -D_EINVAL;
        w->fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        w->size = (int64_t)st.st_size;
        w->nlink = (uint32_t)st.st_nlink;
        w->wd = inotify_on(s, fd, IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
        s->n++;
        return 0;
    }
    uint32_t type;
    int64_t rc = mhk_type(fd, &type);
    if (rc != 0)
        return rc;
    if (type == MH_KT_FILE) {
        if (kind == MH_K_READ)
            w->wd = inotify_on(s, fd, IN_MODIFY);
        s->n++;
        return 0;
    }
    w->fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (w->fd < 0)
        return -(int64_t)mac_errno(errno);
    struct epoll_event e = { .events = (kind == MH_K_READ ? EPOLLIN : EPOLLOUT) | EPOLLRDHUP | EPOLLET, .data.u64 = key };
    if (epoll_ctl(s->inner, EPOLL_CTL_ADD, w->fd, &e) != 0) {
        close(w->fd);
        w->fd = -1;
    }
    s->n++;
    return 0;
}

int64_t mh_kset_add(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags)
{
    pthread_mutex_lock(&s->lock);
    int64_t rc = add_locked(s, key, kind, target, fflags);
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void mh_kset_del(mh_kset *s, uint64_t key, int kind, int64_t target)
{
    (void)kind;
    (void)target;
    pthread_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->n; i++)
        if (s->w[i].key == key) {
            unwatch(s, &s->w[i]);
            s->w[i] = s->w[--s->n];
            break;
        }
    pthread_mutex_unlock(&s->lock);
}

static int64_t exit_status(int32_t pid)
{
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) != 0 || si.si_pid == 0)
        return 0;
    if (si.si_code == CLD_EXITED)
        return (si.si_status & 0xff) << 8;
    if (si.si_code == CLD_DUMPED)
        return (si.si_status & 0x7f) | 0x80;
    return si.si_status & 0x7f;
}

static bool gone(int32_t pid)
{
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0)
        return si.si_pid != 0;
    return kill(pid, 0) != 0 && errno == ESRCH;
}

static int put(mh_kev *ev, int n, int max, uint64_t key, int kind, uint32_t fflags, int64_t data)
{
    if (n < max)
        ev[n] = (mh_kev){ .key = key, .kind = kind, .fflags = fflags, .data = data };
    return n < max ? n + 1 : n;
}

static uint32_t vnode_bits(watch *w, uint32_t mask)
{
    uint32_t f = 0;
    struct stat st;
    bool have = w->fd >= 0 && fstat(w->fd, &st) == 0;
    if (mask & IN_MODIFY) {
        f |= D_NOTE_WRITE;
        if (have && (int64_t)st.st_size > w->size)
            f |= D_NOTE_EXTEND;
    }
    if (mask & IN_ATTRIB) {
        if (have && (uint32_t)st.st_nlink != w->nlink)
            f |= D_NOTE_LINK | (st.st_nlink == 0 ? D_NOTE_DELETE : 0);
        else
            f |= D_NOTE_ATTRIB;
    }
    if (mask & IN_DELETE_SELF)
        f |= D_NOTE_DELETE;
    if (mask & IN_MOVE_SELF)
        f |= D_NOTE_RENAME;
    if (have) {
        w->size = (int64_t)st.st_size;
        w->nlink = (uint32_t)st.st_nlink;
    }
    return f;
}

static int drain_inotify(mh_kset *s, mh_kev *ev, int n, int max)
{
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t k = read(s->ino, buf, sizeof buf);
        if (k <= 0)
            return n;
        for (char *p = buf; p < buf + k;) {
            const struct inotify_event *ie = (const struct inotify_event *)p;
            for (size_t i = 0; i < s->n; i++) {
                watch *w = &s->w[i];
                if (w->wd != ie->wd)
                    continue;
                if (w->kind == MH_K_READ && (ie->mask & IN_MODIFY))
                    n = put(ev, n, max, w->key, MH_K_READ, 0, 0);
                else if (w->kind == MH_K_VNODE) {
                    uint32_t f = vnode_bits(w, ie->mask);
                    if (f)
                        n = put(ev, n, max, w->key, MH_K_VNODE, f, 0);
                }
            }
            p += sizeof *ie + ie->len;
        }
    }
}

void mh_kset_wait(mh_kset *s, int64_t timeout_ns)
{
    pthread_mutex_lock(&s->lock);
    bool polled = false;
    for (size_t i = 0; i < s->n; i++)
        polled |= s->w[i].polled && !s->w[i].done;
    pthread_mutex_unlock(&s->lock);
    if (polled && (timeout_ns < 0 || timeout_ns > POLL_NS))
        timeout_ns = POLL_NS;
    int ms = timeout_ns < 0 ? -1 : (int)((timeout_ns + 999999) / 1000000);
    struct epoll_event e[2];
    int k = epoll_wait(s->ep, e, 2, ms);
    for (int i = 0; i < k; i++)
        if (e[i].data.u64 == KEY_WAKE) {
            uint64_t v;
            while (read(s->wake, &v, sizeof v) > 0) {
            }
        }
}

int64_t mh_kset_take(mh_kset *s, mh_kev *ev, int max)
{
    struct epoll_event e[32];
    int k = epoll_wait(s->inner, e, 32, 0);
    int n = 0;
    pthread_mutex_lock(&s->lock);
    for (int i = 0; i < k; i++) {
        uint64_t key = e[i].data.u64;
        if (key == KEY_INOTIFY) {
            n = drain_inotify(s, ev, n, max);
            continue;
        }
        for (size_t j = 0; j < s->n; j++) {
            watch *w = &s->w[j];
            if (w->key != key)
                continue;
            if (w->kind == MH_K_PROC) {
                if (!w->done) {
                    w->done = true;
                    n = put(ev, n, max, key, MH_K_PROC, D_NOTE_EXIT, exit_status(w->pid));
                }
            } else {
                n = put(ev, n, max, key, w->kind, 0, 0);
            }
        }
    }
    for (size_t j = 0; j < s->n; j++) {
        watch *w = &s->w[j];
        if (w->polled && !w->done && gone(w->pid)) {
            w->done = true;
            n = put(ev, n, max, w->key, MH_K_PROC, D_NOTE_EXIT, exit_status(w->pid));
        }
    }
    pthread_mutex_unlock(&s->lock);
    return n < max ? n : max;
}

void mh_kset_wake(mh_kset *s, uint32_t n)
{
    uint64_t v = n ? n : 1;
    ssize_t k = write(s->wake, &v, sizeof v);
    (void)k;
}

int64_t mh_kset_probe(mh_kset *s, int fd, int kind, int64_t lowat, mh_kstate *out)
{
    (void)s;
    return mhk_probe_posix(fd, kind, lowat, out);
}

#endif
