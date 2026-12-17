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
        pacing_test_frame(&sink, gb_frame_wait(&clock, sink.now_ns), expected_ns);
        CHECK(clock.remainder * 4194304u == elapsed % 4194304u * clock.denominator);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}
