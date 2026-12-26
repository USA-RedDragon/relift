/**
 * @file sys_b_kworkloop.c
 * @brief The kqueues that are not descriptors, as xnu-12377's bsd/kern/kern_event.c keeps them: the process's
 * workqueue kqueue (kqworkq, reached with KEVENT_FLAG_WORKQ) and workloops (kqworkloop, dynamic kqueues found by a
 * 64-bit id), with kevent_id (375), kqueue_workloop_ctl (530) and EVFILT_WORKLOOP, and the delivery of their events to
 * workqueue threads.
 *
 * A workloop exists while something holds it: a knote, a call in progress, a thread request, or the parameters
 * kqueue_workloop_ctl gave it until KQ_WORKLOOP_DESTROY releases them; kevent_id makes one when the flags allow and
 * the call's own hold ends with it. The workqueue kqueue sorts its knotes into QoS buckets 1 to 6 by their priority,
 * and one with no QoS into the event manager's bucket 7; a workloop takes the QoS of its enabled knotes.
 *
 * When a knote of these kqueues is queued and no thread serves it, its request (one per bucket, or the workloop's one)
 * goes to the workqueue (sys_b_workq.c), which starts a worker for it: the worker enters the registered workqueue start
 * with WQ_FLAG_THREAD_KEVENT (and WORKLOOP, or EVENT_MANAGER for bucket 7) and up to 16 kevent_qos_s events written
 * just below its pthread, a workloop's id in the 8 bytes below them, the list in the fourth argument register and its
 * count in the sixth (read on Mac14,3, macOS 26.4.1 with lldb at _pthread_wqthread: x3 the pthread less 1152, x5 1,
 * flags 0x2d4003 for a utility pipe source on the workqueue kqueue and 0x6d4004 for a workloop; the same layout for
 * x86_64 under Rosetta, read from the pthread's stack). Delivered knotes stay suppressed while the thread is bound.
 * WQOPS_THREAD_KEVENT_RETURN or WORKLOOP_RETURN applies the thread's changes, puts suppressed knotes back, and gives it
 * the next events at once; with none left the request is unbound and the thread parks.
 *
 * EVFILT_WORKLOOP: one NOTE_WL_THREAD_REQUEST knote per workloop (its id as ident), fired by attach and touch and
 * consumed by delivery; NOTE_WL_SYNC_WAIT knotes block their registering thread in kevent_id until a NOTE_WL_SYNC_WAKE
 * touch or their deletion; the debounce word (ESTALE, NOTE_WL_IGNORE_ESTALE), NOTE_WL_DISCOVER_OWNER (EOWNERDEAD for a
 * name that is no thread) and NOTE_WL_END_OWNERSHIP, with no thread requested for a workloop that has an owner.
 * NOTE_WL_SYNC_IPC answers ENOENT, as xnu does for a port with no synchronous IPC chain in flight: the Mach layer keeps
 * no such links.
 */
#include "bsync.h"
#include "kq_priv.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <string.h>

enum {
    D_NOTE_WL_THREAD_REQUEST = 0x1,
    D_NOTE_WL_SYNC_WAIT = 0x4,
    D_NOTE_WL_SYNC_WAKE = 0x8,
    D_NOTE_WL_UPDATE_QOS = 0x10,
    D_NOTE_WL_END_OWNERSHIP = 0x20,
    D_NOTE_WL_DISCOVER_OWNER = 0x80,
    D_NOTE_WL_IGNORE_ESTALE = 0x100,
    D_NOTE_WL_UPDATES_MASK = 0x1f0,
    D_KQ_WORKLOOP_CREATE = 1,
    D_KQ_WORKLOOP_DESTROY = 2,
    D_KQWL_SCHED_PRI = 0x1,
    D_KQWL_SCHED_POL = 0x2,
    D_KQWL_CPU_PERCENT = 0x4,
    D_KQWL_WORK_INTERVAL = 0x8,
    D_KQWL_BOUND_THREAD = 0x10,
    D_POLICY_TIMESHARE = 1,
    D_POLICY_RR = 2,
    D_POLICY_FIFO = 4,
    D_PARAMS_SIZE = 36,
    D_WQ_FLAG_THREAD_PRIO_QOS = 0x4000,
    D_WQ_FLAG_THREAD_OVERCOMMIT = 0x10000,
    D_WQ_FLAG_THREAD_KEVENT = 0x80000,
    D_WQ_FLAG_THREAD_EVENT_MANAGER = 0x100000,
    D_WQ_FLAG_THREAD_WORKLOOP = 0x400000,
    D_WQ_FLAG_THREAD_OUTSIDEQOS = 0x800000,
    D_WORKQ_THREAD_QOS_MANAGER = 8,
    D_PP_EVENT_MANAGER = 0x02000000,
    TRP_PRIORITY = 0x1,
    TRP_POLICY = 0x2,
    TRP_CPUPERCENT = 0x4,
    TRP_BOUND = 0x8,
    TRP_RELEASED = 0x80,
    WL_ATTACH = 0,
    WL_TOUCH = 1,
    WL_DROP = 2,
    KEV_QOS_SIZE = 72,
};

#define D_NOTE_WL_SYNC_IPC 0x80000000u
#define D_NOTE_WL_COMMANDS_MASK 0x8000000fu
#define D_PP_OVERCOMMIT 0x80000000u

static kq *g_kqwq;
static bool g_any;
static _Thread_local knote *t_wait;

void kq_hold(kq *q, int delta) { q->refs = (uint32_t)((int64_t)q->refs + delta); }

static int32_t normalize(int32_t pp)
{
    uint32_t p = (uint32_t)pp;
    if (p & D_PP_EVENT_MANAGER)
        return D_PP_EVENT_MANAGER;
    if (!mac_pp_qos(p))
        return 0;
    int relpri = (int)(int8_t)(p & 0xff) + 1;
    if (relpri > 0 || relpri < -15)
        p |= 0xff;
    return (int32_t)(p & (D_PP_OVERCOMMIT | 0x04000000u | 0x3fff00u | 0xffu));
}

void kq_knote_qos(kq *q, knote *kn, int32_t pp)
{
    kn->qos = 0;
    kn->qidx = 0;
    if (q->type == KQ_WQ) {
        kn->qidx = (uint8_t)mac_pp_qos((uint32_t)pp);
        if (!kn->qidx) {
            kn->qidx = KQWQ_MANAGER;
            kn->qos = D_PP_EVENT_MANAGER;
        } else {
            kn->qos = normalize(pp);
        }
    } else if (q->type == KQ_WL) {
        kn->qos = normalize(pp);
        kn->qidx = (uint8_t)mac_pp_qos((uint32_t)kn->qos);
    }
}

int32_t kq_out_qos(const knote *kn)
{
    if (kn->q->type == KQ_FILE)
        return 0;
    if (kn->q->type == KQ_WQ && kn->qidx == KQWQ_MANAGER)
        return D_PP_EVENT_MANAGER;
    uint32_t over = (uint32_t)kn->qos & D_PP_OVERCOMMIT;
    if (!kn->qidx)
        return (int32_t)over;
    return (int32_t)((1u << (kn->qidx + 7)) | 0xffu | over);
}

bool kq_bad_qos(const kq *q, const knote *kn, const kev *k)
{
    if (q->type != KQ_WL || (k->flags & (D_EV_DISABLE | D_EV_DELETE)))
        return false;
    return !mac_pp_qos((uint32_t)(kn ? kn->qos : k->qos));
}

/** @brief A thread's identity from its Mach thread object (the main thread's object 0 is not "none"). */
static uint64_t thread_key(uint64_t object) { return object ? object : UINT64_MAX; }

/** @brief The calling thread's identity. */
static uint64_t self_object(void)
{
    mac_bthread *b = mac_bthread_self();
    return thread_key(b ? b->object : 0);
}

static uint8_t wakeup_qos(const kq *q)
{
    uint8_t m = 0;
    for (const knote *kn = q->qhead; kn; kn = kn->qnext)
        if (kn->qidx > m)
            m = kn->qidx;
    return m;
}

static void initiate(mac_kreq *r, uint8_t prio)
{
    r->prio = prio;
    if (!mac_workq_post(r))
        return;
    r->state = KR_REQUESTED;
    if (r->workloop)
        kq_hold(r->q, 1);
    kq_redrive();
}

/** @brief Asks for a thread for idle request r when its kqueue has queued events for it (and a workloop no owner). */
static void kick(mac_kreq *r)
{
    kq *q = r->q;
    if (r->state != KR_IDLE)
        return;
    if (!r->workloop) {
        for (knote *kn = q->qhead; kn; kn = kn->qnext)
            if (kn->qidx == r->bucket) {
                initiate(r, r->bucket);
                return;
            }
        return;
    }
    uint8_t w = wakeup_qos(q);
    if (q->owner || !w)
        return;
    r->overcommit = q->overcommit;
    initiate(r, w > q->tr_qos ? w : q->tr_qos);
}

void kq_wakeup(knote *kn)
{
    kq *q = kn->q;
    kick(q->type == KQ_WQ ? &q->req[kn->qidx] : &q->req[0]);
}

/** @brief Puts the knotes r's thread was given back from suppression (xnu's acknowledge of events). */
static void acknowledge(mac_kreq *r)
{
    knote *kn = r->q->shead;
    while (kn) {
        knote *next = kn->qnext;
        if (r->workloop || kn->qidx == r->bucket)
            kq_unsuppress(kn);
        kn = next;
    }
}

/** @brief The upcall flags a worker bound to r gets: on a return with more events (again) the event manager's carry
 * no QoS, as xnu's workq_thread_return builds them. */
static uint32_t upcall_of(const mac_kreq *r, bool again)
{
    uint32_t f = D_WQ_FLAG_THREAD_KEVENT;
    if (r->workloop)
        f |= D_WQ_FLAG_THREAD_WORKLOOP;
    if (r->manager)
        return f | D_WQ_FLAG_THREAD_EVENT_MANAGER | (again ? 0 : D_WQ_FLAG_THREAD_PRIO_QOS | D_WORKQ_THREAD_QOS_MANAGER);
    if (r->overcommit)
        f |= D_WQ_FLAG_THREAD_OVERCOMMIT;
    if (r->workloop && (r->q->trp & TRP_PRIORITY))
        return f | D_WQ_FLAG_THREAD_OUTSIDEQOS;
    return f | D_WQ_FLAG_THREAD_PRIO_QOS | r->prio;
}

/** @brief Writes the events r serves now to the list below self (and a workloop's id below the list). */
static int deliver(mac_kreq *r, uint64_t self, int *n)
{
    uint64_t list = self - KQ_LIST_LEN * KEV_QOS_SIZE;
    acknowledge(r);
    int err = kq_process(r->q, MODE_QOS, list, KQ_LIST_LEN, n, r->workloop ? -1 : r->bucket, true);
    if (!err && r->workloop && !mac_copyout(list - 8, &r->q->id, 8))
        err = D_EFAULT;
    return err;
}

static void unbind_locked(mac_kreq *r)
{
    acknowledge(r);
    r->state = KR_IDLE;
    r->thread = 0;
    if (r->workloop)
        kq_hold(r->q, -1);
    kick(r);
}

int64_t mac_kevent_bind(mac_kreq *r, uint64_t thread, uint64_t self, uint32_t *upcall)
{
    kq_lock();
    r->state = KR_BOUND;
    r->thread = thread;
    int n = 0;
    if (deliver(r, self, &n) != 0)
        n = 0;
    *upcall = upcall_of(r, false);
    kq_unlock();
    return n;
}

int mac_kevent_return(mac_kreq *r, uint64_t changes, int64_t n, uint64_t self, int64_t *out, uint32_t *upcall)
{
    kq_lock();
    kq *q = r->q;
    uint64_t list = self - KQ_LIST_LEN * KEV_QOS_SIZE;
    int err = 0, nout = 0;
    while (n > 0 && !err) {
        kev k;
        err = kq_copyin(MODE_QOS, changes, &k);
        if (err)
            break;
        changes += KEV_QOS_SIZE;
        kq_reg(q, &k);
        if (kq_take_wait()) {
            k.flags |= D_EV_ERROR;
            k.data = D_ENOTSUP;
        }
        if (nout < KQ_LIST_LEN && (k.flags & (D_EV_ERROR | D_EV_RECEIPT))) {
            if (!(k.flags & D_EV_ERROR)) {
                k.flags |= D_EV_ERROR;
                k.data = 0;
            }
            err = kq_copyout(MODE_QOS, list + (uint64_t)nout * KEV_QOS_SIZE, &k);
            if (!err)
                nout++;
        } else if (k.flags & D_EV_ERROR) {
            err = (int)k.data;
        }
        n--;
    }
    if (!err && !nout)
        err = deliver(r, self, &nout);
    else if (!err && r->workloop && !mac_copyout(list - 8, &q->id, 8))
        err = D_EFAULT;
    *out = 0;
    if (!err) {
        *out = nout;
        *upcall = upcall_of(r, true);
        if (!nout)
            unbind_locked(r);
    }
    kq_unlock();
    return err;
}

void mac_kevent_unbind(mac_kreq *r)
{
    kq_lock();
    unbind_locked(r);
    kq_unlock();
}

void mac_kevent_workq_reset(void)
{
    if (!g_any)
        return;
    kq_lock();
    for (kq *q = kq_list; q; q = q->next)
        for (int i = 0; i <= KQWQ_BUCKETS; i++)
            if (q->type != KQ_FILE && q->req[i].state != KR_IDLE) {
                if (q->req[i].workloop)
                    kq_hold(q, -1);
                q->req[i].state = KR_IDLE;
                q->req[i].thread = 0;
            }
    kq_unlock();
}

knote *kq_take_wait(void)
{
    knote *kn = t_wait;
    t_wait = NULL;
    return kn;
}

void kq_wake_waiter(knote *kn)
{
    if (kn->wait) {
        kn->wait->woken = true;
        kn->wait = NULL;
        kq_wake_all();
    }
}

static int wait_prepare(knote *kn, kev *k)
{
    uint64_t me = self_object();
    if (!kn->wthread) {
        kn->wthread = me;
    } else if (kn->wthread != me) {
        k->flags |= D_EV_ERROR;
        k->data = D_EXDEV;
        return 0;
    }
    t_wait = kn;
    return 0;
}

/** @brief filt_wlupdate: the debounce word, the owner it names or ends, the thread request's QoS, and the wake of a
 * waiter; 0, ESTALE, EFAULT or EOWNERDEAD. */
static int wl_update(kq *q, knote *kn, kev *k, uint8_t qidx, int op)
{
    int err = 0;
    uint64_t cur = q->owner, nw = cur;
    if (k->ext[1]) {
        uint64_t v = 0, want = k->ext[3], mask = k->ext[2];
        if (!mac_copyin(&v, k->ext[1], 8))
            return D_EFAULT;
        k->ext[3] = v;
        if ((v & mask) != (want & mask)) {
            err = D_ESTALE;
        } else if (k->fflags & D_NOTE_WL_DISCOVER_OWNER) {
            uint32_t name = (uint32_t)v & ~3u;
            if (name) {
                uint64_t o = 0;
                if (mac_ipc_kobject(name | 3u, &o) != MAC_KO_THREAD)
                    return D_EOWNERDEAD;
                nw = thread_key(o);
            }
        }
    }
    if ((k->fflags & D_NOTE_WL_END_OWNERSHIP) && nw == self_object())
        nw = 0;
    bool wake = false;
    if (!err) {
        if ((k->fflags & D_NOTE_WL_THREAD_REQUEST) && (k->flags & D_EV_DELETE))
            q->tr_qos = 0;
        else if (qidx)
            q->tr_qos = qidx;
        if (op == WL_TOUCH) {
            kn->sfflags = (kn->sfflags & ~(uint32_t)D_NOTE_WL_UPDATES_MASK) | k->fflags;
            wake = (k->fflags & D_NOTE_WL_SYNC_WAKE) != 0;
        } else if (op == WL_DROP && (kn->sfflags & (D_NOTE_WL_SYNC_WAIT | D_NOTE_WL_SYNC_WAKE)) == D_NOTE_WL_SYNC_WAIT) {
            kn->sfflags |= D_NOTE_WL_SYNC_WAKE;
            wake = true;
        }
    }
    if (nw && q->req[0].state == KR_BOUND && q->req[0].thread == nw)
        nw = 0;
    if (nw != cur) {
        q->owner = nw;
        if (!nw)
            kick(&q->req[0]);
    }
    if (wake)
        kq_wake_waiter(kn);
    return err;
}

static void remember(knote *kn, const kev *k, int err)
{
    kn->fflags = k->fflags;
    kn->sdata = err;
    memcpy(kn->ext, k->ext, sizeof kn->ext);
}

/** @brief NOTE_WL_SYNC_IPC: the debounce word, then ENOENT (no port here has a synchronous IPC chain in flight). */
static int sync_ipc(knote *kn, kev *k, int op)
{
    if (op != WL_ATTACH && !k->ext[1])
        return 0;
    if (k->ext[1]) {
        uint64_t v = 0, want = k->ext[3], mask = k->ext[2];
        if (!mac_copyin(&v, k->ext[1], 8))
            return D_EFAULT;
        k->ext[3] = v;
        kn->ext[3] = v;
        if ((v & mask) != (want & mask))
            return D_ESTALE;
    }
    return op == WL_ATTACH ? D_ENOENT : 0;
}

static int wl_attach(knote *kn, kev *k)
{
    kq *q = kn->q;
    int err = 0;
    uint8_t qidx = 0;
    uint32_t cmd = kn->sfflags & D_NOTE_WL_COMMANDS_MASK;
    if (q->type != KQ_WL) {
        err = D_ENOTSUP;
    } else if (cmd == D_NOTE_WL_THREAD_REQUEST) {
        if (kn->ident != q->id)
            err = D_EINVAL;
        else if (!(qidx = (uint8_t)mac_pp_qos((uint32_t)kn->qos)))
            err = D_ERANGE;
        else if (q->tr_qos)
            err = D_EALREADY;
    } else if (cmd == D_NOTE_WL_SYNC_WAIT || cmd == D_NOTE_WL_SYNC_WAKE) {
        if (kn->ident == q->id || !(kn->flags & D_EV_DISABLE) || (kn->sfflags & D_NOTE_WL_END_OWNERSHIP))
            err = D_EINVAL;
    } else if (cmd == D_NOTE_WL_SYNC_IPC) {
        if (!(kn->flags & D_EV_DISABLE) || (kn->sfflags & (D_NOTE_WL_UPDATE_QOS | D_NOTE_WL_DISCOVER_OWNER)))
            err = D_EINVAL;
    } else {
        err = D_EINVAL;
    }
    if (!err)
        err = cmd == D_NOTE_WL_SYNC_IPC ? sync_ipc(kn, k, WL_ATTACH) : wl_update(q, kn, k, qidx, WL_ATTACH);
    if (err) {
        if (err == D_ESTALE && (kn->sfflags & D_NOTE_WL_IGNORE_ESTALE))
            err = 0;
        kn->flags |= D_EV_ERROR;
        kn->sdata = err;
        return 0;
    }
    if (cmd == D_NOTE_WL_SYNC_WAIT)
        return wait_prepare(kn, k);
    if (cmd == D_NOTE_WL_THREAD_REQUEST) {
        kn->flags |= D_EV_CLEAR;
        return 1;
    }
    return 0;
}

/** @brief filt_wlvalidate_kev_flags: whether change k may update or delete knote kn; the new thread request QoS. */
static int wl_validate(const knote *kn, const kev *k, uint8_t *qidx)
{
    uint32_t want = k->fflags & D_NOTE_WL_COMMANDS_MASK, had = kn->sfflags & D_NOTE_WL_COMMANDS_MASK;
    if ((k->fflags & D_NOTE_WL_DISCOVER_OWNER) && (k->flags & D_EV_DELETE))
        return D_EINVAL;
    if (k->fflags & D_NOTE_WL_UPDATE_QOS) {
        if ((k->flags & D_EV_DELETE) || had != D_NOTE_WL_THREAD_REQUEST)
            return D_EINVAL;
        uint8_t qi = (uint8_t)mac_pp_qos((uint32_t)k->qos);
        if (!qi)
            return D_ERANGE;
        if (qidx)
            *qidx = qi;
    }
    switch (want) {
    case D_NOTE_WL_THREAD_REQUEST:
        return had == D_NOTE_WL_THREAD_REQUEST ? 0 : D_EINVAL;
    case D_NOTE_WL_SYNC_WAIT:
    case D_NOTE_WL_SYNC_WAKE:
        if (want == D_NOTE_WL_SYNC_WAIT && (k->fflags & D_NOTE_WL_END_OWNERSHIP))
            return D_EINVAL;
        if (!(had & (D_NOTE_WL_SYNC_WAIT | D_NOTE_WL_SYNC_WAKE)))
            return D_EINVAL;
        return (k->flags & (D_EV_ENABLE | D_EV_DELETE)) == D_EV_ENABLE ? D_EINVAL : 0;
    case D_NOTE_WL_SYNC_IPC:
        if (had != D_NOTE_WL_SYNC_IPC)
            return D_EINVAL;
        return (k->flags & (D_EV_ENABLE | D_EV_DELETE)) == D_EV_ENABLE ? D_EINVAL : 0;
    default:
        return D_EINVAL;
    }
}

static int wl_touch(knote *kn, kev *k)
{
    uint8_t qidx = 0;
    uint32_t cmd = k->fflags & D_NOTE_WL_COMMANDS_MASK;
    int err = wl_validate(kn, k, &qidx);
    if (!err) {
        if (cmd == D_NOTE_WL_SYNC_IPC) {
            err = sync_ipc(kn, k, WL_TOUCH);
        } else {
            err = wl_update(kn->q, kn, k, qidx, WL_TOUCH);
            remember(kn, k, err);
        }
    }
    if (err) {
        if (!(err == D_ESTALE && (k->fflags & D_NOTE_WL_IGNORE_ESTALE))) {
            k->flags |= D_EV_ERROR;
            k->data = err;
        }
        return 0;
    }
    if (cmd == D_NOTE_WL_SYNC_WAIT && !(kn->sfflags & D_NOTE_WL_SYNC_WAKE))
        return wait_prepare(kn, k);
    return cmd == D_NOTE_WL_THREAD_REQUEST;
}

static bool wl_allow_drop(knote *kn, kev *k)
{
    int err = wl_validate(kn, k, NULL);
    if (!err) {
        if ((k->fflags & D_NOTE_WL_COMMANDS_MASK) == D_NOTE_WL_SYNC_IPC) {
            err = sync_ipc(kn, k, WL_DROP);
        } else {
            err = wl_update(kn->q, kn, k, 0, WL_DROP);
            remember(kn, k, err);
        }
    }
    if (err) {
        if (!(err == D_ESTALE && (k->fflags & D_NOTE_WL_IGNORE_ESTALE))) {
            k->flags |= D_EV_ERROR;
            k->data = err;
        }
        return false;
    }
    return true;
}

static int wl_process(knote *kn, kev *k)
{
    if (!(kn->sfflags & D_NOTE_WL_THREAD_REQUEST))
        return 0;
    if (kn->q->owner) {
        kn->status |= KN_ACTIVE;
        return 0;
    }
    kq_fill(kn, k, 0);
    k->fflags = kn->sfflags;
    return 1;
}

static void wl_detach(knote *kn) { kq_wake_waiter(kn); }

const filt kq_f_workloop = { false, 0, wl_attach, wl_detach, wl_touch, wl_process, NULL, NULL, wl_allow_drop };

/** @brief kqworkloop_get_or_create: the live workloop id, made unless MUST_EXIST; EINVAL, EEXIST or ENOENT. */
static kq *workloop(uint64_t id, uint32_t flags, int *err)
{
    *err = 0;
    if (id == 0 || id == UINT64_MAX) {
        *err = D_EINVAL;
        return NULL;
    }
    for (kq *q = kq_list; q; q = q->next)
        if (q->type == KQ_WL && q->id == id && q->refs) {
            if (flags & D_KEVENT_FLAG_MUST_NOT_EXIST) {
                *err = D_EEXIST;
                return NULL;
            }
            return q;
        }
    if (flags & D_KEVENT_FLAG_MUST_EXIST) {
        *err = D_ENOENT;
        return NULL;
    }
    kq *q = calloc(1, sizeof *q);
    if (!q) {
        *err = D_ENOMEM;
        return NULL;
    }
    q->type = KQ_WL;
    q->mode = MODE_QOS;
    q->id = id;
    q->req[0].q = q;
    q->req[0].workloop = true;
    q->next = kq_list;
    kq_list = q;
    g_any = true;
    return q;
}

static kq *workq_kqueue(void)
{
    if (g_kqwq)
        return g_kqwq;
    kq *q = calloc(1, sizeof *q);
    if (!q)
        return NULL;
    q->type = KQ_WQ;
    q->mode = MODE_QOS;
    for (int b = 1; b <= KQWQ_BUCKETS; b++) {
        q->req[b].q = q;
        q->req[b].bucket = (uint8_t)b;
        q->req[b].manager = b == KQWQ_MANAGER;
        q->req[b].overcommit = b != KQWQ_MANAGER;
    }
    q->next = kq_list;
    kq_list = q;
    g_kqwq = q;
    g_any = true;
    return q;
}

/** @brief Blocks the registering thread on knote kn until it is woken or dropped; EINTR comes back in k. */
static void sync_wait(knote *kn, kev *k)
{
    kq_wait w = { false };
    kn->wait = &w;
    while (!w.woken) {
        if (mac_signal_ready()) {
            kn->wait = NULL;
            k->flags |= D_EV_ERROR;
            k->data = D_EINTR;
            return;
        }
        kq_wait_ns(50000000);
    }
}

/** @brief kevent_internal for a workloop or the workqueue kqueue: the changes (a NOTE_WL_SYNC_WAIT one waits when it
 * is the last change, with room for an output and KEVENT_FLAG_ERROR_EVENTS, else ENOTSUP), errors and receipts, then
 * the events of a workloop its caller is bound to. */
static int run(kq *q, uint32_t mode, uint64_t changes, int nch, uint64_t events, int nev, uint32_t flags, bool bound,
               uint64_t r[2])
{
    int err = 0, n = 0;
    size_t sz = kq_kev_size(mode);
    while (nch > 0 && !err) {
        kev k;
        err = kq_copyin(mode, changes, &k);
        if (err)
            break;
        changes += sz;
        kq_reg(q, &k);
        knote *w = kq_take_wait();
        if (w) {
            if (nch == 1 && n < nev && (flags & D_KEVENT_FLAG_ERROR_EVENTS) && q->type == KQ_WL) {
                sync_wait(w, &k);
            } else {
                k.flags |= D_EV_ERROR;
                k.data = D_ENOTSUP;
            }
        }
        if (n < nev && (k.flags & (D_EV_ERROR | D_EV_RECEIPT))) {
            if (!(k.flags & D_EV_ERROR)) {
                k.flags |= D_EV_ERROR;
                k.data = 0;
            }
            err = kq_copyout(mode, events + (uint64_t)n * sz, &k);
            if (!err)
                n++;
        } else if (k.flags & D_EV_ERROR) {
            err = (int)k.data;
        }
        nch--;
    }
    if (bound && !(flags & D_KEVENT_FLAG_ERROR_EVENTS) && nev > 0 && n == 0 && !err) {
        acknowledge(&q->req[0]);
        err = kq_process(q, mode, events, nev, &n, -1, true);
    }
    r[0] = (uint64_t)n;
    return err;
}

int kq_workq_call(uint32_t mode, uint64_t changes, int nchanges, uint64_t events, int nevents, uint32_t flags,
                  uint64_t r[2])
{
    if (!(flags & D_KEVENT_FLAG_ERROR_EVENTS) && nevents > 0)
        return D_EINVAL;
    kq_lock();
    kq *q = workq_kqueue();
    int err = q ? run(q, mode, changes, nchanges, events, nevents, flags, false, r) : D_ENOMEM;
    kq_unlock();
    return err;
}

static int kevent_id(const uint64_t a[8], uint64_t r[2])
{
    uint64_t id = a[0];
    uint32_t flags = (uint32_t)a[7] & D_KEVENT_FLAG_USER;
    int nev = (int)a[4];
    if ((flags & (D_KEVENT_FLAG_WORKQ | D_KEVENT_FLAG_WORKLOOP)) != D_KEVENT_FLAG_WORKLOOP)
        return D_EINVAL;
    if (a[5] && a[6]) {
        uint64_t avail;
        if (!mac_copyin(&avail, a[6], 8))
            return D_EFAULT;
    }
    kq_lock();
    mac_kreq *b = mac_workq_self_kreq();
    kq *q = b && b->workloop && b->state == KR_BOUND ? b->q : NULL;
    bool bound = q && q->id == id;
    int err = 0;
    if (bound) {
        if (flags & D_KEVENT_FLAG_MUST_NOT_EXIST)
            err = D_EEXIST;
    } else if (!(flags & D_KEVENT_FLAG_ERROR_EVENTS) && nev > 0) {
        err = D_EXDEV;
    } else {
        q = workloop(id, flags, &err);
    }
    if (!err) {
        kq_hold(q, 1);
        err = run(q, MODE_QOS, a[1], (int)a[2], a[3], nev, flags, bound, r);
        kq_hold(q, -1);
    }
    kq_unlock();
    return err;
}

static int32_t get32(const uint8_t *p, int at)
{
    int32_t v;
    memcpy(&v, p + at, 4);
    return v;
}

/** @brief kqueue_workloop_ctl: KQ_WORKLOOP_CREATE with scheduling parameters, KQ_WORKLOOP_DESTROY of them. */
static int workloop_ctl(const uint64_t a[8])
{
    uint64_t cmd = a[0], addr = a[2], sz = a[3];
    uint8_t p[D_PARAMS_SIZE];
    memset(p, 0, sizeof p);
    if (sz < 4)
        return D_EINVAL;
    if (!mac_copyin(p, addr, sz < sizeof p ? sz : sizeof p))
        return D_EFAULT;
    if (get32(p, 0) != (int32_t)sz)
        return D_EINVAL;
    int32_t flags = get32(p, 4), pri = get32(p, 16), pol = get32(p, 20), cpu = get32(p, 24), refill = get32(p, 28);
    uint64_t id;
    memcpy(&id, p + 8, 8);
    int err = 0;
    if (cmd == D_KQ_WORKLOOP_CREATE) {
        if (!flags)
            return D_EINVAL;
        if ((flags & D_KQWL_SCHED_PRI) && (pri < 1 || pri > 63))
            return D_EINVAL;
        if ((flags & D_KQWL_SCHED_POL) && pol != D_POLICY_TIMESHARE && pol != D_POLICY_RR && pol != D_POLICY_FIFO)
            return D_EINVAL;
        if ((flags & D_KQWL_CPU_PERCENT) && (cpu <= 0 || cpu > 100 || refill <= 0 || refill > 0x00ffffff))
            return D_EINVAL;
        uint32_t trp = 0;
        if (flags & D_KQWL_BOUND_THREAD)
            trp |= TRP_BOUND;
        if (flags & D_KQWL_WORK_INTERVAL)
            return D_EINVAL;
        if (flags & D_KQWL_SCHED_PRI)
            trp |= TRP_PRIORITY;
        if (flags & D_KQWL_SCHED_POL)
            trp |= TRP_POLICY;
        if (flags & D_KQWL_CPU_PERCENT)
            trp |= TRP_CPUPERCENT;
        if (!trp)
            return D_EINVAL;
        if (trp & TRP_BOUND)
            rl_report_unknown(0x4b51574c424e4400ull, "macos",
                              "workloop 0x%llx made with a bound thread: pool workers serve it, not one permanent thread",
                              (unsigned long long)id);
        kq_lock();
        kq *q = workloop(id, D_KEVENT_FLAG_MUST_NOT_EXIST, &err);
        if (q) {
            q->trp = trp;
            kq_hold(q, 1);
        }
        kq_unlock();
        return err;
    }
    if (cmd == D_KQ_WORKLOOP_DESTROY) {
        kq_lock();
        kq *q = workloop(id, D_KEVENT_FLAG_MUST_EXIST, &err);
        if (q) {
            if (q->trp && !(q->trp & TRP_RELEASED)) {
                q->trp |= TRP_RELEASED;
                kq_hold(q, -1);
            } else {
                err = D_EINVAL;
            }
        }
        kq_unlock();
        return err;
    }
    return 0;
}

int mac_sys_b_kworkloop(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    (void)c;
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 375:
        return kevent_id(a, r);
    case 530:
        return workloop_ctl(a);
    default:
        return D_ENOSYS;
    }
    /// coverage:end
}
