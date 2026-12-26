/**
 * @file kernel.c
 * @brief The process, the UID table and the threads on the run token. Each
 * guest thread is a host thread made when it starts (sceKernelStartThread)
 * and ended when it exits or returns from its entry; the guest thread object
 * stays, dormant, so it can be started again or waited for.
 *
 * Timeouts are host deadlines (monotonic ns).
 */
#include "vita.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

vita_process vita_p;

static pthread_cond_t g_park = PTHREAD_COND_INITIALIZER;

void vita_lock(void) { pthread_mutex_lock(&vita_p.lock); }
void vita_unlock(void) { pthread_mutex_unlock(&vita_p.lock); }

vita_thread *vita_self(rl_ctx *c)
{
    struct rl_thread *rt = c ? c->thread : NULL;
    return rt ? rt->guest : NULL;
}

_Noreturn void vita_park(void)
{
    for (;;)
        pthread_cond_wait(&g_park, &vita_p.lock);
}

uint64_t vita_deadline_us(uint64_t us)
{
    uint64_t now = rl_clock_ns();
    if (us > (UINT64_MAX - now) / 1000u)
        return 0;
    return now + us * 1000u;
}

/** @brief Waits on cv until signaled or the host monotonic deadline (0: none); true when the deadline passed. */
static bool wait_until(pthread_cond_t *cv, uint64_t deadline)
{
    if (!deadline) {
        pthread_cond_wait(cv, &vita_p.lock);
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
    pthread_cond_timedwait(cv, &vita_p.lock, &ts);
    return rl_clock_ns() >= deadline;
}

/** @brief The ready thread that should hold the token next, or NULL. */
static vita_thread *pick(void)
{
    vita_thread *best = NULL;
    for (vita_thread *t = vita_p.threads; t; t = t->next)
        if (t->state == VITA_TS_READY && (!best || t->prio < best->prio || (t->prio == best->prio && t->seq < best->seq)))
            best = t;
    return best;
}

/** @brief Gives a free token to the best ready thread. */
static void grant(void)
{
    if (vita_p.holder)
        return;
    vita_thread *t = pick();
    if (!t)
        return;
    vita_p.holder = t;
    pthread_cond_signal(&t->cv);
}

/** @brief t (not the holder) becomes ready; a running holder of a lower priority is asked to leave. */
static void make_ready(vita_thread *t, bool front)
{
    t->state = VITA_TS_READY;
    t->seq = front ? -(++vita_p.seq) : ++vita_p.seq;
    grant();
    vita_thread *h = vita_p.holder;
    if (h && h != t && t->prio < h->prio && h->c)
        rl_preempt_request(h->c);
}

/** @brief The ready thread t waits until it holds the token. */
static void wait_token(vita_thread *t)
{
    while (vita_p.holder != t) {
        if (vita_p.exiting)
            vita_park();
        pthread_cond_wait(&t->cv, &vita_p.lock);
    }
    t->state = VITA_TS_RUNNING;
    if (vita_p.exiting)
        vita_park();
}

static void take_token(vita_thread *t, bool front)
{
    make_ready(t, front);
    wait_token(t);
}

/** @brief The holder t gives the token up (it blocks, delays or ends). */
static void leave_token(vita_thread *t)
{
    if (vita_p.holder == t)
        vita_p.holder = NULL;
    grant();
}

void vita_wake(vita_thread *t, uint32_t result)
{
    if (t->wdone)
        return;
    t->wdone = true;
    t->wresult = result;
    t->wobj = NULL;
    pthread_cond_signal(&t->cv);
}

void vita_block(vita_thread *t, uint64_t deadline)
{
    t->state = VITA_TS_WAITING;
    t->wseq = ++vita_p.seq;
    leave_token(t);
    while (!t->wdone) {
        if (vita_p.exiting)
            vita_park();
        if (wait_until(&t->cv, deadline) && !t->wdone)
            vita_wake(t, SCE_KERNEL_ERROR_WAIT_TIMEOUT);
    }
    t->wobj = NULL;
    take_token(t, false);
}

void vita_resched_point(vita_thread *t)
{
    if (vita_p.exiting)
        vita_park();
    vita_thread *best = pick();
    if (!best || best->prio >= t->prio)
        return;
    leave_token(t);
    take_token(t, true);
}

void vita_delay(vita_thread *t, uint64_t us)
{
    if (!us) {
        vita_thread *best = pick();
        if (!best || best->prio > t->prio)
            return;
        leave_token(t);
        take_token(t, false);
        return;
    }
    t->wobj = NULL;
    t->wdone = false;
    t->state = VITA_TS_WAITING;
    leave_token(t);
    uint64_t deadline = vita_deadline_us(us);
    while (!t->wdone) {
        if (vita_p.exiting)
            vita_park();
        if (wait_until(&t->cv, deadline))
            break;
    }
    t->wdone = true;
    take_token(t, false);
}

vita_thread *vita_next_waiter(vita_obj *o)
{
    bool by_prio = (o->attr & VITA_ATTR_THREAD_PRIO) != 0;
    vita_thread *best = NULL;
    for (vita_thread *t = vita_p.threads; t; t = t->next) {
        if (t->state != VITA_TS_WAITING || t->wdone || t->wobj != o)
            continue;
        if (!best || (by_prio && t->prio < best->prio) || ((!by_prio || t->prio == best->prio) && t->wseq < best->wseq))
            best = t;
    }
    return best;
}

/** @brief The preemption hook: a better thread is ready, or the process is ending. */
static void preempted(rl_ctx *c)
{
    vita_lock();
    vita_thread *t = vita_self(c);
    rl_preempt_clear(c);
    if (t)
        vita_resched_point(t);
    vita_unlock();
}

int vita_obj_add(vita_obj *o, vita_kind kind, const char *name, uint32_t attr)
{
    for (uint32_t i = 0; i < VITA_OBJ_MAX; i++) {
        if (vita_p.objs[i])
            continue;
        vita_p.objs[i] = o;
        o->kind = kind;
        o->uid = 0x40010001u + (i << 1);
        o->attr = attr;
        snprintf(o->name, sizeof o->name, "%s", name ? name : "");
        return 0;
    }
    return -1;
}

vita_obj *vita_obj_get(uint32_t uid, vita_kind kind)
{
    if (uid < 0x40010001u || !(uid & 1u))
        return NULL;
    uint32_t i = (uid - 0x40010001u) >> 1;
    if (i >= VITA_OBJ_MAX)
        return NULL;
    vita_obj *o = vita_p.objs[i];
    return o && o->kind == kind && o->uid == uid ? o : NULL;
}

void vita_obj_remove(vita_obj *o)
{
    for (vita_thread *w; (w = vita_next_waiter(o));)
        vita_wake(w, SCE_KERNEL_ERROR_WAIT_DELETE);
    uint32_t i = (o->uid - 0x40010001u) >> 1;
    if (i < VITA_OBJ_MAX && vita_p.objs[i] == o)
        vita_p.objs[i] = NULL;
}

uint32_t vita_thread_create(uint32_t name, uint32_t entry, uint32_t prio, uint32_t stack, uint32_t attr, vita_thread **out)
{
    int32_t p = (int32_t)prio;
    if (prio & VITA_PRIO_RELATIVE)
        p = VITA_PRIO_DEFAULT + (int32_t)(prio - VITA_PRIO_DEFAULT_USER);
    if (p < VITA_PRIO_HIGHEST || p > VITA_PRIO_LOWEST)
        return SCE_KERNEL_ERROR_ILLEGAL_PRIORITY;
    if (!entry)
        return SCE_KERNEL_ERROR_INVALID_ARGUMENT;
    if (stack < VITA_PAGE)
        return SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE;
    stack = (stack + VITA_PAGE - 1u) & ~(VITA_PAGE - 1u);
    char n[VITA_NAME] = "";
    if (name && !vita_read_str(name, n, sizeof n))
        return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    vita_thread *t = calloc(1, sizeof *t);
    if (!t)
        return SCE_KERNEL_ERROR_NO_MEMORY;
    uint32_t base = vita_arena_alloc(stack + VITA_PAGE, VITA_PAGE);
    if (!base || vita_obj_add(&t->o, VITA_K_THREAD, n, attr) != 0) {
        if (base)
            vita_arena_free(base, stack + VITA_PAGE);
        free(t);
        return SCE_KERNEL_ERROR_NO_MEMORY;
    }
    pthread_cond_init(&t->cv, NULL);
    t->prio = p;
    t->entry = entry;
    t->stack_base = base;
    t->stack_size = stack;
    t->tls = base + stack;
    t->state = VITA_TS_DORMANT;
    t->wdone = true;
    t->next = vita_p.threads;
    vita_p.threads = t;
    *out = t;
    return t->o.uid;
}

/** @brief The host thread of a guest thread: holds the token, runs the entry, and ends the thread or the process as the run ended. */
static void body(struct rl_thread *rt)
{
    vita_thread *t = rt->guest;
    rl_fault_thread_init();
    vita_lock();
    wait_token(t);
    vita_unlock();
    rl_ctx *c = t->c;
    int r = rl_arm32_call_guest(c, vita_p.vm.base, t->entry & ~1u, VITA_THREAD_RETURN);
    if (r == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_REDIRECT)
        r = rl_arm32_run(c, vita_p.vm.base, (uint32_t)rl_common(c)->pend.pc);
    vita_lock();
    if (vita_p.exiting)
        vita_park();
    rl_pending *p = &rl_common(c)->pend;
    if (r == RL_OK) {
        vita_thread_end(t, (int32_t)c->r[0]);
        vita_unlock();
        return;
    }
    if (r == RL_PENDING && p->kind == RL_PEND_EXIT_THREAD) {
        vita_thread_end(t, t->exit_status);
        vita_unlock();
        return;
    }
    uint32_t code;
    if (r == RL_PENDING && p->kind == RL_PEND_EXIT_PROCESS)
        code = p->code;
    else
        code = rl_stop_code(c, "vita", "thread %s (0x%08x) stopped (pending record %u)", t->o.name, t->o.uid,
                            (unsigned)p->kind);
    vita_process_exit(code);
    vita_park();
}

uint32_t vita_thread_start(vita_thread *t, uint32_t arglen, uint32_t argp)
{
    if (t->state != VITA_TS_DORMANT)
        return SCE_KERNEL_ERROR_NOT_DORMANT;
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt)
        return SCE_KERNEL_ERROR_NO_MEMORY;
    uint32_t sp = t->stack_base + t->stack_size;
    uint32_t copy = 0;
    if (argp && arglen) {
        if (arglen > t->stack_size / 2u) {
            rl_thread_free(rt);
            return SCE_KERNEL_ERROR_ILLEGAL_SIZE;
        }
        uint8_t *buf = malloc(arglen);
        if (!buf || !vita_read(argp, buf, arglen)) {
            free(buf);
            rl_thread_free(rt);
            return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
        }
        sp = (sp - arglen) & ~7u;
        vita_write(sp, buf, arglen);
        free(buf);
        copy = sp;
    }
    static const uint8_t zero[VITA_TLS_SIZE];
    vita_write(t->tls, zero, sizeof zero);
    t->rt = rt;
    t->c = rt->ctx;
    rt->guest = t;
    rt->entry = t->entry;
    rl_ctx *c = t->c;
    rl_arm32_set_cpsr(c, 0x10u | ((t->entry & 1u) ? 0x20u : 0u));
    c->r[0] = arglen;
    c->r[1] = copy;
    c->r[13] = sp;
    c->r[14] = VITA_THREAD_RETURN;
    memset(c->d, 0, sizeof c->d);
    c->fpscr_ctrl = 0;
    c->fpscr_stat = 0;
    rl_preempt_clear(c);
    t->excl = false;
    t->tid_rw = 0;
    t->exit_status = 0;
    t->delete_on_exit = false;
    vita_p.live++;
    make_ready(t, false);
    if (rl_thread_spawn(rt, body) != 0) {
        vita_p.live--;
        t->state = VITA_TS_DORMANT;
        leave_token(t);
        t->rt = NULL;
        t->c = NULL;
        rl_thread_free(rt);
        return SCE_KERNEL_ERROR_NO_MEMORY;
    }
    rl_thread_detach(rt);
    return SCE_OK;
}

void vita_thread_end(vita_thread *t, int32_t status)
{
    t->exit_status = status;
    t->state = t->delete_on_exit ? VITA_TS_DELETED : VITA_TS_DORMANT;
    leave_token(t);
    t->rt = NULL;
    t->c = NULL;
    for (vita_thread *w; (w = vita_next_waiter(&t->o));) {
        w->wbits = (uint32_t)status;
        vita_wake(w, SCE_OK);
    }
    if (t->delete_on_exit)
        vita_obj_remove(&t->o);
    if (--vita_p.live == 0)
        vita_process_exit(0);
}

void vita_process_exit(uint32_t code)
{
    if (vita_p.exiting)
        return;
    vita_p.exiting = true;
    vita_p.exit_code = code;
    for (vita_thread *t = vita_p.threads; t; t = t->next) {
        pthread_cond_signal(&t->cv);
        if (t->state == VITA_TS_RUNNING && t->c)
            rl_preempt_request(t->c);
    }
    vita_p.exited = true;
    pthread_cond_broadcast(&vita_p.exit_cv);
}

int vita_start_main(uint32_t entry)
{
    vita_thread *t = NULL;
    uint32_t r = vita_thread_create(0, entry, VITA_PRIO_DEFAULT, VITA_MAIN_STACK, 0, &t);
    if (r & 0x80000000u)
        return -1;
    snprintf(t->o.name, sizeof t->o.name, "main");
    return vita_thread_start(t, 0, 0) == SCE_OK ? 0 : -1;
}

int vita_run_main(uint32_t entry, uint32_t *code)
{
    vita_lock();
    if (vita_start_main(entry) != 0) {
        vita_unlock();
        return -1;
    }
    while (!vita_p.exited)
        pthread_cond_wait(&vita_p.exit_cv, &vita_p.lock);
    *code = vita_p.exit_code;
    vita_unlock();
    return 0;
}

void vita_process_init(const rl_vita_program *p)
{
    memset(&vita_p, 0, sizeof vita_p);
    pthread_mutex_init(&vita_p.lock, NULL);
    pthread_cond_init(&vita_p.exit_cv, NULL);
    vita_p.prog = p;
    vita_p.arena = VITA_ARENA_BASE;
    vita_p.start_ns = rl_clock_ns();
    rl_set_preempt_hook(preempted);
}