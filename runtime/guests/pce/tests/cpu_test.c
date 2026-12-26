/**
 * @file cpu_test.c
 * @brief The machine bound to the HuC6280 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is: the timer interrupt entered
 * at the first boundary after its tick and its acknowledge, the interrupt
 * disable register, CSL and CSH as master clocks per cycle, the VCE's
 * penalty cycle on the clock, the ROM banks and SF2 window in physical
 * memory, the work RAM mirrors, and dispatch by the bank a page shows.
 */
#include "cpu.h"
#include "runner.h"

#include <string.h>

#define BANK 0x2000u
#define SF2_BANKS 0xC0u

static pce_machine m;
static pce_cpu h;
static uint8_t mem[PCE_PHYS_SIZE];
static uint8_t rom[SF2_BANKS * BANK];

static struct {
    uint64_t entry_at[8];
    uint32_t entry_kind[8];
    int entries;
    int stop_after;
    uint64_t insns, insns_at_entry;
    uint64_t budget_until;
    int ran_a, ran_b, ran_ram;
} g;

static int insn(rl_ctx *c, uint8_t *mem_, uint32_t n, uint64_t next)
{
    c->time.budget -= n;
    if (c->time.budget <= 0)
        return rl_sync(c, mem_, next);
    return RL_OK;
}

static uint32_t stack(const rl_ctx *c) { return rl_huc6280_phys(c, (uint16_t)(0x2100u | c->s)); }

static uint64_t entry(rl_ctx *c, uint8_t *mem_, uint32_t kind)
{
    if (g.entries < 8) {
        g.entry_at[g.entries] = pce_cpu_now(&h);
        g.entry_kind[g.entries] = kind;
    }
    if (!g.entries)
        g.insns_at_entry = g.insns;
    g.entries++;
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem_[stack(c)] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem_[stack(c)] = (uint8_t)c->ret;
    c->s--;
    mem_[stack(c)] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 8;
    if (kind == RL_MOS6502_ENTRY_TIMER)
        rl_io_write(c, mem_, 0x1FF403, 1, 0);
    c->s++;
    rl_mos6502_set_p(c, mem_[stack(c)]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_timer(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_TIMER); }
static uint64_t entry_irq(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_IRQ); }

static uint64_t nops(rl_ctx *c, uint8_t *mem_)
{
    for (uint64_t i = 0; i < 2000000 && g.entries < g.stop_after; i++) {
        if (g.budget_until && pce_cpu_now(&h) >= g.budget_until)
            break;
        g.insns++;
        int r = insn(c, mem_, 2, 0xE000);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    return RL_OK;
}

static uint64_t bank_a(rl_ctx *c, uint8_t *mem_)
{
    (void)c;
    (void)mem_;
    g.ran_a++;
    return RL_OK;
}

static uint64_t bank_b(rl_ctx *c, uint8_t *mem_)
{
    (void)c;
    (void)mem_;
    g.ran_b++;
    return RL_OK;
}

static uint64_t ram_code(rl_ctx *c, uint8_t *mem_)
{
    (void)c;
    (void)mem_;
    g.ran_ram++;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_TIMER, 1, 0, entry_timer},
};

static const uint8_t ram_bytes[] = {0xEA, 0x60};
static const uint8_t ram_inx[] = {0xE8};

static rl_unit unit;

static void boot(size_t banks, pce_mapper mapper)
{
    memset(&g, 0, sizeof g);
    for (size_t b = 0; b < SF2_BANKS; b++) {
        memset(rom + b * BANK, 0xEA, BANK);
        rom[b * BANK] = (uint8_t)b;
    }
    pce_machine_power(&m, rom, banks, mapper, PCE_SYSTEM_PCE, 48000);
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "pce-cpu-test";
    const rl_unit *list[] = {&unit};
    static const pce_code code[] = {
        {0, 0xE000, NULL, 0, 0, nops},
        {0, 0xE100, NULL, 0, 0, bank_a},
        {1, 0xE100, NULL, 0, 0, bank_b},
        {0, 0x10000u | 0xE100, NULL, 0, 0, bank_b},
        {PCE_SRC_RAM, 0x2300, ram_bytes, 0x2300, 1, bank_a},
        {PCE_SRC_RAM, 0x2300, ram_inx, 0x2300, 1, bank_b},
        {PCE_SRC_RAM, 0x2301, ram_bytes + 1, 0x2301, 1, ram_code},
        {PCE_SRC_RAM, 0x2201, ram_bytes, 0x2200, 2, ram_code},
    };
    CHECK_EQ(pce_cpu_init(&h, &m, mem, list, 1, code, sizeof code / sizeof code[0]), 0);
    h.ctx->s = 0xFF;
    h.ctx->mpr1 = 0xF8;
    h.ctx->mpr0 = 0xFF;
    h.ctx->mpr7 = 0x00;
    h.ctx->fi = 0;
}

static void timer_in(uint8_t reload)
{
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x1FEC00, 1, reload);
    rl_io_write(h.ctx, mem, 0x1FEC01, 1, 1);
    pce_cpu_changed(&h);
}

TEST(pce_cpu_timer_at_the_boundary_and_acknowledged)
{
    boot(8, PCE_MAPPER_PLAIN);
    timer_in(0);
    g.stop_after = 2;
    CHECK_EQ(pce_cpu_run(&h, 0xE000), RL_OK);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_TIMER);
    CHECK_EQ(g.entry_at[0], (uint64_t)PCE_TIMER_DIVIDER);
    CHECK_EQ(g.insns_at_entry, (uint64_t)PCE_TIMER_DIVIDER / (2u * PCE_CPU_SLOW));
    CHECK_EQ(g.entry_kind[1], RL_MOS6502_ENTRY_TIMER);
    CHECK(g.entry_at[1] >= 2u * PCE_TIMER_DIVIDER && g.entry_at[1] < 2u * PCE_TIMER_DIVIDER + 10u * PCE_CPU_SLOW);
    CHECK_EQ(h.ctx->s, 0xFF);
    pce_cpu_free(&h);
}

TEST(pce_cpu_csh_runs_four_times_the_cycles)
{
    boot(8, PCE_MAPPER_PLAIN);
    h.ctx->spd = 1;
    timer_in(0);
    g.stop_after = 1;
    CHECK_EQ(pce_cpu_run(&h, 0xE000), RL_OK);
    CHECK_EQ(g.entry_at[0], (uint64_t)PCE_TIMER_DIVIDER);
    CHECK_EQ(g.insns_at_entry, (uint64_t)PCE_TIMER_DIVIDER / (2u * PCE_CPU_FAST));
    CHECK_EQ(h.speed_changes, 1u);
    pce_cpu_free(&h);
}

TEST(pce_cpu_disable_register_masks_the_timer)
{
    boot(8, PCE_MAPPER_PLAIN);
    timer_in(0);
    rl_io_write(h.ctx, mem, 0x1FF402, 1, PCE_IRQ_TIMER);
    pce_cpu_changed(&h);
    g.stop_after = 1;
    g.budget_until = 4u * PCE_TIMER_DIVIDER;
    CHECK_EQ(pce_cpu_run(&h, 0xE000), RL_OK);
    CHECK_EQ(g.entries, 0);
    CHECK_EQ(rl_io_read(h.ctx, mem, 0x1FF403, 1) & PCE_IRQ_TIMER, PCE_IRQ_TIMER);
    pce_cpu_free(&h);
}

TEST(pce_cpu_vce_access_stalls_one_cycle)
{
    boot(8, PCE_MAPPER_PLAIN);
    rl_sched_run(h.cpu);
    uint64_t before = pce_cpu_now(&h);
    rl_io_write(h.ctx, mem, 0x1FE400, 1, 0);
    CHECK_EQ(pce_cpu_now(&h) - before, (uint64_t)PCE_CPU_SLOW);
    CHECK_EQ(h.stalls, 1u);
    pce_cpu_free(&h);
}

TEST(pce_cpu_rom_banks_and_sf2_window_in_memory)
{
    boot(2, PCE_MAPPER_PLAIN);
    CHECK_EQ(mem[0], 0);
    CHECK_EQ(mem[BANK], 1);
    CHECK_EQ(mem[2u * BANK], 0);
    CHECK_EQ(mem[0x7Fu * BANK], 1);
    CHECK_EQ(mem[0x100000], 0xFF);
    pce_cpu_free(&h);
    boot(SF2_BANKS, PCE_MAPPER_SF2);
    CHECK_EQ(mem[0x40u * BANK], 0x40);
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x1FF1, 1, 0);
    CHECK_EQ(mem[0x40u * BANK], 0x80);
    CHECK_EQ(mem[0x3Fu * BANK], 0x3F);
    h.ctx->mpr4 = 0x40;
    CHECK_EQ(pce_cpu_source(&h, 0x8000), 0x80u);
    pce_cpu_free(&h);
}

TEST(pce_cpu_ram_mirrors_through_the_device)
{
    boot(8, PCE_MAPPER_PLAIN);
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x1F6005, 1, 0x5A);
    CHECK_EQ(mem[PCE_RAM_BASE + 5u], 0x5A);
    CHECK_EQ(rl_io_read(h.ctx, mem, 0x1F2005, 1), 0x5Au);
    CHECK_EQ(rl_io_read(h.ctx, mem, 0x1E0000, 1), 0xFFu);
    pce_cpu_free(&h);
}

TEST(pce_cpu_dispatch_follows_the_bank)
{
    boot(2, PCE_MAPPER_PLAIN);
    CHECK(pce_cpu_find(&h, 0xE100) == bank_a);
    CHECK(pce_cpu_find(&h, 0x1E100) == bank_b);
    h.ctx->mpr7 = 1;
    CHECK(pce_cpu_find(&h, 0xE100) == bank_b);
    h.ctx->mpr7 = 2;
    CHECK(pce_cpu_find(&h, 0xE100) == bank_a);
    h.ctx->mpr7 = 0xFF;
    CHECK(pce_cpu_find(&h, 0xE100) == NULL);
    h.ctx->mpr7 = 0x90;
    CHECK(pce_cpu_find(&h, 0xE100) == NULL);
    h.ctx->mpr7 = 0;
    CHECK(pce_cpu_find(&h, 0xC100) == NULL);
    CHECK(pce_cpu_find(&h, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_TIMER) == NULL);
    pce_cpu_free(&h);
}

TEST(pce_cpu_ram_code_runs_only_with_its_bytes)
{
    boot(2, PCE_MAPPER_PLAIN);
    mem[PCE_RAM_BASE + 0x200] = 0xEA;
    mem[PCE_RAM_BASE + 0x201] = 0x61;
    CHECK(pce_cpu_find(&h, 0x2201) == NULL);
    mem[PCE_RAM_BASE + 0x201] = 0x60;
    CHECK(pce_cpu_find(&h, 0x2201) == ram_code);
    CHECK(pce_cpu_find(&h, 0x2200) == NULL);
    h.ctx->mpr1 = 0;
    CHECK(pce_cpu_find(&h, 0x2201) == NULL);
    pce_cpu_free(&h);
}

TEST(pce_cpu_ram_versions_share_their_return)
{
    boot(2, PCE_MAPPER_PLAIN);
    mem[PCE_RAM_BASE + 0x301] = 0x60;
    mem[PCE_RAM_BASE + 0x300] = 0xEA;
    CHECK(pce_cpu_find(&h, 0x2300) == bank_a);
    CHECK(pce_cpu_find(&h, 0x2301) == ram_code);
    mem[PCE_RAM_BASE + 0x300] = 0xE8;
    CHECK(pce_cpu_find(&h, 0x2300) == bank_b);
    CHECK(pce_cpu_find(&h, 0x2301) == ram_code);
    mem[PCE_RAM_BASE + 0x300] = 0xCA;
    CHECK(pce_cpu_find(&h, 0x2300) == NULL);
    pce_cpu_free(&h);
}

TEST(pce_cpu_run_dispatches_by_bank)
{
    boot(2, PCE_MAPPER_PLAIN);
    CHECK_EQ(pce_cpu_run(&h, 0xE100), RL_OK);
    h.ctx->mpr7 = 1;
    CHECK_EQ(pce_cpu_run(&h, 0xE100), RL_OK);
    CHECK_EQ(g.ran_a, 1);
    CHECK_EQ(g.ran_b, 1);
    pce_cpu_free(&h);
}