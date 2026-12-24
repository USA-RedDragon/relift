/**
 * @file kthread.c
 * @brief Guest threads on host threads: creation, start, exit, priorities,
 * cores and the TLS slot behind tpidrro_el0.
 *
 * Argument checks follow Ryujinx (MIT) Syscall.CreateThread and friends.
 */
#include "gdbstub.h"
#include "hos.h"
#include "timed_wake.h"

#include <stdlib.h>
#include <string.h>

/**
 * @brief Where the kernel puts a thread's own handle in its TLS slot:
 * KProcess::Run for the main thread and svcCreateThread for the others
 * write it since 22.0.0 (switchbrew, 22.0.0 kernel changes), and SDK 22's
 * nn::os takes every lock owner from it. Older SDKs never read the word.
 */
#define TLS_OWN_HANDLE 0x110u

hos_thread *hos_current(void)
{
    struct rl_thread *rt = rl_thread_current();
    return rt ? rt->guest : NULL;
}

static void thread_destroy(hos_kobj *o)
{
    hos_thread *t = (hos_thread *)o;
    hos_lock();
    for (hos_thread **p = &hos.threads; *p; p = &(*p)->next_all)
        if (*p == t) {
            *p = t->next_all;
            break;
        }
    if (t->tls) {
        hos_tls_free(t->tls);
        t->tls = 0;
    }
    hos_unlock();
    pthread_cond_destroy(&t->cv);
#if defined(_WIN32)
    rl_timed_wake_free(t->timed_wake);
#endif
    rl_thread_free(t->rt);
    free(t);
}

static hos_thread *new_thread(int32_t prio, int32_t core)
{
    hos_thread *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->rt = rl_thread_alloc();
    if (!t->rt) {
        free(t);
        return NULL;
    }
    t->tls = hos_tls_alloc();
    if (!t->tls) {
        rl_thread_free(t->rt);
        free(t);
        return NULL;
    }
    hos_kobj_init(&t->obj, KOBJ_THREAD, thread_destroy);
    pthread_cond_init(&t->cv, NULL);
#if defined(_WIN32)
    t->timed_wake = rl_timed_wake_new();
#elif !defined(__APPLE__)
    {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_destroy(&t->cv);
        pthread_cond_init(&t->cv, &ca);
        pthread_condattr_destroy(&ca);
    }
#endif
    t->rt->guest = t;
    t->rt->ctx->tpidrro_el0 = t->tls;
    t->prio = prio;
    t->base_prio = prio;
    t->core = core;
    t->affinity = 1ull << core;
    t->active_core = core;
    t->cur_core = -1;
    t->id = hos.next_thread_id++;
    t->next_all = hos.threads;
    hos.threads = t;
    return t;
}

hos_thread *hos_thread_get(uint32_t h)
{
    return (hos_thread *)hos_handle_get(h, KOBJ_THREAD);
}

static bool prio_ok(int32_t prio)
{
    return prio >= 0 && prio <= 63 && (hos.cfg.priority_mask >> prio) & 1;
}

static bool core_ok(int32_t core)
{
    return core >= 0 && core < 64 && (hos.cfg.core_mask >> core) & 1;
}

/** @brief hos_stack_notify's hook. */
static void (*g_stack_hook)(uint64_t lo, uint64_t hi);

/**
 * @brief The guest memory a thread whose stack starts at top may use as its stack (hos lock held): the memory block
 * below top (a mapped stack's block exactly; in other memory, all of its block, which may be far more). Empty for no
 * top or unmapped memory.
 */
static void stack_span(uint64_t top, uint64_t *lo, uint64_t *hi)
{
    *lo = *hi = 0;
    if (!top)
        return;
    rl_vm_block b = rl_vm_query(&hos.vm, top - 1);
    if (!b.size || !b.perm || b.addr >= top)
        return;
    *lo = b.addr;
    *hi = top;
}

/** @brief The stack a thread starts with known: its top STACK_FIRST bytes, within the memory block below the top. */
#define STACK_FIRST 0x10000u

/**
 * @brief Thread t's known stack [lo, hi): from its top down to t->stack_lo, which starts STACK_FIRST below the top
 * and moves down as the stack pointer goes lower (sp_left). Lock held.
 */
static void thread_stack(hos_thread *t, uint64_t *lo, uint64_t *hi)
{
    stack_span(t->stack_top, lo, hi);
    if (*hi <= *lo)
        return;
    if (!t->stack_lo)
        t->stack_lo = *hi - *lo > STACK_FIRST ? *hi - STACK_FIRST : *lo;
    if (t->stack_lo > *lo)
        *lo = t->stack_lo;
}

rl_result hos_create_thread(uint32_t *out, uint64_t entry, uint64_t arg, uint64_t stack_top, int32_t prio, int32_t core,
                            uint32_t fpcr)
{
    if (core == -2)
        core = hos.cfg.main_core;
    if (!core_ok(core))
        return KR_INVALID_CPU_CORE;
    if (!prio_ok(prio))
        return KR_INVALID_PRIORITY;
    rl_result rc;
    hos_lock();
    if (hos.live_threads >= hos.cfg.max_threads) {
        hos_unlock();
        return KR_RES_LIMIT_EXCEEDED;
    }
    hos_thread *t = new_thread(prio, core);
    if (!t) {
        hos_unlock();
        return KR_OUT_OF_RESOURCE;
    }
    t->entry = entry;
    t->arg = arg;
    t->stack_top = stack_top;
    t->rt->ctx->fpcr = (t->rt->ctx->fpcr & ~RL_FPCR_GUEST) | (fpcr & RL_FPCR_GUEST);
    hos.live_threads++;
    rc = hos_handle_add(&t->obj, out);
    if (rc != KR_SUCCESS)
        hos.live_threads--;
    else
        (void)hos_write_u32(t->tls + TLS_OWN_HANDLE, *out);
    uint64_t lo = 0, hi = 0;
    if (rc == KR_SUCCESS)
        thread_stack(t, &lo, &hi);
    void (*hook)(uint64_t, uint64_t) = __atomic_load_n(&g_stack_hook, __ATOMIC_ACQUIRE);
    hos_unlock();
    /* before the thread can start (svcStartThread): no store of its stack precedes the hook */
    if (hook && hi > lo)
        hook(lo, hi);
    hos_kobj_unref(&t->obj);
    return rc;
}

#define LEFT_SPANS 64u

/** @brief Memory guest threads moved their stack pointers into that no thread was made with (sp_left), kept for good. */
static struct {
    uint64_t lo[LEFT_SPANS], hi[LEFT_SPANS];
    uint32_t n;
} g_left;

/** @brief Half the window of memory known as a stack around a stack pointer that left every known stack (sp_left). */
#define STACK_WINDOW 0x10000u

/** @brief Adds [lo, hi) to g_left, merged with what it overlaps or touches; when full, with its nearest. Lock held. */
static void left_add(uint64_t *lo, uint64_t *hi)
{
    for (uint32_t i = 0; i < g_left.n;) {
        if (g_left.lo[i] <= *hi && *lo <= g_left.hi[i]) {
            *lo = g_left.lo[i] < *lo ? g_left.lo[i] : *lo;
            *hi = g_left.hi[i] > *hi ? g_left.hi[i] : *hi;
            g_left.n--;
            g_left.lo[i] = g_left.lo[g_left.n];
            g_left.hi[i] = g_left.hi[g_left.n];
            i = 0;
            continue;
        }
        i++;
    }
    if (g_left.n == LEFT_SPANS) {
        /* the nearest span takes the new one and the memory between: a larger stack, never a smaller one */
        uint32_t k = 0;
        uint64_t best = UINT64_MAX;
        for (uint32_t i = 0; i < g_left.n; i++) {
            uint64_t gap = g_left.lo[i] > *hi ? g_left.lo[i] - *hi : *lo - g_left.hi[i];
            if (gap < best)
                best = gap, k = i;
        }
        *lo = g_left.lo[k] < *lo ? g_left.lo[k] : *lo;
        *hi = g_left.hi[k] > *hi ? g_left.hi[k] : *hi;
        g_left.n--;
        g_left.lo[k] = g_left.lo[g_left.n];
        g_left.hi[k] = g_left.hi[g_left.n];
    }
    g_left.lo[g_left.n] = *lo;
    g_left.hi[g_left.n] = *hi;
    g_left.n++;
}

/**
 * @brief rl_sp_left's hook: lifted code set the stack pointer to sp, outside what c's thread had as its stack. Memory
 * around sp becomes a stack for hos_stack_spans and hos_stack_notify's hook, before any store through the new stack
 * pointer, and c's ends are that memory: just below the thread's own stack, that stack grows down past sp, at least
 * doubling; inside a stack already known, that one; elsewhere (a stack the program made itself) STACK_WINDOW either
 * side of sp within its memory block. A later set outside asks again. A stack pointer in unmapped memory keeps asking.
 */
static void sp_left(rl_ctx *c, uint64_t sp)
{
    hos_lock();
    rl_vm_block b = rl_vm_query(&hos.vm, sp ? sp - 1 : 0);
    if (!b.size || !b.perm) {
        hos_unlock();
        return;
    }
    uint64_t end = b.addr + b.size, page = (sp ? sp - 1 : 0) & ~(uint64_t)0xfff;
    hos_thread *self = hos_current();
    uint64_t tl = 0, th = 0;
    if (self && self->stack_top)
        thread_stack(self, &tl, &th);
    void (*hook)(uint64_t, uint64_t) = __atomic_load_n(&g_stack_hook, __ATOMIC_ACQUIRE);
    if (th > tl && sp < tl && tl - page <= th - tl && rl_vm_query(&hos.vm, th - 1).addr == b.addr) {
        uint64_t grow = th - tl, lo = page > b.addr + grow ? page - grow : b.addr;
        self->stack_lo = lo;
        hos_unlock();
        if (hook)
            hook(lo, tl);
        c->stack_lo = lo;
        c->stack_hi = th;
        return;
    }
    uint64_t lo = 0, hi = 0;
    for (hos_thread *t = hos.threads; t && hi <= lo; t = t->next_all) {
        uint64_t sl, sh;
        thread_stack(t, &sl, &sh);
        if (sh > sl && sp >= sl && sp <= sh)
            lo = sl, hi = sh;
    }
    for (uint32_t i = 0; i < g_left.n && hi <= lo; i++)
        if (sp >= g_left.lo[i] && sp <= g_left.hi[i])
            lo = g_left.lo[i], hi = g_left.hi[i];
    if (hi <= lo && hos.lay.stack_end > hos.lay.stack_start && sp >= hos.lay.stack_start && sp <= hos.lay.stack_end)
        lo = hos.lay.stack_start, hi = hos.lay.stack_end;
    if (hi > lo) {
        hos_unlock();
        c->stack_lo = lo;
        c->stack_hi = hi;
        return;
    }
    lo = page > b.addr + STACK_WINDOW ? page - STACK_WINDOW : b.addr;
    hi = page + STACK_WINDOW + 0x1000 < end ? page + STACK_WINDOW + 0x1000 : end;
    left_add(&lo, &hi);
    hos_unlock();
    if (hook)
        hook(lo, hi);
    c->stack_lo = lo;
    c->stack_hi = hi;
}

void hos_stack_watch_sp(void)
{
    g_left.n = 0;
    rl_arm64_sp_notify(sp_left);
}

/** @brief Gives c the ends of the stack its thread was made with (top), so only a stack pointer outside them asks. */
static void stack_known(rl_ctx *c, uint64_t top)
{
    uint64_t lo, hi;
    hos_lock();
    stack_span(top, &lo, &hi);
    hos_unlock();
    c->stack_lo = lo;
    c->stack_hi = hi;
}

uint32_t hos_stack_spans(uint64_t (*out)[2], uint32_t max)
{
    uint32_t n = 0;
    hos_lock();
    for (uint32_t i = 0; i < g_left.n; i++) {
        if (n < max)
            out[n][0] = g_left.lo[i], out[n][1] = g_left.hi[i];
        n++;
    }
    if (hos.lay.stack_end > hos.lay.stack_start) {
        if (n < max)
            out[n][0] = hos.lay.stack_start, out[n][1] = hos.lay.stack_end;
        n++;
    }
    for (hos_thread *t = hos.threads; t; t = t->next_all) {
        uint64_t lo, hi;
        thread_stack(t, &lo, &hi);
        if (hi <= lo)
            continue;
        if (n < max)
            out[n][0] = lo, out[n][1] = hi;
        n++;
    }
    hos_unlock();
    return n;
}

void hos_stack_notify(void (*fn)(uint64_t lo, uint64_t hi)) { __atomic_store_n(&g_stack_hook, fn, __ATOMIC_RELEASE); }

static int finish_guest(rl_ctx *c, int rc)
{
    if (rc != RL_PENDING)
        return rc;
    switch (c->pend.kind) {
    case RL_PEND_EXIT_PROCESS:
        rl_process_exit(c->pend.code);
        break;
    case RL_PEND_UNWIND:
        rl_process_exit(rl_stop_code(c, "thread", "guest unwind to pc 0x%llx sp 0x%llx left the thread entry: no host frame "
                                     "holds the pad and the build has no pad entry there (emit.cold off)",
                                     (unsigned long long)c->pend.pc, (unsigned long long)c->pend.sp));
        break;
    default:
        break;
    }
    return rc;
}

/**
 * @brief Runs a thread entry the way the CPU would: every ret goes to its
 * target (libnx's crt0 tail-branches to main with x30 = exit, so main
 * returns into exit), and a return to 0, the x30 the thread starts with,
 * ends the thread (rl_call_guest).
 */
static int run_entry(rl_ctx *c, uint64_t entry) { return rl_call_guest(c, rl_mem_base(), entry); }

static void thread_body(struct rl_thread *rt)
{
    hos_thread *t = rt->guest;
    rl_ctx *c = rt->ctx;
    c->x[0] = t->arg;
    c->sp = t->stack_top;
    uint64_t klo, khi;
    hos_lock();
    thread_stack(t, &klo, &khi);
    hos_unlock();
    c->stack_lo = klo;
    c->stack_hi = khi;
    c->x[30] = 0;
    c->tpidrro_el0 = t->tls;
    hos_lock();
    t->host = pthread_self();
    t->host_set = true;
    hos_sched_run(t);
    hos_unlock();
    finish_guest(c, run_entry(c, t->entry));
    hos_thread_exited(t);
    rl_thread_bind(NULL);
    hos_kobj_unref(&t->obj);
}

rl_result hos_start_thread(uint32_t h)
{
    rl_result rc = KR_SUCCESS;
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (!t) {
        rc = KR_INVALID_HANDLE;
    } else if (t->state != HT_CREATED) {
        rc = KR_INVALID_STATE;
    } else {
        t->state = HT_RUNNING;
        hos_kobj_ref(&t->obj);
        if (rl_thread_spawn(t->rt, thread_body) != 0) {
            t->state = HT_CREATED;
            hos_kobj_unref(&t->obj);
            rc = KR_OUT_OF_RESOURCE;
        } else {
            rl_thread_detach(t->rt);
            hos_sched_ready(t);
        }
    }
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return rc;
}

void hos_thread_exited(hos_thread *t)
{
    hos_lock();
    hos_sched_unready(t);
    if (t->state != HT_EXITED) {
        t->state = HT_EXITED;
        hos.live_threads--;
        hos_sync_signal(&t->obj);
    }
    hos_unlock();
}

void hos_sleep_thread(int64_t ns)
{
    hos_thread *t = hos_current();
    if (ns <= 0) {
        hos_sched_yield(ns);
        return;
    }
    if (!t || hos.sched.free) {
        rl_sleep_ns((uint64_t)ns);
        return;
    }
    hos_lock();
    t->woken = false;
    t->wait_kind = HW_SLEEP;
    hos_block(t, ns);
    t->wait_kind = HW_NONE;
    t->woken = false;
    hos_unlock();
}

rl_result hos_get_thread_priority(uint32_t h, int32_t *out)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (t)
        *out = t->base_prio;
    hos_unlock();
    if (!t)
        return KR_INVALID_HANDLE;
    hos_kobj_unref(&t->obj);
    return KR_SUCCESS;
}

rl_result hos_set_thread_priority(uint32_t h, int32_t prio)
{
    if (!prio_ok(prio))
        return KR_INVALID_PRIORITY;
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (t) {
        t->base_prio = prio;
        hos_update_inheritance(t);
    }
    hos_unlock();
    if (!t)
        return KR_INVALID_HANDLE;
    hos_kobj_unref(&t->obj);
    return KR_SUCCESS;
}

rl_result hos_get_thread_core_mask(uint32_t h, int32_t *core, uint64_t *mask)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (t) {
        *core = t->core;
        *mask = t->affinity;
    }
    hos_unlock();
    if (!t)
        return KR_INVALID_HANDLE;
    hos_kobj_unref(&t->obj);
    return KR_SUCCESS;
}

rl_result hos_set_thread_core_mask(uint32_t h, int32_t core, uint64_t mask)
{
    if (core == -2) {
        core = hos.cfg.main_core;
        mask = 1ull << core;
    } else {
        if ((mask | hos.cfg.core_mask) != hos.cfg.core_mask)
            return KR_INVALID_CPU_CORE;
        if (mask == 0)
            return KR_INVALID_COMBINATION;
        if (core < 0 || core >= hos_cores()) {
            if (core != -1 && core != -3)
                return KR_INVALID_CPU_CORE;
        } else if (!((mask >> core) & 1)) {
            return KR_INVALID_COMBINATION;
        }
    }
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    rl_result rc = t ? hos_sched_set_affinity(t, core, mask) : KR_INVALID_HANDLE;
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return rc;
}

rl_result hos_get_thread_id(uint32_t h, uint64_t *out)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (t)
        *out = t->id;
    hos_unlock();
    if (!t)
        return KR_INVALID_HANDLE;
    hos_kobj_unref(&t->obj);
    return KR_SUCCESS;
}

rl_ctx *rl_hos_attach_thread(int32_t prio, int32_t core)
{
    hos_lock();
    hos_thread *t = new_thread(prio, core);
    if (t) {
        t->state = HT_RUNNING;
        t->attached = true;
        hos.live_threads++;
    }
    hos_unlock();
    if (!t)
        return NULL;
    rl_thread_bind(t->rt);
    hos_lock();
    t->host = pthread_self();
    t->host_set = true;
    hos_sched_ready(t);
    hos_sched_run(t);
    hos_unlock();
    return t->rt->ctx;
}

void rl_hos_detach_thread(void)
{
    hos_thread *t = hos_current();
    if (!t)
        return;
    hos_thread_exited(t);
    rl_thread_bind(NULL);
    hos_kobj_unref(&t->obj);
}

#if defined(RL_DEBUG_STUB)
/** @brief The guest's threads for the GDB server: every live thread with its id, context and core. */
static uint32_t gdb_threads(rl_gdb_thread *out, uint32_t max)
{
    uint32_t n = 0;
    hos_lock();
    for (hos_thread *t = hos.threads; t; t = t->next_all) {
        if (!t->rt || !t->rt->ctx)
            continue;
        if (n < max)
            out[n] = (rl_gdb_thread){ .id = t->id,
                                      .ctx = t->rt->ctx,
                                      .core = t->cur_core,
                                      .running = t->cur_core >= 0 || hos.sched.free };
        n++;
    }
    hos_unlock();
    return n;
}

static const rl_gdb_guest g_gdb_guest = { .threads = gdb_threads, .vm = &hos.vm };

const rl_gdb_guest *hos_gdb_guest(void) { return &g_gdb_guest; }
#endif

int rl_hos_run_main(uint64_t entry, uint64_t stack_top)
{
#if defined(RL_DEBUG_STUB)
    rl_gdb_start(rl_arm64_gdb(), &g_gdb_guest);
#endif
    hos_snapshot_register();
    hos_hang_install();
    hos_thread *t = hos_current();
    uint32_t h = 0;
    if (!t)
        return RL_PENDING;
    hos_lock();
    hos_handle_add(&t->obj, &h);
    (void)hos_write_u32(t->tls + TLS_OWN_HANDLE, h);
    hos_unlock();
    rl_ctx *c = t->rt->ctx;
    c->x[0] = 0;
    c->x[1] = h;
    c->sp = stack_top;
    stack_known(c, stack_top);
    c->x[30] = 0;
    return finish_guest(c, run_entry(c, entry));
}
