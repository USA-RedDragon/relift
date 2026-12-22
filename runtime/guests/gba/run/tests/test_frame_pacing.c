#include "runner.h"
#include "pacing_test.h"
#include "frame_pacing.h"

TEST(gba_muted_frame_pacing_keeps_pcm_phase)
{
    pacing_test_sink sink = pacing_test_start(RL_GBA_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        /* GBATEK: 1232 cycles per line, 228 lines at 16.777216 MHz. */
        uint64_t elapsed = i * 1232u * 228u * PACING_TEST_SECOND;
        uint64_t expected_ns = elapsed / 16777216u;
        pacing_test_frame(&sink, gba_frame_wait(&clock, sink.now_ns), expected_ns);
        CHECK(clock.remainder * 16777216u == elapsed % 16777216u * clock.denominator);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}

TEST(gba_muted_frame_pacing_after_pause)
{
    rl_pacing_frame_clock clock = {0};
    const uint64_t start = 123, period = 16742706, resumed = start + PACING_TEST_SECOND;
    CHECK_EQ(gba_frame_wait(&clock, start), period);
    CHECK_EQ(gba_frame_wait(&clock, start + 2 * period), 0u);
    CHECK_EQ(clock.deadline_ns, start + 2 * period);
    CHECK_EQ(gba_frame_wait(&clock, resumed), period);
    CHECK_EQ(gba_frame_wait(&clock, resumed + period), period + 1);
}
