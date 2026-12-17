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
        uint64_t elapsed = i * 684u * lines * PACING_TEST_SECOND;
        uint64_t expected_ns = elapsed / vdp_hz;
        pacing_test_frame(&sink, sms_frame_wait(&clock, sink.now_ns, &m), expected_ns);
        CHECK(clock.remainder * vdp_hz == elapsed % vdp_hz * clock.denominator);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}

TEST(sms_ntsc_pal_switches_preserve_fractional_phase)
{
    const uint32_t ntsc_hz = 10738636u, pal_hz = 10640685u;
    const uint64_t ntsc_ns = 684ull * 262u * PACING_TEST_SECOND;
    const uint64_t pal_ns = 684ull * 313u * PACING_TEST_SECOND;
    const uint64_t common = (uint64_t)ntsc_hz * pal_hz;
    static sms m = {.system = SMS_SYSTEM_MS};
    rl_pacing_frame_clock clock = {0};
    uint64_t now = 1;
    for (unsigned i = 1; i <= PACING_TEST_FRAMES; i++) {
        m.vdp.pal = i % 2 == 0;
        m.region = m.vdp.pal ? SMS_REGION_PAL : SMS_REGION_NTSC_U;
        now += sms_frame_wait(&clock, now, &m);
        rl_u128 sum = (rl_u128)((i + 1u) / 2u) * ntsc_ns * pal_hz + (rl_u128)(i / 2u) * pal_ns * ntsc_hz;
        CHECK_EQ(now - 1, sum / common);
        CHECK((rl_u128)clock.remainder * (common / clock.denominator) == sum % common);
    }
}

/* SMS Power VDP scanline counter; frequencies are the guest VDP clocks. */
TEST(sms_muted_ntsc_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_NTSC_U, 262, 10738636); }
TEST(sms_muted_pal_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_PAL, 313, 10640685); }
