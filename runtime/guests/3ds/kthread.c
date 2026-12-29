/**
 * @file kthread.c
 * @brief Guest threads and the run token. Each guest thread is a host
 * thread; on each core one thread, the holder, runs guest code. The design
 * is the Switch layer's ksched.c reduced to what the 3DS application cores
 * do: the ready thread of the highest priority (lowest number) on a core
 * holds its token, first come first served within a priority; a thread
 * gives the token up when it blocks in the kernel, ends or yields
 * (svcSleepThread with 0), and gives it to a thread of a higher priority
 * that became ready on its core at its next SVC or preemption point (the
 * waker ends the holder's clock budget, docs/abi.md section 14.1). Threads
 * of one priority are not time sliced.
 *
 * Timeouts are host deadlines (monotonic ns); the timer objects fire from a
 * host thread of their own.
 */
#include "ctr.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

ctr_process ctr_p;

static pthread_cond_t g_park = PTHREAD_COND_INITIALIZER;

void ctr_lock(void) { pthread_mutex_lock(&ctr_p.lock); }
void ctr_unlock(void) { pthread_mutex_unlock(&ctr_p.lock); }

ctr_thread *ctr_self(rl_ctx *c)
{
    struct rl_thread *rt = c ? c->thread : NULL;
    return rt ? rt->guest : NULL;
}

uint64_t ctr_ticks(void) { return rl_ns_to_ticks(rl_clock_ns() - ctr_p.boot_ns); }

uint64_t ctr_deadline(int64_t ns)
{
    if (ns < 0)
        return 0;
    uint64_t now = rl_clock_ns();
    return (uint64_t)ns > UINT64_MAX - now ? 0 : now + (uint64_t)ns;
}

/** @brief Waits on cv until signaled or the host monotonic deadline (0: none); true when the deadline passed. */
static bool wait_until(pthread_cond_t *cv, uint64_t deadline)
{
    if (!deadline) {
        pthread_cond_wait(cv, &ctr_p.lock);
        return false;
    }
    uint64_t now = rl_clock_ns();
    if (now >= deadline)
        return true;
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    uint64_t left = deadline - now;
    ts.tv_sec += (time_t)(left / 1000000000u);
    ts.tv_nsec += (long)(left % 1000000000u);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(cv, &ctr_p.lock, &ts);
    return rl_clock_ns() >= deadline;
}

static _Thread_local ctr_thread *running_guest;
static void finish_process_exit(void);
static void leave_core(ctr_thread *t);

_Noreturn void ctr_park(void)
{
    if (ctr_p.exiting && running_guest) {
        ctr_thread *t = running_guest;
        running_guest = NULL;
        t->state = CTR_TS_DEAD;
        t->wn = 0;
        t->warb = NULL;
        leave_core(t);
        ctr_release_wait_refs(t);
        ctr_mutex_release_owned(t);
        if (--ctr_p.live == 0)
            finish_process_exit();
    }
    for (;;)
        pthread_cond_wait(&g_park, &ctr_p.lock);
}

/** @brief The ready thread that should hold core next, or NULL. */
static ctr_thread *pick(int32_t core)
{
    ctr_thread *best = NULL;
    for (ctr_thread *t = ctr_p.threads; t; t = t->next)
        if (t->state == CTR_TS_READY && t->core == core &&
            (!best || t->prio < best->prio || (t->prio == best->prio && t->seq < best->seq)))
            best = t;
    return best;
}

/** @brief Gives a free core's token to its best ready thread. */
static void grant(int32_t core)
{
    ctr_core *k = &ctr_p.cores[core];
    if (k->holder)
        return;
    ctr_thread *t = pick(core);
    if (!t)
        return;
    k->holder = t;
    pthread_cond_signal(&t->cv);
}

/** @brief t (not a holder) becomes ready; a running holder of a lower priority on its core is asked to leave. */
static void make_ready(ctr_thread *t, bool front)
{
    ctr_core *k = &ctr_p.cores[t->core];
    t->state = CTR_TS_READY;
    t->seq = front ? -(++ctr_p.seq) : ++ctr_p.seq;
    grant(t->core);
    if (k->holder && k->holder != t && t->prio < k->holder->prio && k->holder->c)
        rl_preempt_request(k->holder->c);
}

/** @brief The ready thread t waits until it holds its core. */
static void wait_core(ctr_thread *t)
{
    ctr_core *k = &ctr_p.cores[t->core];
    while (k->holder != t) {
        if (ctr_p.exiting)
            ctr_park();
        pthread_cond_wait(&t->cv, &ctr_p.lock);
    }
    t->state = CTR_TS_RUNNING;
    if (ctr_p.exiting)
        ctr_park();
}

static void take_core(ctr_thread *t, bool front)
{
    make_ready(t, front);
    wait_core(t);
}

/** @brief The holder t gives its core up (it blocks, yields or ends). */
static void leave_core(ctr_thread *t)
{
    ctr_core *k = &ctr_p.cores[t->core];
    if (k->holder == t)
        k->holder = NULL;
    grant(t->core);
}

void ctr_mutex_priorities(void)
{
    for (ctr_thread *t = ctr_p.threads; t; t = t->next)
        t->prio = t->base_prio;
    bool changed;
    do {
        changed = false;
        for (ctr_thread *t = ctr_p.threads; t; t = t->next) {
            if (t->state != CTR_TS_WAITING || t->wdone)
                continue;
            for (int32_t i = 0; i < t->wn; i++) {
                ctr_obj *o = t->wobj[i];
                if (o->kind != CTR_K_MUTEX)
                    continue;
                ctr_thread *owner = ((ctr_mutex *)o)->owner;
                if (owner && t->prio < owner->prio) {
                    owner->prio = t->prio;
                    changed = true;
                }
            }
        }
    } while (changed);
    for (int32_t core = 0; core < CTR_CORES; core++) {
        ctr_thread *holder = ctr_p.cores[core].holder;
        if (!holder || holder->state != CTR_TS_RUNNING || !holder->c)
            continue;
        ctr_thread *best = pick(core);
        if (best && best->prio < holder->prio)
            rl_preempt_request(holder->c);
    }
}

static void mutex_wait_changed(ctr_thread *t)
{
    for (int32_t i = 0; i < t->wn; i++) {
        if (t->wobj[i]->kind == CTR_K_MUTEX) {
            ctr_mutex_priorities();
            return;
        }
    }
}

void ctr_wake(ctr_thread *t, uint32_t result, int32_t index)
{
    if (t->wdone)
        return;
    t->wdone = true;
    t->wresult = result;
    t->windex = index;
    t->warb = NULL;
    mutex_wait_changed(t);
    pthread_cond_signal(&t->cv);
}

void ctr_block(ctr_thread *t, uint64_t deadline)
{
    t->state = CTR_TS_WAITING;
    mutex_wait_changed(t);
    leave_core(t);
    while (!t->wdone) {
        if (ctr_p.exiting)
            ctr_park();
        if (wait_until(&t->cv, deadline) && !t->wdone)
            ctr_wake(t, CTR_TIMEOUT, -1);
    }
    t->wn = 0;
    t->warb = NULL;
    take_core(t, false);
}

bool ctr_external_wait(ctr_thread *t, void (*wait)(void *), void *arg)
{
    t->state = CTR_TS_WAITING;
    leave_core(t);
    ctr_unlock();
    wait(arg);
    ctr_lock();
    if (ctr_p.exiting)
        return false;
    make_ready(t, false);
    while (!ctr_p.exiting && ctr_p.cores[t->core].holder != t)
        pthread_cond_wait(&t->cv, &ctr_p.lock);
    if (ctr_p.exiting)
        return false;
    t->state = CTR_TS_RUNNING;
    return true;
}

void ctr_resched_point(ctr_thread *t)
{
    if (ctr_p.exiting)
        ctr_park();
    ctr_thread *best = pick(t->core);
    if (!best || best->prio >= t->prio)
        return;
    leave_core(t);
    take_core(t, true);
}

void ctr_sleep(ctr_thread *t, int64_t ns)
{
    if (ns <= 0) {
        ctr_thread *best = pick(t->core);
        if (!best || best->prio > t->prio)
            return;
        leave_core(t);
        take_core(t, false);
        return;
    }
    t->wn = 0;
    t->wdone = false;
    t->state = CTR_TS_WAITING;
    leave_core(t);
    uint64_t deadline = ctr_deadline(ns);
    while (!t->wdone) {
        if (ctr_p.exiting)
            ctr_park();
        if (wait_until(&t->cv, deadline))
            break;
    }
    t->wdone = true;
    take_core(t, false);
}

/** @brief The preemption hook: a better thread is ready on the holder's core, or the process is ending. */
static void preempted(rl_ctx *c)
{
    ctr_lock();
    ctr_thread *t = ctr_self(c);
    rl_preempt_clear(c);
    if (t)
        ctr_resched_point(t);
    ctr_unlock();
}

static void thread_drop(ctr_obj *o)
{
    ctr_thread *t = (ctr_thread *)o;
    pthread_cond_destroy(&t->cv);
}

uint32_t ctr_thread_create(uint32_t entry, uint32_t arg, uint32_t stack, int32_t prio, int32_t core, ctr_thread **out)
{
    if (prio < 0 || prio > 0x3F)
        return CTR_OUT_OF_RANGE;
    int32_t ideal_core = core;
    if (core == -2 || core == -1)
        core = 0;
    if (core < 0 || core >= CTR_CORES)
        return CTR_OUT_OF_RANGE;
    if (ctr_p.current[2] >= ctr_p.limit[2])
        return CTR_LIMIT;
    uint32_t slot = 0;
    while (slot < CTR_TLS_SLOTS && (ctr_p.tls_used >> slot & 1u))
        slot++;
    if (slot == CTR_TLS_SLOTS)
        return CTR_LIMIT;
    uint32_t tls = CTR_TLS_BASE + slot * CTR_TLS_SIZE;
    if (ctr_tls_map(tls) != 0)
        return CTR_OUT_OF_MEMORY;
    struct rl_thread *rt = rl_thread_alloc();
    ctr_thread *t = rt ? ctr_obj_new(CTR_K_THREAD, sizeof *t) : NULL;
    if (!t) {
        rl_thread_free(rt);
        return CTR_OUT_OF_MEMORY;
    }
    static const uint8_t zero[CTR_TLS_SIZE];
    rl_vm_kernel_write(&ctr_p.vm, tls, zero, sizeof zero);
    ctr_p.tls_used |= 1ull << slot;
    ctr_p.current[2]++;
    t->o.drop = thread_drop;
    pthread_cond_init(&t->cv, NULL);
    t->rt = rt;
    t->c = rt->ctx;
    t->dsp_work_left = UINT32_MAX;
    t->c->machine = &t->dsp_work_left;
    rt->guest = t;
    rt->entry = entry;
    t->id = ctr_p.next_tid++;
    t->prio = t->base_prio = prio;
    t->core = core;
    t->ideal_core = ideal_core;
    t->tls = tls;
    t->slot = slot;
    t->entry = entry;
    t->arg = arg;
    t->stack = stack;
    t->state = CTR_TS_WAITING;
    t->wdone = true;
    rl_ctx *c = t->c;
    rl_arm32_set_cpsr(c, RL_ARM32_USR | ((entry & 1u) ? 0x20u : 0u));
    c->r[0] = arg;
    c->r[13] = stack;
    c->r[14] = 0;
    memset(c->d, 0, sizeof c->d);
    c->fpscr_ctrl = RL_3DS_FPSCR_DEFAULT;
    c->fpscr_stat = 0;
    rl_preempt_clear(c);
    t->next = ctr_p.threads;
    ctr_p.threads = t;
    *out = t;
    return CTR_OK;
}

static void park_if_exiting(void)
{
    if (ctr_p.exiting)
        ctr_park();
}

/** @brief The host thread of a guest thread: holds its core, runs the entry, and ends the thread or the process as the run ended. */
static void body(struct rl_thread *rt)
{
    ctr_thread *t = rt->guest;
    running_guest = t;
    rl_fault_thread_init();
    ctr_lock();
    wait_core(t);
    ctr_unlock();
    rl_ctx *c = t->c;
    int r = rl_arm32_run(c, ctr_p.vm.base, t->entry & ~1u);
    ctr_lock();
    park_if_exiting();
    rl_pending *p = &rl_common(c)->pend;
    if (r == RL_PENDING && p->kind == RL_PEND_EXIT_THREAD) {
        ctr_thread_exit(t);
        ctr_unlock();
        return;
    }
    uint32_t code;
    if (r == RL_PENDING && p->kind == RL_PEND_EXIT_PROCESS)
        code = p->code;
    else if (r == RL_OK)
        code = rl_stop_code(c, "3ds", "thread %u returned from its entry 0x%08x (a thread ends with svcExitThread)", t->id,
                            t->entry);
    else
        code = rl_stop_code(c, "3ds", "thread %u stopped (pending record %u)", t->id, (unsigned)p->kind);
    ctr_process_exit(code);
    ctr_park();
}

int ctr_thread_start(ctr_thread *t)
{
    ctr_obj_ref(&t->o);
    ctr_p.live++;
    make_ready(t, false);
    if (rl_thread_spawn(t->rt, body) != 0) {
        ctr_p.live--;
        t->state = CTR_TS_DEAD;
        leave_core(t);
        ctr_obj_unref(&t->o);
        return -1;
    }
    rl_thread_detach(t->rt);
    return 0;
}

void ctr_thread_exit(ctr_thread *t)
{
    t->state = CTR_TS_DEAD;
    leave_core(t);
    ctr_mutex_release_owned(t);
    ctr_p.tls_used &= ~(1ull << t->slot);
    ctr_p.current[2]--;
    ctr_obj_signaled(&t->o);
    if (--ctr_p.live == 0) {
        if (ctr_p.exiting)
            finish_process_exit();
        else
            ctr_process_exit(0);
    }
}

static void finish_process_exit(void)
{
    if (!ctr_release_handles()) {
        rl_log(RL_LOG_ERROR, "3ds", "retiring guest memory after IPC mapping discard failed at exit");
        ctr_mem_fini();
        ctr_release_handles();
    }
    ctr_mem_release_backings();
    ctr_srv_ports_close();
    if (ctr_p.notifications.semaphore) {
        ctr_obj_unref(&ctr_p.notifications.semaphore->o);
        ctr_p.notifications.semaphore = NULL;
    }
    ctr_p.exited = true;
    pthread_cond_broadcast(&ctr_p.exit_cv);
}

void ctr_process_exit(uint32_t code)
{
    if (ctr_p.exiting)
        return;
    ctr_p.exiting = true;
    ctr_p.exit_code = code;
    for (ctr_thread *t = ctr_p.threads; t; t = t->next) {
        pthread_cond_signal(&t->cv);
        if (t->state == CTR_TS_RUNNING && t->c)
            rl_preempt_request(t->c);
    }
    pthread_cond_broadcast(&ctr_p.timer_cv);
    pthread_cond_broadcast(&ctr_p.exit_cv);
    if (!ctr_p.live)
        finish_process_exit();
}

void ctr_timer_expire(ctr_event *e, uint64_t now)
{
    e->due = e->period ? e->due + e->period : 0;
    if (e->due && e->due < now)
        e->due = now + e->period;
    e->signaled = true;
    ctr_obj_signaled(&e->o);
}

static void *timer_main(void *arg)
{
    (void)arg;
    ctr_lock();
    while (!ctr_p.exiting) {
        uint64_t due = 0;
        for (uint32_t i = 0; i < ctr_p.timer_count; i++) {
            ctr_event *e = ctr_p.timers[i];
            if (e->due && (!due || e->due < due))
                due = e->due;
        }
        if (due && rl_clock_ns() < due) {
            wait_until(&ctr_p.timer_cv, due);
            continue;
        }
        if (!due) {
            pthread_cond_wait(&ctr_p.timer_cv, &ctr_p.lock);
            continue;
        }
        uint64_t now = rl_clock_ns();
        for (uint32_t i = 0; i < ctr_p.timer_count; i++) {
            ctr_event *e = ctr_p.timers[i];
            if (!e->due || e->due > now)
                continue;
            ctr_timer_expire(e, now);
        }
    }
    ctr_unlock();
    return NULL;
}

int ctr_timers_start(void)
{
    if (ctr_p.timer_running)
        return 0;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&ctr_p.timer_thread, &a, timer_main, NULL);
    pthread_attr_destroy(&a);
    if (r != 0)
        return -1;
    ctr_p.timer_running = true;
    return 0;
}

void ctr_timers_kick(void) { pthread_cond_signal(&ctr_p.timer_cv); }

int ctr_run_main(uint32_t entry, int32_t prio, uint32_t *code)
{
    ctr_lock();
    ctr_thread *t = NULL;
    if (ctr_thread_create(entry, 0, CTR_STACK_TOP, prio, 0, &t) != CTR_OK || ctr_thread_start(t) != 0) {
        ctr_unlock();
        return -1;
    }
    while (!ctr_p.exited)
        pthread_cond_wait(&ctr_p.exit_cv, &ctr_p.lock);
    *code = ctr_p.exit_code;
    ctr_unlock();
    return 0;
}

static void process_init(const ctr_runtime_profile *profile)
{
    memset(&ctr_p, 0, sizeof ctr_p);
    ctr_p.profile = profile;
    pthread_mutex_init(&ctr_p.lock, NULL);
    pthread_cond_init(&ctr_p.exit_cv, NULL);
    pthread_cond_init(&ctr_p.timer_cv, NULL);
    ctr_p.o.kind = CTR_K_PROCESS;
    ctr_p.o.refs = 1;
    ctr_p.reslimit.kind = CTR_K_RESLIMIT;
    ctr_p.reslimit.refs = 1;
    ctr_p.next_tid = 0x20;
    ctr_p.pid = 0x28;
    ctr_p.boot_ns = rl_clock_ns();
    static const uint64_t limits[CTR_RL_COUNT] = { 0x18, 0, 32, 32, 32, 8, 8, 16, 2, 0 };
    memcpy(ctr_p.limit, limits, sizeof limits);
    ctr_p.limit[1] = ctr_p.profile->appmem_size;
    rl_set_preempt_hook(preempted);
}

/** @brief Sets the kernel's process state to that of a new process (one per run). */
void ctr_process_init(void)
{
    static const ctr_runtime_profile old_profile = {
        .model = RL_3DS_MODEL_OLD,
        .appmem_type = 0,
        .appmem_size = 0x04000000u,
        .sysmem_size = 0x02C00000u,
        .basemem_size = 0x01400000u,
        .linear_base = CTR_LINEAR_BASE,
        .linear_size = CTR_LINEAR_END - CTR_LINEAR_BASE,
        .linear_alloc_size = CTR_LINEAR_END - CTR_LINEAR_BASE,
    };
    process_init(&old_profile);
}

void ctr_process_init_new_prod(void)
{
    static const ctr_runtime_profile new_prod_profile = {
        .model = RL_3DS_MODEL_NEW,
        .appmem_type = 6,
        .appmem_size = 0x07C00000u,
        .sysmem_size = 0x06400000u,
        .basemem_size = 0x02000000u,
        .linear_base = 0x30000000u,
        .linear_size = 0x10000000u,
        .linear_alloc_size = 0x07C00000u,
    };
    process_init(&new_prod_profile);
}

void ctr_process_init_new_dev1(void)
{
    static const ctr_runtime_profile new_dev1_profile = {
        .model = RL_3DS_MODEL_NEW,
        .appmem_type = 7,
        .appmem_size = 0x0B200000u,
        .sysmem_size = 0x02E00000u,
        .basemem_size = 0x02000000u,
        .linear_base = 0x30000000u,
        .linear_size = 0x10000000u,
        .linear_alloc_size = 0x0B200000u,
    };
    process_init(&new_dev1_profile);
}
