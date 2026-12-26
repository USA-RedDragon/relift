/**
 * @file kernel.c
 * @brief The PSP kernel's thread manager, sysmem and clock as high-level
 * code: threads with the firmware's priority rules (a lower number runs
 * first, FIFO within a priority, a thread made ready with a higher priority
 * than the running one preempts it at once), one guest CPU (one thread runs
 * at a time), each thread a guest context on a host fiber of the calling
 * host thread; waits with timeouts on virtual time, semaphores, event flags,
 * mutexes and lightweight mutexes, callbacks run by the CB waits, memory
 * blocks of the user partition, and the system clock.
 *
 * Virtual time advances with the guest instructions a thread runs (counted
 * on its context's clock budget at each kernel call and at the sync points
 * of jumps back), by a fixed cost per kernel call and per read of the system
 * clock, and when every thread waits it jumps to the first timeout, so a run
 * is deterministic.
 * The behaviour and the error codes are the firmware's as pspsdk's headers
 * (BSD) and the pspautotests expected outputs show them.
 */
#include "display.h"

#include <relift/finish.h>

#include <stdlib.h>

/** @brief The return address a thread entry gets: its return ends the thread. */
#define THREAD_RET 0u
/** @brief How deep callbacks nest: a CB wait inside a callback runs callbacks, one inside that does not. */
#define CB_DEPTH 2u
/** @brief The return address a callback gets. */
#define CB_RET 0x08000010u
/** @brief The user partition. */
#define USER_LO 0x08800000u
#define USER_HI 0x0A000000u
/** @brief The uid a deleted lightweight mutex's workarea holds. */
#define LW_DELETED 0xFFFFFFFFu
/** @brief The size of the first thread's stack. */
#define MAIN_STACK 0x40000u

static uint32_t new_uid(rl_psp *m)
{
    uint32_t u = m->next_uid;
    m->next_uid += 2;
    return u;
}

bool rl_psp_str(rl_psp *m, uint32_t va, char *out, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n; i++) {
        uint8_t *p = rl_psp_ptr(m, va + (uint32_t)i, 1);
        if (!p) {
            out[i] = 0;
            return false;
        }
        if (!*p)
            break;
        out[i] = (char)*p;
    }
    out[i] = 0;
    return true;
}

static void copy_name(rl_psp *m, uint32_t va, char out[32]) { rl_psp_str(m, va, out, 32); }

static rl_psp_thread *thread(rl_psp *m, uint32_t uid)
{
    if (uid == 0)
        return m->cur;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++)
        if (m->threads[i] && m->threads[i]->uid == uid && !m->threads[i]->delete_after)
            return m->threads[i];
    return NULL;
}

static rl_psp_obj *obj(rl_psp *m, uint32_t uid, uint32_t kind)
{
    if (!uid)
        return NULL;
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++)
        if (m->objs[i].kind == kind && m->objs[i].uid == uid)
            return &m->objs[i];
    return NULL;
}

static rl_psp_obj *new_obj(rl_psp *m, uint32_t kind)
{
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++)
        if (m->objs[i].kind == PSP_OBJ_FREE) {
            memset(&m->objs[i], 0, sizeof m->objs[i]);
            m->objs[i].kind = kind;
            m->objs[i].uid = new_uid(m);
            return &m->objs[i];
        }
    return NULL;
}

static void reap(rl_psp *m)
{
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (!t || t == m->cur || !t->zombie)
            continue;
        if (t->own_fiber)
            rl_fiber_free(&t->fiber);
        t->own_fiber = false;
        t->zombie = false;
        if (t->delete_after) {
            if (t->rt && t->rt != m->t)
                rl_thread_free(t->rt);
            free(t);
            m->threads[i] = NULL;
        }
    }
}

static void fiber_main(void *arg);
static _Noreturn void stopped(rl_ctx *c);

static rl_psp_thread *best_ready(rl_psp *m)
{
    rl_psp_thread *b = NULL;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (!t || t->status != PSP_READY)
            continue;
        if (!b || t->prio < b->prio || (t->prio == b->prio && t->seq < b->seq))
            b = t;
    }
    return b;
}

static void make_ready(rl_psp *m, rl_psp_thread *t, bool head)
{
    t->status = PSP_READY;
    t->seq = head ? --m->head_seq : ++m->tail_seq;
}

/** @brief An event flag wait that ends unserved still writes the pattern it ended with. */
static void evf_end_bits(rl_psp *m, rl_psp_thread *t)
{
    if (t->wait_type != PSP_WAIT_EVF || !t->wc)
        return;
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++)
        if (m->objs[i].uid == t->wait_id && (m->objs[i].kind == PSP_OBJ_EVF || m->objs[i].kind == PSP_OBJ_FREE)) {
            rl_psp_wr32(m, t->wc, (uint32_t)m->objs[i].count);
            return;
        }
}

static void end_wait(rl_psp *m, rl_psp_thread *t, int32_t result)
{
    if (!t->waiting)
        return;
    if (result != 0)
        evf_end_bits(m, t);
    t->waiting = false;
    t->woken = true;
    t->wait_result = result;
    t->deadline = 0;
    if (t->status & PSP_SUSPENDED)
        t->status = PSP_SUSPENDED;
    else if (t->status == PSP_WAITING)
        make_ready(m, t, false);
}

static rl_psp_thread *first_timeout(rl_psp *m)
{
    rl_psp_thread *b = NULL;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (t && t->waiting && t->deadline && (!b || t->deadline < b->deadline))
            b = t;
    }
    return b;
}

static void left_queue(rl_psp *m, uint32_t type, uint32_t id);

static void expire(rl_psp *m)
{
    for (;;) {
        rl_psp_thread *t = first_timeout(m);
        if (!t || t->deadline > m->now)
            return;
        m->timer_woke = true;
        end_wait(m, t, t->wait_type == PSP_WAIT_DELAY ? 0 : (int32_t)PSP_WAIT_TIMEOUT);
        left_queue(m, t->wait_type, t->wait_id);
    }
}

static _Noreturn void deadlock(rl_psp *m)
{
    fflush(stdout);
    char buf[2048];
    size_t k = 0;
    for (unsigned i = 0; i < RL_PSP_THREADS && k < sizeof buf - 128; i++) {
        rl_psp_thread *t = m->threads[i];
        if (t)
            k += (size_t)snprintf(buf + k, sizeof buf - k, "; thread %08x '%s' status %u wait type %u id %08x", t->uid,
                                  t->name, t->status, t->wait_type, t->wait_id);
    }
    buf[k] = 0;
    rl_stop("deadlock", "no thread can run and no wait times out%s", buf);
}

static rl_psp_obj *first_alarm(rl_psp *m)
{
    rl_psp_obj *b = NULL;
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++)
        if (m->objs[i].kind == PSP_OBJ_ALARM && (!b || m->objs[i].at < b->at))
            b = &m->objs[i];
    return b;
}

/** @brief What going into an alarm handler costs, from its time to its first instruction. */
#define ALARM_ENTRY 20u
/** @brief What leaving an alarm handler costs, from its return to the interrupted code. */
#define ALARM_EXIT 30u

uint32_t rl_psp_intr_call(rl_psp *m, uint32_t fn, uint32_t a0, uint32_t a1)
{
    rl_ctx *c = m->cur->rt->ctx;
    uint32_t keep[offsetof(rl_ctx, pc) / 4];
    memcpy(keep, c, sizeof keep);
    m->in_intr = true;
    c->r[4] = a0;
    c->r[5] = a1;
    c->r[29] = ((keep[29] - 0x200u) & ~15u);
    c->r[31] = CB_RET;
    c->ll_bit = 0;
    uint64_t r = rl_allegrex_call_guest(c, m->mem, fn, CB_RET);
    if (r != RL_OK)
        stopped(c);
    uint32_t v = c->r[2];
    memcpy(c, keep, sizeof keep);
    c->ll_bit = 0;
    m->in_intr = false;
    return v;
}

/**
 * @brief Runs the handlers of the alarms that are due, as the timer
 * interrupt does: on the current thread's context with its registers kept,
 * no thread switch while one runs; a handler that returns a nonzero time
 * goes off again that many microseconds later.
 */
static void run_alarms(rl_psp *m)
{
    if (m->in_intr || m->intr_off || !m->cur || !m->cur->rt)
        return;
    for (;;) {
        rl_psp_obj *a = first_alarm(m);
        if (!a || a->at > m->now)
            return;
        uint32_t uid = a->uid, fn = a->fn, common = a->common;
        m->now += ALARM_ENTRY;
        uint32_t again = rl_psp_intr_call(m, fn, common, rl_psp_arg(m->cur->rt->ctx, 1));
        m->timer_woke = true;
        m->now += ALARM_EXIT;
        rl_psp_obj *o = obj(m, uid, PSP_OBJ_ALARM);
        if (o && again) {
            o->at = o->at + again > m->now ? o->at + again : m->now + again;
            o->len += again;
        } else if (o)
            o->kind = PSP_OBJ_FREE;
        expire(m);
    }
}

static void switch_to(rl_psp *m, rl_psp_thread *next)
{
    rl_psp_thread *prev = m->cur;
    m->cur = next;
    next->status = PSP_RUNNING;
    next->rt->ctx->ll_bit = 0;
    if (next == prev)
        return;
    if (!next->own_fiber && next->rt != m->t) {
        if (rl_fiber_init(&next->fiber, 0, fiber_main, next) != 0)
            rl_stop("host memory", "no host memory for the stack of thread '%s'", next->name);
        snprintf(next->fiber.label, sizeof next->fiber.label, "psp thread %08x", next->uid);
        next->own_fiber = true;
    }
    rl_thread_bind(next->rt);
    rl_fiber_switch(&prev->fiber, &next->fiber);
    reap(m);
}

/** @brief Runs the best ready thread (the current one when it is still the best). */
static void reschedule(rl_psp *m)
{
    for (;;) {
        rl_psp_thread *n = best_ready(m);
        if (m->cur && m->cur->status == PSP_RUNNING && (!n || n->prio >= m->cur->prio))
            return;
        if (n) {
            if (m->cur && m->cur->status == PSP_RUNNING)
                make_ready(m, m->cur, true);
            switch_to(m, n);
            return;
        }
        rl_psp_thread *t = first_timeout(m);
        rl_psp_obj *a = m->intr_off ? NULL : first_alarm(m);
        uint64_t v = m->intr_off ? UINT64_MAX : rl_psp_display_intr_at(m);
        if (v != UINT64_MAX && (!a || v < a->at) && (!t || v <= t->deadline)) {
            if (v > m->now)
                m->now = v;
            rl_psp_display_intr(m);
            expire(m);
            continue;
        }
        if (a && (!t || a->at <= t->deadline)) {
            if (a->at > m->now)
                m->now = a->at;
            run_alarms(m);
            expire(m);
            continue;
        }
        if (!t)
            deadlock(m);
        if (t->deadline > m->now)
            m->now = t->deadline;
        expire(m);
    }
}

/** @brief Lets a thread made ready with a higher priority run now. */
static void preempt(rl_psp *m)
{
    if (!m->dispatch_off && !m->intr_off && !m->in_intr)
        reschedule(m);
}

void rl_psp_tick(rl_psp *m, uint64_t us)
{
    m->now += us;
    expire(m);
}

/** @brief Guest instructions the CPU runs in a microsecond of virtual time (one a cycle at 222 MHz). */
#define INSNS_PER_US 222u
/** @brief The longest budget, in microseconds, a thread gets when no wait times out sooner. */
#define ARM_MAX_US 1000u

void rl_psp_account(rl_psp *m)
{
    rl_psp_thread *t = m->cur;
    if (!t || !t->rt)
        return;
    rl_ctx *c = t->rt->ctx;
    int64_t spent = t->budget_set - c->time.budget;
    t->budget_set = c->time.budget;
    if (spent <= 0)
        return;
    t->insn_frac += (uint64_t)spent;
    m->now += t->insn_frac / INSNS_PER_US;
    t->insn_frac %= INSNS_PER_US;
    expire(m);
}

void rl_psp_arm(rl_psp *m)
{
    rl_psp_thread *t = m->cur;
    if (!t || !t->rt)
        return;
    rl_psp_account(m);
    uint64_t us = ARM_MAX_US;
    rl_psp_thread *w = first_timeout(m);
    if (w && w->deadline > m->now && w->deadline - m->now < us)
        us = w->deadline - m->now;
    rl_psp_obj *a = first_alarm(m);
    if (a && a->at > m->now && a->at - m->now < us)
        us = a->at - m->now;
    uint64_t v = rl_psp_display_intr_at(m);
    if (v != UINT64_MAX && v > m->now && v - m->now < us)
        us = v - m->now;
    int64_t b = (int64_t)(us * INSNS_PER_US) - (int64_t)t->insn_frac;
    t->budget_set = t->rt->ctx->time.budget = b > 0 ? b : 1;
}

void rl_psp_enter(rl_psp *m)
{
    rl_psp_account(m);
    run_alarms(m);
    rl_psp_display_intr(m);
    if (m->timer_woke && !m->dispatch_off && !m->intr_off && !m->in_intr) {
        m->timer_woke = false;
        reschedule(m);
    }
}

int rl_psp_sync(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    (void)next;
    rl_psp *m = c->machine;
    rl_psp_enter(m);
    rl_psp_arm(m);
    return RL_OK;
}

static int run_callbacks(rl_psp *m, rl_ctx *c, rl_psp_thread *t);

/** @brief The shortest time a wait that blocks takes to time out, as the console measures it from the call. */
#define WAIT_TIMEOUT_MIN 205u
/**
 * @brief What a timed-out wait costs past its timeout besides the HLE_COST of
 * its own call and the next one: the three come to the 35 microseconds the
 * console takes from the call to the return.
 */
#define WAIT_TIMEOUT_COST 21u
/** @brief The shortest delay. */
#define DELAY_MIN 200u
/** @brief What a delay costs past its length, from the call to its return. */
#define DELAY_COST 5u
/** @brief What each kernel call costs on the clock, so a thread that keeps calling the kernel lets time pass. */
#define HLE_COST 7u
/** @brief The shortest time an alarm takes to go off. */
#define ALARM_MIN 215u
/** @brief When an alarm goes off past its time from the call: with ALARM_ENTRY, its handler runs about 41 us late. */
#define ALARM_LATE 6u
/** @brief What sceKernelSetAlarm costs besides HLE_COST: the call takes about 42 us. */
#define SET_ALARM_COST 27u
/** @brief A timeout this short times out at once when no other thread can run. */
#define WAIT_TIMEOUT_AT_ONCE 1u

/** @brief The state of a thread's wait, kept while a callback the wait runs waits itself. */
typedef struct outer_wait {
    uint32_t type, id, wa, wb, wc;
    bool waiting, woken, cb_wait, cb_due, nested;
    int32_t result;
    uint64_t seq, deadline;
} outer_wait;

static outer_wait save_wait(rl_psp_thread *t)
{
    outer_wait w = {t->wait_type, t->wait_id, t->wa,         t->wb,      t->wc,      t->waiting, t->woken,
                    t->cb_wait,   t->cb_due,  t->in_callback && (t->waiting || t->woken), t->wait_result,
                    t->wait_seq,  t->deadline};
    return w;
}

static void restore_wait(rl_psp_thread *t, const outer_wait *w)
{
    if (!w->nested)
        return;
    t->wait_type = w->type;
    t->wait_id = w->id;
    t->wa = w->wa;
    t->wb = w->wb;
    t->wc = w->wc;
    t->waiting = w->waiting;
    t->woken = w->woken;
    t->cb_wait = w->cb_wait;
    t->cb_due = w->cb_due;
    t->wait_result = w->result;
    t->wait_seq = w->seq;
    t->deadline = w->deadline;
}

/**
 * @brief The current thread waits until end_wait ends the wait or its
 * timeout passes; a CB wait runs the thread's notified callbacks meanwhile.
 * Returns the wait's result.
 *
 * As the console does, a wait that blocks times out max(timeout, 205) + 35
 * microseconds after the call, never sooner, so a thread that waits with a
 * timeout of 1 stays waiting while the threads it let run make their next
 * calls; a timeout of 0 or 1 when no other thread is ready times out at once
 * and leaves the timeout as it was.
 */
static int32_t wait_on(rl_psp *m, rl_ctx *c, uint32_t type, uint32_t id, uint32_t timeout_va, bool cb)
{
    rl_psp_thread *t = m->cur;
    if (timeout_va && rl_psp_rd32(m, timeout_va) <= WAIT_TIMEOUT_AT_ONCE && !best_ready(m)) {
        if (cb && t->in_callback < CB_DEPTH)
            run_callbacks(m, c, t);
        rl_psp_tick(m, 1);
        return (int32_t)PSP_WAIT_TIMEOUT;
    }
    outer_wait outer = save_wait(t);
    t->wait_type = type;
    t->wait_id = id;
    t->waiting = true;
    t->woken = false;
    t->cb_wait = cb;
    t->wait_seq = ++m->wait_seq;
    t->deadline = 0;
    uint64_t deadline = 0;
    if (timeout_va) {
        uint32_t us = rl_psp_rd32(m, timeout_va);
        t->deadline = deadline = m->now + (us > WAIT_TIMEOUT_MIN ? us : WAIT_TIMEOUT_MIN) + WAIT_TIMEOUT_COST;
    }
    t->cb_due = true;
    for (;;) {
        if (cb && t->in_callback < CB_DEPTH && t->cb_due) {
            t->cb_due = false;
            run_callbacks(m, c, t);
        }
        if (t->woken)
            break;
        t->status = (t->status & PSP_SUSPENDED) ? (PSP_WAITING | PSP_SUSPENDED) : PSP_WAITING;
        reschedule(m);
    }
    if (timeout_va) {
        uint32_t us = rl_psp_rd32(m, timeout_va);
        uint64_t left = deadline > m->now ? deadline - m->now : 0;
        rl_psp_wr32(m, timeout_va, t->wait_result == (int32_t)PSP_WAIT_TIMEOUT ? 0 : left < us ? (uint32_t)left : us);
    }
    int32_t result = t->wait_result;
    t->wait_type = PSP_WAIT_NONE;
    t->wait_id = 0;
    t->cb_wait = false;
    t->woken = false;
    restore_wait(t, &outer);
    return result;
}

static uint32_t waiters(rl_psp *m, uint32_t type, uint32_t id)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (t && t->waiting && t->wait_type == type && t->wait_id == id)
            n++;
    }
    return n;
}

/** @brief The waiter on (type, id) to serve next: by priority when prio_order, else first come. */
static rl_psp_thread *next_waiter(rl_psp *m, uint32_t type, uint32_t id, bool prio_order, rl_psp_thread *after)
{
    rl_psp_thread *b = NULL;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (!t || !t->waiting || t->wait_type != type || t->wait_id != id)
            continue;
        if (after && (prio_order ? (t->prio < after->prio || (t->prio == after->prio && t->wait_seq <= after->wait_seq))
                                 : t->wait_seq <= after->wait_seq))
            continue;
        if (!b || (prio_order ? (t->prio < b->prio || (t->prio == b->prio && t->wait_seq < b->wait_seq))
                              : t->wait_seq < b->wait_seq))
            b = t;
    }
    return b;
}

static void wake_all(rl_psp *m, uint32_t type, uint32_t id, int32_t result)
{
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (t && t->waiting && t->wait_type == type && t->wait_id == id)
            end_wait(m, t, result);
    }
}

/** @brief Ends the process after lifted code returned RL_PENDING: with the exit status it set, or as a stop. */
static _Noreturn void stopped(rl_ctx *c)
{
    rl_pending *p = &rl_common(c)->pend;
    fflush(stdout);
    if (p->kind == RL_PEND_EXIT_PROCESS) {
        rl_process_exit(p->code);
        rl_finish_exit(p->code);
    }
    rl_stop("psp", "a thread stopped (pending kind %u at 0x%08llx)", p->kind, (unsigned long long)p->pc);
}

/** @brief Runs t's notified callbacks, the oldest first, as a CB wait does. Returns how many ran. */
static int run_callbacks(rl_psp *m, rl_ctx *c, rl_psp_thread *t)
{
    int ran = 0;
    for (;;) {
        rl_psp_obj *o = NULL;
        for (unsigned i = 0; i < RL_PSP_OBJECTS; i++) {
            rl_psp_obj *x = &m->objs[i];
            if (x->kind == PSP_OBJ_CALLBACK && x->owner == t->uid && x->notify_count > 0 && (!o || x->uid < o->uid))
                o = x;
        }
        if (!o)
            break;
        uint32_t keep[offsetof(rl_ctx, pc) / 4];
        memcpy(keep, c, sizeof keep);
        uint32_t count = (uint32_t)o->notify_count, arg = o->arg, uid = o->uid;
        o->notify_count = 0;
        o->arg = 0;
        c->r[4] = count;
        c->r[5] = arg;
        c->r[6] = o->common;
        c->r[29] = ((keep[29] - 0x200u) & ~15u);
        c->r[31] = CB_RET;
        c->ll_bit = 0;
        t->in_callback++;
        uint64_t r = rl_allegrex_call_guest(c, m->mem, o->fn, CB_RET);
        t->in_callback--;
        if (r != RL_OK)
            stopped(c);
        uint32_t v0 = c->r[2];
        memcpy(c, keep, sizeof keep);
        c->ll_bit = 0;
        ran++;
        rl_psp_obj *again = obj(m, uid, PSP_OBJ_CALLBACK);
        if (again && v0 != 0)
            again->kind = PSP_OBJ_FREE;
    }
    return ran;
}

static rl_psp_thread *alloc_thread(rl_psp *m)
{
    for (unsigned i = 0; i < RL_PSP_THREADS; i++)
        if (!m->threads[i]) {
            rl_psp_thread *t = calloc(1, sizeof *t);
            if (!t)
                return NULL;
            m->threads[i] = t;
            return t;
        }
    return NULL;
}

static int block_index(rl_psp *m, uint32_t uid)
{
    for (uint32_t i = 0; i < m->nblocks; i++)
        if (m->blocks[i].uid == uid)
            return (int)i;
    return -1;
}

static bool overlaps(rl_psp *m, uint32_t a, uint32_t n)
{
    if (a < m->image_hi && m->image_lo < a + n)
        return true;
    for (uint32_t i = 0; i < m->nblocks; i++)
        if (a < m->blocks[i].addr + m->blocks[i].size && m->blocks[i].addr < a + n)
            return true;
    return false;
}

/** @brief The first used range of the user partition that ends after from: its start (from at the latest) and *end. */
static uint32_t next_used(rl_psp *m, uint32_t from, uint32_t *end)
{
    uint32_t lo = USER_HI, hi = USER_HI;
    if (m->image_hi > from && m->image_lo < lo) {
        lo = m->image_lo < from ? from : m->image_lo;
        hi = m->image_hi;
    }
    for (uint32_t i = 0; i < m->nblocks; i++) {
        uint32_t a = m->blocks[i].addr, e = a + m->blocks[i].size;
        if (e > from && a < lo) {
            lo = a < from ? from : a;
            hi = e;
        }
    }
    *end = hi;
    return lo;
}

static uint32_t free_sizes(rl_psp *m, uint32_t *total)
{
    uint32_t best = 0, sum = 0, at = USER_LO;
    while (at < USER_HI) {
        uint32_t end, lo = next_used(m, at, &end);
        uint32_t gap = lo - at;
        sum += gap;
        if (gap > best)
            best = gap;
        at = end > lo ? end : lo + 1;
        if (lo >= USER_HI)
            break;
    }
    *total = sum;
    return best;
}

/** @brief Allocates size bytes (rounded to 256): type 0 lowest, 1 highest, 2 at addr. Returns the address or 0. */
static uint32_t mem_alloc(rl_psp *m, const char *name, uint32_t type, uint32_t size, uint32_t addr, uint32_t *uid)
{
    if (m->nblocks == RL_PSP_BLOCKS || size == 0)
        return 0;
    size = (size + 255u) & ~255u;
    uint32_t found = 0;
    if (type == 2) {
        addr = (addr + 255u) & ~255u;
        if (addr >= USER_LO && addr + size <= USER_HI && addr + size > addr && !overlaps(m, addr, size))
            found = addr;
    } else {
        uint32_t at = USER_LO;
        while (at < USER_HI) {
            uint32_t end, lo = next_used(m, at, &end);
            uint32_t a0 = (at + 255u) & ~255u;
            if (lo > a0 && lo - a0 >= size) {
                if (type == 1)
                    found = (lo - size) & ~255u;
                else if (!found)
                    found = a0;
                if (type == 0)
                    break;
            }
            if (lo >= USER_HI)
                break;
            at = end > lo ? end : lo + 1;
        }
    }
    if (!found)
        return 0;
    rl_psp_block *b = &m->blocks[m->nblocks++];
    memset(b, 0, sizeof *b);
    b->uid = new_uid(m);
    b->addr = found;
    b->size = size;
    snprintf(b->name, sizeof b->name, "%s", name);
    if (uid)
        *uid = b->uid;
    return found;
}

static void mem_free(rl_psp *m, int i)
{
    m->blocks[i] = m->blocks[--m->nblocks];
}

static void mem_free_addr(rl_psp *m, uint32_t addr)
{
    for (uint32_t i = 0; i < m->nblocks; i++)
        if (m->blocks[i].addr == addr) {
            mem_free(m, (int)i);
            return;
        }
}

int rl_psp_kernel_start(rl_psp *m, rl_ctx *c)
{
    rl_fiber_thread_init();
    rl_psp_thread *t = alloc_thread(m);
    if (!t)
        return -1;
    t->uid = new_uid(m);
    snprintf(t->name, sizeof t->name, "user_main");
    t->attr = 0x80000000u;
    t->init_prio = t->prio = 0x20;
    t->stack_size = MAIN_STACK;
    t->stack = mem_alloc(m, "stack", 1, MAIN_STACK, 0, NULL);
    t->entry = 0;
    t->gp = m->gp;
    t->rt = m->t;
    t->status = PSP_RUNNING;
    t->exit_status = PSP_DORMANT;
    m->cur = t;
    if (!t->stack)
        return -1;
    c->r[29] = t->stack + MAIN_STACK - 0x40u;
    return 0;
}

static void mutex_hand(rl_psp *m, rl_psp_obj *o, uint32_t type);

/** @brief A thread that ends lets go of the mutexes it holds: each passes to its next waiter. */
static void release_mutexes(rl_psp *m, rl_psp_thread *t)
{
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++) {
        rl_psp_obj *o = &m->objs[i];
        if (o->kind == PSP_OBJ_MUTEX && o->count && o->owner == t->uid) {
            o->count = 0;
            o->owner = 0;
            mutex_hand(m, o, PSP_WAIT_MUTEX);
        }
    }
}

static _Noreturn void exit_current(rl_psp *m, uint32_t status, bool del)
{
    rl_psp_thread *t = m->cur;
    release_mutexes(m, t);
    t->status = PSP_DORMANT_STATE;
    t->exit_status = status;
    t->zombie = true;
    t->delete_after = del;
    wake_all(m, PSP_WAIT_THREADEND, t->uid, (int32_t)status);
    for (unsigned i = 0; i < RL_PSP_OBJECTS; i++)
        if (m->objs[i].kind == PSP_OBJ_CALLBACK && m->objs[i].owner == t->uid)
            m->objs[i].kind = PSP_OBJ_FREE;
    if (del && t->stack)
        mem_free_addr(m, t->stack);
    reschedule(m);
    rl_stop("psp", "thread %08x ran again after it ended", t->uid);
}

_Noreturn void rl_psp_thread_end(rl_psp *m, int r)
{
    rl_ctx *c = m->cur->rt->ctx;
    if (r != RL_OK)
        stopped(c);
    bool alive = false;
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (t && t != m->cur && t->status != PSP_DORMANT_STATE)
            alive = true;
    }
    if (!alive) {
        fflush(stdout);
        fprintf(stderr, "psp: every thread has ended without sceKernelExitGame\n");
        rl_process_exit(0);
        rl_finish_exit(0);
    }
    exit_current(m, c->r[2], false);
}

static void fiber_main(void *arg)
{
    rl_psp_thread *t = arg;
    rl_psp *m = t->rt->ctx->machine;
    reap(m);
    rl_psp_arm(m);
    int r = rl_allegrex_run(t->rt->ctx, m->mem, t->entry);
    rl_psp_thread_end(m, r);
}

static void info_thread(rl_psp *m, rl_psp_thread *t, uint32_t va)
{
    uint32_t size = rl_psp_rd32(m, va);
    uint8_t buf[108];
    memset(buf, 0, sizeof buf);
    uint32_t full = m->sdk_version > 0x2060010u ? 108u : 104u;
    uint32_t w[] = {t->attr,       t->status == PSP_RUNNING ? 1u : t->status,
                    t->entry,      t->stack,
                    t->stack_size, t->gp,
                    t->init_prio,  t->prio,
                    t->wait_type,  t->wait_id,
                    (uint32_t)t->wakeups, t->exit_status};
    memcpy(buf, &full, 4);
    memcpy(buf + 4, t->name, 32);
    memcpy(buf + 36, w, sizeof w);
    memcpy(buf + 100, &t->release_count, 4);
    uint32_t n = size < full ? size : full;
    uint8_t *p = rl_psp_ptr(m, va, n);
    if (p)
        memcpy(p, buf, n);
}

static int32_t create_thread(rl_psp *m, rl_ctx *c)
{
    uint32_t name = rl_psp_arg(c, 0), entry = rl_psp_arg(c, 1), prio = rl_psp_arg(c, 2), stack = rl_psp_arg(c, 3),
             attr = rl_psp_arg(c, 4);
    if (!name)
        return (int32_t)PSP_ERROR;
    if (attr & ~0xF8F060FFu)
        return (int32_t)PSP_ILLEGAL_ATTR;
    attr &= 0x00706000u;
    if (stack < 0x200u)
        return (int32_t)PSP_ILLEGAL_STACK_SIZE;
    if (prio < 0x08 || prio > 0x77)
        return (int32_t)PSP_ILLEGAL_PRIORITY;
    if (!entry || (entry & 3) || !rl_psp_plain(entry, 4))
        return (int32_t)PSP_ILLEGAL_ENTRY;
    stack = (stack + 0xFFu) & ~0xFFu;
    rl_psp_thread *t = alloc_thread(m);
    if (!t)
        return (int32_t)PSP_NO_MEMORY;
    t->stack = mem_alloc(m, "stack", 1, stack, 0, NULL);
    t->rt = rl_thread_alloc();
    if (!t->stack || !t->rt) {
        if (t->stack)
            mem_free_addr(m, t->stack);
        for (unsigned i = 0; i < RL_PSP_THREADS; i++)
            if (m->threads[i] == t)
                m->threads[i] = NULL;
        free(t);
        return (int32_t)PSP_NO_MEMORY;
    }
    t->rt->ctx->machine = m;
    t->rt->ctx->time.budget = INT64_MAX / 2;
    t->uid = new_uid(m);
    copy_name(m, name, t->name);
    t->attr = attr | 0x800000FFu;
    t->entry = entry;
    t->stack_size = stack;
    t->gp = m->gp;
    t->init_prio = t->prio = prio;
    t->status = PSP_DORMANT_STATE;
    t->exit_status = PSP_DORMANT;
    if (!(attr & 0x00100000u)) {
        uint8_t *p = rl_psp_ptr(m, t->stack, stack);
        if (p)
            memset(p, 0xFF, stack);
    }
    rl_psp_wr32(m, t->stack, t->uid);
    return (int32_t)t->uid;
}

/**
 * @brief Starts a dormant thread: when it is better than the caller it runs
 * at once, even while dispatch is suspended, as the console does; no other
 * ready thread runs (one a terminate woke waits for the caller to block).
 */
static int32_t start_thread(rl_psp *m, rl_ctx *c)
{
    rl_psp_thread *t = thread(m, rl_psp_arg(c, 0));
    if (!t || rl_psp_arg(c, 0) == 0)
        return (int32_t)(rl_psp_arg(c, 0) == 0 ? PSP_ILLEGAL_THID : PSP_UNKNOWN_THID);
    if (t->status != PSP_DORMANT_STATE)
        return (int32_t)PSP_NOT_DORMANT;
    uint32_t len = rl_psp_arg(c, 1), argp = rl_psp_arg(c, 2);
    if ((int32_t)len < 0 || (argp && len && (argp >= 0x80000000u || !rl_psp_ptr(m, argp, len))))
        return (int32_t)PSP_ILLEGAL_ADDR;
    if (t->own_fiber) {
        rl_fiber_free(&t->fiber);
        t->own_fiber = false;
        t->zombie = false;
    }
    rl_ctx *x = t->rt->ctx;
    memset(x->r, 0, sizeof x->r);
    x->hi = x->lo = 0;
    x->cp0_status = 0x20000000u;
    uint32_t end = t->stack + t->stack_size, sp = end - 0x100u;
    rl_psp_wr32(m, end - 0x40u, t->uid);
    rl_psp_wr32(m, end - 0x38u, t->stack);
    uint32_t a1 = 0;
    if (argp && len) {
        sp = (sp - len) & ~15u;
        uint8_t *src = rl_psp_ptr(m, argp, len), *dst = rl_psp_ptr(m, sp, len);
        if (src && dst)
            memmove(dst, src, len);
        a1 = sp;
    }
    x->r[4] = a1 ? len : 0;
    x->r[5] = a1;
    x->r[28] = t->gp;
    x->r[26] = sp;
    x->r[29] = sp - 0x40u;
    x->r[31] = THREAD_RET;
    t->prio = t->init_prio;
    t->wakeups = 0;
    t->exit_status = PSP_NOT_DORMANT;
    make_ready(m, t, false);
    rl_psp_ret(c, 0);
    if (!m->intr_off && !m->in_intr && t->prio < m->cur->prio) {
        make_ready(m, m->cur, true);
        switch_to(m, t);
    }
    return 0;
}

static int32_t terminate(rl_psp *m, uint32_t uid, bool del)
{
    rl_psp_thread *t = thread(m, uid);
    if (uid == 0 || (t && t == m->cur))
        return (int32_t)PSP_ILLEGAL_THID;
    if (!t)
        return (int32_t)PSP_UNKNOWN_THID;
    if (t->status == PSP_DORMANT_STATE && !del)
        return (int32_t)PSP_DORMANT;
    bool was_waiting = t->waiting;
    uint32_t type = t->wait_type, wid = t->wait_id;
    t->waiting = false;
    t->woken = false;
    t->status = PSP_DORMANT_STATE;
    t->exit_status = PSP_THREAD_TERMINATED;
    t->wait_type = PSP_WAIT_NONE;
    t->wait_id = 0;
    if (was_waiting)
        left_queue(m, type, wid);
    release_mutexes(m, t);
    t->zombie = true;
    t->delete_after = del;
    wake_all(m, PSP_WAIT_THREADEND, t->uid, (int32_t)PSP_THREAD_TERMINATED);
    if (del && t->stack)
        mem_free_addr(m, t->stack);
    reap(m);
    return 0;
}

static int32_t delete_thread(rl_psp *m, uint32_t uid)
{
    rl_psp_thread *t = thread(m, uid);
    if (!t)
        return (int32_t)PSP_UNKNOWN_THID;
    if (t->status != PSP_DORMANT_STATE)
        return (int32_t)PSP_NOT_DORMANT;
    t->zombie = true;
    t->delete_after = true;
    if (t->stack)
        mem_free_addr(m, t->stack);
    reap(m);
    return 0;
}

static int32_t sema_create(rl_psp *m, rl_ctx *c)
{
    uint32_t name = rl_psp_arg(c, 0), attr = rl_psp_arg(c, 1);
    int32_t init = (int32_t)rl_psp_arg(c, 2), max = (int32_t)rl_psp_arg(c, 3);
    if (!name)
        return (int32_t)PSP_ERROR;
    if (attr & ~0x1FFu)
        return (int32_t)PSP_ILLEGAL_ATTR;
    rl_psp_obj *o = new_obj(m, PSP_OBJ_SEMA);
    if (!o)
        return (int32_t)PSP_NO_MEMORY;
    copy_name(m, name, o->name);
    o->attr = attr;
    o->init = o->count = init;
    o->max = max;
    return (int32_t)o->uid;
}

/** @brief What a semaphore's count would be after its waiters took what `count` can serve. */
static int64_t sema_left(rl_psp *m, rl_psp_obj *o, int64_t count)
{
    rl_psp_thread *t = NULL;
    for (;;) {
        t = next_waiter(m, PSP_WAIT_SEMA, o->uid, o->attr & 0x100u, t);
        if (!t || (int64_t)t->wa > count)
            return count;
        count -= t->wa;
    }
}

static bool sema_serve(rl_psp *m, rl_psp_obj *o)
{
    bool any = false;
    for (;;) {
        rl_psp_thread *t = next_waiter(m, PSP_WAIT_SEMA, o->uid, o->attr & 0x100u, NULL);
        if (!t || (int32_t)t->wa > o->count)
            return any;
        o->count -= (int32_t)t->wa;
        end_wait(m, t, 0);
        any = true;
    }
}

/** @brief A waiter left the queue of (type, id) without being served: the ones behind it may be served now. */
static void left_queue(rl_psp *m, uint32_t type, uint32_t id)
{
    rl_psp_obj *o = type == PSP_WAIT_SEMA ? obj(m, id, PSP_OBJ_SEMA) : NULL;
    if (o)
        sema_serve(m, o);
    o = type == PSP_WAIT_LWMUTEX ? obj(m, id, PSP_OBJ_LWMUTEX) : NULL;
    if (o)
        rl_psp_wr32(m, o->workarea + 12, waiters(m, type, id));
}

static int32_t sema_wait(rl_psp *m, rl_ctx *c, bool cb)
{
    rl_psp_obj *o = obj(m, rl_psp_arg(c, 0), PSP_OBJ_SEMA);
    int32_t n = (int32_t)rl_psp_arg(c, 1);
    if (!o)
        return (int32_t)PSP_UNKNOWN_SEMID;
    if (m->dispatch_off)
        return (int32_t)PSP_CAN_NOT_WAIT;
    if (n <= 0 || n > o->max)
        return (int32_t)PSP_ILLEGAL_COUNT;
    if (o->count >= n && !waiters(m, PSP_WAIT_SEMA, o->uid)) {
        o->count -= n;
        if (cb)
            run_callbacks(m, c, m->cur);
        return 0;
    }
    m->cur->wa = (uint32_t)n;
    return wait_on(m, c, PSP_WAIT_SEMA, o->uid, rl_psp_arg(c, 2), cb);
}

static void put_info(rl_psp *m, uint32_t va, const rl_psp_obj *o, const uint32_t *w, unsigned nw, uint32_t full)
{
    uint32_t size = rl_psp_rd32(m, va);
    uint8_t buf[96];
    memset(buf, 0, sizeof buf);
    memcpy(buf, &full, 4);
    memcpy(buf + 4, o->name, 32);
    memcpy(buf + 36, w, 4u * nw);
    uint32_t n = size < full ? size : full;
    uint8_t *p = rl_psp_ptr(m, va, n);
    if (p)
        memcpy(p, buf, n);
}

static int32_t evf_create(rl_psp *m, rl_ctx *c)
{
    uint32_t name = rl_psp_arg(c, 0), attr = rl_psp_arg(c, 1);
    if (!name)
        return (int32_t)PSP_ERROR;
    if (attr & ~0x2FFu)
        return (int32_t)PSP_ILLEGAL_ATTR;
    rl_psp_obj *o = new_obj(m, PSP_OBJ_EVF);
    if (!o)
        return (int32_t)PSP_NO_MEMORY;
    copy_name(m, name, o->name);
    o->attr = attr;
    o->init = o->count = (int32_t)rl_psp_arg(c, 2);
    return (int32_t)o->uid;
}

static bool evf_match(rl_psp_obj *o, uint32_t bits, uint32_t mode)
{
    uint32_t cur = (uint32_t)o->count;
    return (mode & 1) ? (cur & bits) != 0 : (cur & bits) == bits;
}

static void evf_take(rl_psp *m, rl_psp_obj *o, uint32_t bits, uint32_t mode, uint32_t out)
{
    if (out)
        rl_psp_wr32(m, out, (uint32_t)o->count);
    if (mode & 0x10)
        o->count = 0;
    else if (mode & 0x20)
        o->count = (int32_t)((uint32_t)o->count & ~bits);
}

static void evf_serve(rl_psp *m, rl_psp_obj *o)
{
    rl_psp_thread *t = NULL;
    for (;;) {
        t = next_waiter(m, PSP_WAIT_EVF, o->uid, o->attr & 0x100u, t);
        if (!t)
            return;
        if (evf_match(o, t->wa, t->wb)) {
            evf_take(m, o, t->wa, t->wb, t->wc);
            end_wait(m, t, 0);
        }
    }
}

static int32_t evf_wait(rl_psp *m, rl_ctx *c, bool cb, bool poll)
{
    rl_psp_obj *o = obj(m, rl_psp_arg(c, 0), PSP_OBJ_EVF);
    uint32_t bits = rl_psp_arg(c, 1), mode = rl_psp_arg(c, 2), out = rl_psp_arg(c, 3);
    if ((mode & ~0x31u) || (mode & 0x30u) == 0x30u)
        return (int32_t)PSP_ILLEGAL_MODE;
    if (bits == 0)
        return (int32_t)PSP_EVF_ILPAT;
    if (!o)
        return (int32_t)PSP_UNKNOWN_EVFID;
    if (!poll && m->dispatch_off)
        return (int32_t)PSP_CAN_NOT_WAIT;
    if (!(o->attr & 0x200u) && waiters(m, PSP_WAIT_EVF, o->uid))
        return (int32_t)PSP_EVF_MULTI;
    if (evf_match(o, bits, mode)) {
        evf_take(m, o, bits, mode, out);
        if (cb)
            run_callbacks(m, c, m->cur);
        return 0;
    }
    if (poll) {
        if (out)
            rl_psp_wr32(m, out, (uint32_t)o->count);
        return (int32_t)PSP_EVF_COND;
    }
    m->cur->wa = bits;
    m->cur->wb = mode;
    m->cur->wc = out;
    return wait_on(m, c, PSP_WAIT_EVF, o->uid, rl_psp_arg(c, 4), cb);
}

static int32_t mutex_create(rl_psp *m, rl_ctx *c, bool lw)
{
    uint32_t wa = lw ? rl_psp_arg(c, 0) : 0;
    uint32_t name = rl_psp_arg(c, lw ? 1 : 0), attr = rl_psp_arg(c, lw ? 2 : 1);
    int32_t init = (int32_t)rl_psp_arg(c, lw ? 3 : 2);
    if (!name)
        return (int32_t)PSP_ERROR;
    if (attr & (lw ? ~0x3FFu : ~0xBFFu))
        return (int32_t)PSP_ILLEGAL_ATTR;
    if (init < 0 || (init > 1 && !(attr & 0x200u)))
        return (int32_t)(lw ? PSP_ILLEGAL_COUNT : PSP_ILLEGAL_COUNT);
    rl_psp_obj *o = new_obj(m, lw ? PSP_OBJ_LWMUTEX : PSP_OBJ_MUTEX);
    if (!o)
        return (int32_t)PSP_NO_MEMORY;
    copy_name(m, name, o->name);
    o->attr = attr;
    o->init = o->count = init;
    o->owner = init ? m->cur->uid : 0;
    o->workarea = wa;
    if (lw) {
        rl_psp_wr32(m, wa, (uint32_t)init);
        rl_psp_wr32(m, wa + 4, o->owner);
        rl_psp_wr32(m, wa + 8, attr);
        rl_psp_wr32(m, wa + 12, 0);
        rl_psp_wr32(m, wa + 16, o->uid);
        rl_psp_wr32(m, wa + 20, 0);
        rl_psp_wr32(m, wa + 24, 0);
        rl_psp_wr32(m, wa + 28, 0);
        return 0;
    }
    return (int32_t)o->uid;
}

static void lw_sync(rl_psp *m, rl_psp_obj *o)
{
    if (o->kind != PSP_OBJ_LWMUTEX)
        return;
    rl_psp_wr32(m, o->workarea, (uint32_t)o->count);
    rl_psp_wr32(m, o->workarea + 4, o->owner);
    rl_psp_wr32(m, o->workarea + 12, waiters(m, PSP_WAIT_LWMUTEX, o->uid));
}

static rl_psp_obj *lw_of(rl_psp *m, uint32_t wa)
{
    if (!rl_psp_ptr(m, wa, 32))
        return NULL;
    return obj(m, rl_psp_rd32(m, wa + 16), PSP_OBJ_LWMUTEX);
}

/**
 * @brief A lightweight mutex as its workarea holds it: the count, owner and
 * attributes live in the guest's workarea (the firmware locks and unlocks it
 * there without the kernel), and its uid names the kernel object a thread
 * blocks on.
 */
static rl_psp_obj lw_view(rl_psp *m, uint32_t wa)
{
    rl_psp_obj v;
    memset(&v, 0, sizeof v);
    v.kind = PSP_OBJ_LWMUTEX;
    v.workarea = wa;
    v.count = (int32_t)rl_psp_rd32(m, wa);
    v.owner = rl_psp_rd32(m, wa + 4);
    v.attr = rl_psp_rd32(m, wa + 8);
    v.uid = rl_psp_rd32(m, wa + 16);
    return v;
}

static void mutex_hand(rl_psp *m, rl_psp_obj *o, uint32_t type)
{
    rl_psp_thread *t = next_waiter(m, type, o->uid, o->attr & 0x100u, NULL);
    for (; t; t = next_waiter(m, type, o->uid, o->attr & 0x100u, t)) {
        o->count = (int32_t)t->wa;
        o->owner = t->uid;
        end_wait(m, t, 0);
        break;
    }
}

static int32_t mutex_lock(rl_psp *m, rl_ctx *c, rl_psp_obj *o, int32_t n, bool lw, int mode, uint32_t timeout)
{
    uint32_t type = lw ? PSP_WAIT_LWMUTEX : PSP_WAIT_MUTEX;
    if (!o)
        return (int32_t)(lw ? PSP_LWMUTEX_NOT_FOUND : PSP_UNKNOWN_MUTEXID);
    if (n <= 0 || (n > 1 && !(o->attr & 0x200u)))
        return (int32_t)PSP_ILLEGAL_COUNT;
    uint32_t me = m->cur->uid;
    if (o->count == 0) {
        o->count = n;
        o->owner = me;
        lw_sync(m, o);
        return 0;
    }
    if (o->owner == me) {
        if (!(o->attr & 0x200u))
            return (int32_t)(lw ? PSP_LWMUTEX_RECURSIVE : PSP_MUTEX_RECURSIVE);
        if ((int64_t)o->count + n > INT32_MAX)
            return (int32_t)(lw ? PSP_LWMUTEX_LOCK_OVERFLOW : PSP_MUTEX_LOCK_OVERFLOW);
        o->count += n;
        lw_sync(m, o);
        return 0;
    }
    if (mode == 0)
        return (int32_t)(lw ? PSP_LWMUTEX_LOCKED : PSP_MUTEX_LOCKED);
    if (lw && !obj(m, o->uid, PSP_OBJ_LWMUTEX))
        return (int32_t)PSP_LWMUTEX_NOT_FOUND;
    if (m->dispatch_off)
        return (int32_t)PSP_CAN_NOT_WAIT;
    m->cur->wa = (uint32_t)n;
    if (lw)
        rl_psp_wr32(m, o->workarea + 12, waiters(m, type, o->uid) + 1);
    int32_t r = wait_on(m, c, type, o->uid, timeout, mode == 2);
    if (lw)
        rl_psp_wr32(m, o->workarea + 12, waiters(m, type, o->uid));
    return r;
}

static int32_t lw_lock(rl_psp *m, rl_ctx *c, uint32_t wa, int32_t n, int mode, uint32_t timeout)
{
    if (!rl_psp_ptr(m, wa, 32) || rl_psp_rd32(m, wa + 16) == LW_DELETED)
        return (int32_t)PSP_LWMUTEX_NOT_FOUND;
    rl_psp_obj v = lw_view(m, wa);
    return mutex_lock(m, c, &v, n, true, mode, timeout);
}

static int32_t mutex_unlock(rl_psp *m, rl_psp_obj *o, int32_t n, bool lw)
{
    if (!o)
        return (int32_t)(lw ? PSP_LWMUTEX_NOT_FOUND : PSP_UNKNOWN_MUTEXID);
    if (n <= 0 || (n > 1 && !(o->attr & 0x200u)))
        return (int32_t)PSP_ILLEGAL_COUNT;
    if (o->count == 0 || o->owner != m->cur->uid)
        return (int32_t)(lw ? PSP_LWMUTEX_UNLOCKED : PSP_MUTEX_UNLOCKED);
    if (o->count < n)
        return (int32_t)(lw ? PSP_LWMUTEX_UNLOCK_UNDERFLOW : PSP_MUTEX_UNLOCK_UNDERFLOW);
    o->count -= n;
    if (o->count == 0) {
        o->owner = 0;
        mutex_hand(m, o, lw ? PSP_WAIT_LWMUTEX : PSP_WAIT_MUTEX);
    }
    lw_sync(m, o);
    return 0;
}

static int32_t lw_unlock(rl_psp *m, uint32_t wa, int32_t n)
{
    if (!rl_psp_ptr(m, wa, 32) || rl_psp_rd32(m, wa + 16) == LW_DELETED)
        return (int32_t)PSP_LWMUTEX_NOT_FOUND;
    rl_psp_obj v = lw_view(m, wa);
    return mutex_unlock(m, &v, n, true);
}

/** @brief The calendar time (Unix seconds, 2011-01-01) virtual time 0 stands for. */
#define CLOCK_EPOCH 1293840000u
/** @brief The Unix epoch in RTC ticks (microseconds since 0001-01-01). */
#define RTC_UNIX_EPOCH 62135596800000000ull

static uint64_t rd64(rl_psp *m, uint32_t va)
{
    return rl_psp_rd32(m, va) | (uint64_t)rl_psp_rd32(m, va + 4) << 32;
}

static void wr64(rl_psp *m, uint32_t va, uint64_t v)
{
    rl_psp_wr32(m, va, (uint32_t)v);
    rl_psp_wr32(m, va + 4, (uint32_t)(v >> 32));
}

/** @brief Formats the guest printf string at fmt with the arguments from register a1 on (Kprintf and sceKernelPrintf). */
static size_t guest_format(rl_psp *m, rl_ctx *c, char *out, size_t cap)
{
    char f[512];
    rl_psp_str(m, rl_psp_arg(c, 0), f, sizeof f);
    unsigned ai = 1;
    size_t k = 0;
    for (const char *p = f; *p && k + 1 < cap; p++) {
        if (*p != '%') {
            out[k++] = *p;
            continue;
        }
        char spec[16] = "%";
        unsigned s = 1;
        p++;
        while (*p && strchr("-+ #0123456789.l", *p) && s < 12)
            spec[s++] = *p++;
        if (!*p)
            break;
        if (*p == '%') {
            out[k++] = '%';
            continue;
        }
        uint32_t v = ai < 8 ? rl_psp_arg(c, ai) : 0;
        ai++;
        char tmp[256];
        int n;
        spec[s] = 0;
        if (*p == 's') {
            char str[200];
            if (!rl_psp_str(m, v, str, sizeof str))
                snprintf(str, sizeof str, "(null)");
            spec[s++] = 's';
            spec[s] = 0;
            n = snprintf(tmp, sizeof tmp, spec, str);
        } else {
            char conv = *p == 'p' ? 'x' : *p;
            size_t j = 1;
            for (size_t i = 1; i < s; i++)
                if (spec[i] != 'l')
                    spec[j++] = spec[i];
            spec[j++] = conv;
            spec[j] = 0;
            if (conv == 'd' || conv == 'i')
                n = snprintf(tmp, sizeof tmp, spec, (int32_t)v);
            else if (conv == 'c')
                n = snprintf(tmp, sizeof tmp, spec, (int)v);
            else
                n = snprintf(tmp, sizeof tmp, spec, v);
        }
        for (int i = 0; i < n && k + 1 < cap && i < (int)sizeof tmp - 1; i++)
            out[k++] = tmp[i];
    }
    out[k] = 0;
    return k;
}

#define RET(v)                                                                                                         \
    do {                                                                                                               \
        rl_psp_ret(c, (uint32_t)(v));                                                                                  \
        return true;                                                                                                   \
    } while (0)

bool rl_psp_kernel_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc)
{
    *rc = 0;
    rl_psp_tick(m, HLE_COST);
    uint32_t a0 = rl_psp_arg(c, 0), a1 = rl_psp_arg(c, 1), a2 = rl_psp_arg(c, 2);
    rl_psp_thread *me = m->cur;
    switch (id) {
    case RL_PSP_HLE_CREATE_THREAD:
        RET(create_thread(m, c));
    case RL_PSP_HLE_START_THREAD: {
        int32_t r = start_thread(m, c);
        RET(r);
    }
    case RL_PSP_HLE_EXIT_THREAD:
    case RL_PSP_HLE_EXIT_DELETE_THREAD:
        exit_current(m, a0, id == RL_PSP_HLE_EXIT_DELETE_THREAD);
    case RL_PSP_HLE_TERMINATE_THREAD:
        RET(terminate(m, a0, false));
    case RL_PSP_HLE_TERMINATE_DELETE_THREAD:
        RET(terminate(m, a0, true));
    case RL_PSP_HLE_DELETE_THREAD:
        RET(delete_thread(m, a0));
    case RL_PSP_HLE_GET_THREAD_ID:
    case RL_PSP_HLE_KL_GET_THREAD_ID:
        if (m->in_intr)
            RET(PSP_ILLEGAL_CONTEXT);
        RET(me->uid);
    case RL_PSP_HLE_GET_THREAD_CURRENT_PRIORITY:
        RET(me->prio);
    case RL_PSP_HLE_GET_THREAD_EXIT_STATUS: {
        rl_psp_thread *t = a0 ? thread(m, a0) : NULL;
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (t->status != PSP_DORMANT_STATE)
            RET(PSP_NOT_DORMANT);
        RET(t->exit_status);
    }
    case RL_PSP_HLE_REFER_THREAD_STATUS: {
        rl_psp_thread *t = thread(m, a0);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (!rl_psp_ptr(m, a1, 4))
            RET(PSP_ILLEGAL_ADDR);
        if (m->sdk_version > 0x2060010u && rl_psp_rd32(m, a1) > 108u)
            RET(PSP_ILLEGAL_SIZE);
        info_thread(m, t, a1);
        RET(0);
    }
    case RL_PSP_HLE_CHANGE_THREAD_PRIORITY: {
        rl_psp_thread *t = thread(m, a0);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (t->status == PSP_DORMANT_STATE)
            RET(PSP_DORMANT);
        uint32_t p = a1 ? a1 : me->prio;
        if (p < 0x08 || p > 0x77)
            RET(PSP_ILLEGAL_PRIORITY);
        t->prio = p;
        if (t->status == PSP_READY)
            t->seq = ++m->tail_seq;
        rl_psp_ret(c, 0);
        if (t == me && !m->dispatch_off && !m->intr_off) {
            make_ready(m, me, false);
            reschedule(m);
        } else
            preempt(m);
        return true;
    }
    case RL_PSP_HLE_ROTATE_THREAD_READY_QUEUE: {
        uint32_t p = a0 ? a0 : me->prio;
        if (p < 0x08 || p > 0x77)
            RET(PSP_ILLEGAL_PRIORITY);
        rl_psp_ret(c, 0);
        if (p == me->prio) {
            make_ready(m, me, false);
            reschedule(m);
        } else {
            rl_psp_thread *first = NULL;
            for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
                rl_psp_thread *t = m->threads[i];
                if (t && t->status == PSP_READY && t->prio == p && (!first || t->seq < first->seq))
                    first = t;
            }
            if (first)
                first->seq = ++m->tail_seq;
        }
        return true;
    }
    case RL_PSP_HLE_DELAY_THREAD:
    case RL_PSP_HLE_DELAY_THREAD_CB:
    case RL_PSP_HLE_DELAY_SYS_CLOCK_THREAD:
    case RL_PSP_HLE_DELAY_SYS_CLOCK_THREAD_CB: {
        bool cb = id == RL_PSP_HLE_DELAY_THREAD_CB || id == RL_PSP_HLE_DELAY_SYS_CLOCK_THREAD_CB;
        uint64_t us = id == RL_PSP_HLE_DELAY_THREAD || id == RL_PSP_HLE_DELAY_THREAD_CB ? a0 : rd64(m, a0);
        if (m->dispatch_off)
            RET(PSP_CAN_NOT_WAIT);
        if (us == 0 && !best_ready(m)) {
            if (cb)
                run_callbacks(m, c, me);
            RET(0);
        }
        outer_wait outer = save_wait(me);
        me->waiting = true;
        me->woken = false;
        me->wait_type = PSP_WAIT_DELAY;
        me->wait_id = 0;
        me->cb_wait = cb;
        me->deadline = m->now + (us > DELAY_MIN ? us : DELAY_MIN) + DELAY_COST;
        me->cb_due = true;
        for (;;) {
            if (cb && me->in_callback < CB_DEPTH && me->cb_due) {
                me->cb_due = false;
                run_callbacks(m, c, me);
            }
            if (me->woken)
                break;
            me->status = PSP_WAITING;
            reschedule(m);
        }
        int32_t result = me->wait_result;
        me->wait_type = PSP_WAIT_NONE;
        me->woken = false;
        restore_wait(me, &outer);
        RET(result);
    }
    case RL_PSP_HLE_SLEEP_THREAD:
    case RL_PSP_HLE_SLEEP_THREAD_CB: {
        bool cb = id == RL_PSP_HLE_SLEEP_THREAD_CB;
        if (cb)
            run_callbacks(m, c, me);
        if (me->wakeups > 0) {
            me->wakeups--;
            RET(0);
        }
        if (m->dispatch_off)
            RET(PSP_CAN_NOT_WAIT);
        RET(wait_on(m, c, PSP_WAIT_SLEEP, 0, 0, cb));
    }
    case RL_PSP_HLE_WAKEUP_THREAD: {
        rl_psp_thread *t = thread(m, a0);
        if (a0 == 0 || (t == me && !m->in_intr))
            RET(PSP_ILLEGAL_THID);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (t->status == PSP_DORMANT_STATE)
            RET(PSP_DORMANT);
        rl_psp_ret(c, 0);
        if (t->waiting && t->wait_type == PSP_WAIT_SLEEP) {
            end_wait(m, t, 0);
            preempt(m);
        } else
            t->wakeups++;
        return true;
    }
    case RL_PSP_HLE_CANCEL_WAKEUP_THREAD: {
        rl_psp_thread *t = thread(m, a0);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        int32_t n = t->wakeups;
        t->wakeups = 0;
        RET(n);
    }
    case RL_PSP_HLE_WAIT_THREAD_END:
    case RL_PSP_HLE_WAIT_THREAD_END_CB: {
        bool cb = id == RL_PSP_HLE_WAIT_THREAD_END_CB;
        rl_psp_thread *t = thread(m, a0);
        if (a0 == 0 || t == me)
            RET(PSP_ILLEGAL_THID);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (t->status == PSP_DORMANT_STATE) {
            if (cb)
                run_callbacks(m, c, me);
            RET(t->exit_status);
        }
        if (m->dispatch_off)
            RET(PSP_CAN_NOT_WAIT);
        RET(wait_on(m, c, PSP_WAIT_THREADEND, t->uid, a1, cb));
    }
    case RL_PSP_HLE_SUSPEND_THREAD: {
        rl_psp_thread *t = thread(m, a0);
        if (a0 == 0 || t == me)
            RET(PSP_ILLEGAL_THID);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (t->status == PSP_DORMANT_STATE)
            RET(PSP_DORMANT);
        if (t->status & PSP_SUSPENDED)
            RET(PSP_SUSPEND);
        t->status = t->status == PSP_READY ? PSP_SUSPENDED : (t->status | PSP_SUSPENDED);
        RET(0);
    }
    case RL_PSP_HLE_RESUME_THREAD: {
        rl_psp_thread *t = thread(m, a0);
        if (a0 == 0 || t == me)
            RET(PSP_ILLEGAL_THID);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (!(t->status & PSP_SUSPENDED))
            RET(PSP_NOT_SUSPEND);
        t->status &= ~(uint32_t)PSP_SUSPENDED;
        if (t->status == 0)
            make_ready(m, t, false);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_RELEASE_WAIT_THREAD: {
        rl_psp_thread *t = thread(m, a0);
        if (a0 == 0 || t == me)
            RET(PSP_ILLEGAL_THID);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        if (!t->waiting)
            RET(PSP_NOT_WAIT);
        t->release_count++;
        end_wait(m, t, (int32_t)PSP_RELEASE_WAIT);
        left_queue(m, t->wait_type, t->wait_id);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_CHECK_THREAD_STACK:
    case RL_PSP_HLE_KL_CHECK_THREAD_STACK:
        RET(c->r[29] - me->stack);
    case RL_PSP_HLE_GET_THREAD_STACK_FREE_SIZE: {
        rl_psp_thread *t = thread(m, a0);
        if (!t)
            RET(PSP_UNKNOWN_THID);
        uint32_t n = 0;
        uint8_t *p = rl_psp_ptr(m, t->stack, t->stack_size);
        while (p && 16 + n < t->stack_size && p[16 + n] == 0xFF)
            n++;
        RET(n);
    }
    case RL_PSP_HLE_CHANGE_CURRENT_THREAD_ATTR:
        if ((a0 | a1) & ~0x4000u)
            RET(PSP_ILLEGAL_ATTR);
        me->attr = (me->attr & ~a0) | a1;
        RET(0);
    case RL_PSP_HLE_SUSPEND_DISPATCH_THREAD: {
        uint32_t was = !m->dispatch_off;
        m->dispatch_off = true;
        RET(was);
    }
    case RL_PSP_HLE_RESUME_DISPATCH_THREAD:
        m->dispatch_off = a0 == 0;
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    case RL_PSP_HLE_CREATE_SEMA:
        RET(sema_create(m, c));
    case RL_PSP_HLE_DELETE_SEMA: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_SEMA);
        if (!o)
            RET(PSP_UNKNOWN_SEMID);
        o->kind = PSP_OBJ_FREE;
        wake_all(m, PSP_WAIT_SEMA, a0, (int32_t)PSP_WAIT_DELETE);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_SIGNAL_SEMA: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_SEMA);
        if (!o)
            RET(PSP_UNKNOWN_SEMID);
        int32_t n = (int32_t)a1;
        int64_t after = (int64_t)o->count + n;
        if (sema_left(m, o, after) > o->max)
            RET(PSP_SEMA_OVF);
        o->count = (int32_t)after;
        rl_psp_ret(c, 0);
        if (sema_serve(m, o))
            preempt(m);
        return true;
    }
    case RL_PSP_HLE_WAIT_SEMA:
    case RL_PSP_HLE_WAIT_SEMA_CB:
        RET(sema_wait(m, c, id == RL_PSP_HLE_WAIT_SEMA_CB));
    case RL_PSP_HLE_POLL_SEMA: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_SEMA);
        int32_t n = (int32_t)a1;
        if (n <= 0)
            RET(PSP_ILLEGAL_COUNT);
        if (!o)
            RET(PSP_UNKNOWN_SEMID);
        if (o->count < n || waiters(m, PSP_WAIT_SEMA, a0))
            RET(PSP_SEMA_ZERO);
        o->count -= n;
        RET(0);
    }
    case RL_PSP_HLE_CANCEL_SEMA: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_SEMA);
        if (!o)
            RET(PSP_UNKNOWN_SEMID);
        int32_t n = (int32_t)a1;
        if (n > o->max)
            RET(PSP_ILLEGAL_COUNT);
        if (a2)
            rl_psp_wr32(m, a2, waiters(m, PSP_WAIT_SEMA, a0));
        o->count = n < 0 ? o->init : n;
        wake_all(m, PSP_WAIT_SEMA, a0, (int32_t)PSP_WAIT_CANCEL);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_REFER_SEMA_STATUS: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_SEMA);
        if (!o)
            RET(PSP_UNKNOWN_SEMID);
        uint32_t w[] = {o->attr, (uint32_t)o->init, (uint32_t)o->count, (uint32_t)o->max,
                        waiters(m, PSP_WAIT_SEMA, a0)};
        put_info(m, a1, o, w, 5, 56);
        RET(0);
    }
    case RL_PSP_HLE_CREATE_EVENT_FLAG:
        RET(evf_create(m, c));
    case RL_PSP_HLE_DELETE_EVENT_FLAG: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_EVF);
        if (!o)
            RET(PSP_UNKNOWN_EVFID);
        o->kind = PSP_OBJ_FREE;
        wake_all(m, PSP_WAIT_EVF, a0, (int32_t)PSP_WAIT_DELETE);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_SET_EVENT_FLAG: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_EVF);
        if (!o)
            RET(PSP_UNKNOWN_EVFID);
        o->count = (int32_t)((uint32_t)o->count | a1);
        rl_psp_ret(c, 0);
        evf_serve(m, o);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_CLEAR_EVENT_FLAG: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_EVF);
        if (!o)
            RET(PSP_UNKNOWN_EVFID);
        o->count = (int32_t)((uint32_t)o->count & a1);
        RET(0);
    }
    case RL_PSP_HLE_WAIT_EVENT_FLAG:
    case RL_PSP_HLE_WAIT_EVENT_FLAG_CB:
        RET(evf_wait(m, c, id == RL_PSP_HLE_WAIT_EVENT_FLAG_CB, false));
    case RL_PSP_HLE_POLL_EVENT_FLAG:
        RET(evf_wait(m, c, false, true));
    case RL_PSP_HLE_CANCEL_EVENT_FLAG: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_EVF);
        if (!o)
            RET(PSP_UNKNOWN_EVFID);
        if (a2)
            rl_psp_wr32(m, a2, waiters(m, PSP_WAIT_EVF, a0));
        o->count = (int32_t)a1;
        wake_all(m, PSP_WAIT_EVF, a0, (int32_t)PSP_WAIT_CANCEL);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_REFER_EVENT_FLAG_STATUS: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_EVF);
        if (!o)
            RET(PSP_UNKNOWN_EVFID);
        uint32_t w[] = {o->attr, (uint32_t)o->init, (uint32_t)o->count, waiters(m, PSP_WAIT_EVF, a0)};
        put_info(m, a1, o, w, 4, 52);
        RET(0);
    }
    case RL_PSP_HLE_CREATE_MUTEX:
        RET(mutex_create(m, c, false));
    case RL_PSP_HLE_CREATE_LW_MUTEX:
        RET(mutex_create(m, c, true));
    case RL_PSP_HLE_DELETE_MUTEX:
    case RL_PSP_HLE_DELETE_LW_MUTEX: {
        bool lw = id == RL_PSP_HLE_DELETE_LW_MUTEX;
        if (lw && !rl_psp_ptr(m, a0, 32))
            RET(PSP_ILLEGAL_ADDR);
        rl_psp_obj *o = lw ? lw_of(m, a0) : obj(m, a0, PSP_OBJ_MUTEX);
        if (!o)
            RET(lw ? PSP_LWMUTEX_NOT_FOUND : PSP_UNKNOWN_MUTEXID);
        uint32_t uid = o->uid;
        o->kind = PSP_OBJ_FREE;
        if (lw) {
            memset(rl_psp_ptr(m, a0, 32), 0, 32);
            rl_psp_wr32(m, a0 + 16, LW_DELETED);
        }
        wake_all(m, lw ? PSP_WAIT_LWMUTEX : PSP_WAIT_MUTEX, uid, (int32_t)PSP_WAIT_DELETE);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_LOCK_MUTEX:
    case RL_PSP_HLE_LOCK_MUTEX_CB:
    case RL_PSP_HLE_TRY_LOCK_MUTEX: {
        uint64_t waits = m->wait_seq;
        int32_t r = mutex_lock(m, c, obj(m, a0, PSP_OBJ_MUTEX), (int32_t)a1, false,
                               id == RL_PSP_HLE_TRY_LOCK_MUTEX ? 0 : id == RL_PSP_HLE_LOCK_MUTEX_CB ? 2 : 1, a2);
        if (id == RL_PSP_HLE_LOCK_MUTEX_CB && waits == m->wait_seq && me->in_callback < CB_DEPTH)
            run_callbacks(m, c, me);
        RET(r);
    }
    case RL_PSP_HLE_TRY_LOCK_LW_MUTEX: {
        int32_t r = lw_lock(m, c, a0, (int32_t)a1, 0, 0);
        RET(r ? PSP_MUTEX_LOCKED : 0);
    }
    case RL_PSP_HLE_LOCK_LW_MUTEX:
    case RL_PSP_HLE_LOCK_LW_MUTEX_CB:
    case RL_PSP_HLE_TRY_LOCK_LW_MUTEX_600:
        RET(lw_lock(m, c, a0, (int32_t)a1,
                       id == RL_PSP_HLE_LOCK_LW_MUTEX ? 1 : id == RL_PSP_HLE_LOCK_LW_MUTEX_CB ? 2 : 0, a2));
    case RL_PSP_HLE_UNLOCK_MUTEX: {
        int32_t r = mutex_unlock(m, obj(m, a0, PSP_OBJ_MUTEX), (int32_t)a1, false);
        rl_psp_ret(c, (uint32_t)r);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_UNLOCK_LW_MUTEX: {
        int32_t r = lw_unlock(m, a0, (int32_t)a1);
        rl_psp_ret(c, (uint32_t)r);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_CANCEL_MUTEX: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_MUTEX);
        if (!o)
            RET(PSP_UNKNOWN_MUTEXID);
        int32_t n = (int32_t)a1;
        if (n > 1 && !(o->attr & 0x200u))
            RET(PSP_ILLEGAL_COUNT);
        if (a2)
            rl_psp_wr32(m, a2, waiters(m, PSP_WAIT_MUTEX, a0));
        o->count = n < 0 ? 0 : n;
        o->owner = o->count ? me->uid : 0;
        wake_all(m, PSP_WAIT_MUTEX, a0, (int32_t)PSP_WAIT_CANCEL);
        rl_psp_ret(c, 0);
        preempt(m);
        return true;
    }
    case RL_PSP_HLE_REFER_MUTEX_STATUS: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_MUTEX);
        if (!o)
            RET(PSP_UNKNOWN_MUTEXID);
        uint32_t w[] = {o->attr, (uint32_t)o->init, (uint32_t)o->count, o->count ? o->owner : 0xFFFFFFFFu,
                        waiters(m, PSP_WAIT_MUTEX, a0)};
        put_info(m, a1, o, w, 5, 56);
        RET(0);
    }
    case RL_PSP_HLE_REFER_LW_MUTEX_STATUS:
    case RL_PSP_HLE_REFER_LW_MUTEX_STATUS_BY_ID: {
        rl_psp_obj *o = id == RL_PSP_HLE_REFER_LW_MUTEX_STATUS ? lw_of(m, a0) : obj(m, a0, PSP_OBJ_LWMUTEX);
        if (!o)
            RET(PSP_LWMUTEX_NOT_FOUND);
        rl_psp_obj v = lw_view(m, o->workarea);
        uint32_t w[] = {o->attr,         o->uid, o->workarea, (uint32_t)o->init, (uint32_t)v.count,
                        v.count ? v.owner : 0xFFFFFFFFu, waiters(m, PSP_WAIT_LWMUTEX, o->uid)};
        put_info(m, a1, o, w, 7, 64);
        RET(0);
    }
    case RL_PSP_HLE_GET_THREADMAN_ID_TYPE: {
        if (a0 > 1 && thread(m, a0))
            RET(1);
        static const uint32_t types[] = {[PSP_OBJ_SEMA] = 2, [PSP_OBJ_EVF] = 3, [PSP_OBJ_CALLBACK] = 8,
                                         [PSP_OBJ_MUTEX] = 12, [PSP_OBJ_LWMUTEX] = 13};
        for (uint32_t k = PSP_OBJ_SEMA; k <= PSP_OBJ_CALLBACK; k++)
            if (obj(m, a0, k))
                RET(types[k]);
        RET(PSP_UNKNOWN_UID);
    }
    case RL_PSP_HLE_UTILITY_GET_SYSTEM_PARAM_INT: {
        static const uint32_t defaults[] = {[2] = 1, [5] = 1, [8] = 1, [9] = 1};
        if (a0 < 2 || a0 > 9)
            RET(PSP_SYSTEMPARAM_FAIL);
        if (a1)
            rl_psp_wr32(m, a1, defaults[a0]);
        RET(0);
    }
    case RL_PSP_HLE_CREATE_CALLBACK: {
        if (!a0)
            RET(PSP_ERROR);
        if (a1 & 0x80000000u)
            RET(PSP_ILLEGAL_ADDR);
        rl_psp_obj *o = new_obj(m, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_NO_MEMORY);
        copy_name(m, a0, o->name);
        o->fn = a1;
        o->common = a2;
        o->owner = me->uid;
        RET(o->uid);
    }
    case RL_PSP_HLE_DELETE_CALLBACK: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_UNKNOWN_CBID);
        o->kind = PSP_OBJ_FREE;
        RET(0);
    }
    case RL_PSP_HLE_NOTIFY_CALLBACK: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_UNKNOWN_CBID);
        o->notify_count++;
        o->arg = a1;
        rl_psp_ret(c, 0);
        rl_psp_thread *t = thread(m, o->owner);
        if (t && t->waiting && t->cb_wait)
            t->cb_due = true;
        if (t && t != me && t->waiting && t->cb_wait && t->in_callback < CB_DEPTH && t->status == PSP_WAITING) {
            make_ready(m, t, false);
            preempt(m);
        }
        return true;
    }
    case RL_PSP_HLE_CANCEL_CALLBACK: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_UNKNOWN_CBID);
        o->notify_count = 0;
        o->arg = 0;
        RET(0);
    }
    case RL_PSP_HLE_GET_CALLBACK_COUNT: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_UNKNOWN_CBID);
        RET(o->notify_count);
    }
    case RL_PSP_HLE_CHECK_CALLBACK:
        if (me->in_callback)
            RET(PSP_ILLEGAL_CONTEXT);
        RET(run_callbacks(m, c, me) ? 1 : 0);
    case RL_PSP_HLE_REFER_CALLBACK_STATUS: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_CALLBACK);
        if (!o)
            RET(PSP_UNKNOWN_CBID);
        uint32_t w[] = {o->owner, o->fn, o->common, (uint32_t)o->notify_count, o->arg};
        put_info(m, a1, o, w, 5, 56);
        RET(0);
    }
    case RL_PSP_HLE_SET_ALARM:
    case RL_PSP_HLE_SET_SYS_CLOCK_ALARM: {
        uint64_t us = id == RL_PSP_HLE_SET_ALARM ? a0 : rd64(m, a0);
        if (!a1)
            RET(PSP_ILLEGAL_ADDR);
        rl_psp_obj *o = new_obj(m, PSP_OBJ_ALARM);
        if (!o)
            RET(PSP_NO_MEMORY);
        snprintf(o->name, sizeof o->name, "SceThreadmanAlarm");
        o->fn = a1;
        o->common = a2;
        o->len = m->now + us;
        o->at = m->now + (us > ALARM_MIN ? us : ALARM_MIN) + ALARM_LATE;
        if (us > UINT64_MAX - m->now - ALARM_LATE)
            o->at = UINT64_MAX;
        rl_psp_tick(m, SET_ALARM_COST);
        RET(o->uid);
    }
    case RL_PSP_HLE_CANCEL_ALARM: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_ALARM);
        if (!o)
            RET(PSP_UNKNOWN_ALMID);
        o->kind = PSP_OBJ_FREE;
        RET(0);
    }
    case RL_PSP_HLE_REFER_ALARM_STATUS: {
        rl_psp_obj *o = obj(m, a0, PSP_OBJ_ALARM);
        if (!o)
            RET(PSP_UNKNOWN_ALMID);
        uint32_t size = rl_psp_rd32(m, a1);
        uint32_t w[5] = {20u, (uint32_t)o->len, (uint32_t)(o->len >> 32), o->fn, o->common};
        uint32_t n = size < 20u ? size : 20u;
        uint8_t *p = rl_psp_ptr(m, a1, n);
        if (p)
            memcpy(p, w, n);
        RET(0);
    }
    case RL_PSP_HLE_GET_SYSTEM_TIME:
        rl_psp_tick(m, 1);
        wr64(m, a0, m->now);
        RET(0);
    case RL_PSP_HLE_GET_SYSTEM_TIME_WIDE:
        rl_psp_tick(m, 1);
        rl_psp_ret(c, (uint32_t)m->now);
        c->r[3] = (uint32_t)(m->now >> 32);
        return true;
    case RL_PSP_HLE_GET_SYSTEM_TIME_LOW:
        rl_psp_tick(m, 1);
        RET(m->now);
    case RL_PSP_HLE_RTC_GET_CURRENT_TICK:
        rl_psp_tick(m, 1);
        wr64(m, a0, RTC_UNIX_EPOCH + (uint64_t)CLOCK_EPOCH * 1000000u + m->now);
        RET(0);
    case RL_PSP_HLE_DCACHE_WRITEBACK_ALL:
    case RL_PSP_HLE_DCACHE_WRITEBACK_INVALIDATE_ALL:
        RET(0);
    case RL_PSP_HLE_USEC2_SYS_CLOCK:
        wr64(m, a1, a0);
        RET(0);
    case RL_PSP_HLE_USEC2_SYS_CLOCK_WIDE:
        rl_psp_ret(c, a0);
        c->r[3] = 0;
        return true;
    case RL_PSP_HLE_SYS_CLOCK2_USEC: {
        uint64_t v = rd64(m, a0);
        if (a1)
            rl_psp_wr32(m, a1, (uint32_t)(v / 1000000u));
        if (a2)
            rl_psp_wr32(m, a2, (uint32_t)(v % 1000000u));
        RET(0);
    }
    case RL_PSP_HLE_SYS_CLOCK2_USEC_WIDE: {
        uint64_t v = a0 | (uint64_t)a1 << 32;
        if (a2)
            rl_psp_wr32(m, a2, (uint32_t)(v / 1000000u));
        if (rl_psp_arg(c, 3))
            rl_psp_wr32(m, rl_psp_arg(c, 3), (uint32_t)(v % 1000000u));
        RET(0);
    }
    case RL_PSP_HLE_LIBC_TIME: {
        uint32_t t = (uint32_t)(CLOCK_EPOCH + m->now / 1000000u);
        if (a0)
            rl_psp_wr32(m, a0, t);
        RET(t);
    }
    case RL_PSP_HLE_LIBC_CLOCK:
        RET(m->now);
    case RL_PSP_HLE_LIBC_GETTIMEOFDAY:
        if (a0) {
            rl_psp_wr32(m, a0, (uint32_t)(CLOCK_EPOCH + m->now / 1000000u));
            rl_psp_wr32(m, a0 + 4, (uint32_t)(m->now % 1000000u));
        }
        RET(0);
    case RL_PSP_HLE_CPU_SUSPEND_INTR: {
        uint32_t was = m->intr_off ? 0u : 1u;
        m->intr_off = 1;
        RET(was);
    }
    case RL_PSP_HLE_CPU_RESUME_INTR:
    case RL_PSP_HLE_CPU_RESUME_INTR_WITH_SYNC:
        m->intr_off = a0 ? 0 : 1;
        RET(0);
    case RL_PSP_HLE_IS_CPU_INTR_SUSPENDED:
        RET(a0 == 0);
    case RL_PSP_HLE_IS_CPU_INTR_ENABLE:
        RET(!m->intr_off);
    case RL_PSP_HLE_MEMSET: {
        uint8_t *p = rl_psp_ptr(m, a0, a2);
        if (p)
            memset(p, (int)a1, a2);
        RET(a0);
    }
    case RL_PSP_HLE_MEMCPY: {
        uint8_t *d = rl_psp_ptr(m, a0, a2), *s = rl_psp_ptr(m, a1, a2);
        if (d && s)
            memmove(d, s, a2);
        RET(a0);
    }
    case RL_PSP_HLE_ALLOC_PARTITION_MEMORY: {
        char name[32];
        uint32_t type = a2, size = rl_psp_arg(c, 3), addr = rl_psp_arg(c, 4);
        if (a0 != 2 && a0 != 6)
            RET(PSP_ILLEGAL_PARTITION);
        if (!a1)
            RET(PSP_ERROR);
        if (type > 4)
            RET(PSP_ILLEGAL_MEMBLOCK);
        if (size == 0)
            RET(PSP_ILLEGAL_MEMSIZE);
        copy_name(m, a1, name);
        uint32_t uid = 0;
        if (!mem_alloc(m, name, type == 4 ? 1 : type == 3 ? 0 : type, size, addr, &uid))
            RET(PSP_MEMBLOCK_ALLOC_FAILED);
        RET(uid);
    }
    case RL_PSP_HLE_FREE_PARTITION_MEMORY: {
        int i = block_index(m, a0);
        if (i < 0)
            RET(PSP_ILLEGAL_MEMBLOCK);
        mem_free(m, i);
        RET(0);
    }
    case RL_PSP_HLE_GET_BLOCK_HEAD_ADDR: {
        int i = block_index(m, a0);
        if (i < 0)
            RET(PSP_ILLEGAL_MEMBLOCK);
        RET(m->blocks[i].addr);
    }
    case RL_PSP_HLE_MAX_FREE_MEM_SIZE: {
        uint32_t total;
        RET(free_sizes(m, &total) & ~255u);
    }
    case RL_PSP_HLE_TOTAL_FREE_MEM_SIZE: {
        uint32_t total;
        free_sizes(m, &total);
        RET(total);
    }
    case RL_PSP_HLE_TOTAL_MEM_SIZE:
        RET(USER_HI - USER_LO);
    case RL_PSP_HLE_PRINTF: {
        char buf[2048];
        size_t n = guest_format(m, c, buf, sizeof buf);
        m->sink(m->sink_user, 2, (const uint8_t *)buf, n);
        RET(0);
    }
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION370:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION380_390:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION395:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION401_402:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION500_505:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION507:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION600_602:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION603_605:
    case RL_PSP_HLE_SET_COMPILED_SDK_VERSION606:
        m->sdk_version = a0;
        RET(0);
    case RL_PSP_HLE_GET_COMPILED_SDK_VERSION:
        RET(m->sdk_version);
    case RL_PSP_HLE_SET_COMPILER_VERSION:
        m->compiler_version = a0;
        RET(0);
    case RL_PSP_HLE_DEVKIT_VERSION:
        RET(0x06060010u);
    default:
        return false;
    }
}

int32_t rl_psp_wait_until(rl_psp *m, rl_ctx *c, uint64_t at, bool cb)
{
    rl_psp_thread *me = m->cur;
    if (m->dispatch_off)
        return (int32_t)PSP_CAN_NOT_WAIT;
    if (at <= m->now) {
        if (cb && !me->in_callback)
            run_callbacks(m, c, me);
        return 0;
    }
    me->waiting = true;
    me->woken = false;
    me->wait_type = PSP_WAIT_DELAY;
    me->wait_id = 0;
    me->cb_wait = cb;
    me->deadline = at;
    for (;;) {
        if (cb && !me->in_callback)
            run_callbacks(m, c, me);
        if (me->woken)
            break;
        me->status = PSP_WAITING;
        reschedule(m);
    }
    me->wait_type = PSP_WAIT_NONE;
    me->woken = false;
    return me->wait_result;
}
