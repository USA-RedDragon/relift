/**
 * @file ksched.c
 * @brief The scheduler: per-core strict priority with affinity, the way
 * Horizon runs threads. Each emulated core has one holder, the only guest
 * thread that runs guest code there. A thread gives its core up when it
 * blocks or yields, and at its next svc when the scheduler chose another
 * thread for the core.
 *
 * The queues, the selection with its migration to idle cores, and the yields
 * are a port of the logic of Ryujinx (MIT) KPriorityQueue and KScheduler.
 * Horizon preempts at any instruction; here the scheduler ends the budget of
 * the holder's preemption clock and the holder leaves at its next svc or
 * preemption point (docs/abi.md section 14.1), and the round robin of
 * priorities 59 and 63 runs at the holder's svcs.
 *
 * A thread that disabled preemption (a non-zero disable count in its
 * thread-local region, as the SDK's spin locks set) is pinned as Horizon pins
 * it at an interrupt: at a preemption point it keeps its core, with its
 * interrupt flag set, until its next svc (svcSynchronizePreemptionState, which
 * the SDK calls when it finds the flag set).
 *
 * In fixed-step mode (clock.fixed_step, fixed_step.c) the cores keep their
 * selections but only one thread runs guest code at a time: the holder of
 * the token. It gives the token up when it blocks or yields, when its core
 * selects another thread (at its next preemption point or svc), and after
 * HOS_FS_SLICE points and svcs or at a yield when another core's selected
 * thread waits.
 * The token then goes to the first core after the holder's whose selected
 * thread can run, so the order depends only on what the guest did.
 */
#include "gdbstub.h"
#include "place.h"
#include "hos.h"
#include "vi.h"

#include <relift/frame.h>
#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RR_NS 10000000ull
#define LATE_LOG_NS 1000000ull
#define STATS_NS 1000000000ull
#define TLS_DISABLE_COUNT 0x100
#define TLS_INTERRUPT_FLAG 0x102

static uint64_t yield_calls[3], yield_changes[3];
static uint64_t yield_epoch = 1;
static bool yield_cache_enabled;
static _Thread_local struct {
    hos_thread *thread;
    uint64_t epoch;
} yield_cache;

/** @brief Invalidate before changing queues, selections, ownership or pending preemption. A matching epoch lets
 * a thread linearize a repeated no-change balancing yield at its acquire load, before any later mutation. */
static void yield_invalidate(void)
{
    if (yield_cache_enabled)
        __atomic_add_fetch(&yield_epoch, 1, __ATOMIC_RELEASE);
}

static int32_t rr_prio(int32_t core) { return core == hos_cores() - 1 ? 63 : 59; }

static void q_add(hos_runq *q, int32_t c, int32_t p, hos_thread *t, bool front)
{
    yield_invalidate();
    if (front) {
        t->qprev[c] = NULL;
        t->qnext[c] = q->head[c][p];
        if (q->head[c][p])
            q->head[c][p]->qprev[c] = t;
        else
            q->tail[c][p] = t;
        q->head[c][p] = t;
    } else {
        t->qnext[c] = NULL;
        t->qprev[c] = q->tail[c][p];
        if (q->tail[c][p])
            q->tail[c][p]->qnext[c] = t;
        else
            q->head[c][p] = t;
        q->tail[c][p] = t;
    }
    q->mask[c] |= 1ull << p;
}

static void q_del(hos_runq *q, int32_t c, int32_t p, hos_thread *t)
{
    yield_invalidate();
    if (t->qprev[c])
        t->qprev[c]->qnext[c] = t->qnext[c];
    else
        q->head[c][p] = t->qnext[c];
    if (t->qnext[c])
        t->qnext[c]->qprev[c] = t->qprev[c];
    else
        q->tail[c][p] = t->qprev[c];
    t->qnext[c] = t->qprev[c] = NULL;
    if (!q->head[c][p])
        q->mask[c] &= ~(1ull << p);
}

static hos_thread *q_first(const hos_runq *q, int32_t c)
{
    uint64_t m = q->mask[c];
    return m ? q->head[c][__builtin_ctzll(m)] : NULL;
}

static hos_thread *q_next(const hos_runq *q, int32_t c, const hos_thread *t)
{
    if (t->qnext[c])
        return t->qnext[c];
    uint64_t m = t->prio >= HOS_PRIOS - 1 ? 0 : q->mask[c] & (~0ull << (t->prio + 1));
    return m ? q->head[c][__builtin_ctzll(m)] : NULL;
}

static hos_thread *q_at(const hos_runq *q, int32_t c, int n)
{
    hos_thread *t = q_first(q, c);
    while (t && n-- > 0)
        t = q_next(q, c, t);
    return t;
}

static hos_thread *q_requeue(hos_runq *q, int32_t c, int32_t p, hos_thread *t)
{
    if (q->head[c][p] == t && q->tail[c][p] == t)
        return t;
    q_del(q, c, p, t);
    q_add(q, c, p, t, false);
    return q->head[c][p];
}

static bool in_mask(uint64_t mask, int32_t c) { return (mask >> c) & 1; }

static void transfer(int32_t p, int32_t dst, hos_thread *t)
{
    hos_sched *s = &hos.sched;
    int32_t src = t->active_core;
    if (src == dst)
        return;
    yield_invalidate();
    t->active_core = dst;
    if (src >= 0)
        q_del(&s->scheduled, src, p, t);
    if (dst >= 0) {
        q_del(&s->suggested, dst, p, t);
        q_add(&s->scheduled, dst, p, t, false);
    }
    if (src >= 0)
        q_add(&s->suggested, src, p, t, true);
}

static void enqueue(hos_thread *t, bool front)
{
    hos_sched *s = &hos.sched;
    if (t->active_core >= 0)
        q_add(&s->scheduled, t->active_core, t->prio, t, front);
    for (int32_t c = 0; c < hos_cores(); c++)
        if (c != t->active_core && in_mask(t->affinity, c))
            q_add(&s->suggested, c, t->prio, t, true);
    s->reselect = true;
}

static void dequeue(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    if (t->active_core >= 0)
        q_del(&s->scheduled, t->active_core, t->prio, t);
    for (int32_t c = 0; c < hos_cores(); c++)
        if (c != t->active_core && in_mask(t->affinity, c))
            q_del(&s->suggested, c, t->prio, t);
    s->reselect = true;
}

static void set_selected(int32_t c, hos_thread *t)
{
    hos_core *k = &hos.sched.cores[c];
    if (k->selected == t)
        return;
    yield_invalidate();
    if (k->selected)
        k->selected->last_sched_ns = hos_clock_ns();
    k->selected = t;
}

static uint64_t queue_first, queue_last;
static bool queue_trace;

static void trace_queue(int32_t c, const hos_runq *q, const char *name, uint64_t frame)
{
    hos_sched *s = &hos.sched;
    hos_core *k = &s->cores[c];
    bool taken = false;
    for (hos_thread *t = q_first(q, c); t; t = q_next(q, c, t)) {
        const char *why;
        if (q == &s->scheduled)
            why = t == k->selected ? "selected" : "behind-head";
        else if (k->selected)
            why = "occupied";
        else if (taken)
            why = "behind-candidate";
        else if (t->active_core >= 0 && s->cores[t->active_core].selected == t)
            why = q_at(&s->scheduled, t->active_core, 1) ? "fallback" : "would-idle-source";
        else {
            taken = true;
            why = t->prio < 2 ? "kernel" : "migrate";
        }
        rl_log(RL_LOG_INFO, "sched", "%llu frame=%llu core=%d %s=%llu prio=%d mask=%llx active=%d current=%d state=%d ready=%d wait=%d decision=%s",
               (unsigned long long)rl_clock_ns(), (unsigned long long)frame, c, name, (unsigned long long)t->id,
               t->prio, (unsigned long long)t->affinity, t->active_core, t->cur_core, t->state, t->runnable, t->wait_kind, why);
    }
}

static void select_threads(void)
{
    hos_sched *s = &hos.sched;
    if (!s->reselect)
        return;
    s->reselect = false;
    for (int32_t c = 0; c < hos_cores(); c++)
        set_selected(c, q_first(&s->scheduled, c));
    for (int32_t c = 0; c < hos_cores(); c++) {
        if (queue_trace) {
            uint64_t frame = rl_frame_count();
            if (frame >= queue_first && frame <= queue_last) {
                hos_core *k = &s->cores[c];
                rl_log(RL_LOG_INFO, "sched", "%llu frame=%llu core=%d selected=%llu holder=%llu pinned=%llu",
                       (unsigned long long)rl_clock_ns(), (unsigned long long)frame, c,
                       (unsigned long long)(k->selected ? k->selected->id : 0),
                       (unsigned long long)(k->holder ? k->holder->id : 0),
                       (unsigned long long)(k->pinned ? k->pinned->id : 0));
                trace_queue(c, &s->scheduled, "scheduled", frame);
                trace_queue(c, &s->suggested, "suggested", frame);
            }
        }
        if (q_first(&s->scheduled, c))
            continue;
        int32_t src[HOS_MAX_CORES];
        int n = 0;
        hos_thread *dst = NULL;
        for (hos_thread *t = q_first(&s->suggested, c); t; t = q_next(&s->suggested, c, t)) {
            if (t->active_core < 0 || t != s->cores[t->active_core].selected) {
                dst = t;
                break;
            }
            if (n < HOS_MAX_CORES)
                src[n++] = t->active_core;
        }
        if (dst) {
            if (dst->prio >= 2) {
                transfer(dst->prio, c, dst);
                set_selected(c, dst);
            }
            continue;
        }
        for (int i = 0; i < n; i++) {
            hos_thread *second = q_at(&s->scheduled, src[i], 1);
            if (!second)
                continue;
            hos_thread *moved = s->cores[src[i]].selected;
            set_selected(src[i], second);
            transfer(moved->prio, c, moved);
            set_selected(c, moved);
            break;
        }
    }
}

static void stat_tick(uint64_t now)
{
    hos_sched *s = &hos.sched;
    if (!s->stats)
        return;
    if (!s->stat_start_ns) {
        s->stat_start_ns = now;
        return;
    }
    if (now - s->stat_start_ns < STATS_NS)
        return;
    rl_log(RL_LOG_INFO, "sched", "%llu hand-overs, %llu preemptions in %llu ms (delays %llu us in all); longest preemption delay %llu us (run %llu us)",
           (unsigned long long)s->handovers, (unsigned long long)s->preempts,
           (unsigned long long)((now - s->stat_start_ns) / 1000000ull), (unsigned long long)(s->sum_late_ns / 1000ull),
           (unsigned long long)(s->late_ns / 1000ull),
           (unsigned long long)(s->late_max_ns / 1000ull));
    rl_log(RL_LOG_INFO, "sched", "yield calls/queue changes: same %llu/%llu, balance %llu/%llu, any %llu/%llu",
           (unsigned long long)yield_calls[0], (unsigned long long)yield_changes[0],
           (unsigned long long)yield_calls[1], (unsigned long long)yield_changes[1],
           (unsigned long long)yield_calls[2], (unsigned long long)yield_changes[2]);
    memset(yield_calls, 0, sizeof yield_calls);
    memset(yield_changes, 0, sizeof yield_changes);
    s->stat_start_ns = now;
    s->handovers = s->preempts = s->late_ns = s->sum_late_ns = 0;
}

static void grant(int32_t c, hos_thread *t)
{
    hos_sched *s = &hos.sched;
    hos_core *k = &s->cores[c];
    yield_invalidate();
    k->holder = t;
    t->cur_core = c;
    if (s->fixed) {
        s->token = t;
        s->points = 0;
        s->resched = false;
        rl_preempt_request(t->rt->ctx);
    } else {
        rl_preempt_clear(t->rt->ctx);
    }
    uint64_t now = rl_clock_ns();
    t->slice_ns = hos_clock_ns();
    if (k->last != t) {
        k->last = t;
        s->handovers++;
    }
    rl_trace('G', (uint64_t)c, t->id, 0);
    if (t == hos_current())
        rl_trace_cpu('c', t->id);
    stat_tick(now);
    hos_signal(t);
}

static uint16_t tls_u16(const hos_thread *t, uint64_t off)
{
    uint16_t v = 0;
    if (t->tls)
        memcpy(&v, rl_mem_base() + t->tls + off, sizeof v);
    return v;
}

static void tls_set_u16(const hos_thread *t, uint64_t off, uint16_t v)
{
    if (t->tls)
        memcpy(rl_mem_base() + t->tls + off, &v, sizeof v);
}

/** @brief Ends t's pin, if it is pinned: its core is chosen again at the next update. */
static void unpin(hos_thread *t)
{
    int32_t c = t->cur_core;
    if (c < 0 || hos.sched.cores[c].pinned != t)
        return;
    yield_invalidate();
    hos.sched.cores[c].pinned = NULL;
    tls_set_u16(t, TLS_INTERRUPT_FLAG, 0);
}

static void kick(int32_t c)
{
    hos_core *k = &hos.sched.cores[c];
    hos_thread *sel = k->selected, *h = k->holder;
    if (h && k->pinned == h)
        return;
    if (h == sel) {
        if (h) {
            rl_preempt_clear(h->rt->ctx);
            k->preempt_ns = 0;
        }
        return;
    }
    if (h) {
        if (!k->preempt_ns) {
            yield_invalidate();
            k->preempt_ns = rl_clock_ns();
            rl_preempt_request(h->rt->ctx);
        }
        return;
    }
    if (sel && sel->runnable && sel->cur_core < 0)
        grant(c, sel);
}

static void fs_update(void)
{
    hos_sched *s = &hos.sched;
    if (s->hold)
        return;
    select_threads();
    hos_thread *h = s->token;
    if (h) {
        s->resched = h->cur_core < 0 || s->cores[h->cur_core].selected != h;
        return;
    }
    if (s->clock_busy)
        return;
    for (int32_t i = 0; i < hos_cores(); i++) {
        int32_t c = (s->next_core + i) % hos_cores();
        hos_thread *sel = s->cores[c].selected;
        if (sel && sel->runnable && sel->cur_core < 0) {
            grant(c, sel);
            return;
        }
    }
    hos_fs_idle();
}

static void update(void)
{
    if (hos.sched.fixed) {
        fs_update();
        return;
    }
    if (hos.sched.free || hos.sched.hold)
        return;
    select_threads();
    for (int32_t c = 0; c < hos_cores(); c++)
        kick(c);
}

void hos_sched_kick(void) { update(); }

void hos_sched_hold(void) { yield_invalidate(); hos.sched.hold++; }

void hos_sched_unhold(void)
{
    if (--hos.sched.hold == 0)
        update();
}

static void release(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    int32_t c = t->cur_core;
    hos_core *k = &s->cores[c];
    unpin(t);
    rl_trace('L', (uint64_t)c, t->id, k->preempt_ns);
    if (t == hos_current())
        rl_trace_cpu('C', t->id);
    yield_invalidate();
    k->holder = NULL;
    t->cur_core = -1;
    rl_preempt_clear(t->rt->ctx);
    if (s->fixed) {
        s->token = NULL;
        s->next_core = (c + 1) % hos_cores();
        fs_update();
        return;
    }
    if (k->preempt_ns) {
        uint64_t d = rl_clock_ns() - k->preempt_ns;
        k->preempt_ns = 0;
        s->preempts++;
        s->sum_late_ns += d;
        if (d > s->late_ns)
            s->late_ns = d;
        if (d > s->late_max_ns) {
            s->late_max_ns = d;
            if (d >= LATE_LOG_NS)
                rl_log(RL_LOG_INFO, "sched", "core %d gave way %llu us after a preemption request (thread %llu)", c,
                       (unsigned long long)(d / 1000ull), (unsigned long long)t->id);
        }
    }
    kick(c);
}

static void sched_point(hos_thread *t, bool interrupt);

static void preempted(rl_ctx *c)
{
    /* The registers live in the lifted function's locals here; the context holds those of its last call. */
    uint32_t mode = rl_arm64_host_enter();
    rl_gdb_point(c, false);
    sched_point(hos_current(), true);
    rl_arm64_host_leave(mode);
}

/** @brief The guest thread id a frame trace line names (relift/trace.h). */
static uint64_t trace_thread_id(void)
{
    hos_thread *h = hos_current();
    return h ? h->id : 0;
}

void hos_sched_init(void)
{
    const char *range = getenv("RELIFT_SCHED_QUEUES");
    unsigned long long first, last;
    queue_trace = range && sscanf(range, "%llu:%llu", &first, &last) == 2;
    if (queue_trace) {
        queue_first = first;
        queue_last = last;
    }
    const char *cache = getenv("RELIFT_SCHED_YIELD_CACHE");
    yield_cache_enabled = cache && strcmp(cache, "1") == 0;
    __atomic_add_fetch(&yield_epoch, 1, __ATOMIC_RELEASE);
    yield_cache.thread = NULL;
    yield_cache.epoch = 0;
    rl_trace_set_thread_id(trace_thread_id);
    const char *e = getenv("RELIFT_SCHED");
    hos.sched.fixed = rl_setting_bool("clock.fixed_step");
    hos.sched.free = !hos.sched.fixed && e && strstr(e, "free");
    hos.sched.stats = e && strstr(e, "stats");
    hos.sched.park_spin_ns = hos.sched.fixed ? 0 : 30000ull;
    hos.sched.park_spinners_max = hos.sched.fixed ? 0 : (int32_t)(rl_os_cpu_count() / 4);
    if (hos.sched.free)
        rl_log(RL_LOG_WARN, "sched", "RELIFT_SCHED=free: guest threads run freely, ignoring priorities and cores");
    if (hos.sched.fixed) {
        hos_fs_init();
        rl_log(RL_LOG_WARN, "sched", "clock.fixed_step: one guest thread at a time on a fixed-step guest clock");
    }
    rl_set_preempt_hook(preempted);
}

void hos_sched_ready(hos_thread *t)
{
    if (t->runnable)
        return;
    rl_trace('R', t->id, 0, 0);
    t->runnable = true;
    enqueue(t, false);
    update();
}

void hos_sched_unready(hos_thread *t)
{
    if (t->runnable) {
        t->runnable = false;
        dequeue(t);
    }
    if (t->cur_core >= 0)
        release(t);
    update();
}

static void fs_run(hos_thread *t)
{
    int round = 0;
    hos_sched *s = &hos.sched;
    for (;;) {
        if (!t->runnable)
            return;
        select_threads();
        if (s->token == t) {
            if (t->cur_core == t->active_core && s->cores[t->cur_core].selected == t) {
                s->resched = false;
                return;
            }
            release(t);
            continue;
        }
        if (!s->token)
            fs_update();
        if (s->token != t)
            hos_park(t, &round);
    }
}

/** @brief Keeps the caller's host thread to the host CPUs of the emulated core t now holds (place.h), when t is the caller. */
static void place_on_core(const hos_thread *t)
{
    if (t == hos_current())
        rl_place_guest_core(t->cur_core, hos_cores());
}

void hos_sched_run(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    if (s->fixed) {
        fs_run(t);
        return;
    }
    if (s->free || !t->runnable)
        return;
    rl_arm64_host_check("the scheduler");
    bool waited = false;
    int round = 0;
    for (;;) {
        update();
        int32_t c = t->active_core;
        if (t->cur_core >= 0 && s->cores[t->cur_core].pinned != t &&
            (t->cur_core != c || s->cores[t->cur_core].selected != t))
            release(t);
        if (t->cur_core >= 0) {
            if (waited)
                rl_trace_cpu('c', t->id);
            place_on_core(t);
            return;
        }
        if (c >= 0 && s->cores[c].selected == t && !s->cores[c].holder) {
            grant(c, t);
            place_on_core(t);
            return;
        }
        hos_park(t, &round);
        waited = true;
    }
}

typedef struct cand_rule {
    bool equal;
    int32_t prio;
} cand_rule;

static hos_thread *rotate_candidate(int32_t c, hos_thread *sel, hos_thread *next, cand_rule r)
{
    hos_sched *s = &hos.sched;
    for (hos_thread *t = q_first(&s->suggested, c); t; t = q_next(&s->suggested, c, t)) {
        if (t->active_core >= 0) {
            hos_thread *first = q_first(&s->scheduled, t->active_core);
            if (first == t || (first && first->prio < 2))
                continue;
        }
        if (next == sel || !next || next->last_sched_ns >= t->last_sched_ns)
            if (r.equal ? t->prio == r.prio : t->prio < r.prio)
                return t;
    }
    return NULL;
}

static void rotate(int32_t c, int32_t p)
{
    hos_sched *s = &hos.sched;
    hos_thread *sel = s->scheduled.head[c][p];
    hos_thread *next = sel ? q_requeue(&s->scheduled, c, p, sel) : NULL;
    hos_thread *dst = rotate_candidate(c, sel, next, (cand_rule){ true, p });
    if (dst)
        transfer(p, c, dst);
    hos_thread *best = q_first(&s->scheduled, c);
    if (best && best->prio >= p) {
        dst = rotate_candidate(c, sel, next, (cand_rule){ false, best->prio });
        if (dst)
            transfer(dst->prio, c, dst);
    }
    s->reselect = true;
}

static bool fs_other_waits(const hos_thread *t)
{
    hos_sched *s = &hos.sched;
    for (int32_t c = 0; c < hos_cores(); c++) {
        hos_thread *sel = s->cores[c].selected;
        if (sel && sel != t && sel->runnable && sel->cur_core < 0)
            return true;
    }
    return false;
}

static void fs_point(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    if (s->token != t)
        return;
    hos_fs_charge(HOS_FS_POINT_NS);
    bool due = hos_fs_due();
    if (++s->points < HOS_FS_SLICE && !s->resched && !due)
        return;
    if (due)
        hos_fs_fire_due();
    hos_lock();
    if (s->token == t && s->points >= HOS_FS_SLICE) {
        s->points = 0;
        int32_t c = t->cur_core;
        uint64_t now = hos_clock_ns();
        if (t->prio >= 59 && c >= 0 && t->prio == rr_prio(c) && now - t->slice_ns >= RR_NS) {
            rotate(c, t->prio);
            t->slice_ns = now;
        }
        if (fs_other_waits(t))
            release(t);
    }
    hos_sched_run(t);
    hos_unlock();
}

/**
 * @brief Pins t to its core when the scheduler chose another thread for it while t has preemption disabled.
 * Called at t's preemption point, the place of Horizon's interrupt. Lock held.
 */
static void pin_if_disabled(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    int32_t c = t->cur_core;
    if (c < 0 || s->cores[c].pinned)
        return;
    update();
    if (t->active_core == c && s->cores[c].selected == t)
        return;
    if (!tls_u16(t, TLS_DISABLE_COUNT))
        return;
    yield_invalidate();
    s->cores[c].pinned = t;
    s->cores[c].preempt_ns = 0;
    tls_set_u16(t, TLS_INTERRUPT_FLAG, 1);
    rl_preempt_clear(t->rt->ctx);
}

/** @brief hos_sched_point after its debugger safe point; interrupt at a preemption point, not after an svc. */
static void sched_point(hos_thread *t, bool interrupt)
{
    hos_sched *s = &hos.sched;
    if (t && s->fixed) {
        fs_point(t);
        return;
    }
    if (!t || s->free)
        return;
    bool rr = t->prio >= 59;
    bool pinned = !interrupt && t->cur_core >= 0 && s->cores[t->cur_core].pinned == t;
    if (!rl_time_spent(&t->rt->ctx->time) && !rr && !s->stats && !pinned)
        return;
    hos_lock();
    if (!t->runnable)
        rl_preempt_clear(t->rt->ctx);
    else {
        if (interrupt)
            pin_if_disabled(t);
        else
            unpin(t);
        uint64_t now = hos_clock_ns();
        int32_t c = t->cur_core;
        if (rr && c >= 0 && t->prio == rr_prio(c) && now - t->slice_ns >= RR_NS) {
            rotate(c, t->prio);
            t->slice_ns = now;
        }
        stat_tick(now);
        hos_sched_run(t);
    }
    hos_unlock();
}

void hos_sched_point(void)
{
    hos_thread *t = hos_current();
    if (t)
        rl_gdb_point(t->rt->ctx, true);
    sched_point(t, false);
}

void hos_sched_leave(void)
{
    hos_thread *t = hos_current();
    if (!t || hos.sched.free || hos.sched.fixed)
        return;
    hos_lock();
    if (!t->host_wait_depth++) {
        hos_sched_unready(t);
        rl_place_guest_core_release();
    }
    hos_unlock();
}

void hos_sched_return(void)
{
    hos_thread *t = hos_current();
    if (t)
        rl_gdb_point(t->rt->ctx, true);
    if (!t || hos.sched.free || hos.sched.fixed)
        return;
    hos_lock();
    if (t->host_wait_depth)
        t->host_wait_depth--;
    if (!t->host_wait_depth) {
        hos_sched_ready(t);
        hos_sched_run(t);
    }
    hos_unlock();
}

static bool yield_same(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    if (t->active_core < 0)
        return false;
    return q_requeue(&s->scheduled, t->active_core, t->prio, t) != t;
}

static bool yield_balance(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    int32_t c = t->active_core, p = t->prio;
    if (c < 0)
        return false;
    hos_thread *next = q_requeue(&s->scheduled, c, p, t);
    hos_thread *dst = NULL;
    for (hos_thread *x = q_first(&s->suggested, c); x; x = q_next(&s->suggested, c, x)) {
        if (x->active_core >= 0) {
            hos_thread *sel = s->cores[x->active_core].selected;
            if (sel == x || (sel && sel->prio < 2))
                continue;
        }
        if ((x->last_sched_ns <= next->last_sched_ns || x->prio < next->prio) && x->prio <= p) {
            dst = x;
            break;
        }
    }
    if (dst) {
        transfer(dst->prio, c, dst);
        return true;
    }
    return next != t;
}

static bool yield_any(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    int32_t c = t->active_core;
    if (c < 0)
        return false;
    transfer(t->prio, -1, t);
    if (q_first(&s->scheduled, c))
        return true;
    hos_thread *sel = NULL;
    for (hos_thread *x = q_first(&s->suggested, c); x; x = q_next(&s->suggested, c, x)) {
        if (x->active_core < 0)
            continue;
        hos_thread *first = q_first(&s->scheduled, x->active_core);
        if (first == x)
            continue;
        if (!first || first->prio >= 2)
            transfer(x->prio, c, x);
        sel = x;
        break;
    }
    return t != sel;
}

/**
 * @brief Fixed step: a yield that leaves the holder the only thread that can
 * run waits for the next deadline, as a thread that spins on the console
 * waits for a timer, so the guest clock moves there and its timers run.
 */
static void fs_yield(hos_thread *t)
{
    hos_sched *s = &hos.sched;
    select_threads();
    if (s->token != t || s->cores[t->cur_core].selected != t || fs_other_waits(t))
        return;
    uint64_t next = hos_fs_next_deadline();
    if (next == UINT64_MAX)
        return;
    if (next > hos_clock_ns())
        hos_fs_charge(next - hos_clock_ns());
    hos_unlock();
    hos_fs_fire_due();
    hos_lock();
}

bool hos_sched_yield_cached(hos_thread *t)
{
    return yield_cache_enabled && t && yield_cache.thread == t && yield_cache.epoch &&
           yield_cache.epoch == __atomic_load_n(&yield_epoch, __ATOMIC_ACQUIRE);
}

void hos_sched_yield(int64_t ns)
{
    hos_thread *t = hos_current();
    if (ns == -1 && hos_sched_yield_cached(t))
        return;
    if (!t || hos.sched.free) {
        rl_host_yield();
        return;
    }
    hos_lock();
    if (t->runnable) {
        bool changed = ns == 0 ? yield_same(t) : ns == -1 ? yield_balance(t) : ns == -2 ? yield_any(t) : false;
        if (hos.sched.stats && ns <= 0 && ns >= -2) {
            yield_calls[-ns]++;
            yield_changes[-ns] += changed;
        }
        if (changed)
            hos.sched.reselect = true;
        if (hos.sched.fixed) {
            fs_yield(t);
            if (hos.sched.token == t && fs_other_waits(t))
                release(t);
        }
        hos_sched_run(t);
        if (yield_cache_enabled && ns == -1 && !changed && !hos.sched.fixed && !hos.sched.free &&
            !hos.sched.stats && !hos.sched.hold && t->runnable && t->cur_core >= 0 &&
            hos.sched.cores[t->cur_core].selected == t && hos.sched.cores[t->cur_core].holder == t) {
            yield_cache.thread = t;
            yield_cache.epoch = __atomic_load_n(&yield_epoch, __ATOMIC_RELAXED);
        } else {
            yield_cache.epoch = 0;
        }
    }
    hos_unlock();
}

void hos_sched_set_prio(hos_thread *t, int32_t prio)
{
    if (t->prio == prio)
        return;
    if (!t->runnable) {
        t->prio = prio;
        return;
    }
    dequeue(t);
    t->prio = prio;
    enqueue(t, t == hos_current());
    update();
}

rl_result hos_sched_set_affinity(hos_thread *t, int32_t core, uint64_t mask)
{
    hos_sched *s = &hos.sched;
    if (core == -3) {
        core = t->core;
        if (core < 0 || !in_mask(mask, core))
            return KR_INVALID_COMBINATION;
    }
    uint64_t old_mask = t->affinity;
    t->core = core;
    t->affinity = mask;
    if (old_mask == mask)
        return KR_SUCCESS;
    int32_t old_core = t->active_core;
    if (old_core >= 0 && !in_mask(mask, old_core))
        t->active_core = core < 0 ? 63 - __builtin_clzll(mask) : core;
    if (!t->runnable)
        return KR_SUCCESS;
    for (int32_t c = 0; c < hos_cores(); c++)
        if (in_mask(old_mask, c)) {
            if (c == old_core)
                q_del(&s->scheduled, c, t->prio, t);
            else
                q_del(&s->suggested, c, t->prio, t);
        }
    for (int32_t c = 0; c < hos_cores(); c++)
        if (in_mask(mask, c)) {
            if (c == t->active_core)
                q_add(&s->scheduled, c, t->prio, t, false);
            else
                q_add(&s->suggested, c, t->prio, t, true);
        }
    s->reselect = true;
    update();
    return KR_SUCCESS;
}

int32_t hos_sched_processor(const hos_thread *t)
{
    if (t->cur_core >= 0)
        return t->cur_core;
    if (t->active_core >= 0)
        return t->active_core;
    return t->core >= 0 ? t->core : 0;
}
