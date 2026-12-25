/**
 * @file sound_test.c
 * @brief The SAA1099 through ports 511 and 255: tone period and octave,
 * amplitude, noise, envelopes, and the samples the machine hands to its
 * sound sink. Expected values follow SAASound's amplifier: amplitude n
 * without an envelope is n * 32 per channel, with an envelope the chip's
 * pulse-density table times 4 times (2 - tone), the tone starts high, a
 * half period is (511 - f) << (8 - octave) clocks, 256 clocks a sample, and
 * the noise is the 18-bit Galois shifter x^18 + x^11 + x. A new frequency
 * takes effect at the end of the running half-cycle: the 440 Hz note loses
 * its first 511 samples to the power-on half-cycle, 433 rises in a second.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "sam.h"

#define LVL(n) ((n) * 32 * RL_SAA1099_OUT_SCALE)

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
    CHECK_EQ(buf[0], LVL(15));
    CHECK_EQ(buf[1], 0);
    CHECK_EQ(buf[2 * 510], LVL(15));
    CHECK_EQ(buf[2 * 512], 0);
    CHECK_EQ(buf[2 * 1021], 0);
    CHECK_EQ(buf[2 * 1023], LVL(15));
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
    CHECK_EQ(m.saa.amp[1].left, 3);
    CHECK_EQ(m.saa.amp[1].right, 9);
    rl_saa1099_generate(&m.saa, buf, 31250);
    CHECK_EQ(rl_saa1099_tone_period(&m.saa, 1), (511u - 227u) << 5);
    unsigned rises = 0;
    for (unsigned i = 1; i < 31250; i++)
        if (buf[2 * i] != 0 && buf[2 * (i - 1)] == 0)
            rises++;
    CHECK_EQ(rises, 433u);
    CHECK_EQ(buf[0], LVL(3));
    CHECK_EQ(buf[1], LVL(9));
    rl_sam_free(&m);
}

TEST(saa_noise_galois_shifter)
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
        lfsr = (lfsr & 1u) ? (lfsr >> 1) ^ 0x20400u : lfsr >> 1;
        int want = (lfsr & 1u) ? LVL(15) : 0;
        CHECK_EQ(buf[2 * j + 1], want);
        CHECK_EQ(buf[2 * j], 0);
        if (lfsr & 1u)
            highs++;
        else
            lows++;
    }
    CHECK(highs > 0 && lows > 0);
    rl_saa1099_control_w(&s, 0x16);
    rl_saa1099_data_w(&s, 0x02);
    CHECK_EQ(s.noise[0].add, 128000000u >> 2);
}

TEST(saa_envelope_only_on_channel_two)
{
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    rl_saa1099_control_w(&s, 0x00);
    rl_saa1099_data_w(&s, 0xFF);
    rl_saa1099_control_w(&s, 0x02);
    rl_saa1099_data_w(&s, 0xFF);
    rl_saa1099_control_w(&s, 0x14);
    rl_saa1099_data_w(&s, 0x01);
    rl_saa1099_control_w(&s, 0x18);
    rl_saa1099_data_w(&s, 0x80 | 0x20 | (6 << 1) | 0x01);
    rl_saa1099_control_w(&s, 0x1C);
    rl_saa1099_data_w(&s, 0x01);
    rl_saa1099_generate(&s, buf, 1);
    CHECK_EQ(buf[0], LVL(15) + 0);
    CHECK_EQ(buf[1], LVL(15) + 4 * 2 * 53 * RL_SAA1099_OUT_SCALE);
    for (unsigned i = 0; i < 5; i++)
        rl_saa1099_control_w(&s, 0x18);
    CHECK_EQ(s.env[0].left, 5);
    CHECK_EQ(s.env[0].right, 10);
    rl_saa1099_generate(&s, buf, 1);
    CHECK_EQ(buf[0], LVL(15) + 4 * 2 * 18 * RL_SAA1099_OUT_SCALE);
    CHECK_EQ(buf[1], LVL(15) + 4 * 2 * 35 * RL_SAA1099_OUT_SCALE);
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
    CHECK_EQ(sink_peak, LVL(10));
    rl_sam_out(&m, 0x01FF, 0x1C, RL_SAM_CPU_HZ + 1000);
    CHECK_EQ(sink_frames, 31250u + 5u);
    rl_sam_free(&m);
}
