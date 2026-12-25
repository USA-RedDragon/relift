/**
 * @file vsu_test.c
 * @brief The Virtual Boy's sound unit from synthetic register sequences: a
 * wave channel stepping one sample per output sample through a ramp with the
 * documented amplitude rule, wave memory locked while a channel plays, the
 * auto-off interval, a decaying and a repeating (wrapping) envelope, the
 * noise shift register's eight documented sequence lengths, its seed and its
 * latched output, channel 5's sweep and its overflow stop (one frame after
 * the last valid value, only while the function is enabled), modulation once
 * and repeated, the stop register, the documented maximum output of 685 and a
 * pinned hash of the host stream of a fixed sequence.
 */
#include "vsu.h"
#include "runner.h"

#include <stdlib.h>

static void w(vb_vsu *u, uint32_t off, uint8_t v) { vb_vsu_write(u, off, v); }

static uint32_t reg(unsigned ch, uint32_t r) { return 0x400u + 0x40u * ch + r; }

static void freq(vb_vsu *u, unsigned ch, uint32_t f)
{
    w(u, reg(ch, VB_VSU_FQL), (uint8_t)f);
    w(u, reg(ch, VB_VSU_FQH), (uint8_t)(f >> 8));
}

static void wave(vb_vsu *u, unsigned n, uint8_t (*f)(unsigned))
{
    for (unsigned i = 0; i < 32; i++)
        w(u, n * 0x80u + 4u * i, f(i));
}

static uint8_t ramp(unsigned i) { return (uint8_t)(2u * i); }
static uint8_t full(unsigned i) { return (uint8_t)(i | 0xFFu); }

static void play(vb_vsu *u, unsigned ch, uint8_t intv)
{
    w(u, reg(ch, VB_VSU_LRV), 0xFF);
    w(u, reg(ch, VB_VSU_EV0), 0xF0);
    w(u, reg(ch, VB_VSU_INT), intv);
}

TEST(vsu_a_wave_channel_steps_its_ramp_at_full_level)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    wave(&u, 0, ramp);
    freq(&u, 0, 2048u - VB_VSU_WAVE_TICKS);
    play(&u, 0, 0x80);
    for (unsigned k = 0; k < 70; k++) {
        vb_vsu_sample(&u);
        uint32_t s = 2u * (k & 31u);
        CHECK_EQ(u.raw[0], (s * 29u) >> 4);
        CHECK_EQ(u.raw[1], (s * 29u) >> 4);
    }
    w(&u, reg(0, VB_VSU_LRV), 0x40);
    vb_vsu_sample(&u);
    CHECK_EQ(u.raw[0], (2u * (70u & 31u) * ((4u * 15u >> 3) + 1u)) >> 4);
    CHECK_EQ(u.raw[1], 0u);
    CHECK_EQ(u.samples, 71u);
    CHECK_EQ(u.count, 71u);
}

TEST(vsu_wave_memory_is_locked_while_a_channel_plays)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    w(&u, 0x000, 0x11);
    play(&u, 5, 0x80);
    w(&u, 0x000, 0x22);
    w(&u, 0x281, 0x33);
    w(&u, VB_VSU_MOD, 0x44);
    CHECK_EQ(vb_vsu_read(&u, 0x000), 0x11u);
    CHECK_EQ(vb_vsu_read(&u, 0x281), 0u);
    CHECK_EQ(vb_vsu_read(&u, VB_VSU_MOD), 0x44u);
    play(&u, 4, 0x80);
    w(&u, VB_VSU_MOD, 0x55);
    CHECK_EQ(vb_vsu_read(&u, VB_VSU_MOD), 0x44u);
}

TEST(vsu_the_interval_turns_a_channel_off)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    play(&u, 1, 0x80 | 0x20 | 2);
    for (unsigned k = 0; k < 3u * VB_VSU_INTERVAL_UNIT - 1u; k++)
        vb_vsu_sample(&u);
    CHECK(u.ch[1].active);
    vb_vsu_sample(&u);
    CHECK(!u.ch[1].active);
}

static void samples(vb_vsu *u, unsigned n)
{
    for (unsigned k = 0; k < n; k++)
        vb_vsu_sample(u);
}

TEST(vsu_an_envelope_decays_and_one_repeats)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    w(&u, reg(2, VB_VSU_EV0), 0xF1);
    w(&u, reg(2, VB_VSU_EV1), 0x01);
    w(&u, reg(2, VB_VSU_INT), 0x80);
    samples(&u, 2u * VB_VSU_ENVELOPE_UNIT - 1u);
    CHECK_EQ(u.ch[2].env, 15u);
    vb_vsu_sample(&u);
    CHECK_EQ(u.ch[2].env, 14u);
    samples(&u, 2u * VB_VSU_ENVELOPE_UNIT * 20u);
    CHECK_EQ(u.ch[2].env, 0u);
    w(&u, reg(3, VB_VSU_EV0), 0xD8);
    w(&u, reg(3, VB_VSU_EV1), 0x03);
    w(&u, reg(3, VB_VSU_INT), 0x80);
    const uint8_t want[] = {14, 15, 0, 1, 2, 3};
    for (unsigned k = 0; k < sizeof want; k++) {
        samples(&u, VB_VSU_ENVELOPE_UNIT);
        CHECK_EQ(u.ch[3].env, want[k]);
    }
}

static unsigned noise_period(unsigned tap, unsigned len)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    freq(&u, 5, 2048u - VB_VSU_NOISE_TICKS);
    w(&u, reg(5, VB_VSU_EV1), (uint8_t)(tap << 4));
    play(&u, 5, 0x80);
    samples(&u, 40000);
    unsigned n = 3u * len + 8u;
    uint8_t *bits = malloc(n);
    for (unsigned k = 0; k < n; k++) {
        vb_vsu_sample(&u);
        bits[k] = u.raw[0] ? 1 : 0;
        if (u.raw[0] && u.raw[0] != (63u * 29u) >> 4)
            bits[k] = 2;
    }
    unsigned found = 0;
    for (unsigned p = 1; p <= len + 1u && !found; p++) {
        unsigned i = 0;
        while (i + p < n && bits[i] == bits[i + p] && bits[i] < 2)
            i++;
        if (i + p == n)
            found = p;
    }
    free(bits);
    return found;
}

TEST(vsu_the_noise_taps_give_the_documented_sequence_lengths)
{
    const unsigned len[8] = {32767, 1953, 254, 217, 73, 63, 42, 28};
    for (unsigned t = 0; t < 8; t++)
        CHECK_EQ(noise_period(t, len[t]), len[t]);
}

TEST(vsu_the_noise_register_restarts_on_sxint_and_s6ev1)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    freq(&u, 5, 2048u - VB_VSU_NOISE_TICKS);
    play(&u, 5, 0x80);
    CHECK_EQ(u.ch[5].lfsr, 1u);
    samples(&u, 5);
    CHECK_EQ(u.ch[5].lfsr, 0x3Fu);
    CHECK_EQ(u.raw[0], (63u * 29u) >> 4);
    w(&u, reg(5, VB_VSU_EV1), 0x00);
    CHECK_EQ(u.ch[5].lfsr, 1u);
    samples(&u, 3);
    w(&u, reg(5, VB_VSU_INT), 0x80);
    CHECK_EQ(u.ch[5].lfsr, 1u);
    samples(&u, 1);
    CHECK_EQ(u.noise_latch, 63u);
    w(&u, VB_VSU_SSTOP, 1);
    samples(&u, 2);
    CHECK_EQ(u.noise_latch, 63u);
    CHECK_EQ(u.raw[0], 0u);
}

static void ch5(vb_vsu *u, uint32_t f, uint8_t ev1, uint8_t swp)
{
    freq(u, 4, f);
    w(u, reg(4, VB_VSU_EV1), ev1);
    w(u, reg(4, VB_VSU_SWP), swp);
    play(u, 4, 0x80);
}

TEST(vsu_channel_5_sweeps_up_and_stops_past_2047)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    ch5(&u, 0x100, 0x40, 0x10 | 0x08 | 1);
    CHECK_EQ(u.ch[4].cur, 0x100u);
    samples(&u, VB_VSU_SWEEP_FAST - 1u);
    CHECK_EQ(u.ch[4].cur, 0x100u);
    vb_vsu_sample(&u);
    CHECK_EQ(u.ch[4].cur, 0x180u);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK_EQ(u.ch[4].cur, 0x240u);
    CHECK_EQ(u.ch[4].freq, 0x100u);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK_EQ(u.ch[4].cur, 0x360u);
    CHECK(u.ch[4].active);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK_EQ(u.ch[4].cur, 0x510u);
    CHECK(u.ch[4].active);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK_EQ(u.ch[4].cur, 0x798u);
    CHECK(u.ch[4].active);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK_EQ(u.ch[4].cur, 0x798u);
    CHECK(!u.ch[4].active);
}

TEST(vsu_channel_5_sweeps_down_on_the_slow_clock)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    ch5(&u, 0x400, 0x40, 0x80 | 0x20 | 2);
    samples(&u, 2u * VB_VSU_SWEEP_SLOW);
    CHECK_EQ(u.ch[4].cur, 0x300u);
    samples(&u, 2u * VB_VSU_SWEEP_SLOW);
    CHECK_EQ(u.ch[4].cur, 0x240u);
}

TEST(vsu_the_sweep_overflow_stops_channel_5_only_when_enabled)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    ch5(&u, 0x600, 0x00, 0x10 | 0x08 | 1);
    samples(&u, 400);
    CHECK(u.ch[4].active);
    CHECK_EQ(u.ch[4].cur, 0x600u);
    vb_vsu_reset(&u);
    ch5(&u, 0x600, 0x40, 0x10 | 0x08 | 1);
    CHECK(u.ch[4].active);
    samples(&u, VB_VSU_SWEEP_FAST);
    CHECK(!u.ch[4].active);
    CHECK_EQ(u.ch[4].cur, 0x600u);
    vb_vsu_reset(&u);
    ch5(&u, 0x600, 0x40, 0x08 | 1);
    samples(&u, 400);
    CHECK(u.ch[4].active);
    CHECK_EQ(u.ch[4].cur, 0x600u);
}

static uint8_t mod_table(unsigned i) { return (uint8_t)(i < 16u ? i : (uint8_t)(-(int)(i - 15u))); }

TEST(vsu_channel_5_modulates_once_or_repeatedly)
{
    static vb_vsu u;
    for (unsigned rep = 0; rep < 2; rep++) {
        vb_vsu_reset(&u);
        for (unsigned i = 0; i < 32; i++)
            w(&u, VB_VSU_MOD + 4u * i, mod_table(i));
        ch5(&u, 0x200, (uint8_t)(0x40 | 0x10 | (rep ? 0x20 : 0)), 0x10);
        for (unsigned k = 0; k < 40; k++) {
            samples(&u, VB_VSU_SWEEP_FAST);
            unsigned at = rep ? k % 32u : (k < 32u ? k : 31u);
            CHECK_EQ(u.ch[4].cur, (0x200u + (uint32_t)(int8_t)mod_table(at)) & 0x7FFu);
        }
        CHECK(u.ch[4].active);
    }
}

TEST(vsu_sstop_stops_every_channel)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    for (unsigned c = 0; c < 6; c++)
        play(&u, c, 0x80);
    w(&u, VB_VSU_SSTOP, 0);
    CHECK(u.ch[0].active);
    w(&u, VB_VSU_SSTOP, 1);
    for (unsigned c = 0; c < 6; c++)
        CHECK(!u.ch[c].active);
    w(&u, reg(2, VB_VSU_INT), 0x80);
    CHECK(u.ch[2].active);
}

TEST(vsu_all_channels_at_full_level_reach_the_documented_685)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    for (unsigned n = 0; n < 5; n++)
        wave(&u, n, full);
    for (unsigned c = 0; c < 6; c++) {
        w(&u, reg(c, VB_VSU_RAM), (uint8_t)(c < 5 ? c : 0));
        freq(&u, c, c < 5 ? 0x400 : 2048u - VB_VSU_NOISE_TICKS);
        play(&u, c, 0x80);
    }
    uint32_t top = 0;
    for (unsigned k = 0; k < 64; k++) {
        vb_vsu_sample(&u);
        CHECK(u.raw[0] == 570u || u.raw[0] == 685u);
        top = u.raw[0] > top ? u.raw[0] : top;
    }
    CHECK_EQ(top, 685u);
}

static uint64_t fnv(uint64_t h, const int16_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= (uint16_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

TEST(vsu_a_fixed_sequence_gives_the_pinned_host_stream)
{
    static vb_vsu u;
    vb_vsu_reset(&u);
    wave(&u, 0, ramp);
    wave(&u, 1, full);
    freq(&u, 0, 0x6A0);
    w(&u, reg(0, VB_VSU_LRV), 0xF8);
    w(&u, reg(0, VB_VSU_EV0), 0xF2);
    w(&u, reg(0, VB_VSU_EV1), 0x01);
    w(&u, reg(0, VB_VSU_INT), 0x80);
    freq(&u, 4, 0x300);
    w(&u, reg(4, VB_VSU_RAM), 1);
    w(&u, reg(4, VB_VSU_LRV), 0x4C);
    w(&u, reg(4, VB_VSU_EV0), 0xA0);
    w(&u, reg(4, VB_VSU_EV1), 0x40);
    w(&u, reg(4, VB_VSU_SWP), 0x18 | 3);
    w(&u, reg(4, VB_VSU_INT), 0x80 | 0x20 | 9);
    freq(&u, 5, 0x7C0);
    w(&u, reg(5, VB_VSU_LRV), 0x33);
    w(&u, reg(5, VB_VSU_EV0), 0x80);
    w(&u, reg(5, VB_VSU_EV1), 0x30);
    w(&u, reg(5, VB_VSU_INT), 0x80);
    vb_vsu_run(&u, 20000000u / 10u);
    CHECK_EQ(u.samples, 4167u);
    CHECK_EQ(u.next_sample - u.tick, 40u);
    uint64_t h = 1469598103934665603ull;
    int16_t pcm[2 * 512];
    size_t n, total = 0;
    while ((n = vb_vsu_take(&u, pcm, NULL, 512)) > 0) {
        h = fnv(h, pcm, 2u * n);
        total += n;
    }
    CHECK_EQ(total, 4096u);
    CHECK_EQ(u.dropped, 71u);
    CHECK_EQ(h, 0xc44d9bb039c5e16full);
}
