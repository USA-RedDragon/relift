/**
 * @file test_memops.c
 * @brief The memory routine overrides (docs/abi.md section 7.2): copy, overlap,
 * fill, the registers they leave alone, and the edges of the guest window.
 */
/* A store-exclusive calls this after its generation check and before its compare-and-swap (the window test). */
static void window_hook(void);
#define RL_EXCL_WINDOW_HOOK() window_hook()

#include "arm64.h"
#include "runner.h"
#include <stdbool.h>

#include <pthread.h>
#include <string.h>
#include <time.h>


#define CHECK_RET(call)               \
    do {                              \
        uint64_t want_ = c->x[30];    \
        CHECK_EQ(call, want_);        \
    } while (0)

static const rl_guest_desc mem_guest = {
    .name = "arm64-memops-test",
    .page_size = 0x4000,
    .address_bits = 40,
    .tick_hz = 1000000,
};

static _Alignas(16) uint8_t g_mem[0x2000];

static rl_ctx *boot(void)
{
    if (rl_core_init(&mem_guest, rl_arm64_cpu()) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    for (size_t i = 0; i < sizeof g_mem; i++)
        g_mem[i] = (uint8_t)(i * 7u + 3u);
    return t->ctx;
}

TEST(memmove_copies_every_size_and_alignment)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    for (uint64_t n = 0; n < 100; n++) {
        for (uint64_t d = 0; d < 9; d++) {
            for (uint64_t s = 0; s < 9; s++) {
                uint8_t want[0x2000];
                memcpy(want, g_mem, sizeof want);
                memcpy(want + 0x1000 + d, g_mem + 0x100 + s, n);
                c->x[0] = 0x1000 + d;
                c->x[1] = 0x100 + s;
                c->x[2] = n;
                c->x[30] = 0x77;
                CHECK_RET(rl_arm64_memmove(c, g_mem));
                CHECK(memcmp(want, g_mem, sizeof want) == 0);
                CHECK_EQ(c->x[0], 0x1000 + d);
                CHECK_EQ(c->x[30], 0x77);
            }
        }
    }
}

TEST(memmove_handles_overlap_both_ways)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t orig[0x2000];
    memcpy(orig, g_mem, sizeof orig);
    c->x[0] = 0x201;
    c->x[1] = 0x200;
    c->x[2] = 300;
    CHECK_RET(rl_arm64_memmove(c, g_mem));
    CHECK(memcmp(g_mem + 0x201, orig + 0x200, 300) == 0);
    memcpy(g_mem, orig, sizeof orig);
    c->x[0] = 0x200;
    c->x[1] = 0x201;
    CHECK_RET(rl_arm64_memmove(c, g_mem));
    CHECK(memcmp(g_mem + 0x200, orig + 0x201, 300) == 0);
}

TEST(memset_fills_with_the_low_byte)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t orig[sizeof g_mem];
    memcpy(orig, g_mem, sizeof orig);
    for (uint64_t n = 0; n < 70; n++) {
        memcpy(g_mem, orig, sizeof orig);
        c->x[0] = 0x400 + n % 5;
        c->x[1] = 0xabcdef5a1ull;
        c->x[2] = n;
        CHECK_RET(rl_arm64_memset(c, g_mem));
        CHECK_EQ(c->x[0], 0x400 + n % 5);
        for (uint64_t i = 0; i < n; i++)
            CHECK_EQ(g_mem[0x400 + n % 5 + i], 0xa1);
        CHECK_EQ(g_mem[0x400 + n % 5 + n], orig[0x400 + n % 5 + n]);
    }
}

static int vm_boot(rl_vm *vm, rl_ctx **c)
{
    if (rl_core_init(&mem_guest, rl_arm64_cpu()) != 0 || rl_vm_init(vm, 32, 0) != 0)
        return -1;
    rl_set_mem_base(vm->base);
    rl_fault_install(vm);
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return -1;
    rl_thread_bind(t);
    *c = t->ctx;
    return 0;
}

static bool faults_at(rl_ctx *c, rl_fn fn, uint64_t *addr)
{
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    bool faulted = false;
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        fn(c, rl_mem_base());
    } else {
        faulted = true;
        *addr = fc.fault.guest_addr;
    }
    rl_fault_disarm(prev);
    return faulted;
}

TEST(memmove_into_an_unmapped_page_faults_at_a_guest_address)
{
    rl_vm vm;
    rl_ctx *c;
    CHECK_EQ(vm_boot(&vm, &c), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 8 * hp, 2 * hp, RL_VM_RW, 0, RL_VM_FRESH), 0);
    c->x[0] = 8 * hp + 2 * hp - 32;
    c->x[1] = 8 * hp;
    c->x[2] = 64;
    uint64_t a = 0;
    CHECK(faults_at(c, rl_arm64_memmove, &a));
    CHECK(a >= 10 * hp && a < 11 * hp);
    c->x[0] = 8 * hp + 100;
    c->x[1] = 10 * hp + 8;
    c->x[2] = 16;
    CHECK(faults_at(c, rl_arm64_memmove, &a));
    CHECK(a >= 10 * hp && a < 11 * hp);
    c->x[0] = 10 * hp + 3;
    c->x[1] = 0x41;
    c->x[2] = 5;
    CHECK(faults_at(c, rl_arm64_memset, &a));
    CHECK(a >= 10 * hp && a < 11 * hp);
    c->x[0] = 8 * hp;
    c->x[1] = 0x41;
    c->x[2] = 2 * hp;
    CHECK(!faults_at(c, rl_arm64_memset, &a));
}

TEST(memmove_is_seen_by_the_exclusive_monitor_as_a_plain_store)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl m = { 0 };
    uint64_t v = rl_ldx(&m, g_mem, 0x800, 8, RL_ORD_PLAIN);
    uint64_t other = v ^ 0x0101010101010101ull;
    memcpy(g_mem + 0x900, &other, 8);
    c->x[0] = 0x800;
    c->x[1] = 0x900;
    c->x[2] = 8;
    CHECK_RET(rl_arm64_memmove(c, g_mem));
    CHECK_EQ(rl_stx(&m, g_mem, 0x800, 8, 5, RL_ORD_PLAIN), 1);
    v = rl_ldx(&m, g_mem, 0x800, 8, RL_ORD_PLAIN);
    memcpy(g_mem + 0x900, &v, 8);
    CHECK_RET(rl_arm64_memmove(c, g_mem));
    CHECK_EQ(rl_stx(&m, g_mem, 0x800, 8, 5, RL_ORD_PLAIN), 0);
    CHECK_EQ(rl_ld64(g_mem, 0x800), 5);
}

TEST(a_store_exclusive_fails_after_another_exclusive_store_returned_the_value)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 }, b = { 0 };
    uint64_t v = rl_ldx(&a, g_mem, 0x800, 8, RL_ORD_SC);
    /* Another thread pops (v -> 7) and pushes back (7 -> v) with exclusive pairs: the value is v again. */
    rl_ldx(&b, g_mem, 0x800, 8, RL_ORD_SC);
    CHECK_EQ(rl_stx(&b, g_mem, 0x800, 8, 7, RL_ORD_SC), 0);
    rl_ldx(&b, g_mem, 0x800, 8, RL_ORD_SC);
    CHECK_EQ(rl_stx(&b, g_mem, 0x800, 8, v, RL_ORD_SC), 0);
    CHECK_EQ(rl_ld64(g_mem, 0x800), v);
    /* The first thread's reservation was lost, as on hardware, though the value matches. */
    CHECK_EQ(rl_stx(&a, g_mem, 0x800, 8, 5, RL_ORD_SC), 1);
    CHECK_EQ(rl_ld64(g_mem, 0x800), v);
}

TEST(exclusive_stores_of_every_size_fail_after_another_exclusive_pair_restored_the_value)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    for (unsigned size = 1; size <= 8; size *= 2) {
        uint64_t at = 0x840 + size * 16;
        rl_excl a = { 0 }, b = { 0 };
        uint64_t v = rl_ldx(&a, g_mem, at, size, RL_ORD_PLAIN);
        rl_ldx(&b, g_mem, at, size, RL_ORD_PLAIN);
        CHECK_EQ(rl_stx(&b, g_mem, at, size, 1, RL_ORD_PLAIN), 0);
        rl_ldx(&b, g_mem, at, size, RL_ORD_SC);
        CHECK_EQ(rl_stx(&b, g_mem, at, size, v, RL_ORD_SC), 0);
        CHECK_EQ(rl_stx(&a, g_mem, at, size, 9, RL_ORD_SC), 1);
        /* Without interference the same pair succeeds. */
        rl_ldx(&a, g_mem, at, size, RL_ORD_SC);
        CHECK_EQ(rl_stx(&a, g_mem, at, size, 9, RL_ORD_SC), 0);
    }
}

TEST(a_pair_store_exclusive_fails_after_another_pair_restored_the_value)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 }, b = { 0 };
    uint64_t ahi, bhi;
    uint64_t lo = rl_ldxp64(&a, g_mem, 0x900, &ahi, RL_ORD_SC);
    rl_ldxp64(&b, g_mem, 0x900, &bhi, RL_ORD_SC);
    CHECK_EQ(rl_stxp64(&b, g_mem, 0x900, 1, 2, RL_ORD_SC), 0);
    rl_ldxp64(&b, g_mem, 0x900, &bhi, RL_ORD_SC);
    CHECK_EQ(rl_stxp64(&b, g_mem, 0x900, lo, ahi, RL_ORD_SC), 0);
    CHECK_EQ(rl_stxp64(&a, g_mem, 0x900, 5, 6, RL_ORD_SC), 1);
}

TEST(idle_exclusive_slots_do_not_advance_but_live_reservations_still_fail)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint64_t a = 0x1100, b = 0x1110;
    uint32_t idle = rl_excl_gen_of(a);
    rl_atomic(g_mem, a, 8, RL_AT_ADD, 1, RL_ORD_SC);
    rl_cas(g_mem, a, 8, 1, 2, RL_ORD_SC);
    rl_stlr(g_mem, a, 8, 3);
    CHECK_EQ(rl_excl_gen_of(a), idle);

    rl_excl monitor = {0};
    rl_ldx(&monitor, g_mem, a, 8, RL_ORD_SC);
    rl_atomic(g_mem, a, 8, RL_AT_ADD, 1, RL_ORD_SC);
    rl_atomic(g_mem, a, 8, RL_AT_ADD, UINT64_MAX, RL_ORD_SC);
    CHECK_EQ(rl_stx(&monitor, g_mem, a, 8, 4, RL_ORD_SC), 1);
    idle = rl_excl_gen_of(a);
    rl_stlr(g_mem, a, 8, 3);
    CHECK_EQ(rl_excl_gen_of(a), idle);

    rl_ldx(&monitor, g_mem, a, 8, RL_ORD_SC);
    rl_ldx(&monitor, g_mem, a + 8, 8, RL_ORD_SC);
    rl_ldx(&monitor, g_mem, b, 8, RL_ORD_SC);
    rl_stlr(g_mem, a, 8, 3);
    CHECK_EQ(rl_excl_gen_of(a), idle);
    uint32_t live = rl_excl_gen_of(b);
    rl_stlr(g_mem, b, 8, 3);
    CHECK(rl_excl_gen_of(b) != live);
    rl_clrex(&monitor);
    live = rl_excl_gen_of(b);
    rl_stlr(g_mem, b, 8, 3);
    CHECK_EQ(rl_excl_gen_of(b), live);

    struct rl_thread *t = rl_thread_alloc();
    CHECK(t);
    rl_ldx(&t->ctx->excl, g_mem, b, 8, RL_ORD_SC);
    rl_thread_free(t);
    rl_stlr(g_mem, b, 8, 3);
    CHECK_EQ(rl_excl_gen_of(b), live);
}

enum { OPEN_ABA_ADDR = 0x1200, OPEN_ABA_ROUNDS = 20000 };
struct open_aba_gate {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool ready;
};

static void *open_aba_writer(void *arg)
{
    struct open_aba_gate *gate = arg;
    for (unsigned i = 0; i < OPEN_ABA_ROUNDS; i++) {
        pthread_mutex_lock(&gate->lock);
        while (!gate->ready)
            pthread_cond_wait(&gate->changed, &gate->lock);
        rl_atomic(g_mem, OPEN_ABA_ADDR, 8, RL_AT_ADD, 1, RL_ORD_PLAIN);
        rl_atomic(g_mem, OPEN_ABA_ADDR, 8, RL_AT_ADD, UINT64_MAX, RL_ORD_PLAIN);
        gate->ready = false;
        pthread_cond_signal(&gate->changed);
        pthread_mutex_unlock(&gate->lock);
    }
    return NULL;
}

TEST(exclusive_monitor_rejects_an_aba_from_a_concurrent_atomic_writer)
{
    CHECK(boot());
    rl_st64(g_mem, OPEN_ABA_ADDR, 100);
    struct open_aba_gate gate = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };
    pthread_t writer;
    CHECK_EQ(pthread_create(&writer, NULL, open_aba_writer, &gate), 0);
    rl_excl monitor = {0};
    unsigned accepted = 0;
    for (unsigned i = 0; i < OPEN_ABA_ROUNDS; i++) {
        uint64_t value = rl_ldx(&monitor, g_mem, OPEN_ABA_ADDR, 8, RL_ORD_PLAIN);
        pthread_mutex_lock(&gate.lock);
        gate.ready = true;
        pthread_cond_signal(&gate.changed);
        while (gate.ready)
            pthread_cond_wait(&gate.changed, &gate.lock);
        pthread_mutex_unlock(&gate.lock);
        accepted += rl_stx(&monitor, g_mem, OPEN_ABA_ADDR, 8, value, RL_ORD_PLAIN) == 0;
    }
    CHECK_EQ(pthread_join(writer, NULL), 0);
    CHECK_EQ(pthread_cond_destroy(&gate.changed), 0);
    CHECK_EQ(pthread_mutex_destroy(&gate.lock), 0);
    CHECK_EQ(accepted, 0);
    CHECK_EQ(rl_ld64(g_mem, OPEN_ABA_ADDR), 100);
}

TEST(a_release_store_or_atomic_to_the_granule_fails_the_store_exclusive)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 };
    /* A lock released with STLR to the value the load-exclusive saw (the unlock after a lock). */
    uint64_t v = rl_ldx(&a, g_mem, 0xa00, 4, RL_ORD_SC);
    rl_stlr(g_mem, 0xa00, 4, v ^ 1);
    rl_stlr(g_mem, 0xa00, 4, v);
    CHECK_EQ(rl_stx(&a, g_mem, 0xa00, 4, 3, RL_ORD_SC), 1);
    /* The same through an atomic add and back. */
    v = rl_ldx(&a, g_mem, 0xa10, 8, RL_ORD_SC);
    rl_atomic(g_mem, 0xa10, 8, RL_AT_ADD, 1, RL_ORD_SC);
    rl_atomic(g_mem, 0xa10, 8, RL_AT_ADD, (uint64_t)-1, RL_ORD_SC);
    CHECK_EQ(rl_stx(&a, g_mem, 0xa10, 8, 3, RL_ORD_SC), 1);
}

TEST(clrex_opens_the_monitor_and_a_hash_collision_only_fails_a_store)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 };
    rl_ldx(&a, g_mem, 0xb00, 8, RL_ORD_SC);
    rl_clrex(&a);
    CHECK_EQ(rl_stx(&a, g_mem, 0xb00, 8, 1, RL_ORD_SC), 1);
    /* Two granules that share a counter: a write to one fails the other's store (allowed), never passes it. */
    uint64_t other = 0xb00 + (uint64_t)RL_EXCL_GENS * 16;
    CHECK(rl_excl_slot(other) == rl_excl_slot(0xb00));
    rl_ldx(&a, g_mem, 0xb00, 8, RL_ORD_SC);
    rl_stlr(g_mem, other, 8, 1);
    CHECK_EQ(rl_stx(&a, g_mem, 0xb00, 8, 1, RL_ORD_SC), 1);
}

TEST(a_plain_store_to_a_monitored_granule_is_not_seen_by_the_store_exclusive)
{
    /* Documents a gap on purpose: lifted plain stores do not bump the generation counter, so a store-exclusive
     * whose granule was written by plain stores that restore the loaded value succeeds (hardware would fail it).
     * Plain stores that leave another value still fail it through the value compare. If a later change makes the
     * monitor see plain stores, flip the first check and say so in the commit. */
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 };
    uint64_t v = rl_ldx(&a, g_mem, 0xc00, 8, RL_ORD_SC);
    rl_st64(g_mem, 0xc00, v ^ 1);
    rl_st64(g_mem, 0xc00, v);
    CHECK_EQ(rl_stx(&a, g_mem, 0xc00, 8, 5, RL_ORD_SC), 0);
    v = rl_ldx(&a, g_mem, 0xc10, 8, RL_ORD_SC);
    rl_st64(g_mem, 0xc10, v ^ 1);
    CHECK_EQ(rl_stx(&a, g_mem, 0xc10, 8, 5, RL_ORD_SC), 1);
}

/* The window test: another thread's pop and push back of the same word, run while a store-exclusive is between its
 * generation check and its swap. */
static volatile int g_window_armed;
static volatile int g_other_done;
static volatile int g_done_at_hook_end;
static uint64_t g_window_value;

static void *other_pop_and_push_back(void *arg)
{
    (void)arg;
    rl_excl b = { 0 };
    rl_ldx(&b, g_mem, 0xd00, 8, RL_ORD_SC);
    (void)rl_stx(&b, g_mem, 0xd00, 8, 7, RL_ORD_SC);
    rl_ldx(&b, g_mem, 0xd00, 8, RL_ORD_SC);
    (void)rl_stx(&b, g_mem, 0xd00, 8, g_window_value, RL_ORD_SC);
    __atomic_store_n(&g_other_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static pthread_t g_other;

static void window_hook(void)
{
    if (!g_window_armed)
        return;
    g_window_armed = 0;
    CHECK_EQ(pthread_create(&g_other, NULL, other_pop_and_push_back, NULL), 0);
    for (int i = 0; i < 200 && !__atomic_load_n(&g_other_done, __ATOMIC_SEQ_CST); i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    g_done_at_hook_end = __atomic_load_n(&g_other_done, __ATOMIC_SEQ_CST);
}

TEST(a_store_exclusive_is_not_overtaken_by_a_pop_and_push_back_in_its_window)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_excl a = { 0 };
    g_window_value = rl_ld64(g_mem, 0xd00);
    g_other_done = 0;
    g_done_at_hook_end = 0;
    rl_ldx(&a, g_mem, 0xd00, 8, RL_ORD_SC);
    g_window_armed = 1;
    uint32_t status = rl_stx(&a, g_mem, 0xd00, 8, 5, RL_ORD_SC);
    CHECK_EQ(pthread_join(g_other, NULL), 0);
    /* Another thread's pair that ran entirely inside this store's window, and then this store's success, is the
     * ABA the hardware monitor does not allow: the store must either fail or finish before the other pair starts. */
    CHECK(status == 1 || !g_done_at_hook_end);
    g_mem[0xd00] = 0;
}

/* The lock-bit test: release stores (which bump the granule's counter) racing store-exclusives on one granule. */
enum { LOCKBIT_ADDR = 0xe00, LOCKBIT_ROUNDS = 400000 };
static volatile int g_lockbit_done;

static void *lockbit_bumper(void *arg)
{
    (void)arg;
    for (int i = 0; i < LOCKBIT_ROUNDS; i++)
        rl_stlr(g_mem, LOCKBIT_ADDR + 8, 8, (uint64_t)i);
    __atomic_fetch_add(&g_lockbit_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *lockbit_exclusive(void *arg)
{
    (void)arg;
    rl_excl m = { 0 };
    for (int i = 0; i < LOCKBIT_ROUNDS; i++) {
        uint64_t v = rl_ldx(&m, g_mem, LOCKBIT_ADDR, 8, RL_ORD_SC);
        (void)rl_stx(&m, g_mem, LOCKBIT_ADDR, 8, v + 1, RL_ORD_SC);
    }
    __atomic_fetch_add(&g_lockbit_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

TEST(release_stores_racing_store_exclusives_never_leave_the_granule_locked)
{
    /* A counter bump that is a load and a store can read the counter before a store-exclusive locks it and write
     * it back, odd, after the unlock: the lock bit then stays set with no holder and every later store-exclusive
     * to the granule spins forever (a guest critical section that never leaves). */
    rl_ctx *c = boot();
    CHECK(c != NULL);
    g_lockbit_done = 0;
    pthread_t t[4];
    for (int i = 0; i < 4; i++)
        CHECK_EQ(pthread_create(&t[i], NULL, i & 1 ? lockbit_exclusive : lockbit_bumper, NULL), 0);
    for (int i = 0; i < 1000 && __atomic_load_n(&g_lockbit_done, __ATOMIC_SEQ_CST) < 4; i++) {
        struct timespec ts = { 0, 10000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(__atomic_load_n(&g_lockbit_done, __ATOMIC_SEQ_CST), 4);
    if (g_lockbit_done < 4)
        return;
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    CHECK_EQ(__atomic_load_n(rl_excl_slot(LOCKBIT_ADDR), __ATOMIC_SEQ_CST) & 1u, 0u);
}

/* The mixed stress test: on one granule, threads add through load/store-exclusive pairs, threads add with atomic
 * adds (LDADD), and threads release-store a word of their own in the granule; every exclusive add and atomic add
 * must land exactly once and no thread may hang. */
enum { MIX_ADDR = 0xf00, MIX_EXCL = 3, MIX_ATOMIC = 2, MIX_STLR = 2, MIX_SECONDS = 10 };
static volatile int g_mix_stop;
static long g_mix_adds[MIX_EXCL + MIX_ATOMIC];
static volatile int g_mix_finished;

static void *mix_excl(void *arg)
{
    long id = (long)arg, n = 0;
    rl_excl m = { 0 };
    while (!__atomic_load_n(&g_mix_stop, __ATOMIC_RELAXED)) {
        uint64_t v = rl_ldx(&m, g_mem, MIX_ADDR, 8, RL_ORD_SC);
        if (rl_stx(&m, g_mem, MIX_ADDR, 8, v + 1, RL_ORD_SC) == 0)
            n++;
    }
    g_mix_adds[id] = n;
    __atomic_fetch_add(&g_mix_finished, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *mix_atomic(void *arg)
{
    long id = (long)arg, n = 0;
    while (!__atomic_load_n(&g_mix_stop, __ATOMIC_RELAXED)) {
        rl_atomic(g_mem, MIX_ADDR, 8, RL_AT_ADD, 1, RL_ORD_SC);
        n++;
    }
    g_mix_adds[id] = n;
    __atomic_fetch_add(&g_mix_finished, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *mix_stlr(void *arg)
{
    long id = (long)arg;
    uint64_t i = 0;
    while (!__atomic_load_n(&g_mix_stop, __ATOMIC_RELAXED))
        rl_stlr(g_mem, MIX_ADDR + 8, 4, (uint32_t)(i++ * 2 + (uint64_t)id));
    __atomic_fetch_add(&g_mix_finished, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

TEST(exclusive_pairs_atomics_and_release_stores_on_one_granule_count_exactly)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_st64(g_mem, MIX_ADDR, 0);
    g_mix_stop = 0;
    g_mix_finished = 0;
    enum { N = MIX_EXCL + MIX_ATOMIC + MIX_STLR };
    pthread_t t[N];
    for (long i = 0; i < N; i++)
        CHECK_EQ(pthread_create(&t[i], NULL, i < MIX_EXCL ? mix_excl : i < MIX_EXCL + MIX_ATOMIC ? mix_atomic : mix_stlr,
                                (void *)i), 0);
    struct timespec run = { MIX_SECONDS, 0 };
    nanosleep(&run, NULL);
    __atomic_store_n(&g_mix_stop, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 300 && __atomic_load_n(&g_mix_finished, __ATOMIC_SEQ_CST) < N; i++) {
        struct timespec ts = { 0, 10000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(__atomic_load_n(&g_mix_finished, __ATOMIC_SEQ_CST), N);
    if (g_mix_finished < N)
        return;
    long want = 0;
    for (int i = 0; i < N; i++)
        pthread_join(t[i], NULL);
    for (int i = 0; i < MIX_EXCL + MIX_ATOMIC; i++) {
        CHECK(g_mix_adds[i] > 0);
        want += g_mix_adds[i];
    }
    CHECK_EQ(rl_ld64(g_mem, MIX_ADDR), (uint64_t)want);
    CHECK_EQ(__atomic_load_n(rl_excl_slot(MIX_ADDR), __ATOMIC_SEQ_CST) & 1u, 0u);
}
