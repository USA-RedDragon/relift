/**
 * @file beeper_test.c
 * @brief The 1-bit speaker: samples for a known PIT divisor, the buzzer
 * stop bit, and determinism.
 */
#include "beeper.h"
#include "runner.h"

#define HZ RL_PC98_PIT_HZ_5_10

static rl_pc98_pit pit;
static rl_pc98_beeper bp;

static void tone(unsigned divisor, bool on, uint64_t ns)
{
    rl_pc98_pit_write_control(&pit, 0x76, ns);
    rl_pc98_pit_write_data(&pit, 1, (uint8_t)divisor, ns);
    rl_pc98_pit_write_data(&pit, 1, (uint8_t)(divisor >> 8), ns);
    rl_pc98_beeper_update(&bp, &pit, on, ns);
}

static void fresh(void)
{
    rl_pc98_pit_reset(&pit, HZ, NULL);
    rl_pc98_beeper_reset(&bp, HZ);
}

TEST(beeper_is_silent_before_any_tone)
{
    fresh();
    int16_t s[16];
    rl_pc98_beeper_render(&bp, s, 16, 48000, 0);
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(s[i], 0);
}

TEST(beeper_square_wave_matches_the_divisor)
{
    fresh();
    tone(1536, true, 0);
    enum { N = 480 };
    int16_t s[N];
    rl_pc98_beeper_render(&bp, s, N, 48000, 0);
    unsigned high = 0, edges = 0;
    for (unsigned i = 0; i < N; i++) {
        CHECK(s[i] == RL_PC98_BEEPER_AMP || s[i] == -RL_PC98_BEEPER_AMP);
        high += s[i] > 0;
        if (i && s[i] != s[i - 1])
            edges++;
    }
    CHECK(high >= 235 && high <= 245);
    CHECK(edges >= 30 && edges <= 33);
    for (unsigned i = 0; i < N; i++) {
        uint64_t ns = (uint64_t)i * 1000000000ull / 48000;
        uint64_t tick = ns * HZ / 1000000000ull;
        bool hi = tick < 1 || (tick - 1) % 1536 < 768;
        if (tick >= 1)
            CHECK_EQ(s[i] > 0, hi);
    }
}

TEST(beeper_period_is_30_samples_at_1600_hz)
{
    fresh();
    tone(1536, true, 0);
    int16_t s[90];
    rl_pc98_beeper_render(&bp, s, 90, 48000, 0);
    for (unsigned i = 1; i + 30 < 90; i++)
        CHECK_EQ(s[i], s[i + 30]);
}

TEST(beeper_stop_bit_silences_the_speaker)
{
    fresh();
    tone(1536, true, 0);
    rl_pc98_beeper_update(&bp, &pit, false, 1000000);
    int16_t s[96];
    rl_pc98_beeper_render(&bp, s, 96, 48000, 0);
    CHECK(s[10] != 0);
    CHECK(s[47] != 0);
    CHECK_EQ(s[48], 0);
    CHECK_EQ(s[95], 0);
}

TEST(beeper_tracks_a_divisor_change)
{
    fresh();
    tone(1536, true, 0);
    tone(768, true, 1000000);
    int16_t s[96];
    rl_pc98_beeper_render(&bp, s, 96, 48000, 0);
    unsigned e1 = 0, e2 = 0;
    for (unsigned i = 1; i < 47; i++)
        e1 += s[i] != s[i - 1];
    for (unsigned i = 50; i < 96; i++)
        e2 += s[i] != s[i - 1];
    CHECK(e2 > e1);
}

TEST(beeper_render_is_deterministic)
{
    fresh();
    tone(1229, true, 0);
    int16_t a[200], b[200];
    rl_pc98_beeper_render(&bp, a, 200, 44100, 123456);
    rl_pc98_beeper_render(&bp, b, 200, 44100, 123456);
    CHECK(memcmp(a, b, sizeof a) == 0);
}

TEST(beeper_discard_keeps_the_segment_in_force)
{
    fresh();
    tone(1536, true, 0);
    tone(768, true, 5000000);
    tone(384, true, 9000000);
    rl_pc98_beeper_discard(&bp, 6000000);
    CHECK_EQ(bp.count, 2);
    CHECK_EQ(bp.log[0].ns, 5000000);
}
