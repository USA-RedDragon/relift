/**
 * @file test_sync.c
 * @brief Threads, events, svcWaitSynchronization, mutexes and condition
 * variables under contention, the address arbiter, TLS registers, FPCR,
 * the system tick and the svc error paths. Guest thread entries are host
 * functions with the lifted signature, registered in the dispatch table.
 */
#include "t.h"
#include "nvn/nvn_vk.h"

#include <stdlib.h>
#include <unistd.h>

#define HAS_LISTENERS 0x40000000u

static uint32_t self_handle(void)
{
    uint32_t h = 0;
    hos_lock();
    hos_handle_add(&hos_current()->obj, &h);
    hos_unlock();
    return h;
}

static uint32_t svc_c(rl_ctx *c, uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    rl_svc(c, rl_mem_base(), imm);
    return (uint32_t)c->x[0];
}

static uint32_t *word(uint64_t a) { return (uint32_t *)(void *)(rl_mem_base() + a); }

static void mutex_lock(rl_ctx *c, uint64_t m, uint32_t tag)
{
    uint32_t v = __atomic_load_n(word(m), __ATOMIC_ACQUIRE);
    for (;;) {
        if (v == 0) {
            if (__atomic_compare_exchange_n(word(m), &v, tag, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return;
            continue;
        }
        if (!(v & HAS_LISTENERS)) {
            if (!__atomic_compare_exchange_n(word(m), &v, v | HAS_LISTENERS, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                continue;
        }
        svc_c(c, SVC_ARBITRATE_LOCK, v & ~HAS_LISTENERS, m, tag, 0);
        v = __atomic_load_n(word(m), __ATOMIC_ACQUIRE);
        if ((v & ~HAS_LISTENERS) == tag)
            return;
    }
}

static void mutex_unlock(rl_ctx *c, uint64_t m, uint32_t tag)
{
    uint32_t v = __atomic_load_n(word(m), __ATOMIC_RELAXED);
    for (;;) {
        if (v != tag)
            break;
        if (__atomic_compare_exchange_n(word(m), &v, 0, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return;
    }
    if (v & HAS_LISTENERS)
        svc_c(c, SVC_ARBITRATE_UNLOCK, m, 0, 0, 0);
}

/** @brief State shared by the worker threads of a test. */
static struct {
    uint64_t mutex, counter, cv, flag, arb;
    uint32_t handles[8];
    uint64_t tls[8];
    uint64_t tpidr[8];
    uint32_t fpcr_seen[8];
    uint32_t fpcr_ctx[8];
    int iters;
    int done;
} S;

static int idx_of(rl_ctx *c) { return (int)c->x[0]; }

static uint64_t worker_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    uint32_t tag = S.handles[i];
    for (int k = 0; k < S.iters; k++) {
        mutex_lock(c, S.mutex, tag);
        uint32_t v = *word(S.counter);
        if ((k & 15) == 0)
            rl_host_yield();
        *word(S.counter) = v + 1;
        mutex_unlock(c, S.mutex, tag);
    }
    return RL_OK;
}

static uint64_t worker_tls(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    S.tls[i] = c->tpidrro_el0;
    rl_msr_tpidr_el0(c, 0x1000u + (unsigned)i);
    rl_host_yield();
    S.tpidr[i] = rl_mrs_tpidr_el0(c);
    S.fpcr_seen[i] = rl_host_get_fpcr();
    S.fpcr_ctx[i] = (uint32_t)rl_mrs_fpcr(c);
    *word(c->tpidrro_el0) = 0xC0DE0000u + (uint32_t)i;
    return RL_OK;
}

static uint64_t worker_exit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    __atomic_store_n(&S.done, 1, __ATOMIC_SEQ_CST);
    return rl_svc(c, mem, SVC_EXIT_THREAD);
}

static uint64_t worker_condvar(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int i = idx_of(c);
    uint32_t tag = S.handles[i];
    mutex_lock(c, S.mutex, tag);
    while (*word(S.flag) == 0) {
        uint32_t rc = svc_c(c, SVC_WAIT_PROCESS_WIDE_KEY_ATOMIC, S.mutex, S.cv, tag, (uint64_t)-1);
        if (rc == KR_TIMED_OUT)
            mutex_lock(c, S.mutex, tag);
    }
    *word(S.counter) += 1;
    mutex_unlock(c, S.mutex, tag);
    return RL_OK;
}

static uint64_t worker_arb(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t rc = svc_c(c, SVC_WAIT_FOR_ADDRESS, S.arb, 0, 1, (uint64_t)-1);
    __atomic_add_fetch(word(S.counter), rc == 0 ? 1u : 0x100u, __ATOMIC_SEQ_CST);
    return RL_OK;
}

static uint64_t worker_wait_event(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    int32_t idx;
    uint32_t rc = svc_c(c, SVC_WAIT_SYNCHRONIZATION, 0, S.flag, 1, (uint64_t)-1);
    idx = (int32_t)c->x[1];
    S.handles[7] = rc;
    S.tpidr[7] = (uint64_t)(int64_t)idx;
    return RL_OK;
}

static uint64_t worker_pong(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    for (int k = 0; k < S.iters; k++) {
        uint32_t want = 2u * (uint32_t)k + 1;
        while (__atomic_load_n(word(S.arb), __ATOMIC_ACQUIRE) < want)
            svc_c(c, SVC_WAIT_FOR_ADDRESS, S.arb, 0, want, (uint64_t)-1);
        __atomic_store_n(word(S.arb), want + 1, __ATOMIC_RELEASE);
        svc_c(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 0, 0, 1);
    }
    return RL_OK;
}

static rl_ctx *setup(uint64_t *heap)
{
    rl_ctx *c = t_boot(NULL);
    static const uint64_t addrs[] = { 0x8000000, 0x8000100, 0x8000200, 0x8000300, 0x8000400, 0x8000500, 0x8000600 };
    static rl_fn const fns[] = { worker_mutex, worker_tls, worker_exit, worker_condvar, worker_arb, worker_wait_event,
                                 worker_pong };
    t_guest_fns(addrs, fns, 7);
    *heap = t_heap(c, 0x200000);
    memset(&S, 0, sizeof S);
    S.mutex = *heap + 0x100;
    S.counter = *heap + 0x200;
    S.cv = *heap + 0x300;
    S.flag = *heap + 0x400;
    S.arb = *heap + 0x500;
    return c;
}

static uint32_t spawn(rl_ctx *c, uint64_t entry, int i, uint64_t heap)
{
    uint64_t stack = heap + 0x100000 + 0x10000u * (unsigned)i;
    if (t_svc(c, SVC_CREATE_THREAD, 0, entry, (uint64_t)i, stack, 44, 0) != 0)
        return 0;
    uint32_t h = (uint32_t)c->x[1];
    S.handles[i] = h;
    return h;
}

static uint32_t start(rl_ctx *c, uint32_t h) { return t_svc(c, SVC_START_THREAD, h, 0, 0, 0, 0, 0); }

static uint32_t join(rl_ctx *c, uint64_t heap, uint32_t h)
{
    *word(heap + 0x800) = h;
    return t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, (uint64_t)-1, 0, 0);
}

TEST(mutex_contention)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = self_handle();
    S.iters = 3000;
    uint32_t hs[4];
    for (int i = 0; i < 4; i++) {
        hs[i] = spawn(c, 0x8000000, i, heap);
        CHECK(hs[i]);
    }
    mutex_lock(c, S.mutex, me);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(start(c, hs[i]), 0);
    T_WAIT_UNTIL(__atomic_load_n(word(S.mutex), __ATOMIC_SEQ_CST) == (me | HAS_LISTENERS));
    CHECK_EQ(*word(S.mutex), me | HAS_LISTENERS);
    mutex_unlock(c, S.mutex, me);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(*word(S.counter), 4 * 3000);
    CHECK_EQ(*word(S.mutex), 0);
    CHECK_EQ(t_svc(c, SVC_START_THREAD, hs[0], 0, 0, 0, 0, 0), KR_INVALID_STATE);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, hs[i], 0, 0, 0, 0, 0), 0);
}

static int cv_waiter_count(void)
{
    int n = 0;
    hos_lock();
    for (hos_thread *t = hos.cv_waiters; t; t = t->next_wait)
        n++;
    hos_unlock();
    return n;
}

TEST(timeline_close_allows_an_already_dispatched_mutex_event)
{
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "tline-close-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    nvn_vk_tline_open(path);
    void (*event)(const char *, const hos_thread *, uint64_t, uint64_t) =
        __atomic_load_n(&hos_mutex_event, __ATOMIC_ACQUIRE);
    CHECK(event);
    hos_thread waiter = { .id = 42 };
    event("lock", &waiter, 0, 7);
    nvn_vk_tline_open(NULL);
    CHECK(!__atomic_load_n(&hos_mutex_event, __ATOMIC_ACQUIRE));
    event("grant", &waiter, 0, 7);
    FILE *f = fopen(path, "r");
    CHECK(f);
    char line[256];
    CHECK(fgets(line, sizeof line, f) && strstr(line, " lock 42 "));
    CHECK(!fgets(line, sizeof line, f));
    fclose(f);
    unlink(path);
}

TEST(timeline_distinguishes_condition_sleep_from_mutex_reacquisition)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = self_handle();
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "tline-mutex-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    nvn_vk_tline_open(path);
    uint32_t h = spawn(c, 0x8000300, 0, heap);
    CHECK_EQ(start(c, h), 0);
    T_WAIT_UNTIL(cv_waiter_count() == 1);
    mutex_lock(c, S.mutex, me);
    *word(S.flag) = 1;
    CHECK_EQ(t_svc(c, SVC_SIGNAL_PROCESS_WIDE_KEY, S.cv, 1, 0, 0, 0, 0), 0);
    mutex_unlock(c, S.mutex, me);
    CHECK_EQ(join(c, heap, h), 0);
    nvn_vk_tline_open(NULL);
    FILE *f = fopen(path, "r");
    CHECK(f);
    char line[256], phase[16];
    unsigned long long ns, id, addr, key, owner, pc, lr, waiter = 0;
    int seen = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "L %llu %15s %llu %llx %llx %llu %llx %llx", &ns, phase,
                   &id, &addr, &key, &owner, &pc, &lr) != 8 ||
            addr != S.mutex)
            continue;
        if (seen == 0)
            waiter = id;
        CHECK_EQ(id, waiter);
        CHECK(!strcmp(phase, seen == 0 ? "sleep" : seen == 1 ? "relock" : "grant"));
        CHECK_EQ(owner, seen == 0 ? 0 : hos_current()->id);
        CHECK_EQ(key, seen == 2 ? 0 : S.cv);
        seen++;
    }
    fclose(f);
    remove(path);
    CHECK_EQ(seen, 3);
}

TEST(condvar_broadcast)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = self_handle();
    uint32_t hs[3];
    for (int i = 0; i < 3; i++) {
        hs[i] = spawn(c, 0x8000300, i, heap);
        CHECK_EQ(start(c, hs[i]), 0);
    }
    T_WAIT_UNTIL(cv_waiter_count() == 3);
    CHECK_EQ(*word(S.cv), 1);
    mutex_lock(c, S.mutex, me);
    *word(S.flag) = 1;
    t_svc(c, SVC_SIGNAL_PROCESS_WIDE_KEY, S.cv, 1, 0, 0, 0, 0);
    t_svc(c, SVC_SIGNAL_PROCESS_WIDE_KEY, S.cv, (uint64_t)-1, 0, 0, 0, 0);
    CHECK_EQ(*word(S.cv), 0);
    mutex_unlock(c, S.mutex, me);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(*word(S.counter), 3);
    CHECK_EQ(*word(S.mutex), 0);
}

TEST(a_timeline_identifies_the_condvar_signaler_before_mutex_handoff)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "tline-signal-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    setenv("RELIFT_NVN_WAKE_STACKS", "1", 1);
    nvn_vk_tline_open(path);
    unsetenv("RELIFT_NVN_WAKE_STACKS");
    uint32_t me = self_handle();
    uint32_t h = spawn(c, 0x8000300, 0, heap);
    CHECK_EQ(start(c, h), 0);
    T_WAIT_UNTIL(cv_waiter_count() == 1);
    mutex_lock(c, S.mutex, me);
    *word(S.flag) = 1;
    CHECK_EQ(t_svc(c, SVC_SIGNAL_PROCESS_WIDE_KEY, S.cv, 1, 0, 0, 0, 0), 0);
    mutex_unlock(c, S.mutex, me);
    CHECK_EQ(join(c, heap, h), 0);
    nvn_vk_tline_open(NULL);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    char line[512];
    unsigned long long ns, sender, receiver, key, lock, pc;
    int fields = 0;
    while (fgets(line, sizeof line, f))
        if (line[0] == 'Q')
            fields = sscanf(line, "Q %llu %llu %llu %llx %llx %llx", &ns, &sender, &receiver, &key, &lock, &pc);
    fclose(f);
    remove(path);
    CHECK(fields >= 5);
    CHECK_EQ(sender, (unsigned long long)hos_current()->id);
    CHECK(receiver && receiver != sender);
    CHECK_EQ(key, (unsigned long long)S.cv);
    CHECK_EQ(lock, (unsigned long long)S.mutex);
#if defined(__GLIBC__)
    CHECK(fields == 6 && pc);
#endif
}

static int arb_waiter_count(void)
{
    int n = 0;
    hos_lock();
    for (hos_thread *t = hos.arb_waiters; t; t = t->next_wait)
        n++;
    hos_unlock();
    return n;
}

static void wait_counter(uint32_t want) { T_WAIT_UNTIL(__atomic_load_n(word(S.counter), __ATOMIC_SEQ_CST) == want); }

TEST(condvar_signal_one_at_a_time)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = self_handle();
    uint32_t hs[4];
    for (int i = 0; i < 4; i++) {
        hs[i] = spawn(c, 0x8000300, i, heap);
        CHECK_EQ(start(c, hs[i]), 0);
    }
    T_WAIT_UNTIL(cv_waiter_count() == 4);
    CHECK_EQ(cv_waiter_count(), 4);
    mutex_lock(c, S.mutex, me);
    *word(S.flag) = 1;
    mutex_unlock(c, S.mutex, me);
    for (uint32_t k = 1; k <= 4; k++) {
        CHECK_EQ(t_svc(c, SVC_SIGNAL_PROCESS_WIDE_KEY, S.cv, 1, 0, 0, 0, 0), 0);
        wait_counter(k);
        t_sleep(5000000);
        CHECK_EQ(*word(S.counter), k);
        CHECK_EQ(cv_waiter_count(), (int)(4 - k));
    }
    CHECK_EQ(*word(S.cv), 0);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(*word(S.mutex), 0);
}

TEST(condvar_timeout)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t me = self_handle();
    mutex_lock(c, S.mutex, me);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(t_svc(c, SVC_WAIT_PROCESS_WIDE_KEY_ATOMIC, S.mutex, S.cv, me, 20000000, 0, 0), KR_TIMED_OUT);
    CHECK(rl_clock_ns() - t0 >= 20000000);
    CHECK_EQ(*word(S.mutex), 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_PROCESS_WIDE_KEY_ATOMIC, S.mutex + 1, S.cv, me, 0, 0, 0), KR_INVALID_ADDRESS);
}

TEST(events_and_wait_synchronization)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    uint32_t w = (uint32_t)c->x[1], r = (uint32_t)c->x[2];
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    uint32_t w2 = (uint32_t)c->x[1], r2 = (uint32_t)c->x[2];
    uint32_t *hl = word(heap + 0x800);
    hl[0] = r;
    hl[1] = r2;
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 2, 0, 0, 0), KR_TIMED_OUT);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 2, 30000000, 0, 0), KR_TIMED_OUT);
    uint64_t dt = rl_clock_ns() - t0;
    CHECK(dt >= 30000000);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, w2, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 2, (uint64_t)-1, 0, 0), 0);
    CHECK_EQ(c->x[1], 1);
    CHECK_EQ(t_svc(c, SVC_RESET_SIGNAL, r2, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_RESET_SIGNAL, r2, 0, 0, 0, 0, 0), KR_INVALID_STATE);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, r, 0, 0, 0, 0, 0), KR_INVALID_HANDLE);
    hl[0] = 0x12345;
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 1, 0, 0, 0), KR_INVALID_HANDLE);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x800, 65, 0, 0, 0), KR_MAXIMUM_EXCEEDED);
    *word(heap + 0x900) = r;
    S.flag = heap + 0x900;
    uint32_t th = spawn(c, 0x8000500, 0, heap);
    CHECK_EQ(start(c, th), 0);
    t_sleep(20000000);
    CHECK_EQ(S.handles[7], 0);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_EVENT, w, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(join(c, heap, th), 0);
    CHECK_EQ(S.handles[7], 0);
    CHECK_EQ(S.tpidr[7], 0);
    CHECK_EQ(t_svc(c, SVC_CLEAR_EVENT, w, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, w, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, w, 0, 0, 0, 0, 0), KR_INVALID_HANDLE);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, r, 0, 0, 0, 0, 0), 0);
    (void)w2;
}

TEST(cancel_synchronization)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    *word(heap + 0x900) = (uint32_t)c->x[2];
    S.flag = heap + 0x900;
    uint32_t th = spawn(c, 0x8000500, 0, heap);
    S.handles[7] = 0xFFFF;
    CHECK_EQ(start(c, th), 0);
    t_sleep(20000000);
    CHECK_EQ(t_svc(c, SVC_CANCEL_SYNCHRONIZATION, th, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(join(c, heap, th), 0);
    CHECK_EQ(S.handles[7], KR_CANCELLED);
    uint32_t me = self_handle();
    CHECK_EQ(t_svc(c, SVC_CANCEL_SYNCHRONIZATION, me, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x900, 1, (uint64_t)-1, 0, 0), KR_CANCELLED);
    CHECK_EQ(t_svc(c, SVC_WAIT_SYNCHRONIZATION, 0, heap + 0x900, 1, 0, 0, 0), KR_TIMED_OUT);
}

TEST(threads_tls_and_registers)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    rl_msr_fpcr(c, 1u << 24);
    uint32_t hs[4];
    for (int i = 0; i < 4; i++) {
        hs[i] = spawn(c, 0x8000100, i, heap);
        CHECK_EQ(start(c, hs[i]), 0);
    }
    for (int i = 0; i < 4; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    for (int i = 0; i < 4; i++) {
        CHECK(S.tls[i] != 0);
        CHECK(S.tls[i] != c->tpidrro_el0);
        CHECK_EQ(S.tls[i] & 0x1FF, 0);
        CHECK_EQ(S.tpidr[i], 0x1000u + (unsigned)i);
        uint32_t own = 0;
        CHECK(hos_read_u32(S.tls[i] + 0x110, &own));
        CHECK_EQ(own, hs[i]);
        CHECK_EQ(S.fpcr_ctx[i], 1u << 24);
#if defined(__aarch64__)
        CHECK_EQ(S.fpcr_seen[i], 1u << 24);
#endif
        for (int k = 0; k < i; k++)
            CHECK(S.tls[i] != S.tls[k]);
        CHECK_EQ(rl_vm_query(&hos.vm, S.tls[i]).tag & 0xFF, MS_THREAD_LOCAL & 0xFF);
    }
#if defined(__aarch64__)
    CHECK_EQ(rl_host_get_fpcr(), 1u << 24);
#endif
    rl_msr_fpcr(c, 0);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_PRIORITY, 0, hs[0], 0, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 44);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_PRIORITY, hs[0], 30, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_PRIORITY, 0, hs[0], 0, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 30);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_PRIORITY, hs[0], 10, 0, 0, 0, 0), KR_INVALID_PRIORITY);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_PRIORITY, 0, HOS_CUR_THREAD, 0, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 44);
    CHECK_EQ(t_svc(c, SVC_GET_CURRENT_PROCESSOR_NUMBER, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, 2, 0x6, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_GET_CURRENT_PROCESSOR_NUMBER, 0, 0, 0, 0, 0, 0), 2);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_CORE_MASK, 0, 0, HOS_CUR_THREAD, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 2);
    CHECK_EQ(c->x[2], 0x6);
    CHECK_EQ(t_svc(c, SVC_SET_THREAD_CORE_MASK, HOS_CUR_THREAD, 3, 0x8, 0, 0, 0), KR_INVALID_CPU_CORE);
    CHECK_EQ(t_svc(c, SVC_CREATE_THREAD, 0, 0x8000100, 0, heap, 44, 5), KR_INVALID_CPU_CORE);
    CHECK_EQ(t_svc(c, SVC_CREATE_THREAD, 0, 0x8000100, 0, heap, 64, 0), KR_INVALID_PRIORITY);
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_ID, 0, hs[1], 0, 0, 0, 0), 0);
    uint64_t id1 = c->x[1];
    CHECK_EQ(t_svc(c, SVC_GET_THREAD_ID, 0, hs[2], 0, 0, 0, 0), 0);
    CHECK(id1 != c->x[1]);
    CHECK_EQ(t_svc(c, SVC_GET_PROCESS_ID, 0, HOS_CUR_PROCESS, 0, 0, 0, 0), 0);
    CHECK(c->x[1] != 0);
}

TEST(exit_thread)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    uint32_t th = spawn(c, 0x8000200, 0, heap);
    CHECK_EQ(start(c, th), 0);
    CHECK_EQ(join(c, heap, th), 0);
    CHECK_EQ(S.done, 1);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 24, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], hos.cfg.max_threads - 1);
}

TEST(wait_for_address)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    *word(S.arb) = 0;
    uint32_t hs[3];
    for (int i = 0; i < 3; i++) {
        hs[i] = spawn(c, 0x8000400, i, heap);
        CHECK_EQ(start(c, hs[i]), 0);
    }
    T_WAIT_UNTIL(arb_waiter_count() == 3);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 0, 0, 1, 0, 0), 0);
    wait_counter(1);
    t_sleep(20000000);
    CHECK_EQ(__atomic_load_n(word(S.counter), __ATOMIC_SEQ_CST), 1);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 1, 5, 1, 0, 0), KR_INVALID_STATE);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 1, 0, 1, 0, 0), 0);
    CHECK_EQ(*word(S.arb), 1);
    CHECK_EQ(t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 0, 0, -1, 0, 0), 0);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(join(c, heap, hs[i]), 0);
    CHECK_EQ(*word(S.counter), 3);
    *word(S.arb) = 7;
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 2, 7, 10000000, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 2, 8, 10000000, 0, 0), KR_INVALID_STATE);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 1, 9, 0, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(*word(S.arb), 6);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 0, 1, 0, 0, 0), KR_INVALID_STATE);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 3, 1, 0, 0, 0), KR_INVALID_ENUM_VALUE);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb + 2, 0, 1, 0, 0, 0), KR_INVALID_ADDRESS);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, hos.lay.heap_start + 0x400000, 0, 1, 0, 0, 0), KR_INVALID_MEM_STATE);
}

/** @brief The K lines of the timeline at path with the given kind: how many, and the last one's what and span. */
static int tline_blocks(const char *path, const char *kind, unsigned long long *what, long long *span)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[256], k[16];
    int n = 0;
    long tid;
    long long lo, mid, hi;
    unsigned long long id, w;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "K %ld %lld %lld %lld %llu %15s %llx", &tid, &lo, &mid, &hi, &id, k, &w) == 7 &&
            !strcmp(k, kind)) {
            n++;
            *what = w;
            *span = hi - lo;
        }
    fclose(f);
    return n;
}

TEST(a_timeline_records_each_guest_kernel_block_with_its_kind_and_address)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "tline-block-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    nvn_vk_tline_open(path);
    *word(S.arb) = 7;
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 2, 7, 10000000, 0, 0), KR_TIMED_OUT);
    uint32_t me = self_handle();
    mutex_lock(c, S.mutex, me);
    CHECK_EQ(t_svc(c, SVC_WAIT_PROCESS_WIDE_KEY_ATOMIC, S.mutex, S.cv, me, 10000000, 0, 0), KR_TIMED_OUT);
    nvn_vk_tline_open(NULL);
    unsigned long long what = 0;
    long long span = 0;
    CHECK_EQ(tline_blocks(path, "arbiter", &what, &span), 1);
    CHECK_EQ(what, (unsigned long long)S.arb);
    CHECK(span >= 10000000);
    CHECK_EQ(tline_blocks(path, "condvar", &what, &span), 1);
    CHECK_EQ(what, (unsigned long long)S.mutex);
    CHECK(span >= 10000000);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    char line[512], expected[96];
    snprintf(expected, sizeof expected, " condvar %llx cv=%llx timeout", (unsigned long long)S.mutex,
             (unsigned long long)S.cv);
    bool found = false;
    while (fgets(line, sizeof line, f))
        if (strstr(line, expected))
            found = true;
    fclose(f);
    CHECK(found);
    remove(path);
}

static void ping_pong(rl_ctx *c, uint64_t heap, int rounds, uint64_t *wakes)
{
    *wakes = UINT64_MAX;
    S.iters = rounds;
    *word(S.arb) = 0;
    uint64_t stack = heap + 0x100000;
    CHECK_EQ(t_svc(c, SVC_CREATE_THREAD, 0, 0x8000600, 0, stack, 44, 1), 0);
    uint32_t h = (uint32_t)c->x[1];
    CHECK_EQ(start(c, h), 0);
    uint64_t w0 = hos_host_wakes();
    for (int k = 0; k < rounds; k++) {
        uint32_t want = 2u * (uint32_t)k + 2;
        __atomic_store_n(word(S.arb), want - 1, __ATOMIC_RELEASE);
        t_svc(c, SVC_SIGNAL_TO_ADDRESS, S.arb, 0, 0, 1, 0, 0);
        while (__atomic_load_n(word(S.arb), __ATOMIC_ACQUIRE) < want)
            t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 0, want, (uint64_t)-1, 0, 0);
    }
    uint64_t n = hos_host_wakes() - w0;
    CHECK_EQ(join(c, heap, h), 0);
    CHECK_EQ(*word(S.arb), 2u * (uint32_t)rounds);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
    *wakes = n;
}

TEST(park_ping_pong_wakes_a_spinning_thread_without_a_host_wake)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    hos.sched.park_spin_ns = 1000000000ull;
    hos.sched.park_spinners_max = 4;
    uint64_t wakes;
    ping_pong(c, heap, 2000, &wakes);
    CHECK(wakes < 200);
}

TEST(park_ping_pong_without_a_spin_sleeps_every_time)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    hos.sched.park_spin_ns = 0;
    uint64_t wakes;
    ping_pong(c, heap, 2000, &wakes);
    CHECK(wakes != UINT64_MAX && wakes >= 1000);
}

TEST(park_spin_ends_at_the_wait_deadline)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    hos.sched.park_spin_ns = 1000000000ull;
    hos.sched.park_spinners_max = 4;
    *word(S.arb) = 7;
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, S.arb, 2, 7, 2000000, 0, 0), KR_TIMED_OUT);
    uint64_t d = rl_clock_ns() - t0;
    CHECK(d >= 2000000 && d < 200000000);
}

TEST(park_spins_only_up_to_the_spinner_limit)
{
    uint64_t heap;
    rl_ctx *c = setup(&heap);
    hos.sched.park_spin_ns = 1000000000ull;
    hos.sched.park_spinners_max = 0;
    uint64_t wakes;
    ping_pong(c, heap, 500, &wakes);
    CHECK(wakes != UINT64_MAX && wakes >= 250);
}

static struct {
    int rounds;
    int ready;
    uint64_t count;
} L;

static void *lock_hammer(void *arg)
{
    (void)arg;
    __atomic_add_fetch(&L.ready, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&L.ready, __ATOMIC_SEQ_CST) < 4)
        ;
    for (int k = 0; k < L.rounds; k++) {
        hos_lock();
        uint64_t v = L.count;
        for (int i = 0; i < 50; i++)
            __asm__ volatile("" ::: "memory");
        L.count = v + 1;
        hos_unlock();
    }
    return NULL;
}

static void lock_contention(int rounds, bool hold, uint64_t *waits)
{
    L.rounds = rounds;
    L.ready = 0;
    L.count = 0;
    pthread_t th[4];
    uint64_t w0 = hos_lock_waits();
    if (hold)
        hos_lock();
    for (int i = 0; i < 4; i++)
        pthread_create(&th[i], NULL, lock_hammer, NULL);
    if (hold) {
        uint64_t limit = rl_clock_ns() + 10000ull * 1000000ull;
        while (hos_lock_waits() - w0 < 4 && rl_clock_ns() < limit)
            rl_sleep_ns(100000);
        hos_unlock();
    }
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    *waits = hos_lock_waits() - w0;
    CHECK_EQ(L.count, 4u * (uint64_t)rounds);
}

TEST(kernel_lock_spins_before_it_sleeps)
{
    uint64_t heap, spun, slept;
    setup(&heap);
    hos.sched.park_spinners_max = 0;
    lock_contention(20000, true, &slept);
    CHECK(slept >= 4);
    if (rl_os_cpu_count() >= 6) {
        hos.sched.park_spinners_max = 0;
        lock_contention(20000, false, &slept);
        hos.sched.park_spinners_max = 4;
        lock_contention(20000, false, &spun);
        if (slept >= 400)
            CHECK(spun * 4 < slept);
    }
}

TEST(wait_for_address_64bit_on_the_switch2)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    rl_hos_switch2_config(&cfg);
    rl_ctx *c = t_boot(&cfg);
    uint64_t heap = t_heap(c, 0x200000), w = heap + 0x500;
    rl_st64(t_mem(), w, 0x1234567800000007ull);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, w, 3, 0x1234567800000007ull, 1000000, 0, 0), KR_TIMED_OUT);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, w, 3, 7, 1000000, 0, 0), KR_INVALID_STATE);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, w + 4, 3, 7, 0, 0, 0), KR_INVALID_ADDRESS);
    CHECK_EQ(t_svc(c, SVC_WAIT_FOR_ADDRESS, w, 4, 7, 0, 0, 0), KR_INVALID_ENUM_VALUE);
}

TEST(system_tick_and_debug)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t t0 = rl_clock_ns();
    t_svc(c, SVC_GET_SYSTEM_TICK, 0, 0, 0, 0, 0, 0);
    uint64_t a = c->x[0];
    rl_sleep_ns(10000000);
    t_svc(c, SVC_GET_SYSTEM_TICK, 0, 0, 0, 0, 0, 0);
    uint64_t d = c->x[0] - a;
    uint64_t t1 = rl_clock_ns();
    CHECK(d >= 192000);
    CHECK(d <= (t1 - t0) * 19200000ull / 1000000000ull + 1);
    CHECK_EQ(rl_mrs_cntfrq_el0(), 19200000);
    uint64_t heap = t_heap(c, 0x200000);
    memcpy(t_mem() + heap, "hello from the guest\n", 21);
    CHECK_EQ(t_svc(c, SVC_OUTPUT_DEBUG_STRING, heap, 21, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_BREAK, 0x80000000u, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc_rc, RL_OK);
}

TEST(svc_break_and_exit_pend)
{
    rl_ctx *c = t_boot(NULL);
    t_svc(c, SVC_BREAK, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(t_svc_rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
    t_svc(c, SVC_EXIT_PROCESS, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(t_svc_rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0);
}

TEST(unknown_svc)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(t_svc(c, 0x7F, 0, 0, 0, 0, 0, 0), KR_NOT_IMPLEMENTED);
    CHECK_EQ(t_svc_rc, RL_OK);
    CHECK_EQ(t_svc(c, 0x7F, 0, 0, 0, 0, 0, 0), KR_NOT_IMPLEMENTED);
    rl_cfg()->strict = true;
    t_svc(c, 0x7E, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(t_svc_rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(exclusive_monitor_cleared_by_svc)
{
    rl_ctx *c = t_boot(NULL);
    c->excl.size = 4;
    t_svc(c, SVC_GET_SYSTEM_TICK, 0, 0, 0, 0, 0, 0);
    CHECK_EQ(c->excl.size, 0);
}

TEST(handle_table)
{
    rl_ctx *c = t_boot(NULL);
    uint32_t hs[2 * 200];
    for (int i = 0; i < 200; i++) {
        CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
        hs[2 * i] = (uint32_t)c->x[1];
        hs[2 * i + 1] = (uint32_t)c->x[2];
    }
    uint32_t base = hos_handle_count();
    for (int i = 0; i < 400; i++)
        CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, hs[i], 0, 0, 0, 0, 0), 0);
    CHECK_EQ(hos_handle_count(), base - 400);
    CHECK_EQ(t_svc(c, SVC_CREATE_EVENT, 0, 0, 0, 0, 0, 0), 0);
    CHECK((uint32_t)c->x[1] != hs[0]);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, hs[0], 0, 0, 0, 0, 0), KR_INVALID_HANDLE);
}

/** @brief A lifted-style function that calls a missing guest function through the dispatch table. */
static uint64_t call_missing(rl_ctx *c, uint8_t *mem)
{
    c->pc = 0x9000000;
    return rl_lookup(c, 0x9000000)(c, mem);
}

TEST(dispatch_miss_reports)
{
    rl_ctx *c = t_boot(NULL);
    static const uint64_t addrs[] = { 0x8000000 };
    static rl_fn const fns[] = { call_missing };
    t_guest_fns(addrs, fns, 1);
    CHECK_EQ(rl_call_guest(c, t_mem(), 0x8000000), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}
