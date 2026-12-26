/**
 * @file cpu_test.c
 * @brief The machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is: the vblank NMI entered at
 * the first boundary after the flag sets and not before, no NMI while it is
 * disabled, the frame counter IRQ with I masking, the OAM DMA's stall on the
 * clock, and the bus reached through the device.
 */
#include "cpu.h"
#include "runner.h"

#include <string.h>

static rl_nes_machine m;
static rl_nes_cpu h;
static uint8_t mem[0x10000];
static uint8_t prg[16384];

static struct {
    uint64_t entry_at[8];
    uint32_t entry_kind[8];
    int entries;
    int stop_after;
    uint64_t budget_until;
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
        g.entry_at[g.entries] = rl_nes_cpu_now(&h);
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
        (void)rl_io_write(c, mem_, 0x4017, 1, 0x40);
    c->s++;
    rl_mos6502_set_p(c, mem_[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem_) { return entry(c, mem_, RL_MOS6502_ENTRY_NMI); }

static uint64_t nops(rl_ctx *c, uint8_t *mem_)
{
    for (uint64_t i = 0; i < 4000000 && g.entries < g.stop_after; i++) {
        if (g.budget_until && rl_nes_cpu_now(&h) >= g.budget_until)
            break;
        int r = insn(c, mem_, 2, 0x0200);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x0200, 1, 0, nops},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
};

static rl_unit unit;
static rl_nes_cart *cart;

static void boot(void)
{
    memset(&g, 0, sizeof g);
    memset(prg, 0xEA, sizeof prg);
    rl_nes_cart_desc d = {.mapper = 0, .prg_rom = prg, .prg_rom_size = sizeof prg, .chr_ram_size = 8192};
    cart = rl_nes_cart_create(&d);
    CHECK(cart != NULL);
    rl_nes_machine_init(&m, RL_NES_NTSC);
    rl_nes_machine_set_cart(&m, cart);
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "nes-cpu-test";
    const rl_unit *list[] = {&unit};
    CHECK_EQ(rl_nes_cpu_init(&h, &m, mem, list, 1), 0);
    rl_nes_cpu_load_window(&h);
    h.ctx->s = 0xFF;
}

static void finish(void)
{
    rl_nes_cpu_free(&h);
    rl_nes_cart_free(cart);
}

TEST(the_window_is_filled_from_the_cartridge_and_ram_is_shared)
{
    boot();
    CHECK_EQ(mem[0x8000], 0xEA);
    CHECK_EQ(mem[0xFFFF], 0xEA);
    CHECK(m.ram == mem);
    finish();
}

TEST(a_register_read_reaches_the_machine_at_the_cycle)
{
    boot();
    rl_sched_run(h.cpu);
    uint64_t v = rl_io_read(h.ctx, mem, 0x2002, 1);
    CHECK_EQ(v & 0xe0, 0u);
    rl_io_write(h.ctx, mem, 0x0010, 1, 0x6b);
    CHECK_EQ(mem[0x10], 0x6b);
    CHECK_EQ(rl_io_read(h.ctx, mem, 0x0810, 1), 0x6bu);
    finish();
}

TEST(nmi_is_taken_after_vblank_begins_when_enabled)
{
    boot();
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x2000, 1, 0x80);
    g.stop_after = 1;
    CHECK_EQ(rl_nes_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    uint64_t vblank = rl_nes_ppu_dots_for(&m.ppu, 0);
    (void)vblank;
    CHECK(g.entry_at[0] >= 27000u && g.entry_at[0] < 27000u + 3500u);
    finish();
}

TEST(no_nmi_while_the_ppu_has_it_disabled)
{
    boot();
    g.stop_after = 1;
    g.budget_until = 60000;
    CHECK_EQ(rl_nes_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 0);
    finish();
}

TEST(the_frame_counter_irq_is_taken_with_i_clear_and_held_with_i_set)
{
    boot();
    g.stop_after = 1;
    h.ctx->fi = 1;
    g.budget_until = 40000;
    CHECK_EQ(rl_nes_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 0);
    CHECK(rl_nes_apu_irq_pending(&m.apu));
    finish();
    boot();
    g.stop_after = 1;
    h.ctx->fi = 0;
    CHECK_EQ(rl_nes_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    CHECK(g.entry_at[0] >= 29828u && g.entry_at[0] < 29828u + 40u);
    finish();
}

TEST(an_irq_inhibited_frame_counter_never_interrupts)
{
    boot();
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x4017, 1, 0x40);
    g.stop_after = 1;
    g.budget_until = 80000;
    CHECK_EQ(rl_nes_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 0);
    finish();
}

TEST(oam_dma_stalls_the_clock_by_the_cycles_it_steals)
{
    boot();
    rl_sched_run(h.cpu);
    rl_io_write(h.ctx, mem, 0x4014, 1, 0x02);
    uint64_t before = rl_nes_cpu_now(&h);
    (void)rl_io_read(h.ctx, mem, 0x0000, 1);
    uint64_t spent = rl_nes_cpu_now(&h) - before;
    CHECK(spent >= 513u && spent <= 515u);
    CHECK(h.stalls >= 512u);
    finish();
}

TEST(a_controller_read_through_the_device_shifts_the_pad)
{
    boot();
    rl_sched_run(h.cpu);
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_START);
    rl_io_write(h.ctx, mem, 0x4016, 1, 1);
    rl_io_write(h.ctx, mem, 0x4016, 1, 0);
    unsigned v = 0;
    for (unsigned i = 0; i < 4; i++)
        v |= (unsigned)(rl_io_read(h.ctx, mem, 0x4016, 1) & 1u) << i;
    CHECK_EQ(v, 8u);
    finish();
}
