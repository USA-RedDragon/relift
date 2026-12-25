/**
 * @file sound_test.c
 * @brief Dave's sound generator against its register description: tone
 * frequency 125000 / (n + 1) Hz, sync, the 4-, 5- and 7-bit polynomial
 * distortions, ring modulators (XNOR) and high-pass filters, the noise
 * channel's clock sources, counter lengths and 7/17 swap, the 6-bit stereo
 * amplitudes, D/A mode (four times R8/R12), and the 31250 Hz samples sent
 * to the sink. oracle_test.c holds the sample-exact comparison.
 */
#include <stdlib.h>
#include <string.h>

#include "ep.h"
#include "runner.h"

static uint64_t tick(rl_ep *m, uint64_t t)
{
    t += RL_EP_TICK_T;
    rl_ep_catch_up(m, t);
    return t;
}

static bool open_ep(rl_ep *m)
{
    return rl_ep_init(m, RL_EP_128, NULL, 0, 0);
}

TEST(tone_frequency_and_sync)
{
    rl_ep m;
    CHECK(open_ep(&m));
    unsigned n = 0x123;
    rl_ep_out(&m, 0x00A0, (uint8_t)n, 0);
    rl_ep_out(&m, 0x00A1, (uint8_t)(n >> 8), 0);
    uint64_t t = 0;
    unsigned toggles = 0;
    uint8_t last = m.tone[0].osc;
    unsigned ticks = 250000u / 5u;
    for (unsigned i = 0; i < ticks; i++) {
        t = tick(&m, t);
        if (m.tone[0].osc != last)
            toggles++;
        last = m.tone[0].osc;
    }
    unsigned hz = 125000u / (n + 1u);
    CHECK(toggles / 2u >= hz / 5u - 1u && toggles / 2u <= hz / 5u + 1u);
    rl_ep_out(&m, 0x00A7, 0x01, t);
    for (unsigned i = 0; i < 2000; i++) {
        t = tick(&m, t);
        CHECK_EQ(m.tone[0].osc, 0);
    }
    rl_ep_out(&m, 0x00A7, 0x00, t);
    unsigned first = 0;
    for (unsigned i = 1; i < 2000 && !first; i++) {
        t = tick(&m, t);
        if (m.tone[0].osc)
            first = i;
    }
    CHECK_EQ(first, n + 1u);
    rl_ep_free(&m);
}

static void poly_period(unsigned dist, unsigned bits)
{
    rl_ep m;
    CHECK(open_ep(&m));
    rl_ep_out(&m, 0x00A0, 0, 0);
    rl_ep_out(&m, 0x00A1, (uint8_t)(dist << 4), 0);
    unsigned period = (1u << bits) - 1u;
    uint8_t *seq = malloc(2u * period + 1u);
    CHECK(seq != NULL);
    uint64_t t = 0;
    t = tick(&m, t);
    for (unsigned i = 0; i < 2u * period; i++) {
        t = tick(&m, t);
        seq[i] = m.tone[0].osc;
    }
    unsigned ones = 0;
    for (unsigned i = 0; i < period; i++) {
        CHECK_EQ(seq[i], seq[i + period]);
        ones += seq[i];
    }
    CHECK_EQ(ones, 1u << (bits - 1u));
    bool shorter = false;
    for (unsigned p = 1; p < period && !shorter; p++) {
        if (period % p)
            continue;
        bool same = true;
        for (unsigned i = 0; i < period && same; i++)
            same = seq[i] == seq[i + p];
        shorter = same;
    }
    CHECK(!shorter);
    free(seq);
    rl_ep_free(&m);
}

TEST(tone_polynomial_distortion)
{
    poly_period(1, 4);
    poly_period(2, 5);
    poly_period(3, 7);
}

TEST(tone_ring_modulator_and_high_pass)
{
    rl_ep m;
    CHECK(open_ep(&m));
    rl_ep_out(&m, 0x00A0, 9, 0);
    rl_ep_out(&m, 0x00A1, 0x80, 0);
    rl_ep_out(&m, 0x00A4, 13, 0);
    uint64_t t = 0;
    for (unsigned i = 0; i < 1000; i++) {
        t = tick(&m, t);
        CHECK_EQ(m.tone[0].line.out, (uint8_t)(m.tone[0].osc ^ m.tone[2].line.out ^ 1u));
    }
    rl_ep_out(&m, 0x00A1, 0x40, t);
    rl_ep_out(&m, 0x00A2, 30, t);
    unsigned edges = 0;
    for (unsigned i = 0; i < 2000; i++) {
        t = tick(&m, t);
        if (m.tone[1].line.out < m.tone[1].line.prv) {
            CHECK_EQ(m.tone[0].osc, 0);
            edges++;
        }
        CHECK_EQ(m.tone[0].line.out, m.tone[0].osc);
    }
    CHECK(edges > 10);
    rl_ep_out(&m, 0x00A3, 0x80, t);
    for (unsigned i = 0; i < 500; i++) {
        t = tick(&m, t);
        CHECK_EQ(m.tone[1].line.out, (uint8_t)(m.tone[1].osc ^ m.noise.out ^ 1u));
    }
    rl_ep_free(&m);
}

static void noise_period(unsigned len_sel, unsigned bits)
{
    rl_ep m;
    CHECK(open_ep(&m));
    rl_ep_out(&m, 0x00A6, (uint8_t)(len_sel << 2), 0);
    unsigned period = (1u << bits) - 1u;
    uint8_t *seq = malloc(2u * period);
    CHECK(seq != NULL);
    uint64_t t = 0;
    for (unsigned i = 0; i < 8; i++)
        t = tick(&m, t);
    for (unsigned i = 0; i < 2u * period; i++) {
        unsigned changes = 0;
        for (unsigned k = 0; k < 8; k++) {
            uint8_t v = m.noise_in;
            t = tick(&m, t);
            changes += m.noise_in != v;
        }
        CHECK(changes <= 1u);
        seq[i] = m.noise_in;
    }
    unsigned ones = 0;
    for (unsigned i = 0; i < period; i++) {
        CHECK_EQ(seq[i], seq[i + period]);
        ones += seq[i];
    }
    CHECK_EQ(ones, 1u << (bits - 1u));
    free(seq);
    rl_ep_free(&m);
}

TEST(noise_counter_lengths_at_31250_hz)
{
    noise_period(3, 9);
    noise_period(2, 11);
    noise_period(1, 15);
}

TEST(noise_17_bit_and_swap_with_7_bit)
{
    noise_period(0, 17);
    rl_ep m;
    CHECK(open_ep(&m));
    rl_ep_out(&m, 0x00A6, 0x10, 0);
    uint64_t t = 0;
    uint8_t seq[2 * 127];
    for (unsigned i = 0; i < 8; i++)
        t = tick(&m, t);
    for (unsigned i = 0; i < 2 * 127; i++) {
        for (unsigned k = 0; k < 8; k++)
            t = tick(&m, t);
        seq[i] = m.noise_in;
    }
    unsigned ones = 0;
    for (unsigned i = 0; i < 127; i++) {
        CHECK_EQ(seq[i], seq[i + 127]);
        ones += seq[i];
    }
    CHECK_EQ(ones, 64u);
    rl_ep_free(&m);
}

TEST(noise_clocked_by_tone_falling_edge)
{
    rl_ep m;
    CHECK(open_ep(&m));
    rl_ep_out(&m, 0x00A0, 10, 0);
    rl_ep_out(&m, 0x00A6, 0x01, 0);
    uint64_t t = 0;
    unsigned steps = 0, falls = 0;
    bool fell_before = false;
    uint32_t pos = m.poly_pos[3];
    for (unsigned i = 0; i < 5000; i++) {
        t = tick(&m, t);
        if (m.poly_pos[3] != pos) {
            CHECK(fell_before);
            steps++;
        }
        pos = m.poly_pos[3];
        fell_before = m.tone[0].line.out < m.tone[0].line.prv;
        falls += fell_before;
    }
    CHECK(falls > 50);
    CHECK(steps == falls || steps + 1u == falls);
    rl_ep_free(&m);
}

TEST(amplitudes_and_dac_mode)
{
    rl_ep m;
    CHECK(open_ep(&m));
    unsigned l, r;
    for (unsigned i = 0; i < 4; i++) {
        rl_ep_out(&m, (uint16_t)(0x00A8 + i), (uint8_t)(0xC0 | (10 + i)), 0);
        rl_ep_out(&m, (uint16_t)(0x00AC + i), (uint8_t)(20 + i), 0);
    }
    m.tone[0].line.out = 1;
    m.tone[1].line.out = 0;
    m.tone[2].line.out = 1;
    m.noise.out = 1;
    rl_ep_levels(&m, &l, &r);
    CHECK_EQ(l, 10u + 12u + 13u);
    CHECK_EQ(r, 20u + 22u + 23u);
    for (unsigned i = 0; i < 4; i++) {
        rl_ep_out(&m, (uint16_t)(0x00A8 + i), 0x3F, 0);
        rl_ep_out(&m, (uint16_t)(0x00AC + i), 0x3F, 0);
    }
    m.tone[0].line.out = m.tone[1].line.out = m.tone[2].line.out = m.noise.out = 1;
    rl_ep_levels(&m, &l, &r);
    CHECK_EQ(l, 4u * 63u);
    CHECK_EQ(r, 4u * 63u);
    rl_ep_out(&m, 0x00A7, 0x07, 0);
    rl_ep_out(&m, 0x00A8, 0x2A, 0);
    rl_ep_out(&m, 0x00AC, 0x15, 0);
    rl_ep_out(&m, 0x00A7, 0x0F, 0);
    rl_ep_levels(&m, &l, &r);
    CHECK_EQ(l, 4u * 0x2Au);
    rl_ep_out(&m, 0x00A7, 0x1F, 0);
    rl_ep_levels(&m, &l, &r);
    CHECK_EQ(r, 4u * 0x15u);
    rl_ep_free(&m);
}

static int16_t got[2 * 4096];
static size_t got_frames;
static uint64_t got_first;

static void sink(void *user, uint64_t cycle, const int16_t *lr, size_t frames)
{
    (void)user;
    if (!got_frames)
        got_first = cycle;
    for (size_t i = 0; i < frames && got_frames < 4096; i++, got_frames++) {
        got[got_frames * 2] = lr[i * 2];
        got[got_frames * 2 + 1] = lr[i * 2 + 1];
    }
}

TEST(samples_to_sink)
{
    rl_ep m;
    CHECK(open_ep(&m));
    got_frames = 0;
    rl_ep_set_sound(&m, sink, NULL);
    rl_ep_out(&m, 0x00A7, 0x1F, 0);
    rl_ep_out(&m, 0x00A8, 0x20, 0);
    rl_ep_out(&m, 0x00AC, 0x05, 0);
    rl_ep_catch_up(&m, RL_EP_CPU_HZ / 100u);
    rl_ep_flush_sound(&m);
    CHECK_EQ(got_frames, 31250u / 100u);
    CHECK_EQ(got_first, (uint64_t)RL_EP_SAMPLE_T);
    for (size_t i = 0; i < got_frames; i++) {
        CHECK_EQ(got[i * 2], 4 * 0x20 * RL_EP_SAMPLE_SCALE);
        CHECK_EQ(got[i * 2 + 1], 4 * 0x05 * RL_EP_SAMPLE_SCALE);
    }
    got_frames = 0;
    rl_ep_out(&m, 0x00A7, 0x00, RL_EP_CPU_HZ / 100u);
    rl_ep_out(&m, 0x00A0, 3, RL_EP_CPU_HZ / 100u);
    rl_ep_out(&m, 0x00A1, 0, RL_EP_CPU_HZ / 100u);
    rl_ep_out(&m, 0x00A8, 0x3F, RL_EP_CPU_HZ / 100u);
    rl_ep_catch_up(&m, RL_EP_CPU_HZ / 50u);
    rl_ep_flush_sound(&m);
    CHECK_EQ(got_frames, RL_EP_CPU_HZ / 50u / RL_EP_SAMPLE_T - RL_EP_CPU_HZ / 100u / RL_EP_SAMPLE_T);
    for (size_t i = 1; i < got_frames; i++)
        CHECK_EQ(got[i * 2], 0x3F * RL_EP_SAMPLE_SCALE / 2);
    rl_ep_free(&m);
}
