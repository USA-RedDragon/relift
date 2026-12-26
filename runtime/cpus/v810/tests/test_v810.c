/**
 * @file test_v810.c
 * @brief The V810 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout and the PSW,
 * the acceptance rule (fatal, NMI unless NP, level against PSW.I while ID, EP
 * and NP are clear), an interrupt entered at a sync point and RETI's return
 * through EIPC, the NMI's through FEPC, a handler that returns elsewhere,
 * a pending fatal exception, HALT woken by a timed request and HALT that can
 * never end, and IN and OUT. This binary links the core and the V810 layer
 * only.
 */
#include "v810.h"
#include "runner.h"

#include <stdlib.h>

static const rl_guest_desc test_guest = {
    .name = "v810-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = 20000000,
};

static uint8_t ram[0x1000];

static struct {
    int level;
    int nmi;
    unsigned acks, ack_kind, ack_level;
    unsigned runs;
    uint32_t saved[8];
    unsigned kind[8];
    uint32_t back_to;
    uint32_t io_addr, io_value, io_size;
} mc;

static int mc_level(void *o)
{
    (void)o;
    return mc.level;
}

static int mc_nmi(void *o)
{
    (void)o;
    return mc.nmi;
}

static void mc_ack(void *o, unsigned kind, unsigned level)
{
    (void)o;
    mc.acks++;
    mc.ack_kind = kind;
    mc.ack_level = level;
    if (kind == RL_V810_ENTRY_INTERRUPT)
        mc.level = -1;
    else
        mc.nmi = 0;
}

static uint32_t mc_in(void *o, uint32_t addr, unsigned size)
{
    (void)o;
    return addr * 3u + size;
}

static void mc_out(void *o, uint32_t addr, unsigned size, uint32_t value)
{
    (void)o;
    mc.io_addr = addr;
    mc.io_size = size;
    mc.io_value = value;
}

static const rl_v810_ints ints = {.level = mc_level, .nmi = mc_nmi, .ack = mc_ack, .in = mc_in, .out = mc_out};

/** @brief An interrupt entry block as the lifted one behaves, then a handler that runs RETI. */
static uint64_t entry_int(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    unsigned i = mc.runs++ & 7u;
    mc.kind[i] = RL_V810_ENTRY_INTERRUPT;
    mc.saved[i] = c->ret;
    c->eipc = c->ret;
    c->eipsw = rl_v810_psw(c);
    c->ecr = (c->ecr & 0xFFFF0000u) | 0xFE10u;
    c->il = 2;
    c->psw |= RL_V810_PSW_EP | RL_V810_PSW_ID;
    c->time.budget -= RL_V810_ENTRY_CLOCKS;
    if (mc.back_to)
        c->eipc = mc.back_to;
    rl_v810_set_psw(c, c->eipsw);
    c->time.budget -= 10;
    return RL_OK;
}

static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    unsigned i = mc.runs++ & 7u;
    mc.kind[i] = RL_V810_ENTRY_NMI;
    mc.saved[i] = c->ret;
    c->fepc = c->ret;
    c->fepsw = rl_v810_psw(c);
    c->psw |= RL_V810_PSW_NP | RL_V810_PSW_ID;
    rl_v810_set_psw(c, c->fepsw);
    return RL_OK;
}

static uint64_t entry_fatal(rl_ctx *c, uint8_t *mem)
{
    unsigned i = mc.runs++ & 7u;
    mc.kind[i] = RL_V810_ENTRY_FATAL;
    mc.saved[i] = c->ret;
    rl_st32(mem, 0, 0xFFFF0000u | 0xFF90u);
    rl_st32(mem, 4, rl_v810_psw(c));
    rl_st32(mem, 8, c->ret);
    rl_v810_fatal(c, mem);
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_V810_ENTRY_PC(RL_V810_ENTRY_INTERRUPT, 1), 2, 0, entry_int},
    {RL_V810_ENTRY_PC(RL_V810_ENTRY_NMI, 0), 2, 0, entry_nmi},
    {RL_V810_ENTRY_PC(RL_V810_ENTRY_FATAL, 0xFF90), 2, 0, entry_fatal},
};

typedef struct boot {
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    rl_ctx *c;
} boot_t;

static int boot(boot_t *b)
{
    if (rl_core_init(&test_guest, rl_v810_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "v810-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    mc.level = -1;
    memset(ram, 0, sizeof ram);
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_v810_attach(b->k, b->t, &ints) != 0)
        return -1;
    b->c = b->t->ctx;
    b->c->psw = 0;
    rl_sched_run(b->k);
    return 0;
}

static void done(boot_t *b)
{
    rl_sched_destroy(b->s);
    rl_thread_free(b->t);
}

TEST(v810_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_v810_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK_EQ(RL_V810_ABI_VERSION, 2);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK_EQ(rl_v810_psw(c), 0x8000u);
    CHECK_EQ(c->ecr, 0xFFF0u);
    CHECK_EQ(c->pir, 0x8100u);
    rl_thread_free(t);
}

TEST(v810_psw_splits_and_joins_like_ldsr_and_stsr)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_v810_set_psw(&c, 0xFFFFFFFFu);
    CHECK_EQ(c.psw, 0xF00Fu);
    CHECK_EQ(c.fpf, 0x3F);
    CHECK_EQ(c.il, 0xF);
    CHECK_EQ(rl_v810_psw(&c), 0x000FF3FFu);
    rl_v810_set_psw(&c, 0x00051234u);
    CHECK_EQ(rl_v810_psw(&c), 0x00051234u & 0x000FF3FFu);
    CHECK_EQ(c.il, 5);
}

TEST(v810_acceptance_follows_the_level_and_the_psw)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_v810_request(&c, -1, 0), RL_NO_IRQ);
    CHECK_EQ(rl_v810_request(&c, 0, 0), RL_V810_ENTRY_PC(RL_V810_ENTRY_INTERRUPT, 0));
    c.il = 4;
    CHECK_EQ(rl_v810_request(&c, 3, 0), RL_NO_IRQ);
    CHECK_EQ(rl_v810_request(&c, 4, 0), RL_V810_ENTRY_PC(RL_V810_ENTRY_INTERRUPT, 4));
    CHECK_EQ(rl_v810_request(&c, 15, 0), RL_V810_ENTRY_PC(RL_V810_ENTRY_INTERRUPT, 15));
    c.psw = RL_V810_PSW_ID;
    CHECK_EQ(rl_v810_request(&c, 15, 0), RL_NO_IRQ);
    CHECK_EQ(rl_v810_request(&c, 15, 1), RL_V810_ENTRY_PC(RL_V810_ENTRY_NMI, 0));
    c.psw = RL_V810_PSW_EP;
    CHECK_EQ(rl_v810_request(&c, 15, 0), RL_NO_IRQ);
    c.psw = RL_V810_PSW_NP;
    CHECK_EQ(rl_v810_request(&c, 15, 1), RL_NO_IRQ);
    c.fatal = RL_V810_FATAL_TAG | 0xFF80u;
    CHECK_EQ(rl_v810_request(&c, 15, 1), RL_V810_ENTRY_PC(RL_V810_ENTRY_FATAL, 0xFF80));
    c.psw = 0;
    c.il = 0;
    rl_v810_set_psw(&c, 0);
    c.fatal = 0;
    c.req = 2;
    CHECK(rl_v810_due(&c));
    c.psw = RL_V810_PSW_ID;
    CHECK(!rl_v810_due(&c));
    c.nmi_req = 1;
    CHECK(rl_v810_due(&c));
}

TEST(v810_an_interrupt_enters_at_the_sync_point_and_reti_returns_through_eipc)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->psw = RL_V810_PSW_Z | RL_V810_PSW_CY;
    mc.level = 1;
    rl_v810_update(c);
    CHECK_EQ(c->req, 2);
    CHECK_EQ(rl_sync(c, ram, 0x07000120u), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.kind[0], RL_V810_ENTRY_INTERRUPT);
    CHECK_EQ(mc.saved[0], 0x07000120u);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(mc.ack_level, 1);
    CHECK_EQ(c->eipc, 0x07000120u);
    CHECK_EQ(c->eipsw, RL_V810_PSW_Z | RL_V810_PSW_CY);
    CHECK_EQ(c->psw, RL_V810_PSW_Z | RL_V810_PSW_CY);
    CHECK_EQ(c->depth, 0);
    CHECK_EQ(c->req, 0);
    CHECK_EQ(rl_sched_cycles(b.k), RL_V810_ENTRY_CLOCKS + 10u);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    done(&b);
}

TEST(v810_a_masked_level_waits_and_a_handler_that_returns_elsewhere_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->psw = RL_V810_PSW_ID;
    mc.level = 1;
    rl_v810_update(c);
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_OK);
    CHECK_EQ(mc.runs, 0);
    c->psw = 0;
    mc.back_to = 0x07000400u;
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x07000400u);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 1);
    done(&b);
}

TEST(v810_the_nmi_returns_through_fepc_and_np_holds_it)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->psw = RL_V810_PSW_ID;
    mc.nmi = 1;
    rl_v810_update(c);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.kind[0], RL_V810_ENTRY_NMI);
    CHECK_EQ(c->fepc, 0x2000u);
    CHECK_EQ(mc.ack_kind, RL_V810_ENTRY_NMI);
    c->psw = RL_V810_PSW_NP;
    mc.nmi = 1;
    rl_v810_update(c);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(mc.runs, 1);
    done(&b);
}

TEST(v810_a_fatal_exception_runs_the_fatal_entry_and_stops)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->fatal = RL_V810_FATAL_TAG | 0xFF90u;
    c->ret = 0x07000010u;
    CHECK_EQ(rl_sync(c, ram, 0x07000012u), RL_PENDING);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.kind[0], RL_V810_ENTRY_FATAL);
    CHECK_EQ(c->fatal, 0);
    CHECK_EQ(c->halted, RL_V810_STOPPED);
    CHECK_EQ(rl_ld32(ram, 0), 0xFFFFFF90u);
    CHECK_EQ(rl_ld32(ram, 8), 0x07000010u);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    done(&b);
}

static void raise_level(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    mc.level = 1;
    rl_v810_update(e->opaque);
}

TEST(v810_halt_waits_for_a_request_the_cpu_accepts)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    static rl_event ev;
    memset(&ev, 0, sizeof ev);
    ev.fire = raise_level;
    ev.opaque = c;
    rl_sched_post(b.s, &ev, 5000);
    rl_v810_halt(c, ram);
    CHECK_EQ(c->halted, RL_V810_RUNNING);
    CHECK(rl_sched_now(b.k) >= 5000u);
    CHECK_EQ(c->req, 2);
    CHECK_EQ(rl_sync(c, ram, 0x07000022u), RL_OK);
    CHECK_EQ(mc.runs, 1);
    CHECK_EQ(mc.saved[0], 0x07000022u);
    done(&b);
}

TEST(v810_halt_with_nothing_to_end_it_stops_the_guest)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->psw = RL_V810_PSW_ID;
    rl_v810_halt(c, ram);
    CHECK_EQ(c->halted, RL_V810_STOPPED);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_sync(c, ram, 0x100), RL_PENDING);
    done(&b);
}

TEST(v810_in_and_out_reach_the_machine)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    CHECK_EQ(rl_v810_in(c, ram, 0x100, 2), 0x302u);
    rl_v810_out(c, ram, 0x204, 4, 0xDEADBEEFu);
    CHECK_EQ(mc.io_addr, 0x204u);
    CHECK_EQ(mc.io_size, 4);
    CHECK_EQ(mc.io_value, 0xDEADBEEFu);
    done(&b);
}
