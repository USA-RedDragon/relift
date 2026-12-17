#include "runner.h"
#include "pacing_test.h"
#include "frame_pacing.h"

TEST(n64_vi_spans_keep_pcm_phase)
{
    /* The progressive NTSC setup in the VI tests: 262 lines, one leap line
     * of 0xc15 video clocks, the rest 0xc16. Project the VI edges onto the
     * 93.75 MHz scheduler as the machine does, hence varying CPU spans. */
    const uint64_t clocks_per_field = 261u * 0xc16u + 0xc15u;
    pacing_test_sink sink = pacing_test_start(RL_N64_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    uint64_t prev_cycles = 0;
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        uint64_t cycles = i * clocks_per_field * 93750000u / 48681818u;
        uint64_t elapsed = cycles * PACING_TEST_SECOND;
        uint64_t expected_ns = elapsed / 93750000u;
        pacing_test_frame(&sink, n64_frame_wait(&clock, sink.now_ns, cycles - prev_cycles), expected_ns);
        CHECK(clock.remainder * 93750000u == elapsed % 93750000u * clock.denominator);
        prev_cycles = cycles;
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}
