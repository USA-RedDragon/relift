#include "runner.h"
#include "pacing_test.h"
#include "audio.h"
#include "frame_pacing.h"

static void check_sms_pacing(sms_region region, uint32_t lines, uint32_t vdp_hz)
{
    sms m = {.system = SMS_SYSTEM_MS, .region = region, .vdp = {.pal = region == SMS_REGION_PAL}};
    pacing_test_sink sink = pacing_test_start(SMS_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        uint64_t expected_ns = i * 684u * lines * PACING_TEST_SECOND / vdp_hz;
        pacing_test_frame(&sink, sms_frame_wait(&clock, sink.now_ns, &m), expected_ns);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}

/* SMS Power VDP scanline counter; frequencies are the guest VDP clocks. */
TEST(sms_muted_ntsc_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_NTSC_U, 262, 10738636); }
TEST(sms_muted_pal_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_PAL, 313, 10640685); }
