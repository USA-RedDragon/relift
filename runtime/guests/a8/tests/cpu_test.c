/**
 * @file cpu_test.c
 * @brief The machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is (cycles charged up to each
 * access, the access through rl_io_read or rl_io_write, the rest charged,
 * a sync point when the budget is spent): ANTIC halts converted exactly,
 * VBI and DLI entry timing, WSYNC, POKEY and PIA IRQs and I masking, the
 * RESET key, cartridge and 130XE banking seen by direct loads, ROM writes
 * dropped and bank-aware dispatch.
 */
#include "cpu.h"
#include "runner.h"

static rl_a8_machine m;
static rl_a8_machine ref;
static rl_a8_cpu h;
static uint8_t cart64[0x10000];

/** @brief What the program and the entry blocks saw. */
static struct {
    uint64_t entry_at[8];
    uint32_t entry_kind[8];
    int entries;
    int stop_after;
    uint64_t insns;
    int irq_ack;
    int ran_a, ran_b;
    uint8_t seen;
} g;

static int sync_at(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (c->time.budget <= 0)
        return rl_sync(c, mem, next);
    return RL_OK;
}

/** @brief One instruction of n cycles with no access to a device. */
static int insn(rl_ctx *c, uint8_t *mem, uint32_t n, uint64_t next)
{
    c->time.budget -= n;
    g.insns++;
    return sync_at(c, mem, next);
}

/** @brief A store whose write is cycle `before` (from 0) of n. */
static int store(rl_ctx *c, uint8_t *mem, uint16_t addr, uint8_t v, uint32_t before, uint32_t n, uint64_t next)
{
    c->time.budget -= before;
    rl_io_write(c, mem, addr, 1, v);
    c->time.budget -= n - before;
    g.insns++;
    return sync_at(c, mem, next);
}

/** @brief A load whose read is cycle `before` of n. */
static int load(rl_ctx *c, uint8_t *mem, uint16_t addr, uint8_t *v, uint32_t before, uint32_t n, uint64_t next)
{
    c->time.budget -= before;
    *v = (uint8_t)rl_io_read(c, mem, addr, 1);
    c->time.budget -= n - before;
    g.insns++;
    return sync_at(c, mem, next);
}

/**
 * @brief An entry block as the generated template behaves: notes the cycle
 * it starts at, pushes ret and P, sets I, charges 7 cycles, acknowledges the
 * source as a handler would and returns as RTI does.
 */
static uint64_t entry(rl_ctx *c, uint8_t *mem, uint32_t kind)
{
    if (g.entries < 8) {
        g.entry_at[g.entries] = rl_a8_cpu_now(&h);
        g.entry_kind[g.entries] = kind;
    }
    g.entries++;
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    if (kind == RL_MOS6502_ENTRY_IRQ && g.irq_ack == 1) {
        rl_io_write(c, mem, 0xD20E, 1, 0x00);
    } else if (kind == RL_MOS6502_ENTRY_IRQ && g.irq_ack == 2) {
        (void)rl_io_read(c, mem, 0xD300, 1);
    } else if (kind == RL_MOS6502_ENTRY_NMI) {
        g.seen = (uint8_t)rl_io_read(c, mem, 0xD40F, 1);
        rl_io_write(c, mem, 0xD40F, 1, 0);
    }
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_NMI); }
static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (g.entries < 8) {
        g.entry_at[g.entries] = rl_a8_cpu_now(&h);
        g.entry_kind[g.entries] = RL_MOS6502_ENTRY_RESET;
    }
    g.entries++;
    c->s = (uint8_t)(c->s - 3u);
    c->fi = 1;
    c->time.budget -= 7;
    return RL_OK;
}

/** @brief NOPs until stop_after entries were taken or the count runs out. */
static uint64_t nops(rl_ctx *c, uint8_t *mem)
{
    for (uint64_t i = 0; i < 200000 && g.entries < g.stop_after; i++) {
        int r = insn(c, mem, 2, 0x2000);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x2000, 1, 0, nops},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static rl_unit unit;

static void boot_with(rl_a8_model model, const rl_a8_code *code, size_t n)
{
    memset(&g, 0, sizeof g);
    rl_a8_config cfg = {model, RL_ATARI_NTSC, 0, false, false, NULL, 0, NULL, NULL, NULL, NULL};
    CHECK(rl_a8_power_on(&m, &cfg));
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "a8-cpu-test";
    const rl_unit *list[] = {&unit};
    CHECK_EQ(rl_a8_cpu_init(&h, &m, list, 1, code, n), 0);
    h.ctx->s = 0xFF;
}

static void boot(rl_a8_model model) { boot_with(model, NULL, 0); }

/** @brief A display list at $2800: 24 blank lines, mode 2 from $3000 for 24 rows, then JVB. */
static void mode2_list(uint8_t *mem)
{
    uint16_t a = 0x2800;
    mem[a++] = 0x70;
    mem[a++] = 0x70;
    mem[a++] = 0x70;
    mem[a++] = 0x42;
    mem[a++] = 0x00;
    mem[a++] = 0x30;
    for (int i = 0; i < 23; i++)
        mem[a++] = i == 5 ? 0x82 : 0x02;
    mem[a++] = 0x41;
    mem[a++] = 0x00;
    mem[a++] = 0x28;
}

static void antic_setup(rl_a8_machine *mm, uint8_t dmactl, uint8_t nmien)
{
    rl_antic_write(&mm->antic, 0, RL_ANTIC_DLISTL, 0x00);
    rl_antic_write(&mm->antic, 0, RL_ANTIC_DLISTH, 0x28);
    rl_antic_write(&mm->antic, 0, RL_ANTIC_DMACTL, dmactl);
    rl_antic_write(&mm->antic, 0, RL_ANTIC_NMIEN, nmien);
}

static void beam(uint64_t cycle, uint32_t *line, uint32_t *x) { rl_antic_beam(&m.antic, cycle, line, x); }

TEST(a8_cpu_mode2_dma_stretches_charged_cycles_exactly)
{
    boot(RL_A8_800XL);
    mode2_list(h.win);
    antic_setup(&m, 0x22, 0);
    rl_a8_config cfg = m.cfg;
    CHECK(rl_a8_power_on(&ref, &cfg));
    memcpy(ref.ram, h.win, sizeof ref.ram);
    antic_setup(&ref, 0x22, 0);
    g.stop_after = 1;
    CHECK_EQ(rl_a8_cpu_run(&h, 0x2000), RL_OK);
    uint64_t charged = 2u * g.insns;
    uint64_t now = rl_a8_cpu_now(&h);
    CHECK_EQ(now, rl_antic_cpu_after(&ref.antic, 0, (uint32_t)charged));
    CHECK(h.st.halts > charged / 10);
    CHECK_EQ(now - charged, h.st.halts);
    printf("    %llu CPU cycles ran in %llu machine cycles (%llu halts)\n", (unsigned long long)charged,
           (unsigned long long)now, (unsigned long long)h.st.halts);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_vbi_nmi_is_entered_after_line_248_cycle_8)
{
    boot(RL_A8_800XL);
    antic_setup(&m, 0x00, RL_ANTIC_NMI_VBI);
    g.stop_after = 1;
    CHECK_EQ(rl_a8_cpu_run(&h, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    uint32_t line, x;
    beam(g.entry_at[0], &line, &x);
    printf("    VBI entry at line %u cycle %u\n", line, x);
    CHECK_EQ(line, 248);
    CHECK(x >= 8 + 2 && x <= 8 + 8);
    CHECK_EQ(g.seen & 0xE0, RL_ANTIC_NMI_VBI);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_dli_on_a_display_list_line)
{
    boot(RL_A8_800XL);
    mode2_list(h.win);
    antic_setup(&m, 0x22, RL_ANTIC_NMI_DLI);
    g.stop_after = 1;
    CHECK_EQ(rl_a8_cpu_run(&h, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    uint32_t line, x;
    beam(g.entry_at[0], &line, &x);
    printf("    DLI entry at line %u cycle %u\n", line, x);
    CHECK_EQ(line, 8u + 24u + 8u * 6u + 7u);
    CHECK(x >= 8 + 2 && x <= 8 + 8 + 2);
    CHECK_EQ(g.seen & 0xE0, RL_ANTIC_NMI_DLI);
    rl_a8_cpu_free(&h);
}

/** @brief STA WSYNC at several points of mode 2 lines: the next opcode fetch is at cycle 104 or 105. */
TEST(a8_cpu_wsync_releases_at_cycle_104_or_105_with_dma)
{
    boot(RL_A8_800XL);
    mode2_list(h.win);
    antic_setup(&m, 0x22, 0);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    int seen104 = 0, seen105 = 0;
    for (int k = 0; k < 400; k++) {
        for (int d = (k * 13) % 53; d > 0; d--)
            CHECK_EQ(insn(c, h.win, 2 + (uint32_t)(k % 2), 0x2000), RL_OK);
        uint64_t at = rl_a8_cpu_now(&h);
        uint64_t w = rl_antic_cpu_free(&m.antic, rl_antic_cpu_after(&m.antic, at, 3));
        CHECK_EQ(store(c, h.win, 0xD40A, 0, 3, 4, 0x2000), RL_OK);
        uint64_t next = rl_a8_cpu_now(&h);
        CHECK_EQ(h.last_access, w);
        uint32_t wl, wx;
        beam(w, &wl, &wx);
        if (wx < 103 && wl >= 32 && wl < 8 + 24 + 8 * 24) {
            uint32_t nl, nx;
            beam(next, &nl, &nx);
            CHECK_EQ(nl, wl);
        }
        uint32_t line, x;
        beam(next, &line, &x);
        CHECK(x == 104 || x == 105);
        if (line >= 32 && line < 8 + 24 + 8 * 24) {
            CHECK_EQ(next, rl_antic_cpu_free(&m.antic, next));
        }
        seen104 += x == 104;
        seen105 += x == 105;
    }
    CHECK(seen104 > 0);
    CHECK(seen105 > 0);
    CHECK(h.st.wsync > 300 && h.st.wsync <= 400);
    printf("    WSYNC released at 104: %d, at 105: %d\n", seen104, seen105);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_pokey_timer_irq_is_masked_by_i_then_taken)
{
    boot(RL_A8_800XL);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    CHECK_EQ(store(c, h.win, 0xD208, 0x00, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD200, 0x10, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD20F, 0x03, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD20E, 0x01, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD209, 0x00, 3, 4, 0x2000), RL_OK);
    uint64_t start = rl_a8_cpu_now(&h);
    for (int i = 0; i < 2000; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    uint8_t st;
    CHECK_EQ(load(c, h.win, 0xD20E, &st, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(st & 0x01, 0);
    CHECK(m.irq_cycle > start);
    g.irq_ack = 1;
    c->fi = 0;
    for (int i = 0; i < 4 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    CHECK_EQ(c->fi, 0);
    for (int i = 0; i < 100; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_pokey_irq_arrives_on_time)
{
    boot(RL_A8_800XL);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    c->fi = 0;
    g.irq_ack = 1;
    CHECK_EQ(store(c, h.win, 0xD208, 0x00, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD200, 0x20, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD20F, 0x03, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD20E, 0x01, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD209, 0x00, 3, 4, 0x2000), RL_OK);
    for (int i = 0; i < 20000 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    uint64_t when = m.irq_cycle;
    printf("    POKEY IRQ asserted at %llu, entered at %llu\n", (unsigned long long)when,
           (unsigned long long)g.entry_at[0]);
    CHECK(g.entry_at[0] > when);
    CHECK(g.entry_at[0] <= when + 2 + 9 + 2);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_pia_ca1_irq)
{
    boot(RL_A8_800XL);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    c->fi = 0;
    g.irq_ack = 2;
    CHECK_EQ(store(c, h.win, 0xD302, 0x3D, 3, 4, 0x2000), RL_OK);
    for (int i = 0; i < 50; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    rl_a8_pia_set_c1(&m.pia, 0, false, rl_a8_cpu_now(&h));
    rl_a8_cpu_changed(&h);
    for (int i = 0; i < 4 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    for (int i = 0; i < 50; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_reset_key_xl_resets_the_cpu_and_800_takes_rnmi)
{
    boot(RL_A8_800XL);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    rl_a8_cpu_reset_key(&h);
    CHECK_EQ(insn(c, h.win, 2, 0x2345), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    c->pend.kind = RL_PEND_NONE;
    rl_a8_cpu_free(&h);

    boot(RL_A8_800);
    antic_setup(&m, 0x00, 0);
    g.stop_after = 1;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    rl_a8_cpu_reset_key(&h);
    CHECK_EQ(rl_a8_cpu_run(&h, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    uint32_t line, x;
    beam(g.entry_at[0], &line, &x);
    CHECK_EQ(line, 248);
    CHECK_EQ(g.seen & RL_ANTIC_NMI_RESET, RL_ANTIC_NMI_RESET);
    rl_a8_cpu_free(&h);
}

static uint64_t bank_a(rl_ctx *c, uint8_t *mem)
{
    g.ran_a++;
    g.seen = mem[0xA001];
    rl_io_write(c, mem, 0xA001, 1, 0x55);
    if (mem[0xA001] != g.seen)
        return RL_PENDING;
    rl_io_write(c, mem, 0xD501, 1, 0);
    c->time.budget -= 8;
    RL_MUSTTAIL return rl_indirect(c, 0xA000)(c, mem);
}

static uint64_t bank_b(rl_ctx *c, uint8_t *mem)
{
    g.ran_b++;
    g.seen = mem[0xA001];
    (void)c;
    return RL_OK;
}

TEST(a8_cpu_cartridge_bank_switch_dispatches_into_the_other_bank)
{
    for (size_t i = 0; i < sizeof cart64; i++)
        cart64[i] = (uint8_t)(i >> 13);
    rl_a8_code code[] = {{RL_A8_SRC_CART, 0x2000, bank_b}, {RL_A8_SRC_CART, 0x0000, bank_a}};
    boot_with(RL_A8_800XL, code, 2);
    CHECK(rl_a8_insert_cart(&m, 8, cart64, sizeof cart64, 0));
    CHECK_EQ(h.win[0xA001], 0);
    CHECK_EQ(rl_a8_cpu_run(&h, 0xA000), RL_OK);
    CHECK_EQ(g.ran_a, 1);
    CHECK_EQ(g.ran_b, 1);
    CHECK_EQ(g.seen, 1);
    CHECK_EQ(h.win[0xA001], 1);
    CHECK(rl_a8_cpu_find(&h, 0xA000) == bank_b);
    CHECK(h.st.dispatches >= 2);
    rl_a8_cpu_free(&h);
}

TEST(a8_cpu_130xe_bank_switch_is_visible_to_direct_loads)
{
    boot(RL_A8_130XE);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    h.win[0x4000] = 0x11;
    h.win[0x7FFF] = 0x12;
    CHECK_EQ(store(c, h.win, 0xD303, 0x30, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD301, 0xFF, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD303, 0x34, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD301, 0xEB, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0x4000], 0x00);
    h.win[0x4000] = 0x22;
    CHECK_EQ(store(c, h.win, 0xD301, 0xFF, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0x4000], 0x11);
    CHECK_EQ(h.win[0x7FFF], 0x12);
    CHECK_EQ(m.xram[2 * 0x4000], 0x22);
    CHECK_EQ(store(c, h.win, 0xD301, 0xEB, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0x4000], 0x22);
    CHECK_EQ(rl_a8_peek(&m, 0x4000), 0x22);
    rl_a8_cpu_free(&h);
    CHECK_EQ(m.ram[0x4000], 0x11);
}

TEST(a8_cpu_rom_writes_are_dropped_and_ram_writes_land)
{
    static uint8_t os[0x4000];
    memset(os, 0xC5, sizeof os);
    memset(&g, 0, sizeof g);
    rl_a8_config cfg = {RL_A8_800XL, RL_ATARI_NTSC, 0, false, false, os, sizeof os, NULL, NULL, NULL, NULL};
    CHECK(rl_a8_power_on(&m, &cfg));
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "a8-cpu-test";
    const rl_unit *list[] = {&unit};
    CHECK_EQ(rl_a8_cpu_init(&h, &m, list, 1, NULL, 0), 0);
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    CHECK_EQ(h.win[0xE000], 0xC5);
    CHECK_EQ(h.win[0xD000], 0xFF);
    CHECK_EQ(store(c, h.win, 0xE000, 0x12, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0xE000], 0xC5);
    CHECK_EQ(store(c, h.win, 0x0600, 0x34, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0x0600], 0x34);
    CHECK_EQ(store(c, h.win, 0xD303, 0x30, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD301, 0xFF, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD303, 0x34, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0xD301, 0xFE, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0xE000], 0x00);
    CHECK_EQ(store(c, h.win, 0xE000, 0x12, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0xE000], 0x12);
    CHECK_EQ(store(c, h.win, 0xD301, 0xFF, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(h.win[0xE000], 0xC5);
    CHECK_EQ(m.ram[0xE000], 0x12);
    rl_a8_cpu_free(&h);
}
