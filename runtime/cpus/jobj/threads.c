/**
 * @file threads.c
 * @brief Java threads, host-thread attach, the post queue, suspend, resume and stop of all Java threads, and the Java
 * clock.
 *
 * A started thread has its own environment (one allocation with its private part) and runs lib->thread_run on a host
 * thread from cfg->backend->spawn, else on a core thread (rl_thread_alloc, rl_thread_spawn) whose guest pointer is the
 * environment and whose CPU context is e->cpu; in deterministic mode it is a fiber (sched.c). A thread ends by
 * reporting an uncaught exception to cfg->uncaught (default: its stack trace in the log), releasing every monitor it
 * still holds, leaving the registry and waking every parked thread (joiners re-check). Its memory, core thread and
 * fiber are freed later by jobj_reap, from another thread, since the ending thread still runs on them.
 *
 * Posted tasks run on the main thread: when its event loop calls rl_j_run_posted, and while it sleeps (Thread.sleep
 * runs due tasks and wakes for the next one). An Object.wait of the main thread returns early, once per task, when a
 * task comes due, so an event loop that waits on a lock runs it.
 *
 * rl_j_suspend_all holds every other thread at its next safepoint or when it comes back into Java code (gc.c checks
 * jobj_held). rl_j_stop_all marks the others stopping: each unwinds with a throwable no catch clause matches from its
 * next safepoint, or at once from sleep, join, wait or a blocked monitor enter. It waits for every started thread to
 * end; the main thread and attached threads, whose host threads jobj does not own, unwind the same way but are not
 * waited for.
 */
#include "jobj_int.h"

#include "core.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief A started or attached thread's environment and its private part, one allocation. */
typedef struct jobj_box {
    rl_j_env env;
    struct rl_j_thread priv;
} jobj_box;

static const rl_j_class *illegal_argument(void)
{
    return jobj_g.illegal_argument ? jobj_g.illegal_argument : jobj_g.lib->illegal_thread_state;
}

static bool is_main(rl_j_ref thread) { return thread != 0 && thread == jobj_g.main_env.thread; }

static int32_t priority_of(const rl_j_env *e) { return e->priv->priority ? e->priv->priority : 5; }

static rl_j_env *env_new(uint32_t kind, rl_j_ref thread, int32_t priority)
{
    jobj_box *b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->env.priv = &b->priv;
    b->env.thread = thread;
    b->priv.kind = kind;
    b->priv.priority = priority;
    b->priv.handle = __atomic_fetch_add(&jobj_g.next_handle, 1u, __ATOMIC_RELAXED);
    return &b->env;
}

static void zombie_push(rl_j_env *e)
{
    jobj_lock_take(&jobj_g.zombie_lock);
    e->priv->zombie_next = jobj_g.zombies;
    jobj_g.zombies = e->priv;
    jobj_lock_give(&jobj_g.zombie_lock);
}

void jobj_reap(void)
{
    struct rl_j_thread *done = NULL;
    jobj_lock_take(&jobj_g.zombie_lock);
    for (struct rl_j_thread **p = &jobj_g.zombies; *p;) {
        struct rl_j_thread *z = *p;
        if (__atomic_load_n(&z->starting, __ATOMIC_ACQUIRE) || z->env == jobj_g.det_cur) {
            p = &z->zombie_next;
            continue;
        }
        *p = z->zombie_next;
        z->zombie_next = done;
        done = z;
    }
    jobj_lock_give(&jobj_g.zombie_lock);
    while (done) {
        struct rl_j_thread *z = done;
        done = z->zombie_next;
        if (z->host) {
            rl_thread_join(z->host);
            rl_thread_free(z->host);
        }
        if (z->fiber)
            jobj_det_free(z->env);
        free(z->env);
    }
}

static void log_uncaught(rl_j_env *e, rl_j_ref thread, rl_j_ref exc)
{
    (void)e;
    char name[256], msg[256] = "";
    jobj_dotted_name(rl_j_class_of(exc), name, sizeof name);
    uint32_t off = jobj_g.lib->throwable_message;
    rl_j_ref m = off ? jobj_get32(exc, off) : 0;
    if (m)
        rl_j_string_mutf8_into(m, msg, sizeof msg);
    uint32_t handle = jobj_g.lib->thread_handle ? jobj_get32(thread, jobj_g.lib->thread_handle) : 0;
    rl_log(RL_LOG_WARN, "jobj", "Exception in thread %u: %s%s%s", (unsigned)handle, name, m ? ": " : "", msg);
    const jobj_trace *t = jobj_stack_trace(exc);
    for (uint32_t i = 0; t && i < t->count; i++) {
        const jobj_frame *f = &t->frames[i];
        char cname[256] = "?";
        if (f->cls)
            jobj_dotted_name(f->cls, cname, sizeof cname);
        rl_log(RL_LOG_WARN, "jobj", "\tat %s.%s(%s:%d)", cname, f->method ? f->method : "?",
               f->file ? f->file : "Unknown Source", (int)f->line);
    }
}

/** @brief Hands an exception no handler caught to cfg->uncaught (default: the log); e is in Java code. */
static void report_uncaught(rl_j_env *e, rl_j_ref exc)
{
    if (!exc || exc == jobj_g.stop_exc)
        return;
    jobj_pin(e, exc);
    if (jobj_g.cfg.uncaught)
        jobj_g.cfg.uncaught(e, e->thread, exc);
    else
        log_uncaught(e, e->thread, exc);
    jobj_unpin(e, 1);
    e->exc = 0;
}

/** @brief Ends e (in Java code, on its own host thread or fiber): uncaught exception, monitors, registry, joiners. */
static void end_thread(rl_j_env *e)
{
    report_uncaught(e, rl_j_exception_take(e));
    e->exc = 0;
    jobj_release_monitors(e);
    rl_j_leave_java(e);
    jobj_env_remove(e);
    __atomic_fetch_sub(&jobj_g.thread_count, 1u, __ATOMIC_ACQ_REL);
    jobj_set_current(NULL);
    jobj_unpark_all();
}

static void thread_main(rl_j_env *e)
{
    jobj_set_current(e);
    rl_j_enter_java(e);
    if (!jobj_check_stop(e))
        jobj_g.lib->thread_run(e, e->thread);
    end_thread(e);
    zombie_push(e);
    if (jobj_g.det)
        jobj_det_exit(e);
}

static void core_body(struct rl_thread *t) { thread_main(t->guest); }

static void throw_no_thread(rl_j_env *e)
{
    rl_j_throw_new(e, jobj_g.lib->out_of_memory, "unable to create new native thread");
}

void rl_j_thread_start(rl_j_env *e, rl_j_ref thread)
{
    if (thread == 0) {
        rl_j_throw_npe(e);
        return;
    }
    uint32_t off = jobj_g.lib->thread_handle;
    if (is_main(thread) || (off && jobj_get32(thread, off)) || jobj_env_by_thread(thread)) {
        rl_j_throw_new(e, jobj_g.lib->illegal_thread_state, NULL);
        return;
    }
    jobj_reap();
    rl_j_env *n = env_new(JOBJ_KIND_STARTED, thread, priority_of(e));
    if (!n) {
        throw_no_thread(e);
        return;
    }
    uint32_t zero = 0;
    if (off && !__atomic_compare_exchange_n((uint32_t *)(void *)(jobj_g.base + thread + off), &zero,
                                            n->priv->handle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        free(n);
        rl_j_throw_new(e, jobj_g.lib->illegal_thread_state, NULL);
        return;
    }
    if (jobj_env_add(n) != 0) {
        if (off)
            jobj_set32(thread, off, 0);
        free(n);
        throw_no_thread(e);
        return;
    }
    __atomic_fetch_add(&jobj_g.thread_count, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&n->priv->starting, 1u, __ATOMIC_RELEASE);
    const rl_j_thread_backend *b = jobj_g.cfg.backend;
    int rc = -1;
    if (jobj_g.det) {
        rc = jobj_det_spawn(n, thread_main);
    } else if (b && b->spawn) {
        rc = b->spawn(n, thread_main);
    } else {
        struct rl_thread *t = rl_thread_alloc();
        if (t) {
            t->guest = n;
            n->cpu = t->ctx;
            n->priv->host = t;
            rc = rl_thread_spawn(t, core_body);
            if (rc != 0) {
                n->priv->host = NULL;
                rl_thread_free(t);
            }
        }
    }
    if (rc != 0) {
        jobj_env_remove(n);
        __atomic_fetch_sub(&jobj_g.thread_count, 1u, __ATOMIC_ACQ_REL);
        if (off)
            jobj_set32(thread, off, 0);
        free(n);
        throw_no_thread(e);
        return;
    }
    __atomic_store_n(&n->priv->starting, 0u, __ATOMIC_RELEASE);
    if (jobj_g.det)
        jobj_det_yield(e);
}

bool rl_j_thread_alive(rl_j_ref thread) { return is_main(thread) || jobj_env_by_thread(thread) != NULL; }

/** @brief The nearer of two deadlines, 0 meaning none. */
static uint64_t sooner(uint64_t a, uint64_t b)
{
    if (!a)
        return b;
    if (!b)
        return a;
    return a < b ? a : b;
}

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
    if (jobj_take_interrupt(e))
        return;
    uint64_t deadline = ms ? jobj_deadline(ms, 0) : 0;
    while (rl_j_thread_alive(thread) && !jobj_woken(e)) {
        if (deadline && jobj_now_ns() >= deadline)
            break;
        jobj_block(e, sooner(deadline, jobj_poll_deadline(10)));
    }
    if (jobj_woken(e))
        jobj_take_interrupt(e);
    else
        jobj_reap();
}

static uint64_t ms_to_ns(uint64_t at_ms)
{
    if (jobj_g.det) {
        if (at_ms <= jobj_g.epoch_ms)
            return 0;
        uint64_t d = at_ms - jobj_g.epoch_ms;
        return d > UINT64_MAX / 2000000u ? UINT64_MAX / 2 : d * 1000000u;
    }
    uint64_t now_ms = rl_j_time_ms(), now = rl_clock_ns();
    if (at_ms <= now_ms)
        return now;
    uint64_t d = at_ms - now_ms;
    return d > UINT64_MAX / 4000000u ? UINT64_MAX / 2 : now + d * 1000000u;
}

uint64_t jobj_post_due_ns(void)
{
    jobj_lock_take(&jobj_g.task_lock);
    uint64_t at = jobj_g.task_count ? jobj_g.tasks[0].at_ms : UINT64_MAX;
    jobj_lock_give(&jobj_g.task_lock);
    return at == UINT64_MAX ? UINT64_MAX : ms_to_ns(at);
}

bool jobj_post_notice(void)
{
    bool due = false;
    uint64_t now = rl_j_time_ms();
    jobj_lock_take(&jobj_g.task_lock);
    for (uint32_t i = 0; i < jobj_g.task_count && jobj_g.tasks[i].at_ms <= now; i++)
        if (!jobj_g.tasks[i].seen) {
            jobj_g.tasks[i].seen = true;
            due = true;
        }
    jobj_lock_give(&jobj_g.task_lock);
    return due;
}

/** @brief Runs the due posted tasks on the main thread e (in Java code); an exception one leaves is reported. */
static void run_due(rl_j_env *e)
{
    rl_j_ref pending = rl_j_exception_take(e);
    rl_j_run_posted(e);
    report_uncaught(e, rl_j_exception_take(e));
    e->exc = pending;
}

bool jobj_sleep_until(rl_j_env *e, uint64_t deadline_ns)
{
    bool main = e == &jobj_g.main_env;
    while (!jobj_woken(e) && jobj_now_ns() < deadline_ns) {
        uint64_t d = deadline_ns;
        if (main) {
            run_due(e);
            if (jobj_woken(e) || jobj_now_ns() >= deadline_ns)
                break;
            uint64_t p = jobj_post_due_ns();
            if (p < d)
                d = p > jobj_now_ns() ? p : jobj_now_ns() + 1;
        }
        jobj_block(e, d);
    }
    return jobj_woken(e);
}

void rl_j_thread_sleep(rl_j_env *e, int64_t ms, int32_t ns)
{
    if (ms < 0 || ns < 0 || ns > 999999) {
        rl_j_throw_new(e, illegal_argument(), "timeout value is negative or nanos out of range");
        return;
    }
    if (jobj_take_interrupt(e))
        return;
    if (!ms && !ns) {
        rl_j_thread_yield(e);
        return;
    }
    if (jobj_sleep_until(e, jobj_deadline(ms, ns)))
        jobj_take_interrupt(e);
}

void rl_j_thread_yield(rl_j_env *e)
{
    rl_j_safepoint(e);
    if (jobj_g.det)
        jobj_det_yield(e);
    else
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
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *t = jobj_g.envs[i];
        if (t->thread != thread)
            continue;
        __atomic_store_n(&t->priv->priority, priority, __ATOMIC_RELAXED);
        if (b && b->priority)
            b->priority(t, priority);
        break;
    }
    jobj_lock_give(&jobj_g.env_lock);
}

int32_t rl_j_thread_count(void) { return (int32_t)__atomic_load_n(&jobj_g.thread_count, __ATOMIC_ACQUIRE); }

rl_j_env *rl_j_attach(const char *name)
{
    (void)name;
    rl_j_env *cur = rl_j_current();
    if (cur)
        return cur;
    if (!jobj_g.prog || jobj_g.det)
        return NULL;
    jobj_reap();
    rl_j_env *e = env_new(JOBJ_KIND_ATTACHED, 0, 5);
    if (!e)
        return NULL;
    if (jobj_env_add(e) != 0) {
        free(e);
        return NULL;
    }
    __atomic_fetch_add(&jobj_g.thread_count, 1u, __ATOMIC_ACQ_REL);
    jobj_set_current(e);
    rl_j_enter_java(e);
    rl_j_ref t = jobj_alloc(e, jobj_g.lib->thread, jobj_g.lib->thread->size);
    if (!t) {
        e->exc = 0;
        rl_j_leave_java(e);
        jobj_env_remove(e);
        __atomic_fetch_sub(&jobj_g.thread_count, 1u, __ATOMIC_ACQ_REL);
        jobj_set_current(NULL);
        free(e);
        return NULL;
    }
    if (jobj_g.lib->thread_handle)
        jobj_set32(t, jobj_g.lib->thread_handle, e->priv->handle);
    e->thread = t;
    return e;
}

void rl_j_detach(rl_j_env *e)
{
    if (!e || e->priv->kind != JOBJ_KIND_ATTACHED || rl_j_current() != e)
        return;
    if (__atomic_load_n(&e->priv->state, __ATOMIC_SEQ_CST) != JOBJ_IN_JAVA)
        rl_j_enter_java(e);
    end_thread(e);
    zombie_push(e);
    jobj_reap();
}

static bool task_before(const jobj_task *a, const jobj_task *b)
{
    return a->at_ms < b->at_ms || (a->at_ms == b->at_ms && a->seq < b->seq);
}

void rl_j_post(rl_j_task *fn, void *user, uint64_t at_ms)
{
    jobj_lock_take(&jobj_g.task_lock);
    if (jobj_g.task_count == jobj_g.task_cap) {
        uint32_t cap = jobj_g.task_cap ? jobj_g.task_cap * 2 : 16;
        jobj_task *n = realloc(jobj_g.tasks, cap * sizeof *n);
        if (!n) {
            jobj_lock_give(&jobj_g.task_lock);
            return;
        }
        jobj_g.tasks = n;
        jobj_g.task_cap = cap;
    }
    jobj_task t = { .fn = fn, .user = user, .at_ms = at_ms, .seq = jobj_g.task_seq++ };
    uint32_t i = jobj_g.task_count++;
    while (i > 0 && task_before(&t, &jobj_g.tasks[i - 1])) {
        jobj_g.tasks[i] = jobj_g.tasks[i - 1];
        i--;
    }
    jobj_g.tasks[i] = t;
    jobj_lock_give(&jobj_g.task_lock);
    if (jobj_g.det)
        jobj_det_post();
    else if (jobj_g.prog)
        jobj_unpark(&jobj_g.main_env);
}

uint64_t rl_j_run_posted(rl_j_env *e)
{
    for (;;) {
        jobj_lock_take(&jobj_g.task_lock);
        if (jobj_g.task_count == 0) {
            jobj_lock_give(&jobj_g.task_lock);
            return UINT64_MAX;
        }
        jobj_task t = jobj_g.tasks[0];
        if (t.at_ms > rl_j_time_ms()) {
            jobj_lock_give(&jobj_g.task_lock);
            return t.at_ms;
        }
        memmove(jobj_g.tasks, jobj_g.tasks + 1, (jobj_g.task_count - 1) * sizeof *jobj_g.tasks);
        jobj_g.task_count--;
        jobj_lock_give(&jobj_g.task_lock);
        t.fn(e, t.user);
        if (e->exc)
            return 0;
    }
}

bool jobj_held(rl_j_env *e)
{
    return __atomic_load_n(&jobj_g.suspend_depth, __ATOMIC_SEQ_CST) && e != jobj_g.suspender && !jobj_stopping(e);
}

/** @brief Waits until no other environment is in Java code (they stop at safepoints or before re-entering). */
static void wait_others_out(rl_j_env *self, bool only_started)
{
    for (uint32_t spin = 0;; spin++) {
        bool busy = false;
        jobj_lock_take(&jobj_g.env_lock);
        for (uint32_t i = 0; i < jobj_g.env_count; i++) {
            rl_j_env *o = jobj_g.envs[i];
            if (o == self)
                continue;
            if (only_started) {
                busy |= o->priv->kind == JOBJ_KIND_STARTED;
            } else {
                __atomic_store_n(&o->poll, 1u, __ATOMIC_SEQ_CST);
                busy |= __atomic_load_n(&o->priv->state, __ATOMIC_SEQ_CST) == JOBJ_IN_JAVA && !jobj_stopping(o);
            }
        }
        jobj_lock_give(&jobj_g.env_lock);
        if (!busy)
            return;
        if (self && (only_started || jobj_g.det))
            jobj_block(self, jobj_poll_deadline(5));
        else if (spin < 64)
            rl_host_yield();
        else
            rl_sleep_ns(200000u);
    }
}

void rl_j_suspend_all(void)
{
    rl_j_env *self = rl_j_current();
    jobj_lock_take(&jobj_g.env_lock);
    if (__atomic_fetch_add(&jobj_g.suspend_depth, 1u, __ATOMIC_SEQ_CST) == 0)
        jobj_g.suspender = self;
    jobj_lock_give(&jobj_g.env_lock);
    bool in_java = self && __atomic_load_n(&self->priv->state, __ATOMIC_SEQ_CST) == JOBJ_IN_JAVA;
    if (in_java)
        rl_j_leave_java(self);
    wait_others_out(self, false);
    if (in_java)
        rl_j_enter_java(self);
}

void rl_j_resume_all(void)
{
    bool last = false;
    jobj_lock_take(&jobj_g.env_lock);
    if (jobj_g.suspend_depth && __atomic_sub_fetch(&jobj_g.suspend_depth, 1u, __ATOMIC_SEQ_CST) == 0) {
        jobj_g.suspender = NULL;
        last = true;
    }
    jobj_lock_give(&jobj_g.env_lock);
    if (!last)
        return;
    if (jobj_g.det)
        jobj_det_post();
    else
        jobj_unpark_all();
}

void rl_j_stop_all(void)
{
    rl_j_env *self = rl_j_current();
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *o = jobj_g.envs[i];
        if (o == self)
            continue;
        __atomic_store_n(&o->priv->stop, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&o->poll, 1u, __ATOMIC_SEQ_CST);
        jobj_unpark(o);
    }
    jobj_lock_give(&jobj_g.env_lock);
    if (jobj_g.det)
        jobj_det_post();
    wait_others_out(self, true);
    jobj_reap();
}

bool jobj_check_stop(rl_j_env *e)
{
    if (!jobj_stopping(e))
        return false;
    e->exc = jobj_g.stop_exc;
    return true;
}

uint64_t jobj_now_ns(void) { return jobj_g.det ? __atomic_load_n(&jobj_g.vnow, __ATOMIC_ACQUIRE) : rl_clock_ns(); }

uint64_t jobj_poll_deadline(uint32_t ms) { return jobj_g.det ? 0 : rl_clock_ns() + (uint64_t)ms * 1000000u; }

uint64_t rl_j_time_ms(void)
{
    if (jobj_g.det)
        return jobj_g.epoch_ms + __atomic_load_n(&jobj_g.vnow, __ATOMIC_ACQUIRE) / 1000000u;
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
        return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t rl_j_time_ns(void) { return jobj_now_ns(); }
