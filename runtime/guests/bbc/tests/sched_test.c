/**
 * @file sched_test.c
 * @brief The BBC machine's interrupt lines through the scheduler and the
 * real 6502 binding (rl_mos6502_attach): the system and user VIA timers and
 * the Master's ACCCON IRR raise and lower RL_MOS6502_LINE_IRQ as a level,
 * the 1770's INTRQ rising edge and the bus NMI raise RL_MOS6502_LINE_NMI
 * once, and the CPU's entry blocks run for each, through the machine's
 * pending and acknowledge hooks. The entry blocks are synthetic, written here.
 */
#include "machine.h"
#include "mos6502.h"
#include "runner.h"

#include <string.h>

static const rl_guest_desc test_guest = {
    .name = "bbc-sched-test",
    .page_size = 0x1000,
    .address_bits = 16,
    .tick_hz = 2000000,
};

static rl_bbc_machine m;
static uint8_t os[RL_BBC_OS_SIZE];

static struct {
    int irq_runs, nmi_runs;
    uint16_t ret;
} hs;

static bool release_irr;

static uint8_t pending(void *o)
{
    rl_bbc_machine *b = o;
    return (uint8_t)((b->irq ? RL_MOS6502_PEND_IRQ : 0u) | (b->nmi_pending ? RL_MOS6502_PEND_NMI : 0u));
}

static void ack(void *o, uint32_t bit)
{
    if (bit == RL_MOS6502_PEND_NMI)
        rl_bbc_take_nmi(o);
    else if (release_irr)
        rl_bbc_write(o, 0xFE34, 0, 0);
}

static int entry(rl_ctx *c, uint8_t *mem, int *count)
{
    (*count)++;
    hs.ret = c->ret;
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, &hs.irq_runs); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, &hs.nmi_runs); }

static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static rl_mos6502_ints ints;
static rl_sched *sched;
static rl_sched_cpu *cpu;
static struct rl_thread *thread;

static void boot(rl_bbc_model model)
{
    CHECK_EQ(rl_core_init(&test_guest, rl_mos6502_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "bbc-sched-test";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    memset(&hs, 0, sizeof hs);
    release_irr = false;
    memset(os, 0xEA, sizeof os);
    thread = rl_thread_alloc();
    sched = rl_sched_create(NULL);
    cpu = rl_sched_add_cpu(sched, 1);
    CHECK(thread && sched && cpu);
    rl_bbc_config cfg = {model, os, sizeof os, sched};
    CHECK(rl_bbc_power_on(&m, &cfg));
    ints.opaque = &m;
    ints.pending = pending;
    ints.ack = ack;
    CHECK_EQ(rl_mos6502_attach(cpu, thread, &ints), 0);
    thread->ctx->s = 0xFD;
    rl_sched_run(cpu);
}

static void unboot(void) { rl_bbc_power_off(&m); }

static bool line_raised(uint32_t line) { return (rl_sched_pending(cpu) >> line) & 1u; }

static void wr(uint16_t a, uint8_t v, uint64_t at) { rl_bbc_write(&m, a, v, at); }

TEST(user_via_timer_raises_and_lowers_the_scheduler_irq_line)
{
    boot(RL_BBC_B);
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    wr(0xFE6E, 0xC0, 0);
    wr(0xFE64, 10, 0);
    wr(0xFE65, 0, 0);
    CHECK(!rl_bbc_irq(&m, 4));
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    CHECK(rl_bbc_irq(&m, 100));
    CHECK(line_raised(RL_MOS6502_LINE_IRQ));
    CHECK(!line_raised(RL_MOS6502_LINE_NMI));
    rl_bbc_write(&m, 0xFE6D, 0x40, 100);
    CHECK(!rl_bbc_irq(&m, 101));
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    unboot();
}

TEST(system_via_and_user_via_timers_share_the_wired_or_irq_line)
{
    boot(RL_BBC_B);
    wr(0xFE4E, 0xC0, 0);
    wr(0xFE44, 10, 0);
    wr(0xFE45, 0, 0);
    wr(0xFE6E, 0xC0, 0);
    wr(0xFE64, 200, 0);
    wr(0xFE65, 0, 0);
    CHECK(rl_bbc_irq(&m, 60));
    CHECK(m.sys_irq);
    CHECK(!m.user_irq);
    CHECK(line_raised(RL_MOS6502_LINE_IRQ));
    rl_bbc_write(&m, 0xFE4D, 0x40, 60);
    CHECK(!rl_bbc_irq(&m, 62));
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    CHECK(rl_bbc_irq(&m, 800));
    CHECK(m.user_irq);
    CHECK(line_raised(RL_MOS6502_LINE_IRQ));
    rl_bbc_write(&m, 0xFE6D, 0x40, 800);
    CHECK(!rl_bbc_irq(&m, 802));
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    unboot();
}

TEST(master_acccon_irr_raises_the_irq_line_and_clearing_it_lowers_it)
{
    boot(RL_BBC_MASTER);
    wr(0xFE34, RL_BBC_ACC_IRR, 0);
    CHECK(line_raised(RL_MOS6502_LINE_IRQ));
    wr(0xFE34, 0, 0);
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    unboot();
    boot(RL_BBC_BPLUS);
    wr(0xFE34, 0x80, 0);
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    unboot();
}

TEST(irq_with_i_clear_enters_the_irq_block_and_the_ack_releases_the_level)
{
    boot(RL_BBC_MASTER);
    release_irr = true;
    rl_ctx *c = thread->ctx;
    c->fi = 0;
    wr(0xFE34, RL_BBC_ACC_IRR, 0);
    CHECK(rl_sched_clock(cpu)->budget <= 0);
    CHECK_EQ(rl_sync(c, m.ram, 0x0234), RL_OK);
    CHECK_EQ(hs.irq_runs, 1);
    CHECK_EQ(hs.nmi_runs, 0);
    CHECK_EQ(hs.ret, 0x0234);
    CHECK(!line_raised(RL_MOS6502_LINE_IRQ));
    unboot();
}

TEST(irq_with_i_set_is_not_taken)
{
    boot(RL_BBC_MASTER);
    rl_ctx *c = thread->ctx;
    c->fi = 1;
    wr(0xFE34, RL_BBC_ACC_IRR, 0);
    CHECK_EQ(rl_sync(c, m.ram, 0x0300), RL_OK);
    CHECK_EQ(hs.irq_runs, 0);
    unboot();
}

TEST(fdc_intrq_rising_edge_raises_the_nmi_line_once_and_the_ack_lowers_it)
{
    boot(RL_BBC_BPLUS);
    wr(0xFE80, 0x21, 0);
    CHECK(!line_raised(RL_MOS6502_LINE_NMI));
    rl_bbc_write(&m, 0xFE84, 0x0B, 10);
    rl_bbc_run_to(&m, 2000000);
    CHECK(m.fdc_irq);
    CHECK(line_raised(RL_MOS6502_LINE_NMI));
    CHECK(m.nmi_pending);
    rl_ctx *c = thread->ctx;
    c->fi = 1;
    CHECK_EQ(rl_sync(c, m.ram, 0x0400), RL_OK);
    CHECK_EQ(hs.nmi_runs, 1);
    CHECK_EQ(hs.irq_runs, 0);
    CHECK(!line_raised(RL_MOS6502_LINE_NMI));
    CHECK(!m.nmi_pending);
    CHECK(m.nmi_level);
    CHECK_EQ(rl_sync(c, m.ram, 0x0400), RL_OK);
    CHECK_EQ(hs.nmi_runs, 1);
    CHECK_EQ(rl_bbc_read(&m, 0xFE84, 2000002) & 0x01, 0);
    CHECK(!m.nmi_level);
    unboot();
}

TEST(a_second_nmi_edge_after_the_level_drops_raises_the_line_again)
{
    boot(RL_BBC_B);
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(line_raised(RL_MOS6502_LINE_NMI));
    CHECK(rl_bbc_take_nmi(&m));
    CHECK(!line_raised(RL_MOS6502_LINE_NMI));
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(!line_raised(RL_MOS6502_LINE_NMI));
    rl_bbc_set_bus_nmi(&m, false);
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(line_raised(RL_MOS6502_LINE_NMI));
    unboot();
}

TEST(nmi_runs_before_irq_when_both_are_pending_and_i_is_clear)
{
    boot(RL_BBC_MASTER);
    release_irr = true;
    rl_ctx *c = thread->ctx;
    c->fi = 0;
    wr(0xFE34, RL_BBC_ACC_IRR, 0);
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(line_raised(RL_MOS6502_LINE_IRQ));
    CHECK(line_raised(RL_MOS6502_LINE_NMI));
    CHECK_EQ(rl_sync(c, m.ram, 0x0500), RL_OK);
    CHECK_EQ(hs.nmi_runs, 1);
    unboot();
}
