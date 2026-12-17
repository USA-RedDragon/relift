/** Own-source Linux boundary microbenchmark; compile in place of test_linux.c. */
#include "../test_linux.c"
#include "arch.h"
#include <stdio.h>
#include <time.h>

#if defined(RL_TEST_THREAD_READS)
static unsigned thread_reads;
struct rl_thread *__real_rl_thread_current(void);
struct rl_thread *__wrap_rl_thread_current(void);
struct rl_thread *__wrap_rl_thread_current(void)
{
    thread_reads++;
    return __real_rl_thread_current();
}

TEST(signal_scans_read_the_current_thread_once)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t flags = 0;
    thread_reads = 0;
    CHECK(!lx_signal_ready());
    CHECK_EQ(thread_reads, 1);
    thread_reads = 0;
    CHECK_EQ(lx_signal_peek(&flags), 0);
    CHECK_EQ(thread_reads, 1);
    thread_reads = 0;
    CHECK_EQ(lx_signal_deliver(c, rl_mem_base()), RL_OK);
    /* One access for resume_bias, one for the queue scan. */
    CHECK_EQ(thread_reads, 2);
}
#endif

TEST(signal_scans_cover_every_slot_and_keep_mask_and_priority_rules)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    lx_thread *t = lx_cur();
    for (int sig = 1; sig <= L_NSIG; sig++) {
        uint64_t flags = 0;
        uint64_t mask = 1ull << (sig - 1);
        lx.sig[sig].handler = 0x400000;
        lx.sig[sig].flags = (uint64_t)sig;
        __atomic_store_n(&t->pending[sig].queued, true, __ATOMIC_RELEASE);
        CHECK(lx_signal_ready());
        CHECK_EQ(lx_signal_peek(&flags), 1);
        CHECK_EQ(flags, (uint64_t)sig);
        t->blocked = mask;
        bool unblocked = sig == L_SIGKILL || sig == L_SIGSTOP;
        CHECK_EQ(lx_signal_ready(), unblocked);
        CHECK_EQ(lx_signal_peek(&flags), unblocked);
        t->blocked = 0;
        if (sig > 1) {
            __atomic_store_n(&t->pending[1].queued, true, __ATOMIC_RELEASE);
            lx.sig[1].handler = 0x400000;
            lx.sig[1].flags = 1;
            CHECK_EQ(lx_signal_peek(&flags), 1);
            CHECK_EQ(flags, 1);
            t->blocked = 1;
            CHECK_EQ(lx_signal_peek(&flags), 1);
            CHECK_EQ(flags, (uint64_t)sig);
            t->blocked = 0;
            lx.sig[1].handler = L_SIG_IGN;
            CHECK(lx_signal_ready());
            CHECK_EQ(lx_signal_peek(&flags), 1);
            CHECK_EQ(flags, (uint64_t)sig);
            __atomic_store_n(&t->pending[1].queued, false, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&t->pending[sig].queued, false, __ATOMIC_RELEASE);
        CHECK(!lx_signal_ready());
        CHECK_EQ(lx_signal_peek(&flags), 0);
    }
}

static double cpu_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
        perror("clock_gettime");
        abort();
    }
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static uint64_t bench_target(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ++c->x[15];
}

TEST(runtime_cpu_baseline)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    const unsigned n = 1000000;
    uint64_t args[6] = {0};
    CHECK_EQ(sys(c, NR_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    c->x[15] = 0;
    volatile uint64_t sink = 0;
    for (unsigned round = 0; round < 5; round++) {
        double start = cpu_ns();
        for (unsigned i = 0; i < n; i++)
            sink += (uint64_t)sys(c, NR_getpid, 0, 0, 0, 0, 0, 0);
        printf("round=%u syscall_getpid_ns=%.3f\n", round, (cpu_ns() - start) / n);
        start = cpu_ns();
        for (unsigned i = 0; i < n; i++)
            sink += (uint64_t)lx_dispatch(c, mem, NR_getpid, args);
        printf("round=%u dispatch_getpid_ns=%.3f\n", round, (cpu_ns() - start) / n);
        start = cpu_ns();
        for (unsigned i = 0; i < n; i++)
            sink += (uint64_t)lx_signal_deliver(c, mem);
        printf("round=%u signal_empty_ns=%.3f\n", round, (cpu_ns() - start) / n);
        start = cpu_ns();
        for (unsigned i = 0; i < n; i++) {
            rl_st64(mem, 0x401000, i);
            __asm__ volatile("" ::: "memory");
            uint64_t v = rl_ld64(mem, 0x401000);
            __asm__ volatile("" : "+r"(v) :: "memory");
            sink += v;
        }
        printf("round=%u guest_store_load_ns=%.3f\n", round, (cpu_ns() - start) / n);
        rl_fn slots[1] = {bench_target};
        rl_fn *saved = c->disp_table;
        uint64_t lo = c->disp_lo, count = c->disp_count;
        c->disp_table = slots;
        c->disp_lo = 0x400000;
        c->disp_count = 1;
        start = cpu_ns();
        for (unsigned i = 0; i < n; i++) {
            uint64_t pc = 0x400000;
            __asm__ volatile("" : "+r"(pc));
            sink += rl_lookup(c, pc)(c, mem);
        }
        printf("round=%u hot_lookup_call_ns=%.3f\n", round, (cpu_ns() - start) / n);
        c->disp_table = saved;
        c->disp_lo = lo;
        c->disp_count = count;
    }
    uint64_t calls = 5ull * n;
    uint64_t expected = 5ull * (2ull * n * lx.pid + (uint64_t)n * (n - 1) / 2)
                        + calls * (calls + 1) / 2;
    CHECK_EQ(c->x[15], calls);
    CHECK_EQ(sink, expected);
}
