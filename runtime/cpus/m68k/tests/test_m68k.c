/**
 * @file test_m68k.c
 * @brief The 68000 CPU layer over the core and the device scheduler with a
 * synthetic machine (an interrupt level, a vector answer, a timer) that is no
 * real computer: context layout, SR helpers, the scheduler mask of each
 * interrupt mask, interrupt entry through the entry blocks with autovectors
 * and device vectors, the level 7 edge, the redirect path, exceptions the
 * machine raises, the retake of an exception site, STOP, RESET, TAS and the
 * stop reports, and the SCC68070's 32-bit names (entry blocks, exception
 * sites, the popped PC, the halt address), and the MC68008's 20-bit ones. This binary links the core and the
 * 68000 layer only.
 */
#define RL_CODE_WINDOWS 1
#include "runner.h"
#include "m68k.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "m68k-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = 7670454,
};

static struct {
    uint32_t answer;
    uint32_t acked[8];
    int acks;
    int resets;
    rl_sched *sched;
} mc;

static uint32_t mc_ack(void *o, uint32_t level)
{
    (void)o;
    mc.acked[mc.acks++ & 7] = level;
    return mc.answer;
}

static void mc_reset(void *o)
{
    (void)o;
    mc.resets++;
}

static const rl_m68k_ints ints = {.ack = mc_ack, .reset = mc_reset};
static const rl_m68k_ints bare = {0};

static uint8_t *ram;

/** @brief What the entry blocks saw. */
static struct {
    int runs;
    uint32_t vector;
    uint32_t ret;
    uint8_t level;
    uint32_t rewrite_to;
    int landed;
    int sites;
} hs;

static void put32(uint32_t a, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        ram[(a + (uint32_t)i) & 0xFFFFFFu] = (uint8_t)(v >> (24 - 8 * i));
}

/** @brief An entry block as lifted code behaves, then the handler's RTE: stacks SR and ret, sets the mask, charges 44 clocks, pops. */
static uint64_t entry(rl_ctx *c, uint8_t *mem, uint32_t vector)
{
    (void)mem;
    hs.runs++;
    hs.vector = vector;
    hs.ret = c->ret;
    hs.level = c->level;
    c->isp -= 6u;
    put32(c->isp + 2u, hs.rewrite_to ? hs.rewrite_to : c->ret);
    c->sr |= RL_M68K_SR_S;
    c->ipl = c->level;
    c->time.budget -= 44;
    c->isp += 6u;
    return RL_OK;
}

static uint64_t entry_auto4(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 28); }
static uint64_t entry_auto7(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 31); }
static uint64_t entry_v64(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 64); }
static uint64_t entry_chk(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 6); }

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.landed++;
    c->d1 = 77;
    return RL_OK;
}

static uint64_t site1(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.sites++;
    c->d2 = 0x51;
    put32(c->isp - 4u, 0x3000);
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x3000, 2, 0, task},
    {RL_M68K_SITE(0x3000, 1), 2, 0, site1},
    {RL_M68K_ENTRY + 6, 1, 0, entry_chk},
    {RL_M68K_ENTRY + 28, 1, 0, entry_auto4},
    {RL_M68K_ENTRY + 31, 1, 0, entry_auto7},
    {RL_M68K_ENTRY + 64, 1, 0, entry_v64},
};

#define HI 0x80000100u

static uint64_t task_hi(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.landed++;
    c->d1 = 70;
    return RL_OK;
}

static uint64_t site1_hi(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.sites++;
    c->d2 = 0x70;
    put32(c->isp - 4u, HI);
    return RL_OK;
}

static uint64_t xsite0_hi(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.sites += 10;
    c->d3 = 0x71;
    put32(c->isp - 4u, HI);
    return RL_OK;
}

static const rl_fn_entry fns_070[] = {
    {HI, 2, 0, task_hi},
    {RL_M68070_SITE(HI, 1), 2, 0, site1_hi},
    {RL_M68070_XSITE(RL_M68070_SITE(HI, 1), 0), 2, 0, xsite0_hi},
    {RL_M68070_ENTRY + 6, 1, 0, entry_chk},
    {RL_M68070_ENTRY + 28, 1, 0, entry_auto4},
};

static int register_units(const rl_fn_entry *list_fns, uint32_t n, const uint64_t *ranges, uint32_t windows)
{
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = n;
    u.fns = list_fns;
    u.name = "m68k-test";
    const rl_unit *list[] = {&u};
    return rl_units_register_windows(ranges, windows, list, 1, NULL);
}

static int boot_cpu(const rl_cpu_desc *cpu, const rl_m68k_ints *machine, struct rl_thread **out, rl_sched **sout,
                    rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, cpu) != 0)
        return -1;
    if (cpu == rl_m68070_cpu()) {
        static const uint64_t ranges[] = {HI & ~0xFFFFu,
                                          (HI & ~0xFFFFu) + 0x10000,
                                          RL_M68070_ENTRY,
                                          RL_M68070_ENTRY + 0x100,
                                          RL_M68070_SITE(HI & ~0xFFFFu, 1),
                                          RL_M68070_SITE(HI & ~0xFFFFu, 1) + 0x10000,
                                          RL_M68070_XSITE(RL_M68070_SITE(HI & ~0xFFFFu, 1), 0),
                                          RL_M68070_XSITE(RL_M68070_SITE(HI & ~0xFFFFu, 1), 0) + 0x10000};
        if (register_units(fns_070, (uint32_t)(sizeof fns_070 / sizeof fns_070[0]), ranges, 4) != 0)
            return -1;
    } else {
        static const uint64_t ranges[] = {0, 0x10000, RL_M68K_ENTRY, RL_M68K_ENTRY + 0x100, RL_M68K_SITE(0, 0), RL_M68K_SITE(0, 0) + 0x10000,
                                          RL_M68K_SITE(0, 1), RL_M68K_SITE(0, 1) + 0x10000};
        if (register_units(fns, (uint32_t)(sizeof fns / sizeof fns[0]), ranges, 4) != 0)
            return -1;
    }
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    if (!ram)
        ram = calloc(1, 1u << 24);
    else
        memset(ram, 0, 1u << 24);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!ram || !t || !s || !k || rl_m68k_attach(k, t, machine) != 0)
        return -1;
    mc.sched = s;
    mc.answer = RL_M68K_AUTOVECTOR;
    t->ctx->isp = 0x8000;
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

static int boot_with(const rl_m68k_ints *machine, struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    return boot_cpu(rl_m68k_cpu(), machine, out, sout, kout);
}

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout) { return boot_with(&ints, out, sout, kout); }

static int capture_begin(int fds[2])
{
    fflush(stderr);
    if (pipe(fds) != 0)
        return -1;
    int saved = dup(2);
    dup2(fds[1], 2);
    return saved;
}

static void capture_end(int fds[2], int saved, char *buf, size_t n)
{
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    ssize_t got = read(fds[0], buf, n - 1);
    buf[got > 0 ? got : 0] = 0;
    close(fds[0]);
}

static rl_ctx *g_timer_ctx;

static void timer_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    rl_m68k_irq(g_timer_ctx, 4, RL_M68K_AUTOVECTOR);
}

TEST(m68k_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_m68k_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 184);
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(rl_m68k_sr(c), 0x2700);
    rl_thread_free(t);
}

TEST(m68k_sr_is_the_bits_and_the_mask)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_m68k_set_sr(&c, 0xA71F);
    CHECK_EQ(c.sr, 0xA01F);
    CHECK_EQ(c.ipl, 7);
    CHECK_EQ(rl_m68k_sr(&c), 0xA71F);
    rl_m68k_set_sr(&c, 0xFFFF);
    CHECK_EQ(rl_m68k_sr(&c), 0xA71F);
    char buf[6];
    CHECK(!strcmp(rl_m68k_flags_str(0x0015, buf), "X-Z-C"));
    CHECK(!strcmp(rl_m68k_flags_str(0x000A, buf), "-N-V-"));
}

TEST(m68k_lines_are_the_levels_above_the_mask)
{
    CHECK_EQ(rl_m68k_lines(0, 0), 0x7F);
    CHECK_EQ(rl_m68k_lines(3, 0), 0x78);
    CHECK_EQ(rl_m68k_lines(6, 0), 0x40);
    CHECK_EQ(rl_m68k_lines(7, 0), 0);
    CHECK_EQ(rl_m68k_lines(7, 1), 0x40);
}

TEST(m68k_lines_at_a_base_are_shifted_up_by_it)
{
    CHECK_EQ(rl_m68k_lines_at(0, 3, 0), rl_m68k_lines(3, 0));
    CHECK_EQ(rl_m68k_lines_at(8, 0, 0), 0x7Full << 8);
    CHECK_EQ(rl_m68k_lines_at(8, 6, 0), 0x40ull << 8);
    CHECK_EQ(rl_m68k_lines_at(8, 7, 1), 0x40ull << 8);
    CHECK_EQ(rl_m68k_lines_at(RL_M68K_LINE_BASE_MAX, 0, 0), 0x7Full << RL_M68K_LINE_BASE_MAX);
    CHECK_EQ(rl_m68k_lines_at(RL_M68K_LINE_BASE_MAX + 1u, 0, 0), 0u);
    CHECK_EQ(RL_M68K_LINE_AT(8, 1), 8u);
    CHECK_EQ(RL_M68K_LINE_AT(0, 7), RL_M68K_LINE(7));
}

TEST(m68k_two_contexts_on_one_scheduler_keep_their_own_lines)
{
    CHECK_EQ(rl_core_init(&test_guest, rl_m68k_cpu()), 0);
    struct rl_thread *t = rl_thread_alloc();
    struct rl_thread *t2 = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(t != NULL && t2 != NULL && s != NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    rl_sched_cpu *k2 = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL && k2 != NULL);
    CHECK_EQ(rl_m68k_attach(k, t, NULL), 0);
    CHECK_EQ(rl_m68k_attach(k2, t2, NULL), 0);
    rl_ctx *main_cpu = t->ctx;
    rl_ctx *sub = t2->ctx;
    CHECK_EQ(sub->line_base, 0u);
    CHECK_EQ(rl_m68k_set_line_base(sub, RL_M68K_LINE_BASE_MAX + 1u), -1);
    rl_m68k_set_sr(main_cpu, 0x2000);
    rl_m68k_irq(main_cpu, 2, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_m68k_set_line_base(sub, 8), 0);
    CHECK_EQ(rl_sched_pending(k), 1ull << RL_M68K_LINE(2));
    rl_m68k_irq(main_cpu, 0, 0);
    CHECK_EQ(sub->line_base, 8u);
    CHECK_EQ(main_cpu->line_base, 0u);
    rl_m68k_set_sr(main_cpu, 0x2000);
    rl_m68k_set_sr(sub, 0x2000);
    rl_m68k_irq(sub, 4, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sched_pending(k2), 1ull << RL_M68K_LINE_AT(8, 4));
    CHECK_EQ(rl_sched_pending(k), 0u);
    rl_m68k_irq(main_cpu, 2, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sched_pending(k), 1ull << RL_M68K_LINE(2));
    CHECK_EQ(rl_sched_pending(k2), 1ull << RL_M68K_LINE_AT(8, 4));
    rl_m68k_set_sr(sub, 0x2700);
    rl_m68k_irq(sub, 4, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sched_pending(k2), 0u);
    CHECK_EQ(rl_sched_pending(k), 1ull << RL_M68K_LINE(2));
    rl_m68k_irq(sub, 0, 0);
    CHECK_EQ(rl_m68k_set_line_base(sub, 16), 0);
    rl_m68k_set_sr(sub, 0x2000);
    rl_m68k_irq(sub, 5, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sched_pending(k2), 1ull << RL_M68K_LINE_AT(16, 5));
    CHECK_EQ(rl_sched_pending(k), 1ull << RL_M68K_LINE(2));
    rl_m68k_irq(main_cpu, 0, 0);
    CHECK_EQ(rl_sched_pending(k), 0u);
    CHECK_EQ(rl_sched_pending(k2), 1ull << RL_M68K_LINE_AT(16, 5));
    rl_sched_destroy(s);
    rl_thread_free(t2);
    rl_thread_free(t);
}

TEST(m68k_autovector_entry_with_the_return_address_and_level)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_set_sr(c, 0x2000);
    rl_m68k_irq(c, 4, RL_M68K_AUTOVECTOR);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 28);
    CHECK_EQ(hs.ret, 0x0150);
    CHECK_EQ(hs.level, 4);
    CHECK_EQ(c->ipl, 4);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(mc.acked[0], 4);
    CHECK_EQ(rl_sched_cycles(k), 44);
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0152), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_the_mask_holds_back_a_level_at_or_below_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_set_sr(c, 0x2400);
    rl_m68k_irq(c, 4, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sched_pending(k), 0);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 0);
    rl_m68k_set_sr(c, 0x2300);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_a_device_vector_is_taken_from_the_ack)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_set_sr(c, 0x2000);
    mc.answer = 64;
    rl_m68k_irq(c, 2, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sync(c, ram, 0x0200), RL_OK);
    CHECK_EQ(hs.vector, 64);
    CHECK_EQ(hs.level, 2);
    rl_sched_destroy(s);
    rl_thread_free(t);
    CHECK_EQ(boot_with(&bare, &t, &s, &k), 0);
    c = t->ctx;
    rl_m68k_set_sr(c, 0x2000);
    rl_m68k_irq(c, 3, 64);
    CHECK_EQ(rl_sync(c, ram, 0x0200), RL_OK);
    CHECK_EQ(hs.vector, 64);
    CHECK_EQ(hs.level, 3);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_level_7_is_taken_once_per_edge_through_mask_7)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_irq(c, 7, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 31);
    CHECK_EQ(c->nmi_edge, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_m68k_irq(c, 0, 0);
    rl_m68k_irq(c, 7, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 2);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_a_handler_that_returns_elsewhere_redirects)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_set_sr(c, 0x2000);
    rl_m68k_irq(c, 4, RL_M68K_AUTOVECTOR);
    hs.rewrite_to = 0x3000;
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x3000);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_m68k_run(c, ram, 0x3000), RL_OK);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->d1, 77);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_an_exception_the_machine_raises_runs_its_entry_with_the_mask_kept)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_set_sr(c, 0x2500);
    CHECK_EQ(rl_m68k_exception(c, ram, 6, 0x1234), RL_OK);
    CHECK_EQ(hs.vector, 6);
    CHECK_EQ(hs.ret, 0x1234);
    CHECK_EQ(hs.level, 5);
    CHECK_EQ(c->ipl, 5);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_a_site_guard_retakes_its_block_and_a_missing_one_stops)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_m68k_retake(c, 0x3000, RL_M68K_GUARD_SITE + 1) == rl_m68k_take);
    CHECK_EQ(c->pc, RL_M68K_SITE(0x3000, 1));
    CHECK_EQ(RL_M68K_SITE(0x3000, 1), 0x3003000u);
    CHECK_EQ(RL_M68K_XSITE(RL_M68K_SITE(0x3000, 1), 0), 0x103003000ull);
    CHECK_EQ(rl_m68k_retake(c, 0x3000, RL_M68K_GUARD_SITE + 1)(c, ram), RL_OK);
    CHECK_EQ(hs.sites, 1);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->d1, 77);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_m68k_retake(c, 0x3000, RL_M68K_GUARD_SITE)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "0x2003000") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    rc = rl_m68k_exception(c, ram, 9, 0x400);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "0x1000009") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_stop_waits_for_a_level_above_its_mask)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    g_timer_ctx = c;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = timer_fire, .dev = &dev};
    rl_sched_post(s, &ev, 5000);
    uint64_t before = rl_sched_cycles(k);
    rl_m68k_set_sr(c, 0x2300);
    rl_m68k_stop(c, ram, 3);
    CHECK(rl_sched_cycles(k) - before >= 5000);
    CHECK_EQ(c->pstate, 0);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0404), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0404);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_stop_with_nothing_to_end_it_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_irq(c, 2, RL_M68K_AUTOVECTOR);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_m68k_stop(c, ram, 2);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "STOP with no interrupt that can end it (mask 2)") != NULL);
    CHECK(strstr(out, "irq 2, stopped") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_reset_and_tas_reach_the_machine_or_memory)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_m68k_reset(c, ram);
    CHECK_EQ(mc.resets, 1);
    ram[0x2000] = 0x05;
    CHECK_EQ(rl_m68k_tas(c, ram, 0xFF002000u), 0x05);
    CHECK_EQ(ram[0x2000], 0x85);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68k_undefined_report_names_the_registers)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->d0 = 0x12345678;
    c->a6 = 0xFFFF00;
    rl_m68k_set_sr(c, 0x2714);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_undefined(c, ram, 0x0400, 0x4AFC0000u);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "undefined instruction 0x4afc0000 at guest pc 0x000400") != NULL);
    CHECK(strstr(out, "d0 12345678 ") != NULL);
    CHECK(strstr(out, "a6 00ffff00, usp 00000000 ssp 00008000, sr 2714 X-Z--") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    rc = rl_trap(c, ram, 0x10);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "trap 0x10") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    rc = (int)rl_indirect(c, RL_M68K_HALT)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "the CPU halted") != NULL);
    CHECK(strstr(out, ", halted") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68070_names_are_the_lifters_32_bit_ones)
{
    CHECK_EQ(RL_M68070_ENTRY, 0x100000000ull);
    CHECK_EQ(RL_M68070_HALT, 0x100000100ull);
    CHECK_EQ(RL_M68070_SITE(HI, 0), 0x280000100ull);
    CHECK_EQ(RL_M68070_SITE(0x1FFFFFFFFull, 3), 0x5FFFFFFFFull);
    CHECK_EQ(RL_M68070_XSITE(RL_M68070_SITE(HI, 1), 0), 0x10380000100ull);
    CHECK_EQ(RL_M68070_XSITE(0xFF00000000FFull, 2), 0x300000000FFull);
    CHECK_EQ(RL_M68K_SITE(HI, 0), 0x2000100u);
    CHECK_EQ(rl_m68k_site(RL_M68K_VARIANT_68000, 0x123456, 5), RL_M68K_SITE(0x123456, 5));
    CHECK_EQ(rl_m68k_xsite(RL_M68K_VARIANT_68000, 0x3123456, 7), RL_M68K_XSITE(0x3123456, 7));
    CHECK_EQ(rl_m68k_entry(RL_M68K_VARIANT_68000, 28), RL_M68K_ENTRY + 28);
    CHECK_EQ(rl_m68k_halt_at(RL_M68K_VARIANT_68000), RL_M68K_HALT);
    CHECK_EQ(rl_m68k_site(RL_M68K_VARIANT_68070, HI, 5), RL_M68070_SITE(HI, 5));
    CHECK_EQ(rl_m68k_xsite(RL_M68K_VARIANT_68070, RL_M68070_SITE(HI, 1), 7), RL_M68070_XSITE(RL_M68070_SITE(HI, 1), 7));
    CHECK_EQ(rl_m68k_entry(RL_M68K_VARIANT_68070, 28), RL_M68070_ENTRY + 28);
    CHECK_EQ(rl_m68k_halt_at(RL_M68K_VARIANT_68070), RL_M68070_HALT);
    CHECK(rl_m68k_cpu_of(RL_M68K_VARIANT_68000) == rl_m68k_cpu());
    CHECK(rl_m68k_cpu_of(RL_M68K_VARIANT_68070) == rl_m68070_cpu());
    CHECK(rl_m68k_cpu_of(3) == NULL);
    const rl_cpu_desc *d = rl_m68070_cpu();
    CHECK(!strcmp(d->name, "m68070"));
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->code_shift, 0);
    CHECK(d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ(t->ctx->variant, RL_M68K_VARIANT_68070);
    CHECK_EQ(rl_m68k_sr(t->ctx), 0x2700);
    rl_thread_free(t);
    CHECK(rl_core_init(&test_guest, rl_m68k_cpu()) == 0);
    t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ(t->ctx->variant, RL_M68K_VARIANT_68000);
    rl_thread_free(t);
}

TEST(m68070_lift_links_and_dispatches_above_16_mib)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_cpu(rl_m68070_cpu(), &ints, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(rl_m68k_run(c, ram, HI), RL_OK);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->d1, 70);
    CHECK(rl_m68k_retake(c, HI, RL_M68K_GUARD_SITE + 1) == rl_m68k_take);
    CHECK_EQ(c->pc, RL_M68070_SITE(HI, 1));
    CHECK_EQ(rl_m68k_take(c, ram), RL_OK);
    CHECK_EQ(hs.sites, 1);
    CHECK_EQ(c->d2, 0x70);
    CHECK_EQ(hs.landed, 2);
    CHECK(rl_m68k_retake(c, RL_M68070_SITE(HI, 1), RL_M68K_GUARD_XSITE) == rl_m68k_take);
    CHECK_EQ(c->pc, RL_M68070_XSITE(RL_M68070_SITE(HI, 1), 0));
    CHECK_EQ(rl_m68k_take(c, ram), RL_OK);
    CHECK_EQ(hs.sites, 11);
    CHECK_EQ(c->d3, 0x71);
    CHECK_EQ(hs.landed, 3);
    rl_m68k_set_sr(c, 0x2000);
    rl_m68k_irq(c, 4, RL_M68K_AUTOVECTOR);
    CHECK_EQ(rl_sync(c, ram, HI + 0x50u), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 28);
    CHECK_EQ(hs.ret, HI + 0x50u);
    CHECK_EQ(hs.level, 4);
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 0);
    rl_m68k_set_sr(c, 0x2500);
    CHECK_EQ(rl_m68k_exception(c, ram, 6, HI + 0x300u), RL_OK);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.vector, 6);
    CHECK_EQ(hs.ret, HI + 0x300u);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_m68k_retake(c, HI, RL_M68K_GUARD_SITE)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "0x280000100") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    rc = (int)rl_indirect(c, RL_M68070_HALT)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "the CPU halted") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m68008_names_are_the_68000s_on_20_bits)
{
    CHECK_EQ(RL_M68008_ENTRY, RL_M68K_ENTRY);
    CHECK_EQ(RL_M68008_HALT, RL_M68K_HALT);
    CHECK_EQ(RL_M68008_SITE(0x1FFFFEu, 1), RL_M68K_SITE(0x0FFFFEu, 1));
    CHECK_EQ(RL_M68008_SITE(0xFFFFEu, 0), 0x20FFFFEull);
    CHECK_EQ(RL_M68008_XSITE(RL_M68008_SITE(0x400u, 1), 0), 0x103000400ull);
    CHECK_EQ(rl_m68k_naming_of(RL_M68K_VARIANT_68008)->addr_mask, 0xFFFFFull);
    CHECK_EQ(rl_m68k_site(RL_M68K_VARIANT_68008, 0x1FFFFEu, 3), RL_M68008_SITE(0x1FFFFEu, 3));
    CHECK_EQ(rl_m68k_xsite(RL_M68K_VARIANT_68008, 0x3012345u, 7), RL_M68008_XSITE(0x3012345u, 7));
    CHECK_EQ(rl_m68k_entry(RL_M68K_VARIANT_68008, 28), RL_M68008_ENTRY + 28);
    CHECK_EQ(rl_m68k_halt_at(RL_M68K_VARIANT_68008), RL_M68008_HALT);
    CHECK(rl_m68k_cpu_of(RL_M68K_VARIANT_68008) == rl_m68008_cpu());
    const rl_cpu_desc *d = rl_m68008_cpu();
    CHECK(!strcmp(d->name, "m68008"));
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK(d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ(t->ctx->variant, RL_M68K_VARIANT_68008);
    CHECK_EQ(rl_m68k_sr(t->ctx), 0x2700);
    rl_ctx *c = t->ctx;
    CHECK(rl_m68k_retake(c, 0x1FFFFEu, RL_M68K_GUARD_SITE + 1) == rl_m68k_take);
    CHECK_EQ(c->pc, RL_M68K_SITE(0xFFFFEu, 1));
    rl_thread_free(t);
    CHECK(rl_core_init(&test_guest, rl_m68k_cpu()) == 0);
}

TEST(m68008_tas_reaches_memory_through_20_address_lines)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_cpu(rl_m68008_cpu(), NULL, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->variant, RL_M68K_VARIANT_68008);
    ram[0x0FFFF0] = 0x12;
    CHECK_EQ(rl_m68k_tas(c, ram, 0x1FFFF0u), 0x12);
    CHECK_EQ(ram[0x0FFFF0], 0x92);
    rl_sched_destroy(s);
    rl_thread_free(t);
}
