/**
 * @file test_spc700.c
 * @brief The SPC700 CPU layer over the core and the device scheduler with a
 * synthetic machine (a RESET line, a wake line, a timer) that is no real
 * computer: context layout, PSW packing, dispatch over code windows, RESET
 * as a redirect to the binding's entry, SLEEP woken by the wake line or
 * RESET, STOP that only RESET ends, halts that nothing ends reported as
 * halts, miss reports naming the address and the call site, the internal
 * cycle observer and crash report text. This binary links the core and the
 * SPC700 layer only.
 */
#include "spc700.h"
#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "spc700-test",
    .page_size = 0x1000,
    .address_bits = 16,
    .tick_hz = RL_SPC700_CYCLE_HZ,
};

#define LINE_RESET 0u
#define LINE_WAKE 1u

static struct {
    rl_sched *sched;
    int resets;
    uint8_t sp_seen;
} mc;

static uint16_t mc_reset(void *o, rl_ctx *c)
{
    (void)o;
    mc.resets++;
    mc.sp_seen = c->sp;
    c->sp = 0xEF;
    c->a = 0;
    return 0x0400;
}

static const rl_spc700_binding binding = {
    .line_reset = LINE_RESET,
    .line_wake = LINE_WAKE,
    .reset_pc = 0xFFC0,
    .reset = mc_reset,
};

static const rl_spc700_binding no_wake = {
    .line_reset = LINE_RESET,
    .line_wake = RL_SPC700_NO_LINE,
    .reset_pc = 0x0200,
};

static const rl_spc700_binding no_lines = {
    .line_reset = RL_SPC700_NO_LINE,
    .line_wake = RL_SPC700_NO_LINE,
};

static uint8_t ram[0x10000];

static struct {
    int boots;
    int tasks;
} hs;

static uint64_t boot_fn(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.boots++;
    c->a = 0x55;
    return RL_OK;
}

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.tasks++;
    c->x = 0x77;
    return RL_OK;
}

static bool ram_peek(uint64_t a, void *out, size_t n)
{
    if (a + n > sizeof ram)
        return false;
    memcpy(out, ram + a, n);
    return true;
}

static const rl_report_guest report_guest = {.peek = ram_peek, .word_bytes = 1};

static const rl_fn_entry fns[] = {
    {0x0400, 4, 0, boot_fn},
    {0x0200, 4, 0, boot_fn},
    {0x0800, 4, 0, task},
};

static const uint64_t windows[] = {0x0200, 0x0210, 0x0400, 0x0410, 0x0800, 0x0810};

static int boot_with(const rl_spc700_binding *b, struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, rl_spc700_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "spc700-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register_windows(windows, 3, list, 1, NULL) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    memset(ram, 0, sizeof ram);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 2);
    if (!t || !s || !k || rl_spc700_attach(k, t, b) != 0)
        return -1;
    mc.sched = s;
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    return boot_with(&binding, out, sout, kout);
}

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

static void reset_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)e;
    (void)when;
    rl_sched_raise(s, LINE_RESET);
}

static void wake_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)e;
    (void)when;
    rl_sched_raise(s, LINE_WAKE);
}

TEST(spc700_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_spc700_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 112);
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK(rl_common(c)->thread == t);
    CHECK_EQ(c->sp, 0xEF);
    CHECK_EQ(rl_spc700_psw(c), 0x02);
    CHECK_EQ(c->state, RL_SPC700_RUN);
    rl_thread_free(t);
}

/** @brief The register slots of cpus/spc700/src/regs.rs, in order: name, offset and size in the context. */
TEST(spc700_context_holds_the_slots_in_the_model_order)
{
    static const struct {
        const char *slot;
        size_t off, size;
    } slots[] = {
        {"a", offsetof(rl_ctx, a), sizeof(((rl_ctx *)0)->a)},   {"x", offsetof(rl_ctx, x), sizeof(((rl_ctx *)0)->x)},
        {"y", offsetof(rl_ctx, y), sizeof(((rl_ctx *)0)->y)},   {"sp", offsetof(rl_ctx, sp), sizeof(((rl_ctx *)0)->sp)},
        {"fn", offsetof(rl_ctx, fn), sizeof(((rl_ctx *)0)->fn)}, {"fv", offsetof(rl_ctx, fv), sizeof(((rl_ctx *)0)->fv)},
        {"fp", offsetof(rl_ctx, fp), sizeof(((rl_ctx *)0)->fp)}, {"fb", offsetof(rl_ctx, fb), sizeof(((rl_ctx *)0)->fb)},
        {"fh", offsetof(rl_ctx, fh), sizeof(((rl_ctx *)0)->fh)}, {"fi", offsetof(rl_ctx, fi), sizeof(((rl_ctx *)0)->fi)},
        {"fz", offsetof(rl_ctx, fz), sizeof(((rl_ctx *)0)->fz)}, {"fc", offsetof(rl_ctx, fc), sizeof(((rl_ctx *)0)->fc)},
    };
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        CHECK_EQ(slots[i].off, i);
        CHECK_EQ(slots[i].size, 1);
    }
    CHECK_EQ(sizeof slots / sizeof slots[0], 12);
    CHECK_EQ(offsetof(rl_ctx, state), 12);
}

TEST(spc700_psw_packs_the_flags)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_spc700_psw(&c), 0x00);
    rl_spc700_set_psw(&c, 0xA5);
    CHECK_EQ(c.fn, 1);
    CHECK_EQ(c.fv, 0);
    CHECK_EQ(c.fp, 1);
    CHECK_EQ(c.fb, 0);
    CHECK_EQ(c.fh, 0);
    CHECK_EQ(c.fi, 1);
    CHECK_EQ(c.fz, 0);
    CHECK_EQ(c.fc, 1);
    CHECK_EQ(rl_spc700_psw(&c), 0xA5);
    rl_spc700_set_psw(&c, 0x5A);
    CHECK_EQ(rl_spc700_psw(&c), 0x5A);
    char buf[9];
    CHECK(!strcmp(rl_spc700_flags_str(0xFF, buf), "NVPBHIZC"));
    CHECK(!strcmp(rl_spc700_flags_str(0x22, buf), "--P---Z-"));
    char at[40];
    CHECK(!strcmp(rl_spc700_block_str(0x0F00, at, sizeof at), "0x0f00"));
    CHECK(!strcmp(rl_spc700_block_str(0x12345, at, sizeof at), "0x12345 (not a 16-bit address)"));
}

TEST(spc700_dispatch_finds_blocks_through_code_windows)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_code_win != NULL);
    CHECK(rl_find(c, 0x0400) == boot_fn);
    CHECK(rl_find(c, 0x0800) == task);
    CHECK(rl_find(c, 0x0801) == NULL);
    CHECK(rl_find(c, 0x0300) == NULL);
    CHECK(rl_lookup(c, 0x10000) == rl_dispatch_miss);
    CHECK_EQ(rl_spc700_run(c, ram, 0x0800), RL_OK);
    CHECK_EQ(hs.tasks, 1);
    CHECK_EQ(c->x, 0x77);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_the_clock_counts_cpu_cycles_at_two_ticks_each)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    uint64_t c0 = rl_sched_cycles(k), t0 = rl_sched_now(k);
    c->time.budget -= 5;
    CHECK_EQ(rl_sched_cycles(k) - c0, 5);
    CHECK_EQ(rl_sched_now(k) - t0, 10);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_no_reset_raised_takes_nothing)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(rl_sync(c, ram, 0x0800), RL_OK);
    rl_sched_raise(s, LINE_WAKE);
    CHECK_EQ(rl_sync(c, ram, 0x0801), RL_OK);
    CHECK_EQ(mc.resets, 0);
    CHECK_EQ(rl_sched_get_stats(s)->irqs, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_reset_redirects_to_the_address_the_binding_gives)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->sp = 0x80;
    rl_sched_raise(s, LINE_RESET);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0800), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x0400);
    CHECK_EQ(mc.resets, 1);
    CHECK_EQ(mc.sp_seen, 0x80);
    CHECK_EQ(c->sp, 0xEF);
    CHECK_EQ(rl_sched_pending(k), 0);
    uint64_t to = c->pend.pc;
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_spc700_run(c, ram, (uint16_t)to), RL_OK);
    CHECK_EQ(hs.boots, 1);
    CHECK_EQ(c->a, 0x55);
    CHECK_EQ(rl_sync(c, ram, 0x0800), RL_OK);
    CHECK_EQ(mc.resets, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_reset_without_a_hook_enters_reset_pc)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&no_wake, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_sched_raise(s, LINE_RESET);
    CHECK_EQ(rl_sync(c, ram, 0x0800), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x0200);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_sleep_wakes_on_the_wake_line_in_whole_halt_rounds)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = wake_fire, .dev = &dev};
    rl_sched_post(s, &ev, 3001);
    uint64_t before = rl_sched_cycles(k);
    rl_spc700_sleep(c, ram, 0x0900);
    uint64_t spent = rl_sched_cycles(k) - before;
    CHECK(rl_sched_now(k) >= 3001);
    CHECK_EQ(spent % RL_SPC700_HALT_ROUND, 0);
    CHECK_EQ(c->state, RL_SPC700_RUN);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0901), RL_OK);
    CHECK_EQ(mc.resets, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_sleep_wakes_on_reset_and_the_sync_point_enters_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&no_wake, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = reset_fire, .dev = &dev};
    rl_sched_post(s, &ev, 5000);
    rl_spc700_sleep(c, ram, 0x0A00);
    CHECK(rl_sched_now(k) >= 5000);
    CHECK_EQ(c->state, RL_SPC700_SLEEP);
    CHECK_EQ(rl_sync(c, ram, 0x0A01), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x0200);
    CHECK_EQ(c->state, RL_SPC700_RUN);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_sleep_with_nothing_to_wake_it_is_a_halt_report)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&no_lines, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_spc700_sleep(c, ram, 0x0B12);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(c->state, RL_SPC700_SLEEP);
    CHECK(strstr(out, "halted") != NULL);
    CHECK(strstr(out, "SLEEP at 0x0b12: the SPC700 is halted and nothing can wake it") != NULL);
    CHECK(strstr(out, "halted (SLEEP)") != NULL);
    CHECK(strstr(out, "missed code") == NULL);
    CHECK_EQ(rl_sync(c, ram, 0x0B13), RL_PENDING);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_stop_ignores_the_wake_line_until_reset)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event e1 = {.fire = wake_fire, .dev = &dev};
    rl_event e2 = {.fire = reset_fire, .dev = &dev};
    rl_sched_post(s, &e1, 1000);
    rl_sched_post(s, &e2, 7000);
    uint64_t before = rl_sched_cycles(k);
    rl_spc700_stop(c, ram, 0x0C00);
    CHECK(rl_sched_now(k) >= 7000);
    CHECK_EQ((rl_sched_cycles(k) - before) % RL_SPC700_HALT_ROUND, 0);
    CHECK_EQ(c->state, RL_SPC700_STOP);
    CHECK_EQ(rl_sync(c, ram, 0x0C01), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x0400);
    CHECK_EQ(c->state, RL_SPC700_RUN);
    CHECK_EQ(mc.resets, 1);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_stop_with_no_reset_is_a_halt_report)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = wake_fire, .dev = &dev};
    rl_sched_post(s, &ev, 500);
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_spc700_stop(c, ram, 0x0D00);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK(strstr(out, "STOP at 0x0d00: the SPC700 is halted and nothing can reset it") != NULL);
    CHECK(strstr(out, "halted (STOP)") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_a_halt_without_a_scheduler_clock_stops_the_guest)
{
    CHECK(rl_core_init(&test_guest, rl_spc700_cpu()) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_spc700_stop(c, ram, 0x0E00);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "STOP at 0x0e00 on a thread without a scheduler clock") != NULL);
    CHECK(c->time.budget <= 0);
    rl_thread_free(t);
}

TEST(spc700_a_miss_names_the_address_and_the_call_site)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int r = rl_spc700_run(c, ram, 0x1234);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "no lifted block for 0x1234") != NULL);
    c->pend.kind = RL_PEND_NONE;
    ram[0x0600] = 0x3F;
    ram[0x0601] = 0x34;
    ram[0x0602] = 0x12;
    c->sp = 0xED;
    ram[0x01EE] = 0x03;
    ram[0x01EF] = 0x06;
    c->pc = 0x1234;
    rl_report_set_guest(&report_guest);
    CHECK_EQ(rl_spc700_cpu()->call_site(c), 0x0600);
    ram[0x0600] = 0;
    ram[0x0601] = 0x4F;
    CHECK_EQ(rl_spc700_cpu()->call_site(c), 0x0601);
    ram[0x0601] = 0;
    ram[0x0602] = 0x51;
    CHECK_EQ(rl_spc700_cpu()->call_site(c), 0x0602);
    ram[0x0602] = 0;
    CHECK_EQ(rl_spc700_cpu()->call_site(c), RL_SITE_NONE);
    rl_report_set_guest(NULL);
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    r = (int)rl_indirect(c, 0x2345)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK(strstr(out, "no lifted block for 0x2345") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

static struct {
    uint32_t idles, off;
} bus_seen;

static void bus_idle(void *o, uint32_t on)
{
    (void)o;
    bus_seen.idles++;
    bus_seen.off += !on;
}

TEST(spc700_trace_idle_reaches_the_bus_observer)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_spc700_idle(c, ram, 1);
    CHECK_EQ(bus_seen.idles, 0);
    static const rl_spc700_bus bus = {.idle = bus_idle};
    rl_spc700_set_bus(c, &bus);
    rl_spc700_idle(c, ram, 1);
    rl_spc700_idle(c, ram, 0);
    CHECK_EQ(bus_seen.idles, 2);
    CHECK_EQ(bus_seen.off, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(spc700_crash_summary_lists_the_registers)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->a = 0xBE;
    c->x = 0x12;
    c->y = 0x34;
    c->sp = 0xCF;
    rl_spc700_set_psw(c, 0x22);
    c->pc = 0x0F00;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    (void)rl_undefined(c, ram, 0x0F00, 0xEF);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "undefined instruction 0x0000ef at 0x0f00") != NULL);
    CHECK(strstr(out, "a be, x 12, y 34, sp cf, psw 22 --P---Z-, pc 0x0f00") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    (void)rl_trap(c, ram, 0x7);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strstr(out, "trap 0x7") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}
