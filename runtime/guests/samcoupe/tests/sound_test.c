/**
 * @file sound_test.c
 * @brief The SAA1099 through ports 511 and 255: tone period and octave,
 * amplitude, noise, envelopes, and the samples the machine hands to its
 * sound sink. Expected values come from MAME's constants: amplitude
 * n * 32767 / 16, a half period of (511 - f) << (8 - octave) clocks, 256
 * clocks per sample, the x^18 + x^11 noise polynomial and the mixing
 * divide by 6.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "sam.h"

#define AMP(n) ((n) * 32767 / 16)

static void reg(rl_sam *m, uint8_t r, uint8_t v)
{
    rl_sam_out(m, 0x01FF, r, 0);
    rl_sam_out(m, 0x00FF, v, 0);
}

static int16_t buf[2 * 32000];

TEST(saa_tone_period_and_amplitude)
{
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    rl_saa1099_control_w(&s, 0x00);
    rl_saa1099_data_w(&s, 0x0F);
    rl_saa1099_control_w(&s, 0x14);
    rl_saa1099_data_w(&s, 0x01);
    rl_saa1099_control_w(&s, 0x1C);
    rl_saa1099_data_w(&s, 0x01);
    CHECK_EQ(rl_saa1099_tone_period(&s, 0), 511u << 8);
    rl_saa1099_generate(&s, buf, 1100);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[2 * 1], AMP(15) / 6);
    CHECK_EQ(buf[2 * 1 + 1], 0);
    CHECK_EQ(buf[2 * 510], AMP(15) / 6);
    CHECK_EQ(buf[2 * 511], 0);
    CHECK_EQ(buf[2 * 1021], 0);
    CHECK_EQ(buf[2 * 1022], AMP(15) / 6);
}

TEST(saa_octave_three_note_a)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    reg(&m, 0x01, 0x93);
    reg(&m, 0x09, 227);
    reg(&m, 0x10, 0x30);
    reg(&m, 0x14, 0x02);
    reg(&m, 0x1C, 0x01);
    CHECK_EQ(rl_saa1099_tone_period(&m.saa, 1), (511u - 227u) << 5);
    CHECK_EQ(m.saa.channels[1].amplitude[0], AMP(3));
    CHECK_EQ(m.saa.channels[1].amplitude[1], AMP(9));
    rl_saa1099_generate(&m.saa, buf, 31250);
    unsigned rises = 0;
    for (unsigned i = 2; i < 31250; i++)
        if (buf[2 * i] != 0 && buf[2 * (i - 1)] == 0)
            rises++;
    CHECK(rises == 440 || rises == 439);
    CHECK_EQ(buf[2 * 3], AMP(3) / 6);
    CHECK_EQ(buf[2 * 3 + 1], AMP(9) / 6);
    rl_sam_free(&m);
}

TEST(saa_noise_polynomial)
{
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    rl_saa1099_control_w(&s, 0x02);
    rl_saa1099_data_w(&s, 0xF0);
    rl_saa1099_control_w(&s, 0x15);
    rl_saa1099_data_w(&s, 0x04);
    rl_saa1099_control_w(&s, 0x16);
    rl_saa1099_data_w(&s, 0x00);
    rl_saa1099_control_w(&s, 0x1C);
    rl_saa1099_data_w(&s, 0x01);
    rl_saa1099_generate(&s, buf, 200);
    uint32_t lfsr = 0xFFFFFFFFu;
    unsigned highs = 0, lows = 0;
    for (unsigned j = 0; j < 200; j++) {
        int want = (lfsr & 1u) ? AMP(15) / 6 : 0;
        CHECK_EQ(buf[2 * j + 1], want);
        CHECK_EQ(buf[2 * j], 0);
        if (lfsr & 1u)
            highs++;
        else
            lows++;
        if (((lfsr & 0x20000u) == 0) != ((lfsr & 0x400u) == 0))
            lfsr = (lfsr << 1) | 1u;
        else
            lfsr <<= 1;
    }
    CHECK(highs > 0 && lows > 0);

    rl_saa1099_control_w(&s, 0x16);
    rl_saa1099_data_w(&s, 0x02);
    rl_saa1099_generate(&s, buf, 1);
    CHECK_EQ(s.noise[0].freq, 1024);
}

TEST(saa_envelope_repetitive_decay_and_reverse)
{
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    rl_saa1099_control_w(&s, 0x00);
    rl_saa1099_data_w(&s, 0xFF);
    rl_saa1099_control_w(&s, 0x09);
    rl_saa1099_data_w(&s, 255);
    rl_saa1099_control_w(&s, 0x10);
    rl_saa1099_data_w(&s, 0x70);
    rl_saa1099_control_w(&s, 0x14);
    rl_saa1099_data_w(&s, 0x01);
    rl_saa1099_control_w(&s, 0x18);
    rl_saa1099_data_w(&s, 0x80 | (3 << 1) | 0x01);
    rl_saa1099_control_w(&s, 0x1C);
    rl_saa1099_data_w(&s, 0x01);
    CHECK_EQ(rl_saa1099_tone_period(&s, 1), 512u);
    rl_saa1099_generate(&s, buf, 100);
    for (unsigned j = 1; j < 100; j++) {
        unsigned v = 15u - (((j + 1u) / 2u) & 15u);
        CHECK_EQ(buf[2 * j], (int16_t)(AMP(15) * (int)v / 16 / 6));
        CHECK_EQ(buf[2 * j + 1], (int16_t)(AMP(15) * (int)(15u - v) / 16 / 6));
    }

    rl_saa1099_control_w(&s, 0x18);
    rl_saa1099_data_w(&s, 0x80 | 0x20 | 0x10 | (4 << 1));
    for (unsigned i = 0; i < 5; i++)
        rl_saa1099_control_w(&s, 0x18);
    CHECK_EQ(s.env_step[0], 5);
    CHECK_EQ(s.channels[0].envelope[0], 4);
    CHECK_EQ(s.channels[2].envelope[1], 4);
    rl_saa1099_control_w(&s, 0x18);
    CHECK_EQ(s.channels[0].envelope[0], 6);
    rl_saa1099_control_w(&s, 0x18);
    rl_saa1099_data_w(&s, 0x00);
    rl_saa1099_control_w(&s, 0x19);
    CHECK_EQ(s.channels[1].envelope[0], 6);
    rl_saa1099_control_w(&s, 0x1C);
    rl_saa1099_data_w(&s, 0x00);
    rl_saa1099_generate(&s, buf, 4);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[7], 0);
}

static uint64_t sink_first;
static size_t sink_frames;
static int16_t sink_peak;

static void sink(void *user, uint64_t cycle, const int16_t *lr, size_t frames)
{
    (void)user;
    if (!sink_frames)
        sink_first = cycle;
    for (size_t i = 0; i < frames * 2; i++)
        if (lr[i] > sink_peak)
            sink_peak = lr[i];
    sink_frames += frames;
}

TEST(sound_sink_gets_31250_hz_samples)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    rl_sam_set_sound(&m, sink, NULL);
    sink_frames = 0;
    sink_peak = 0;
    reg(&m, 0x00, 0x0A);
    reg(&m, 0x14, 0x01);
    reg(&m, 0x1C, 0x01);
    rl_sam_catch_up(&m, RL_SAM_CPU_HZ);
    CHECK_EQ(sink_frames, 31250u);
    CHECK_EQ(sink_first, 0u);
    CHECK_EQ(sink_peak, AMP(10) / 6);
    rl_sam_out(&m, 0x01FF, 0x1C, RL_SAM_CPU_HZ + 1000);
    CHECK_EQ(sink_frames, 31250u + 5u);
    rl_sam_free(&m);
}
