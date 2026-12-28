#include "runner.h"
#include "pacing_test.h"
#include "exact/frame_pacing.h"

TEST(gb_muted_frame_pacing_keeps_pcm_phase)
{
    pacing_test_sink sink = pacing_test_start(RLGBD_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        /* Pan Docs: 456 dots per line, 154 lines, 4.194304 MHz. */
        uint64_t elapsed = i * 456u * 154u * PACING_TEST_SECOND;
        uint64_t expected_ns = elapsed / 4194304u;
        pacing_test_frame(&sink, gb_frame_wait(&clock, sink.now_ns, RLGBD_DOT_HZ), expected_ns);
        CHECK(clock.remainder * 4194304u == elapsed % 4194304u * clock.denominator);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}

TEST(gb_muted_frame_pacing_uses_sgb_dot_rate)
{
    const uint32_t dots_per_second[] = {21477270u / 5, 21281370u / 5, 4194304u};
    for (size_t model = 0; model < sizeof dots_per_second / sizeof dots_per_second[0]; model++) {
        rl_pacing_frame_clock clock = {0};
        uint64_t now = 1;
        for (uint64_t i = 1; i <= 10; i++) {
            now += gb_frame_wait(&clock, now, dots_per_second[model]);
            CHECK_EQ(now - 1, i * 456u * 154u * PACING_TEST_SECOND / dots_per_second[model]);
        }
    }
}

TEST(gb_muted_frame_pacing_after_pause)
{
    rl_pacing_frame_clock clock = {0};
    const uint64_t start = 123, period = 16742706, resumed = start + PACING_TEST_SECOND;
    CHECK_EQ(gb_frame_wait(&clock, start, RLGBD_DOT_HZ), period);
    CHECK_EQ(gb_frame_wait(&clock, start + 2 * period, RLGBD_DOT_HZ), 0u);
    CHECK_EQ(clock.deadline_ns, start + 2 * period);
    CHECK_EQ(gb_frame_wait(&clock, resumed, RLGBD_DOT_HZ), period);
    CHECK_EQ(gb_frame_wait(&clock, resumed + period, RLGBD_DOT_HZ), period + 1);
}
