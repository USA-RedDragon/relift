/**
 * @file test_s1c88.c
 * @brief The S1C88 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout, the block
 * addresses, acceptance by priority level against I1 I0, the hold after an
 * instruction that writes SC, the entry with the return address and the
 * level, the return through the stacked address and bank, a handler that
 * returns elsewhere, HALT and SLP woken by a timed request, and the bus
 * device. This binary links the core and the S1C88 layer only.
 */
#include "runner.h"
#include "s1c88.h"

#include <stdlib.h>

static const rl_guest_desc test_guest = {
    .name = "s1c88-test",
    .page_size = 0x1000,
    .address_bits = 25,
    .tick_hz = 4000000,
};

#define RAM_SIZE 0x10000u

static uint8_t *ram;

static struct {
    uint8_t level;
    uint8_t entry;
    unsigned acks;
    uint8_t acked;
    unsigned runs;
    uint16_t ret[8];
    uint8_t lvl[8];
    uint16_t back_to;
    int osc[4];
    unsigned oscs;
} mc;

static uint8_t mc_pending(void *o, uint8_t *entry)
{
    (void)o;
    *entry = mc.entry;
    return mc.level;
}

static void mc_ack(void *o, uint8_t entry)
{
    (void)o;
    mc.acks++;
    mc.acked = entry;
    mc.level = 0;
}

static void mc_osc(void *o, int running)
{
    (void)o;
    mc.osc[mc.oscs++ & 3u] = running;
}

static const rl_s1c88_ints ints = {.pending = mc_pending, .ack = mc_ack, .oscillator = mc_osc};

/** @brief The entry block as the lifted one behaves (CB, the return address and SC pushed, I1 I0 set), then RETE. */
static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    mc.ret[mc.runs & 7u] = c->ret;
    mc.lvl[mc.runs & 7u] = c->lvl;
    mc.runs++;
    uint16_t back = mc.back_to ? mc.back_to : c->ret;
    mem[(uint16_t)(c->sp - 1u)] = c->cb;
    mem[(uint16_t)(c->sp - 2u)] = (uint8_t)(back >> 8);
    mem[(uint16_t)(c->sp - 3u)] = (uint8_t)back;
    mem[(uint16_t)(c->sp - 4u)] = c->sc;
    if (c->lvl) {
        c->sc = (uint8_t)((c->sc & 0x3Fu) | (unsigned)c->lvl << 6);
        rl_s1c88_level(c, c->lvl);
    }
    c->time.budget -= 32;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_S1C88_ENTRY + RL_S1C88_VEC_NMI, 1, 0, entry},
    {RL_S1C88_ENTRY + 3, 1, 0, entry},
    {RL_S1C88_ENTRY + 9, 1, 0, entry},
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
        ram = calloc(1, RAM_SIZE);
    if (!ram || rl_core_init(&test_guest, rl_s1c88_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "s1c88-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(ram, 0, RAM_SIZE);
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_s1c88_attach(b->k, b->t, &ints) != 0)
        return -1;
    b->c = b->t->ctx;
    b->c->sp = 0x2000;
    rl_sched_run(b->k);
    return 0;
}

static void done(boot_t *b)
{
    rl_sched_destroy(b->s);
    rl_thread_free(b->t);
}

TEST(s1c88_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_s1c88_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK_EQ(RL_S1C88_ABI_VERSION, 1);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(c->sc, 0xC0);
    rl_thread_free(t);
}

TEST(s1c88_block_addresses_follow_the_bank)
{
    CHECK_EQ(rl_s1c88_block(0x1234, 5), 0x1234);
    CHECK_EQ(rl_s1c88_block(0x8123, 0), RL_S1C88_BANK0 | 0x0123);
    CHECK_EQ(rl_s1c88_block(0x8123, 2), 0x10123);
    CHECK_EQ(rl_s1c88_block(0xFFFF, 0xFF), 0x7FFFFF);
    CHECK_EQ(rl_s1c88_logical(0x10123), 0x8123);
    CHECK_EQ(rl_s1c88_logical(RL_S1C88_BANK0 | 0x0123), 0x8123);
    CHECK_EQ(rl_s1c88_logical(RL_S1C88_HALF | 0x0456), 0x0456);
    uint8_t v[2] = {0x34, 0x92};
    CHECK_EQ(rl_s1c88_reset_pc(v), RL_S1C88_BANK0 | 0x1234);
}

TEST(s1c88_requests_are_accepted_above_the_mask_and_nmi_always)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    c.sc = 0x00;
    CHECK(rl_s1c88_accepts(&c, 1));
    CHECK(!rl_s1c88_accepts(&c, 0));
    c.sc = 0x40;
    CHECK(!rl_s1c88_accepts(&c, 1));
    CHECK(rl_s1c88_accepts(&c, 2));
    c.sc = 0x80;
    CHECK(!rl_s1c88_accepts(&c, 2));
    CHECK(rl_s1c88_accepts(&c, 3));
    c.sc = 0xC0;
    CHECK(!rl_s1c88_accepts(&c, 3));
    CHECK(rl_s1c88_accepts(&c, RL_S1C88_LEVEL_NMI));
    c.hold = 1;
    CHECK(!rl_s1c88_accepts(&c, RL_S1C88_LEVEL_NMI));
    CHECK_EQ(rl_s1c88_mask_after(4), 3);
    CHECK_EQ(rl_s1c88_mask_after(3), 3);
    CHECK_EQ(rl_s1c88_mask_after(2), 2);
    CHECK_EQ(rl_s1c88_mask_after(1), 1);
}

TEST(s1c88_an_interrupt_enters_with_the_return_address_and_level)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sc = 0xC0;
    c->cb = 2;
    mc.level = 2;
    mc.entry = 9;
    CHECK_EQ(rl_sync(c, ram, 0x10123), RL_OK);
    CHECK_EQ(mc.runs, 0);
    c->sc = 0x40;
    CHECK_EQ(rl_sync(c, ram, 0x10123), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x8123);
    CHECK_EQ(mc.lvl[0], 2);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(mc.acked, 9);
    CHECK_EQ(c->sc >> 6, 2);
    CHECK_EQ(c->entry, 0);
    CHECK_EQ(c->hold, 0);
    CHECK_EQ(rl_sched_cycles(b.k), 32);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    done(&b);
}

TEST(s1c88_nmi_is_taken_at_any_mask)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sc = 0xC0;
    mc.level = RL_S1C88_LEVEL_NMI;
    mc.entry = RL_S1C88_VEC_NMI;
    CHECK_EQ(rl_sync(c, ram, 0x0400), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.lvl[0], 3);
    CHECK_EQ(mc.ret[0], 0x0400);
    done(&b);
}

TEST(s1c88_no_interrupt_right_after_an_sc_write_but_after_the_next)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sc = 0xC0;
    mc.level = 1;
    mc.entry = 3;
    c->sc = 0x00;
    rl_s1c88_level(c, 0);
    CHECK_EQ(c->hold, 1);
    CHECK_EQ(rl_sync(c, ram, 0x1000), RL_OK);
    CHECK_EQ(mc.runs, 0);
    CHECK_EQ(c->hold, 0);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x1002), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x1002);
    done(&b);
}

TEST(s1c88_a_handler_that_returns_elsewhere_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sc = 0x00;
    c->cb = 3;
    mc.level = 3;
    mc.entry = 3;
    mc.back_to = 0x9000;
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x19000);
    done(&b);
}

static rl_event wake;

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    mc.level = 1;
    mc.entry = 3;
    rl_s1c88_update(e->opaque);
}

TEST(s1c88_halt_and_slp_wait_for_a_request)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->sc = 0x00;
    memset(&wake, 0, sizeof wake);
    wake.fire = fire;
    wake.opaque = c;
    rl_sched_post(b.s, &wake, 400);
    rl_s1c88_halt(c, ram);
    CHECK_EQ(c->halted, 0);
    CHECK_EQ(rl_sched_cycles(b.k), 400);
    CHECK_EQ(rl_sync(c, ram, 0x0100), RL_OK);
    CHECK_EQ(mc.runs, 1);
    c->sc = 0x00;
    rl_sched_post(b.s, &wake, rl_sched_cycles(b.k) + 100);
    rl_s1c88_sleep(c, ram);
    CHECK_EQ(mc.oscs, 2);
    CHECK_EQ(mc.osc[0], 0);
    CHECK_EQ(mc.osc[1], 1);
    CHECK_EQ(rl_sched_cycles(b.k), 532);
    done(&b);
}

static struct {
    uint32_t addr;
    uint8_t val;
    uint64_t at;
} bl;

static uint8_t b_read(void *o, uint32_t a, uint64_t now)
{
    (void)o;
    bl.at = now;
    return (uint8_t)(a + 0x40u);
}

static void b_write(void *o, uint32_t a, uint8_t v, uint64_t now)
{
    (void)o;
    (void)now;
    bl.addr = a;
    bl.val = v;
}

TEST(s1c88_the_bus_device_maps_a_range)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    static const rl_s1c88_bus bus = {.read = b_read, .write = b_write};
    static rl_s1c88_bus_device dev;
    memset(&bl, 0, sizeof bl);
    CHECK_EQ(rl_s1c88_bus_map(b.s, &dev, &bus, 0x2000, 0x100), 0);
    rl_ctx *c = b.c;
    c->time.budget -= 12;
    CHECK_EQ(rl_io_read(c, ram, 0x2005, 1), 0x45);
    CHECK_EQ(bl.at, 12);
    rl_io_write(c, ram, 0x2081, 1, 0x77);
    CHECK_EQ(bl.addr, 0x2081);
    CHECK_EQ(bl.val, 0x77);
    CHECK_EQ(rl_io_read(c, ram, 0x2010, 2), 0x5150);
    CHECK_EQ(rl_io_read(c, ram, 0x3000, 1) & 0xFF, 0xFF);
    done(&b);
}
