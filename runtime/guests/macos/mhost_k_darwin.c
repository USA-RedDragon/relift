/**
 * @file mhost_k_darwin.c
 * @brief mhost.h's readiness set on macOS and iOS: the host's own kqueue. Every watch is a udata-specific knote keyed
 * by the layer's key, edge-triggered (EV_CLEAR), so two guest knotes on one descriptor stay apart. An outer kqueue
 * watches that one for readability and holds the EVFILT_USER wake, so a wait leaves the events for mh_kset_take. A descriptor's state is the host kernel's own answer: a second host kqueue, serialized by the
 * caller, adds a one-shot knote with the guest's low-water mark and reads what the host's filter reports, so the
 * data counts, EV_EOF and errors are byte for byte the Mac's.
 */
#if defined(__APPLE__)

#include "mac_priv.h"
#include "mhost.h"
#include "mhost_k.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum { D_EINVAL = 22, WAKE_ID = 1 };

struct mh_kset {
    int kq;
    int outer;
    int probe;
};

int64_t mhk_sock_outq(int fd)
{
    int n = 0;
    socklen_t k = sizeof n;
    return getsockopt(fd, SOL_SOCKET, SO_NWRITE, &n, &k) == 0 ? n : 0;
}

mh_kset *mh_kset_new(void)
{
    mh_kset *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->kq = kqueue();
    s->outer = kqueue();
    s->probe = kqueue();
    struct kevent e[2];
    EV_SET(&e[0], WAKE_ID, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    EV_SET(&e[1], (uintptr_t)s->kq, EVFILT_READ, EV_ADD, 0, 0, NULL);
    if (s->kq < 0 || s->outer < 0 || s->probe < 0 || kevent(s->outer, e, 2, NULL, 0, NULL) != 0) {
        if (s->kq >= 0)
            close(s->kq);
        if (s->outer >= 0)
            close(s->outer);
        if (s->probe >= 0)
            close(s->probe);
        free(s);
        return NULL;
    }
    return s;
}

void mh_kset_free(mh_kset *s)
{
    if (!s)
        return;
    close(s->kq);
    close(s->outer);
    close(s->probe);
    free(s);
}

static int16_t host_filter(int kind)
{
    switch (kind) {
    case MH_K_READ:
        return EVFILT_READ;
    case MH_K_WRITE:
        return EVFILT_WRITE;
    case MH_K_VNODE:
        return EVFILT_VNODE;
    default:
        return EVFILT_PROC;
    }
}

int64_t mh_kset_add(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags)
{
    if (kind == MH_K_READ || kind == MH_K_WRITE) {
        uint32_t type;
        int64_t rc = mhk_type((int)target, &type);
        if (rc != 0)
            return rc;
    }
    uint32_t ff = kind == MH_K_VNODE ? (NOTE_DELETE | NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_LINK | NOTE_RENAME |
                                        NOTE_REVOKE | NOTE_FUNLOCK)
                  : kind == MH_K_PROC ? (NOTE_EXIT | (fflags & NOTE_EXITSTATUS))
                                      : 0;
    struct kevent e, out;
    EV_SET(&e, (uintptr_t)target, host_filter(kind), EV_ADD | EV_CLEAR | EV_UDATA_SPECIFIC | EV_RECEIPT, ff, 0, (void *)(uintptr_t)key);
    int k = kevent(s->kq, &e, 1, &out, 1, NULL);
    if (k < 0)
        return -(int64_t)mac_errno(errno);
    if (k == 1 && (out.flags & EV_ERROR) && out.data)
        return -(int64_t)out.data;
    return 0;
}

void mh_kset_del(mh_kset *s, uint64_t key, int kind, int64_t target)
{
    struct kevent e;
    EV_SET(&e, (uintptr_t)target, host_filter(kind), EV_DELETE | EV_UDATA_SPECIFIC, 0, 0, (void *)(uintptr_t)key);
    kevent(s->kq, &e, 1, NULL, 0, NULL);
}

void mh_kset_wait(mh_kset *s, int64_t timeout_ns)
{
    struct kevent e[2];
    struct timespec t = { (time_t)(timeout_ns / 1000000000), (long)(timeout_ns % 1000000000) };
    kevent(s->outer, NULL, 0, e, 2, timeout_ns < 0 ? NULL : &t);
}

int64_t mh_kset_take(mh_kset *s, mh_kev *ev, int max)
{
    struct kevent e[32];
    struct timespec zero = { 0, 0 };
    int k = kevent(s->kq, NULL, 0, e, max < 32 ? max : 32, &zero);
    int n = 0;
    for (int i = 0; i < k; i++) {
        mh_kev *o = &ev[n++];
        o->key = (uint64_t)(uintptr_t)e[i].udata;
        o->kind = e[i].filter == EVFILT_READ ? MH_K_READ : e[i].filter == EVFILT_WRITE ? MH_K_WRITE
                  : e[i].filter == EVFILT_VNODE                                       ? MH_K_VNODE
                                                                                      : MH_K_PROC;
        o->fflags = e[i].fflags;
        o->data = o->kind == MH_K_PROC ? (int64_t)e[i].data : 0;
    }
    return n;
}

void mh_kset_wake(mh_kset *s, uint32_t n)
{
    (void)n;
    struct kevent e;
    EV_SET(&e, WAKE_ID, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    kevent(s->outer, &e, 1, NULL, 0, NULL);
}

int64_t mh_kset_probe(mh_kset *s, int fd, int kind, int64_t lowat, mh_kstate *out)
{
    out->ready = out->eof = false;
    out->error = 0;
    out->data = 0;
    int64_t rc = mhk_type(fd, &out->type);
    if (rc != 0)
        return rc;
    int16_t f = kind == MH_K_READ ? EVFILT_READ : EVFILT_WRITE;
    struct kevent e, r;
    struct timespec zero = { 0, 0 };
    EV_SET(&e, (uintptr_t)fd, f, EV_ADD, lowat ? NOTE_LOWAT : 0, lowat, NULL);
    int k = kevent(s->probe, &e, 1, &r, 1, &zero);
    EV_SET(&e, (uintptr_t)fd, f, EV_DELETE, 0, 0, NULL);
    kevent(s->probe, &e, 1, NULL, 0, &zero);
    if (k < 0)
        return -(int64_t)mac_errno(errno);
    if (k == 0)
        return 0;
    if (r.flags & EV_ERROR)
        return r.data ? -(int64_t)r.data : 0;
    out->ready = true;
    out->eof = (r.flags & EV_EOF) != 0;
    out->error = r.fflags;
    out->data = (int64_t)r.data;
    return 0;
}

#endif
