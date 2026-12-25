/**
 * @file sys_b_kevent.c
 * @brief kqueue (362), kevent (363), kevent64 (369), kevent_qos (374) and guarded_kqueue_np (443) as xnu's
 * bsd/kern/kern_event.c answers them for a kqueue that is a descriptor. A kqueue holds knotes found by filter, ident
 * and (EV_UDATA_SPECIFIC) udata; a knote that fires is queued once in the order it fired, and a scan takes queued
 * knotes in that order, asks the filter for the event, and re-queues a level-triggered one after the scan, so one
 * scan reports each knote once. Changes are applied in order; an error, or EV_RECEIPT, is written to the event list
 * as an EV_ERROR entry while it has room and otherwise ends the call with that errno. A kqueue keeps the struct
 * layout of its first call (struct kevent, kevent64_s or kevent_qos_s): kevent on one used by the others, or the
 * reverse, is EINVAL. A wait ends with the first event, at its deadline, with EINTR when a signal the process takes is
 * posted, and with EBADF when the kqueue is closed under it.
 *
 * The filters: EVFILT_READ and EVFILT_WRITE on files, pipes, FIFOs, sockets and terminals (EINVAL on directories and
 * other devices) with xnu's data counts and low-water marks, EV_EOF when the other end has gone, and on a kqueue
 * descriptor (EVFILT_READ only) the count of its queued events; EVFILT_VNODE's NOTE_* bits; EVFILT_PROC's exit with
 * NOTE_EXITSTATUS; EVFILT_SIGNAL's count of posts (ignored signals too); EVFILT_TIMER in its units, absolute or
 * periodic with the count of expirations; EVFILT_USER's NOTE_TRIGGER and fflags control; EVFILT_MACHPORT on a receive
 * right or port set, with the name of the port holding a message. The host tells the layer when a descriptor, file or
 * process changes (mhost.h's readiness set) on one poller thread, which also expires timers; a filter measures the
 * descriptor itself when it reports, so counts are the moment's.
 */
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

enum {
    D_EPERM = 1,
    D_ENOENT = 2,
    D_ESRCH = 3,
    D_EINTR = 4,
    D_EBADF = 9,
    D_ENOMEM = 12,
    D_EFAULT = 14,
    D_EINVAL = 22,
    D_EMFILE = 24,
    D_ERANGE = 34,
    D_EINPROGRESS = 36,
    D_ENOTSUP = 45,
    D_ENOSYS = 78,
    D_EV_ADD = 0x1,
    D_EV_DELETE = 0x2,
    D_EV_ENABLE = 0x4,
    D_EV_DISABLE = 0x8,
    D_EV_ONESHOT = 0x10,
    D_EV_CLEAR = 0x20,
    D_EV_RECEIPT = 0x40,
    D_EV_DISPATCH = 0x80,
    D_EV_UDATA_SPECIFIC = 0x100,
    D_EV_DISPATCH2 = 0x180,
    D_EV_VANISHED = 0x200,
    D_EV_SYSFLAGS = 0xf000,
    D_EV_ERROR = 0x4000,
    D_EV_EOF = 0x8000,
    D_EVFILT_READ = -1,
    D_EVFILT_WRITE = -2,
    D_EVFILT_AIO = -3,
    D_EVFILT_VNODE = -4,
    D_EVFILT_PROC = -5,
    D_EVFILT_SIGNAL = -6,
    D_EVFILT_TIMER = -7,
    D_EVFILT_MACHPORT = -8,
    D_EVFILT_FS = -9,
    D_EVFILT_USER = -10,
    D_EVFILT_UNUSED_11 = -11,
    D_EVFILT_VM = -12,
    D_EVFILT_SOCK = -13,
    D_EVFILT_MEMORYSTATUS = -14,
    D_EVFILT_EXCEPT = -15,
    D_EVFILT_NW_CHANNEL = -16,
    D_EVFILT_WORKLOOP = -17,
    D_EVFILT_EXCLAVES = -18,
    D_EVFILT_SYSCOUNT = 18,
    D_NOTE_TRIGGER = 0x01000000,
    D_NOTE_FFCTRLMASK = (int)0xc0000000,
    D_NOTE_FFLAGSMASK = 0x00ffffff,
    D_NOTE_FFAND = 0x40000000,
    D_NOTE_LOWAT = 0x1,
    D_NOTE_SECONDS = 0x1,
    D_NOTE_USECONDS = 0x2,
    D_NOTE_NSECONDS = 0x4,
    D_NOTE_ABSOLUTE = 0x8,
    D_NOTE_LEEWAY = 0x10,
    D_NOTE_MACHTIME = 0x100,
    D_NOTE_TRACK = 0x1,
    D_NOTE_TRACKERR = 0x2,
    D_NOTE_CHILD = 0x4,
    D_NOTE_REAP = 0x10000000,
    D_NOTE_EXITSTATUS = 0x04000000,
    D_NOTE_EXIT_DETAIL = 0x02000000,
    D_NOTE_PDATAMASK = 0x000fffff,
    D_MACH_RCV_MSG = 0x2,
    D_MACH_RCV_SYNC_PEEK = 0x8000,
    D_KEVENT_FLAG_IMMEDIATE = 0x1,
    D_KEVENT_FLAG_ERROR_EVENTS = 0x2,
    D_KEVENT_FLAG_STACK_DATA = 0x8,
    D_KEVENT_FLAG_WORKQ = 0x20,
    D_KEVENT_FLAG_LEGACY32 = 0x40,
    D_KEVENT_FLAG_LEGACY64 = 0x80,
    D_KEVENT_FLAG_WORKLOOP = 0x400,
    D_KEVENT_FLAG_MUST_EXIST = 0x20000,
    D_KEVENT_FLAG_MUST_NOT_EXIST = 0x40000,
    D_KEVENT_ID_FLAG_USER = D_KEVENT_FLAG_WORKLOOP | D_KEVENT_FLAG_MUST_EXIST | D_KEVENT_FLAG_MUST_NOT_EXIST,
    D_KEVENT_FLAG_USER = D_KEVENT_FLAG_IMMEDIATE | D_KEVENT_FLAG_ERROR_EVENTS | D_KEVENT_FLAG_STACK_DATA |
                         D_KEVENT_FLAG_WORKQ | D_KEVENT_ID_FLAG_USER,
    D_GUARD_CLOSE = 0x1,
    D_GUARD_DUP = 0x2,
    D_GUARD_ALL = 0xf,
    D_MAX_NESTED_KQ = 10,
    KN_ACTIVE = 0x1,
    KN_QUEUED = 0x2,
    KN_DISABLED = 0x4,
    KN_SUPPRESSED = 0x8,
    KN_DEFERDELETE = 0x10,
    KN_REQVANISH = 0x20,
    KN_VANISHED = 0x40,
    MODE_KEV32 = 1,
    MODE_KEV64 = 2,
    MODE_QOS = 3,
    POLL_SYNC = 1,
    POLL_ASYNC = 2,
    NSIG_MAC = 32,
};

#define D_NOTE_EXIT 0x80000000u
#define NSEC_PER_SEC 1000000000ull

/** @brief struct kevent_qos_s (72 bytes), the form every change and event takes inside the layer. */
typedef struct kev {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    int32_t qos;
    uint64_t udata;
    uint32_t fflags;
    uint32_t xflags;
    int64_t data;
    uint64_t ext[4];
} kev;

typedef struct knote knote;
typedef struct kq kq;

/** @brief A filter: whether its ident is a descriptor, and its steps as xnu's filterops name them; poll checks a
 * knote that is not queued (POLL_ASYNC filters also from the poller thread), host takes a host change. */
typedef struct filt {
    bool isfd;
    int async;
    int (*attach)(knote *kn, kev *k);
    void (*detach)(knote *kn);
    int (*touch)(knote *kn, kev *k);
    int (*process)(knote *kn, kev *k);
    bool (*poll)(knote *kn);
    void (*host)(knote *kn, const mh_kev *e);
} filt;

struct knote {
    knote *next, *prev;
    knote *qnext, *qprev;
    kq *q;
    const filt *f;
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint64_t udata;
    uint32_t sfflags;
    uint32_t fflags;
    int64_t sdata;
    uint64_t ext[4];
    uint32_t status;
    uint64_t key;
    int hkind;
    int64_t htarget;
    kq *child;
    uint64_t hook;
    int64_t seen;
    bool seen_ready;
    bool armed;
    bool fired;
    uint64_t deadline;
};

struct kq {
    kq *next;
    knote *head, *tail;
    knote *qhead, *qtail;
    knote *shead, *stail;
    uint32_t count;
    uint32_t mode;
    uint32_t users;
    bool draining;
    uint16_t level;
    uint64_t guard;
    uint32_t guardflags;
};

static mac_lock g_lock = MAC_LOCK_INIT;
static mac_cond g_cond;
static bool g_ready;
static kq *g_kqs;
static mh_kset *_Atomic g_set;
static uint64_t g_next_key = 16;
static atomic_uint g_sigcount[NSIG_MAC];
static atomic_bool g_used;

static uint64_t now_abs(void) { return mac_abs_now(); }

static uint64_t ns_abs(uint64_t ns)
{
    uint64_t hz = mac_tick_hz();
    return (ns / NSEC_PER_SEC) * hz + (ns % NSEC_PER_SEC) * hz / NSEC_PER_SEC;
}

static uint64_t abs_ns(uint64_t abs)
{
    uint64_t hz = mac_tick_hz();
    return (abs / hz) * NSEC_PER_SEC + (abs % hz) * NSEC_PER_SEC / hz;
}

static uint64_t sat_add(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

static void kick(void)
{
    mh_kset *s = atomic_load(&g_set);
    if (s)
        mh_kset_wake(s, 1);
}

static void wake_all(void) { mac_cond_wake(&g_cond); }

static void enqueue(knote *kn);

static void notify_parents(kq *q)
{
    for (kq *p = g_kqs; p; p = p->next)
        for (knote *kn = p->head; kn; kn = kn->next)
            if (kn->child == q) {
                kn->status |= KN_ACTIVE;
                enqueue(kn);
            }
}

static void enqueue(knote *kn)
{
    if (!(kn->status & KN_ACTIVE) || (kn->status & (KN_DISABLED | KN_SUPPRESSED | KN_QUEUED)))
        return;
    kq *q = kn->q;
    kn->qnext = NULL;
    kn->qprev = q->qtail;
    if (q->qtail)
        q->qtail->qnext = kn;
    else
        q->qhead = kn;
    q->qtail = kn;
    kn->status |= KN_QUEUED;
    if (q->count++ == 0) {
        wake_all();
        notify_parents(q);
    }
}

static void dequeue(knote *kn)
{
    if (!(kn->status & KN_QUEUED))
        return;
    kq *q = kn->q;
    if (kn->qprev)
        kn->qprev->qnext = kn->qnext;
    else
        q->qhead = kn->qnext;
    if (kn->qnext)
        kn->qnext->qprev = kn->qprev;
    else
        q->qtail = kn->qprev;
    kn->status &= ~KN_QUEUED;
    q->count--;
}

static void activate(knote *kn)
{
    kn->status |= KN_ACTIVE;
    enqueue(kn);
}

static void suppress(knote *kn)
{
    dequeue(kn);
    kq *q = kn->q;
    kn->status = (kn->status & ~KN_ACTIVE) | KN_SUPPRESSED;
    kn->qnext = NULL;
    kn->qprev = q->stail;
    if (q->stail)
        q->stail->qnext = kn;
    else
        q->shead = kn;
    q->stail = kn;
}

static void unsuppress_noqueue(knote *kn)
{
    if (!(kn->status & KN_SUPPRESSED))
        return;
    kq *q = kn->q;
    if (kn->qprev)
        kn->qprev->qnext = kn->qnext;
    else
        q->shead = kn->qnext;
    if (kn->qnext)
        kn->qnext->qprev = kn->qprev;
    else
        q->stail = kn->qprev;
    kn->status &= ~KN_SUPPRESSED;
}

static void unsuppress(knote *kn)
{
    unsuppress_noqueue(kn);
    enqueue(kn);
}

static void fill(knote *kn, kev *k, int64_t data)
{
    k->ident = kn->ident;
    k->filter = kn->filter;
    k->flags = kn->flags;
    k->qos = 0;
    k->udata = kn->udata;
    k->fflags = kn->fflags;
    k->xflags = 0;
    k->data = data;
    memcpy(k->ext, kn->ext, sizeof k->ext);
    if (kn->flags & D_EV_CLEAR)
        kn->fflags = 0;
}

static void set_error(knote *kn, int err)
{
    kn->flags |= D_EV_ERROR;
    kn->sdata = err;
}

static void host_unwatch(knote *kn)
{
    mh_kset *s = atomic_load(&g_set);
    if (kn->key && s)
        mh_kset_del(s, kn->key, kn->hkind, kn->htarget);
    kn->key = 0;
}

static int host_watch(knote *kn, int kind, int64_t target, uint32_t fflags)
{
    mh_kset *s = atomic_load(&g_set);
    if (!s)
        return 0;
    uint64_t key = g_next_key++;
    int64_t rc = mh_kset_add(s, key, kind, target, fflags);
    if (rc < 0)
        return (int)-rc;
    kn->key = key;
    kn->hkind = kind;
    kn->htarget = target;
    return 0;
}

static void no_detach(knote *kn) { (void)kn; }

static int never_touch(knote *kn, kev *k)
{
    kn->sfflags = k->fflags;
    kn->sdata = k->data;
    return 0;
}

static int never_process(knote *kn, kev *k)
{
    (void)kn;
    (void)k;
    return 0;
}

static int attach_error(knote *kn, int err)
{
    set_error(kn, err);
    return 0;
}

static int64_t lowat(const knote *kn) { return (kn->sfflags & D_NOTE_LOWAT) ? kn->sdata : 0; }

/** @brief A descriptor knote's state now: the guest file held in memory (the executable) is a regular file; other
 * descriptors ask the host. */
static int fd_state(knote *kn, mh_kstate *st)
{
    mac_fd *f = mac_fd_of(kn->ident);
    if (!f)
        return D_EBADF;
    if (f->mem) {
        memset(st, 0, sizeof *st);
        st->type = MH_KT_FILE;
        if (kn->filter == D_EVFILT_READ) {
            st->data = (int64_t)f->size - (int64_t)f->off;
            st->ready = st->data != 0;
        } else {
            st->data = 1;
            st->ready = true;
        }
        return 0;
    }
    int64_t rc = mh_kset_probe(atomic_load(&g_set), f->host, kn->filter == D_EVFILT_READ ? MH_K_READ : MH_K_WRITE,
                               lowat(kn), st);
    return rc < 0 ? (int)-rc : 0;
}

static bool fd_fires(knote *kn, mh_kstate *st)
{
    if (fd_state(kn, st) != 0)
        return false;
    if (st->eof)
        kn->flags |= D_EV_EOF;
    return st->ready;
}

static int rw_touch(knote *kn, kev *k)
{
    kn->sfflags = k->fflags;
    kn->sdata = k->data;
    mh_kstate st;
    return fd_fires(kn, &st);
}

static int rw_process(knote *kn, kev *k)
{
    mh_kstate st;
    if (!fd_fires(kn, &st))
        return 0;
    if (st.eof && st.error)
        kn->fflags = st.error;
    kn->seen = st.data;
    kn->seen_ready = true;
    fill(kn, k, st.data);
    return 1;
}

static bool rw_poll(knote *kn)
{
    mh_kstate st;
    bool ready = fd_fires(kn, &st);
    if (!(kn->flags & D_EV_CLEAR))
        return ready;
    bool edge = ready && (!kn->seen_ready || st.data > kn->seen);
    kn->seen = st.data;
    kn->seen_ready = ready;
    return edge;
}

static void host_activate(knote *kn, const mh_kev *e)
{
    (void)e;
    activate(kn);
}

static void rw_detach(knote *kn) { host_unwatch(kn); }

static int kqread_touch(knote *kn, kev *k)
{
    (void)k;
    return kn->child->count > 0;
}

static int kqread_process(knote *kn, kev *k)
{
    if (!kn->child->count)
        return 0;
    fill(kn, k, kn->child->count);
    return 1;
}

static void poll_kq(kq *q, int which);

static bool kqread_poll(knote *kn)
{
    poll_kq(kn->child, POLL_SYNC);
    return kn->child->count > 0;
}

static const filt f_kqread = { true, POLL_SYNC, NULL, no_detach, kqread_touch, kqread_process, kqread_poll, NULL };

static int kqread_attach(knote *kn, kq *child)
{
    kq *parent = kn->q;
    if (parent == child || kn->filter != D_EVFILT_READ)
        return attach_error(kn, D_EINVAL);
    if (parent->level > 0 && parent->level < child->level)
        return attach_error(kn, D_EINVAL);
    uint16_t plevel = parent->level == 0 ? 2 : parent->level;
    if (plevel < child->level + 1) {
        if (child->level + 1 > D_MAX_NESTED_KQ)
            return attach_error(kn, D_EINVAL);
        plevel = (uint16_t)(child->level + 1);
    }
    parent->level = plevel;
    if (child->level == 0)
        child->level = 1;
    kn->child = child;
    kn->f = &f_kqread;
    return child->count > 0;
}

static int rw_attach(knote *kn, kev *k)
{
    (void)k;
    mac_fd *f = mac_fd_of(kn->ident);
    if (f->kq)
        return kqread_attach(kn, f->kq);
    if (f->shm)
        return attach_error(kn, D_EINVAL);
    mh_kstate st;
    int err = fd_state(kn, &st);
    if (err)
        return attach_error(kn, err);
    if (!f->mem && (err = host_watch(kn, kn->filter == D_EVFILT_READ ? MH_K_READ : MH_K_WRITE, f->host, 0)) != 0)
        return attach_error(kn, err);
    if (st.eof)
        kn->flags |= D_EV_EOF;
    kn->seen = st.data;
    kn->seen_ready = st.ready;
    return st.ready;
}

static const filt f_rw = { true, POLL_SYNC, rw_attach, rw_detach, rw_touch, rw_process, rw_poll, host_activate };

static int vnode_attach(knote *kn, kev *k)
{
    (void)k;
    mac_fd *f = mac_fd_of(kn->ident);
    if (f->kq || f->shm)
        return attach_error(kn, D_EINVAL);
    if (f->mem)
        return 0;
    int err = host_watch(kn, MH_K_VNODE, f->host, kn->sfflags);
    return err ? attach_error(kn, err) : 0;
}

static void vnode_host(knote *kn, const mh_kev *e)
{
    if (kn->sfflags & e->fflags)
        kn->fflags |= kn->sfflags & e->fflags;
    if (kn->fflags)
        activate(kn);
}

static int vnode_touch(knote *kn, kev *k)
{
    kn->sfflags = k->fflags;
    return kn->fflags != 0;
}

static int vnode_process(knote *kn, kev *k)
{
    if (!kn->fflags)
        return 0;
    fill(kn, k, 0);
    return 1;
}

static const filt f_vnode = { true, 0, vnode_attach, rw_detach, vnode_touch, vnode_process, NULL, vnode_host };

static int proc_attach(knote *kn, kev *k)
{
    (void)k;
    if (kn->sfflags & (D_NOTE_TRACK | D_NOTE_TRACKERR | D_NOTE_CHILD))
        return attach_error(kn, D_ENOTSUP);
    int err = (int64_t)kn->ident > 0 && kn->ident <= 0x7fffffff ? host_watch(kn, MH_K_PROC, (int64_t)kn->ident, kn->sfflags)
                                                                : D_ESRCH;
    if (err)
        return attach_error(kn, err);
    kn->flags |= D_EV_CLEAR;
    kn->sdata = 0;
    return 0;
}

static void proc_host(knote *kn, const mh_kev *e)
{
    uint32_t event = e->fflags & ~(uint32_t)D_NOTE_PDATAMASK;
    if (kn->sfflags & event)
        kn->fflags |= event;
    if (event & D_NOTE_EXIT) {
        if (!(kn->sfflags & D_NOTE_REAP))
            kn->flags |= D_EV_EOF | D_EV_ONESHOT;
        kn->hook = 0;
        if (kn->sfflags & D_NOTE_EXITSTATUS) {
            kn->fflags |= D_NOTE_EXITSTATUS;
            kn->hook |= (uint64_t)e->data & D_NOTE_PDATAMASK;
        }
        if (kn->sfflags & D_NOTE_EXIT_DETAIL)
            kn->fflags |= D_NOTE_EXIT_DETAIL;
    }
    if (kn->fflags)
        activate(kn);
}

static int proc_touch(knote *kn, kev *k)
{
    kn->sfflags = k->fflags;
    return kn->fflags != 0;
}

static int proc_process(knote *kn, kev *k)
{
    if (!kn->fflags)
        return 0;
    fill(kn, k, (int64_t)kn->hook);
    kn->hook = 0;
    return 1;
}

static const filt f_proc = { false, 0, proc_attach, rw_detach, proc_touch, proc_process, NULL, proc_host };

static int sig_attach(knote *kn, kev *k)
{
    (void)k;
    kn->flags |= D_EV_CLEAR;
    kn->sdata = 0;
    kn->hook = 0;
    kn->seen = kn->ident > 0 && kn->ident < NSIG_MAC ? atomic_load(&g_sigcount[kn->ident]) : 0;
    return 0;
}

static bool sig_poll(knote *kn)
{
    if (kn->ident > 0 && kn->ident < NSIG_MAC) {
        uint32_t c = atomic_load(&g_sigcount[kn->ident]);
        kn->hook += (uint32_t)(c - (uint32_t)kn->seen);
        kn->seen = c;
    }
    return kn->hook != 0;
}

static int sig_touch(knote *kn, kev *k)
{
    (void)k;
    return sig_poll(kn);
}

static int sig_process(knote *kn, kev *k)
{
    sig_poll(kn);
    if (!kn->hook)
        return 0;
    fill(kn, k, (int64_t)kn->hook);
    kn->hook = 0;
    return 1;
}

static const filt f_signal = { false, POLL_ASYNC, sig_attach, no_detach, sig_touch, sig_process, sig_poll, NULL };

/** @brief A timer's parameters from a change as filt_timervalidate makes them: deadline (0 fires at once), leeway and
 * interval (0: no repeat) in mach_absolute_time units; EINVAL or ERANGE. */
static int timer_params(const kev *k, uint64_t *deadline, uint64_t *leeway, uint64_t *interval)
{
    uint64_t mult;
    bool abstime = false;
    switch (k->fflags & (D_NOTE_SECONDS | D_NOTE_USECONDS | D_NOTE_NSECONDS | D_NOTE_MACHTIME)) {
    case D_NOTE_SECONDS:
        mult = NSEC_PER_SEC;
        break;
    case D_NOTE_USECONDS:
        mult = 1000;
        break;
    case D_NOTE_NSECONDS:
        mult = 1;
        break;
    case D_NOTE_MACHTIME:
        mult = 0;
        abstime = true;
        break;
    case 0:
        mult = 1000000;
        break;
    default:
        return D_EINVAL;
    }
    *leeway = 0;
    if (k->fflags & D_NOTE_LEEWAY) {
        if (abstime) {
            *leeway = k->ext[1];
        } else {
            if (mult && k->ext[1] > UINT64_MAX / mult)
                return D_ERANGE;
            *leeway = ns_abs(k->ext[1] * mult);
        }
    }
    uint64_t now = now_abs();
    if (k->fflags & D_NOTE_ABSOLUTE) {
        if (abstime) {
            *deadline = (uint64_t)k->data;
        } else {
            if ((uint64_t)k->data > UINT64_MAX / mult)
                return D_ERANGE;
            uint64_t want = (uint64_t)k->data * mult;
            struct timeval tv;
            gettimeofday(&tv, NULL);
            uint64_t cal = (uint64_t)tv.tv_sec * NSEC_PER_SEC + (uint64_t)tv.tv_usec * 1000;
            *deadline = cal < want ? sat_add(now, ns_abs(want - cal)) : 0;
        }
        *interval = 0;
    } else if (k->data < 0) {
        *deadline = 0;
        *interval = 0;
    } else {
        uint64_t iv;
        if (abstime) {
            iv = (uint64_t)k->data;
        } else {
            if ((uint64_t)k->data > UINT64_MAX / mult)
                return D_ERANGE;
            iv = ns_abs((uint64_t)k->data * mult);
        }
        *deadline = sat_add(now, iv);
        *interval = iv;
    }
    return 0;
}

static bool timer_ready(const knote *kn) { return kn->deadline == 0 || kn->deadline <= now_abs(); }

static void timer_set(knote *kn, uint64_t deadline, uint64_t leeway, uint64_t interval)
{
    kn->deadline = deadline;
    kn->ext[0] = deadline;
    kn->ext[1] = leeway;
    kn->sdata = (int64_t)interval;
}

static int timer_arm(knote *kn)
{
    if (timer_ready(kn)) {
        kn->armed = false;
        kn->fired = true;
        return 1;
    }
    kn->armed = true;
    kn->fired = false;
    kick();
    return 0;
}

static int timer_attach(knote *kn, kev *k)
{
    uint64_t d, l, i;
    int err = timer_params(k, &d, &l, &i);
    if (err)
        return attach_error(kn, err);
    timer_set(kn, d, l, i);
    kn->flags |= D_EV_CLEAR;
    if (kn->sfflags & D_NOTE_ABSOLUTE)
        kn->flags |= D_EV_ONESHOT;
    return timer_arm(kn);
}

static int timer_touch(knote *kn, kev *k)
{
    if ((kn->sfflags ^ k->fflags) & D_NOTE_ABSOLUTE) {
        k->flags |= D_EV_ERROR;
        k->data = D_EINVAL;
        return 0;
    }
    uint64_t d, l, i;
    int err = timer_params(k, &d, &l, &i);
    if (err) {
        k->flags |= D_EV_ERROR;
        k->data = err;
        return 0;
    }
    timer_set(kn, d, l, i);
    kn->sfflags = k->fflags;
    return timer_arm(kn);
}

static bool timer_poll(knote *kn)
{
    if (kn->armed && !kn->fired && timer_ready(kn)) {
        kn->armed = false;
        kn->fired = true;
    }
    return kn->fired;
}

static int timer_process(knote *kn, kev *k)
{
    timer_poll(kn);
    if (!kn->fired)
        return 0;
    kn->fired = false;
    fill(kn, k, 1);
    k->ext[0] = 0;
    uint64_t interval = (uint64_t)kn->sdata;
    if (interval) {
        uint64_t now = now_abs(), first = kn->deadline, origin = first - interval;
        uint64_t fired = now > origin ? (now - origin) / interval : 1;
        if (!fired)
            fired = 1;
        k->data = (int64_t)fired;
        if (!(kn->flags & D_EV_ONESHOT)) {
            kn->deadline = sat_add(first, fired * interval);
            kn->ext[0] = kn->deadline;
            kn->armed = true;
            kick();
        }
    }
    return 1;
}

static const filt f_timer = { false, POLL_ASYNC, timer_attach, no_detach, timer_touch, timer_process, timer_poll, NULL };

static int user_attach(knote *kn, kev *k)
{
    (void)k;
    kn->hook = (kn->sfflags & D_NOTE_TRIGGER) ? 1 : 0;
    return (int)kn->hook;
}

static int user_touch(knote *kn, kev *k)
{
    uint32_t ffl = k->fflags & D_NOTE_FFLAGSMASK;
    switch (k->fflags & (uint32_t)D_NOTE_FFCTRLMASK) {
    case 0:
        break;
    case D_NOTE_FFAND:
        kn->sfflags &= ffl;
        break;
    case 0x80000000u:
        kn->sfflags |= ffl;
        break;
    default:
        kn->sfflags = ffl;
        break;
    }
    kn->sdata = k->data;
    if (k->fflags & D_NOTE_TRIGGER)
        kn->hook = 1;
    return (int)kn->hook;
}

static int user_process(knote *kn, kev *k)
{
    if (!kn->hook)
        return 0;
    fill(kn, k, kn->sdata);
    k->fflags = kn->sfflags;
    if (kn->flags & D_EV_CLEAR)
        kn->hook = 0;
    return 1;
}

static const filt f_user = { false, 0, user_attach, no_detach, user_touch, user_process, NULL, NULL };

/** @brief The name of the port holding the first message for a machport knote (a member's for a port set), 0 for
 * none; *gone when the name no longer denotes the receive right or set. */
static uint32_t port_ready(knote *kn, bool *gone)
{
    uint32_t name = (uint32_t)kn->ident, type = 0, seq = 0;
    mac_ipc_peeked pk;
    *gone = false;
    if (mac_ipc_type(name, &type) != MAC_KERN_SUCCESS || !(type & (MAC_TYPE_RECEIVE | MAC_TYPE_PORT_SET))) {
        *gone = true;
        return 0;
    }
    if (type & MAC_TYPE_RECEIVE)
        return mac_ipc_peek(name, &seq, &pk) == MAC_KERN_SUCCESS ? name : 0;
    uint32_t members[64], count = 0;
    if (mac_ipc_set_members(name, members, 64, &count) != MAC_KERN_SUCCESS)
        return 0;
    for (uint32_t i = 0; i < count && i < 64; i++) {
        seq = 0;
        if (mac_ipc_peek(members[i], &seq, &pk) == MAC_KERN_SUCCESS)
            return members[i];
    }
    return 0;
}

static int port_attach(knote *kn, kev *k)
{
    (void)k;
    uint32_t type = 0;
    kn->flags &= (uint16_t)~D_EV_EOF;
    kn->ext[3] = 0;
    if (mac_ipc_type((uint32_t)kn->ident, &type) != MAC_KERN_SUCCESS || (type & MAC_TYPE_DEAD_NAME))
        return attach_error(kn, D_ENOENT);
    if (!(type & (MAC_TYPE_PORT_SET | MAC_TYPE_RECEIVE)))
        return attach_error(kn, D_ENOTSUP);
    if (kn->sfflags & (D_MACH_RCV_MSG | D_MACH_RCV_SYNC_PEEK)) {
        rl_report_unknown(0x4b51504f52540000ull, "macos",
                          "EVFILT_MACHPORT with MACH_RCV_MSG (direct receive into the event) is not answered (ENOTSUP)");
        return attach_error(kn, D_ENOTSUP);
    }
    bool gone;
    kn->seen_ready = port_ready(kn, &gone) != 0;
    return kn->seen_ready;
}

static bool port_poll(knote *kn)
{
    bool gone;
    uint32_t r = port_ready(kn, &gone);
    if (gone && !(kn->flags & D_EV_EOF)) {
        kn->flags |= D_EV_EOF | D_EV_ONESHOT;
        return true;
    }
    if (kn->flags & D_EV_EOF)
        return true;
    if (!(kn->flags & D_EV_CLEAR))
        return r != 0;
    bool edge = r && !kn->seen_ready;
    kn->seen_ready = r != 0;
    return edge;
}

static int port_touch(knote *kn, kev *k)
{
    if ((kn->sfflags ^ k->fflags) & (D_MACH_RCV_MSG | D_MACH_RCV_SYNC_PEEK)) {
        k->flags |= D_EV_ERROR;
        k->data = D_EINVAL;
        return 0;
    }
    kn->sfflags = k->fflags;
    kn->ext[0] = k->ext[0];
    kn->ext[1] = k->ext[1];
    return port_poll(kn);
}

static int port_process(knote *kn, kev *k)
{
    bool gone;
    uint32_t r = port_ready(kn, &gone);
    if (gone && !(kn->flags & D_EV_EOF))
        kn->flags |= D_EV_EOF | D_EV_ONESHOT;
    fill(kn, k, 0);
    k->ext[3] = 0;
    if (kn->flags & D_EV_EOF)
        return 1;
    if (!r)
        return 0;
    kn->seen_ready = true;
    k->data = r;
    return 1;
}

static const filt f_port = { false, POLL_ASYNC, port_attach, no_detach, port_touch, port_process, port_poll, NULL };

static int sockonly_attach(knote *kn, kev *k)
{
    (void)k;
    mac_fd *f = mac_fd_of(kn->ident);
    mh_kstate st;
    if (f->kq || f->mem || f->shm || kn->filter == D_EVFILT_NW_CHANNEL)
        return attach_error(kn, D_EINVAL);
    int64_t rc = mh_kset_probe(atomic_load(&g_set), f->host, MH_K_READ, 0, &st);
    if (rc < 0 || st.type != MH_KT_SOCKET)
        return attach_error(kn, D_EINVAL);
    return 0;
}

static const filt f_sockonly = { true, 0, sockonly_attach, no_detach, never_touch, never_process, NULL, NULL };

static int quiet_attach(knote *kn, kev *k)
{
    (void)kn;
    (void)k;
    return 0;
}

static const filt f_quiet = { false, 0, quiet_attach, no_detach, never_touch, never_process, NULL, NULL };

static int notsup_attach(knote *kn, kev *k)
{
    (void)k;
    return attach_error(kn, kn->filter == D_EVFILT_AIO ? D_EPERM : D_ENOTSUP);
}

static const filt f_notsup = { false, 0, notsup_attach, no_detach, never_touch, never_process, NULL, NULL };

static const filt *filter_of(int16_t filter)
{
    switch (filter) {
    case D_EVFILT_READ:
    case D_EVFILT_WRITE:
        return &f_rw;
    case D_EVFILT_VNODE:
        return &f_vnode;
    case D_EVFILT_PROC:
        return &f_proc;
    case D_EVFILT_SIGNAL:
        return &f_signal;
    case D_EVFILT_TIMER:
        return &f_timer;
    case D_EVFILT_MACHPORT:
        return &f_port;
    case D_EVFILT_USER:
        return &f_user;
    case D_EVFILT_FS:
    case D_EVFILT_MEMORYSTATUS:
        return &f_quiet;
    case D_EVFILT_SOCK:
    case D_EVFILT_EXCEPT:
    case D_EVFILT_NW_CHANNEL:
        return &f_sockonly;
    default:
        return &f_notsup;
    }
}

static void poll_kq(kq *q, int which)
{
    for (knote *kn = q->head; kn; kn = kn->next)
        if (!(kn->status & (KN_QUEUED | KN_DISABLED | KN_SUPPRESSED)) && kn->f->poll &&
            (which == POLL_SYNC || kn->f->async == POLL_ASYNC) && kn->f->poll(kn))
            activate(kn);
}

static void unlink_knote(knote *kn)
{
    kq *q = kn->q;
    if (kn->prev)
        kn->prev->next = kn->next;
    else
        q->head = kn->next;
    if (kn->next)
        kn->next->prev = kn->prev;
    else
        q->tail = kn->prev;
    free(kn);
}

static void drop(knote *kn)
{
    if (kn->status & KN_SUPPRESSED)
        unsuppress_noqueue(kn);
    else
        dequeue(kn);
    if (!(kn->status & KN_VANISHED))
        kn->f->detach(kn);
    unlink_knote(kn);
}

static knote *find(kq *q, const kev *k)
{
    for (knote *kn = q->head; kn; kn = kn->next)
        if (kn->ident == k->ident && kn->filter == k->filter) {
            if (k->flags & D_EV_UDATA_SPECIFIC) {
                if ((kn->flags & D_EV_UDATA_SPECIFIC) && kn->udata == k->udata)
                    return kn;
            } else if (!(kn->flags & D_EV_UDATA_SPECIFIC)) {
                return kn;
            }
        }
    return NULL;
}

static void apply_touch(knote *kn, const kev *k, int result)
{
    if ((k->flags & D_EV_ENABLE) && (kn->status & KN_DISABLED)) {
        kn->status &= ~KN_DISABLED;
        unsuppress_noqueue(kn);
    }
    if (result)
        activate(kn);
    else
        enqueue(kn);
}

/** @brief kevent_register: applies change k to q; an error comes back in k as EV_ERROR with the errno in data. */
static void reg(kq *q, kev *k)
{
    int err = 0;
    if (!(k->filter < 0 && k->filter + D_EVFILT_SYSCOUNT >= 0)) {
        err = D_EINVAL;
        goto out;
    }
    if ((k->flags & D_EV_VANISHED) && (k->flags & (D_EV_ADD | D_EV_DISPATCH2)) != (D_EV_ADD | D_EV_DISPATCH2)) {
        err = D_EINVAL;
        goto out;
    }
    if (k->flags & D_EV_DELETE)
        k->flags &= (uint16_t)~D_EV_ADD;
    if (k->flags & D_EV_DISABLE)
        k->flags &= (uint16_t)~D_EV_ENABLE;
    const filt *f = filter_of(k->filter);
    knote *kn = find(q, k);
    if (!kn && !(k->flags & D_EV_ADD)) {
        err = D_ENOENT;
        goto out;
    }
    if (!kn) {
        if (f->isfd && !mac_fd_of(k->ident)) {
            err = D_EBADF;
            goto out;
        }
        kn = calloc(1, sizeof *kn);
        if (!kn) {
            err = D_ENOMEM;
            goto out;
        }
        kn->q = q;
        kn->f = f;
        kn->ident = k->ident;
        kn->filter = k->filter;
        kn->flags = k->flags;
        kn->udata = k->udata;
        kn->sfflags = k->fflags;
        kn->sdata = k->data;
        memcpy(kn->ext, k->ext, sizeof kn->ext);
        if (kn->flags & D_EV_VANISHED) {
            kn->flags &= (uint16_t)~D_EV_VANISHED;
            kn->status |= KN_REQVANISH;
        }
        if (kn->flags & D_EV_DISABLE)
            kn->status |= KN_DISABLED;
        kn->prev = q->tail;
        if (q->tail)
            q->tail->next = kn;
        else
            q->head = kn;
        q->tail = kn;
        int result = f->attach(kn, k);
        if (kn->flags & D_EV_ERROR) {
            err = (int)kn->sdata;
            unlink_knote(kn);
            goto out;
        }
        apply_touch(kn, k, result);
        goto out;
    }
    if (k->flags & D_EV_DELETE) {
        if (!(k->flags & D_EV_ENABLE) && (kn->flags & D_EV_DISPATCH2) == D_EV_DISPATCH2 && (kn->status & KN_DISABLED)) {
            kn->status |= KN_DEFERDELETE;
            err = D_EINPROGRESS;
            goto out;
        }
        drop(kn);
        goto out;
    }
    int result;
    if (kn->status & (KN_DEFERDELETE | KN_VANISHED))
        result = (k->flags & D_EV_ENABLE) ? 1 : 0;
    else
        result = kn->f->touch(kn, k);
    if (k->flags & D_EV_ERROR)
        return;
    if (!(kn->flags & D_EV_UDATA_SPECIFIC))
        kn->udata = k->udata;
    if ((k->flags & D_EV_DISABLE) && !(kn->status & KN_DISABLED)) {
        kn->status |= KN_DISABLED;
        dequeue(kn);
    }
    apply_touch(kn, k, result);
out:
    if (err) {
        k->flags |= D_EV_ERROR;
        k->data = err;
    }
}

static size_t kev_size(uint32_t mode) { return mode == MODE_KEV32 ? 32 : mode == MODE_KEV64 ? 48 : 72; }

static int copyin_kev(uint32_t mode, uint64_t at, kev *k)
{
    uint8_t b[72];
    if (!mac_copyin(b, at, kev_size(mode)))
        return D_EFAULT;
    memset(k, 0, sizeof *k);
    if (mode == MODE_QOS) {
        memcpy(k, b, 72);
    } else {
        memcpy(&k->ident, b, 8);
        memcpy(&k->filter, b + 8, 2);
        memcpy(&k->flags, b + 10, 2);
        memcpy(&k->fflags, b + 12, 4);
        memcpy(&k->data, b + 16, 8);
        memcpy(&k->udata, b + 24, 8);
        if (mode == MODE_KEV64)
            memcpy(k->ext, b + 32, 16);
    }
    k->flags &= (uint16_t)~D_EV_SYSFLAGS;
    return 0;
}

static int copyout_kev(uint32_t mode, uint64_t at, const kev *k)
{
    uint8_t b[72];
    memset(b, 0, sizeof b);
    if (mode == MODE_QOS) {
        memcpy(b, k, 72);
    } else {
        memcpy(b, &k->ident, 8);
        memcpy(b + 8, &k->filter, 2);
        memcpy(b + 10, &k->flags, 2);
        memcpy(b + 12, &k->fflags, 4);
        memcpy(b + 16, &k->data, 8);
        memcpy(b + 24, &k->udata, 8);
        if (mode == MODE_KEV64)
            memcpy(b + 32, k->ext, 16);
    }
    return mac_copyout(at, b, kev_size(mode)) ? 0 : D_EFAULT;
}

/** @brief kqueue_process: takes q's queued knotes in order into the event list at out (room for max); the count in
 * *n; 0 or EFAULT. */
static void take_host(void);

static int process(kq *q, uint32_t mode, uint64_t out, int max, int *n)
{
    int err = 0;
    take_host();
    poll_kq(q, POLL_SYNC);
    while (q->qhead && *n < max) {
        knote *kn = q->qhead;
        suppress(kn);
        kev k;
        memset(&k, 0, sizeof k);
        int res = 1;
        if (kn->status & (KN_DEFERDELETE | KN_VANISHED)) {
            k.filter = kn->filter;
            k.ident = kn->ident;
            k.flags = (uint16_t)(D_EV_DISPATCH2 | D_EV_ONESHOT |
                                 ((kn->status & KN_DEFERDELETE) ? D_EV_DELETE : D_EV_VANISHED));
            k.udata = kn->udata;
        } else {
            res = kn->f->process(kn, &k);
        }
        if (!res) {
            unsuppress(kn);
            continue;
        }
        bool dropping = false;
        if (k.flags & D_EV_ONESHOT) {
            if ((kn->flags & D_EV_DISPATCH2) == D_EV_DISPATCH2 && !(kn->status & KN_DEFERDELETE))
                kn->status |= KN_DEFERDELETE | KN_DISABLED;
            else
                dropping = true;
        } else if (kn->flags & D_EV_DISPATCH) {
            kn->status |= KN_DISABLED;
        } else if (!(kn->flags & D_EV_CLEAR)) {
            kn->status |= KN_ACTIVE;
        }
        if (dropping)
            drop(kn);
        err = copyout_kev(mode, out + (uint64_t)*n * kev_size(mode), &k);
        if (err)
            break;
        (*n)++;
    }
    while (q->shead)
        unsuppress(q->shead);
    return err;
}

static uint64_t next_timer(kq *q)
{
    uint64_t best = UINT64_MAX;
    for (knote *kn = q->head; kn; kn = kn->next) {
        if (kn->f == &f_timer && kn->armed && !kn->fired && !(kn->status & KN_DISABLED) && kn->deadline < best)
            best = kn->deadline;
        if (kn->child) {
            uint64_t c = next_timer(kn->child);
            if (c < best)
                best = c;
        }
    }
    return best;
}

/** @brief kqueue_scan: processes q, waiting until an event, the deadline (abs; 0 none) or immediate. */
static int scan(kq *q, uint32_t mode, uint64_t out, int max, bool immediate, uint64_t deadline, int *n)
{
    for (;;) {
        if (q->draining)
            return D_EBADF;
        int err = process(q, mode, out, max, n);
        if (err || *n || immediate)
            return err;
        if (mac_signal_ready())
            return D_EINTR;
        uint64_t now = now_abs();
        if (deadline && now >= deadline)
            return 0;
        uint64_t until = next_timer(q);
        if (deadline && deadline < until)
            until = deadline;
        int64_t ns = until == UINT64_MAX ? -1 : until <= now ? 0 : (int64_t)abs_ns(until - now);
        if (!atomic_load(&g_set) && (ns < 0 || ns > 10000000))
            ns = 10000000;
        if (ns == 0)
            continue;
        mac_cond_wait(&g_cond, &g_lock, ns);
    }
}

static knote *find_key(uint64_t key)
{
    for (kq *q = g_kqs; q; q = q->next)
        for (knote *kn = q->head; kn; kn = kn->next)
            if (kn->key == key)
                return kn;
    return NULL;
}

/** @brief Applies the changes the host has seen to their knotes (g_lock held). */
static void take_host(void)
{
    mh_kset *s = atomic_load(&g_set);
    if (!s)
        return;
    mh_kev ev[64];
    int64_t k;
    do {
        k = mh_kset_take(s, ev, 64);
        for (int64_t i = 0; i < k; i++) {
            knote *kn = find_key(ev[i].key);
            if (kn && kn->f->host)
                kn->f->host(kn, &ev[i]);
        }
    } while (k == 64);
}

static void poller(void *arg)
{
    mh_kset *s = arg;
    for (;;) {
        mac_lock_take(&g_lock);
        uint64_t until = UINT64_MAX, now = now_abs();
        for (kq *q = g_kqs; q; q = q->next) {
            uint64_t t = next_timer(q);
            if (t < until)
                until = t;
        }
        mac_lock_drop(&g_lock);
        mh_kset_wait(s, until == UINT64_MAX ? -1 : until <= now ? 0 : (int64_t)abs_ns(until - now));
        mac_lock_take(&g_lock);
        take_host();
        for (kq *q = g_kqs; q; q = q->next)
            poll_kq(q, POLL_ASYNC);
        wake_all();
        mac_lock_drop(&g_lock);
    }
}

static void ensure(void)
{
    if (g_ready)
        return;
    mac_cond_init(&g_cond);
    g_ready = true;
    mh_kset *s = mh_kset_new();
    if (s && mh_kthread(poller, s) != 0) {
        mh_kset_free(s);
        s = NULL;
    }
    atomic_store(&g_set, s);
    atomic_store(&g_used, true);
}

static int new_fd(void)
{
    for (int i = 0; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            memset(&mac.fds[i], 0, sizeof mac.fds[i]);
            mac.fds[i].used = true;
            mac.fds[i].host = -1;
            return i;
        }
    return -1;
}

static int do_kqueue(uint64_t guard, uint32_t guardflags, uint64_t r[2])
{
    mac_lock_take(&g_lock);
    ensure();
    kq *q = calloc(1, sizeof *q);
    int g = q ? new_fd() : -1;
    if (g < 0) {
        free(q);
        mac_lock_drop(&g_lock);
        return q ? D_EMFILE : D_ENOMEM;
    }
    q->guard = guard;
    q->guardflags = guardflags;
    q->next = g_kqs;
    g_kqs = q;
    mac.fds[g].kq = q;
    mac_lock_drop(&g_lock);
    r[0] = (uint64_t)g;
    return 0;
}

static void destroy(kq *q)
{
    q->draining = true;
    wake_all();
    while (q->users)
        mac_cond_wait(&g_cond, &g_lock, -1);
    for (kq *p = g_kqs; p; p = p->next) {
        knote *kn = p->head;
        while (kn) {
            knote *next = kn->next;
            if (kn->child == q)
                drop(kn);
            kn = next;
        }
    }
    while (q->head)
        drop(q->head);
    for (kq **pp = &g_kqs; *pp; pp = &(*pp)->next)
        if (*pp == q) {
            *pp = q->next;
            break;
        }
    free(q);
}

int mac_kevent_close(uint64_t fd)
{
    if (!atomic_load(&g_used))
        return 0;
    mac_lock_take(&g_lock);
    mac_fd *f = mac_fd_of(fd);
    if (f && f->kq && (f->kq->guardflags & D_GUARD_CLOSE)) {
        mac_lock_drop(&g_lock);
        rl_report_unknown(0x4b51475541524400ull, "macos",
                          "close of guarded kqueue %llu: EPERM without the EXC_GUARD exception the Mac raises",
                          (unsigned long long)fd);
        return D_EPERM;
    }
    for (kq *q = g_kqs; q; q = q->next) {
        knote *kn = q->head;
        while (kn) {
            knote *next = kn->next;
            if (kn->f->isfd && kn->ident == fd && !(kn->status & KN_VANISHED)) {
                if (kn->status & KN_REQVANISH) {
                    kn->status |= KN_VANISHED;
                    kn->f->detach(kn);
                    activate(kn);
                } else {
                    drop(kn);
                }
            }
            kn = next;
        }
    }
    if (f && f->kq) {
        kq *q = f->kq;
        f->kq = NULL;
        bool shared = false;
        for (int i = 0; i < MAC_FDS; i++)
            shared |= mac.fds[i].used && mac.fds[i].kq == q;
        if (!shared)
            destroy(q);
    }
    mac_lock_drop(&g_lock);
    return 0;
}

void mac_kevent_signal(int sig)
{
    if (sig > 0 && sig < NSIG_MAC && atomic_load(&g_used)) {
        atomic_fetch_add(&g_sigcount[sig], 1);
        kick();
    }
}

void mac_kevent_port(void)
{
    if (atomic_load(&g_used)) {
        kick();
    }
}

void mac_kevent_kick(void)
{
    if (atomic_load(&g_used))
        kick();
}

/** @brief kevent_internal for a kqueue descriptor: registers nchanges changes from changelist, writes errors and
 * receipts, then scans unless an error, an output or KEVENT_FLAG_ERROR_EVENTS says not to. */
static int run(uint64_t fd, uint32_t mode, uint64_t changelist, int nchanges, uint64_t eventlist, int nevents,
               uint32_t flags, bool timed, uint64_t deadline, uint64_t r[2])
{
    mac_lock_take(&g_lock);
    mac_fd *f = mac_fd_of(fd);
    kq *q = f ? f->kq : NULL;
    if (!q) {
        mac_lock_drop(&g_lock);
        return D_EBADF;
    }
    if (!q->mode)
        q->mode = mode;
    if ((mode == MODE_KEV32) != (q->mode == MODE_KEV32)) {
        mac_lock_drop(&g_lock);
        return D_EINVAL;
    }
    q->users++;
    int err = 0, n = 0;
    while (nchanges > 0 && !err) {
        kev k;
        err = copyin_kev(mode, changelist, &k);
        if (err)
            break;
        changelist += kev_size(mode);
        reg(q, &k);
        if (n < nevents && (k.flags & (D_EV_ERROR | D_EV_RECEIPT))) {
            if (!(k.flags & D_EV_ERROR)) {
                k.flags |= D_EV_ERROR;
                k.data = 0;
            }
            err = copyout_kev(mode, eventlist + (uint64_t)n * kev_size(mode), &k);
            if (!err)
                n++;
        } else if (k.flags & D_EV_ERROR) {
            err = (int)k.data;
        }
        nchanges--;
    }
    if (!(flags & D_KEVENT_FLAG_ERROR_EVENTS) && nevents > 0 && n == 0 && !err)
        err = scan(q, mode, eventlist, nevents, (flags & D_KEVENT_FLAG_IMMEDIATE) != 0, timed ? deadline : 0, &n);
    q->users--;
    if (q->draining)
        wake_all();
    mac_lock_drop(&g_lock);
    r[0] = (uint64_t)n;
    return err;
}

static int workq_unanswered(uint32_t nr)
{
    rl_report_unknown(0x4b51574f524b5100ull | nr, "macos",
                      "kevent call %u on the workqueue's kqueue (KEVENT_FLAG_WORKQ) is not answered (ENOTSUP)", nr);
    return D_ENOTSUP;
}

static int legacy(const uint64_t a[8], uint32_t flags, uint64_t timeout, uint64_t r[2])
{
    if (flags & D_KEVENT_FLAG_WORKQ)
        return workq_unanswered(flags & D_KEVENT_FLAG_LEGACY32 ? 363 : 369);
    uint64_t deadline = 0;
    bool timed = false;
    if (timeout && !(flags & D_KEVENT_FLAG_IMMEDIATE)) {
        int64_t ts[2];
        if (!mac_copyin(ts, timeout, 16))
            return D_EFAULT;
        if (ts[0] < 0 || ts[1] < 0 || ts[1] >= (int64_t)NSEC_PER_SEC)
            return D_EINVAL;
        uint64_t ns = (uint64_t)ts[0] > UINT64_MAX / NSEC_PER_SEC ? UINT64_MAX
                                                                   : sat_add((uint64_t)ts[0] * NSEC_PER_SEC, (uint64_t)ts[1]);
        deadline = sat_add(now_abs(), ns_abs(ns));
        if (!deadline)
            deadline = 1;
        timed = true;
    }
    uint32_t mode = (flags & D_KEVENT_FLAG_LEGACY32) ? MODE_KEV32 : MODE_KEV64;
    return run(a[0], mode, a[1], (int)a[2], a[3], (int)a[4], flags, timed, deadline, r);
}

int mac_sys_b_kevent(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    (void)c;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 362:
        return do_kqueue(0, 0, r);
    case 443: {
        uint32_t gf = (uint32_t)a[1];
        if ((gf & D_GUARD_DUP) != D_GUARD_DUP || (gf & ~(uint32_t)D_GUARD_ALL))
            return D_EINVAL;
        uint64_t guard;
        if (!mac_copyin(&guard, a[0], 8))
            return D_EFAULT;
        if (!guard)
            return D_EINVAL;
        return do_kqueue(guard, gf, r);
    }
    case 363:
        return legacy(a, D_KEVENT_FLAG_LEGACY32, a[5], r);
    case 369: {
        uint32_t flags = (uint32_t)a[5];
        if (flags & D_KEVENT_ID_FLAG_USER)
            return D_EINVAL;
        return legacy(a, (flags & D_KEVENT_FLAG_USER) | D_KEVENT_FLAG_LEGACY64, a[6], r);
    }
    case 374: {
        uint32_t flags = (uint32_t)a[7] & D_KEVENT_FLAG_USER;
        if (flags & D_KEVENT_ID_FLAG_USER)
            return D_EINVAL;
        if (a[5] && a[6]) {
            uint64_t avail;
            if (!mac_copyin(&avail, a[6], 8))
                return D_EFAULT;
        }
        if (flags & D_KEVENT_FLAG_WORKQ) {
            if (!(flags & D_KEVENT_FLAG_ERROR_EVENTS) && (int)a[4] > 0)
                return D_EINVAL;
            if ((int)a[2] <= 0) {
                r[0] = 0;
                return 0;
            }
            return workq_unanswered(374);
        }
        return run(a[0], MODE_QOS, a[1], (int)a[2], a[3], (int)a[4], flags, false, 0, r);
    }
    default:
        return D_ENOSYS;
    }
    /// coverage:end
}

bool mac_kevent_is_kq(const mac_fd *f) { return f && f->kq; }
