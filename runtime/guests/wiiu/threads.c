/**
 * @file threads.c
 * @brief coreinit's threads on the Espresso's three cores: creation with an
 * affinity, the per-core run token, suspend and resume, join and exit,
 * sleep and yield, mutexes, spin locks, message queues, thread-specific
 * values, and the atomics the lock code uses.
 *
 * Every guest thread is a host thread. Each core runs one guest thread at a
 * time: a thread holds its core's token while it executes lifted code and
 * gives it up at every call that can block or change who should run (join,
 * sleep, yield, a contended lock, an empty queue, resume, priority change).
 * The next thread on a core is the READY one with the lowest priority
 * number, first come first served among equals, as the Cafe OS scheduler
 * picks. A thread that becomes READY with a better priority than the
 * running one on its core takes the core when the running thread next calls
 * into coreinit (the lifted code has no timer interrupt to cut it short).
 * Different cores run in parallel on different host threads.
 *
 * The guest-visible OSThread, OSMutex and OSMessageQueue fields that wut's
 * headers name are kept in guest memory (the values programs read); the
 * scheduler's own state is on the host.
 */
#include "wiiu.h"
#include <relift/finish.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* OSThread offsets (wut/coreinit/thread.h). */
#define T_TAG 0x320
#define T_STATE 0x324
#define T_ATTR 0x325
#define T_ID 0x326
#define T_SUSPEND 0x328
#define T_PRIO 0x32c
#define T_BASEPRIO 0x330
#define T_EXIT 0x334
#define T_STACKSTART 0x394
#define T_STACKEND 0x398
#define T_ENTRY 0x39c
#define T_SPECIFIC 0x57c
#define T_TYPE 0x5bc
#define T_NAME 0x5c0
#define T_USERSP 0x5c8
#define T_SIZE 0x6a0
#define OS_THREAD_TAG 0x74487244u
#define OS_THREAD_DETACHED 0x8u

/* OSMutex, OSMessageQueue, OSSpinLock offsets. */
#define M_TAG 0x00
#define M_NAME 0x04
#define M_OWNER 0x1c
#define M_COUNT 0x20
#define OS_MUTEX_TAG 0x6D557458u
#define Q_TAG 0x00
#define Q_NAME 0x04
#define Q_MSGS 0x2c
#define Q_SIZE 0x30
#define Q_FIRST 0x34
#define Q_USED 0x38
#define OS_QUEUE_TAG 0x6D536751u
#define OS_MESSAGE_BLOCKING 1u
#define OS_MESSAGE_HIGH 2u

/* OSThread states as the console shows them (OS_THREAD_STATE_*). */
#define S_NONE 0
#define S_READY 1
#define S_RUNNING 2
#define S_WAITING 4
#define S_MORIBUND 8

#define CORES 3
#define MAX_THREADS 128
#define MAIN_CORE 1
#define MAIN_PRIO 16

enum { ST_FREE, ST_INIT, ST_READY, ST_RUN, ST_WAIT, ST_DONE };

typedef struct wthr {
    int st;
    uint32_t addr;
    struct rl_thread *rt;
    int prio;
    uint32_t affinity;
    int core;
    int suspend;
    int need_suspend;
    int detached;
    int started;
    int exit_value;
    uint64_t seq;
} wthr;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv;
static int g_cv_ready;
static wthr g_thr[MAX_THREADS];
static wthr *g_core[CORES];
static uint64_t g_seq;
static uint64_t g_ax_wake_generation;
static uint16_t g_next_id = 1;
static uint8_t *g_mem;
static uint32_t g_sysinfo;
static _Thread_local wthr *t_cur;

static uint32_t ld(uint32_t a) { return rl_wiiu_ld32(g_mem, a); }
static void st(uint32_t a, uint32_t v) { rl_wiiu_st32(g_mem, a, v); }
static void st8(uint32_t a, uint8_t v) { g_mem[a] = v; }
static void st16(uint32_t a, uint16_t v)
{
    g_mem[a] = (uint8_t)(v >> 8);
    g_mem[a + 1] = (uint8_t)v;
}

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static void ret(rl_ctx *c, uint32_t v) { c->r[3] = v; }

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void cv_init(void)
{
    if (g_cv_ready)
        return;
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#if !defined(__APPLE__)
    /* macOS has no condition-variable clock: its timed waits are relative (block() below). */
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&g_cv, &a);
    g_cv_ready = 1;
}

static wthr *rec_of(uint32_t addr)
{
    for (int i = 0; i < MAX_THREADS; i++)
        if (g_thr[i].st != ST_FREE && g_thr[i].addr == addr)
            return &g_thr[i];
    return NULL;
}

static int better(const wthr *a, const wthr *b)
{
    return a->prio < b->prio || (a->prio == b->prio && a->seq < b->seq);
}

/** @brief True when t is the best READY thread for core c (every thread that may run there counts). */
static int best_for(const wthr *t, int c)
{
    for (int i = 0; i < MAX_THREADS; i++) {
        const wthr *u = &g_thr[i];
        if (u != t && u->st == ST_READY && (u->affinity >> c & 1u) && better(u, t))
            return 0;
    }
    return 1;
}

/** @brief Waits for a core (G held): READY until a permitted core is free and t is first for it. */
static void core_wait(wthr *t)
{
    t->st = ST_READY;
    t->seq = ++g_seq;
    for (;;) {
        for (int k = 0; k < CORES; k++) {
            int c = (t->core + k) % CORES;
            if ((t->affinity >> c & 1u) && !g_core[c] && best_for(t, c)) {
                g_core[c] = t;
                t->core = c;
                t->st = ST_RUN;
                return;
            }
        }
        pthread_cond_wait(&g_cv, &g_lock);
    }
}

static void core_release(wthr *t)
{
    if (g_core[t->core] == t)
        g_core[t->core] = NULL;
    pthread_cond_broadcast(&g_cv);
}

/** @brief True when some READY thread would take t's core from it (strictly better, or equal when yielding). */
static int should_yield(const wthr *t, int equal)
{
    for (int i = 0; i < MAX_THREADS; i++) {
        const wthr *u = &g_thr[i];
        if (u->st != ST_READY || !(u->affinity >> t->core & 1u))
            continue;
        if (u->prio < t->prio || (equal && u->prio == t->prio))
            return 1;
    }
    return 0;
}

/** @brief Gives the core to a better READY thread and waits to get one back (G held). */
static void resched(wthr *t, int equal)
{
    if (t->need_suspend) {
        t->need_suspend = 0;
        t->suspend++;
    }
    while (t->suspend > 0) {
        core_release(t);
        t->st = ST_WAIT;
        pthread_cond_wait(&g_cv, &g_lock);
        if (t->suspend <= 0)
            core_wait(t);
    }
    if (should_yield(t, equal)) {
        core_release(t);
        core_wait(t);
    }
}

/** @brief Blocks t until `until` (a deadline in ns, 0 for none) or a broadcast (G held, t running); returns with t running. */
static void block(wthr *t, uint64_t until)
{
    core_release(t);
    t->st = ST_WAIT;
    if (until) {
#if defined(__APPLE__)
        uint64_t now = now_ns();
        uint64_t rel = until > now ? until - now : 0;
        struct timespec ts = {(time_t)(rel / 1000000000ull), (long)(rel % 1000000000ull)};
        pthread_cond_timedwait_relative_np(&g_cv, &g_lock, &ts);
#else
        struct timespec ts = {(time_t)(until / 1000000000ull), (long)(until % 1000000000ull)};
        pthread_cond_timedwait(&g_cv, &g_lock, &ts);
#endif
    } else {
        pthread_cond_wait(&g_cv, &g_lock);
    }
    core_wait(t);
}

static wthr *cur(void) { return t_cur; }

/* ---- OSThread ---- */

static void sync_fields(const wthr *t)
{
    st8(t->addr + T_STATE, t->st == ST_RUN ? S_RUNNING : t->st == ST_READY ? S_READY : t->st == ST_WAIT || t->st == ST_INIT ? S_WAITING : t->st == ST_DONE ? S_MORIBUND : S_NONE);
    st(t->addr + T_SUSPEND, (uint32_t)t->suspend);
    st(t->addr + T_PRIO, (uint32_t)t->prio);
}

static void thread_end(wthr *t)
{
    pthread_mutex_lock(&g_lock);
    t->st = ST_DONE;
    core_release(t);
    sync_fields(t);
    st(t->addr + T_EXIT, (uint32_t)t->exit_value);
    if (t->detached)
        t->st = ST_FREE;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
}

static void thread_body(struct rl_thread *rt)
{
    wthr *t = rt->guest;
    t_cur = t;
    pthread_mutex_lock(&g_lock);
    core_wait(t);
    sync_fields(t);
    pthread_mutex_unlock(&g_lock);
    rl_ctx *c = rt->ctx;
    int rc = rl_call_guest(c, g_mem, ld(t->addr + T_ENTRY));
    if (rc == RL_OK)
        t->exit_value = (int)c->r[3];
    else if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_EXIT_PROCESS)
        rl_process_exit(rl_common(c)->pend.code);
    thread_end(t);
}

static uint64_t os_current_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, cur() ? cur()->addr : 0);
    return c->lr;
}

static uint64_t os_core_id(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, cur() ? (uint32_t)cur()->core : 0);
    return c->lr;
}

static uint64_t os_core_count(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, CORES);
    return c->lr;
}

static uint64_t os_main_core(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, MAIN_CORE);
    return c->lr;
}

/** @brief OSCreateThread(thread, entry, argc, argv, stack, stackSize, priority, attributes): the thread starts suspended. */
static uint64_t os_create_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t addr = arg(c, 0), entry = arg(c, 1), argc = arg(c, 2), argv = arg(c, 3), stack = arg(c, 4), size = arg(c, 5);
    int prio = (int)arg(c, 6);
    uint32_t attr = arg(c, 7);
    if (!addr || prio < 0 || prio > 31) {
        ret(c, 0);
        return c->lr;
    }
    pthread_mutex_lock(&g_lock);
    wthr *t = NULL;
    for (int i = 0; i < MAX_THREADS && !t; i++)
        if (g_thr[i].st == ST_FREE)
            t = &g_thr[i];
    struct rl_thread *rt = t ? rl_thread_alloc() : NULL;
    if (!rt) {
        pthread_mutex_unlock(&g_lock);
        ret(c, 0);
        return c->lr;
    }
    memset(g_mem + addr, 0, T_SIZE);
    *t = (wthr){.st = ST_INIT, .addr = addr, .rt = rt, .prio = prio, .affinity = attr & 7u ? attr & 7u : 7u, .core = -1, .suspend = 1, .detached = !!(attr & OS_THREAD_DETACHED)};
    t->core = __builtin_ctz(t->affinity);
    rt->guest = t;
    st(addr + T_TAG, OS_THREAD_TAG);
    st8(addr + T_ATTR, (uint8_t)attr);
    st16(addr + T_ID, g_next_id++);
    st(addr + T_BASEPRIO, (uint32_t)prio);
    st(addr + T_STACKSTART, stack);
    st(addr + T_STACKEND, stack - size);
    st(addr + T_ENTRY, entry);
    st(addr + T_TYPE, 2);
    st(addr + T_USERSP, stack);
    sync_fields(t);
    rl_ctx *n = rt->ctx;
    n->r[1] = stack - 0x10u;
    n->r[2] = c->r[2];
    n->r[13] = c->r[13];
    n->r[3] = argc;
    n->r[4] = argv;
    n->lr = 0;
    pthread_mutex_unlock(&g_lock);
    ret(c, 1);
    return c->lr;
}

static uint64_t os_resume_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *self = cur();
    pthread_mutex_lock(&g_lock);
    wthr *t = rec_of(arg(c, 0));
    uint32_t prev = 0;
    if (t) {
        prev = (uint32_t)t->suspend;
        if (t->suspend > 0 && --t->suspend == 0) {
            if (t->st == ST_INIT && !t->started) {
                t->started = 1;
                t->st = ST_READY;
                t->seq = ++g_seq;
                if (rl_thread_spawn(t->rt, thread_body) != 0)
                    rl_stop("wiiu", "cannot spawn host thread on resume");
                rl_thread_detach(t->rt);
            }
            pthread_cond_broadcast(&g_cv);
        }
        sync_fields(t);
        if (self)
            resched(self, 0);
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, prev);
    return c->lr;
}

static uint64_t os_suspend_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *self = cur();
    pthread_mutex_lock(&g_lock);
    wthr *t = rec_of(arg(c, 0));
    uint32_t prev = 0;
    if (t) {
        prev = (uint32_t)t->suspend;
        if (t == self) {
            t->suspend++;
            sync_fields(t);
            resched(t, 0);
        } else if (t->st == ST_RUN) {
            t->need_suspend = 1;
        } else {
            t->suspend++;
        }
        sync_fields(t);
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, prev);
    return c->lr;
}

static uint64_t os_is_suspended(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, ld(arg(c, 0) + T_SUSPEND) > 0);
    return c->lr;
}

static uint64_t os_join_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *self = cur();
    uint32_t res = arg(c, 1);
    pthread_mutex_lock(&g_lock);
    wthr *t = rec_of(arg(c, 0));
    uint32_t ok = 0;
    if (t && !t->detached) {
        while (t->st != ST_DONE)
            block(self, 0);
        if (res)
            st(res, (uint32_t)t->exit_value);
        t->st = ST_FREE;
        ok = 1;
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, ok);
    return c->lr;
}

static uint64_t os_detach_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    wthr *t = rec_of(arg(c, 0));
    if (t) {
        t->detached = 1;
        st8(t->addr + T_ATTR, (uint8_t)(g_mem[t->addr + T_ATTR] | OS_THREAD_DETACHED));
        if (t->st == ST_DONE)
            t->st = ST_FREE;
    }
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t os_exit_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *t = cur();
    t->exit_value = (int)arg(c, 0);
    return (uint64_t)rl_pend_exit_thread(c);
}

static uint64_t os_yield_thread(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&g_lock);
    resched(cur(), 1);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t os_sleep_ticks(rl_ctx *c, uint8_t *mem)
{
    int64_t ticks = (int64_t)((uint64_t)arg(c, 0) << 32 | arg(c, 1));
    if (ticks <= 0)
        return c->lr;
    unsigned __int128 deadline = now_ns() + (unsigned __int128)ticks * 1000000000u / RL_WIIU_TICK_HZ;
    uint64_t until = deadline > UINT64_MAX ? UINT64_MAX : (uint64_t)deadline;
    wthr *t = cur();
    for (;;) {
        if (rl_wiiu_ax_pump(c, mem) != RL_OK)
            return RL_PENDING;
        uint64_t now = now_ns();
        if (now >= until)
            break;
        uint64_t audio = rl_wiiu_ax_wait_ns();
        if (!audio)
            continue;
        pthread_mutex_lock(&g_lock);
        block(t, audio < until - now ? now + audio : until);
        pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_lock(&g_lock);
    resched(t, 0);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t os_get_priority(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, ld(arg(c, 0) + T_PRIO));
    return c->lr;
}

static uint64_t os_set_priority(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int p = (int)arg(c, 1);
    uint32_t ok = 0;
    pthread_mutex_lock(&g_lock);
    wthr *t = rec_of(arg(c, 0));
    if (t && p >= 0 && p <= 31) {
        t->prio = p;
        st(t->addr + T_BASEPRIO, (uint32_t)p);
        sync_fields(t);
        pthread_cond_broadcast(&g_cv);
        if (cur())
            resched(cur(), 0);
        ok = 1;
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, ok);
    return c->lr;
}

static uint64_t os_get_affinity(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *t = rec_of(arg(c, 0));
    ret(c, t ? t->affinity : 0);
    return c->lr;
}

static uint64_t os_set_name(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    st(arg(c, 0) + T_NAME, arg(c, 1));
    return c->lr;
}

static uint64_t os_get_name(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, ld(arg(c, 0) + T_NAME));
    return c->lr;
}

/** @brief OSGetThreadSpecific/OSSetThreadSpecific: sixteen words in the OSThread, zero at creation. */
static uint64_t os_get_specific(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t id = arg(c, 0);
    ret(c, id < 16 && cur() ? ld(cur()->addr + T_SPECIFIC + 4 * id) : 0);
    return c->lr;
}

static uint64_t os_set_specific(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t id = arg(c, 0);
    if (id < 16 && cur())
        st(cur()->addr + T_SPECIFIC + 4 * id, arg(c, 1));
    return c->lr;
}

/* ---- mutexes ---- */

static uint64_t os_init_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t m = arg(c, 0);
    memset(g_mem + m, 0, 0x2c);
    st(m + M_TAG, OS_MUTEX_TAG);
    return c->lr;
}

static uint64_t os_init_mutex_ex(rl_ctx *c, uint8_t *mem)
{
    os_init_mutex(c, mem);
    st(arg(c, 0) + M_NAME, arg(c, 1));
    return c->lr;
}

static int mutex_lock(uint32_t m, int try_only)
{
    wthr *t = cur();
    pthread_mutex_lock(&g_lock);
    for (;;) {
        uint32_t owner = ld(m + M_OWNER);
        if (!owner || owner == t->addr) {
            st(m + M_OWNER, t->addr);
            st(m + M_COUNT, ld(m + M_COUNT) + 1);
            break;
        }
        if (try_only) {
            pthread_mutex_unlock(&g_lock);
            return 0;
        }
        block(t, 0);
    }
    pthread_mutex_unlock(&g_lock);
    return 1;
}

static uint64_t os_lock_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    mutex_lock(arg(c, 0), 0);
    return c->lr;
}

static uint64_t os_try_lock_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, (uint32_t)mutex_lock(arg(c, 0), 1));
    return c->lr;
}

static uint64_t os_unlock_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t m = arg(c, 0);
    wthr *t = cur();
    pthread_mutex_lock(&g_lock);
    if (ld(m + M_OWNER) == t->addr && ld(m + M_COUNT) > 0) {
        uint32_t n = ld(m + M_COUNT) - 1;
        st(m + M_COUNT, n);
        if (!n) {
            st(m + M_OWNER, 0);
            pthread_cond_broadcast(&g_cv);
        }
    }
    resched(t, 0);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/** @brief The fast mutex is the same lock, held in a table (its guest layout is opaque to programs). */
typedef struct fmx {
    uint32_t at, owner, count;
} fmx;
static fmx g_fmx[256];

static fmx *fmx_of(uint32_t at)
{
    fmx *free_slot = NULL;
    for (size_t i = 0; i < sizeof g_fmx / sizeof *g_fmx; i++) {
        if (g_fmx[i].at == at)
            return &g_fmx[i];
        if (!g_fmx[i].at && !free_slot)
            free_slot = &g_fmx[i];
    }
    if (free_slot)
        free_slot->at = at;
    return free_slot;
}

static uint64_t os_fmx_init(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_lock);
    fmx *f = fmx_of(arg(c, 0));
    if (f)
        f->owner = f->count = 0;
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t os_fmx_lock(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *t = cur();
    pthread_mutex_lock(&g_lock);
    fmx *f = fmx_of(arg(c, 0));
    while (f && f->owner && f->owner != t->addr)
        block(t, 0);
    if (f) {
        f->owner = t->addr;
        f->count++;
    }
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

static uint64_t os_fmx_unlock(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wthr *t = cur();
    pthread_mutex_lock(&g_lock);
    fmx *f = fmx_of(arg(c, 0));
    if (f && f->owner == t->addr && --f->count == 0) {
        f->owner = 0;
        pthread_cond_broadcast(&g_cv);
    }
    resched(t, 0);
    pthread_mutex_unlock(&g_lock);
    return c->lr;
}

/* ---- spin locks and atomics: real, the cores run in parallel ---- */

static uint32_t *word(uint32_t a) { return (uint32_t *)(void *)(g_mem + a); }

static uint64_t os_init_spin(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    memset(g_mem + arg(c, 0), 0, 0x10);
    return c->lr;
}

/** @brief OSUninterruptibleSpinLock_Acquire: owner is the thread's OSThread address (big-endian), recursion counts. */
static uint64_t os_spin_acquire(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t l = arg(c, 0), me = __builtin_bswap32(cur()->addr);
    if (__atomic_load_n(word(l), __ATOMIC_ACQUIRE) == me) {
        st(l + 8, ld(l + 8) + 1);
    } else {
        uint32_t zero = 0;
        while (!__atomic_compare_exchange_n(word(l), &zero, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            zero = 0;
            rl_host_yield();
        }
    }
    ret(c, 1);
    return c->lr;
}

static uint64_t os_spin_try_acquire(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t l = arg(c, 0), me = __builtin_bswap32(cur()->addr), zero = 0;
    uint32_t ok = 1;
    if (__atomic_load_n(word(l), __ATOMIC_ACQUIRE) == me)
        st(l + 8, ld(l + 8) + 1);
    else
        ok = __atomic_compare_exchange_n(word(l), &zero, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    ret(c, ok);
    return c->lr;
}

static uint64_t os_spin_release(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t l = arg(c, 0);
    if (ld(l + 8))
        st(l + 8, ld(l + 8) - 1);
    else
        __atomic_store_n(word(l), 0, __ATOMIC_RELEASE);
    ret(c, 1);
    return c->lr;
}

/** @brief OSCompareAndSwapAtomicEx(addr, compare, swap): returns the old value. */
static uint64_t os_cas(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t *p = word(arg(c, 0));
    uint32_t cmp = __builtin_bswap32(arg(c, 1));
    __atomic_compare_exchange_n(p, &cmp, __builtin_bswap32(arg(c, 2)), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    ret(c, __builtin_bswap32(cmp));
    return c->lr;
}

/* ---- message queues ---- */

void rl_wiiu_ax_deadline_changed(void)
{
    pthread_mutex_lock(&g_lock);
    ++g_ax_wake_generation;
    if (g_cv_ready)
        pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
}

static bool queue_waiting(uint32_t q, bool sending)
{
    uint32_t used = ld(q + Q_USED);
    return sending ? used >= ld(q + Q_SIZE) : used == 0;
}


static int wait_for_message(rl_ctx *c, uint8_t *mem, wthr *t, uint32_t q, bool sending)
{
    pthread_mutex_unlock(&g_lock);
    int result = rl_wiiu_ax_pump(c, mem);
    pthread_mutex_lock(&g_lock);
    if (result != RL_OK || !queue_waiting(q, sending))
        return result;

    uint64_t observed = g_ax_wake_generation;
    pthread_mutex_unlock(&g_lock);
    uint64_t now = now_ns(), delay = rl_wiiu_ax_wait_ns();
    pthread_mutex_lock(&g_lock);

    if (delay && observed == g_ax_wake_generation && queue_waiting(q, sending)) {
        uint64_t until = delay == UINT64_MAX ? 0 : delay > UINT64_MAX - now ? UINT64_MAX : now + delay;
        block(t, until);
    }
    return RL_OK;
}

static uint64_t os_init_queue(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t q = arg(c, 0);
    memset(g_mem + q, 0, 0x3c);
    st(q + Q_TAG, OS_QUEUE_TAG);
    st(q + Q_MSGS, arg(c, 1));
    st(q + Q_SIZE, arg(c, 2));
    return c->lr;
}

static uint64_t os_init_queue_ex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t q = arg(c, 0);
    memset(g_mem + q, 0, 0x3c);
    st(q + Q_TAG, OS_QUEUE_TAG);
    st(q + Q_NAME, arg(c, 3));
    st(q + Q_MSGS, arg(c, 1));
    st(q + Q_SIZE, arg(c, 2));
    return c->lr;
}

static uint64_t os_send_message(rl_ctx *c, uint8_t *mem)
{
    uint32_t q = arg(c, 0), m = arg(c, 1), flags = arg(c, 2);
    wthr *t = cur();
    uint32_t ok = 1;
    pthread_mutex_lock(&g_lock);
    while (queue_waiting(q, true)) {
        if (!(flags & OS_MESSAGE_BLOCKING)) {
            ok = 0;
            break;
        }
        if (wait_for_message(c, mem, t, q, true) != RL_OK) {
            pthread_mutex_unlock(&g_lock);
            return RL_PENDING;
        }
    }
    if (ok) {
        uint32_t size = ld(q + Q_SIZE), first = ld(q + Q_FIRST), used = ld(q + Q_USED);
        uint32_t slot = flags & OS_MESSAGE_HIGH ? (first + size - 1) % size : (first + used) % size;
        if (flags & OS_MESSAGE_HIGH)
            st(q + Q_FIRST, slot);
        memcpy(g_mem + ld(q + Q_MSGS) + 16 * slot, g_mem + m, 16);
        st(q + Q_USED, used + 1);
        pthread_cond_broadcast(&g_cv);
        resched(t, 0);
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, ok);
    return c->lr;
}

static uint64_t message_take(rl_ctx *c, uint8_t *mem, int remove)
{
    uint32_t q = arg(c, 0), m = arg(c, 1), flags = arg(c, 2);
    wthr *t = cur();
    uint32_t ok = 1;
    pthread_mutex_lock(&g_lock);
    while (queue_waiting(q, false)) {
        if (!(flags & OS_MESSAGE_BLOCKING)) {
            ok = 0;
            break;
        }
        if (wait_for_message(c, mem, t, q, false) != RL_OK) {
            pthread_mutex_unlock(&g_lock);
            return RL_PENDING;
        }
    }
    if (ok) {
        uint32_t size = ld(q + Q_SIZE), first = ld(q + Q_FIRST);
        memcpy(g_mem + m, g_mem + ld(q + Q_MSGS) + 16 * first, 16);
        if (remove) {
            st(q + Q_FIRST, (first + 1) % size);
            st(q + Q_USED, ld(q + Q_USED) - 1);
            pthread_cond_broadcast(&g_cv);
            resched(t, 0);
        }
    }
    pthread_mutex_unlock(&g_lock);
    ret(c, ok);
    return c->lr;
}

static uint64_t os_receive_message(rl_ctx *c, uint8_t *mem)
{
    return message_take(c, mem, 1);
}

static uint64_t os_peek_message(rl_ctx *c, uint8_t *mem)
{
    /* OSPeekMessage(queue, message): never blocks. */
    c->r[5] = 0;
    return message_take(c, mem, 0);
}

/* ---- time ---- */

static uint64_t os_get_system_info(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, g_sysinfo);
    return c->lr;
}

/* ---- the table ---- */

static const struct {
    const char *name;
    rl_fn fn;
} g_fns[] = {
    {"OSGetCurrentThread", os_current_thread},
    {"OSGetCoreId", os_core_id},
    {"OSGetCoreCount", os_core_count},
    {"OSGetMainCoreId", os_main_core},
    {"OSCreateThread", os_create_thread},
    {"OSResumeThread", os_resume_thread},
    {"OSSuspendThread", os_suspend_thread},
    {"OSIsThreadSuspended", os_is_suspended},
    {"OSJoinThread", os_join_thread},
    {"OSDetachThread", os_detach_thread},
    {"OSExitThread", os_exit_thread},
    {"OSYieldThread", os_yield_thread},
    {"OSSleepTicks", os_sleep_ticks},
    {"OSGetThreadPriority", os_get_priority},
    {"OSSetThreadPriority", os_set_priority},
    {"OSGetThreadAffinity", os_get_affinity},
    {"OSSetThreadName", os_set_name},
    {"OSGetThreadName", os_get_name},
    {"OSGetThreadSpecific", os_get_specific},
    {"OSSetThreadSpecific", os_set_specific},
    {"OSInitMutex", os_init_mutex},
    {"OSInitMutexEx", os_init_mutex_ex},
    {"OSLockMutex", os_lock_mutex},
    {"OSTryLockMutex", os_try_lock_mutex},
    {"OSUnlockMutex", os_unlock_mutex},
    {"OSFastMutex_Init", os_fmx_init},
    {"OSFastMutex_Lock", os_fmx_lock},
    {"OSFastMutex_Unlock", os_fmx_unlock},
    {"OSInitSpinLock", os_init_spin},
    {"OSUninterruptibleSpinLock_Acquire", os_spin_acquire},
    {"OSUninterruptibleSpinLock_TryAcquire", os_spin_try_acquire},
    {"OSUninterruptibleSpinLock_Release", os_spin_release},
    {"OSCompareAndSwapAtomicEx", os_cas},
    {"OSInitMessageQueue", os_init_queue},
    {"OSInitMessageQueueEx", os_init_queue_ex},
    {"OSSendMessage", os_send_message},
    {"OSReceiveMessage", os_receive_message},
    {"OSPeekMessage", os_peek_message},
    {"OSGetSystemInfo", os_get_system_info},
};

rl_fn rl_wiiu_threads_find(const char *name)
{
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; i++)
        if (strcmp(g_fns[i].name, name) == 0)
            return g_fns[i].fn;
    return NULL;
}

/** @brief Registers the calling (main) thread as the thread at `at` on the main core. */
int rl_wiiu_threads_init(rl_ctx *c, uint8_t *mem, uint32_t at, uint32_t stack_top, uint32_t stack_size, uint32_t sysinfo)
{
    cv_init();
    g_mem = mem;
    memset(g_thr, 0, sizeof g_thr);
    memset(g_core, 0, sizeof g_core);
    memset(g_fmx, 0, sizeof g_fmx);
    g_seq = 0;
    g_next_id = 1;
    g_sysinfo = sysinfo;
    st(sysinfo, 248625000u);
    st(sysinfo + 4, 1243125000u);
    wthr *t = &g_thr[0];
    *t = (wthr){.st = ST_RUN, .addr = at, .prio = MAIN_PRIO, .affinity = 1u << MAIN_CORE, .core = MAIN_CORE, .started = 1};
    g_core[MAIN_CORE] = t;
    t_cur = t;
    memset(mem + at, 0, T_SIZE);
    st(at + T_TAG, OS_THREAD_TAG);
    st8(at + T_ATTR, (uint8_t)t->affinity);
    st16(at + T_ID, g_next_id++);
    st(at + T_BASEPRIO, MAIN_PRIO);
    st(at + T_STACKSTART, stack_top);
    st(at + T_STACKEND, stack_top - stack_size);
    st(at + T_TYPE, 2);
    sync_fields(t);
    (void)c;
    return 0;
}
