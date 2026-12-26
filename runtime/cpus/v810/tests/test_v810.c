/**
 * @file test_v810.c
 * @brief The V810 CPU layer over the core and the device scheduler with a
 * synthetic machine that is no real computer: context layout and the PSW,
 * the acceptance rule (fatal, NMI unless NP, level against PSW.I while ID, EP
 * and NP are clear), an interrupt entered at a sync point and RETI's return
 * through EIPC, the NMI's through FEPC, a handler that returns elsewhere,
 * a pending fatal exception, HALT woken by a timed request and HALT that can
 * never end, IN and OUT, and the instruction cache model: the fetch charge
 * with the cache off and on, misses, subblocks and a conflicting tag, and
 * CHCW's clear, dump and restore. This binary links the core and the V810
 * layer only.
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

static uint32_t mc_mem_read(void *o, uint32_t addr)
{
    (void)o;
    return rl_ld32(ram, addr & 0xFFCu);
}

static void mc_mem_write(void *o, uint32_t addr, uint32_t value)
{
    (void)o;
    rl_st32(ram, addr & 0xFFCu, value);
}

static const rl_v810_ints ints = {.level = mc_level,
                                  .nmi = mc_nmi,
                                  .ack = mc_ack,
                                  .in = mc_in,
                                  .out = mc_out,
                                  .mem_read = mc_mem_read,
                                  .mem_write = mc_mem_write};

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
    CHECK_EQ(RL_V810_ABI_VERSION, 3);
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

TEST(v810_a_fetch_with_the_cache_off_charges_the_second_halfword)
{
    static rl_ctx c;
    static rl_v810_icache k;
    memset(&c, 0, sizeof c);
    c.icache = &k;
    int64_t budget = 100;
    budget -= rl_v810_fetch(&c, 0x07000000u, 2, 3, 0);
    CHECK_EQ(budget, 100);
    budget -= rl_v810_fetch(&c, 0x07000002u, 4, 3, 0);
    CHECK_EQ(budget, 98);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 0);
}

TEST(v810_the_cache_fills_each_subblock_once_and_a_conflict_evicts_the_block)
{
    static rl_ctx c;
    static rl_v810_icache k;
    memset(&c, 0, sizeof c);
    memset(&k, 0, sizeof k);
    int64_t budget = 100;
    budget -= rl_v810_fetch(&c, 0x07000000u, 4, 3, 2);
    CHECK_EQ(budget, 100);
    c.icache = &k;
    budget -= rl_v810_fetch(&c, 0x07000000u, 4, 3, 2);
    CHECK_EQ(budget, 97);
    budget -= rl_v810_fetch(&c, 0x07000002u, 2, 3, 2);
    CHECK_EQ(budget, 97);
    budget -= rl_v810_fetch(&c, 0x07000006u, 4, 3, 2);
    CHECK_EQ(budget, 91);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 3);
    CHECK_EQ(rl_v810_icache_valid(&k, 1), 1);
    CHECK_EQ(k.tag[0], 0x07000000u >> 10);
    budget -= rl_v810_fetch(&c, 0x07000400u, 2, 2, 2);
    CHECK_EQ(budget, 89);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 1);
    CHECK_EQ(k.tag[0], 0x07000400u >> 10);
    budget -= rl_v810_fetch(&c, 0x07000004u, 2, 3, 2);
    CHECK_EQ(budget, 86);
}

TEST(v810_chcw_clears_dumps_and_restores_the_cache)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    static rl_v810_icache k;
    memset(&k, 0, sizeof k);
    c->icache = &k;
    for (uint32_t i = 0; i < 0x40u; i++)
        ram[i] = (uint8_t)(0x40u + i);
    int64_t budget = 10000;
    budget -= rl_v810_fetch(c, 0x00000000u, 4, 3, 2);
    budget -= rl_v810_fetch(c, 0x0000001Cu, 2, 3, 2);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 1);
    CHECK_EQ(rl_v810_icache_valid(&k, 3), 2);
    budget = 10000;
    rl_v810_cache(c, ram, &budget, 0x400u | 0x10u, 1);
    CHECK_EQ(budget, 10000 - 384 * 4);
    CHECK_EQ(rl_ld32(ram, 0x400u), rl_ld32(ram, 0));
    CHECK_EQ(rl_ld32(ram, 0x404u), 0u);
    CHECK_EQ(rl_ld32(ram, 0x41Cu), rl_ld32(ram, 0x1Cu));
    CHECK_EQ(rl_ld32(ram, 0x800u), 1u << 22);
    CHECK_EQ(rl_ld32(ram, 0x80Cu), 2u << 22);
    budget = 0;
    rl_v810_cache(c, ram, &budget, 0x00000000u | 0x00080000u | 0x00300000u | 0x01u, 0);
    CHECK_EQ(budget, 0);
    CHECK_EQ(rl_v810_icache_valid(&k, 3), 0);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 1);
    rl_v810_cache(c, ram, &budget, (0u << 20) | (200u << 8) | 0x01u, 0);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 0);
    rl_v810_cache(c, ram, &budget, 0x400u | 0x20u, 0);
    CHECK_EQ(budget, -384 * 2);
    CHECK_EQ(rl_v810_icache_valid(&k, 0), 1);
    CHECK_EQ(rl_v810_icache_valid(&k, 3), 2);
    CHECK_EQ(k.tag[3], 0u);
    budget = 0;
    rl_v810_cache(c, ram, &budget, 0x400u | 0x30u, 0);
    CHECK_EQ(budget, 0);
    done(&b);
}

static uint32_t ref_tag[RL_V810_ICACHE_BLOCKS];
static uint8_t ref_valid[RL_V810_ICACHE_BLOCKS];

static uint32_t ref_half(uint32_t a, uint32_t fill)
{
    unsigned i = (a >> 3) & (RL_V810_ICACHE_BLOCKS - 1u);
    uint8_t sub = (uint8_t)(1u << ((a >> 2) & 1u));
    if (ref_tag[i] != a >> 10) {
        ref_tag[i] = a >> 10;
        ref_valid[i] = 0;
    }
    if (ref_valid[i] & sub)
        return 0;
    ref_valid[i] |= sub;
    return fill;
}

static uint32_t ref_fetch(uint32_t pc, uint32_t len, uint32_t fill)
{
    uint32_t n = ref_half(pc, fill);
    if (len == 4u)
        n += ref_half(pc + 2u, fill);
    return n;
}

TEST(v810_the_fast_fetch_charges_what_every_halfword_lookup_charges_on_the_nec_tags)
{
    static rl_ctx c;
    static rl_v810_icache k;
    memset(&c, 0, sizeof c);
    memset(&k, 0, sizeof k);
    memset(ref_tag, 0, sizeof ref_tag);
    memset(ref_valid, 0, sizeof ref_valid);
    c.icache = &k;
    static const uint16_t lens[] = {2, 4, 2, 2, 4, 4, 2, 4, 2, 2, 4, 2};
    uint32_t paths[][3] = {{0x07000000u, 40, 0}, {0x07000006u, 12, 0}, {0x0700000Au, 20, 0},
                           {0x07000400u, 10, 0}, {0x07000002u, 30, 0}, {0x0700040Eu, 8, 0},
                           {0x07000FFAu, 16, 0}, {0x07000006u, 6, 0}};
    uint64_t fast = 0, ref = 0;
    unsigned steps = 0, misses = 0;
    for (int round = 0; round < 3; round++)
        for (size_t p = 0; p < sizeof paths / sizeof paths[0]; p++) {
            uint32_t pc = paths[p][0];
            for (uint32_t n = 0; n < paths[p][1]; n++, steps++) {
                uint32_t len = lens[(pc >> 1) % (sizeof lens / sizeof lens[0])];
                uint32_t a = rl_v810_fetch(&c, pc, len, 3, 2), b = ref_fetch(pc, len, 3);
                CHECK_EQ(a, b);
                fast += a;
                ref += b;
                misses += b != 0;
                pc += len;
            }
        }
    CHECK_EQ(fast, ref);
    CHECK(steps > 400);
    CHECK(misses > 20);
    for (unsigned i = 0; i < RL_V810_ICACHE_BLOCKS; i++) {
        CHECK_EQ(k.tag[i], ref_tag[i]);
        CHECK_EQ(rl_v810_icache_valid(&k, i), ref_valid[i]);
    }
}
