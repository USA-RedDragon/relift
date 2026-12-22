/**
 * @file test_ps1.c
 * @brief The PlayStation memory map: segment translation and its address
 * and bus errors, RAM and its mirrors, the scratchpad (not in KSEG1), the
 * memory control registers with their reset values, the expansion region,
 * the BIOS ROM, the I/O hooks, cache isolation and the cache control
 * register.
 */
#include "runner.h"

#include "ps1.h"

static uint32_t xl(uint32_t v, bool user, rl_ps1_xlat *r)
{
    uint32_t p = 0xDEADBEEFu;
    *r = rl_ps1_translate(v, user, &p);
    return p;
}

TEST(segments_translate)
{
    rl_ps1_xlat r;
    CHECK_EQ(xl(0x00001234u, false, &r), 0x1234u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    CHECK_EQ(xl(0x80001234u, false, &r), 0x1234u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    CHECK_EQ(xl(0xA0001234u, false, &r), 0x1234u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    CHECK_EQ(xl(0xBFC00000u, false, &r), 0x1FC00000u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    CHECK_EQ(xl(0x9F800010u, false, &r), 0x1F800010u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    xl(0xBF800010u, false, &r);
    CHECK_EQ(r, RL_PS1_XLAT_BUS);
    CHECK_EQ(xl(0xBF801070u, false, &r), 0x1F801070u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    CHECK_EQ(xl(0xFFFE0130u, false, &r), 0xFFFE0130u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    xl(0xFFFE0134u, false, &r);
    CHECK_EQ(r, RL_PS1_XLAT_BUS);
    xl(0xC0000000u, false, &r);
    CHECK_EQ(r, RL_PS1_XLAT_BUS);
    xl(0x20000000u, false, &r);
    CHECK_EQ(r, RL_PS1_XLAT_BUS);
}

TEST(user_mode_stays_in_kuseg)
{
    rl_ps1_xlat r;
    CHECK_EQ(xl(0x00400000u, true, &r), 0x400000u);
    CHECK_EQ(r, RL_PS1_XLAT_OK);
    xl(0x80000000u, true, &r);
    CHECK_EQ(r, RL_PS1_XLAT_ADDRESS);
    xl(0xA0000000u, true, &r);
    CHECK_EQ(r, RL_PS1_XLAT_ADDRESS);
    xl(0xFFFE0130u, true, &r);
    CHECK_EQ(r, RL_PS1_XLAT_ADDRESS);
}

TEST(ram_mirrors_four_times)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x00000100u, 4, 0x11223344u));
    uint32_t v = 0;
    for (uint32_t k = 0; k < 4; k++) {
        CHECK(rl_ps1_read(m, 0x00000100u + k * RL_PS1_RAM_SIZE, 4, &v));
        CHECK_EQ(v, 0x11223344u);
    }
    CHECK(rl_ps1_write(m, 0x00600100u, 1, 0xAB));
    CHECK(rl_ps1_read(m, 0x00000100u, 4, &v));
    CHECK_EQ(v, 0x112233ABu);
    CHECK(!rl_ps1_read(m, 0x00800000u, 4, &v));
    CHECK(!rl_ps1_write(m, 0x00800000u, 4, 0));
    CHECK_EQ(rl_ps1_ram(m)[0x100], 0xAB);
    CHECK_EQ(rl_ps1_ram(m)[0x103], 0x11);
    CHECK(rl_ps1_read(m, 0x00000102u, 2, &v));
    CHECK_EQ(v, 0x1122u);
    rl_ps1_destroy(m);
}

TEST(scratchpad_is_1k)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, RL_PS1_SCRATCH_BASE + 0x3FC, 4, 0xCAFEF00Du));
    uint32_t v = 0;
    CHECK(rl_ps1_read(m, RL_PS1_SCRATCH_BASE + 0x3FC, 4, &v));
    CHECK_EQ(v, 0xCAFEF00Du);
    CHECK_EQ(rl_ps1_scratch(m)[0x3FC], 0x0D);
    CHECK(!rl_ps1_read(m, RL_PS1_SCRATCH_BASE + 0x400, 4, &v));
    rl_ps1_destroy(m);
}

TEST(memory_control_resets_and_holds)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t v = 0;
    CHECK(rl_ps1_read(m, 0x1F801000u, 4, &v));
    CHECK_EQ(v, 0x1F000000u);
    CHECK(rl_ps1_read(m, 0x1F801004u, 4, &v));
    CHECK_EQ(v, 0x1F802000u);
    CHECK(rl_ps1_read(m, 0x1F801020u, 4, &v));
    CHECK_EQ(v, 0x00031125u);
    CHECK(rl_ps1_read(m, RL_PS1_RAM_SIZE_REG, 4, &v));
    CHECK_EQ(v, 0x00000B88u);
    CHECK(rl_ps1_write(m, RL_PS1_RAM_SIZE_REG, 4, 0x00000888u));
    CHECK(rl_ps1_read(m, RL_PS1_RAM_SIZE_REG, 4, &v));
    CHECK_EQ(v, 0x00000888u);
    CHECK(rl_ps1_write(m, 0x1F801008u + 1, 1, 0x5A));
    CHECK(rl_ps1_read(m, 0x1F801008u, 4, &v));
    CHECK_EQ(v, 0x00135A3Fu);
    CHECK(rl_ps1_read(m, 0x1F801009u, 1, &v));
    CHECK_EQ(v, 0x5Au);
    rl_ps1_destroy(m);
}

TEST(expansion_and_bios)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t v = 0;
    CHECK(rl_ps1_read(m, RL_PS1_EXP1_BASE, 4, &v));
    CHECK_EQ(v, 0xFFFFFFFFu);
    CHECK(rl_ps1_read(m, RL_PS1_EXP1_BASE + 1, 1, &v));
    CHECK_EQ(v, 0xFFu);
    CHECK(rl_ps1_write(m, RL_PS1_EXP1_BASE, 4, 0));
    /* No BIOS set: the reset word the capture shows, then all ones. */
    CHECK(rl_ps1_read(m, RL_PS1_BIOS_BASE, 4, &v));
    CHECK_EQ(v, 0x3C080013u);
    CHECK(rl_ps1_read(m, RL_PS1_BIOS_BASE + 4, 4, &v));
    CHECK_EQ(v, 0xFFFFFFFFu);
    const uint8_t rom[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    rl_ps1_set_bios(m, rom, sizeof rom);
    CHECK(rl_ps1_read(m, RL_PS1_BIOS_BASE + 4, 4, &v));
    CHECK_EQ(v, 0x08070605u);
    CHECK(rl_ps1_write(m, RL_PS1_BIOS_BASE, 4, 0));
    CHECK(rl_ps1_read(m, RL_PS1_BIOS_BASE, 4, &v));
    CHECK_EQ(v, 0x04030201u);
    CHECK_EQ(rl_ps1_get_stats(m)->rom_stores, 1);
    CHECK(rl_ps1_read(m, RL_PS1_BIOS_END - 4, 4, &v));
    CHECK_EQ(v, 0xFFFFFFFFu);
    CHECK(!rl_ps1_read(m, RL_PS1_BIOS_END, 4, &v));
    rl_ps1_destroy(m);
}

static uint32_t rd32(rl_ps1 *m, uint32_t a);

TEST(expansion_rom_read_only_range_and_detach)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    const uint8_t rom[] = {1, 2, 3, 4, 5, 6};
    const uint32_t base = RL_PS1_EXP1_BASE;
    CHECK_EQ(rd32(m, base), 0xFFFFFFFFu);
    rl_ps1_set_expansion_rom(m, rom, sizeof rom);
    CHECK_EQ(rd32(m, base), 0x04030201u);
    CHECK_EQ(rd32(m, base + 4), 0xFFFFFFFFu);
    uint32_t value;
    CHECK(rl_ps1_read(m, base + 4, 2, &value));
    CHECK_EQ(value, 0x0605u);
    CHECK(rl_ps1_read(m, base + 5, 1, &value));
    CHECK_EQ(value, 6u);
    CHECK(rl_ps1_write(m, base, 4, 0));
    CHECK_EQ(rd32(m, base), 0x04030201u);
    rl_ps1_set_expansion_rom(m, NULL, 0);
    CHECK_EQ(rd32(m, base), 0xFFFFFFFFu);
    rl_ps1_destroy(m);
}

static struct {
    uint32_t addr;
    uint32_t size;
    uint32_t value;
    int reads;
} hk;

static uint32_t hook_read(void *user, uint32_t paddr, uint32_t size)
{
    (void)user;
    hk.reads++;
    hk.addr = paddr;
    hk.size = size;
    return 0x1234u;
}

static void hook_write(void *user, uint32_t paddr, uint32_t size, uint32_t value)
{
    (void)user;
    hk.addr = paddr;
    hk.size = size;
    hk.value = value;
}

TEST(io_window_goes_to_the_hooks)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t v = 7;
    CHECK(rl_ps1_read(m, 0x1F801400u, 4, &v));
    CHECK_EQ(v, 0u);
    CHECK_EQ(rl_ps1_get_stats(m)->io_unhandled, 1);
    rl_ps1_io io = {hook_read, hook_write, NULL};
    rl_ps1_set_io(m, &io);
    CHECK(rl_ps1_read(m, 0x1F801400u, 2, &v));
    CHECK_EQ(v, 0x1234u);
    CHECK_EQ(hk.addr, 0x1F801400u);
    CHECK_EQ(hk.size, 2);
    CHECK(rl_ps1_write(m, 0x1F801404u, 4, 0xE1000000u));
    CHECK_EQ(hk.addr, 0x1F801404u);
    CHECK_EQ(hk.value, 0xE1000000u);
    CHECK(rl_ps1_write(m, 0x1F802041u, 1, 0x0F));
    CHECK_EQ(hk.addr, 0x1F802041u);
    CHECK_EQ(hk.size, 1);
    CHECK_EQ(hk.reads, 2 - 1);
    CHECK(!rl_ps1_read(m, RL_PS1_EXP2_END, 4, &v));
    rl_ps1_destroy(m);
}

TEST(isolation_drops_stores_and_reads_zero)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x100, 4, 0x55555555u));
    rl_ps1_set_isolated(m, true);
    CHECK(rl_ps1_write(m, 0x100, 4, 0xAAAAAAAAu));
    uint32_t v = 9;
    CHECK(rl_ps1_read(m, 0x100, 4, &v));
    CHECK_EQ(v, 0u);
    CHECK_EQ(rl_ps1_get_stats(m)->isolated_stores, 1);
    rl_ps1_set_isolated(m, false);
    CHECK(rl_ps1_read(m, 0x100, 4, &v));
    CHECK_EQ(v, 0x55555555u);
    rl_ps1_destroy(m);
}

TEST(cache_control_register)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK_EQ(rl_ps1_cache_control(m), 0u);
    CHECK(rl_ps1_write(m, RL_PS1_CACHE_CTRL, 4, 0x0001E988u));
    uint32_t v = 0;
    CHECK(rl_ps1_read(m, RL_PS1_CACHE_CTRL, 4, &v));
    CHECK_EQ(v, 0x0001E988u);
    CHECK_EQ(rl_ps1_cache_control(m), 0x0001E988u);
    rl_ps1_destroy(m);
}

TEST(interrupt_controller_acknowledges_by_writing_zero)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t v = 9;
    CHECK(rl_ps1_read(m, RL_PS1_I_STAT, 4, &v));
    CHECK_EQ(v, 0u);
    rl_ps1_irq_raise(m, RL_PS1_IRQ_VBLANK | RL_PS1_IRQ_TMR1);
    CHECK(rl_ps1_read(m, RL_PS1_I_STAT, 4, &v));
    CHECK_EQ(v, 0x21u);
    CHECK(!rl_ps1_irq_line(m));
    CHECK(rl_ps1_write(m, RL_PS1_I_MASK, 4, 0xFFFFFFFFu));
    CHECK(rl_ps1_read(m, RL_PS1_I_MASK, 4, &v));
    CHECK_EQ(v, 0x7FFu);
    CHECK(rl_ps1_irq_line(m));
    CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 4, 0xFFFFFFFFu));
    CHECK_EQ(rl_ps1_irq_stat(m), 0x21u);
    CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 4, ~1u));
    CHECK_EQ(rl_ps1_irq_stat(m), 0x20u);
    CHECK(rl_ps1_irq_line(m));
    CHECK(rl_ps1_write(m, RL_PS1_I_MASK, 2, 0x001Fu));
    CHECK(!rl_ps1_irq_line(m));
    CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 2, 0x0000u));
    CHECK_EQ(rl_ps1_irq_stat(m), 0u);
    rl_ps1_irq_raise(m, 0xFFFFFFFFu);
    CHECK_EQ(rl_ps1_irq_stat(m), 0x7FFu);
    rl_ps1_destroy(m);
}

TEST(interrupt_controller_drives_the_scheduler_line)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_sched *s = rl_sched_create(NULL);
    CHECK(s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, NULL);
    CHECK(rl_ps1_write(m, RL_PS1_I_MASK, 4, RL_PS1_IRQ_DMA));
    rl_ps1_irq_raise(m, RL_PS1_IRQ_DMA);
    rl_sched_set_mask(k, UINT64_C(1) << RL_PS1_LINE_IRQ);
    CHECK_EQ(rl_sched_pending(k), UINT64_C(1) << RL_PS1_LINE_IRQ);
    CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 4, 0u));
    CHECK_EQ(rl_sched_pending(k), 0u);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
}

static uint32_t rd16(rl_ps1 *m, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, 2, &v);
    return v;
}

TEST(timer_counts_the_system_clock)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK_EQ(rd16(m, 0x1F801104u), 0x400u);
    CHECK(rl_ps1_write(m, 0x1F801104u, 2, 0));
    rl_ps1_set_now(m, 1000);
    CHECK_EQ(rd16(m, 0x1F801100u), 1000u);
    rl_ps1_set_now(m, 1000 + 0x10000 + 5);
    CHECK_EQ(rd16(m, 0x1F801100u), 1005u);
    CHECK_EQ(rd16(m, 0x1F801104u) & 0x1000u, 0x1000u);
    CHECK_EQ(rd16(m, 0x1F801104u) & 0x1800u, 0u);
    rl_ps1_destroy(m);
}

/** ps1-tests timers (hardware log): reset at target holds the target for a tick, then 0; target + 1 is never seen. */
TEST(timer_resets_after_holding_its_target)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1F801128u, 2, 10));
    CHECK(rl_ps1_write(m, 0x1F801124u, 2, 1u << 3));
    CHECK(rl_ps1_write(m, 0x1F801120u, 2, 0));
    rd16(m, 0x1F801124u);
    uint32_t seen[12] = {0};
    for (uint64_t c = 0; c < 200; c++) {
        rl_ps1_set_now(m, c);
        uint32_t v = rd16(m, 0x1F801120u);
        CHECK(v <= 11);
        seen[v]++;
    }
    CHECK(seen[10] != 0);
    CHECK_EQ(seen[11], 0u);
    CHECK_EQ(rd16(m, 0x1F801124u) & 0x1800u, 0x0800u);
    rl_ps1_destroy(m);
}

TEST(timer2_divides_by_eight_and_stops_in_sync_mode_0)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1F801124u, 2, 2u << 8));
    rl_ps1_set_now(m, 800);
    CHECK_EQ(rd16(m, 0x1F801120u), 100u);
    CHECK(rl_ps1_write(m, 0x1F801124u, 2, 1u));
    rl_ps1_set_now(m, 5000);
    CHECK_EQ(rd16(m, 0x1F801120u), 0u);
    rl_ps1_destroy(m);
}

TEST(timer_target_interrupt_is_one_shot_unless_repeat)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1F801108u, 2, 100));
    CHECK(rl_ps1_write(m, 0x1F801104u, 2, (1u << 3) | (1u << 4)));
    rl_ps1_set_now(m, 50);
    CHECK_EQ(rl_ps1_irq_stat(m), 0u);
    rl_ps1_set_now(m, 100);
    rd16(m, 0x1F801100u);
    CHECK_EQ(rl_ps1_irq_stat(m), RL_PS1_IRQ_TMR0);
    CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 4, 0));
    rl_ps1_set_now(m, 400);
    rd16(m, 0x1F801100u);
    CHECK_EQ(rl_ps1_irq_stat(m), 0u);
    CHECK(rl_ps1_write(m, 0x1F801104u, 2, (1u << 3) | (1u << 4) | (1u << 6)));
    rl_ps1_set_now(m, 400 + 101 * 3);
    rd16(m, 0x1F801100u);
    CHECK_EQ(rl_ps1_irq_stat(m), RL_PS1_IRQ_TMR0);
    rl_ps1_destroy(m);
}

static uint32_t rd32(rl_ps1 *m, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, 4, &v);
    return v;
}

static uint32_t ram32(rl_ps1 *m, uint32_t a)
{
    const uint8_t *p = rl_ps1_ram(m) + a;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

enum { OTC_MADR = 0x1F8010E0u, OTC_BCR = 0x1F8010E4u, OTC_CHCR = 0x1F8010E8u, DPCR = 0x1F8010F0u, DICR = 0x1F8010F4u };

/** ps1-tests dma/otc-test (hardware log, all pass): the reverse list, the start bits, which bits stick, master disable. */
TEST(dma_otc_builds_the_reverse_list)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK_EQ(rd32(m, DPCR), 0x07654321u);
    for (uint32_t i = 0; i < 4; i++)
        CHECK(rl_ps1_write(m, 0x1000 + 4 * i, 4, 0x11111111u * (i + 1)));
    CHECK(rl_ps1_write(m, DPCR, 4, 0x0F654321u));
    CHECK(rl_ps1_write(m, OTC_MADR, 4, 0x8000100Cu));
    CHECK(rl_ps1_write(m, OTC_BCR, 4, 4));
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x11000002u));
    CHECK_EQ(ram32(m, 0x100C), 0x1008u);
    CHECK_EQ(ram32(m, 0x1008), 0x1004u);
    CHECK_EQ(ram32(m, 0x1004), 0x1000u);
    CHECK_EQ(ram32(m, 0x1000), 0xFFFFFFu);
    CHECK_EQ(rd32(m, OTC_CHCR), 0x00000002u);
    rl_ps1_destroy(m);
}

TEST(dma_otc_needs_both_start_bits_and_the_master_enable)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1000, 4, 0x11111111u));
    CHECK(rl_ps1_write(m, DPCR, 4, 0x0F654321u));
    CHECK(rl_ps1_write(m, OTC_MADR, 4, 0x1000));
    CHECK(rl_ps1_write(m, OTC_BCR, 4, 1));
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x01000002u));
    CHECK_EQ(ram32(m, 0x1000), 0x11111111u);
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x10000002u));
    CHECK_EQ(ram32(m, 0x1000), 0x11111111u);
    CHECK(rl_ps1_write(m, DPCR, 4, 0x07654321u));
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x11000002u));
    CHECK_EQ(ram32(m, 0x1000), 0x11111111u);
    rl_ps1_destroy(m);
}

TEST(dma_otc_control_bits_that_stick)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x70770703u));
    CHECK_EQ(rd32(m, OTC_CHCR), 0x50000002u);
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0));
    CHECK_EQ(rd32(m, OTC_CHCR), 0x00000002u);
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x8E88F8FCu));
    CHECK_EQ(rd32(m, OTC_CHCR), 0x00000002u);
    rl_ps1_destroy(m);
}

static uint32_t port_words[8];
static uint32_t port_n;

static void port_write(void *user, uint32_t w)
{
    (void)user;
    if (port_n < 8)
        port_words[port_n] = w;
    port_n++;
}

static uint32_t port_read(void *user)
{
    (void)user;
    return 0xA0000000u + port_n++;
}

/** A block transfer through a test port flags DICR and raises the DMA interrupt; then a two-node list (2 words, then 1 word and the end marker). */
TEST(dma_block_and_list_transfers_go_through_the_port_and_flag_dicr)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_dma_port p = {port_write, port_read, NULL, NULL, NULL};
    rl_ps1_set_dma_port(m, 4, &p);
    CHECK(rl_ps1_write(m, DPCR, 4, 0x076B4321u));
    CHECK(rl_ps1_write(m, DICR, 4, (1u << 23) | (1u << 20)));
    for (uint32_t i = 0; i < 3; i++)
        CHECK(rl_ps1_write(m, 0x2000 + 4 * i, 4, 0x100u + i));
    port_n = 0;
    CHECK(rl_ps1_write(m, 0x1F8010C0u, 4, 0x2000));
    CHECK(rl_ps1_write(m, 0x1F8010C4u, 4, 3));
    CHECK(rl_ps1_write(m, 0x1F8010C8u, 4, 0x11000001u));
    CHECK_EQ(port_n, 3u);
    CHECK_EQ(port_words[2], 0x102u);
    CHECK_EQ(rd32(m, DICR) & 0xFF000000u, 0x90000000u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, RL_PS1_IRQ_DMA);
    CHECK(rl_ps1_write(m, DICR, 4, (1u << 23) | (1u << 20) | (1u << 28)));
    CHECK_EQ(rd32(m, DICR) & 0xFF000000u, 0u);
    CHECK(rl_ps1_write(m, 0x3000, 4, 0x02003010u));
    CHECK(rl_ps1_write(m, 0x3004, 4, 0xAAu));
    CHECK(rl_ps1_write(m, 0x3008, 4, 0xBBu));
    CHECK(rl_ps1_write(m, 0x3010, 4, 0x01FFFFFFu));
    CHECK(rl_ps1_write(m, 0x3014, 4, 0xCCu));
    port_n = 0;
    CHECK(rl_ps1_write(m, 0x1F8010C0u, 4, 0x3000));
    CHECK(rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000401u));
    CHECK_EQ(port_n, 3u);
    CHECK_EQ(port_words[0], 0xAAu);
    CHECK_EQ(port_words[2], 0xCCu);
    CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0u);
    rl_ps1_destroy(m);
}

static struct {
    uint32_t cmds;
    uint32_t last[16];
    uint32_t last_n;
    uint32_t data;
} gs;

static void sink_cmd(void *user, const uint32_t *w, uint32_t n)
{
    (void)user;
    gs.cmds++;
    gs.last_n = n;
    for (uint32_t i = 0; i < n && i < 16; i++)
        gs.last[i] = w[i];
}

static void sink_data(void *user, uint32_t w)
{
    (void)user;
    (void)w;
    gs.data++;
}

TEST(gpu_gathers_whole_gp0_commands)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    memset(&gs, 0, sizeof gs);
    rl_ps1_gpu_sink s = {sink_cmd, sink_data, NULL, NULL, NULL};
    rl_ps1_set_gpu_sink(m, &s);
    rl_ps1_gp0(m, 0x28FF0000u);
    for (int i = 0; i < 3; i++)
        rl_ps1_gp0(m, 0);
    CHECK_EQ(gs.cmds, 0u);
    rl_ps1_gp0(m, 0);
    CHECK_EQ(gs.cmds, 1u);
    CHECK_EQ(gs.last_n, 5u);
    rl_ps1_gp0(m, 0x3E000000u);
    for (int i = 0; i < 10; i++)
        rl_ps1_gp0(m, 0);
    CHECK_EQ(gs.cmds, 1u);
    rl_ps1_gp0(m, 0);
    CHECK_EQ(gs.cmds, 2u);
    CHECK_EQ(gs.last_n, 12u);
    rl_ps1_gp0(m, 0x48000000u);
    rl_ps1_gp0(m, 0x00100010u);
    rl_ps1_gp0(m, 0x00200020u);
    rl_ps1_gp0(m, 0x00300030u);
    CHECK_EQ(gs.cmds, 2u);
    rl_ps1_gp0(m, 0x55555555u);
    CHECK_EQ(gs.cmds, 3u);
    CHECK_EQ(gs.last_n, 5u);
    rl_ps1_gp0(m, 0xA0000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0x00020003u);
    CHECK_EQ(gs.cmds, 4u);
    for (int i = 0; i < 3; i++)
        rl_ps1_gp0(m, 0x12345678u);
    CHECK_EQ(gs.data, 3u);
    rl_ps1_gp0(m, 0x64000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0x00100010u);
    CHECK_EQ(gs.cmds, 5u);
    CHECK_EQ(gs.data, 3u);
    rl_ps1_destroy(m);
}

/** ps1-tests gpu/gp0-e1 (hardware log, all pass). */
TEST(gpu_e1_and_textured_polygons_set_gpustat)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    const uint32_t mask = 0x87FFu;
    rl_ps1_gp1(m, 0x09000000u);
    rl_ps1_gp0(m, 0xE1000000u);
    CHECK_EQ(rl_ps1_gpustat(m) & mask, 0u);
    rl_ps1_gp0(m, 0xE1000FFFu);
    CHECK_EQ(rl_ps1_gpustat(m) & mask, 0x07FFu);
    rl_ps1_gp1(m, 0x09000001u);
    rl_ps1_gp0(m, 0xE1000FFFu);
    CHECK_EQ(rl_ps1_gpustat(m) & mask, 0x87FFu);
    rl_ps1_gp1(m, 0x09000000u);
    rl_ps1_gp0(m, 0xE1000FFFu);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x8000u, 0x8000u);
    rl_ps1_gp0(m, 0xE1000000u);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x8000u, 0u);
    rl_ps1_gp0(m, 0xE1000FFFu);
    rl_ps1_gp0(m, 0x24808080u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0x00000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0);
    CHECK_EQ(rl_ps1_gpustat(m) & mask, 0x0600u);
    rl_ps1_destroy(m);
}

/** ps1-tests gpu/gpustat (hardware log): bit 25 follows the DMA direction; idle, the GPU takes commands and DMA blocks. */
TEST(gpu_gpustat_dma_request_follows_the_direction)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t s = rl_ps1_gpustat(m);
    CHECK_EQ(s & (1u << 26), 1u << 26);
    CHECK_EQ(s & (1u << 28), 1u << 28);
    CHECK_EQ(s & (1u << 27), 0u);
    CHECK_EQ(s & (1u << 25), 0u);
    rl_ps1_gp1(m, 0x04000002u);
    s = rl_ps1_gpustat(m);
    CHECK_EQ(s & (1u << 25), 1u << 25);
    CHECK_EQ((s >> 29) & 3u, 2u);
    rl_ps1_gp1(m, 0x04000003u);
    CHECK_EQ(rl_ps1_gpustat(m) & (1u << 25), 0u);
    rl_ps1_gp0(m, 0xC0000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 0x00010002u);
    CHECK_EQ(rl_ps1_gpustat(m) & (1u << 25), 1u << 25);
    rl_ps1_gpuread(m);
    CHECK_EQ(rl_ps1_gpustat(m) & (1u << 27), 0u);
    rl_ps1_gp1(m, 0x10000007u);
    CHECK_EQ(rl_ps1_gpuread(m), 2u);
    rl_ps1_gp0(m, 0xE3012345u);
    rl_ps1_gp1(m, 0x10000003u);
    CHECK_EQ(rl_ps1_gpuread(m), 0x012345u);
    rl_ps1_gp1(m, 0x08000009u);
    CHECK_EQ((rl_ps1_gpustat(m) >> 17) & 0x3Fu, 9u);
    rl_ps1_gp1(m, 0x03000000u);
    CHECK_EQ(rl_ps1_gpustat(m) & (1u << 23), 0u);
    rl_ps1_destroy(m);
}

TEST(gpu_takes_a_linked_list_through_dma_channel_2)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    memset(&gs, 0, sizeof gs);
    rl_ps1_gpu_sink s = {sink_cmd, NULL, NULL, NULL, NULL};
    rl_ps1_set_gpu_sink(m, &s);
    CHECK(rl_ps1_write(m, 0x4000, 4, 0x02004010u));
    CHECK(rl_ps1_write(m, 0x4004, 4, 0x02000000u));
    CHECK(rl_ps1_write(m, 0x4008, 4, 0u));
    CHECK(rl_ps1_write(m, 0x4010, 4, 0x01FFFFFFu));
    CHECK(rl_ps1_write(m, 0x4014, 4, 0x00000000u));
    CHECK(rl_ps1_write(m, DPCR, 4, 0x07654B21u));
    CHECK(rl_ps1_write(m, 0x1F8010A0u, 4, 0x4000));
    CHECK(rl_ps1_write(m, 0x1F8010A8u, 4, 0x01000401u));
    CHECK_EQ(gs.cmds, 1u);
    CHECK_EQ(gs.last[0], 0x02000000u);
    rl_ps1_destroy(m);
}

/** Instruction fetch timing follows Mednafen ReadInstruction. */
TEST(icache_charges_first_fill_hits_crossings_and_uncached_fetches)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m != NULL);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001000u), 4u); /* Disabled by default. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001000u), 4u);
    CHECK(rl_ps1_write(m, RL_PS1_CACHE_CTRL, 4, 0x1E988u));
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001000u), 7u); /* First word fills all four. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001004u), 0u);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001010u), 7u); /* Crosses a line. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001028u), 5u); /* Fills only the last two words. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x8000102Cu), 0u);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001024u), 6u);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0xA0001000u), 4u); /* KSEG1 cannot warm a line. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0xA0001000u), 4u);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001000u), 0u);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80002000u), 7u); /* Same direct-mapped index. */
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001000u), 7u);
    rl_ps1_icache_flush(m);
    CHECK_EQ(rl_ps1_icache_fetch(m, 0x80001004u), 6u);
    rl_ps1_destroy(m);
}

/** ps1-tests cpu/access-time (hardware log), rounded to whole cycles. */
TEST(access_cycles_follow_the_hardware_log)
{
    CHECK_EQ(rl_ps1_access_cycles(0x00001000u, 4), 5u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_SCRATCH_BASE, 4), 1u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_BIOS_BASE, 1), 7u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_BIOS_BASE, 2), 13u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_BIOS_BASE, 4), 25u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_EXP2_BASE, 4), 56u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_I_STAT, 4), 3u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_GP1, 4), 3u);
    CHECK_EQ(rl_ps1_access_cycles(0x1F801800u, 2), 14u);
    CHECK_EQ(rl_ps1_access_cycles(0x1F801DAAu, 4), 39u);
    CHECK_EQ(rl_ps1_access_cycles(RL_PS1_CACHE_CTRL, 4), 2u);
}

/** psx-spx DMA Transfer Rates: OTC 110h cycles per 100h words; the CPU waits, the flag comes at the end. */
TEST(dma_stalls_the_cpu_and_completes_at_its_last_cycle)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_sched *s = rl_sched_create(NULL);
    CHECK(s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    CHECK(rl_ps1_write(m, DPCR, 4, 0x0F654321u));
    CHECK(rl_ps1_write(m, DICR, 4, (1u << 23) | (1u << 22)));
    uint64_t c0 = rl_sched_cycles(k);
    CHECK(rl_ps1_write(m, OTC_MADR, 4, 0x13FCu));
    CHECK(rl_ps1_write(m, OTC_BCR, 4, 256));
    CHECK(rl_ps1_write(m, OTC_CHCR, 4, 0x11000002u));
    CHECK_EQ(rl_sched_cycles(k) - c0, 0x110u);
    CHECK_EQ(ram32(m, 0x1000), 0xFFFFFFu);
    CHECK_EQ(rd32(m, OTC_CHCR) & 0x01000000u, 0x01000000u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, 0u);
    rl_sched_run(k);
    CHECK_EQ(rd32(m, OTC_CHCR) & 0x01000000u, 0u);
    CHECK_EQ(rd32(m, DICR) & (1u << 30), 1u << 30);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, RL_PS1_IRQ_DMA);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
}

TEST(dma_list_headers_delay_the_end_not_the_stall)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_sched *s = rl_sched_create(NULL);
    CHECK(s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    rl_ps1_dma_port p4 = {port_write, port_read, NULL, NULL, NULL};
    rl_ps1_set_dma_port(m, 4, &p4);
    port_n = 0;
    CHECK(rl_ps1_write(m, DPCR, 4, 0x076B4321u));
    CHECK(rl_ps1_write(m, DICR, 4, (1u << 23) | (1u << 20)));
    CHECK(rl_ps1_write(m, 0x3000, 4, 0x02003010u));
    CHECK(rl_ps1_write(m, 0x3010, 4, 0x00003020u));
    CHECK(rl_ps1_write(m, 0x3020, 4, 0x01FFFFFFu));
    uint64_t c0 = rl_sched_cycles(k);
    CHECK(rl_ps1_write(m, 0x1F8010C0u, 4, 0x3000));
    CHECK(rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000401u));
    CHECK_EQ(rl_sched_cycles(k) - c0, 25u);
    rl_sched_run(k);
    CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0x01000000u);
    rl_sched_stall(k, 39);
    rl_sched_run(k);
    CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0x01000000u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, 0u);
    rl_sched_stall(k, 1);
    rl_sched_run(k);
    CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, RL_PS1_IRQ_DMA);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
}

/** Two 4-word DMA windows have one 4-cycle CPU gap; the gap does not stall the CPU. */
TEST(dma_chopping_delays_completion_irq_without_extra_cpu_stall)
{
    for (uint32_t chop = 0; chop <= 1; chop++) {
        rl_ps1 *m = rl_ps1_create();
        rl_sched *s = rl_sched_create(NULL);
        CHECK(m && s);
        rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
        CHECK(k);
        rl_ps1_attach(m, s, k);
        rl_ps1_dma_port p = {port_write, port_read, NULL, NULL, NULL};
        rl_ps1_set_dma_port(m, 4, &p);
        port_n = 0;
        CHECK(rl_ps1_write(m, DPCR, 4, 0x076B4321u));
        CHECK(rl_ps1_write(m, DICR, 4, (1u << 23) | (1u << 20)));
        CHECK(rl_ps1_write(m, 0x1F8010C0u, 4, 0x2000));
        CHECK(rl_ps1_write(m, 0x1F8010C4u, 4, 8));
        uint64_t c0 = rl_sched_cycles(k);
        CHECK(rl_ps1_write(m, 0x1F8010C8u, 4, 0x11220001u | (chop << 8)));
        CHECK_EQ(rl_sched_cycles(k) - c0, 33u);
        CHECK_EQ(port_n, 8u);
        if (chop)
            rl_sched_stall(k, 3);
        rl_sched_run(k);
        if (chop) {
            CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, 0u);
            CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0x01000000u);
            rl_sched_stall(k, 1);
            rl_sched_run(k);
        }
        CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_DMA, RL_PS1_IRQ_DMA);
        CHECK_EQ(rd32(m, 0x1F8010C8u) & 0x01000000u, 0u);
        rl_ps1_destroy(m);
        rl_sched_destroy(s);
    }
}

/** One monochrome 8x8 block cannot be transferred before its 512-cycle decode. */
TEST(mdec_dma1_waits_until_cycle_512)
{
    const uint32_t dst = 0x2000u, sentinel = 0xDEADBEEFu;
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    CHECK(rl_ps1_write(m, DPCR, 4, 0x076543A1u));
    CHECK(rl_ps1_write(m, 0x1F801824u, 4, 1u << 29));
    CHECK(rl_ps1_write(m, 0x1F801820u, 4, 0x28000001u));
    CHECK(rl_ps1_write(m, 0x1F801820u, 4, 0xFE000001u));
    CHECK(rl_ps1_write(m, dst, 4, sentinel));
    CHECK(rl_ps1_write(m, dst + 15u * 4u, 4, sentinel));
    CHECK(rl_ps1_write(m, dst + 16u * 4u, 4, sentinel));
    CHECK(rl_ps1_write(m, 0x1F801090u, 4, dst));
    CHECK(rl_ps1_write(m, 0x1F801094u, 4, (1u << 16) | 16u));
    CHECK(rl_ps1_write(m, 0x1F801098u, 4, 0x01000200u));
    rl_sched_stall(k, 511);
    rl_sched_run(k);
    CHECK_EQ(rd32(m, 0x1F801098u) & 0x01000000u, 0x01000000u);
    CHECK_EQ(ram32(m, dst), sentinel);
    CHECK_EQ(ram32(m, dst + 15u * 4u), sentinel);

    rl_sched_stall(k, 1);
    rl_sched_run(k);
    /* Inspect memory before polling again: the scheduler must wake DMA1. */
    CHECK_EQ(ram32(m, dst), 0x80808080u);
    CHECK_EQ(ram32(m, dst + 15u * 4u), 0x80808080u);
    CHECK_EQ(ram32(m, dst + 16u * 4u), sentinel);
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
}

/** psx-spx GPU Timings: NTSC frames are 263 lines of 3412.5 video clocks at 53.693175 MHz; IRQ0 at each frame's end. */
TEST(vblank_comes_at_the_ntsc_frame_rate)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_sched *s = rl_sched_create(NULL);
    CHECK(s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    uint64_t f10 = 10ull * 6825u * 263u * 33868800u / (2u * 53693175u);
    CHECK_EQ(f10, 5661208u);
    rl_sched_stall(k, f10 - 1);
    rl_sched_run(k);
    CHECK_EQ(rl_ps1_vblanks(m), 9u);
    rl_sched_stall(k, 1);
    rl_sched_run(k);
    CHECK_EQ(rl_ps1_vblanks(m), 10u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_VBLANK, RL_PS1_IRQ_VBLANK);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
}

TEST(vblank_tenth_edge_uses_guest_video_cycles_in_both_standards)
{
    for (unsigned pal = 0; pal < 2; pal++) {
        rl_ps1 *m = rl_ps1_create();
        CHECK(m != NULL);
        rl_sched *s = rl_sched_create(NULL);
        CHECK(s != NULL);
        rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
        CHECK(k != NULL);
        rl_ps1_gp1(m, 0x08000000u | (pal ? 8u : 0u));
        rl_ps1_attach(m, s, k);
        uint64_t line_clocks_x2 = pal ? 6810u : 6825u;
        uint64_t lines = pal ? 314u : 263u;
        uint64_t video_hz = pal ? 53203425u : 53693175u;
        uint64_t f10 = 10u * line_clocks_x2 * lines * 33868800u / (2u * video_hz);
        rl_sched_stall(k, f10 - 1);
        rl_sched_run(k);
        CHECK_EQ(rl_ps1_vblanks(m), 9u);
        rl_sched_stall(k, 1);
        rl_sched_run(k);
        CHECK_EQ(rl_ps1_vblanks(m), 10u);
        rl_sched_destroy(s);
        rl_ps1_destroy(m);
    }
}

static uint32_t order_log[2], order_n;

static void record_channel(void *user, uint32_t word)
{
    (void)word;
    if (order_n < 2)
        order_log[order_n] = *(uint32_t *)user;
    order_n++;
}

TEST(dma_channels_started_together_go_in_channel_order)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    uint32_t channels[] = {0, 4};
    const uint32_t priorities[] = {0x000f0008u, 0x0008000fu, 0x00080008u};
    for (unsigned i = 0; i < 3; i++) {
        order_n = 0;
        CHECK(rl_ps1_write(m, DPCR, 4, 0));
        for (unsigned j = 0; j < 2; j++) {
            rl_ps1_dma_port port = {record_channel, port_read, &channels[j], NULL, NULL};
            rl_ps1_set_dma_port(m, channels[j], &port);
            uint32_t base = 0x1F801080u + 16 * channels[j];
            CHECK(rl_ps1_write(m, base, 4, 0x1000));
            CHECK(rl_ps1_write(m, base + 4, 4, 0x10001u));
            CHECK(rl_ps1_write(m, base + 8, 4, 0x11000201u));
        }
        CHECK_EQ(order_n, 0u);
        CHECK(rl_ps1_write(m, DPCR, 4, priorities[i]));
        CHECK_EQ(order_n, 2u);
        CHECK_EQ(order_log[0], 0u);
        CHECK_EQ(order_log[1], 4u);
    }
    rl_ps1_destroy(m);
}
