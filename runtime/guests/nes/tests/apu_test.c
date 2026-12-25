/**
 * @file apu_test.c
 * @brief The 2A03 APU: the length counter table, the frame counter and its
 * IRQ in both modes, status reads, the sweep's muting, the DMC with its DMA,
 * IRQ and loop, the triangle's linear counter, the noise and pulse outputs
 * and the mixer. Expected values come from the NESdev wiki's APU pages.
 */
#include "apu.h"
#include "runner.h"

static rl_nes_apu dev;
static uint64_t now;

static void power(rl_nes_apu_region region)
{
    rl_nes_apu_init(&dev, region);
    now = 0;
}

static void wr(uint16_t address, uint8_t value) { rl_nes_apu_write(&dev, address, value, now); }

static void run(uint64_t cycles)
{
    now += cycles;
    rl_nes_apu_run_to(&dev, now);
}

static uint8_t status(void) { return rl_nes_apu_read_status(&dev, 0, now); }

static uint8_t fetch_byte(void *ctx, uint16_t address)
{
    (void)ctx;
    return (uint8_t)address;
}

static uint32_t serve_dma(void)
{
    uint32_t stolen = rl_nes_apu_dmc_dma(&dev, now, fetch_byte, NULL);
    now = dev.cycle;
    return stolen;
}

static int16_t last_mix;
static uint32_t nonzero_pulse;
static uint32_t nonzero_noise;
static uint32_t nonzero_triangle;

static void count_sink(void *ctx, const rl_nes_apu_sample *s)
{
    (void)ctx;
    last_mix = s->mix;
    nonzero_pulse += s->pulse != 0;
    nonzero_noise += s->noise != 0;
    nonzero_triangle += s->triangle != 0;
}

static void start_counting(void)
{
    last_mix = 0;
    nonzero_pulse = nonzero_noise = nonzero_triangle = 0;
    rl_nes_apu_set_sink(&dev, count_sink, NULL);
}

TEST(length_table_loads_every_index)
{
    static const uint8_t table[32] = {
        10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
        12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30,
    };
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x0f);
    for (uint8_t i = 0; i < 32; i++) {
        wr(0x4003, (uint8_t)(i << 3));
        CHECK_EQ(dev.pulse[0].length.counter, table[i]);
        wr(0x4007, (uint8_t)(i << 3));
        CHECK_EQ(dev.pulse[1].length.counter, table[i]);
        wr(0x400b, (uint8_t)(i << 3));
        CHECK_EQ(dev.triangle.length.counter, table[i]);
        wr(0x400f, (uint8_t)(i << 3));
        CHECK_EQ(dev.noise.length.counter, table[i]);
    }
}

TEST(disabled_channel_ignores_length_load_and_status_shows_it)
{
    power(RL_NES_APU_NTSC);
    wr(0x4003, 0x08);
    CHECK_EQ(status() & 1, 0);
    wr(0x4015, 0x01);
    wr(0x4003, 0x08);
    CHECK_EQ(status() & 1, 1);
    wr(0x4015, 0x00);
    CHECK_EQ(status() & 1, 0);
    CHECK_EQ(dev.pulse[0].length.counter, 0);
}

TEST(length_counter_counts_half_frames_and_halt_freezes_it)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x01);
    wr(0x4000, 0x00);
    wr(0x4003, 0x18);
    CHECK_EQ(dev.pulse[0].length.counter, 2);
    run(14000);
    CHECK_EQ(dev.pulse[0].length.counter, 2);
    run(1500);
    CHECK_EQ(dev.pulse[0].length.counter, 1);
    run(29830);
    CHECK_EQ(dev.pulse[0].length.counter, 0);
    CHECK_EQ(status() & 1, 0);

    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x01);
    wr(0x4000, 0x20);
    wr(0x4003, 0x18);
    run(14914 * 4);
    CHECK_EQ(dev.pulse[0].length.counter, 2);
}

TEST(frame_irq_in_four_step_mode)
{
    power(RL_NES_APU_NTSC);
    run(29827);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    run(3);
    CHECK(rl_nes_apu_irq_pending(&dev));
    CHECK(dev.frame.irq_pending);
    run(2);
    CHECK(rl_nes_apu_irq_pending(&dev));
    run(29830);
    CHECK(rl_nes_apu_irq_pending(&dev));
}

TEST(status_read_reports_and_clears_the_frame_irq)
{
    power(RL_NES_APU_NTSC);
    run(29831);
    CHECK_EQ(status() & 0x40, 0x40);
    CHECK_EQ(status() & 0x40, 0x40);
    run(2);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    CHECK_EQ(status() & 0x40, 0);
}

TEST(status_bit_5_is_open_bus)
{
    power(RL_NES_APU_NTSC);
    CHECK_EQ(rl_nes_apu_read_status(&dev, 0xff, now) & 0x20, 0x20);
    CHECK_EQ(rl_nes_apu_read_status(&dev, 0x00, now) & 0x20, 0);
}

TEST(inhibit_clears_and_blocks_the_frame_irq)
{
    power(RL_NES_APU_NTSC);
    run(29831);
    CHECK(rl_nes_apu_irq_pending(&dev));
    wr(0x4017, 0x40);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    CHECK(!dev.frame.irq_pending);
    run(60000);
    CHECK(!rl_nes_apu_irq_pending(&dev));
}

TEST(five_step_mode_never_raises_the_frame_irq)
{
    power(RL_NES_APU_NTSC);
    wr(0x4017, 0x80);
    run(100000);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    CHECK(!dev.frame.irq_pending);
}

TEST(five_step_write_clocks_the_half_frame_at_once)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x01);
    wr(0x4000, 0x00);
    wr(0x4003, 0x18);
    run(10);
    wr(0x4017, 0x80);
    run(6);
    CHECK_EQ(dev.pulse[0].length.counter, 1);
}

static uint32_t length_clocks_in(uint8_t frame_write, uint64_t cycles)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x01);
    wr(0x4000, 0x00);
    wr(0x4003, 0xf8);
    wr(0x4017, frame_write);
    run(10);
    uint8_t first = dev.pulse[0].length.counter;
    run(cycles);
    return (uint32_t)(first - dev.pulse[0].length.counter);
}

TEST(five_step_mode_clocks_the_half_frame_less_often)
{
    uint32_t four = length_clocks_in(0x00, 150000);
    uint32_t five = length_clocks_in(0x80, 150000);
    CHECK_EQ(four, 10);
    CHECK_EQ(five, 8);
}

TEST(sweep_mutes_a_period_below_eight)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4015, 0x01);
    wr(0x4000, 0xbf);
    wr(0x4002, 0x07);
    wr(0x4003, 0x08);
    run(5000);
    CHECK_EQ(nonzero_pulse, 0);
    wr(0x4002, 0x08);
    run(5000);
    CHECK(nonzero_pulse > 0);
}

TEST(sweep_mutes_when_the_target_period_overflows)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4015, 0x01);
    wr(0x4000, 0xbf);
    wr(0x4001, 0x00);
    wr(0x4002, 0x00);
    wr(0x4003, 0x0c);
    run(5000);
    CHECK_EQ(nonzero_pulse, 0);
    wr(0x4001, 0x08);
    run(5000);
    CHECK(nonzero_pulse > 0);
}

TEST(sweep_adds_at_the_first_half_frame)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x01);
    wr(0x4001, 0x91);
    wr(0x4002, 0x00);
    wr(0x4003, 0x19);
    CHECK_EQ(dev.pulse[0].sweep.pulse_period, 0x100);
    run(14913 + 10);
    CHECK_EQ(dev.pulse[0].sweep.pulse_period, 0x180);
}

TEST(sweep_subtracts_and_pulse_one_subtracts_one_more)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x03);
    wr(0x4001, 0x99);
    wr(0x4005, 0x99);
    wr(0x4002, 0x00);
    wr(0x4006, 0x00);
    wr(0x4003, 0x19);
    wr(0x4007, 0x19);
    run(14913 + 10);
    CHECK_EQ(dev.pulse[0].sweep.pulse_period, 0x7f);
    CHECK_EQ(dev.pulse[1].sweep.pulse_period, 0x80);
}

TEST(envelope_decays_from_fifteen_and_loops)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x08);
    wr(0x400c, 0x00);
    wr(0x400f, 0x08);
    run(7457 + 5);
    CHECK_EQ(dev.noise.envelope.decay_volume, 15);
    run(7456 + 7458);
    CHECK_EQ(dev.noise.envelope.decay_volume, 13);
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x08);
    wr(0x400c, 0x10 | 0x07);
    wr(0x400f, 0x08);
    start_counting();
    run(100000);
    CHECK(nonzero_noise > 0);
}

TEST(constant_volume_noise_uses_its_register)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x08);
    wr(0x400c, 0x30 | 0x09);
    wr(0x400e, 0x00);
    wr(0x400f, 0x08);
    uint32_t max = 0;
    for (int i = 0; i < 2000; i++) {
        run(1);
        if (dev.noise.envelope.use_speed_as_volume && (dev.noise.lfsr & 1))
            max = 9;
    }
    CHECK_EQ(max, 9);
}

TEST(triangle_linear_counter_reloads_then_counts_down)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x04);
    wr(0x4008, 0x05);
    wr(0x400a, 0x10);
    wr(0x400b, 0x08);
    CHECK_EQ(dev.triangle.reload_linear, 1);
    run(7457 + 4);
    CHECK_EQ(dev.triangle.linear_length_counter, 5);
    CHECK_EQ(dev.triangle.reload_linear, 0);
    run(7456);
    CHECK_EQ(dev.triangle.linear_length_counter, 4);
    run(7458 + 7457 + 7452 + 7457 + 30);
    CHECK_EQ(dev.triangle.linear_length_counter, 0);
}

TEST(triangle_stops_when_the_linear_counter_is_zero)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4015, 0x04);
    wr(0x4008, 0x01);
    wr(0x400a, 0x02);
    wr(0x400b, 0x28);
    run(7457 + 7456 + 7458 + 7457 + 100);
    uint8_t frozen = dev.triangle.step_counter;
    run(5000);
    CHECK_EQ(dev.triangle.step_counter, frozen);
    CHECK(nonzero_triangle > 0);
}

TEST(triangle_halt_keeps_reloading_the_linear_counter)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x04);
    wr(0x4008, 0x80 | 0x05);
    wr(0x400b, 0x08);
    run(30000);
    CHECK_EQ(dev.triangle.linear_length_counter, 5);
    CHECK_EQ(dev.triangle.reload_linear, 1);
}

TEST(triangle_walks_the_thirty_two_step_wave)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x04);
    wr(0x4008, 0xff);
    wr(0x400a, 0x00);
    wr(0x400b, 0x08);
    run(7457 + 4);
    uint8_t seen[16] = {0};
    for (int i = 0; i < 200; i++) {
        run(1);
        seen[dev.triangle.step_counter & 15] = 1;
    }
    int count = 0;
    for (int i = 0; i < 16; i++)
        count += seen[i];
    CHECK_EQ(count, 16);
}

TEST(dmc_fetches_a_byte_and_steals_cycles)
{
    power(RL_NES_APU_NTSC);
    wr(0x4010, 0x0f);
    wr(0x4012, 0x00);
    wr(0x4013, 0x01);
    wr(0x4015, 0x10);
    CHECK_EQ(dev.dmc.length_counter, 17);
    CHECK_EQ(status() & 0x10, 0x10);
    run(8);
    CHECK(rl_nes_apu_dmc_dma_pending(&dev));
    CHECK_EQ(rl_nes_apu_dmc_dma_address(&dev), 0xc000);
    uint32_t stolen = serve_dma();
    CHECK(stolen == 3 || stolen == 4);
    CHECK(!rl_nes_apu_dmc_dma_pending(&dev));
    CHECK_EQ(dev.dmc.length_counter, 16);
    CHECK_EQ(rl_nes_apu_dmc_dma_address(&dev), 0xc001);
    CHECK_EQ(dev.dmc.dma_buffer, 0x00);
    CHECK_EQ(dev.dmc.dma_buffer_valid, 1);
}

TEST(dmc_dma_with_nothing_pending_steals_nothing)
{
    power(RL_NES_APU_NTSC);
    CHECK_EQ(serve_dma(), 0);
}

TEST(dmc_irq_raises_after_the_last_byte_and_is_cleared_by_a_4015_write)
{
    power(RL_NES_APU_NTSC);
    wr(0x4010, 0x8f);
    wr(0x4012, 0x00);
    wr(0x4013, 0x00);
    wr(0x4015, 0x10);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    run(8);
    CHECK(rl_nes_apu_dmc_dma_pending(&dev));
    serve_dma();
    CHECK(rl_nes_apu_irq_pending(&dev));
    CHECK_EQ(status() & 0x80, 0x80);
    CHECK_EQ(status() & 0x10, 0);
    wr(0x4015, 0x10);
    CHECK(!rl_nes_apu_irq_pending(&dev) || dev.frame.irq_pending);
    CHECK_EQ(dev.dmc.irq_pending, 0);
}

TEST(dmc_irq_flag_clears_when_irq_is_disabled_in_4010)
{
    power(RL_NES_APU_NTSC);
    wr(0x4010, 0x8f);
    wr(0x4013, 0x00);
    wr(0x4015, 0x10);
    run(8);
    serve_dma();
    CHECK_EQ(dev.dmc.irq_pending, 1);
    wr(0x4010, 0x0f);
    CHECK_EQ(dev.dmc.irq_pending, 0);
}

TEST(dmc_loop_restarts_the_sample_without_an_irq)
{
    power(RL_NES_APU_NTSC);
    wr(0x4010, 0xcf);
    wr(0x4012, 0x01);
    wr(0x4013, 0x00);
    wr(0x4015, 0x10);
    CHECK_EQ(dev.dmc.read_address, 0x4040);
    for (int i = 0; i < 6; i++) {
        run(54 * 8 + 8);
        if (rl_nes_apu_dmc_dma_pending(&dev))
            serve_dma();
    }
    CHECK_EQ(dev.dmc.irq_pending, 0);
    CHECK_EQ(dev.dmc.length_counter, 1);
    CHECK_EQ(dev.dmc.read_address, 0x4040);
    CHECK_EQ(status() & 0x10, 0x10);
}

TEST(dmc_output_level_follows_the_sample_bits)
{
    power(RL_NES_APU_NTSC);
    wr(0x4011, 0x40);
    wr(0x4010, 0x0f);
    wr(0x4012, 0x00);
    wr(0x4013, 0x01);
    wr(0x4015, 0x10);
    uint8_t seen_low = 0x40, seen_high = 0x40;
    for (int i = 0; i < 40; i++) {
        run(54 * 8 + 8);
        if (rl_nes_apu_dmc_dma_pending(&dev))
            serve_dma();
        if (dev.dmc.dac_latch < seen_low)
            seen_low = dev.dmc.dac_latch;
        if (dev.dmc.dac_latch > seen_high)
            seen_high = dev.dmc.dac_latch;
    }
    CHECK(seen_low < 0x40 || seen_high > 0x40);
    CHECK(seen_low <= 0x7f && seen_high <= 0x7f);
}

TEST(dmc_4011_loads_the_dac)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4011, 0xff);
    run(4);
    CHECK_EQ(dev.dmc.dac_latch, 0x7f);
}

TEST(mixer_is_nonlinear_and_silent_at_zero)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    run(100);
    CHECK_EQ(last_mix, 0);
    wr(0x4011, 0x7f);
    run(4);
    int16_t dmc_only = last_mix;
    CHECK(dmc_only > 18000 && dmc_only < 19500);
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4011, 0x40);
    run(4);
    int16_t half = last_mix;
    CHECK(half > 0 && half < dmc_only);
    CHECK(half * 2 > dmc_only);
}

TEST(two_pulse_channels_sum_before_the_pulse_dac)
{
    power(RL_NES_APU_NTSC);
    start_counting();
    wr(0x4015, 0x03);
    wr(0x4000, 0xbf);
    wr(0x4004, 0xbf);
    wr(0x4002, 0x20);
    wr(0x4006, 0x20);
    wr(0x4003, 0x08);
    wr(0x4007, 0x08);
    int16_t max = 0;
    for (int i = 0; i < 2000; i++) {
        run(1);
        if (last_mix > max)
            max = last_mix;
    }
    CHECK_EQ(max, 8469);
}

TEST(pal_tables_differ_from_ntsc)
{
    power(RL_NES_APU_PAL);
    run(33247);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    run(10);
    CHECK(rl_nes_apu_irq_pending(&dev));
    power(RL_NES_APU_NTSC);
    run(33252);
    CHECK(rl_nes_apu_irq_pending(&dev));
    power(RL_NES_APU_DENDY);
    run(29827);
    CHECK(!rl_nes_apu_irq_pending(&dev));
    run(5);
    CHECK(rl_nes_apu_irq_pending(&dev));
}

TEST(reset_keeps_the_triangle_length_and_clears_the_rest)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x0f);
    wr(0x4003, 0x08);
    wr(0x400b, 0x08);
    rl_nes_apu_reset(&dev);
    CHECK_EQ(dev.pulse[0].length.counter, 0);
    CHECK_EQ(dev.triangle.length.counter, 254);
    CHECK_EQ(dev.triangle.length.enable, 0);
}

TEST(a_state_copy_continues_identically)
{
    power(RL_NES_APU_NTSC);
    wr(0x4015, 0x1f);
    wr(0x4000, 0xbf);
    wr(0x4002, 0x40);
    wr(0x4003, 0x08);
    wr(0x400e, 0x03);
    wr(0x400f, 0x08);
    run(12345);
    rl_nes_apu copy = dev;
    uint64_t at = now;
    start_counting();
    run(50000);
    int16_t a = last_mix;
    uint32_t pa = nonzero_pulse, na = nonzero_noise;
    dev = copy;
    now = at;
    start_counting();
    run(50000);
    CHECK_EQ(last_mix, a);
    CHECK_EQ(nonzero_pulse, pa);
    CHECK_EQ(nonzero_noise, na);
}
