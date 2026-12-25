/**
 * @file sched.c
 * @brief The deterministic scheduler (jobj.sched=deterministic): every Java thread is a fiber (core/fiber.h) of the
 * host thread that called rl_j_init, whose own stack is the main thread's fiber. Exactly one runs. It gives the
 * processor up only at a safepoint (after JOBJ_DET_SLICE of them, or at once when a thread of higher priority is
 * runnable), when it blocks (a monitor, wait, sleep, join), yields, starts a thread or ends. Whenever another thread
 * is runnable the running thread's poll is set (when the other becomes runnable, and when a thread is switched in
 * with others waiting), so lifted code that spins on a field reaches its safepoints and gives the processor up. The next is the runnable
 * thread of highest priority, oldest first; a thread rl_j_suspend_all holds is passed over.
 *
 * The clock is virtual (jobj_g.vnow, nanoseconds from jobj.epoch_ms): it moves only when no thread can run, to the
 * earliest deadline of a blocked thread or the earliest queued rl_j_post task, and wakes what is due there (a task
 * wakes the main thread once). With nothing to wait for, the host thread waits for another host thread to post or
 * resume. Native code that blocks the host thread (a blocking call between rl_j_leave_java and rl_j_enter_java) blocks
 * every Java thread and stops the virtual clock meanwhile; host threads cannot attach (rl_j_attach returns NULL).
 *
 * det_lock guards the scheduler's state against host threads that post, resume or stop. The switching fiber holds it
 * across rl_fiber_switch and the fiber that resumes releases it, all on the one host thread.
 */
#include "jobj_int.h"

#include "core.h"
#include "fiber.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_fiber main_fiber;
static jobj_lock det_lock;
static void (*det_body)(rl_j_env *e);

bool jobj_det_init(void)
{
    rl_fiber_thread_init();
    memset(&main_fiber, 0, sizeof main_fiber);
    jobj_g.main_priv.fiber = &main_fiber;
    jobj_g.det_cur = &jobj_g.main_env;
    return true;
}

static int32_t prio(const rl_j_env *e) { return e->priv->priority ? e->priv->priority : 5; }

static void make_runnable(rl_j_env *e)
{
    struct rl_j_thread *p = e->priv;
    if (p->runnable)
        return;
    p->runnable = true;
    p->deadline = 0;
    p->qseq = jobj_g.det_seq++;
    rl_j_env *cur = jobj_g.det_cur;
    if (cur && cur != e)
        __atomic_store_n(&cur->poll, 1u, __ATOMIC_SEQ_CST);
}

static rl_j_env *pick(void)
{
    rl_j_env *best = NULL;
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *e = jobj_g.envs[i];
        if (!e->priv->runnable || !e->priv->fiber || jobj_held(e))
            continue;
        if (!best || prio(e) > prio(best) || (prio(e) == prio(best) && e->priv->qseq < best->priv->qseq))
            best = e;
    }
    return best;
}

static uint64_t task_ns(uint64_t at_ms)
{
    if (at_ms <= jobj_g.epoch_ms)
        return 0;
    uint64_t d = at_ms - jobj_g.epoch_ms;
    return d > UINT64_MAX / 2000000u ? UINT64_MAX / 2 : d * 1000000u;
}

/** @brief Wakes the main thread for tasks due by the virtual clock that did not wake it yet; true when any did. */
static bool wake_for_tasks(void)
{
    bool any = false;
    jobj_lock_take(&jobj_g.task_lock);
    for (uint32_t i = 0; i < jobj_g.task_count && task_ns(jobj_g.tasks[i].at_ms) <= jobj_g.vnow; i++)
        if (!jobj_g.tasks[i].woke) {
            jobj_g.tasks[i].woke = true;
            any = true;
        }
    jobj_lock_give(&jobj_g.task_lock);
    rl_j_env *m = &jobj_g.main_env;
    if (any && m->priv->blocked)
        make_runnable(m);
    return any;
}

/** @brief No thread can run: moves the clock to the earliest deadline and wakes what is due; false when none. */
static bool advance(void)
{
    uint64_t t = UINT64_MAX;
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        struct rl_j_thread *p = jobj_g.envs[i]->priv;
        if (p->blocked && !p->runnable && p->deadline && p->deadline < t)
            t = p->deadline;
    }
    jobj_lock_take(&jobj_g.task_lock);
    for (uint32_t i = 0; i < jobj_g.task_count; i++)
        if (!jobj_g.tasks[i].woke) {
            uint64_t v = task_ns(jobj_g.tasks[i].at_ms);
            if (v < t)
                t = v;
            break;
        }
    jobj_lock_give(&jobj_g.task_lock);
    if (t == UINT64_MAX)
        return false;
    if (t > jobj_g.vnow)
        __atomic_store_n(&jobj_g.vnow, t, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *e = jobj_g.envs[i];
        struct rl_j_thread *p = e->priv;
        if (p->blocked && !p->runnable && p->deadline && p->deadline <= jobj_g.vnow)
            make_runnable(e);
    }
    wake_for_tasks();
    return true;
}

/**
 * @brief Gives the processor from self to the next thread (det_lock held); returns when self runs again, with
 * det_lock held. self may be the next itself (a yield with nothing better runnable).
 */
static void run_next(rl_j_env *self)
{
    for (;;) {
        rl_j_env *n = pick();
        if (n) {
            n->priv->runnable = false;
            n->priv->slice = 0;
            if (pick())
                __atomic_store_n(&n->poll, 1u, __ATOMIC_SEQ_CST);
            if (n == self)
                return;
            jobj_g.det_cur = n;
            rl_fiber_switch(self->priv->fiber, n->priv->fiber);
            jobj_g.det_cur = self;
            jobj_set_current(self);
            return;
        }
        if (advance())
            continue;
        jobj_lock_wait(&det_lock, -1);
    }
}

void jobj_det_park(rl_j_env *e, uint64_t deadline)
{
    jobj_lock_take(&det_lock);
    struct rl_j_thread *p = e->priv;
    if (!p->permit && (!deadline || deadline > jobj_g.vnow)) {
        p->blocked = true;
        p->deadline = deadline;
        run_next(e);
        p->blocked = false;
        p->deadline = 0;
    }
    p->permit = 0;
    jobj_lock_give(&det_lock);
}

void jobj_det_unpark(rl_j_env *e)
{
    jobj_lock_take(&det_lock);
    e->priv->permit = 1;
    if (e->priv->blocked)
        make_runnable(e);
    if (jobj_g.det_cur)
        __atomic_store_n(&jobj_g.det_cur->poll, 1u, __ATOMIC_SEQ_CST);
    jobj_lock_wake(&det_lock);
    jobj_lock_give(&det_lock);
}

void jobj_det_post(void)
{
    jobj_lock_take(&det_lock);
    wake_for_tasks();
    if (jobj_g.det_cur)
        __atomic_store_n(&jobj_g.det_cur->poll, 1u, __ATOMIC_SEQ_CST);
    jobj_lock_wake(&det_lock);
    jobj_lock_give(&det_lock);
}

/** @brief Gives the processor up as a runnable thread (det_lock held), at a safepoint for the collector meanwhile. */
static void requeue(rl_j_env *e)
{
    uint32_t state = __atomic_load_n(&e->priv->state, __ATOMIC_SEQ_CST);
    if (state == JOBJ_IN_JAVA)
        __atomic_store_n(&e->priv->state, JOBJ_AT_SAFEPOINT, __ATOMIC_SEQ_CST);
    make_runnable(e);
    run_next(e);
    if (state == JOBJ_IN_JAVA)
        __atomic_store_n(&e->priv->state, JOBJ_IN_JAVA, __ATOMIC_SEQ_CST);
}

void jobj_det_safepoint(rl_j_env *e)
{
    if (!e->priv->fiber)
        return;
    jobj_lock_take(&det_lock);
    e->priv->slice++;
    rl_j_env *n = pick();
    if (n && (prio(n) > prio(e) || (prio(n) == prio(e) && e->priv->slice >= JOBJ_DET_SLICE)))
        requeue(e);
    else if (n)
        __atomic_store_n(&e->poll, 1u, __ATOMIC_SEQ_CST);
    jobj_lock_give(&det_lock);
}

void jobj_det_yield(rl_j_env *e)
{
    if (!e->priv->fiber)
        return;
    jobj_lock_take(&det_lock);
    requeue(e);
    jobj_lock_give(&det_lock);
}

static void fiber_entry(void *arg)
{
    rl_j_env *e = arg;
    jobj_g.det_cur = e;
    jobj_set_current(e);
    jobj_lock_give(&det_lock);
    det_body(e);
}

int jobj_det_spawn(rl_j_env *e, void (*body)(rl_j_env *e))
{
    rl_fiber *f = calloc(1, sizeof *f);
    if (!f || rl_fiber_init(f, 0, fiber_entry, e) != 0) {
        free(f);
        return -1;
    }
    snprintf(f->label, sizeof f->label, "java thread %u", (unsigned)e->priv->handle);
    det_body = body;
    jobj_lock_take(&det_lock);
    e->priv->fiber = f;
    make_runnable(e);
    jobj_lock_give(&det_lock);
    return 0;
}

void jobj_det_exit(rl_j_env *e)
{
    jobj_lock_take(&det_lock);
    e->priv->runnable = false;
    e->priv->blocked = false;
    for (;;)
        run_next(e);
}

void jobj_det_free(rl_j_env *e)
{
    rl_fiber_free(e->priv->fiber);
    free(e->priv->fiber);
    e->priv->fiber = NULL;
}
