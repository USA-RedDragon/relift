/**
 * @file cpu_test.c
 * @brief The machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is: the frame NMI entered at
 * the first boundary after its clock, the timer IRQ with I masking and its
 * acknowledge, the LCD DMA's stall on the clock, and bank-aware dispatch.
 */
#include "cpu.h"
#include "runner.h"

#include <string.h>

static sv_machine m;
static sv_cpu h;
static uint8_t mem[0x10000];
static uint8_t rom[4 * SV_BANK_SIZE];

static struct {
    uint64_t entry_at[8];
    uint32_t entry_kind[8];
    int entries;
    int stop_after;
    int ran_a, ran_b;
    uint64_t budget_until;
    uint64_t dma_at, dma_start, dma_end;
    int entries_during_dma;
} g;

static int sync_at(rl_ctx *c, uint8_t *mem_, uint64_t next)
{
    if (c->time.budget <= 0)
        return rl_sync(c, mem_, next);
    return RL_OK;
}

static int insn(rl_ctx *c, uint8_t *mem_, uint32_t n, uint64_t next)
{
    c->time.budget -= n;
    return sync_at(c, mem_, next);
}

static uint64_t entry(rl_ctx *c, uint8_t *mem_, uint32_t kind)
{
    if (g.entries < 8) {
        g.entry_at[g.entries] = sv_cpu_now(&h);
        g.entry_kind[g.entries] = kind;
    }
    g.entries++;
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem_[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem_[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem_[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    if (kind == RL_MOS6502_ENTRY_IRQ)
        (void)rl_io_read(c, mem_, 0x2024, 1);
    c->s++;
    rl_mos6502_set_p(c, mem_[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_NMI); }

static int start_dma(rl_ctx *c, uint8_t *mem_)
{
    g.dma_start = sv_cpu_now(&h);
    rl_io_write(c, mem_, 0x2023, 1, 1);
    rl_io_write(c, mem_, 0x200B, 1, 0x40);
    rl_io_write(c, mem_, 0x200C, 1, 32);
    rl_io_write(c, mem_, 0x200D, 1, 0x80);
    g.dma_end = sv_cpu_now(&h);
    g.entries_during_dma = g.entries;
    return sync_at(c, mem_, 0x0200);
}

static uint64_t nops(rl_ctx *c, uint8_t *mem_)
{
    for (uint64_t i = 0; i < 2000000 && g.entries < g.stop_after; i++) {
        if (g.dma_at && !g.dma_start && sv_cpu_now(&h) >= g.dma_at) {
            int r = start_dma(c, mem_);
            if (r != RL_OK)
                return (uint64_t)r;
        }
        if (g.budget_until && sv_cpu_now(&h) >= g.budget_until)
            break;
        int r = insn(c, mem_, 2, 0x0200);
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

static const rl_fn_entry fns[] = {
    {0x0200, 1, 0, nops},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
};

static rl_unit unit;

static void boot(void)
{
    memset(&g, 0, sizeof g);
    memset(rom, 0xEA, sizeof rom);
    CHECK_EQ(sv_init(&m, mem, rom, sizeof rom, 44100), 0);
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "sv-cpu-test";
    const rl_unit *list[] = {&unit};
    static const sv_code code[] = {{0, 0x100, bank_a}, {2, 0x100, bank_b}};
    CHECK_EQ(sv_cpu_init(&h, &m, list, 1, code, 2, NULL), 0);
    h.ctx->s = 0xFF;
}

TEST(sv_cpu_nmi_at_the_boundary_after_65536)
{
    boot();
    sv_write(&m, 0x2026, SV_SYS_NMI, 0);
    sv_cpu_changed(&h);
    g.stop_after = 2;
    CHECK_EQ(sv_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    CHECK_EQ(g.entry_at[0], 65536u);
    CHECK_EQ(g.entry_kind[1], RL_MOS6502_ENTRY_NMI);
    CHECK(g.entry_at[1] >= 2u * 65536u && g.entry_at[1] < 2u * 65536u + 2u + 7u);
    sv_cpu_free(&h);
}

TEST(sv_cpu_timer_irq_and_mask)
{
    boot();
    sv_write(&m, 0x2026, SV_SYS_IRQ, 0);
    sv_write(&m, 0x2023, 4, 0);
    sv_cpu_changed(&h);
    g.stop_after = 1;
    h.ctx->fi = 1;
    g.budget_until = 3000;
    CHECK_EQ(sv_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 0);
    CHECK(sv_irq(&m));
    sv_cpu_free(&h);
    boot();
    sv_write(&m, 0x2026, SV_SYS_IRQ, 0);
    sv_write(&m, 0x2023, 4, 0);
    sv_cpu_changed(&h);
    g.stop_after = 1;
    h.ctx->fi = 0;
    CHECK_EQ(sv_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    CHECK_EQ(g.entry_at[0], 4u * 256u);
    CHECK(!sv_irq(&m));
    sv_cpu_free(&h);
}

TEST(sv_cpu_lcd_dma_stalls_the_clock)
{
    boot();
    rl_sched_run(h.cpu);
    uint64_t before = sv_cpu_now(&h);
    rl_io_write(h.ctx, mem, 0x200B, 1, 0x40);
    rl_io_write(h.ctx, mem, 0x200C, 1, 4);
    rl_io_write(h.ctx, mem, 0x200D, 1, 0x80);
    CHECK_EQ(sv_cpu_now(&h) - before, 64u);
    CHECK_EQ(h.stalls, 64u);
    sv_cpu_free(&h);
}

TEST(sv_cpu_lcd_dma_defers_irq_and_nmi_with_display_on)
{
    boot();
    sv_write(&m, 0x2026, SV_SYS_DISPLAY | SV_SYS_NMI | SV_SYS_IRQ, 0);
    sv_cpu_changed(&h);
    h.ctx->fi = 0;
    g.dma_at = 130800;
    g.budget_until = 132000;
    g.stop_after = 3;
    CHECK_EQ(sv_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 3);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    CHECK_EQ(g.entry_at[0], 65536u);
    CHECK_EQ(g.entries_during_dma, 1);
    CHECK(g.dma_start >= 130800u && g.dma_start < 130944u);
    CHECK(g.dma_end > 131072u);
    CHECK_EQ(m.dma_bytes, 512u);
    CHECK(h.stalls == 614u || h.stalls == 615u);
    CHECK_EQ(g.dma_end - g.dma_start, h.stalls);
    CHECK(g.entry_at[1] >= g.dma_end && g.entry_at[1] < g.dma_end + 8u);
    CHECK(g.entry_at[2] >= g.entry_at[1] + 7u && g.entry_at[2] < g.dma_end + 16u);
    CHECK((g.entry_kind[1] == RL_MOS6502_ENTRY_NMI && g.entry_kind[2] == RL_MOS6502_ENTRY_IRQ) ||
          (g.entry_kind[1] == RL_MOS6502_ENTRY_IRQ && g.entry_kind[2] == RL_MOS6502_ENTRY_NMI));
    sv_cpu_free(&h);
}

static bool read_machine(uint64_t addr, void *out, size_t n)
{
    if (addr >= sizeof mem || n > sizeof mem - addr)
        return false;
    memcpy(out, mem + addr, n);
    return true;
}

TEST(sv_stop_report_never_reads_cartridge_bytes)
{
    static const rl_report_guest prior = {.peek = read_machine};
    rl_report_set_guest(&prior);
    uint8_t byte;
    CHECK(rl_report_peek(0x8123, &byte, 1));
    boot();
    CHECK(!rl_report_peek(0x8123, &byte, 1));
    CHECK(!rl_report_peek(0xC123, &byte, 1));
    sv_cpu_free(&h);
    rl_report_set_guest(NULL);
}

TEST(sv_cpu_dispatch_follows_the_bank)
{
    boot();
    CHECK(sv_cpu_find(&h, 0x8100) == bank_a);
    sv_write(&m, 0x2026, 2u << 5, 0);
    CHECK(sv_cpu_find(&h, 0x8100) == bank_b);
    CHECK(sv_cpu_find(&h, 0xC100) == NULL);
    sv_cpu_free(&h);
}
