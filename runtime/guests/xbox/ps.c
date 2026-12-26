/**
 * @file ps.c
 * @brief Threads and the dispatcher on the one-core machine: every guest
 * thread is a guest context on a host fiber of the host thread that runs the
 * machine, so one runs at a time (the run token is the fiber that runs) and a
 * run is deterministic. The highest priority ready thread runs, FIFO within a
 * priority; a thread made ready with a higher priority than the running one
 * preempts it at the end of the kernel call that readied it. The token
 * changes hands only at kernel calls (waits, KeDelayExecutionThread,
 * NtYieldExecution, PsTerminateSystemThread and the calls that ready a
 * thread); quantum preemption of lifted code that makes no kernel call is
 * not done yet.
 *
 * Dispatcher objects live in guest memory as the title and the XDK lay them
 * out (DISPATCHER_HEADER: Type, SignalState, WaitListHead), so code that
 * reads or initializes them itself sees what the kernel sees. The kernel's
 * wait bookkeeping is host side, keyed by the guest address of each object:
 * a thread that waits lists the addresses it waits on, and every signal of
 * an address tries the threads that wait on it in priority order. The guest
 * wait lists stay empty.
 *
 * Time is virtual: the interrupt time (100 ns units) advances by
 * XB_CALL_COST at every kernel call and by the interval of a stall, and jumps
 * to the first due timer or wait when no thread can run. Timers expire and
 * their DPCs run at DISPATCH_LEVEL at the end of a kernel call made below
 * DISPATCH_LEVEL, and while the processor idles.
 *
 * The Nt forms own their objects through a host handle table; object bodies
 * are cells of kernel pool pages with an OBJECT_HEADER in front.
 *
 * Facts: nxdk's xboxkrnl.h (structure layouts, ordinals) and the xboxdevwiki
 * Kernel pages.
 */
#include "xbox_int.h"
#include "fiber.h"

#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(i) xb_arg(k, (i))
#define MEM (k->mem)

#define XB_STATUS_WAIT_0 0x00000000u
#define XB_STATUS_ABANDONED 0x00000080u
#define XB_STATUS_ALERTED 0x00000101u
#define XB_STATUS_TIMEOUT 0x00000102u
#define XB_STATUS_NO_YIELD 0x40000024u
#define XB_STATUS_INVALID_HANDLE 0xC0000008u
#define XB_STATUS_TYPE_MISMATCH 0xC0000024u
#define XB_STATUS_MUTANT_NOT_OWNED 0xC0000046u
#define XB_STATUS_SEMAPHORE_LIMIT 0xC0000047u
#define XB_STATUS_INSUFFICIENT_RESOURCES 0xC000009Au

/** @brief Dispatcher object types (DISPATCHER_HEADER.Type). */
enum {
    XB_OBJ_EVENT_NOTIFY = 0,
    XB_OBJ_EVENT_SYNC = 1,
    XB_OBJ_MUTANT = 2,
    XB_OBJ_SEMAPHORE = 5,
    XB_OBJ_THREAD = 6,
    XB_OBJ_TIMER_NOTIFY = 8,
    XB_OBJ_TIMER_SYNC = 9,
    XB_OBJ_DPC = 19
};

/** @brief KTHREAD offsets (xboxkrnl.h). */
enum {
    KT_STACK_BASE = 0x1C,
    KT_STACK_LIMIT = 0x20,
    KT_TLS = 0x28,
    KT_STATE = 0x2C,
    KT_ALERTABLE = 0x2F,
    KT_PRIORITY = 0x32,
    KT_WAIT_STATUS = 0x40,
    KT_SIZE = 0x200,
    ET_UNIQUE_THREAD = 0x210,
    ET_START = 0x220,
    ET_SIZE = 0x240
};

/** @brief Offsets of the parts of a timer, a mutant and a DPC. */
enum {
    TM_DUE = 0x10,
    TM_DPC = 0x20,
    TM_PERIOD = 0x24,
    MU_OWNER = 0x18,
    MU_ABANDONED = 0x1C,
    SE_LIMIT = 0x10,
    DPC_INSERTED = 0x02,
    DPC_ROUTINE = 0x0C,
    DPC_CONTEXT = 0x10,
    DPC_ARG1 = 0x14,
    DPC_ARG2 = 0x18
};

/** @brief The interrupt time a kernel call costs. */
#define XB_CALL_COST 10u
/** @brief The return address a thread's start routine and a DPC routine get: never executed. */
#define XB_HOST_RET (RL_XBOX_KDATA - 16u)
/** @brief The default priority of a new thread and of the first thread. */
#define XB_PRIO_NORMAL 8
/** @brief The default and the smallest kernel stack of a thread. */
#define XB_STACK_MIN 0x4000u
/** @brief The handle of the calling thread (NtCurrentThread). */
#define XB_CURRENT_THREAD 0xFFFFFFFEu

enum xb_tstate { XT_READY = 1, XT_RUNNING, XT_WAITING, XT_DONE };

/** @brief A guest thread. */
typedef struct xb_thread {
    struct rl_thread *rt;
    rl_fiber fiber;
    bool own_fiber;
    bool own_rt;
    uint8_t state;
    int prio;
    uint64_t seq;
    uint32_t kthread;
    uint32_t stack_page;
    uint32_t start, context, system;
    uint32_t wait_obj[64];
    uint32_t wait_n;
    bool wait_all;
    bool waiting;
    uint64_t deadline;
    uint32_t wait_result;
    uint32_t id;
} xb_thread;

/** @brief An armed timer. */
typedef struct xb_timer {
    uint32_t addr;
    uint64_t due;
    uint32_t period;
} xb_timer;

#define XB_THREADS 256u
#define XB_TIMERS 256u
#define XB_DPCS 256u
#define XB_HANDLES 1024u
#define XB_CELL 0x40u

/** @brief A handle-table entry. */
typedef struct xb_handle {
    uint32_t obj;
} xb_handle;

/** @brief A referenced object body: its references and whether its cell is in the arena. */
typedef struct xb_ref {
    uint32_t obj;
    uint32_t refs;
    bool cell;
} xb_ref;

struct xb_sched {
    xb_thread *threads[XB_THREADS];
    xb_thread *cur;
    uint64_t head_seq, tail_seq;
    xb_timer timers[XB_TIMERS];
    uint32_t ntimers;
    uint32_t dpcs[XB_DPCS];
    uint32_t ndpcs;
    bool in_dpc;
    struct rl_thread *dpc_rt;
    uint32_t dpc_stack;
    xb_handle handles[XB_HANDLES];
    xb_ref refs[XB_HANDLES];
    uint32_t cell_pages[64];
    uint8_t cell_used[64][XB_PAGE / XB_CELL];
    uint32_t ncell_pages;
    uint32_t next_id;
    bool fiber_ready;
};

static uint32_t rd(uint8_t *mem, uint32_t a) { return rl_ld32(mem, a); }
static void wr(uint8_t *mem, uint32_t a, uint32_t v) { rl_st32(mem, a, v); }
static int32_t signal_of(uint8_t *mem, uint32_t o) { return (int32_t)rd(mem, o + 4u); }
static void set_signal(uint8_t *mem, uint32_t o, int32_t v) { wr(mem, o + 4u, (uint32_t)v); }
static uint8_t type_of(uint8_t *mem, uint32_t o) { return rl_ld8(mem, o); }

static void init_header(uint8_t *mem, uint32_t o, uint8_t type, uint8_t size_words, int32_t signal)
{
    rl_st8(mem, o, type);
    rl_st8(mem, o + 1u, 0);
    rl_st8(mem, o + 2u, size_words);
    rl_st8(mem, o + 3u, 0);
    set_signal(mem, o, signal);
    wr(mem, o + 8u, o + 8u);
    wr(mem, o + 12u, o + 8u);
}

static void fiber_main(void *arg);

static xb_thread *new_thread(rl_xbox *m)
{
    xb_sched *s = m->sched;
    for (uint32_t i = 0; i < XB_THREADS; i++)
        if (!s->threads[i]) {
            xb_thread *t = calloc(1, sizeof *t);
            if (!t)
                return NULL;
            t->id = ++s->next_id;
            s->threads[i] = t;
            return t;
        }
    return NULL;
}

static void drop_thread(rl_xbox *m, xb_thread *t)
{
    xb_sched *s = m->sched;
    for (uint32_t i = 0; i < XB_THREADS; i++)
        if (s->threads[i] == t)
            s->threads[i] = NULL;
    if (t->own_fiber)
        rl_fiber_free(&t->fiber);
    if (t->own_rt && t->rt)
        rl_thread_free(t->rt);
    if (t->stack_page)
        xb_pages_free(m, t->stack_page, XB_PG_SYSTEM);
    free(t);
}

/**
 * @brief The thread's KPCR in its KTHREAD's page (FS points there): NT_TIB with
 * no exception handler and the thread's stack, SelfPcr, Prcb, and the PRCB's
 * CurrentThread at 0x28 (xboxkrnl.h KPCR, KPRCB).
 */
static void init_kpcr(uint8_t *mem, uint32_t kt, uint32_t stack_base, uint32_t stack_limit)
{
    uint32_t pcr = kt + XB_KPCR_OFF;
    for (uint32_t o = 0; o < XB_KPCR_SIZE; o += 4u)
        wr(mem, pcr + o, 0);
    wr(mem, pcr + 0x00u, 0xFFFFFFFFu);
    wr(mem, pcr + 0x04u, stack_base);
    wr(mem, pcr + 0x08u, stack_limit);
    wr(mem, pcr + 0x18u, pcr);
    wr(mem, pcr + 0x1Cu, pcr);
    wr(mem, pcr + 0x20u, pcr + 0x28u);
    wr(mem, pcr + 0x28u, kt);
}

static uint32_t alloc_kthread(rl_xbox *m, uint32_t stack_base, uint32_t stack_limit, uint32_t tls, int prio, uint32_t id,
                              uint32_t start)
{
    int64_t p = xb_pages_alloc(m, 1, 0, XB_PAGES - 1u, 1, true, XB_PG_SYSTEM);
    if (p < 0)
        return 0;
    uint8_t *mem = m->vm.base;
    uint32_t kt = RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE;
    init_header(mem, kt, XB_OBJ_THREAD, KT_SIZE / 4u, 0);
    wr(mem, kt + 0x10u, kt + 0x10u);
    wr(mem, kt + 0x14u, kt + 0x10u);
    wr(mem, kt + KT_STACK_BASE, stack_base);
    wr(mem, kt + KT_STACK_LIMIT, stack_limit);
    wr(mem, kt + KT_TLS, tls);
    init_kpcr(mem, kt, stack_base, stack_limit);
    rl_st8(mem, kt + KT_STATE, 2);
    rl_st8(mem, kt + KT_PRIORITY, (uint8_t)prio);
    wr(mem, kt + ET_UNIQUE_THREAD, id);
    wr(mem, kt + ET_START, start);
    return kt;
}

/** @brief Adopts the calling host thread's runtime thread as the first guest thread. */
static xb_thread *adopt(rl_xbox *m)
{
    xb_sched *s = m->sched;
    if (s->cur)
        return s->cur;
    if (!s->fiber_ready) {
        rl_fiber_thread_init();
        s->fiber_ready = true;
    }
    xb_thread *t = new_thread(m);
    if (!t)
        return NULL;
    t->rt = rl_thread_current();
    t->prio = XB_PRIO_NORMAL;
    t->state = XT_RUNNING;
    t->kthread = alloc_kthread(m, 0, 0, 0, t->prio, t->id, 0);
    if (t->kthread && t->rt && t->rt->ctx)
        t->rt->ctx->fs_base = t->kthread + XB_KPCR_OFF;
    snprintf(t->fiber.label, sizeof t->fiber.label, "xbox thread %u", t->id);
    s->cur = t;
    return t;
}

uint32_t xb_main_thread(rl_xbox *m, uint32_t stack_base, uint32_t stack_limit, uint32_t tls)
{
    xb_thread *t = adopt(m);
    if (!t || !t->kthread)
        return 0;
    uint8_t *mem = m->vm.base;
    wr(mem, t->kthread + KT_STACK_BASE, stack_base);
    wr(mem, t->kthread + KT_STACK_LIMIT, stack_limit);
    wr(mem, t->kthread + KT_TLS, tls);
    init_kpcr(mem, t->kthread, stack_base, stack_limit);
    t->rt->ctx->fs_base = t->kthread + XB_KPCR_OFF;
    return t->kthread;
}

uint32_t xb_current_kthread(rl_xbox *m)
{
    xb_thread *t = adopt(m);
    return t ? t->kthread : 0;
}

static xb_thread *thread_of(rl_xbox *m, uint32_t kthread)
{
    for (uint32_t i = 0; i < XB_THREADS; i++) {
        xb_thread *t = m->sched->threads[i];
        if (t && t->kthread == kthread)
            return t;
    }
    return NULL;
}

static void make_ready(rl_xbox *m, xb_thread *t, bool head)
{
    t->state = XT_READY;
    t->seq = head ? --m->sched->head_seq : ++m->sched->tail_seq;
}

static xb_thread *best_ready(rl_xbox *m)
{
    xb_thread *b = NULL;
    for (uint32_t i = 0; i < XB_THREADS; i++) {
        xb_thread *t = m->sched->threads[i];
        if (!t || t->state != XT_READY)
            continue;
        if (!b || t->prio > b->prio || (t->prio == b->prio && t->seq < b->seq))
            b = t;
    }
    return b;
}

static bool can_take(uint8_t *mem, uint32_t o, uint32_t self)
{
    if (type_of(mem, o) == XB_OBJ_MUTANT)
        return signal_of(mem, o) > 0 || rd(mem, o + MU_OWNER) == self;
    return signal_of(mem, o) > 0;
}

/** @brief Takes what a satisfied wait takes from o; true when o is an abandoned mutant. */
static bool take(uint8_t *mem, uint32_t o, uint32_t self)
{
    switch (type_of(mem, o)) {
    case XB_OBJ_EVENT_SYNC:
    case XB_OBJ_TIMER_SYNC:
        set_signal(mem, o, 0);
        return false;
    case XB_OBJ_SEMAPHORE:
        set_signal(mem, o, signal_of(mem, o) - 1);
        return false;
    case XB_OBJ_MUTANT: {
        int32_t v = signal_of(mem, o) - 1;
        set_signal(mem, o, v);
        bool ab = false;
        if (v == 0) {
            wr(mem, o + MU_OWNER, self);
            ab = rl_ld8(mem, o + MU_ABANDONED) != 0;
            rl_st8(mem, o + MU_ABANDONED, 0);
        }
        return ab;
    }
    default:
        return false;
    }
}

/** @brief Satisfies t's wait when it can be: STATUS_WAIT_0 + n (or ABANDONED + n), or -1. */
static int64_t try_satisfy(uint8_t *mem, xb_thread *t)
{
    if (t->wait_all) {
        for (uint32_t i = 0; i < t->wait_n; i++)
            if (!can_take(mem, t->wait_obj[i], t->kthread))
                return -1;
        bool ab = false;
        for (uint32_t i = 0; i < t->wait_n; i++)
            ab |= take(mem, t->wait_obj[i], t->kthread);
        return ab ? XB_STATUS_ABANDONED : XB_STATUS_WAIT_0;
    }
    for (uint32_t i = 0; i < t->wait_n; i++)
        if (can_take(mem, t->wait_obj[i], t->kthread))
            return (take(mem, t->wait_obj[i], t->kthread) ? XB_STATUS_ABANDONED : XB_STATUS_WAIT_0) + i;
    return -1;
}

static void end_wait(rl_xbox *m, xb_thread *t, uint32_t result)
{
    t->waiting = false;
    t->wait_result = result;
    t->deadline = 0;
    wr(m->vm.base, t->kthread + KT_WAIT_STATUS, result);
    make_ready(m, t, false);
}

static bool waits_on(const xb_thread *t, uint32_t o)
{
    for (uint32_t i = 0; i < t->wait_n; i++)
        if (t->wait_obj[i] == o)
            return true;
    return false;
}

/** @brief Ends the waits that o's new state satisfies, the highest priority waiter first (FIFO within one). */
static void wake(rl_xbox *m, uint32_t o)
{
    uint8_t *mem = m->vm.base;
    bool done[XB_THREADS] = {0};
    for (;;) {
        if (signal_of(mem, o) <= 0)
            return;
        xb_thread *b = NULL;
        uint32_t bi = 0;
        for (uint32_t i = 0; i < XB_THREADS; i++) {
            xb_thread *t = m->sched->threads[i];
            if (!t || done[i] || !t->waiting || !waits_on(t, o))
                continue;
            if (!b || t->prio > b->prio || (t->prio == b->prio && t->seq < b->seq)) {
                b = t;
                bi = i;
            }
        }
        if (!b)
            return;
        done[bi] = true;
        int64_t r = try_satisfy(mem, b);
        if (r >= 0)
            end_wait(m, b, (uint32_t)r);
    }
}

static void fire_timer(rl_xbox *m, uint32_t i);

static uint64_t first_due(rl_xbox *m)
{
    xb_sched *s = m->sched;
    uint64_t d = 0;
    for (uint32_t i = 0; i < s->ntimers; i++)
        if (!d || s->timers[i].due < d)
            d = s->timers[i].due;
    for (uint32_t i = 0; i < XB_THREADS; i++) {
        xb_thread *t = s->threads[i];
        if (t && t->waiting && t->deadline && (!d || t->deadline < d))
            d = t->deadline;
    }
    return d;
}

/** @brief Fires the timers and ends the waits that are due at the current time, earliest first. */
static void expire(rl_xbox *m)
{
    xb_sched *s = m->sched;
    for (;;) {
        int64_t bt = -1;
        xb_thread *bw = NULL;
        for (uint32_t i = 0; i < s->ntimers; i++)
            if (s->timers[i].due <= m->now && (bt < 0 || s->timers[i].due < s->timers[bt].due))
                bt = i;
        for (uint32_t i = 0; i < XB_THREADS; i++) {
            xb_thread *t = s->threads[i];
            if (t && t->waiting && t->deadline && t->deadline <= m->now && (!bw || t->deadline < bw->deadline))
                bw = t;
        }
        if (bw && (bt < 0 || bw->deadline < s->timers[bt].due))
            end_wait(m, bw, bw->wait_n ? XB_STATUS_TIMEOUT : XB_STATUS_SUCCESS);
        else if (bt >= 0)
            fire_timer(m, (uint32_t)bt);
        else
            return;
    }
}

static void run_dpcs(rl_xbox *m);

static void switch_to(rl_xbox *m, xb_thread *next)
{
    xb_sched *s = m->sched;
    xb_thread *prev = s->cur;
    s->cur = next;
    next->state = XT_RUNNING;
    if (next == prev)
        return;
    if (!next->own_fiber && !next->fiber.sp) {
        if (rl_fiber_init(&next->fiber, 0, fiber_main, next) != 0)
            rl_stop("host memory", "no host memory for the stack of xbox thread %u", next->id);
        snprintf(next->fiber.label, sizeof next->fiber.label, "xbox thread %u", next->id);
        next->own_fiber = true;
    }
    rl_thread_bind(next->rt);
    rl_fiber_switch(&prev->fiber, &next->fiber);
    for (uint32_t i = 0; i < XB_THREADS; i++) {
        xb_thread *t = s->threads[i];
        if (t && t != s->cur && t->state == XT_DONE && t->own_fiber)
            drop_thread(m, t);
    }
}

/**
 * @brief Runs the best ready thread when the current one is not running or
 * is outranked, idling the virtual clock forward when none is ready. False at
 * a deadlock (no thread can run and nothing is due), with a report in why.
 */
static bool reschedule(rl_xbox *m, char *why, size_t cap)
{
    xb_sched *s = m->sched;
    for (;;) {
        xb_thread *n = best_ready(m);
        xb_thread *cur = s->cur;
        if (cur && cur->state == XT_RUNNING && (!n || n->prio <= cur->prio))
            return true;
        if (n) {
            if (cur && cur->state == XT_RUNNING)
                make_ready(m, cur, true);
            switch_to(m, n);
            return true;
        }
        uint64_t d = first_due(m);
        if (!d) {
            size_t k = (size_t)snprintf(why, cap, "deadlock: no xbox thread can run and no wait or timer is due");
            for (uint32_t i = 0; i < XB_THREADS && k + 96 < cap; i++) {
                xb_thread *t = s->threads[i];
                if (t && t->state == XT_WAITING)
                    k += (size_t)snprintf(why + k, cap - k, "; thread %u waits on %u object(s), the first 0x%08x", t->id,
                                          t->wait_n, t->wait_n ? t->wait_obj[0] : 0u);
            }
            return false;
        }
        if (d > m->now)
            m->now = d;
        expire(m);
        run_dpcs(m);
    }
}

/**
 * @brief Waits for n objects (any or all) with an optional relative deadline
 * (0: none; UINT64_MAX: poll). Returns RL_OK with the NTSTATUS in *status, or
 * RL_PENDING after a stop.
 */
static int wait_objects(xb_call *k, const uint32_t *objs, uint32_t n, bool all, uint64_t timeout, bool has_timeout,
                        uint32_t *status)
{
    rl_xbox *m = k->m;
    xb_thread *t = adopt(m);
    if (!t)
        return xb_stop(k, "no host memory for the first xbox thread");
    if (n > 64)
        return xb_stop(k, "%s of %u objects (64 at most)", xb_exports[k->ordinal].name, n);
    for (uint32_t i = 0; i < n; i++)
        t->wait_obj[i] = objs[i];
    t->wait_n = n;
    t->wait_all = all;
    int64_t r = try_satisfy(k->mem, t);
    if (r >= 0) {
        t->wait_n = 0;
        *status = (uint32_t)r;
        return RL_OK;
    }
    if (has_timeout && timeout == 0) {
        t->wait_n = 0;
        *status = n ? XB_STATUS_TIMEOUT : XB_STATUS_SUCCESS;
        return RL_OK;
    }
    if (m->sched->in_dpc || m->irql >= 2)
        return xb_stop(k, "%s blocks at IRQL %u", xb_exports[k->ordinal].name, m->irql);
    t->waiting = true;
    t->state = XT_WAITING;
    t->deadline = has_timeout ? m->now + timeout : 0;
    t->seq = ++m->sched->tail_seq;
    char why[512];
    if (!reschedule(m, why, sizeof why)) {
        t->waiting = false;
        t->state = XT_RUNNING;
        t->wait_n = 0;
        return xb_stop(k, "%s: %s", xb_exports[k->ordinal].name, why);
    }
    t->wait_n = 0;
    *status = t->wait_result;
    return RL_OK;
}

/** @brief Reads a LARGE_INTEGER timeout at va into a relative interval; false (no timeout) when va is NULL. */
static bool timeout_at(xb_call *k, uint32_t va, uint64_t *rel)
{
    if (!va)
        return false;
    int64_t v = (int64_t)(rd(MEM, va) | (uint64_t)rd(MEM, va + 4u) << 32);
    if (v < 0)
        *rel = (uint64_t)-v;
    else {
        uint64_t now = k->m->sys_base + k->m->now;
        *rel = (uint64_t)v > now ? (uint64_t)v - now : 0;
    }
    return true;
}

int xb_wait_one(xb_call *k, uint32_t obj, uint32_t *status) { return wait_objects(k, &obj, 1, false, 0, false, status); }

void xb_set_event(rl_xbox *m, uint32_t ev)
{
    set_signal(m->vm.base, ev, 1);
    wake(m, ev);
}

static int ke_wait_single(xb_call *k)
{
    uint64_t rel = 0;
    bool has = timeout_at(k, A(4), &rel);
    uint32_t st = 0, o = A(0);
    if (wait_objects(k, &o, 1, false, rel, has, &st) != RL_OK)
        return RL_PENDING;
    xb_ret(k, st);
    return RL_OK;
}

static int ke_wait_multiple(xb_call *k)
{
    uint32_t n = A(0), arr = A(1), objs[64];
    if (n == 0 || n > 64)
        return xb_stop(k, "KeWaitForMultipleObjects of %u objects", n);
    for (uint32_t i = 0; i < n; i++)
        objs[i] = rd(MEM, arr + 4u * i);
    uint64_t rel = 0;
    bool has = timeout_at(k, A(6), &rel);
    uint32_t st = 0;
    if (wait_objects(k, objs, n, A(2) == 0, rel, has, &st) != RL_OK)
        return RL_PENDING;
    xb_ret(k, st);
    return RL_OK;
}

static int ke_delay(xb_call *k)
{
    uint64_t rel = 0;
    timeout_at(k, A(2), &rel);
    uint32_t st = 0;
    if (rel == 0) {
        xb_thread *t = adopt(k->m);
        if (t && best_ready(k->m) && best_ready(k->m)->prio >= t->prio) {
            make_ready(k->m, t, false);
            char why[64];
            reschedule(k->m, why, sizeof why);
        }
        xb_ret(k, XB_STATUS_SUCCESS);
        return RL_OK;
    }
    if (wait_objects(k, NULL, 0, false, rel, true, &st) != RL_OK)
        return RL_PENDING;
    xb_ret(k, st);
    return RL_OK;
}

static int nt_yield(xb_call *k)
{
    xb_thread *t = adopt(k->m);
    xb_thread *n = best_ready(k->m);
    if (!t || !n || n->prio < t->prio) {
        xb_ret(k, XB_STATUS_NO_YIELD);
        return RL_OK;
    }
    make_ready(k->m, t, false);
    char why[64];
    reschedule(k->m, why, sizeof why);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int init_event(xb_call *k)
{
    init_header(MEM, A(0), A(1) ? XB_OBJ_EVENT_SYNC : XB_OBJ_EVENT_NOTIFY, 4, A(2) ? 1 : 0);
    return RL_OK;
}

static int32_t event_set(rl_xbox *m, uint32_t ev)
{
    int32_t old = signal_of(m->vm.base, ev);
    xb_set_event(m, ev);
    return old;
}

static int ke_set_event(xb_call *k)
{
    xb_ret(k, (uint32_t)event_set(k->m, A(0)));
    return RL_OK;
}

static int ke_reset_event(xb_call *k)
{
    xb_ret(k, (uint32_t)signal_of(MEM, A(0)));
    set_signal(MEM, A(0), 0);
    return RL_OK;
}

static int ke_pulse_event(xb_call *k)
{
    int32_t old = event_set(k->m, A(0));
    set_signal(MEM, A(0), 0);
    xb_ret(k, (uint32_t)old);
    return RL_OK;
}

static int init_semaphore(xb_call *k)
{
    init_header(MEM, A(0), XB_OBJ_SEMAPHORE, 5, (int32_t)A(1));
    wr(MEM, A(0) + SE_LIMIT, A(2));
    return RL_OK;
}

static bool semaphore_release(rl_xbox *m, uint32_t s, int32_t n, int32_t *old)
{
    uint8_t *mem = m->vm.base;
    *old = signal_of(mem, s);
    int64_t v = (int64_t)*old + n;
    if (n <= 0 || v > (int32_t)rd(mem, s + SE_LIMIT))
        return false;
    set_signal(mem, s, (int32_t)v);
    wake(m, s);
    return true;
}

static int ke_release_semaphore(xb_call *k)
{
    int32_t old;
    if (!semaphore_release(k->m, A(0), (int32_t)A(2), &old))
        return xb_stop(k, "KeReleaseSemaphore of 0x%08x by %d past its limit: STATUS_SEMAPHORE_LIMIT_EXCEEDED", A(0),
                       (int32_t)A(2));
    xb_ret(k, (uint32_t)old);
    return RL_OK;
}

static int init_mutant(xb_call *k)
{
    uint32_t mu = A(0);
    bool owned = A(1) != 0;
    init_header(MEM, mu, XB_OBJ_MUTANT, 8, owned ? 0 : 1);
    wr(MEM, mu + 0x10u, 0);
    wr(MEM, mu + 0x14u, 0);
    wr(MEM, mu + MU_OWNER, owned ? xb_current_kthread(k->m) : 0);
    rl_st8(MEM, mu + MU_ABANDONED, 0);
    return RL_OK;
}

static bool mutant_release(rl_xbox *m, uint32_t mu, bool abandon, int32_t *old)
{
    uint8_t *mem = m->vm.base;
    *old = signal_of(mem, mu);
    if (!abandon && rd(mem, mu + MU_OWNER) != xb_current_kthread(m))
        return false;
    int32_t v = abandon ? 1 : *old + 1;
    set_signal(mem, mu, v);
    if (abandon)
        rl_st8(mem, mu + MU_ABANDONED, 1);
    if (v == 1) {
        wr(mem, mu + MU_OWNER, 0);
        wake(m, mu);
    }
    return true;
}

static int ke_release_mutant(xb_call *k)
{
    int32_t old;
    if (!mutant_release(k->m, A(0), A(2) != 0, &old))
        return xb_stop(k, "KeReleaseMutant of 0x%08x by a thread that does not own it: STATUS_MUTANT_NOT_OWNED", A(0));
    xb_ret(k, (uint32_t)old);
    return RL_OK;
}

static int init_dpc(xb_call *k)
{
    uint32_t d = A(0);
    rl_st16(MEM, d, XB_OBJ_DPC);
    rl_st8(MEM, d + DPC_INSERTED, 0);
    rl_st8(MEM, d + 3u, 0);
    wr(MEM, d + 4u, 0);
    wr(MEM, d + 8u, 0);
    wr(MEM, d + DPC_ROUTINE, A(1));
    wr(MEM, d + DPC_CONTEXT, A(2));
    wr(MEM, d + DPC_ARG1, 0);
    wr(MEM, d + DPC_ARG2, 0);
    return RL_OK;
}

static bool queue_dpc(rl_xbox *m, uint32_t d, uint32_t a1, uint32_t a2)
{
    uint8_t *mem = m->vm.base;
    xb_sched *s = m->sched;
    if (rl_ld8(mem, d + DPC_INSERTED) || s->ndpcs == XB_DPCS)
        return false;
    rl_st8(mem, d + DPC_INSERTED, 1);
    wr(mem, d + DPC_ARG1, a1);
    wr(mem, d + DPC_ARG2, a2);
    s->dpcs[s->ndpcs++] = d;
    return true;
}

static int ke_insert_dpc(xb_call *k)
{
    xb_ret(k, queue_dpc(k->m, A(0), A(1), A(2)) ? 1u : 0u);
    return RL_OK;
}

static int ke_remove_dpc(xb_call *k)
{
    xb_sched *s = k->m->sched;
    uint32_t d = A(0);
    for (uint32_t i = 0; i < s->ndpcs; i++)
        if (s->dpcs[i] == d) {
            memmove(&s->dpcs[i], &s->dpcs[i + 1], (s->ndpcs - i - 1u) * sizeof s->dpcs[0]);
            s->ndpcs--;
            rl_st8(MEM, d + DPC_INSERTED, 0);
            xb_ret(k, 1);
            return RL_OK;
        }
    xb_ret(k, 0);
    return RL_OK;
}

static int ke_is_dpc(xb_call *k)
{
    xb_ret(k, k->m->sched->in_dpc ? 1u : 0u);
    return RL_OK;
}

/** @brief Runs the queued DPCs in order at DISPATCH_LEVEL on the DPC context. */
static void run_dpcs(rl_xbox *m)
{
    xb_sched *s = m->sched;
    if (s->in_dpc || !s->ndpcs)
        return;
    uint8_t *mem = m->vm.base;
    if (!s->dpc_rt) {
        int64_t p = xb_pages_alloc(m, XB_STACK_MIN / XB_PAGE, 0, XB_PAGES - 1u, 1, true, XB_PG_SYSTEM);
        s->dpc_rt = rl_thread_alloc();
        if (p < 0 || !s->dpc_rt)
            rl_stop("host memory", "no memory for the xbox DPC stack");
        s->dpc_stack = RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE + XB_STACK_MIN;
        s->dpc_rt->ctx->time.budget = INT64_MAX / 2;
    }
    struct rl_thread *back = rl_thread_current();
    uint8_t irql = m->irql;
    s->in_dpc = true;
    m->irql = 2;
    rl_thread_bind(s->dpc_rt);
    while (s->ndpcs) {
        uint32_t d = s->dpcs[0];
        memmove(&s->dpcs[0], &s->dpcs[1], (s->ndpcs - 1u) * sizeof s->dpcs[0]);
        s->ndpcs--;
        rl_st8(mem, d + DPC_INSERTED, 0);
        rl_ctx *c = s->dpc_rt->ctx;
        uint32_t sp = s->dpc_stack - 16u;
        wr(mem, sp - 4u, rd(mem, d + DPC_ARG2));
        wr(mem, sp - 8u, rd(mem, d + DPC_ARG1));
        wr(mem, sp - 12u, rd(mem, d + DPC_CONTEXT));
        wr(mem, sp - 16u, d);
        wr(mem, sp - 20u, XB_HOST_RET);
        c->r[4] = sp - 20u;
        if (rl_x86_call_guest(c, mem, rd(mem, d + DPC_ROUTINE)) != RL_OK)
            rl_stop("xbox", "the DPC routine 0x%08x of 0x%08x stopped: %s", rd(mem, d + DPC_ROUTINE), d, m->last_stop);
    }
    rl_thread_bind(back);
    m->irql = irql;
    s->in_dpc = false;
}

static int init_timer(xb_call *k)
{
    uint32_t t = A(0);
    init_header(MEM, t, A(1) ? XB_OBJ_TIMER_SYNC : XB_OBJ_TIMER_NOTIFY, 10, 0);
    for (uint32_t o = TM_DUE; o < 0x28u; o += 4u)
        wr(MEM, t + o, 0);
    wr(MEM, t + 0x18u, t + 0x18u);
    wr(MEM, t + 0x1Cu, t + 0x18u);
    return RL_OK;
}

static bool timer_cancel(rl_xbox *m, uint32_t addr)
{
    xb_sched *s = m->sched;
    for (uint32_t i = 0; i < s->ntimers; i++)
        if (s->timers[i].addr == addr) {
            s->timers[i] = s->timers[--s->ntimers];
            rl_st8(m->vm.base, addr + 3u, 0);
            return true;
        }
    return false;
}

static bool timer_set(rl_xbox *m, uint32_t addr, int64_t due, uint32_t period, uint32_t dpc)
{
    uint8_t *mem = m->vm.base;
    xb_sched *s = m->sched;
    bool was = timer_cancel(m, addr);
    uint64_t at = due < 0 ? m->now + (uint64_t)-due : ((uint64_t)due > m->sys_base ? (uint64_t)due - m->sys_base : 0);
    set_signal(mem, addr, 0);
    wr(mem, addr + TM_DUE, (uint32_t)at);
    wr(mem, addr + TM_DUE + 4u, (uint32_t)(at >> 32));
    wr(mem, addr + TM_DPC, dpc);
    wr(mem, addr + TM_PERIOD, period);
    if (s->ntimers == XB_TIMERS)
        rl_stop("xbox", "more than %u xbox timers armed at once", XB_TIMERS);
    s->timers[s->ntimers++] = (xb_timer){addr, at, period};
    rl_st8(mem, addr + 3u, 1);
    return was;
}

static void fire_timer(rl_xbox *m, uint32_t i)
{
    xb_sched *s = m->sched;
    uint8_t *mem = m->vm.base;
    xb_timer t = s->timers[i];
    if (t.period) {
        s->timers[i].due = t.due + (uint64_t)t.period * 10000u;
    } else {
        s->timers[i] = s->timers[--s->ntimers];
        rl_st8(mem, t.addr + 3u, 0);
    }
    set_signal(mem, t.addr, 1);
    wake(m, t.addr);
    uint32_t dpc = rd(mem, t.addr + TM_DPC);
    if (dpc) {
        uint32_t st = (uint32_t)(m->sys_base + m->now);
        queue_dpc(m, dpc, st, (uint32_t)((m->sys_base + m->now) >> 32));
    }
}

static int ke_set_timer(xb_call *k)
{
    int64_t due = (int64_t)(A(1) | (uint64_t)A(2) << 32);
    bool ex = k->ordinal == 150;
    xb_ret(k, timer_set(k->m, A(0), due, ex ? A(3) : 0u, ex ? A(4) : A(3)) ? 1u : 0u);
    return RL_OK;
}

static int ke_cancel_timer(xb_call *k)
{
    xb_ret(k, timer_cancel(k->m, A(0)) ? 1u : 0u);
    return RL_OK;
}

/** @brief Runs what the end of a kernel call below DISPATCH_LEVEL runs: due timers, the DPCs, a preemption. */
static void ready_check(rl_xbox *m)
{
    xb_sched *s = m->sched;
    if (s->in_dpc || m->irql >= 2)
        return;
    if (!s->cur && (s->ntimers || s->ndpcs))
        adopt(m);
    expire(m);
    run_dpcs(m);
    char why[64];
    if (s->cur)
        reschedule(m, why, sizeof why);
}

void xb_halt(rl_xbox *m)
{
    adopt(m);
    xb_dispatch_point(m);
}

void xb_dispatch_point(rl_xbox *m)
{
    if (!m->sched)
        return;
    m->now += XB_CALL_COST;
    ready_check(m);
    xb_time_refresh(m);
}

static void thread_end(rl_xbox *m, xb_thread *t)
{
    uint8_t *mem = m->vm.base;
    t->state = XT_DONE;
    rl_st8(mem, t->kthread + KT_STATE, 4);
    set_signal(mem, t->kthread, 1);
    wake(m, t->kthread);
    char why[512];
    if (!reschedule(m, why, sizeof why))
        rl_stop("xbox", "every xbox thread has ended or waits forever: %s", why);
    rl_stop("xbox", "xbox thread %u ran again after it ended", t->id);
}

void xb_first_thread_returned(rl_xbox *m)
{
    xb_thread *t = adopt(m);
    if (t)
        thread_end(m, t);
}

static void fiber_main(void *arg)
{
    xb_thread *t = arg;
    rl_xbox *m = xb_m;
    uint8_t *mem = m->vm.base;
    rl_ctx *c = t->rt->ctx;
    uint32_t sp = c->r[4];
    uint32_t entry;
    if (t->system) {
        wr(mem, sp - 4u, t->context);
        wr(mem, sp - 8u, t->start);
        sp -= 8u;
        entry = t->system;
    } else {
        wr(mem, sp - 4u, t->context);
        sp -= 4u;
        entry = t->start;
    }
    wr(mem, sp - 4u, XB_HOST_RET);
    c->r[4] = sp - 4u;
    if (rl_x86_call_guest(c, mem, entry) != RL_OK && c->pend.kind == RL_PEND_EXIT_PROCESS) {
        uint32_t code = (uint32_t)c->pend.code;
        rl_process_exit(code);
        rl_stop("xbox", "xbox thread %u stopped: %s", t->id, m->last_stop);
    }
    thread_end(m, t);
}

static uint32_t new_handle(rl_xbox *m, uint32_t obj);
static void ref_add(rl_xbox *m, uint32_t obj, bool cell);

static int ps_create(xb_call *k)
{
    rl_xbox *m = k->m;
    bool ex = k->ordinal == 255;
    uint32_t handle_out = A(0);
    uint32_t stack = ex ? A(2) : 0, tls = ex ? A(3) : 0, id_out = ex ? A(4) : A(1);
    uint32_t start = ex ? A(5) : A(2), context = ex ? A(6) : A(3), suspended = ex ? A(7) : 0;
    uint32_t system = ex ? A(9) : 0;
    if (!ex && A(4))
        return xb_stop(k, "PsCreateSystemThread with a debugger thread flag");
    if (suspended)
        return xb_stop(k, "%s of a suspended thread: KeResumeThread is not implemented yet", xb_exports[k->ordinal].name);
    if (!adopt(m))
        return xb_stop(k, "no host memory for the first xbox thread");
    stack = stack < XB_STACK_MIN ? XB_STACK_MIN : (stack + XB_PAGE - 1u) & ~(XB_PAGE - 1u);
    uint32_t tls_bytes = (tls + 15u) & ~15u;
    uint32_t pages = (stack + tls_bytes + XB_PAGE - 1u) / XB_PAGE;
    int64_t p = xb_pages_alloc(m, pages, 0, XB_PAGES - 1u, 1, true, XB_PG_SYSTEM);
    xb_thread *t = p < 0 ? NULL : new_thread(m);
    if (!t) {
        if (p >= 0)
            xb_pages_free(m, (uint32_t)p, XB_PG_SYSTEM);
        xb_ret(k, XB_STATUS_INSUFFICIENT_RESOURCES);
        return RL_OK;
    }
    t->stack_page = (uint32_t)p;
    uint32_t base = RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE, top = base + pages * XB_PAGE;
    uint32_t tls_at = tls ? top - tls_bytes : 0;
    t->rt = rl_thread_alloc();
    t->own_rt = true;
    t->prio = XB_PRIO_NORMAL;
    t->start = start;
    t->context = context;
    t->system = system;
    t->kthread = alloc_kthread(m, tls ? tls_at : top, base, tls_at, t->prio, t->id, start);
    if (!t->rt || !t->kthread) {
        drop_thread(m, t);
        xb_ret(k, XB_STATUS_INSUFFICIENT_RESOURCES);
        return RL_OK;
    }
    t->rt->ctx->time.budget = INT64_MAX / 2;
    t->rt->ctx->r[4] = (tls ? tls_at : top) - 16u;
    t->rt->ctx->fs_base = t->kthread + XB_KPCR_OFF;
    t->rt->ctx->seg[4] = k->c->seg[4];
    ref_add(m, t->kthread, false);
    if (handle_out)
        wr(MEM, handle_out, new_handle(m, t->kthread));
    if (id_out)
        wr(MEM, id_out, t->id);
    make_ready(m, t, false);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int ps_terminate(xb_call *k)
{
    xb_thread *t = adopt(k->m);
    if (!t)
        return xb_stop(k, "no host memory for the first xbox thread");
    wr(MEM, t->kthread + KT_WAIT_STATUS, A(0));
    if (!t->own_fiber && !t->own_rt)
        return xb_stop(k, "PsTerminateSystemThread of the first xbox thread (status 0x%08x)", A(0));
    thread_end(k->m, t);
    return RL_OK;
}

static int ke_current_thread(xb_call *k)
{
    xb_ret(k, xb_current_kthread(k->m));
    return RL_OK;
}

static xb_thread *thread_arg(xb_call *k, uint32_t kt)
{
    adopt(k->m);
    return thread_of(k->m, kt);
}

static void set_prio(xb_call *k, xb_thread *t, int prio)
{
    t->prio = prio < 0 ? 0 : prio > 31 ? 31 : prio;
    rl_st8(MEM, t->kthread + KT_PRIORITY, (uint8_t)t->prio);
}

static int ke_set_priority(xb_call *k)
{
    xb_thread *t = thread_arg(k, A(0));
    if (!t)
        return xb_stop(k, "KeSetPriorityThread of 0x%08x, which is no thread", A(0));
    xb_ret(k, (uint32_t)t->prio);
    set_prio(k, t, (int32_t)A(1));
    return RL_OK;
}

static int ke_set_base_priority(xb_call *k)
{
    xb_thread *t = thread_arg(k, A(0));
    if (!t)
        return xb_stop(k, "KeSetBasePriorityThread of 0x%08x, which is no thread", A(0));
    int32_t inc = (int32_t)A(1), old = t->prio - XB_PRIO_NORMAL;
    int prio = inc >= 15 ? 15 : inc <= -15 ? 1 : XB_PRIO_NORMAL + inc;
    xb_ret(k, (uint32_t)old);
    set_prio(k, t, prio);
    return RL_OK;
}

static int ke_query_base_priority(xb_call *k)
{
    xb_thread *t = thread_arg(k, A(0));
    if (!t)
        return xb_stop(k, "KeQueryBasePriorityThread of 0x%08x, which is no thread", A(0));
    xb_ret(k, (uint32_t)(t->prio - XB_PRIO_NORMAL));
    return RL_OK;
}

static int ki_unlock(xb_call *k)
{
    k->m->irql = (uint8_t)A(0);
    return RL_OK;
}

static xb_ref *ref_of(rl_xbox *m, uint32_t obj)
{
    for (uint32_t i = 0; i < XB_HANDLES; i++)
        if (m->sched->refs[i].obj == obj && m->sched->refs[i].refs)
            return &m->sched->refs[i];
    return NULL;
}

static void ref_add(rl_xbox *m, uint32_t obj, bool cell)
{
    xb_ref *r = ref_of(m, obj);
    if (r) {
        r->refs++;
        return;
    }
    for (uint32_t i = 0; i < XB_HANDLES; i++)
        if (!m->sched->refs[i].refs) {
            m->sched->refs[i] = (xb_ref){obj, 1, cell};
            return;
        }
}

static void cell_free(rl_xbox *m, uint32_t va);

static void ref_drop(rl_xbox *m, uint32_t obj)
{
    xb_ref *r = ref_of(m, obj);
    if (!r || --r->refs)
        return;
    if (r->cell)
        cell_free(m, obj);
}

static uint32_t cell_alloc(rl_xbox *m)
{
    xb_sched *s = m->sched;
    for (uint32_t p = 0;; p++) {
        if (p == s->ncell_pages) {
            if (p == 64)
                return 0;
            int64_t pg = xb_pages_alloc(m, 1, 0, XB_PAGES - 1u, 1, true, XB_PG_POOL);
            if (pg < 0)
                return 0;
            s->cell_pages[s->ncell_pages++] = RL_XBOX_RAM_MIRROR + (uint32_t)pg * XB_PAGE;
        }
        for (uint32_t c = 0; c < XB_PAGE / XB_CELL; c++)
            if (!s->cell_used[p][c]) {
                s->cell_used[p][c] = 1;
                uint32_t va = s->cell_pages[p] + c * XB_CELL;
                memset(m->vm.base + va, 0, XB_CELL);
                return va + 0x10u;
            }
    }
}

static void cell_free(rl_xbox *m, uint32_t body)
{
    xb_sched *s = m->sched;
    uint32_t va = body - 0x10u;
    for (uint32_t p = 0; p < s->ncell_pages; p++)
        if (va - s->cell_pages[p] < XB_PAGE)
            s->cell_used[p][(va - s->cell_pages[p]) / XB_CELL] = 0;
}

static uint32_t type_export(uint8_t type)
{
    switch (type) {
    case XB_OBJ_EVENT_NOTIFY:
    case XB_OBJ_EVENT_SYNC:
        return rl_xbox_export_addr(16);
    case XB_OBJ_MUTANT:
        return rl_xbox_export_addr(22);
    case XB_OBJ_SEMAPHORE:
        return rl_xbox_export_addr(30);
    case XB_OBJ_TIMER_NOTIFY:
    case XB_OBJ_TIMER_SYNC:
        return rl_xbox_export_addr(31);
    case XB_OBJ_THREAD:
        return rl_xbox_export_addr(259);
    default:
        return 0;
    }
}

static uint32_t new_handle(rl_xbox *m, uint32_t obj)
{
    for (uint32_t i = 0; i < XB_HANDLES; i++)
        if (!m->sched->handles[i].obj) {
            m->sched->handles[i].obj = obj;
            return (i + 1u) * 4u;
        }
    return 0;
}

static uint32_t handle_obj(xb_call *k, uint32_t h)
{
    if (h == XB_CURRENT_THREAD)
        return xb_current_kthread(k->m);
    if (h == 0 || (h & 3u) || h / 4u > XB_HANDLES)
        return 0;
    return k->m->sched->handles[h / 4u - 1u].obj;
}

/** @brief Creates an object of type in a cell, with a handle written to *out; the NTSTATUS. */
static uint32_t nt_create(xb_call *k, uint32_t out, uint8_t type, uint32_t *obj)
{
    adopt(k->m);
    uint32_t o = cell_alloc(k->m);
    if (!o)
        return XB_STATUS_INSUFFICIENT_RESOURCES;
    uint32_t h = new_handle(k->m, o);
    if (!h) {
        cell_free(k->m, o);
        return XB_STATUS_INSUFFICIENT_RESOURCES;
    }
    wr(MEM, o - 0x10u, 1);
    wr(MEM, o - 0x0Cu, 1);
    wr(MEM, o - 0x08u, type_export(type));
    ref_add(k->m, o, true);
    wr(MEM, out, h);
    *obj = o;
    return XB_STATUS_SUCCESS;
}

static int nt_create_event(xb_call *k)
{
    uint32_t o, st = nt_create(k, A(0), A(2) ? XB_OBJ_EVENT_SYNC : XB_OBJ_EVENT_NOTIFY, &o);
    if (st == XB_STATUS_SUCCESS)
        init_header(MEM, o, A(2) ? XB_OBJ_EVENT_SYNC : XB_OBJ_EVENT_NOTIFY, 4, A(3) ? 1 : 0);
    xb_ret(k, st);
    return RL_OK;
}

static int nt_create_semaphore(xb_call *k)
{
    if ((int32_t)A(3) <= 0 || (int32_t)A(2) < 0 || A(2) > A(3)) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    uint32_t o, st = nt_create(k, A(0), XB_OBJ_SEMAPHORE, &o);
    if (st == XB_STATUS_SUCCESS) {
        init_header(MEM, o, XB_OBJ_SEMAPHORE, 5, (int32_t)A(2));
        wr(MEM, o + SE_LIMIT, A(3));
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_create_mutant(xb_call *k)
{
    uint32_t o, st = nt_create(k, A(0), XB_OBJ_MUTANT, &o);
    if (st == XB_STATUS_SUCCESS) {
        bool owned = A(2) != 0;
        init_header(MEM, o, XB_OBJ_MUTANT, 8, owned ? 0 : 1);
        wr(MEM, o + MU_OWNER, owned ? xb_current_kthread(k->m) : 0);
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_create_timer(xb_call *k)
{
    uint32_t o, st = nt_create(k, A(0), A(2) ? XB_OBJ_TIMER_SYNC : XB_OBJ_TIMER_NOTIFY, &o);
    if (st == XB_STATUS_SUCCESS) {
        init_header(MEM, o, A(2) ? XB_OBJ_TIMER_SYNC : XB_OBJ_TIMER_NOTIFY, 10, 0);
        wr(MEM, o + 0x18u, o + 0x18u);
        wr(MEM, o + 0x1Cu, o + 0x18u);
    }
    xb_ret(k, st);
    return RL_OK;
}

/** @brief The object of handle h when it is one of the types (a mask of 1 << type); 0 with *st set otherwise. */
static uint32_t typed(xb_call *k, uint32_t h, uint32_t mask, uint32_t *st)
{
    uint32_t o = handle_obj(k, h);
    if (!o) {
        *st = XB_STATUS_INVALID_HANDLE;
        return 0;
    }
    if (!(mask & (1u << type_of(MEM, o)))) {
        *st = XB_STATUS_TYPE_MISMATCH;
        return 0;
    }
    *st = XB_STATUS_SUCCESS;
    return o;
}

#define EVENTS ((1u << XB_OBJ_EVENT_NOTIFY) | (1u << XB_OBJ_EVENT_SYNC))
#define TIMERS ((1u << XB_OBJ_TIMER_NOTIFY) | (1u << XB_OBJ_TIMER_SYNC))
#define WAITABLE (EVENTS | TIMERS | (1u << XB_OBJ_MUTANT) | (1u << XB_OBJ_SEMAPHORE) | (1u << XB_OBJ_THREAD))

static void put_prev(xb_call *k, uint32_t at, uint32_t v)
{
    if (at)
        wr(MEM, at, v);
}

static int nt_set_event(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), EVENTS, &st);
    if (o)
        put_prev(k, A(1), (uint32_t)event_set(k->m, o));
    if (o && k->ordinal == 205)
        set_signal(MEM, o, 0);
    xb_ret(k, st);
    return RL_OK;
}

static int nt_clear_event(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), EVENTS, &st);
    if (o)
        set_signal(MEM, o, 0);
    xb_ret(k, st);
    return RL_OK;
}

static int nt_release_semaphore(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), 1u << XB_OBJ_SEMAPHORE, &st);
    int32_t old = 0;
    if (o && !semaphore_release(k->m, o, (int32_t)A(1), &old))
        st = XB_STATUS_SEMAPHORE_LIMIT;
    else if (o)
        put_prev(k, A(2), (uint32_t)old);
    xb_ret(k, st);
    return RL_OK;
}

static int nt_release_mutant(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), 1u << XB_OBJ_MUTANT, &st);
    int32_t old = 0;
    if (o && !mutant_release(k->m, o, false, &old))
        st = XB_STATUS_MUTANT_NOT_OWNED;
    else if (o)
        put_prev(k, A(1), (uint32_t)old);
    xb_ret(k, st);
    return RL_OK;
}

static int nt_query_event(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), EVENTS, &st);
    if (o) {
        wr(MEM, A(1), type_of(MEM, o) == XB_OBJ_EVENT_SYNC ? 1u : 0u);
        wr(MEM, A(1) + 4u, (uint32_t)signal_of(MEM, o));
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_query_semaphore(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), 1u << XB_OBJ_SEMAPHORE, &st);
    if (o) {
        wr(MEM, A(1), (uint32_t)signal_of(MEM, o));
        wr(MEM, A(1) + 4u, rd(MEM, o + SE_LIMIT));
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_query_mutant(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), 1u << XB_OBJ_MUTANT, &st);
    if (o) {
        wr(MEM, A(1), (uint32_t)signal_of(MEM, o));
        rl_st8(MEM, A(1) + 4u, rd(MEM, o + MU_OWNER) == xb_current_kthread(k->m) ? 1 : 0);
        rl_st8(MEM, A(1) + 5u, rl_ld8(MEM, o + MU_ABANDONED));
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_set_timer(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), TIMERS, &st);
    if (o && A(2))
        return xb_stop(k, "NtSetTimerEx with an APC routine 0x%08x: APCs are not implemented yet", A(2));
    if (o) {
        int64_t due = (int64_t)(rd(MEM, A(1)) | (uint64_t)rd(MEM, A(1) + 4u) << 32);
        int32_t old = signal_of(MEM, o);
        timer_set(k->m, o, due, A(6), 0);
        put_prev(k, A(7), (uint32_t)old);
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_cancel_timer(xb_call *k)
{
    uint32_t st, o = typed(k, A(0), TIMERS, &st);
    if (o) {
        timer_cancel(k->m, o);
        put_prev(k, A(1), (uint32_t)signal_of(MEM, o));
    }
    xb_ret(k, st);
    return RL_OK;
}

static int nt_wait(xb_call *k, const uint32_t *hs, uint32_t n, bool all, uint32_t timeout)
{
    uint32_t objs[64], st = XB_STATUS_SUCCESS;
    for (uint32_t i = 0; i < n; i++)
        if (!(objs[i] = typed(k, hs[i], WAITABLE, &st))) {
            xb_ret(k, st);
            return RL_OK;
        }
    uint64_t rel = 0;
    bool has = timeout_at(k, timeout, &rel);
    if (wait_objects(k, objs, n, all, rel, has, &st) != RL_OK)
        return RL_PENDING;
    xb_ret(k, st);
    return RL_OK;
}

static int nt_wait_single(xb_call *k)
{
    uint32_t h = A(0);
    return nt_wait(k, &h, 1, false, k->ordinal == 233 ? A(2) : A(3));
}

static int nt_wait_multiple(xb_call *k)
{
    uint32_t n = A(0), hs[64];
    if (n == 0 || n > 64) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    for (uint32_t i = 0; i < n; i++)
        hs[i] = rd(MEM, A(1) + 4u * i);
    return nt_wait(k, hs, n, A(2) == 0, A(5));
}

static int nt_signal_and_wait(xb_call *k)
{
    uint32_t s = handle_obj(k, A(0));
    if (!s) {
        xb_ret(k, XB_STATUS_INVALID_HANDLE);
        return RL_OK;
    }
    int32_t old;
    switch (type_of(MEM, s)) {
    case XB_OBJ_EVENT_NOTIFY:
    case XB_OBJ_EVENT_SYNC:
        event_set(k->m, s);
        break;
    case XB_OBJ_SEMAPHORE:
        if (!semaphore_release(k->m, s, 1, &old)) {
            xb_ret(k, XB_STATUS_SEMAPHORE_LIMIT);
            return RL_OK;
        }
        break;
    case XB_OBJ_MUTANT:
        if (!mutant_release(k->m, s, false, &old)) {
            xb_ret(k, XB_STATUS_MUTANT_NOT_OWNED);
            return RL_OK;
        }
        break;
    default:
        xb_ret(k, XB_STATUS_TYPE_MISMATCH);
        return RL_OK;
    }
    uint32_t h = A(1);
    return nt_wait(k, &h, 1, false, A(4));
}

static int nt_close(xb_call *k)
{
    uint32_t h = A(0);
    if (h == XB_CURRENT_THREAD || h == 0 || (h & 3u) || h / 4u > XB_HANDLES || !k->m->sched->handles[h / 4u - 1u].obj) {
        xb_ret(k, XB_STATUS_INVALID_HANDLE);
        return RL_OK;
    }
    uint32_t o = k->m->sched->handles[h / 4u - 1u].obj;
    k->m->sched->handles[h / 4u - 1u].obj = 0;
    ref_drop(k->m, o);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int nt_duplicate(xb_call *k)
{
    uint32_t o = handle_obj(k, A(0));
    if (!o) {
        xb_ret(k, XB_STATUS_INVALID_HANDLE);
        return RL_OK;
    }
    uint32_t h = new_handle(k->m, o);
    if (!h) {
        xb_ret(k, XB_STATUS_INSUFFICIENT_RESOURCES);
        return RL_OK;
    }
    ref_add(k->m, o, false);
    wr(MEM, A(1), h);
    if (A(2) & 1u) {
        k->m->sched->handles[A(0) / 4u - 1u].obj = 0;
        ref_drop(k->m, o);
    }
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int ob_ref_handle(xb_call *k)
{
    uint32_t o = handle_obj(k, A(0)), want = A(1);
    if (!o) {
        xb_ret(k, XB_STATUS_INVALID_HANDLE);
        return RL_OK;
    }
    if (want && type_export(type_of(MEM, o)) != want) {
        xb_ret(k, XB_STATUS_TYPE_MISMATCH);
        return RL_OK;
    }
    ref_add(k->m, o, false);
    wr(MEM, A(2), o);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int ob_ref_pointer(xb_call *k)
{
    uint32_t o = A(0), want = A(1);
    if (want && type_export(type_of(MEM, o)) != want) {
        xb_ret(k, XB_STATUS_TYPE_MISMATCH);
        return RL_OK;
    }
    ref_add(k->m, o, false);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int ob_ref(xb_call *k)
{
    ref_add(k->m, A(0), false);
    return RL_OK;
}

static int ob_deref(xb_call *k)
{
    ref_drop(k->m, A(0));
    return RL_OK;
}

void xb_sched_init(rl_xbox *m)
{
    m->sched = calloc(1, sizeof *m->sched);
}

void xb_sched_destroy(rl_xbox *m)
{
    xb_sched *s = m->sched;
    if (!s)
        return;
    for (uint32_t i = 0; i < XB_THREADS; i++) {
        xb_thread *t = s->threads[i];
        if (!t)
            continue;
        if (t->own_fiber && t != s->cur)
            rl_fiber_free(&t->fiber);
        if (t->own_rt && t->rt && t != s->cur)
            rl_thread_free(t->rt);
        free(t);
    }
    if (s->dpc_rt)
        rl_thread_free(s->dpc_rt);
    free(s);
    m->sched = NULL;
}

const xb_impl_row xb_ps_impls[] = {
    {97, ke_cancel_timer},
    {99, ke_delay},
    {104, ke_current_thread},
    {107, init_dpc},
    {108, init_event},
    {110, init_mutant},
    {112, init_semaphore},
    {113, init_timer},
    {119, ke_insert_dpc},
    {121, ke_is_dpc},
    {123, ke_pulse_event},
    {124, ke_query_base_priority},
    {131, ke_release_mutant},
    {132, ke_release_semaphore},
    {137, ke_remove_dpc},
    {138, ke_reset_event},
    {143, ke_set_base_priority},
    {145, ke_set_event},
    {148, ke_set_priority},
    {149, ke_set_timer},
    {150, ke_set_timer},
    {158, ke_wait_multiple},
    {159, ke_wait_single},
    {163, ki_unlock},
    {185, nt_cancel_timer},
    {186, nt_clear_event},
    {187, nt_close},
    {189, nt_create_event},
    {192, nt_create_mutant},
    {193, nt_create_semaphore},
    {194, nt_create_timer},
    {197, nt_duplicate},
    {205, nt_set_event},
    {209, nt_query_event},
    {213, nt_query_mutant},
    {214, nt_query_semaphore},
    {221, nt_release_mutant},
    {222, nt_release_semaphore},
    {225, nt_set_event},
    {229, nt_set_timer},
    {230, nt_signal_and_wait},
    {233, nt_wait_single},
    {234, nt_wait_single},
    {235, nt_wait_multiple},
    {238, nt_yield},
    {246, ob_ref_handle},
    {248, ob_ref_pointer},
    {250, ob_deref},
    {251, ob_ref},
    {254, ps_create},
    {255, ps_create},
    {258, ps_terminate},
    {0, NULL},
};