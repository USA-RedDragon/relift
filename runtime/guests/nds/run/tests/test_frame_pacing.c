#include "runner.h"
#include "pacing_test.h"
#include "frame_pacing.h"

TEST(nds_muted_frame_pacing_keeps_pcm_phase)
{
    /* The minimum priming margin exposes even a single sample of drift in
     * this deterministic clock; it does not model host scheduling jitter. */
    pacing_test_sink sink = pacing_test_start(RL_NDS_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        /* GBATEK DS Video: 355 dots * 263 lines, six ARM7 cycles per dot. */
        uint64_t elapsed = i * 355u * 263u * 6u * PACING_TEST_SECOND;
        uint64_t expected_ns = elapsed / 33513982u;
        pacing_test_frame(&sink, nds_frame_wait(&clock, sink.now_ns), expected_ns);
        CHECK(clock.remainder * 33513982u == elapsed % 33513982u * clock.denominator);
    }
    if (sink.wrong_deadlines)
        fprintf(stderr, "NDS pacing: drift %lld ns; %u underruns (%llu missing samples), %u dropped samples\n",
                (long long)(sink.now_ns - 1) - (long long)sink.elapsed_guest_ns,
                sink.underruns, (unsigned long long)sink.silence, sink.drops);
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}
