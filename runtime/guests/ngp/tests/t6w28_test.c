/**
 * @file t6w28_test.c
 * @brief The T6W28: the two write ports, tone and noise behavior, the DAC
 * output and its select, catch-up timing, the sample buffer and save states.
 */
#include "runner.h"
#include "t6w28.h"

static ngp_t6w28 dev;

static ngp_t6w28_sample take(void)
{
    ngp_t6w28_sample s = {{15, 15, 15, 15, 15, 15, 15, 15}, -1.0, -1.0};
    ngp_t6w28_drain(&dev, &s, 1);
    return s;
}

static void psg_on(void)
{
    ngp_t6w28_reset(&dev);
    ngp_t6w28_select(&dev, 0, 0x55);
}

TEST(reset_is_in_dac_mode_with_silent_channels)
{
    ngp_t6w28_reset(&dev);
    CHECK(!dev.s.psg);
    CHECK_EQ(dev.s.noise.lfsr, 0x4000);
    CHECK_EQ(ngp_t6w28_next(&dev), 0);
    ngp_t6w28_catch_up(&dev, 0);
    CHECK_EQ(dev.count, 0);
    ngp_t6w28_catch_up(&dev, 1);
    CHECK_EQ(dev.count, 1);
    CHECK_EQ(ngp_t6w28_next(&dev), 32);
    ngp_t6w28_catch_up(&dev, 32);
    CHECK_EQ(dev.count, 1);
    ngp_t6w28_sample s = take();
    CHECK(s.left == 0.0 && s.right == 0.0);
}

TEST(the_left_port_sets_left_volumes_and_tone_pitch)
{
    psg_on();
    ngp_t6w28_write_left(&dev, 0, 0x85);
    CHECK_EQ(dev.s.tone[0].pitch, 5);
    ngp_t6w28_write_left(&dev, 0, 0x12);
    CHECK_EQ(dev.s.tone[0].pitch, (0x12u << 4) | 5);
    ngp_t6w28_write_left(&dev, 0, 0xB7);
    CHECK_EQ(dev.s.tone[1].volume_left, 7);
    CHECK_EQ(dev.s.tone[1].volume_right, 15);
    ngp_t6w28_write_left(&dev, 0, 0xFA);
    CHECK_EQ(dev.s.noise.volume_left, 10);
    ngp_t6w28_write_left(&dev, 0, 0xE5);
    CHECK_EQ(dev.s.noise.rate, 0);
}

TEST(the_right_port_sets_right_volumes_and_the_noise_registers)
{
    psg_on();
    ngp_t6w28_write_right(&dev, 0, 0xB7);
    CHECK_EQ(dev.s.tone[1].volume_right, 7);
    CHECK_EQ(dev.s.tone[1].volume_left, 15);
    ngp_t6w28_write_right(&dev, 0, 0xC5);
    ngp_t6w28_write_right(&dev, 0, 0x12);
    CHECK_EQ(dev.s.noise.pitch, (0x12u << 4) | 5);
    CHECK_EQ(dev.s.tone[2].pitch, 0);
    dev.s.noise.lfsr = 0x1234;
    ngp_t6w28_write_right(&dev, 0, 0xE6);
    CHECK_EQ(dev.s.noise.rate, 2);
    CHECK_EQ(dev.s.noise.enable, 1);
    CHECK_EQ(dev.s.noise.lfsr, 0x4000);
    ngp_t6w28_write_right(&dev, 0, 0xF3);
    CHECK_EQ(dev.s.noise.volume_right, 3);
}

TEST(a_tone_with_period_zero_flips_every_sample)
{
    psg_on();
    ngp_t6w28_write_left(&dev, 0, 0x90);
    ngp_t6w28_write_right(&dev, 0, 0x91);
    ngp_t6w28_catch_up(&dev, 32 * 8);
    unsigned on = 0;
    for (unsigned i = 0; i < 8; i++) {
        ngp_t6w28_sample s = take();
        unsigned high = s.att[0] == 0;
        CHECK_EQ(high, (i + 1) & 1);
        CHECK_EQ(s.att[4], high ? 1 : 15);
        CHECK(s.left == (high ? 0.25 : 0.0));
        CHECK(s.right == (high ? dev.level[1] / 4.0 : 0.0));
        on += high;
    }
    CHECK_EQ(on, 4);
}

TEST(a_write_is_heard_from_the_sample_taken_at_its_clock)
{
    ngp_t6w28_reset(&dev);
    ngp_t6w28_write_dac_left(&dev, 0, 0xFF);
    ngp_t6w28_write_dac_left(&dev, 64, 0x00);
    ngp_t6w28_catch_up(&dev, 128);
    CHECK_EQ(dev.count, 4);
    CHECK(take().left == 1.0);
    CHECK(take().left == 1.0);
    CHECK(take().left == 0.0);
    CHECK(take().left == 0.0);
}

TEST(the_dacs_are_the_output_until_the_psg_is_selected)
{
    ngp_t6w28_reset(&dev);
    ngp_t6w28_write_dac_left(&dev, 0, 255);
    ngp_t6w28_write_dac_right(&dev, 0, 51);
    ngp_t6w28_catch_up(&dev, 32);
    ngp_t6w28_sample s = take();
    CHECK(s.left == 1.0);
    CHECK(s.right == 0.2);
    CHECK_EQ(s.att[0], 15);
    ngp_t6w28_select(&dev, 32, 0x12);
    CHECK(!dev.s.psg);
    ngp_t6w28_select(&dev, 32, 0x55);
    CHECK(dev.s.psg);
    ngp_t6w28_catch_up(&dev, 64);
    s = take();
    CHECK(s.left == 0.0 && s.right == 0.0);
    ngp_t6w28_select(&dev, 64, 0xAA);
    ngp_t6w28_catch_up(&dev, 96);
    s = take();
    CHECK(s.left == 1.0);
}

TEST(the_chip_does_not_run_while_the_dacs_play)
{
    ngp_t6w28_reset(&dev);
    ngp_t6w28_write_left(&dev, 0, 0x90);
    ngp_t6w28_catch_up(&dev, 32 * 5);
    CHECK_EQ(dev.s.tone[0].output, 0);
    CHECK_EQ(dev.s.tone[0].counter, 0);
}

TEST(noise_uses_the_fifteen_bit_register_and_the_fixed_rates)
{
    psg_on();
    ngp_t6w28_write_right(&dev, 0, 0xE0);
    ngp_t6w28_write_right(&dev, 0, 0xF0);
    CHECK_EQ(dev.s.noise.rate, 0);
    ngp_t6w28_catch_up(&dev, 32);
    CHECK_EQ(dev.s.noise.counter, 0x10);
    CHECK_EQ(dev.s.noise.flip, 1);
    CHECK_EQ(dev.s.noise.output, 1);
    CHECK_EQ(dev.s.noise.lfsr, 0x2000);
    ngp_t6w28_write_right(&dev, 32, 0xE4);
    CHECK_EQ(dev.s.noise.lfsr, 0x4000);
    CHECK_EQ(dev.s.noise.enable, 1);
}

TEST(attenuation_steps_are_two_decibels)
{
    ngp_t6w28_reset(&dev);
    CHECK(dev.level[0] == 1.0);
    CHECK(dev.level[15] == 0.0);
    CHECK(dev.level[3] > 0.49 && dev.level[3] < 0.51);
    CHECK(dev.level[6] > 0.24 && dev.level[6] < 0.26);
}

TEST(a_full_buffer_drops_the_oldest_samples)
{
    ngp_t6w28_reset(&dev);
    ngp_t6w28_catch_up(&dev, 32ull * (NGP_T6W28_BUF + 10));
    CHECK_EQ(dev.count, NGP_T6W28_BUF);
    CHECK_EQ(dev.dropped, 10);
    CHECK_EQ(dev.s.samples, NGP_T6W28_BUF + 10);
}

TEST(save_and_restore_replay_the_same_samples)
{
    psg_on();
    ngp_t6w28_write_left(&dev, 0, 0x8A);
    ngp_t6w28_write_left(&dev, 0, 0x03);
    ngp_t6w28_write_left(&dev, 0, 0x90);
    ngp_t6w28_write_right(&dev, 0, 0xE5);
    ngp_t6w28_write_right(&dev, 0, 0xF2);
    ngp_t6w28_catch_up(&dev, 2000);
    ngp_t6w28_state saved;
    ngp_t6w28_save(&dev, &saved);
    ngp_t6w28_sample a[200];
    ngp_t6w28_sample b[200];
    ngp_t6w28_drain(&dev, a, 200);
    ngp_t6w28_catch_up(&dev, 2000 + 32 * 200);
    CHECK_EQ(ngp_t6w28_drain(&dev, a, 200), 200);
    ngp_t6w28_restore(&dev, &saved);
    CHECK_EQ(dev.count, 0);
    ngp_t6w28_catch_up(&dev, 2000 + 32 * 200);
    CHECK_EQ(ngp_t6w28_drain(&dev, b, 200), 200);
    for (unsigned i = 0; i < 200; i++) {
        for (unsigned c = 0; c < 8; c++)
            CHECK_EQ(a[i].att[c], b[i].att[c]);
        CHECK(a[i].left == b[i].left && a[i].right == b[i].right);
    }
}
