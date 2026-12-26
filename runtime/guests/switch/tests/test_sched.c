/**
 * @file test_sched.c
 * @brief The scheduler: equal-priority threads of one core never interleave,
 * a higher-priority thread that becomes ready runs at the next svc and a
 * lower one waits, cores run in parallel within affinity masks, threads
 * migrate on svcSetThreadCoreMask and to idle cores, the three yields of
 * svcSleepThread, priority inheritance through a mutex, and a thread
 * blocked in a host wait leaves its core to the others. Guest thread entries
 * are host functions with the lifted signature.
 */
#include "t.h"
#include "gdbstub.h"

#include "nvn/nvn_priv.h"
#include "nvn/nvn_async.h"
#include "nvn/nvn_vk.h"

#include <stdlib.h>
#include <string.h>
#include "place.h"
#if defined(__linux__)
#include <sched.h>
#endif

#define HAS_LISTENERS 0x40000000u
#define SLEEP_FLAG_NS 10000000ull

enum device_wait { CREATE_POOL, DEVICE_READY, PRESENT_ACTIVE };

static struct {
    enum device_wait wait;
    uint32_t handles[16];
    int flag[8];
    int32_t cpu[8];
    int ok[8];
    uint32_t counter;
    char trace[64];
    int ntrace;
    uint64_t event, storage;
    uint64_t mutex;
    uint64_t gen;
    int iters;
    int workers;
    int acks;
    int inside;
    int overlap;
    long tid[16];
    uint64_t mask[3][RL_PLACE_WORDS];
    int32_t host_cpu[3];
} S;

static uint32_t svc_c(rl_ctx *c, uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    rl_svc(c, rl_mem_base(), imm);
    return (uint32_t)c->x[0];
}

static int32_t cpu_now(rl_ctx *c)
{
    svc_c(c, SVC_GET_CURRENT_PROCESSOR_NUMBER, 0, 0, 0, 0);
    return (int32_t)c->x[0];
}

static void note(char ch)
{
    int n = __atomic_fetch_add(&S.ntrace, 1, __ATOMIC_SEQ_CST);
    if (n < (int)sizeof S.trace - 1)
        S.trace[n] = ch;
}

static int get(int *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }

static void set(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }

static bool host_wait_flag(int *p)
{
    while (!get(p)) {
    }
    return true;
}

static int idx_of(rl_ctx *c) { return (int)c->x[0]; }

static uint64_t w_count(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    for (int k = 0; k < S.iters; k++) {
        uint32_t v = __atomic_load_n(&S.counter, __ATOMIC_RELAXED);
        if ((k & 1023) == 0) {
            rl_host_yield();
            note((char)('a' + i));
        }
        __atomic_store_n(&S.counter, v + 1, __ATOMIC_RELAXED);
    }
    return RL_OK;
}

static uint64_t w_flag(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.cpu[i] = cpu_now(c);
    set(&S.flag[i], 1);
    return RL_OK;
}

static uint64_t w_wait_event(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.ok[i] = svc_c(c, SVC_WAIT_SYNCHRONIZATION, 0, S.event, 1, (uint64_t)-1) == 0;
    set(&S.flag[i], 1);
    return RL_OK;
}

static uint64_t w_ping(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    set(&S.flag[i], 1);
    S.ok[i] = host_wait_flag(&S.flag[i + 1]);
    S.cpu[i] = cpu_now(c);
    return RL_OK;
}

static uint64_t w_pong(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.ok[i] = host_wait_flag(&S.flag[i - 1]);
    S.cpu[i] = cpu_now(c);
    set(&S.flag[i], 1);
    return RL_OK;
}

static uint64_t w_migrate(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.cpu[i] = cpu_now(c);
    S.ok[i] = svc_c(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, 2, 0x4, 0) == 0;
    S.cpu[i + 1] = cpu_now(c);
    S.ok[i + 1] = svc_c(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, (uint64_t)-3, 0x6, 0) == 0;
    S.cpu[i + 2] = cpu_now(c);
    return RL_OK;
}

static void host_mask(int k)
{
#if defined(__linux__)
    cpu_set_t m;
    CPU_ZERO(&m);
    sched_getaffinity(0, sizeof m, &m);
    memset(S.mask[k], 0, sizeof S.mask[k]);
    for (int i = 0; i < CPU_SETSIZE && i < RL_PLACE_WORDS * 64; i++)
        if (CPU_ISSET(i, &m))
            S.mask[k][i / 64] |= 1ull << (i % 64);
    S.host_cpu[k] = sched_getcpu();
#else
    (void)k;
#endif
}

/** Records its host thread's mask on core 1, after a move to core 2, and after a move back to core 1. */
static uint64_t w_host_mask(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.cpu[i] = cpu_now(c);
    host_mask(0);
    S.ok[i] = svc_c(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, 2, 0x4, 0) == 0;
    S.cpu[i + 1] = cpu_now(c);
    host_mask(1);
    S.ok[i + 1] = svc_c(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, 1, 0x2, 0) == 0;
    S.cpu[i + 2] = cpu_now(c);
    host_mask(2);
    return RL_OK;
}

#define STALL_ROUNDS 200
#define STALL_NS 500000

static uint64_t spin_ns(uint64_t ns)
{
    uint64_t end = rl_clock_ns() + ns;
    while (rl_clock_ns() < end) {
    }
    return RL_OK;
}

/** Waits for the event of S.event STALL_ROUNDS times, each time clearing it, working 2 ms, then counting the round. */
static uint64_t w_stall_wakee(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t r = *(uint32_t *)(void *)(t_mem() + S.event);
    for (int k = 0; k < STALL_ROUNDS; k++) {
        set(&S.flag[1], 1);
        svc_c(c, SVC_WAIT_SYNCHRONIZATION, 0, S.event, 1, (uint64_t)-1);
        set(&S.flag[1], 0);
        svc_c(c, SVC_CLEAR_EVENT, r, 0, 0, 0);
        spin_ns(2000000);
        __atomic_add_fetch(&S.counter, 1, __ATOMIC_SEQ_CST);
    }
    return RL_OK;
}

/** Works 1 ms, then signals the waiting wakee on another core, STALL_ROUNDS times; counts signals that took over 0.5 ms. */
static uint64_t w_stall_waker(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    for (int k = 0; k < STALL_ROUNDS; k++) {
        while (!get(&S.flag[1]) || __atomic_load_n(&S.counter, __ATOMIC_SEQ_CST) != (uint32_t)k)
            rl_host_yield();
        spin_ns(1000000);
        uint64_t t0 = rl_clock_ns();
        svc_c(c, SVC_SIGNAL_EVENT, S.handles[15], 0, 0, 0);
        uint64_t d = rl_clock_ns() - t0;
        S.ok[0] += d >= STALL_NS;
        if ((int)(d / 1000) > S.overlap)
            S.overlap = (int)(d / 1000);
    }
    while (__atomic_load_n(&S.counter, __ATOMIC_SEQ_CST) != STALL_ROUNDS)
        rl_host_yield();
    return RL_OK;
}


static uint64_t w_yield(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    for (int k = 0; k < 3; k++) {
        note('w');
        svc_c(c, SVC_SLEEP_THREAD, 0, 0, 0, 0);
    }
    return RL_OK;
}

static uint64_t w_flag_then_sleep(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.cpu[i] = cpu_now(c);
    set(&S.flag[i], 1);
    svc_c(c, SVC_SLEEP_THREAD, 50000000, 0, 0, 0);
    return RL_OK;
}

static uint64_t w_sleep_then_flag(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    svc_c(c, SVC_SLEEP_THREAD, SLEEP_FLAG_NS, 0, 0, 0);
    S.cpu[i] = cpu_now(c);
    set(&S.flag[i], 1);
    return RL_OK;
}

static uint64_t w_ret_twice(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t ra = c->x[30];
    if (ra)
        set(&S.flag[0], 1);
    c->x[30] = ra ? 0 : c->pc;
    return rl_arm64_ret(c);
}

static uint64_t w_host_wait(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    hos_sched_leave();
    while (!get(&S.flag[i + 1]))
        rl_sleep_ns(1000000);
    hos_sched_return();
    S.ok[i] = get(&S.flag[i + 1]);
    return RL_OK;
}

#if defined(__APPLE__)
#include <pthread/qos.h>

static int qos_now(void)
{
    qos_class_t q = QOS_CLASS_UNSPECIFIED;
    int rel = 0;
    pthread_get_qos_class_np(pthread_self(), &q, &rel);
    return (int)q;
}
#else
static int qos_now(void) { return 0; }
#endif

/** Records its host thread's QoS class holding its core, in a host wait (no core) and back on the core: ok[i..i+2]. */
static uint64_t w_host_qos(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.ok[i] = qos_now();
    hos_sched_leave();
    S.ok[i + 1] = qos_now();
    hos_sched_return();
    S.ok[i + 2] = qos_now();
    return RL_OK;
}

static uint64_t w_host_sleeps(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    hos_thread *t = hos_current();
    hos_sched_leave();
    bool none = true;
    for (int k = 0; k < 20; k++) {
        hos_sleep_thread(1000000);
        none = none && t->cur_core < 0;
    }
    hos_sched_return();
    S.ok[i] = none && t->cur_core >= 0;
    return RL_OK;
}

static uint64_t w_lock(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    uint32_t tag = S.handles[i];
    uint32_t *m = (uint32_t *)(void *)(rl_mem_base() + S.mutex);
    uint32_t v = __atomic_load_n(m, __ATOMIC_ACQUIRE);
    if (__atomic_compare_exchange_n(m, &v, v | HAS_LISTENERS, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
        S.ok[i] = svc_c(c, SVC_ARBITRATE_LOCK, v, S.mutex, tag, 0) == 0 && (*m & ~HAS_LISTENERS) == tag;
    set(&S.flag[i], 1);
    return RL_OK;
}

static uint64_t w_nvn_holder(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    nvn_lock();
    nvn_core_leave();
    while (!get(&S.flag[i + 2]))
        rl_sleep_ns(1000000);
    nvn_unlock();
    S.ok[i] = 1;
    return RL_OK;
}

/** @brief A render-queue job that runs until flag 2 is set (5 s at most); ok[2]: flag 2 released it, not the limit. */
static void job_until_flag(void *arg)
{
    (void)arg;
    for (int k = 0; k < 5000 && !get(&S.flag[2]); k++)
        rl_sleep_ns(1000000);
    S.ok[2] = get(&S.flag[2]);
}

/** Queues a job that waits for flag 2 and drains the render queue: the drain must leave the core to the thread that sets it. */
static uint64_t w_nvn_drainer(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    if (nvn_async_post_at("nvnQueueSubmitCommands", job_until_flag, NULL))
        nvn_async_drain();
    S.ok[i] = 1;
    return RL_OK;
}

static void wait_for_pool_peer(void)
{
    set(&S.flag[3], 1);
    job_until_flag(NULL);
}

static void replay_until_flag(void *arg)
{
    (void)arg;
    if (S.wait == CREATE_POOL) {
        pthread_once(&g.once, wait_for_pool_peer);
    } else if (S.wait == DEVICE_READY) {
        nvn_lock();
        wait_for_pool_peer();
        nvn_unlock();
    } else {
        nvn_present_lock();
        pthread_mutex_unlock(&g.lock);
        wait_for_pool_peer();
        pthread_mutex_lock(&g.lock);
        nvn_present_unlock();
    }
}

static uint64_t w_device_wait(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    if (!nvn_async_post_at("nvnQueueSubmitCommands", replay_until_flag, NULL))
        return RL_OK;
    if (!host_wait_flag(&S.flag[3]))
        return RL_OK;
    if (S.wait == PRESENT_ACTIVE) {
        nvn_present_lock();
        nvn_present_unlock();
        S.ok[i] = !nvn_core_left();
    } else if (S.wait == DEVICE_READY)
        S.ok[i] = nvn_vk_ready() && !nvn_core_left();
    else
        S.ok[i] = nvn_pool_make(S.event, S.storage, 0x40000, 0x24) && !nvn_core_left();
    return RL_OK;
}

/** Sets flag 2 once it runs. */
static uint64_t w_flag2(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    set(&S.flag[2], 1);
    S.ok[idx_of(c)] = 1;
    return RL_OK;
}

static uint64_t w_nvn_waiter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    set(&S.flag[i + 1], 1);
    nvn_lock();
    S.ok[i] = 1;
    nvn_unlock();
    return RL_OK;
}

static uint64_t w_wait_event_tid(rl_ctx *c, uint8_t *mem)
{
#if defined(__linux__)
    FILE *f = fopen("/proc/thread-self/stat", "r");
    if (f) {
        if (fscanf(f, "%ld", &S.tid[idx_of(c)]) != 1)
            S.tid[idx_of(c)] = 0;
        fclose(f);
    }
#endif
    return w_wait_event(c, mem);
}

/**
 * Round r of the broadcast stress: wait in svcWaitForAddress until the round
 * word reaches r, count in; the last of the round opens the next one and
 * wakes every waiter with svcSignalToAddress.
 */
static uint64_t w_rounds(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t *gen = (uint32_t *)(void *)(rl_mem_base() + S.gen);
    for (int r = 1; r <= S.iters; r++) {
        while (__atomic_load_n(gen, __ATOMIC_ACQUIRE) < (uint32_t)r)
            svc_c(c, SVC_WAIT_FOR_ADDRESS, S.gen, 2, (uint64_t)(r - 1), (uint64_t)-1);
        if (__atomic_add_fetch(&S.acks, 1, __ATOMIC_SEQ_CST) == S.workers * r) {
            __atomic_store_n(gen, (uint32_t)r + 1, __ATOMIC_RELEASE);
            svc_c(c, SVC_SIGNAL_TO_ADDRESS, S.gen, 0, 0, (uint64_t)-1);
        }
    }
    return RL_OK;
}

/** Iterations of a thread of the overlap stress: inside[0] counts the group's threads in guest code at once. */
static uint64_t w_overlap(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    for (int k = 0; k < S.iters; k++) {
        if (__atomic_add_fetch(&S.inside, 1, __ATOMIC_SEQ_CST) > 1)
            __atomic_store_n(&S.overlap, 1, __ATOMIC_SEQ_CST);
        for (int spin = 0; spin < 200; spin++)
            __atomic_fetch_add(&S.counter, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&S.inside, 1, __ATOMIC_SEQ_CST);
        if (k % 64 == 0)
            svc_c(c, SVC_SLEEP_THREAD, (uint64_t)((k / 64) % 3 == 0 ? 0 : 1000), 0, 0, 0);
        else if (rl_time_spent(&c->time))
            rl_preempt(c);
    }
    return RL_OK;
}

/** Holds its core in guest code until flag[i + 1] is set, then flags itself. */
static uint64_t w_hold(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.cpu[i] = cpu_now(c);
    set(&S.flag[i], 1);
    while (!get(&S.flag[i + 1]))
        if (rl_time_spent(&c->time))
            rl_preempt(c);
    S.ok[i] = cpu_now(c) == S.cpu[i];
    return RL_OK;
}

/** Ends its budget, then signals the event of handles[15] and makes one more svc; ok[i]: it kept its core throughout. */
static uint64_t w_signal_keep(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    hos_thread *t = hos_current();
    S.cpu[i] = cpu_now(c);
    __atomic_store_n(&c->time.budget, 0, __ATOMIC_RELAXED);
    uint64_t slice = t->slice_ns;
    bool signalled = svc_c(c, SVC_SIGNAL_EVENT, S.handles[15], 0, 0, 0) == 0;
    bool kept = t->cur_core == S.cpu[i] && t->slice_ns == slice;
    host_wait_flag(&S.flag[i + 1]);
    __atomic_store_n(&c->time.budget, 0, __ATOMIC_RELAXED);
    t_svc(c, SVC_GET_SYSTEM_TICK, 0, 0, 0, 0, 0, 0);
    S.ok[i] = signalled && kept && t->cur_core == S.cpu[i] && t->slice_ns == slice && cpu_now(c) == S.cpu[i];
    set(&S.flag[i], 1);
    return RL_OK;
}

enum { F_COUNT, F_FLAG, F_WAIT_EVENT, F_PING, F_PONG, F_MIGRATE, F_YIELD, F_FLAG_SLEEP, F_HOST_WAIT, F_LOCK, F_SLEEP_FLAG, F_RET_TWICE, F_NVN_HOLDER, F_NVN_WAITER, F_WAIT_EVENT_TID, F_ROUNDS, F_OVERLAP, F_HOLD, F_NVN_DRAINER, F_FLAG2, F_DEVICE_WAIT, F_HOST_SLEEP, F_SIGNAL_KEEP, F_HOST_MASK, F_STALL_WAKEE, F_STALL_WAKER, F_HOST_QOS, F_N };

static rl_ctx *setup_guest(rl_ctx *c, uint64_t *heap)
{
    static rl_fn const fns[F_N] = { w_count,     w_flag, w_wait_event,     w_ping,     w_pong, w_migrate,
                                    w_yield,     w_flag_then_sleep, w_host_wait, w_lock, w_sleep_then_flag, w_ret_twice,
                                    w_nvn_holder, w_nvn_waiter, w_wait_event_tid, w_rounds, w_overlap, w_hold, w_nvn_drainer, w_flag2, w_device_wait, w_host_sleeps,
                                    w_signal_keep, w_host_mask, w_stall_wakee, w_stall_waker, w_host_qos };
    uint64_t addrs[F_N];
    for (uint32_t k = 0; k < F_N; k++)
        addrs[k] = t_code(k);
    t_guest_fns(addrs, fns, F_N);
    *heap = t_heap(c, 0x200000);
    memset(&S, 0, sizeof S);
    S.event = *heap + 0x100;
    S.mutex = *heap + 0x200;
    S.gen = *heap + 0x300;
    return c;
}

static rl_ctx *setup(uint64_t *heap) { return setup_guest(t_boot(NULL), heap); }

static uint32_t spawn(rl_ctx *c, uint64_t heap, uint32_t fn, int i, int32_t prio, int32_t core)
{
    uint64_t stack = heap + 0x100000 + 0x10000u * (unsigned)i;
    if (t_svc(c, SVC_CREATE_THREAD, 0, t_code(fn), (uint64_t)i, stack, (uint64_t)(int64_t)prio, (uint64_t)(int64_t)core) != 0)
        return 0;
    S.handles[i] = (uint32_t)c->x[1];
    return S.handles[i];
}

static uint32_t start(rl_ctx *c, uint32_t h) { return t_svc(c, SVC_START_THREAD, h, 0, 0, 0, 0, 0); }

static uint32_t join(rl_ctx *c, uint64_t heap, uint32_t h)
{
    *(uint32_t *)(void *)(t_mem() + heap + 0x800) = h;
    return t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, (uint64_t)-1, 0, 0);
}

static hos_thread *thread_of(uint32_t h)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return t;
}

TEST(unchanged_balancing_yield_can_use_cached_decision)
{
    setenv("RELIFT_SCHED_YIELD_CACHE", "1", 1);
    uint64_t heap;
    setup(&heap);
    hos_sched_yield(-1);
    bool cached = hos_sched_yield_cached(hos_current());
    unsetenv("RELIFT_SCHED_YIELD_CACHE");
    CHECK(cached);
}

TEST(balancing_yield_cache_is_invalidated_by_new_runnable_thread)
{
    setenv("RELIFT_SCHED_YIELD_CACHE", "1", 1);
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t h = spawn(c, heap, F_FLAG, 0, 50, 0);
    hos_sched_yield(-1);
    bool before = hos_sched_yield_cached(hos_current());
    uint32_t started = start(c, h);
    bool after = hos_sched_yield_cached(hos_current());
    uint32_t joined = join(c, heap, h);
    unsetenv("RELIFT_SCHED_YIELD_CACHE");
    CHECK(before);
    CHECK_EQ(started, 0);
    CHECK(!after);
    CHECK_EQ(joined, 0);
    CHECK_EQ(get(&S.flag[0]), 1);
}

TEST(balancing_yield_cache_is_invalidated_by_priority_change)
{
    setenv("RELIFT_SCHED_YIELD_CACHE", "1", 1);
    uint64_t heap;
    setup(&heap);
    hos_thread *t = hos_current();
    hos_sched_yield(-1);
    bool before = hos_sched_yield_cached(t);
    hos_lock();
    hos_sched_set_prio(t, t->prio - 1);
    hos_unlock();
    bool after = hos_sched_yield_cached(t);
    unsetenv("RELIFT_SCHED_YIELD_CACHE");
    CHECK(before);
    CHECK(!after);
}

TEST(balancing_yield_cache_is_invalidated_by_affinity_change)
{
    setenv("RELIFT_SCHED_YIELD_CACHE", "1", 1);
    uint64_t heap;
    setup(&heap);
    hos_thread *t = hos_current();
    hos_sched_yield(-1);
    bool before = hos_sched_yield_cached(t);
    hos_lock();
    rl_result rc = hos_sched_set_affinity(t, 0, 3);
    hos_unlock();
    bool after = hos_sched_yield_cached(t);
    unsetenv("RELIFT_SCHED_YIELD_CACHE");
    CHECK(before);
    CHECK_EQ(rc, KR_SUCCESS);
    CHECK(!after);
}

TEST(balancing_yield_cache_is_invalidated_by_scheduler_hold)
{
    setenv("RELIFT_SCHED_YIELD_CACHE", "1", 1);
    uint64_t heap;
    setup(&heap);
    hos_sched_yield(-1);
    bool before = hos_sched_yield_cached(hos_current());
    hos_lock();
    hos_sched_hold();
    bool after = hos_sched_yield_cached(hos_current());
    hos_sched_unhold();
    hos_unlock();
    unsetenv("RELIFT_SCHED_YIELD_CACHE");
    CHECK(before);
    CHECK(!after);
}

TEST(equal_priority_threads_of_one_core_never_interleave)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    S.iters = 20000;
    uint32_t a = spawn(c, heap, F_COUNT, 0, 44, 0), b = spawn(c, heap, F_COUNT, 1, 44, 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(S.ntrace, 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.counter, 2u * 20000u);
    int switches = 0;
    for (int k = 1; k < S.ntrace && k < (int)sizeof S.trace - 1; k++)
        switches += S.trace[k] != S.trace[k - 1];
    CHECK_EQ(S.trace[0], 'a');
    CHECK_EQ(switches, 1);
}

TEST(higher_priority_runs_at_the_next_svc_and_lower_waits)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t h = spawn(c, heap, F_FLAG, 0, 30, 0);
    CHECK_EQ(start(c, h), 0);
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(S.cpu[0], 0);
    CHECK_EQ(join(c, heap, h), 0);
    uint32_t l = spawn(c, heap, F_FLAG, 1, 50, 0);
    CHECK_EQ(start(c, l), 0);
    rl_sleep_ns(20000000);
    t_svc(c, SVC_GET_SYSTEM_TICK, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(get(&S.flag[1]), 0);
    CHECK_EQ(join(c, heap, l), 0);
    CHECK_EQ(get(&S.flag[1]), 1);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    uint32_t w = (uint32_t)c->x[1];
    *(uint32_t *)(void *)(t_mem() + S.event) = (uint32_t)c->x[2];
    uint32_t e = spawn(c, heap, F_WAIT_EVENT, 2, 30, 0);
    CHECK_EQ(start(c, e), 0);
    CHECK_EQ(get(&S.flag[2]), 0);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, w, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(get(&S.flag[2]), 1);
    CHECK_EQ(S.ok[2], 1);
    CHECK_EQ(join(c, heap, e), 0);
}

TEST(a_thread_that_wakes_preempts_a_lower_one_at_its_next_preemption_point)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t h = 0;
    bool timely = false;
    for (int attempt = 0; attempt < 100 && !timely; attempt++) {
        set(&S.flag[0], 0);
        h = spawn(c, heap, F_SLEEP_FLAG, 0, 30, 0);
        uint64_t t_start = rl_clock_ns();
        CHECK_EQ(start(c, h), 0);
        int woke = get(&S.flag[0]);
        timely = rl_clock_ns() - t_start < SLEEP_FLAG_NS;
        if (!timely) {
            CHECK_EQ(join(c, heap, h), 0);
            continue;
        }
        CHECK_EQ(woke, 0);
    }
    CHECK(timely);
    int points = 0;
    while (!get(&S.flag[0])) {
        if (rl_time_spent(&c->time)) {
            points++;
            rl_preempt(c);
        }
    }
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(points, 1);
    CHECK_EQ(S.cpu[0], 0);
    CHECK(!rl_time_spent(&c->time));
    CHECK_EQ(join(c, heap, h), 0);
}

static uint16_t tls_u16(rl_ctx *c, uint64_t off)
{
    uint16_t v;
    memcpy(&v, t_mem() + c->tpidrro_el0 + off, sizeof v);
    return v;
}

static void tls_set_u16(rl_ctx *c, uint64_t off, uint16_t v) { memcpy(t_mem() + c->tpidrro_el0 + off, &v, sizeof v); }

TEST(a_thread_that_disabled_preemption_keeps_its_core_until_it_synchronizes)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t h = 0;
    bool timely = false;
    tls_set_u16(c, 0x100, 1);
    for (int attempt = 0; attempt < 100 && !timely; attempt++) {
        set(&S.flag[0], 0);
        h = spawn(c, heap, F_SLEEP_FLAG, 0, 30, 0);
        uint64_t t_start = rl_clock_ns();
        CHECK_EQ(start(c, h), 0);
        timely = rl_clock_ns() - t_start < SLEEP_FLAG_NS && !get(&S.flag[0]);
        if (!timely)
            CHECK_EQ(join(c, heap, h), 0);
    }
    CHECK(timely);
    while (!rl_time_spent(&c->time)) {
    }
    rl_preempt(c);
    CHECK_EQ(get(&S.flag[0]), 0);
    CHECK_EQ(tls_u16(c, 0x102), 1);
    CHECK(!rl_time_spent(&c->time));
    tls_set_u16(c, 0x100, 0);
    CHECK_EQ(t_svc(c, 0x36, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(tls_u16(c, 0x102), 0);
    CHECK_EQ(join(c, heap, h), 0);
}

TEST(a_thread_that_signals_another_cores_waiter_keeps_its_own_core)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    S.handles[15] = (uint32_t)c->x[1];
    *(uint32_t *)(void *)(t_mem() + S.event) = (uint32_t)c->x[2];
    uint32_t w = spawn(c, heap, F_WAIT_EVENT, 1, 30, 2);
    uint32_t s = spawn(c, heap, F_SIGNAL_KEEP, 0, 45, 1);
    uint32_t l = spawn(c, heap, F_FLAG, 2, 50, 1);
    CHECK_EQ(start(c, w), 0);
    CHECK_EQ(start(c, s), 0);
    CHECK_EQ(start(c, l), 0);
    CHECK_EQ(join(c, heap, s), 0);
    CHECK_EQ(join(c, heap, w), 0);
    CHECK_EQ(join(c, heap, l), 0);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.cpu[0], 1);
    CHECK_EQ(S.ok[0], 1);
}

TEST(a_thread_entry_that_returns_with_x30_set_goes_on_there)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t h = spawn(c, heap, F_RET_TWICE, 0, 30, 0);
    CHECK_EQ(start(c, h), 0);
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(get(&S.flag[0]), 1);
}

TEST(cores_run_in_parallel_within_their_masks)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t p = spawn(c, heap, F_PING, 0, 44, 1), q = spawn(c, heap, F_PONG, 1, 44, 2);
    CHECK_EQ(start(c, p), 0);
    CHECK_EQ(start(c, q), 0);
    CHECK_EQ(join(c, heap, p), 0);
    CHECK_EQ(join(c, heap, q), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.cpu[0], 1);
    CHECK_EQ(S.cpu[1], 2);
}

TEST(set_thread_core_mask_migrates_the_thread)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t m = spawn(c, heap, F_MIGRATE, 0, 44, 1);
    CHECK_EQ(start(c, m), 0);
    CHECK_EQ(join(c, heap, m), 0);
    CHECK_EQ(S.cpu[0], 1);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.cpu[1], 2);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.cpu[2], 2);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_CORE_MASK, 0, 0, m, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 2);
    CHECK_EQ(c->x[2], 0x6);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, m, (uint64_t)-3, 0x1, 0, 0, 0), KR_INVALID_COMBINATION);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, m, 5, 0x1, 0, 0, 0), KR_INVALID_CPU_CORE);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, m, (uint64_t)-1, 0x3, 0, 0, 0), 0);
}

#if defined(__linux__)
static bool in_set(const uint64_t *set, int32_t cpu) { return cpu >= 0 && cpu < RL_PLACE_WORDS * 64 && (set[cpu / 64] >> (cpu % 64)) & 1; }

/** @brief Physical cores the process may run on wholly, as the placement reads them. */
static int allowed_cores(void)
{
    uint64_t allowed[RL_PLACE_WORDS] = { 0 };
    cpu_set_t m;
    if (sched_getaffinity(0, sizeof m, &m) != 0)
        return 0;
    for (int i = 0; i < CPU_SETSIZE && i < RL_PLACE_WORDS * 64; i++)
        if (CPU_ISSET(i, &m))
            allowed[i / 64] |= 1ull << (i % 64);
    static rl_place_core cores[512];
    int n = rl_place_read_sysfs("/sys", allowed, cores, 512), k = 0;
    for (int i = 0; i < n; i++)
        k += cores[i].allowed;
    return k;
}

TEST(a_guest_threads_host_thread_runs_on_its_emulated_cores_cpus_and_follows_a_move)
{
    int free_cores = allowed_cores();
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t m = spawn(c, heap, F_HOST_MASK, 0, 44, 1);
    CHECK_EQ(start(c, m), 0);
    CHECK_EQ(join(c, heap, m), 0);
    CHECK_EQ(S.cpu[0], 1);
    CHECK_EQ(S.cpu[1], 2);
    CHECK_EQ(S.cpu[2], 1);
    CHECK_EQ(S.ok[0] + S.ok[1], 2);
    uint64_t one[RL_PLACE_WORDS], two[RL_PLACE_WORDS];
    bool split = rl_place_guest_core_set(1, hos_cores(), one);
    CHECK_EQ(rl_place_guest_core_set(2, hos_cores(), two), split);
    if (free_cores >= hos_cores() + 1)
        CHECK(split);
    if (split) {
        CHECK(memcmp(S.mask[0], one, sizeof one) == 0);
        CHECK(in_set(one, S.host_cpu[0]));
        CHECK(memcmp(S.mask[1], two, sizeof two) == 0);
        CHECK(in_set(two, S.host_cpu[1]));
        CHECK(memcmp(S.mask[2], one, sizeof one) == 0);
        for (int w = 0; w < RL_PLACE_WORDS; w++)
            CHECK_EQ(one[w] & two[w], 0);
    } else {
        CHECK(memcmp(S.mask[0], S.mask[1], sizeof S.mask[0]) == 0);
    }
}
#endif

TEST(a_wake_to_another_core_measures_the_wakers_host_stalls)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    S.handles[15] = (uint32_t)c->x[1];
    *(uint32_t *)(void *)(t_mem() + S.event) = (uint32_t)c->x[2];
    uint32_t b = spawn(c, heap, F_STALL_WAKEE, 1, 44, 2), a = spawn(c, heap, F_STALL_WAKER, 0, 44, 1);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.counter, (uint32_t)STALL_ROUNDS);
    double load = 0;
    FILE *f = fopen("/proc/loadavg", "r");
    if (f) {
        if (fscanf(f, "%lf", &load) != 1)
            load = 0;
        fclose(f);
    }
    t_note("waker stalls over 0.5 ms: %d of %d signals (longest %d us; load %.1f)", S.ok[0], STALL_ROUNDS, S.overlap, load);
}

#if defined(__APPLE__)
TEST(an_emulated_cores_holder_runs_user_interactive_only_while_it_holds_the_core)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    int before = qos_now();
    uint32_t h = spawn(c, heap, F_HOST_QOS, 0, 44, 1);
    CHECK_EQ(start(c, h), 0);
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(S.ok[0], (int)QOS_CLASS_USER_INTERACTIVE);
    CHECK(S.ok[1] != (int)QOS_CLASS_USER_INTERACTIVE);
    CHECK_EQ(S.ok[2], (int)QOS_CLASS_USER_INTERACTIVE);
    CHECK_EQ(qos_now(), before);
}
#endif

#if defined(RL_DEBUG_STUB)
TEST(scheduler_trace_names_the_queues_and_migration_decision)
{
    setenv("RELIFT_SCHED_QUEUES", "0:100", 1);
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    unsetenv("RELIFT_SCHED_QUEUES");
    uint32_t t = spawn(c, heap, F_FLAG, 0, 44, 0);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, t, 0, 0x3, 0, 0, 0), 0);
    CHECK_EQ(start(c, t), 0);
    CHECK_EQ(join(c, heap, t), 0);
    char log[16384];
    rl_log_tail(log, sizeof log, 64);
    CHECK(strstr(log, "core=0 scheduled=") != NULL);
    CHECK(strstr(log, "core=1 suggested=") != NULL);
    CHECK(strstr(log, "decision=migrate") != NULL);
}
#endif

TEST(a_ready_thread_moves_to_an_idle_core_of_its_mask)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t t = spawn(c, heap, F_FLAG, 0, 44, 0);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, t, 0, 0x3, 0, 0, 0), 0);
    CHECK_EQ(start(c, t), 0);
    CHECK(host_wait_flag(&S.flag[0]));
    CHECK_EQ(S.cpu[0], 1);
    CHECK_EQ(join(c, heap, t), 0);
}

TEST(yield_takes_turns_with_equal_priority_only)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t w = spawn(c, heap, F_YIELD, 0, 44, 0);
    CHECK_EQ(start(c, w), 0);
    for (int k = 0; k < 3; k++) {
        note('m');
        t_svc(c, SVC_SLEEP_THREAD, 0, 0, 0, 0, 0, 0);
    }
    CHECK_EQ(join(c, heap, w), 0);
    S.trace[S.ntrace] = 0;
    CHECK(strcmp(S.trace, "mwmwmw") == 0);
    uint32_t l = spawn(c, heap, F_FLAG, 1, 50, 0);
    CHECK_EQ(start(c, l), 0);
    t_svc(c, SVC_SLEEP_THREAD, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(get(&S.flag[1]), 0);
    CHECK_EQ(join(c, heap, l), 0);
}

TEST(yield_to_any_thread_runs_a_lower_priority_one)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t l = spawn(c, heap, F_FLAG_SLEEP, 0, 50, 0);
    CHECK_EQ(start(c, l), 0);
    CHECK_EQ(get(&S.flag[0]), 0);
    t_svc(c, SVC_SLEEP_THREAD, (uint64_t)-2, 0, 0, 0, 0, 0);
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(S.cpu[0], 0);
    CHECK_EQ(t_svc(c, SVC_GET_CURRENT_PROCESSOR_NUMBER, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(join(c, heap, l), 0);
}

TEST(yield_with_migration_pulls_a_waiting_thread_over)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t x = spawn(c, heap, F_PING, 0, 44, 1);
    uint32_t w = spawn(c, heap, F_PONG, 1, 44, 1);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, w, 1, 0x3, 0, 0, 0), 0);
    CHECK_EQ(start(c, x), 0);
    CHECK(host_wait_flag(&S.flag[0]));
    CHECK_EQ(start(c, w), 0);
    hos_thread *wt = thread_of(w);
    CHECK_EQ(wt->active_core, 1);
    t_svc(c, SVC_SLEEP_THREAD, (uint64_t)-1, 0, 0, 0, 0, 0);
    CHECK_EQ(wt->active_core, 0);
    CHECK_EQ(join(c, heap, w), 0);
    CHECK_EQ(join(c, heap, x), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.cpu[1], 0);
}

TEST(a_mutex_owner_inherits_its_waiters_priority)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = 0;
    hos_lock();
    hos_handle_add(&hos_current()->obj, &me);
    hos_unlock();
    *(uint32_t *)(void *)(t_mem() + S.mutex) = me;
    hos_thread *self = hos_current();
    uint32_t h = spawn(c, heap, F_LOCK, 0, 30, 1);
    CHECK_EQ(start(c, h), 0);
    T_WAIT_UNTIL(__atomic_load_n(&self->prio, __ATOMIC_SEQ_CST) == 30);
    CHECK_EQ(self->prio, 30);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_PRIORITY, 0, HOS_CUR_THREAD, 0, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 44);
    CHECK_EQ(t_svc(c, SVC_ARBITRATE_UNLOCK, S.mutex, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(self->prio, 44);
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(S.ok[0], 1);
}

TEST(a_thread_in_a_host_wait_leaves_its_core_to_the_others)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t a = spawn(c, heap, F_HOST_WAIT, 0, 44, 0), b = spawn(c, heap, F_FLAG, 1, 44, 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.cpu[1], 0);
}

TEST(a_service_sleep_inside_a_host_wait_takes_no_core_until_the_wait_returns)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t a = spawn(c, heap, F_HOST_SLEEP, 0, 44, 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(S.ok[0], 1);
}

TEST(a_guest_thread_that_waits_for_the_nvn_lock_leaves_its_core)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    /* The holder (index 0) takes the lock and leaves its core; the waiter (index 1) shares that core, runs while
     * the holder still has the lock, flags that it started (flag 2) and blocks on the lock until the holder is
     * released by that flag. Without the holder leaving the core the waiter would never run. */
    uint32_t a = spawn(c, heap, F_NVN_HOLDER, 0, 44, 0), b = spawn(c, heap, F_NVN_WAITER, 1, 44, 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[1], 1);
}

static void check_device_wait(enum device_wait wait)
{
    CHECK_EQ(setenv("RELIFT_NVN_PRESENT_YIELD", "1", 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_ASYNC_REPLAY", "1", 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_MEMORY", "mirror", 1), 0);
    uint64_t heap;
    rl_ctx *c = t_boot(NULL);
    if (wait == DEVICE_READY && !T_NEED_NVN_READY())
        return;
    setup_guest(c, &heap);
    S.wait = wait;
    S.storage = heap + 0x40000;
    uint32_t a = spawn(c, heap, F_DEVICE_WAIT, 0, 44, 1), b = spawn(c, heap, F_FLAG2, 1, 30, 1);
    CHECK_EQ(start(c, a), 0);
    CHECK(host_wait_flag(&S.flag[3]));
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    nvn_async_drain();
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.ok[2], 1);
}

TEST(a_guest_thread_waiting_for_replay_to_create_a_pool_leaves_its_core) { check_device_wait(CREATE_POOL); }
TEST(a_guest_thread_waiting_for_device_readiness_leaves_its_core) { check_device_wait(DEVICE_READY); }
TEST(a_guest_thread_waiting_for_an_active_present_leaves_its_core) { check_device_wait(PRESENT_ACTIVE); }

TEST(a_guest_thread_that_drains_the_render_queue_leaves_its_core)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    /* The drainer (index 0) queues a job that runs until flag 2 is set and drains the queue; the other thread (index
     * 1) shares its core and sets flag 2. A drain that keeps the core leaves the job to its 5 s limit. In one observed
     * windowed run, nvnMemoryPoolFinalize hung while draining with core 1 held and three woken threads of that core waiting. */
    setenv("RELIFT_NVN_ASYNC_REPLAY", "1", 1);
    S.ok[2] = 0;
    uint32_t a = spawn(c, heap, F_NVN_DRAINER, 0, 44, 0), b = spawn(c, heap, F_FLAG2, 1, 44, 0);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[1], 1);
    CHECK_EQ(S.ok[2], 1);
}

#if defined(__linux__)
/** @brief How often host thread tid went to sleep (voluntary context switches), from /proc. */
static long sleeps_of(long tid)
{
    char path[64], line[128];
    snprintf(path, sizeof path, "/proc/self/task/%ld/status", tid);
    FILE *f = fopen(path, "r");
    long n = -1;
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "voluntary_ctxt_switches: %ld", &n) == 1)
            break;
    fclose(f);
    return n;
}

/** @brief Whether host thread tid is asleep in the kernel (state S), from /proc. */
static bool host_asleep(long tid)
{
    char path[64], line[512];
    snprintf(path, sizeof path, "/proc/self/task/%ld/stat", tid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool r = false;
    if (fgets(line, sizeof line, f)) {
        const char *p = strrchr(line, ')');
        r = p && p[1] == ' ' && p[2] == 'S';
    }
    fclose(f);
    return r;
}

/**
 * @brief Whether guest thread h waits in svcWaitSynchronization with its host thread asleep on its condition
 * variable: past its park spin, so its voluntary context switch count no longer moves until a host wake.
 */
static bool waits_in_sync(uint32_t h)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    bool r = t && t->wait_kind == HW_SYNC && !t->woken && __atomic_load_n(&t->sleeping, __ATOMIC_SEQ_CST);
    hos_unlock();
    if (t)
        hos_kobj_unref(&t->obj);
    return r && S.tid[0] > 0 && host_asleep(S.tid[0]);
}

TEST(a_woken_thread_whose_core_is_held_sleeps_on_until_it_gets_the_core)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    uint32_t w = (uint32_t)c->x[1];
    *(uint32_t *)(void *)(t_mem() + S.event) = (uint32_t)c->x[2];
    uint32_t h = spawn(c, heap, F_WAIT_EVENT_TID, 0, 50, 0);
    CHECK_EQ(start(c, h), 0);
    T_WAIT_UNTIL(waits_in_sync(h));
    long before = sleeps_of(S.tid[0]);
    CHECK(before >= 0);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, w, 0, 0, 0, 0, 0), 0);
    rl_sleep_ns(20000000);
    CHECK_EQ(get(&S.flag[0]), 0);
    CHECK_EQ(sleeps_of(S.tid[0]), before);
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(S.ok[0], 1);
}

TEST(a_thread_woken_under_the_kernel_lock_wakes_after_the_lock_is_let_go)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    uint32_t w = (uint32_t)c->x[1];
    *(uint32_t *)(void *)(t_mem() + S.event) = (uint32_t)c->x[2];
    uint32_t h = spawn(c, heap, F_WAIT_EVENT_TID, 0, 30, 1);
    CHECK_EQ(start(c, h), 0);
    T_WAIT_UNTIL(waits_in_sync(h));
    long before = sleeps_of(S.tid[0]);
    CHECK(before >= 0);
    hos_lock();
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, w, 0, 0, 0, 0, 0), 0);
    rl_sleep_ns(20000000);
    long held = sleeps_of(S.tid[0]);
    int ran = get(&S.flag[0]);
    hos_unlock();
    CHECK_EQ(held, before);
    CHECK_EQ(ran, 0);
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(get(&S.flag[0]), 1);
    CHECK_EQ(S.ok[0], 1);
}
#endif

TEST(signal_to_address_wakes_every_waiter_on_every_core_round_after_round)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    S.workers = 12;
    S.iters = 3000;
    uint32_t hs[12];
    for (int i = 0; i < S.workers; i++) {
        hs[i] = spawn(c, heap, F_ROUNDS, i, 40 + 4 * (i % 3), i % 3);
        CHECK(hs[i] != 0);
    }
    for (int i = 0; i < S.workers; i++)
        CHECK_EQ(start(c, hs[i]), 0);
    __atomic_store_n((uint32_t *)(void *)(t_mem() + S.gen), 1u, __ATOMIC_RELEASE);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.gen, 0, 0, (uint64_t)-1, 0, 0), 0);
    for (int i = 0; i < S.workers; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(get(&S.acks), S.workers * S.iters);
    CHECK_EQ(*(uint32_t *)(void *)(t_mem() + S.gen), (uint32_t)S.iters + 1);
}

TEST(a_thread_whose_ideal_core_is_busy_runs_on_another_core_of_its_mask_at_once)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t holder = spawn(c, heap, F_HOLD, 0, 44, 1);
    CHECK_EQ(start(c, holder), 0);
    CHECK(host_wait_flag(&S.flag[0]));
    CHECK_EQ(S.cpu[0], 1);
    uint32_t t = spawn(c, heap, F_FLAG, 2, 44, 1);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, t, 1, 0x6, 0, 0, 0), 0);
    CHECK_EQ(start(c, t), 0);
    CHECK(host_wait_flag(&S.flag[2]));
    CHECK_EQ(S.cpu[2], 2);
    set(&S.flag[1], 1);
    CHECK_EQ(join(c, heap, t), 0);
    CHECK_EQ(join(c, heap, holder), 0);
    CHECK_EQ(S.ok[0], 1);
}

TEST(threads_pinned_to_one_core_never_overlap_under_stress)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    S.iters = 20000;
    uint32_t hs[6];
    for (int i = 0; i < 6; i++) {
        hs[i] = spawn(c, heap, F_OVERLAP, i, 40 + 4 * (i % 3), 1);
        CHECK(hs[i] != 0);
    }
    for (int i = 0; i < 6; i++)
        CHECK_EQ(start(c, hs[i]), 0);
    for (int i = 0; i < 6; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(get(&S.overlap), 0);
    CHECK_EQ(S.counter, 6u * 20000u * 200u);
}

TEST(a_better_thread_preempts_the_holder_of_its_active_core_at_once)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t a = spawn(c, heap, F_HOLD, 0, 40, 1);
    uint32_t b = spawn(c, heap, F_HOLD, 3, 50, 2);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK(host_wait_flag(&S.flag[0]));
    CHECK(host_wait_flag(&S.flag[3]));
    uint32_t hi = spawn(c, heap, F_FLAG, 6, 30, 1);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, hi, 1, 0x6, 0, 0, 0), 0);
    CHECK_EQ(start(c, hi), 0);
    CHECK(host_wait_flag(&S.flag[6]));
    CHECK_EQ(S.cpu[6], 1);
    CHECK_EQ(join(c, heap, hi), 0);
    set(&S.flag[1], 1);
    set(&S.flag[4], 1);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
    CHECK_EQ(S.ok[0], 1);
    CHECK_EQ(S.ok[3], 1);
}

TEST(threads_readied_under_a_scheduler_hold_are_not_given_cores_before_its_end)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t a = spawn(c, heap, F_FLAG, 0, 44, 2);
    uint32_t b = spawn(c, heap, F_FLAG, 1, 30, 2);
    hos_thread *ta = hos_thread_get(a), *tb = hos_thread_get(b);
    CHECK(ta && tb);
    hos_lock();
    hos_sched_hold();
    hos_sched_ready(ta);
    CHECK(hos.sched.cores[2].selected == NULL);
    hos_sched_hold();
    hos_sched_ready(tb);
    hos_sched_unhold();
    CHECK(hos.sched.reselect);
    CHECK(hos.sched.cores[2].selected == NULL);
    CHECK(hos.sched.cores[2].holder == NULL);
    hos_sched_unready(tb);
    hos_sched_unready(ta);
    hos_sched_unhold();
    CHECK(hos.sched.cores[2].selected == NULL);
    CHECK_EQ(hos.sched.hold, 0);
    hos_unlock();
    hos_kobj_unref(&ta->obj);
    hos_kobj_unref(&tb->obj);
    CHECK_EQ(start(c, a), 0);
    CHECK_EQ(start(c, b), 0);
    CHECK_EQ(join(c, heap, a), 0);
    CHECK_EQ(join(c, heap, b), 0);
}