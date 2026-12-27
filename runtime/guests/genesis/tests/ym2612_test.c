/**
 * @file ym2612_test.c
 * @brief The YM2612: one sample per 1008 master clocks, silence at power
 * on, the busy flag after a data write, timers A and B and their reset
 * bits, a keyed-on sine voice, panning, the DAC on channel 6, the restart,
 * and the resampled mix with the PSG. Sample values are bit-exact with
 * ares (check/oracle/ares/ym2612-compare.py runs the random comparison).
 */
#include "runner.h"
#include "audio.h"

#include <stdlib.h>

static md_ym2612 y;
static sms_psg p;

static void w(unsigned bank, uint8_t reg, uint8_t val, uint64_t at)
{
    md_ym_write(&y, at, bank * 2u, reg);
    md_ym_write(&y, at, bank * 2u + 1u, val);
}

static size_t take(int16_t *out, size_t max)
{
    size_t n = 0, k;
    while (n < max && (k = md_ym_drain(&y, out + 2 * n, max - n)) != 0)
        n += k;
    return n;
}

TEST(md_ym_power_on_is_the_idle_level_at_the_chip_rate)
{
    md_ym_reset(&y);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 10u - 1u);
    CHECK_EQ(y.s.samples, 9u);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 10u);
    int16_t s[20];
    CHECK_EQ(take(s, 10), 10u);
    for (unsigned i = 0; i < 20; i++)
        CHECK_EQ(s[i], 768);
}

TEST(md_ym_busy_flag_follows_a_data_write)
{
    md_ym_reset(&y);
    CHECK_EQ(md_ym_read(&y, 1000, 0) & 0x80, 0);
    md_ym_write(&y, 1000, 0, 0x30);
    CHECK_EQ(md_ym_read(&y, 1001, 0) & 0x80, 0);
    md_ym_write(&y, 1002, 1, 0x01);
    CHECK_EQ(md_ym_read(&y, 1003, 0) & 0x80, 0x80);
    CHECK_EQ(md_ym_read(&y, 1002 + MD_YM_BUSY_MCLK - 1, 3) & 0x80, 0x80);
    CHECK_EQ(md_ym_read(&y, 1002 + MD_YM_BUSY_MCLK, 0) & 0x80, 0);
}

TEST(md_ym_timer_a_overflows_after_1024_minus_period_samples)
{
    md_ym_reset(&y);
    w(0, 0x24, 0xFF, 0);
    w(0, 0x25, 0x00, 0);
    w(0, 0x27, 0x05, 0);
    uint64_t due = md_ym_next_timer(&y);
    CHECK(due != UINT64_MAX);
    CHECK_EQ(md_ym_read(&y, due - MD_YM_SAMPLE_MCLK, 0) & 1, 0);
    CHECK_EQ(md_ym_read(&y, due, 0) & 1, 1);
    CHECK_EQ(md_ym_next_timer(&y), UINT64_MAX);
    w(0, 0x27, 0x15, due);
    CHECK_EQ(md_ym_read(&y, due, 0) & 1, 0);
    uint64_t again = md_ym_next_timer(&y);
    CHECK_EQ(again - due, (uint64_t)(1024 - 0x3FC) * MD_YM_SAMPLE_MCLK);
}

TEST(md_ym_csm_keys_channel_three_on_initial_timer_a_load)
{
    const uint64_t sample = MD_YM_SAMPLE_MCLK;
    for (unsigned mode = 0; mode < 4; mode++) {
        md_ym_reset(&y);
        w(0, 0x24, 0xFF, 0);
        w(0, 0x25, 0x01, 0);
        w(0, 0x27, (uint8_t)(mode << 6) | 5u, 0);
        CHECK(!y.s.ch[2].op[0].key_on);
        CHECK_EQ(md_ym_read(&y, sample, 0) & 1u, 0u);
        for (unsigned op = 0; op < 4; op++)
            CHECK_EQ(y.s.ch[2].op[op].key_on, mode == 2);
        md_ym_catch_up(&y, 2 * sample);
        for (unsigned op = 0; op < 4; op++)
            CHECK(!y.s.ch[2].op[op].key_on);
        w(0, 0x27, (uint8_t)(mode << 6) | 5u, 2 * sample);
        CHECK_EQ(md_ym_read(&y, 3 * sample, 0) & 1u, 0u);
        CHECK(!y.s.ch[2].op[0].key_on);
        CHECK_EQ(md_ym_read(&y, 4 * sample, 0) & 1u, 1u);
        CHECK_EQ(y.s.ch[2].op[0].key_on, mode == 2);
        w(0, 0x27, (uint8_t)(mode << 6) | 0x14u, 4 * sample);
        CHECK_EQ(md_ym_read(&y, 5 * sample, 0) & 1u, 0u);
        CHECK(!y.s.ch[2].op[0].key_on);
        w(0, 0x27, (uint8_t)(mode << 6) | 5u, 5 * sample);
        CHECK_EQ(md_ym_read(&y, 6 * sample, 0) & 1u, 0u);
        CHECK_EQ(y.s.ch[2].op[0].key_on, mode == 2);
    }
}

TEST(md_ym_timer_a_pulses_all_channel_three_keys_in_csm)
{
    for (unsigned mode = 0; mode < 4; mode++) {
        md_ym_reset(&y);
        w(0, 0x24, 0xff, 0);
        w(0, 0x25, 0x01, 0);
        w(0, 0x28, 0x12, 0);
        w(0, 0x27, (uint8_t)(mode << 6) | 1u, 0);
        const uint64_t sample = MD_YM_SAMPLE_MCLK;
        md_ym_catch_up(&y, 4 * sample - 1);
        CHECK(y.s.ch[2].op[0].key_on);
        for (unsigned op = 1; op < 4; op++)
            CHECK(!y.s.ch[2].op[op].key_on);
        CHECK_EQ(md_ym_read(&y, 4 * sample, 0) & 1u, 0u);
        for (unsigned op = 1; op < 4; op++)
            CHECK_EQ(y.s.ch[2].op[op].key_on, mode == 2);
        CHECK(!y.s.ch[1].op[1].key_on);
        md_ym_catch_up(&y, 5 * sample);
        CHECK(y.s.ch[2].op[0].key_on);
        for (unsigned op = 1; op < 4; op++)
            CHECK(!y.s.ch[2].op[op].key_on);
        md_ym_catch_up(&y, 7 * sample);
        CHECK_EQ(y.s.ch[2].op[1].key_on, mode == 2);
    }
}

TEST(md_ym_csm_samples_total_level_into_the_held_envelope_on_timer_a_load)
{
    const uint64_t sample = MD_YM_SAMPLE_MCLK;
    md_ym_reset(&y);
    w(0, 0x24, 0xFF, 0);
    w(0, 0x25, 0x01, 0);
    w(0, 0x52, 0x1F, 0);
    w(0, 0x42, 0x10, 0);
    w(0, 0x51, 0x1F, 0);
    w(0, 0x41, 0x10, 0);
    w(0, 0x28, 0x12, 0);
    w(0, 0x28, 0x11, 0);
    w(0, 0x27, 0x81, 0);
    md_ym_catch_up(&y, sample);
    const md_ym_op *csm = &y.s.ch[2].op[0];
    const md_ym_op *normal = &y.s.ch[1].op[0];
    CHECK_EQ(csm->env_value, 0x80u);
    CHECK_EQ(normal->env_value, 0u);
    CHECK_EQ(csm->output_level, normal->output_level);
    uint16_t before = csm->output_level;
    w(0, 0x42, 0x20, 2 * sample);
    w(0, 0x41, 0x20, 2 * sample);
    CHECK_EQ(csm->output_level, before);
    CHECK_EQ(normal->output_level - before, 0x400);
    md_ym_catch_up(&y, 3 * sample);
    CHECK_EQ(csm->env_value, 0x80u);
    md_ym_catch_up(&y, 4 * sample);
    CHECK(csm->key_on);
    CHECK_EQ(csm->env_value, 0x180u);
    CHECK_EQ(csm->output_level - before, 0x800);
}

TEST(md_ym_timer_b_counts_every_16_samples)
{
    md_ym_reset(&y);
    w(0, 0x26, 0xFE, 0);
    w(0, 0x27, 0x0A, 0);
    uint64_t due = md_ym_next_timer(&y);
    CHECK(due != UINT64_MAX);
    CHECK_EQ(md_ym_read(&y, due - MD_YM_SAMPLE_MCLK, 0) & 2, 0);
    CHECK_EQ(md_ym_read(&y, due, 0) & 2, 2);
    CHECK_EQ(due / MD_YM_SAMPLE_MCLK, 32u);
}

static void sine_voice(unsigned bank, unsigned ch, uint8_t pan)
{
    w(bank, (uint8_t)(0xB0 + ch), 0x07, 0);
    w(bank, (uint8_t)(0xB4 + ch), pan, 0);
    for (unsigned op = 0; op < 4; op++) {
        uint8_t o = (uint8_t)(op * 4 + ch);
        w(bank, (uint8_t)(0x30 + o), 0x01, 0);
        w(bank, (uint8_t)(0x40 + o), op == 3 ? 0x00 : 0x7F, 0);
        w(bank, (uint8_t)(0x50 + o), 0x1F, 0);
        w(bank, (uint8_t)(0x80 + o), 0x0F, 0);
    }
    w(bank, (uint8_t)(0xA4 + ch), 0x22, 0);
    w(bank, (uint8_t)(0xA0 + ch), 0x69, 0);
}

TEST(md_ym_keyed_voice_swings_on_its_panned_side_only)
{
    md_ym_reset(&y);
    sine_voice(0, 0, 0x80);
    w(0, 0x28, 0xF0, 0);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 2000u);
    static int16_t s[4000];
    CHECK_EQ(take(s, 2000), 2000u);
    int lo = 32767, hi = -32768;
    for (unsigned i = 100; i < 2000; i++) {
        if (s[2 * i] < lo)
            lo = s[2 * i];
        if (s[2 * i] > hi)
            hi = s[2 * i];
        CHECK(s[2 * i + 1] == 768 || s[2 * i + 1] == 512);
    }
    CHECK(hi - lo > 8000);
    w(0, 0x28, 0x00, MD_YM_SAMPLE_MCLK * 2000u);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 40000u);
    take(s, 2000);
    take(s, 2000);
    int16_t last[2];
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 40001u);
    while (take(last, 1))
        ;
    CHECK_EQ(last[0], 768);
}

TEST(md_ym_dac_replaces_channel_6)
{
    md_ym_reset(&y);
    w(0, 0x2B, 0x80, 0);
    w(0, 0x2A, 0xC0, 0);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 4u);
    int16_t s[8];
    CHECK_EQ(take(s, 4), 4u);
    CHECK_EQ(s[6], 640 + 0x40 * 64 + 128);
    CHECK_EQ(s[7], 640 + 0x40 * 64 + 128);
    w(1, 0xB6, 0x80, MD_YM_SAMPLE_MCLK * 4u);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 5u);
    CHECK_EQ(take(s, 1), 1u);
    CHECK_EQ(s[0], 640 + 0x40 * 64 + 128);
    CHECK_EQ(s[1], 768);
    md_ym_restart(&y);
    md_ym_catch_up(&y, MD_YM_SAMPLE_MCLK * 6u);
    CHECK_EQ(take(s, 1), 1u);
    CHECK_EQ(s[0], 768);
}

TEST(md_audio_resamples_both_chips_to_the_host_rate)
{
    md_ym_reset(&y);
    md_psg_reset(&p);
    md_audio a;
    md_audio_init(&a, &p, &y, 53693175u, 48000u);
    static int16_t out[2 * 2000];
    uint64_t second = 53693175u;
    size_t n = 0;
    for (unsigned k = 1; k <= 60; k++)
        n += md_audio_take(&a, &p, &y, second * k / 60u, out + 2 * (n % 1000u), 1000u - n % 1000u);
    CHECK_EQ(n, 48000u);
    md_psg_write(&p, second, 0x80);
    md_psg_write(&p, second, 0x01);
    md_psg_write(&p, second, 0x90);
    size_t m = md_audio_take(&a, &p, &y, second + second / 60u, out, 2000);
    CHECK_EQ(m, 800u);
    int lo = 32767, hi = -32768;
    for (size_t i = 0; i < m; i++) {
        CHECK_EQ(out[2 * i], out[2 * i + 1]);
        if (out[2 * i] < lo)
            lo = out[2 * i];
        if (out[2 * i] > hi)
            hi = out[2 * i];
    }
    CHECK(hi - lo > 1000);
}
