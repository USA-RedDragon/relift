/**
 * @file test_cp1610.c
 * @brief The CP1610 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout, the status
 * word, word memory, interrupt gating by I and by the sync point after an
 * instruction no interrupt may follow, the entry that pushes the return
 * address at R6 and goes to 0x1004, the return through the stack, reset,
 * HLT, BUSRQ, the pins, the word bus device with its narrow accesses, and
 * the miss and trap stop reports. This binary links the core and the CP1610
 * layer only.
 */
#include "cp1610.h"
#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "cp1610-test",
    .page_size = 0x1000,
    .address_bits = 18,
    .tick_hz = 894886,
};

static uint8_t *ram;

static struct {
    uint8_t req;
    unsigned acks;
    unsigned runs;
    unsigned resets;
    unsigned tcis;
    unsigned sins;
    uint16_t ret[8];
    uint16_t sp[8];
    uint16_t back_to;
} mc;

static uint8_t mc_req(void *o)
{
    (void)o;
    return mc.req;
}

static void mc_ack(void *o)
{
    (void)o;
    mc.acks++;
    mc.req = 0;
}

static uint8_t mc_bext(void *o, uint8_t line)
{
    (void)o;
    return line == 3 || line == 12;
}

static void mc_tci(void *o)
{
    (void)o;
    mc.tcis++;
}

static void mc_sin(void *o)
{
    (void)o;
    mc.sins++;
}

static const rl_cp1610_ints ints = {.request = mc_req, .ack = mc_ack, .bext = mc_bext, .tci = mc_tci, .sin = mc_sin};

/** @brief The interrupt entry as the lifted one behaves (the return address at R6, R6 plus one, 9 cycles), then the handler's pull of R7. */
static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    mc.sp[mc.runs & 7u] = c->r6;
    mc.ret[mc.runs++ & 7u] = c->pc;
    rl_st16(mem, c->r6, c->pc);
    c->r6 = (uint16_t)(c->r6 + 1u);
    c->time.budget -= 9;
    c->r6 = (uint16_t)(c->r6 - 1u);
    if (mc.back_to)
        rl_st16(mem, c->r6, mc.back_to);
    return RL_OK;
}

static uint64_t reset_entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    mc.resets++;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_CP1610_ENTRY + RL_CP1610_ENTRY_INTERRUPT, 1, 0, entry},
    {RL_CP1610_ENTRY + RL_CP1610_ENTRY_RESET, 1, 0, reset_entry},
};

typedef struct boot {
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    rl_ctx *c;
} boot_t;

static int boot(boot_t *b)
{
    if (!ram)
        ram = calloc(1, RL_CP1610_WINDOW);
    if (!ram || rl_core_init(&test_guest, rl_cp1610_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "cp1610-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(ram, 0, RL_CP1610_WINDOW);
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_cp1610_attach(b->k, b->t, &ints) != 0)
        return -1;
    b->c = b->t->ctx;
    rl_sched_run(b->k);
    return 0;
}

static void done(boot_t *b)
{
    rl_sched_destroy(b->s);
    rl_thread_free(b->t);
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

TEST(cp1610_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_cp1610_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->common_offset, RL_CP1610_COMMON_OFFSET);
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->time_offset, RL_CP1610_TIME_OFFSET);
    CHECK_EQ(d->code_shift, RL_CP1610_CODE_SHIFT);
    CHECK(!d->big_endian);
    CHECK_EQ(RL_CP1610_ABI_VERSION, 1);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(rl_cp1610_sw(c), 0);
    rl_thread_free(t);
}

TEST(cp1610_slots_follow_regs_rs_in_order)
{
    CHECK_EQ(offsetof(rl_ctx, r0), 0);
    CHECK_EQ(offsetof(rl_ctx, r1), 2);
    CHECK_EQ(offsetof(rl_ctx, r2), 4);
    CHECK_EQ(offsetof(rl_ctx, r3), 6);
    CHECK_EQ(offsetof(rl_ctx, r4), 8);
    CHECK_EQ(offsetof(rl_ctx, r5), 10);
    CHECK_EQ(offsetof(rl_ctx, r6), 12);
    CHECK_EQ(offsetof(rl_ctx, fs), 14);
    CHECK_EQ(offsetof(rl_ctx, fz), 15);
    CHECK_EQ(offsetof(rl_ctx, fo), 16);
    CHECK_EQ(offsetof(rl_ctx, fc), 17);
    CHECK_EQ(offsetof(rl_ctx, fi), 18);
    CHECK_EQ(offsetof(rl_ctx, pc), 22);
    CHECK_EQ(sizeof(((rl_ctx *)0)->r6), 2);
    CHECK_EQ(sizeof(((rl_ctx *)0)->pc), 2);
    CHECK_EQ(sizeof(((rl_ctx *)0)->fi), 1);
    CHECK_EQ(RL_CP1610_DBD, 0x10000);
    CHECK_EQ(RL_CP1610_ENTRY, 0x20000);
    CHECK_EQ(RL_CP1610_WINDOW, 2 * RL_CP1610_WORDS);
}

TEST(cp1610_status_word_round_trips)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_cp1610_set_sw(&c, 0xA0);
    CHECK_EQ(c.fs, 1);
    CHECK_EQ(c.fz, 0);
    CHECK_EQ(c.fo, 1);
    CHECK_EQ(c.fc, 0);
    CHECK_EQ(rl_cp1610_sw(&c), 0xA0);
    rl_cp1610_set_sw(&c, 0x5F);
    CHECK_EQ(rl_cp1610_sw(&c), 0x50);
    CHECK_EQ(c.fi, 0);
}

TEST(cp1610_memory_is_one_little_endian_word_per_address)
{
    uint8_t m[8];
    memset(m, 0, sizeof m);
    rl_st16(m, 1, 0xBEEF);
    CHECK_EQ(m[2], 0xEF);
    CHECK_EQ(m[3], 0xBE);
    CHECK_EQ(rl_ld16(m, 1), 0xBEEF);
    CHECK_EQ(rl_ld8(m, 1), 0xEF);
    rl_st8(m, 2, 0x5A);
    CHECK_EQ(rl_ld16(m, 2), 0x005A);
    CHECK_EQ(rl_ld16(m, 0), 0);
}

TEST(cp1610_requests_are_gated_by_i_and_the_hold)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK(!rl_cp1610_request(&c, 1));
    c.fi = 1;
    CHECK(!rl_cp1610_request(&c, 0));
    CHECK(rl_cp1610_request(&c, 1));
    c.hold = 1;
    CHECK(!rl_cp1610_request(&c, 1));
}

TEST(cp1610_an_interrupt_pushes_pc_at_r6_and_enters_0x1004)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->r6 = 0x02F0;
    mc.req = 1;
    CHECK_EQ(rl_sync(c, ram, 0x5012), RL_OK);
    CHECK_EQ(mc.runs, 0);
    c->fi = 1;
    CHECK_EQ(rl_sync(c, ram, 0x5012), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x5012);
    CHECK_EQ(mc.sp[0], 0x02F0);
    CHECK_EQ(rl_ld16(ram, 0x02F0), 0x5012);
    CHECK_EQ(c->r6, 0x02F0);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(rl_sched_cycles(b.k), 9);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    CHECK_EQ(RL_CP1610_VECTOR, 0x1004);
    done(&b);
}

TEST(cp1610_no_interrupt_after_an_uninterruptible_instruction_but_after_the_next)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->fi = 1;
    c->r6 = 0x0300;
    mc.req = 1;
    CHECK_EQ(rl_cp1610_sync_hold(c, ram, 0x5000), RL_OK);
    CHECK_EQ(mc.runs, 0);
    CHECK_EQ(c->hold, 0);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x5001), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x5001);
    done(&b);
}

TEST(cp1610_a_handler_that_returns_elsewhere_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->fi = 1;
    c->r6 = 0x0310;
    mc.req = 1;
    mc.back_to = 0x4321;
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x4321);
    done(&b);
}

TEST(cp1610_reset_clears_the_cpu_and_runs_the_reset_entry)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->r0 = 1;
    c->r4 = 0x1234;
    c->r6 = 0x02F0;
    c->fs = c->fc = c->fi = 1;
    c->halt = 2;
    uint64_t e = rl_cp1610_reset(c);
    CHECK_EQ(e, RL_CP1610_ENTRY + RL_CP1610_ENTRY_RESET);
    CHECK_EQ(c->r0, 0);
    CHECK_EQ(c->r4, 0);
    CHECK_EQ(c->r6, 0);
    CHECK_EQ(rl_cp1610_sw(c), 0);
    CHECK_EQ(c->fi, 0);
    CHECK_EQ(c->halt, 0);
    CHECK_EQ(RL_CP1610_RESET, 0x1000);
    CHECK_EQ(rl_cp1610_run(c, ram, e), RL_OK);
    CHECK_EQ(mc.resets, 1);
    done(&b);
}

TEST(cp1610_hlt_stops_at_the_sync_point_after_the_next_instruction)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_cp1610_hlt(c, ram);
    CHECK_EQ(c->halt, 1);
    CHECK_EQ(rl_sync(c, ram, 0x5001), RL_OK);
    CHECK_EQ(c->halt, 2);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_sync(c, ram, 0x5002);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "halt") != NULL);
    CHECK(strstr(out, "0x5002") != NULL);
    CHECK_EQ(c->halt, 0);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

TEST(cp1610_busrq_moves_the_clock)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    uint64_t t = rl_sched_cycles(b.k);
    rl_cp1610_busrq(c, 114);
    CHECK_EQ(rl_sched_cycles(b.k), t + 114);
    done(&b);
}

TEST(cp1610_the_pins_reach_the_machine)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    CHECK_EQ(rl_cp1610_bext(c, ram, 3), 1);
    CHECK_EQ(rl_cp1610_bext(c, ram, 4), 0);
    CHECK_EQ(rl_cp1610_bext(c, ram, 12 + 16), 1);
    rl_cp1610_tci(c, ram);
    rl_cp1610_sin(c, ram);
    rl_cp1610_sin(c, ram);
    CHECK_EQ(mc.tcis, 1);
    CHECK_EQ(mc.sins, 2);
    done(&b);
}

static struct {
    uint16_t addr, val;
    unsigned writes;
    uint64_t at;
} bl;

static uint16_t b_read(void *o, uint16_t a, uint64_t now)
{
    (void)o;
    bl.at = now;
    return (uint16_t)(0xA500u | (a & 0xFFu));
}

static void b_write(void *o, uint16_t a, uint16_t v, uint64_t now)
{
    (void)o;
    (void)now;
    bl.addr = a;
    bl.val = v;
    bl.writes++;
}

TEST(cp1610_the_bus_device_moves_words_and_narrow_bytes)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    static const rl_cp1610_bus bus = {.read = b_read, .write = b_write};
    static rl_cp1610_bus_device dev;
    memset(&bl, 0, sizeof bl);
    CHECK_EQ(rl_cp1610_bus_map(b.s, &dev, &bus, 0x0000, 0x0040), 0);
    rl_ctx *c = b.c;
    c->time.budget -= 12;
    CHECK_EQ(rl_io_read(c, ram, 0x0021, 2), 0xA521);
    CHECK_EQ(bl.at, 12);
    CHECK_EQ(rl_io_read(c, ram, 0x0021, 1), 0x21);
    rl_io_write(c, ram, 0x0030, 2, 0x1234);
    CHECK_EQ(bl.addr, 0x30);
    CHECK_EQ(bl.val, 0x1234);
    rl_io_write(c, ram, 0x0031, 1, 0x1234);
    CHECK_EQ(bl.addr, 0x31);
    CHECK_EQ(bl.val, 0x34);
    CHECK_EQ(bl.writes, 2);
    static const rl_cp1610_bus open = {0};
    CHECK_EQ(rl_cp1610_bus_read(&open, 5, 2, 0), 0xFFFF);
    CHECK_EQ(rl_cp1610_bus_read(&open, 5, 1, 0), 0xFF);
    rl_cp1610_bus_write(&open, 5, 2, 1, 0);
    done(&b);
}

TEST(cp1610_a_miss_gives_the_shared_stop_report)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = (int)rl_indirect(c, 0x6543)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "0x6543") != NULL);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

TEST(cp1610_a_trap_and_an_undefined_instruction_stop)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->r6 = 0x02F1;
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_trap(c, ram, 0x10);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "trap 0x10") != NULL);
    CHECK(strstr(out, "r6 02f1") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    rc = rl_undefined(c, ram, 0x5123, 0x3FF);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "undefined instruction 0x03ff") != NULL);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

static uint64_t custom_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r1 = 9;
    return RL_OK;
}

TEST(cp1610_a_guest_layer_can_take_over_the_miss_path)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_cp1610_set_miss(custom_miss);
    CHECK_EQ(rl_indirect(c, 0x4321)(c, ram), RL_OK);
    CHECK_EQ(c->r1, 9u);
    rl_cp1610_set_miss(NULL);
    done(&b);
}
