/**
 * @file test_v30mz.c
 * @brief The V30MZ CPU layer over the core and the device scheduler with a
 * synthetic interrupt controller that is no real machine: the bus clock
 * rule of a word's second byte, the PSW image, interrupt entry with IE and
 * the stored return address, the return hook, and HLT ended by a request
 * whatever IE is.
 */
#include "runner.h"
#include "v30mz.h"

#include <string.h>

static const rl_guest_desc test_guest = {.name = "v30mz-test", .page_size = 0x1000, .address_bits = 36, .tick_hz = 3072000};

static struct {
    int vector;
    bool stop;
    rl_sched *s;
    rl_sched_cpu *k;
    struct rl_thread *t;
    rl_ctx *c;
    rl_event ev;
} g;

static int req(void *o)
{
    (void)o;
    return g.vector;
}

static bool stop(void *o)
{
    (void)o;
    return g.stop;
}

static const rl_v30mz_ints ints = {.request = req, .stopping = stop};

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    g.vector = 0x26;
    rl_v30mz_update(g.c);
}

static int setup(void)
{
    memset(&g, 0, sizeof g);
    g.vector = -1;
    if (!rl_core_cpu() && rl_core_init(&test_guest, rl_v30mz_cpu()) != 0)
        return -1;
    g.s = rl_sched_create(NULL);
    g.t = rl_thread_alloc();
    if (!g.s || !g.t)
        return -1;
    g.k = rl_sched_add_cpu(g.s, 1);
    if (!g.k || rl_v30mz_attach(g.k, g.t, &ints) != 0)
        return -1;
    g.c = g.t->ctx;
    rl_thread_bind(g.t);
    return 0;
}

static void teardown(void)
{
    rl_sched_destroy(g.s);
    rl_thread_free(g.t);
}

TEST(context_starts_at_reset_with_md_set)
{
    CHECK(setup() == 0);
    CHECK_EQ(g.c->cs, 0xFFFF);
    CHECK_EQ(g.c->psw, RL_V30MZ_PSW_MD);
    CHECK_EQ(rl_v30mz_psw(g.c), 0xF002);
    CHECK_EQ(rl_v30mz_linear(0xFFFF, 0x0010), 0x00000);
    CHECK_EQ(rl_v30mz_linear(0x4000, 0x0123), 0x40123);
    teardown();
}

TEST(a_word_second_byte_costs_a_cycle_only_on_an_8_bit_bus_or_an_even_address)
{
    CHECK(setup() == 0);
    int64_t b = 100;
    g.c->mem_speed[0] = RL_V30MZ_BUS_WORD | 1u;
    g.c->mem_speed[1] = 2u;
    rl_v30mz_bus(g.c, &b, 0x00100, 0);
    rl_v30mz_bus(g.c, &b, 0x00101, 1);
    CHECK_EQ(b, 99);
    rl_v30mz_bus(g.c, &b, 0x00102, 1);
    CHECK_EQ(b, 98);
    rl_v30mz_bus(g.c, &b, 0x10001, 0);
    rl_v30mz_bus(g.c, &b, 0x10002, 1);
    CHECK_EQ(b, 94);
    g.c->io_speed[0] = RL_V30MZ_BUS_WORD | 1u;
    g.c->io_speed[1] = 2u;
    rl_v30mz_port(g.c, &b, RL_V30MZ_PORTS + 0xB0u, 0);
    rl_v30mz_port(g.c, &b, RL_V30MZ_PORTS + 0xB1u, 1);
    CHECK_EQ(b, 93);
    rl_v30mz_port(g.c, &b, RL_V30MZ_PORTS + 0xC0u, 0);
    rl_v30mz_port(g.c, &b, RL_V30MZ_PORTS + 0xC1u, 1);
    CHECK_EQ(b, 89);
    teardown();
}

TEST(a_request_is_taken_only_with_ie_and_stores_the_return_address)
{
    CHECK(setup() == 0);
    rl_irq_hook *h = rl_v30mz_irq_hook();
    static uint8_t mem[0x100000];
    CHECK(h(g.c, mem, 0x40000123u) == RL_NO_IRQ);
    g.vector = 0x26;
    CHECK(h(g.c, mem, 0x40000123u) == RL_NO_IRQ);
    g.c->psw |= RL_V30MZ_PSW_IE;
    CHECK(h(g.c, mem, 0x40000123u) == RL_V30MZ_ENTRY + 0x26u);
    CHECK_EQ(g.c->ret, 0x0123);
    CHECK_EQ(g.c->cs, 0x4000);
    teardown();
}

TEST(hlt_ends_at_a_request_with_ie_clear)
{
    CHECK(setup() == 0);
    static uint8_t mem[0x100000];
    g.ev = (rl_event){.fire = fire};
    rl_sched_run(g.k);
    rl_sched_post(g.s, &g.ev, 1000);
    rl_v30mz_wait(g.c, mem);
    CHECK_EQ(g.vector, 0x26);
    CHECK(rl_sched_cycles(g.k) >= 1000);
    CHECK_EQ(g.c->halted, 0);
    teardown();
}
