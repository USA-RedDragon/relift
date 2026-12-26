/**
 * @file cpu_test.c
 * @brief The BBC machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is (cycles charged, device
 * accesses through rl_io_read and rl_io_write, a sync point when the budget
 * is spent) and a synthetic MOS image: RESET through the vector, a store to a
 * VIA register that starts a timer, the IRQ taken in its cycle through the
 * wake event and the IRQ entry block, the 1 MHz stretch charged to the clock,
 * and dispatch by bank (the MOS, a sideways slot, RAM) with a miss ending in
 * the discovery stop. No real ROM is used.
 */
#include "cpu.h"
#include "runner.h"

static rl_bbc_machine m;
static rl_bbc_cpu h;
static uint8_t os[RL_BBC_OS_SIZE];
static uint8_t rom[RL_BBC_SLOT_SIZE];

static struct {
    int irqs, resets, boot, slot, ran_ram, bank;
    uint64_t irq_at, store_at, after_store;
    uint16_t vec;
} g;

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem)
{
    g.irqs++;
    g.irq_at = rl_bbc_cpu_now(&h);
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    rl_io_write(c, mem, 0xFE6D, 1, 0x40);
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    g.resets++;
    c->s = (uint8_t)(c->s - 3u);
    c->fi = 1;
    c->time.budget -= 5;
    g.vec = (uint16_t)rl_io_read(c, mem, 0xFFFC, 2);
    c->time.budget -= 2;
    RL_MUSTTAIL return rl_indirect(c, g.vec)(c, mem);
}

static uint64_t mos_boot(rl_ctx *c, uint8_t *mem)
{
    g.boot++;
    c->fi = 0;
    rl_io_write(c, mem, 0xFE6E, 1, 0xC0);
    rl_io_write(c, mem, 0xFE64, 1, 40);
    g.store_at = rl_bbc_cpu_now(&h);
    rl_io_write(c, mem, 0xFE65, 1, 0);
    g.after_store = rl_bbc_cpu_now(&h);
    for (int i = 0; i < 400 && !g.irqs; i++) {
        c->time.budget -= 2;
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, 0xC010);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
    rl_io_write(c, mem, 0xFE30, 1, 3);
    RL_MUSTTAIL return rl_indirect(c, 0x8000)(c, mem);
}

static uint64_t slot3(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.slot++;
    c->time.budget -= 4;
    rl_io_write(c, mem, 0xFE30, 1, 0);
    g.bank = rl_bbc_code_bank(&m, 0x8000);
    return RL_OK;
}

static uint64_t ram_8000(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.ran_ram++;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x0200, 1, 0, ram_8000},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static rl_unit unit;
static const rl_bbc_code code[] = {
    {RL_BBC_BANK_MOS, 0xC000, mos_boot},
    {RL_BBC_BANK_SLOT0 + 3, 0x8000, slot3},
};

static int boot(rl_bbc_model model)
{
    memset(&g, 0, sizeof g);
    memset(os, 0xEA, sizeof os);
    os[0x3FFC] = 0x00;
    os[0x3FFD] = 0xC0;
    memset(rom, 0x60, sizeof rom);
    unit = (rl_unit){.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = sizeof fns / sizeof fns[0],
                     .fns = fns, .name = "bbc-cpu-test"};
    const rl_unit *list[] = {&unit};
    rl_bbc_config cfg = {model, os, sizeof os, NULL};
    if (rl_bbc_cpu_init(&h, &m, &cfg, list, 1, code, sizeof code / sizeof code[0]) != 0)
        return -1;
    rl_bbc_set_rom(&m, 3, rom);
    return 0;
}

TEST(reset_boots_through_the_mos_vector_and_the_via_timer_irq_is_taken)
{
    CHECK_EQ(boot(RL_BBC_B), 0);
    CHECK_EQ(rl_bbc_cpu_run(&h, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET), RL_OK);
    CHECK_EQ(g.resets, 1);
    CHECK_EQ(g.vec, 0xC000);
    CHECK_EQ(g.boot, 1);
    CHECK_EQ(g.irqs, 1);
    CHECK(g.irq_at > g.store_at);
    CHECK(g.irq_at < g.store_at + 200);
    rl_bbc_cpu_free(&h);
}

TEST(a_1_mhz_store_stalls_the_cpu_clock_to_the_next_1_mhz_edge)
{
    CHECK_EQ(boot(RL_BBC_B), 0);
    CHECK_EQ(rl_bbc_cpu_run(&h, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET), RL_OK);
    CHECK(g.after_store - g.store_at >= 1);
    CHECK(g.after_store - g.store_at <= 2);
    rl_bbc_cpu_free(&h);
}

TEST(dispatch_follows_romsel_into_the_slot_and_back_to_ram_code)
{
    CHECK_EQ(boot(RL_BBC_B), 0);
    CHECK_EQ(rl_bbc_cpu_run(&h, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET), RL_OK);
    CHECK_EQ(g.slot, 1);
    CHECK_EQ(g.bank, RL_BBC_BANK_SLOT0);
    CHECK_EQ(rl_bbc_code_bank(&m, 0x8000), RL_BBC_BANK_SLOT0);
    CHECK_EQ(rl_bbc_code_bank(&m, 0xC000), RL_BBC_BANK_MOS);
    CHECK_EQ(rl_bbc_code_bank(&m, 0x1000), RL_BBC_BANK_RAM);
    rl_bbc_cpu_free(&h);
}

TEST(a_jump_to_a_banked_address_with_no_code_is_a_discovery_stop)
{
    CHECK_EQ(boot(RL_BBC_B), 0);
    CHECK(rl_bbc_cpu_find(&h, 0x9000) == NULL);
    CHECK(rl_bbc_cpu_find(&h, 0xC000) != NULL);
    rl_bbc_cpu_free(&h);
}

TEST(master_hazel_and_andy_make_the_code_bank_ram)
{
    CHECK_EQ(boot(RL_BBC_MASTER), 0);
    rl_bbc_write(&m, 0xFE34, RL_BBC_ACC_Y, 0);
    CHECK_EQ(rl_bbc_code_bank(&m, 0xC100), RL_BBC_BANK_RAM);
    CHECK_EQ(rl_bbc_code_bank(&m, 0xE100), RL_BBC_BANK_MOS);
    rl_bbc_write(&m, 0xFE30, 0x83, 0);
    CHECK_EQ(rl_bbc_code_bank(&m, 0x8100), RL_BBC_BANK_RAM);
    CHECK_EQ(rl_bbc_code_bank(&m, 0x9100), RL_BBC_BANK_SLOT0 + 3);
    rl_bbc_cpu_free(&h);
}
