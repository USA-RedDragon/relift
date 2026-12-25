/**
 * @file stub.c
 * @brief The single-threaded parts that 2b-3 (Java threads, attach, the deterministic scheduler) replaces. Each
 * behaves as Java specifies for a program with one Java thread: Thread.start reports that no thread can be created,
 * sleeps and joins park through the lock and park layer (interruptible), and the clocks are the host's.
 */
#include "jobj_int.h"

#include "core.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const rl_j_class *illegal_argument(void)
{
    return jobj_g.illegal_argument ? jobj_g.illegal_argument : jobj_g.lib->illegal_thread_state;
}

static bool is_main(rl_j_ref thread) { return thread != 0 && thread == jobj_g.main_env.thread; }

void rl_j_thread_start(rl_j_env *e, rl_j_ref thread)
{
    if (thread == 0) {
        rl_j_throw_npe(e);
        return;
    }
    if (is_main(thread) || (jobj_g.lib->thread_handle && jobj_get32(thread, jobj_g.lib->thread_handle))) {
        rl_j_throw_new(e, jobj_g.lib->illegal_thread_state, NULL);
        return;
    }
    rl_j_throw_new(e, jobj_g.lib->out_of_memory, "unable to create new native thread");
}

bool rl_j_thread_alive(rl_j_ref thread) { return is_main(thread); }

void rl_j_thread_join(rl_j_env *e, rl_j_ref thread, int64_t ms)
{
    if (thread == 0) {
        rl_j_throw_npe(e);
        return;
    }
    if (ms < 0) {
        rl_j_throw_new(e, illegal_argument(), "timeout value is negative");
        return;
    }
    if (jobj_take_interrupt(e) || !rl_j_thread_alive(thread))
        return;
    if (ms && jobj_sleep_until(e, jobj_deadline(ms, 0)))
        jobj_take_interrupt(e);
}

void rl_j_thread_sleep(rl_j_env *e, int64_t ms, int32_t ns)
{
    if (ms < 0 || ns < 0 || ns > 999999) {
        rl_j_throw_new(e, illegal_argument(), "timeout value is negative or nanos out of range");
        return;
    }
    if (jobj_take_interrupt(e))
        return;
    if (jobj_sleep_until(e, jobj_deadline(ms, ns)))
        jobj_take_interrupt(e);
}

void rl_j_thread_yield(rl_j_env *e)
{
    (void)e;
    rl_host_yield();
}

bool rl_j_thread_interrupted(rl_j_env *e, bool clear)
{
    if (clear)
        return __atomic_exchange_n(&e->priv->interrupted, false, __ATOMIC_ACQ_REL);
    return __atomic_load_n(&e->priv->interrupted, __ATOMIC_ACQUIRE);
}

void rl_j_thread_set_priority(rl_j_env *e, rl_j_ref thread, int32_t priority)
{
    if (thread == 0) {
        rl_j_throw_npe(e);
        return;
    }
    if (priority < 1 || priority > 10) {
        rl_j_throw_new(e, illegal_argument(), NULL);
        return;
    }
    const rl_j_thread_backend *b = jobj_g.cfg.backend;
    if (is_main(thread) && b && b->priority)
        b->priority(&jobj_g.main_env, priority);
}

int32_t rl_j_thread_count(void) { return (int32_t)jobj_g.thread_count; }

rl_j_env *rl_j_attach(const char *name)
{
    (void)name;
    return rl_j_current();
}

void rl_j_detach(rl_j_env *e) { (void)e; }

static atomic_flag post_lock = ATOMIC_FLAG_INIT;

static void lock_posts(void)
{
    while (atomic_flag_test_and_set_explicit(&post_lock, memory_order_acquire))
        rl_host_yield();
}

static void unlock_posts(void) { atomic_flag_clear_explicit(&post_lock, memory_order_release); }

static bool task_before(const jobj_task *a, const jobj_task *b)
{
    return a->at_ms < b->at_ms || (a->at_ms == b->at_ms && a->seq < b->seq);
}

void rl_j_post(rl_j_task *fn, void *user, uint64_t at_ms)
{
    lock_posts();
    if (jobj_g.task_count == jobj_g.task_cap) {
        uint32_t cap = jobj_g.task_cap ? jobj_g.task_cap * 2 : 16;
        jobj_task *n = realloc(jobj_g.tasks, cap * sizeof *n);
        if (!n) {
            unlock_posts();
            return;
        }
        jobj_g.tasks = n;
        jobj_g.task_cap = cap;
    }
    jobj_task t = { fn, user, at_ms, jobj_g.task_seq++ };
    uint32_t i = jobj_g.task_count++;
    while (i > 0 && task_before(&t, &jobj_g.tasks[i - 1])) {
        jobj_g.tasks[i] = jobj_g.tasks[i - 1];
        i--;
    }
    jobj_g.tasks[i] = t;
    unlock_posts();
}

uint64_t rl_j_run_posted(rl_j_env *e)
{
    for (;;) {
        lock_posts();
        if (jobj_g.task_count == 0) {
            unlock_posts();
            return UINT64_MAX;
        }
        jobj_task t = jobj_g.tasks[0];
        if (t.at_ms > rl_j_time_ms()) {
            unlock_posts();
            return t.at_ms;
        }
        memmove(jobj_g.tasks, jobj_g.tasks + 1, (jobj_g.task_count - 1) * sizeof *jobj_g.tasks);
        jobj_g.task_count--;
        unlock_posts();
        t.fn(e, t.user);
    }
}

void rl_j_suspend_all(void) { jobj_g.suspend_depth++; }

void rl_j_resume_all(void)
{
    if (jobj_g.suspend_depth)
        jobj_g.suspend_depth--;
}

void rl_j_stop_all(void) {}

uint64_t rl_j_time_ms(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
        return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t rl_j_time_ns(void) { return rl_clock_ns(); }
