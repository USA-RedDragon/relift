/**
 * @file test_f8.c
 * @brief The F8 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout, W, interrupt
 * gating by ICB and by the sync point after a privileged instruction, the
 * entry with PC1 and the vector, the return through PC1, a handler that
 * returns elsewhere, the bus device, and indirect calls and jumps into a
 * fragment entry, which dispatches on pc. This binary links the core and the
 * F8 layer only.
 */
#include "f8.h"
#include "runner.h"

#include <stdlib.h>

static const rl_guest_desc test_guest = {
    .name = "f8-test",
    .page_size = 0x1000,
    .address_bits = 17,
    .tick_hz = 1789772,
};

static uint8_t *ram;

static struct {
    uint8_t req;
    unsigned acks;
    unsigned runs;
    uint16_t ret[8];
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

static const rl_f8_ints ints = {.request = mc_req, .ack = mc_ack};

/** @brief The entry block as the lifted one behaves (PC1 takes the return address, ICB clears), then the handler's POP. */
static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    mc.ret[mc.runs++ & 7u] = c->pc;
    c->pc1 = c->pc;
    c->icb = 0;
    c->time.budget -= 26;
    c->pc1 = mc.back_to ? mc.back_to : c->pc1;
    return RL_OK;
}

static uint16_t part_ran;

/** @brief A lifted function's part as the emitter shapes it: one body with an entry at 0x0900 and a fragment entry at 0x0940, picked by pc. */
static uint64_t part(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    switch (c->pc) {
    case 0x0940:
        part_ran = 0x0940;
        break;
    default:
        part_ran = 0x0900;
        break;
    }
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_F8_ENTRY + RL_F8_ENTRY_VECTORED, 1, 0, entry},
    {0x0900, 0x40, 0, part},
    {0x0940, 0x10, RL_FN_FRAGMENT, part},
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
        ram = calloc(1, RL_F8_WINDOW);
    if (!ram || rl_core_init(&test_guest, rl_f8_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "f8-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(ram, 0, RL_F8_WINDOW);
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_f8_attach(b->k, b->t, &ints) != 0)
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

TEST(f8_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_f8_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK_EQ(RL_F8_ABI_VERSION, 1);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(rl_f8_w(c), 0);
    rl_thread_free(t);
}

TEST(f8_w_round_trips)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_f8_set_w(&c, 0x15);
    CHECK_EQ(c.ws, 1);
    CHECK_EQ(c.wc, 0);
    CHECK_EQ(c.wz, 1);
    CHECK_EQ(c.wo, 0);
    CHECK_EQ(c.icb, 1);
    CHECK_EQ(rl_f8_w(&c), 0x15);
    rl_f8_set_w(&c, 0xEA);
    CHECK_EQ(rl_f8_w(&c), 0x0A);
}

TEST(f8_requests_are_gated_by_icb_and_the_privileged_hold)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK(!rl_f8_request(&c, 1));
    c.icb = 1;
    CHECK(!rl_f8_request(&c, 0));
    CHECK(rl_f8_request(&c, 1));
    c.hold = 1;
    CHECK(!rl_f8_request(&c, 1));
}

TEST(f8_an_interrupt_enters_with_pc1_and_returns_through_it)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    mc.req = 1;
    CHECK_EQ(rl_sync(c, ram, 0x0812), RL_OK);
    CHECK_EQ(mc.runs, 0);
    c->icb = 1;
    CHECK_EQ(rl_sync(c, ram, 0x0812), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x0812);
    CHECK_EQ(c->pc1, 0x0812);
    CHECK_EQ(c->icb, 0);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(rl_sched_cycles(b.k), 26);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    done(&b);
}

TEST(f8_no_interrupt_after_a_privileged_instruction_but_after_the_next)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->icb = 1;
    mc.req = 1;
    CHECK_EQ(rl_f8_sync_hold(c, ram, 0x1000), RL_OK);
    CHECK_EQ(mc.runs, 0);
    CHECK_EQ(c->hold, 0);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x1001), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.ret[0], 0x1001);
    done(&b);
}

TEST(f8_a_handler_that_returns_elsewhere_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->icb = 1;
    mc.req = 1;
    mc.back_to = 0x4321;
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x4321);
    done(&b);
}

TEST(f8_an_indirect_call_into_a_fragment_runs_the_fragment)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->pc = 0x0802;
    part_ran = 0;
    rl_fn f = rl_indirect(c, 0x0940);
    CHECK(f == part);
    CHECK_EQ(f(c, ram), RL_OK);
    CHECK_EQ(part_ran, 0x0940);
    CHECK_EQ(c->target, 0x0940);
    f = rl_indirect(c, 0x0900);
    CHECK_EQ(f(c, ram), RL_OK);
    CHECK_EQ(part_ran, 0x0900);
    done(&b);
}

TEST(f8_a_jump_into_a_fragment_runs_the_fragment)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->pc = 0x0802;
    part_ran = 0;
    rl_fn f = rl_jump_find(c, 0x0940);
    CHECK(f == part);
    CHECK_EQ(f(c, ram), RL_OK);
    CHECK_EQ(part_ran, 0x0940);
    CHECK(rl_jump_find(c, 0x0A00) == NULL);
    CHECK_EQ(c->target, 0x0A00);
    done(&b);
}

static struct {
    uint8_t port, val;
    uint64_t at;
} bl;

static uint8_t b_in(void *o, uint8_t p, uint64_t now)
{
    (void)o;
    bl.at = now;
    return (uint8_t)(p + 0x40u);
}
static void b_out(void *o, uint8_t p, uint8_t v, uint64_t now)
{
    (void)o;
    (void)now;
    bl.port = p;
    bl.val = v;
}
static uint16_t b_vec(void *o, uint64_t now)
{
    (void)o;
    (void)now;
    return 0x0A80;
}

TEST(f8_the_bus_device_maps_the_ports_and_the_vector)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    static const rl_f8_bus bus = {.port_in = b_in, .port_out = b_out, .vector = b_vec};
    static rl_f8_bus_device dev;
    memset(&bl, 0, sizeof bl);
    CHECK_EQ(rl_f8_bus_map(b.s, &dev, &bus), 0);
    rl_ctx *c = b.c;
    c->time.budget -= 12;
    CHECK_EQ(rl_io_read(c, ram, RL_F8_PORT + 5, 1), 0x45);
    CHECK_EQ(bl.at, 12);
    rl_io_write(c, ram, RL_F8_PORT + 1, 1, 0x77);
    CHECK_EQ(bl.port, 1);
    CHECK_EQ(bl.val, 0x77);
    CHECK_EQ(rl_io_read(c, ram, RL_F8_VECTOR, 1), 0x80);
    CHECK_EQ(rl_io_read(c, ram, RL_F8_VECTOR + 1, 1), 0x0A);
    done(&b);
}
