/**
 * @file cpu_test.c
 * @brief The machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is (cycles charged up to each
 * access, the access through rl_io_read or rl_io_write, the rest charged,
 * a sync point when the budget is spent) and synthetic ROM images: RESET
 * through the KERNAL vector, VIC-II BA stalls counted exactly and charged
 * to reads only, the CIA1 timer IRQ taken in the right cycle and masked by
 * I, the RESTORE, CIA2 and cartridge interrupts, the port at $01 changing
 * the bank the next fetch dispatches into, a miss in a banked address
 * ending in the discovery stop, colour RAM's open bus and the port fade of
 * both CPU variants. No real ROM is used.
 */
#include "cpu.h"
#include "runner.h"

static rl_c64_machine m;
static rl_c64_machine ref;
static rl_c64_cpu h;
static uint8_t kernal[0x2000];
static uint8_t basic[0x2000];
static uint8_t chargen[0x1000];

/** @brief What the program and the entry blocks saw. */
static struct {
    uint64_t entry_at[8];
    uint32_t entry_kind[8];
    int entries;
    uint64_t insns;
    uint64_t limit;
    int irq_ack;
    int nmi_ack;
    int cart_ack;
    int booted, ran_k, ran_ram, ran_unit, ran_basic;
    uint16_t vec;
    uint8_t seen, seen2;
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

/** @brief A read made in machine cycle target (the first free one at or after it): charges the cycles before it. */
static int load_at(rl_ctx *c, uint8_t *mem, uint16_t addr, uint8_t *v, uint64_t target)
{
    uint64_t now = rl_c64_cpu_now(&h);
    uint32_t before = (uint32_t)(target - now - 1u);
    return load(c, mem, addr, v, before, before + 1u, 0x2000);
}

/**
 * @brief An entry block as the generated template behaves: notes the cycle
 * it starts at, pushes ret and P, sets I, charges 7 cycles, acknowledges the
 * source as a handler would and returns as RTI does.
 */
static uint64_t entry(rl_ctx *c, uint8_t *mem, uint32_t kind)
{
    if (g.entries < 8) {
        g.entry_at[g.entries] = rl_c64_cpu_now(&h);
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
    if (kind == RL_MOS6502_ENTRY_IRQ && g.irq_ack)
        (void)rl_io_read(c, mem, 0xDC0D, 1);
    if (kind == RL_MOS6502_ENTRY_IRQ && g.cart_ack)
        rl_c64_cart_irq_w(&m, false, rl_c64_cpu_now(&h));
    if (kind == RL_MOS6502_ENTRY_NMI && g.nmi_ack == 1)
        (void)rl_io_read(c, mem, 0xDD0D, 1);
    if (kind == RL_MOS6502_ENTRY_NMI && g.nmi_ack == 2)
        rl_c64_cart_nmi_w(&m, false, rl_c64_cpu_now(&h));
    c->time.budget -= 4;
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_NMI); }

/** @brief The RESET entry block: reads the vector as the generated template does, then goes there. */
static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    if (g.entries < 8) {
        g.entry_at[g.entries] = rl_c64_cpu_now(&h);
        g.entry_kind[g.entries] = RL_MOS6502_ENTRY_RESET;
    }
    g.entries++;
    c->s = (uint8_t)(c->s - 3u);
    c->fi = 1;
    c->time.budget -= 5;
    g.vec = (uint16_t)rl_io_read(c, mem, 0xFFFC, 2);
    c->time.budget -= 2;
    RL_MUSTTAIL return rl_indirect(c, g.vec)(c, mem);
}

/** @brief NOPs until `limit` instructions ran. */
static uint64_t nops(rl_ctx *c, uint8_t *mem)
{
    while (g.insns < g.limit) {
        int r = insn(c, mem, 2, 0x2000);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    return RL_OK;
}

static uint64_t unit_a000(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.ran_unit++;
    return RL_OK;
}

/** @brief The KERNAL's code at its first byte after a RESET: notes it ran and what it read. */
static uint64_t kernal_boot(rl_ctx *c, uint8_t *mem)
{
    g.booted++;
    g.seen = (uint8_t)rl_io_read(c, mem, 0xE001, 1);
    c->time.budget -= 4;
    return RL_OK;
}

/** @brief KERNAL code that switches the KERNAL out through the port and goes to the same address. */
static uint64_t kernal_switch(rl_ctx *c, uint8_t *mem)
{
    g.ran_k++;
    g.seen = (uint8_t)rl_io_read(c, mem, 0xE001, 1);
    rl_io_write(c, mem, 0x0000, 1, 0x2F);
    rl_io_write(c, mem, 0x0001, 1, 0x35);
    c->time.budget -= 8;
    RL_MUSTTAIL return rl_indirect(c, 0xE000)(c, mem);
}

/** @brief RAM code at the same address: reads the byte the RAM holds there. */
static uint64_t ram_e000(rl_ctx *c, uint8_t *mem)
{
    g.ran_ram++;
    g.seen2 = (uint8_t)rl_io_read(c, mem, 0xE001, 1);
    return RL_OK;
}

static uint64_t basic_code(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.ran_basic++;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x2000, 1, 0, nops},
    {0xA000, 1, 0, unit_a000},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static rl_unit unit;

static void boot_with(rl_c64_model model, rl_c64_cpu_model cpu, const rl_c64_code *code, size_t n)
{
    memset(&g, 0, sizeof g);
    for (size_t i = 0; i < sizeof kernal; i++)
        kernal[i] = (uint8_t)(0xE0u + (i >> 12));
    kernal[0x1FFC] = 0x00;
    kernal[0x1FFD] = 0xE0;
    for (size_t i = 0; i < sizeof basic; i++)
        basic[i] = 0xBA;
    for (size_t i = 0; i < sizeof chargen; i++)
        chargen[i] = (uint8_t)(0xC0u + (i >> 8));
    rl_c64_config cfg = {model, RL_CIA_6526, 0, kernal, basic, chargen, cpu};
    CHECK(rl_c64_power_on(&m, &cfg));
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "c64-cpu-test";
    const rl_unit *list[] = {&unit};
    CHECK_EQ(rl_c64_cpu_init(&h, &m, list, 1, code, n), 0);
    h.ctx->s = 0xFF;
}

static void boot(void) { boot_with(RL_C64_PAL, RL_C64_CPU_6510, NULL, 0); }

/** @brief Binds the thread and starts the scheduler the way rl_c64_cpu_run does, for tests that drive the blocks themselves. */
static rl_ctx *start(void)
{
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    return h.ctx;
}


/** @brief Display on at cycle 0, which makes lines 48 to 247 bad lines. */
static void display_on(rl_c64_machine *mm) { rl_vic2_write(&mm->vic, 0x11, 0x18); }

static void program_timer(rl_ctx *c, uint16_t base, uint8_t lo)
{
    CHECK_EQ(store(c, h.win, (uint16_t)(base + 4), lo, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, (uint16_t)(base + 5), 0x00, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, (uint16_t)(base + 13), 0x81, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, (uint16_t)(base + 14), 0x19, 3, 4, 0x2000), RL_OK);
}

TEST(c64_cpu_reset_boots_through_the_kernal_reset_vector)
{
    rl_c64_code code[] = {{RL_C64_SRC_KERNAL, 0x0000, kernal_boot}};
    boot_with(RL_C64_PAL, RL_C64_CPU_6510, code, 1);
    CHECK_EQ(rl_c64_cpu_run(&h, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_RESET);
    CHECK_EQ(g.vec, 0xE000);
    CHECK_EQ(g.booted, 1);
    CHECK_EQ(g.seen, 0xE0);
    CHECK(rl_c64_cpu_find(&h, 0xE000) == kernal_boot);
    CHECK(rl_c64_cpu_find(&h, 0xE001) == NULL);
    CHECK(h.last_access > 0);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_bad_lines_stretch_charged_cycles_exactly)
{
    boot();
    display_on(&m);
    rl_c64_config cfg = m.cfg;
    CHECK(rl_c64_power_on(&ref, &cfg));
    display_on(&ref);
    g.limit = 9000;
    CHECK_EQ(rl_c64_cpu_run(&h, 0x2000), RL_OK);
    uint64_t charged = 2u * g.insns;
    uint64_t now = rl_c64_cpu_now(&h);
    CHECK_EQ(now, rl_c64_cpu_after(&ref, 0, (uint32_t)charged));
    CHECK(now - charged > 1000);
    CHECK(h.st.stalls >= 20);
        printf("    %llu CPU cycles ran in %llu machine cycles (%llu stalls)\n", (unsigned long long)charged,
           (unsigned long long)now, (unsigned long long)h.st.stalls);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_a_read_waits_for_ba_but_a_write_does_not)
{
    boot();
    display_on(&m);
    uint32_t before = 3000;
    uint64_t base, free_read;
    for (;; before++) {
        CHECK(rl_c64_power_on(&ref, &m.cfg));
        display_on(&ref);
        base = rl_c64_cpu_after(&ref, 0, before);
        free_read = rl_vic2_cpu_wait(&ref.vic, base, false);
        if (free_read > base + 1u || before > 6000)
            break;
    }
    CHECK(free_read > base + 1u);
    CHECK(rl_c64_power_on(&ref, &m.cfg));
    display_on(&ref);
    CHECK_EQ(rl_c64_cpu_after(&ref, 0, before), base);
    CHECK_EQ(rl_vic2_cpu_wait(&ref.vic, base, true), base + 1u);
    rl_ctx *c = start();
    uint8_t v;
    CHECK_EQ(load(c, h.win, 0xD020, &v, before, before + 1u, 0x2000), RL_OK);
    CHECK_EQ(h.last_access, free_read);
    CHECK_EQ(rl_c64_cpu_now(&h), free_read);
    rl_c64_cpu_free(&h);

    boot();
    display_on(&m);
    c = start();
    CHECK_EQ(store(c, h.win, 0xD020, 0x03, before, before + 1u, 0x2000), RL_OK);
    CHECK_EQ(h.last_access, base + 1u);
    CHECK_EQ(rl_c64_cpu_now(&h), base + 1u);
    CHECK_EQ(m.vic.reg[0x20], 0x03);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_cia1_timer_irq_is_masked_by_i_then_taken_in_the_right_cycle)
{
    boot();
    rl_ctx *c = start();
    program_timer(c, 0xDC00, 0x40);
    g.irq_ack = 1;
    c->fi = 1;
    for (int i = 0; i < 400; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    CHECK(m.cia1_irq);
    c->fi = 0;
    for (int i = 0; i < 4 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    CHECK_EQ(c->fi, 0);
    for (int i = 0; i < 100; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK(g.entries >= 1);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_cia1_irq_is_polled_in_the_next_to_last_cycle)
{
    boot();
    rl_ctx *c = start();
    c->fi = 0;
    g.irq_ack = 1;
    program_timer(c, 0xDC00, 0x7B);
    for (int i = 0; i < 20000 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    uint64_t when = m.irq_cycle;
    printf("    CIA1 IRQ asserted at %llu, entered at %llu\n", (unsigned long long)when,
           (unsigned long long)g.entry_at[0]);
    CHECK(g.entry_at[0] >= when + 1u);
    CHECK(g.entry_at[0] <= when + 4u);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_restore_key_is_an_nmi_edge_taken_even_with_i_set)
{
    boot();
    rl_ctx *c = start();
    c->fi = 1;
    for (int i = 0; i < 50; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    rl_c64_cpu_restore_key(&h, true);
    uint64_t pressed = rl_c64_cpu_now(&h);
    for (int i = 0; i < 6 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    CHECK(g.entry_at[0] > pressed);
    CHECK(g.entry_at[0] <= pressed + 4u);
    for (int i = 0; i < 200; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    rl_c64_cpu_restore_key(&h, false);
    for (int i = 0; i < 50; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    rl_c64_cpu_restore_key(&h, true);
    for (int i = 0; i < 6 && g.entries < 2; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 2);
    CHECK_EQ(g.entry_kind[1], RL_MOS6502_ENTRY_NMI);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_cia2_timer_is_an_nmi_and_cia1_is_not)
{
    boot();
    rl_ctx *c = start();
    c->fi = 1;
    g.nmi_ack = 1;
    program_timer(c, 0xDD00, 0x60);
    for (int i = 0; i < 20000 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_NMI);
    uint64_t when = m.nmi_cycle;
    printf("    CIA2 NMI asserted at %llu, entered at %llu\n", (unsigned long long)when,
           (unsigned long long)g.entry_at[0]);
    CHECK(g.entry_at[0] >= when + 1u);
    CHECK(g.entry_at[0] <= when + 4u);
    for (int i = 0; i < 400; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK(g.entries >= 1);
    for (int i = 0; i < g.entries && i < 8; i++)
        CHECK_EQ(g.entry_kind[i], RL_MOS6502_ENTRY_NMI);
    rl_c64_cpu_free(&h);

    boot();
    c = start();
    c->fi = 1;
    program_timer(c, 0xDC00, 0x60);
    for (int i = 0; i < 1000; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_cartridge_irq_and_nmi_pins_interrupt_the_cpu)
{
    boot();
    rl_ctx *c = start();
    c->fi = 0;
    g.cart_ack = 1;
    for (int i = 0; i < 20; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 0);
    rl_c64_cart_irq_w(&m, true, rl_c64_cpu_now(&h));
    rl_c64_cpu_changed(&h);
    for (int i = 0; i < 6 && !g.entries; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    for (int i = 0; i < 100; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK(!m.exp_irq);
    c->fi = 1;
    g.nmi_ack = 2;
    rl_c64_cart_nmi_w(&m, true, rl_c64_cpu_now(&h));
    rl_c64_cpu_changed(&h);
    for (int i = 0; i < 6 && g.entries < 2; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(g.entries, 2);
    CHECK_EQ(g.entry_kind[1], RL_MOS6502_ENTRY_NMI);
    CHECK(!m.exp_nmi);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_port_write_switches_the_bank_the_next_fetch_dispatches_into)
{
    rl_c64_code code[] = {{RL_C64_SRC_RAM, 0xE000, ram_e000}, {RL_C64_SRC_KERNAL, 0x0000, kernal_switch}};
    boot_with(RL_C64_PAL, RL_C64_CPU_6510, code, 2);
    m.ram[0xE001] = 0x99;
    CHECK(rl_c64_cpu_find(&h, 0xE000) == kernal_switch);
    CHECK_EQ(rl_c64_cpu_run(&h, 0xE000), RL_OK);
    CHECK_EQ(g.ran_k, 1);
    CHECK_EQ(g.ran_ram, 1);
    CHECK_EQ(g.seen, 0xE0);
    CHECK_EQ(g.seen2, 0x99);
    CHECK_EQ(rl_c64_source_of(&m, 0xE000, false), RL_C64_SRC_RAM);
    CHECK(rl_c64_cpu_find(&h, 0xE000) == ram_e000);
    CHECK(h.st.dispatches >= 2);
    CHECK_EQ(m.ddr, 0x2F);
    CHECK_EQ(m.port, 0x35);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_a_miss_in_a_banked_address_is_the_discovery_stop_not_the_unit)
{
    rl_c64_code code[] = {{RL_C64_SRC_KERNAL, 0x0000, kernal_boot}};
    boot_with(RL_C64_PAL, RL_C64_CPU_6510, code, 1);
    CHECK_EQ(rl_c64_source_of(&m, 0xA000, false), RL_C64_SRC_BASIC);
    CHECK(rl_c64_cpu_find(&h, 0xA000) == NULL);
    CHECK_EQ(rl_c64_cpu_run(&h, 0xA000), RL_PENDING);
    CHECK_EQ(g.ran_unit, 0);
    CHECK_EQ(g.ran_basic, 0);
    CHECK_EQ(g.insns, 0);
    CHECK(rl_common(h.ctx)->pend.kind != RL_PEND_NONE);
    rl_c64_cpu_free(&h);


    boot_with(RL_C64_PAL, RL_C64_CPU_6510, code, 1);
    rl_c64_write(&m, 0, 0x2F, 1);
    rl_c64_write(&m, 1, 0x34, 2);
    CHECK_EQ(rl_c64_source_of(&m, 0xA000, false), RL_C64_SRC_RAM);
    CHECK_EQ(rl_c64_cpu_run(&h, 0xA000), RL_OK);
    CHECK_EQ(g.ran_unit, 1);
    rl_c64_cpu_free(&h);

    boot_with(RL_C64_PAL, RL_C64_CPU_6510, NULL, 0);
    CHECK_EQ(rl_c64_cpu_run(&h, 0xE000), RL_PENDING);
    CHECK_EQ(g.booted, 0);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_a_banked_entry_for_basic_is_found_only_while_basic_shows)
{
    rl_c64_code code[] = {{RL_C64_SRC_BASIC, 0x0010, basic_code}};
    boot_with(RL_C64_PAL, RL_C64_CPU_6510, code, 1);
    CHECK(rl_c64_cpu_find(&h, 0xA010) == basic_code);
    CHECK(rl_c64_cpu_find(&h, 0xA011) == NULL);
    CHECK_EQ(rl_c64_cpu_run(&h, 0xA010), RL_OK);
    CHECK_EQ(g.ran_basic, 1);
    rl_c64_write(&m, 0, 0x2F, 1);
    rl_c64_write(&m, 1, 0x36, 2);
    CHECK(rl_c64_cpu_find(&h, 0xA010) == NULL);
    uint32_t off;
    CHECK_EQ(rl_c64_code_source(&m, 0xA010, &off), RL_C64_SRC_RAM);
    CHECK_EQ(off, 0xA010);
    rl_c64_write(&m, 1, 0x37, 3);
    CHECK_EQ(rl_c64_code_source(&m, 0xA010, &off), RL_C64_SRC_BASIC);
    CHECK_EQ(off, 0x0010);
    CHECK_EQ(rl_c64_code_source(&m, 0xD012, &off), RL_C64_SRC_IO);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_colour_ram_upper_nibble_is_the_vic_ii_fetch_through_the_cpu_too)
{
    boot();
    memset(m.ram + 0x2000, 0xC6, 0x2000);
    rl_ctx *c = start();
    uint8_t v;
    CHECK_EQ(store(c, h.win, 0xD805, 0x0A, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(load(c, h.win, 0xD805, &v, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(v & 0x0F, 0x0A);
    CHECK_EQ(v & 0xF0, 0xC0);
    CHECK_EQ(v & 0xF0, rl_vic2_bus(&m.vic) & 0xF0);
    memset(m.ram + 0x2000, 0x3D, 0x2000);
    for (int i = 0; i < 10; i++)
        CHECK_EQ(insn(c, h.win, 2, 0x2000), RL_OK);
    CHECK_EQ(load(c, h.win, 0xD805, &v, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(v, 0x3A);
    rl_c64_cpu_free(&h);
}

static void port_fade_through_the_cpu(rl_c64_cpu_model cpu, uint32_t fade)
{
    boot_with(RL_C64_PAL, cpu, NULL, 0);
    CHECK_EQ(m.fade_cycles, fade);
    rl_ctx *c = start();
    uint8_t v;
    CHECK_EQ(store(c, h.win, 0x0000, 0xFF, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0x0001, 0xC7, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0x0000, 0x3F, 3, 4, 0x2000), RL_OK);
    uint64_t t0 = h.last_access;
    CHECK_EQ(load_at(c, h.win, 0x0001, &v, t0 + 100u), RL_OK);
    CHECK_EQ(v & 0xC0, 0xC0);
    CHECK_EQ(load_at(c, h.win, 0x0001, &v, t0 + fade - 1u), RL_OK);
    CHECK_EQ(h.last_access, t0 + fade - 1u);
    CHECK_EQ(v & 0xC0, 0xC0);
    CHECK_EQ(load_at(c, h.win, 0x0001, &v, t0 + fade + 1u), RL_OK);
    CHECK_EQ(v & 0xC0, 0x00);
    CHECK_EQ(v & 0x07, 0x07);
    rl_c64_cpu_free(&h);
}

TEST(c64_cpu_6510_port_bits_6_and_7_fade_after_350000_cycles)
{
    port_fade_through_the_cpu(RL_C64_CPU_6510, RL_C64_PORT_FADE_6510);
}

TEST(c64_cpu_8500_port_bits_6_and_7_fade_after_200000_cycles)
{
    port_fade_through_the_cpu(RL_C64_CPU_8500, RL_C64_PORT_FADE_8500);
}

TEST(c64_cpu_reset_line_takes_the_reset_entry_and_resets_the_port)
{
    boot();
    rl_ctx *c = start();
    CHECK_EQ(store(c, h.win, 0x0000, 0x2F, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(store(c, h.win, 0x0001, 0x34, 3, 4, 0x2000), RL_OK);
    CHECK_EQ(rl_c64_source_of(&m, 0xE000, false), RL_C64_SRC_RAM);
    rl_c64_cpu_reset(&h);
    CHECK_EQ(insn(c, h.win, 2, 0x2345), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(m.ddr, 0);
    CHECK_EQ(rl_c64_source_of(&m, 0xE000, false), RL_C64_SRC_KERNAL);
    rl_c64_cpu_free(&h);
}
