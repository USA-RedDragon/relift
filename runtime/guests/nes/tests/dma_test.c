/**
 * @file dma_test.c
 * @brief OAM DMA and DMC DMA on the bus: the 513 or 514 cycles of a sprite
 * copy by the parity of the cycle, the bytes it moves, the DMC's stolen
 * cycles against the sound unit's own count, the DMC fetch landing in the
 * unit, and the two DMAs together. Expected counts follow the NESdev wiki's
 * DMA page and ares's CPU::dma.
 */
#include "machine.h"
#include "runner.h"

static rl_nes_machine m;

static void power(void) { rl_nes_machine_init(&m, RL_NES_NTSC); }

static uint8_t rd(uint16_t a) { return rl_nes_machine_read(&m, a); }
static void wr(uint16_t a, uint8_t v) { rl_nes_machine_write(&m, a, v); }

static void fill_page(uint16_t page)
{
    for (unsigned i = 0; i < 256; i++)
        wr((uint16_t)(page + i), (uint8_t)(i ^ 0x5a));
}

static uint64_t oam_dma_cycles(unsigned parity)
{
    while ((m.cycle & 1) != parity)
        rd(0x0000);
    wr(0x4014, 0x02);
    uint64_t before = m.cycle;
    rd(0x0000);
    return m.cycle - before;
}

TEST(oam_dma_written_on_an_even_cycle_takes_513_plus_the_read)
{
    power();
    fill_page(0x0200);
    CHECK_EQ(oam_dma_cycles(0), 513u + 1u);
}

TEST(oam_dma_written_on_an_odd_cycle_takes_514_plus_the_read)
{
    power();
    fill_page(0x0200);
    CHECK_EQ(oam_dma_cycles(1), 514u + 1u);
}

TEST(oam_dma_copies_the_page_into_oam_from_the_oam_address)
{
    power();
    fill_page(0x0200);
    wr(0x2003, 0);
    oam_dma_cycles(1);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(m.ppu.oam[i], (uint8_t)((i ^ 0x5a) & ((i & 3) == 2 ? 0xe3 : 0xff)));
    CHECK_EQ(m.oam_dma_pending, 0);
}

TEST(oam_dma_starts_at_the_current_oam_address_and_wraps)
{
    power();
    fill_page(0x0300);
    wr(0x2003, 0x10);
    wr(0x4014, 0x03);
    rd(0x0000);
    CHECK_EQ(m.ppu.oam[0x10], 0x5a);
    CHECK_EQ(m.ppu.oam[0x0f], (uint8_t)(0xa5));
    CHECK_EQ(m.ppu.oam_address, 0x10);
}

TEST(oam_dma_waits_for_the_next_read_not_the_write)
{
    power();
    fill_page(0x0200);
    uint64_t c = m.cycle;
    wr(0x4014, 0x02);
    CHECK_EQ(m.cycle, c + 1);
    wr(0x0000, 1);
    CHECK_EQ(m.cycle, c + 2);
    CHECK_EQ(m.oam_dma_pending, 1);
    rd(0x0000);
    CHECK_EQ(m.oam_dma_pending, 0);
}

static void start_dmc(void)
{
    wr(0x4010, 0x0f);
    wr(0x4012, 0x00);
    wr(0x4013, 0x01);
    wr(0x4015, 0x10);
}

static void run_until_dmc_wants_a_byte(void)
{
    for (unsigned i = 0; i < 4000 && !m.apu.dmc_dma_pending; i++) {
        rd(0x0000);
        rl_nes_apu_run_to(&m.apu, m.cycle);
    }
    CHECK(m.apu.dmc_dma_pending);
}

static uint8_t ref_fetch(void *ctx, uint16_t address)
{
    (void)ctx;
    (void)address;
    return 0x00;
}

TEST(dmc_dma_steals_the_cycles_the_sound_unit_counts)
{
    for (unsigned parity = 0; parity < 2; parity++) {
        power();
        start_dmc();
        run_until_dmc_wants_a_byte();
        while ((m.cycle & 1) != parity)
            rd(0x0000);
        if (!m.apu.dmc_dma_pending)
            continue;
        rl_nes_apu ref = m.apu;
        uint32_t stolen = rl_nes_apu_dmc_dma(&ref, m.cycle, ref_fetch, NULL);
        CHECK(stolen == 3 || stolen == 4);
        uint64_t before = m.cycle;
        rd(0x0000);
        CHECK_EQ(m.cycle - before, (uint64_t)stolen + 1u);
        CHECK(!m.apu.dmc_dma_pending);
    }
}

TEST(dmc_dma_fills_the_sample_buffer_from_the_cpu_bus)
{
    power();
    start_dmc();
    run_until_dmc_wants_a_byte();
    uint16_t address = rl_nes_apu_dmc_dma_address(&m.apu);
    CHECK_EQ(address, 0xc000);
    rd(0x0000);
    CHECK_EQ(m.apu.dmc.dma_buffer_valid, 1);
}

TEST(dmc_dma_during_a_controller_read_costs_the_halt_read_only)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_A | RL_NES_PAD_START);
    wr(0x4016, 1);
    wr(0x4016, 0);
    start_dmc();
    run_until_dmc_wants_a_byte();
    CHECK_EQ(rd(0x4016) & 1, 0u);
    CHECK_EQ(rd(0x4016) & 1, 0u);
    CHECK_EQ(rd(0x4016) & 1, 1u);
}

TEST(a_dmc_fetch_inside_an_oam_dma_adds_cycles_and_both_finish)
{
    power();
    fill_page(0x0200);
    uint64_t plain = oam_dma_cycles(1);
    power();
    fill_page(0x0200);
    start_dmc();
    run_until_dmc_wants_a_byte();
    while (!(m.cycle & 1))
        rd(0x0000);
    wr(0x4014, 0x02);
    uint64_t before = m.cycle;
    rd(0x0000);
    uint64_t with = m.cycle - before;
    CHECK(with >= plain);
    CHECK(with <= plain + 4);
    CHECK_EQ(m.oam_dma_pending, 0);
    CHECK(!m.apu.dmc_dma_pending);
}
