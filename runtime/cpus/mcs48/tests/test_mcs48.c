/**
 * @file test_mcs48.c
 * @brief The MCS-48 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout, PSW and the
 * register banks, interrupt priority (external before timer) and the
 * in-progress gate, the event counter on T1 falling edges with its overflow,
 * the entry and RETR's return through the scheduler, a handler that returns
 * elsewhere, and the bus device. This binary links the core and the MCS-48
 * layer only.
 */
#include "mcs48.h"
#include "runner.h"

#include <stdlib.h>

static const rl_guest_desc test_guest = {
    .name = "mcs48-test",
    .page_size = 0x1000,
    .address_bits = 17,
    .tick_hz = 400000,
};

static uint8_t *ram;

static struct {
    uint8_t int_pin;
    uint8_t t1;
    unsigned acks;
    unsigned ack_kind[8];
    unsigned runs;
    unsigned kind[8];
    uint16_t ret[8];
    uint16_t back_to;
} mc;

static uint8_t mc_int(void *o)
{
    (void)o;
    return mc.int_pin;
}

static void mc_ack(void *o, unsigned kind)
{
    (void)o;
    mc.ack_kind[mc.acks++ & 7u] = kind;
    if (kind == RL_MCS48_ENTRY_EXTERNAL)
        mc.int_pin = 0;
}

static uint8_t mc_t1(void *o)
{
    (void)o;
    return mc.t1;
}

static const rl_mcs48_ints ints = {.int_pin = mc_int, .ack = mc_ack, .t1 = mc_t1};

/** @brief An entry block as the lifted one behaves (push PC and PSW's high nibble, set iip, 2 cycles), then RETR. */
static int entry(rl_ctx *c, uint8_t *mem, unsigned kind)
{
    unsigned i = mc.runs++ & 7u;
    mc.kind[i] = kind;
    mc.ret[i] = c->pc;
    uint8_t *r = mem + RL_MCS48_RAM;
    unsigned at = 0x08u + 2u * (c->sp & 7u);
    uint16_t ret = mc.back_to ? mc.back_to : c->pc;
    r[at] = (uint8_t)ret;
    r[at + 1u] = (uint8_t)((rl_mcs48_psw(c) & 0xF0u) | (ret >> 8 & 0x0Fu));
    c->sp = (uint8_t)((c->sp + 1u) & 7u);
    c->iip = 1;
    if (kind == RL_MCS48_ENTRY_TIMER)
        c->tovf = 0;
    c->time.budget -= 2;
    c->sp = (uint8_t)((c->sp - 1u) & 7u);
    uint8_t hi = r[0x08u + 2u * c->sp + 1u];
    c->cy = (uint8_t)(hi >> 7 & 1u);
    c->ac = (uint8_t)(hi >> 6 & 1u);
    c->f0 = (uint8_t)(hi >> 5 & 1u);
    c->bs = (uint8_t)(hi >> 4 & 1u);
    c->iip = 0;
    c->time.budget -= 2;
    return RL_OK;
}

static uint64_t entry_ext(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, RL_MCS48_ENTRY_EXTERNAL); }
static uint64_t entry_tim(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, RL_MCS48_ENTRY_TIMER); }

static const rl_fn_entry fns[] = {
    {RL_MCS48_ENTRY + RL_MCS48_ENTRY_EXTERNAL, 1, 0, entry_ext},
    {RL_MCS48_ENTRY + RL_MCS48_ENTRY_TIMER, 1, 0, entry_tim},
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
        ram = calloc(1, RL_MCS48_WINDOW);
    if (!ram || rl_core_init(&test_guest, rl_mcs48_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "mcs48-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(ram, 0, RL_MCS48_WINDOW);
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_mcs48_attach(b->k, b->t, &ints) != 0)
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

TEST(mcs48_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_mcs48_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK_EQ(RL_MCS48_ABI_VERSION, 1);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(c->p1, 0xFF);
    CHECK_EQ(c->p2, 0xFF);
    CHECK_EQ(rl_mcs48_psw(c), 0x08);
    rl_thread_free(t);
}

TEST(mcs48_psw_and_the_register_banks)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_mcs48_set_psw(&c, 0xD5);
    CHECK_EQ(c.cy, 1);
    CHECK_EQ(c.ac, 1);
    CHECK_EQ(c.f0, 0);
    CHECK_EQ(c.bs, 1);
    CHECK_EQ(c.sp, 5);
    CHECK_EQ(rl_mcs48_psw(&c), 0xDD);
    CHECK_EQ(rl_mcs48_reg_addr(&c, 0), 0x18);
    CHECK_EQ(rl_mcs48_reg_addr(&c, 7), 0x1F);
    c.bs = 0;
    CHECK_EQ(rl_mcs48_reg_addr(&c, 0), 0x00);
    CHECK_EQ(rl_mcs48_reg_addr(&c, 9), 0x01);
}

TEST(mcs48_external_comes_before_timer_and_iip_holds_both)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_mcs48_request(&c, 1), -1);
    c.xie = 1;
    CHECK_EQ(rl_mcs48_request(&c, 0), -1);
    CHECK_EQ(rl_mcs48_request(&c, 1), (int)RL_MCS48_ENTRY_EXTERNAL);
    c.tovf = 1;
    CHECK_EQ(rl_mcs48_request(&c, 0), -1);
    c.tie = 1;
    CHECK_EQ(rl_mcs48_request(&c, 1), (int)RL_MCS48_ENTRY_EXTERNAL);
    CHECK_EQ(rl_mcs48_request(&c, 0), (int)RL_MCS48_ENTRY_TIMER);
    c.xie = 0;
    CHECK_EQ(rl_mcs48_request(&c, 1), (int)RL_MCS48_ENTRY_TIMER);
    c.iip = 1;
    CHECK_EQ(rl_mcs48_request(&c, 1), -1);
    CHECK_EQ(rl_mcs48_request(&c, 0), -1);
}

TEST(mcs48_the_event_counter_counts_t1_falling_edges_and_overflows)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_mcs48_count(&c, 1);
    rl_mcs48_count(&c, 0);
    CHECK_EQ(c.t, 0);
    c.cen = 1;
    c.t = 0xFE;
    rl_mcs48_count(&c, 1);
    CHECK_EQ(c.t, 0xFE);
    rl_mcs48_count(&c, 0);
    CHECK_EQ(c.t, 0xFF);
    rl_mcs48_count(&c, 0);
    CHECK_EQ(c.t, 0xFF);
    rl_mcs48_count(&c, 1);
    rl_mcs48_count(&c, 0);
    CHECK_EQ(c.t, 0);
    CHECK_EQ(c.tf, 1);
    CHECK_EQ(c.tovf, 0);
    c.tf = 0;
    c.tie = 1;
    c.t = 0xFF;
    rl_mcs48_count(&c, 1);
    rl_mcs48_count(&c, 0);
    CHECK_EQ(c.t, 0);
    CHECK_EQ(c.tf, 1);
    CHECK_EQ(c.tovf, 1);
}

TEST(mcs48_a_timer_overflow_enters_at_the_sync_point_and_retr_returns)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sp = 2;
    c->cy = 1;
    c->bs = 1;
    c->tie = 1;
    c->tovf = 1;
    CHECK_EQ(rl_sync(c, ram, 0x9AB), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.kind[0], RL_MCS48_ENTRY_TIMER);
    CHECK_EQ(mc.ret[0], 0x9AB);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(mc.ack_kind[0], RL_MCS48_ENTRY_TIMER);
    CHECK_EQ(ram[RL_MCS48_RAM + 0x0C], 0xAB);
    CHECK_EQ(ram[RL_MCS48_RAM + 0x0D], 0x99);
    CHECK_EQ(rl_mcs48_stack_top(c, ram), 0x9AB);
    CHECK_EQ(c->sp, 2);
    CHECK_EQ(c->iip, 0);
    CHECK_EQ(c->tovf, 0);
    CHECK_EQ(c->cy, 1);
    CHECK_EQ(c->bs, 1);
    CHECK_EQ(rl_sched_cycles(b.k), 4);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    done(&b);
}

TEST(mcs48_external_is_taken_first_then_timer_and_iip_blocks_nesting)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->xie = 1;
    c->tie = 1;
    c->tovf = 1;
    mc.int_pin = 1;
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_OK);
    CHECK_EQ(mc.runs, 2);
    CHECK_EQ(mc.kind[0], RL_MCS48_ENTRY_EXTERNAL);
    CHECK_EQ(mc.kind[1], RL_MCS48_ENTRY_TIMER);
    c->iip = 1;
    c->tovf = 1;
    mc.int_pin = 1;
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_OK);
    CHECK_EQ(mc.runs, 2);
    done(&b);
}

TEST(mcs48_the_counter_is_sampled_at_sync_points_and_can_interrupt)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->cen = 1;
    c->tie = 1;
    c->t = 0xFF;
    mc.t1 = 1;
    CHECK_EQ(rl_sync(c, ram, 0x200), RL_OK);
    CHECK_EQ(mc.runs, 0);
    mc.t1 = 0;
    CHECK_EQ(rl_sync(c, ram, 0x200), RL_OK);
    CHECK_EQ(c->t, 0);
    CHECK_EQ(c->tf, 1);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.kind[0], RL_MCS48_ENTRY_TIMER);
    done(&b);
}

TEST(mcs48_a_handler_that_returns_elsewhere_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->tie = 1;
    c->tovf = 1;
    mc.back_to = 0x345;
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x345);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 1);
    done(&b);
}

static struct {
    uint8_t xaddr, xval, port, pval, prog;
    unsigned outs, t0clk;
    uint64_t at;
} bl;

static uint8_t b_movx_read(void *o, uint8_t a, uint64_t now)
{
    (void)o;
    bl.at = now;
    return (uint8_t)(a ^ 0x5A);
}
static void b_movx_write(void *o, uint8_t a, uint8_t v, uint64_t now)
{
    (void)o;
    bl.xaddr = a;
    bl.xval = v;
    bl.at = now;
}
static uint8_t b_in(void *o, unsigned p, uint64_t now)
{
    (void)o;
    (void)now;
    return (uint8_t)(0x10u + p);
}
static void b_out(void *o, unsigned p, uint8_t v, uint64_t now)
{
    (void)o;
    (void)now;
    bl.port = (uint8_t)p;
    bl.pval = v;
    bl.outs++;
}
static void b_prog(void *o, uint8_t level, uint64_t now)
{
    (void)o;
    (void)now;
    bl.prog = level;
}
static uint8_t b_test(void *o, unsigned pin, uint64_t now)
{
    (void)o;
    (void)now;
    return pin == 1 ? 7 : 0;
}
static void b_t0clk(void *o, uint64_t now)
{
    (void)o;
    (void)now;
    bl.t0clk++;
}

TEST(mcs48_the_bus_device_maps_every_device_address)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    static const rl_mcs48_bus bus = {.movx_read = b_movx_read,
                                     .movx_write = b_movx_write,
                                     .port_in = b_in,
                                     .port_out = b_out,
                                     .prog = b_prog,
                                     .test = b_test,
                                     .t0_clock = b_t0clk};
    static rl_mcs48_bus_device dev;
    memset(&bl, 0, sizeof bl);
    CHECK_EQ(rl_mcs48_bus_map(b.s, &dev, &bus), 0);
    rl_ctx *c = b.c;
    c->time.budget -= 7;
    CHECK_EQ(rl_io_read(c, ram, RL_MCS48_XRAM + 0x21, 1), 0x21 ^ 0x5A);
    CHECK_EQ(bl.at, 7);
    rl_io_write(c, ram, RL_MCS48_XRAM + 0x33, 1, 0x44);
    CHECK_EQ(bl.xaddr, 0x33);
    CHECK_EQ(bl.xval, 0x44);
    CHECK_EQ(rl_io_read(c, ram, RL_MCS48_PORT2, 1), 0x12);
    rl_io_write(c, ram, RL_MCS48_PORT1, 1, 0x99);
    CHECK_EQ(bl.port, 1);
    CHECK_EQ(bl.pval, 0x99);
    rl_io_write(c, ram, RL_MCS48_PROG, 1, 1);
    CHECK_EQ(bl.prog, 1);
    CHECK_EQ(rl_io_read(c, ram, RL_MCS48_T1, 1), 1);
    CHECK_EQ(rl_io_read(c, ram, RL_MCS48_T0, 1), 0);
    CHECK_EQ(rl_io_read(c, ram, RL_MCS48_INT, 1), 0);
    rl_io_write(c, ram, RL_MCS48_T0CLK, 1, 1);
    CHECK_EQ(bl.t0clk, 1);
    CHECK_EQ(bl.outs, 1);
    done(&b);
}
