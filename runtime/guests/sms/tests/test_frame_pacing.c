#include "runner.h"
#include "pacing_test.h"
#include "audio.h"
#include "frame_pacing.h"

static void check_sms_pacing(sms_region region, uint32_t lines, uint32_t vdp_num, uint32_t vdp_den)
{
    sms m = {.system = SMS_SYSTEM_MS, .region = region, .vdp = {.pal = region == SMS_REGION_PAL}};
    pacing_test_sink sink = pacing_test_start(SMS_AUDIO_RATE, 1);
    rl_pacing_frame_clock clock = {0};
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        uint64_t elapsed = i * 684u * lines * PACING_TEST_SECOND * vdp_den;
        uint64_t expected_ns = elapsed / vdp_num;
        pacing_test_frame(&sink, sms_frame_wait(&clock, sink.now_ns, &m), expected_ns);
    }
    CHECK_EQ(sink.now_ns - 1, sink.elapsed_guest_ns);
    CHECK_EQ(sink.wrong_deadlines, 0u);
    uint64_t elapsed = PACING_TEST_FRAMES * 684ull * lines * PACING_TEST_SECOND * vdp_den;
    CHECK(clock.remainder * vdp_num == elapsed % vdp_num * clock.denominator);
    CHECK_EQ(sink.drops, 0u);
    CHECK_EQ(sink.underruns, 0u);
}

TEST(sms_ntsc_pal_switches_preserve_fractional_phase)
{
    const uint32_t ntsc_num = 118125000u, pal_num = 10640685u;
    const uint64_t ntsc_ns = 684ull * 262u * PACING_TEST_SECOND * 11u;
    const uint64_t pal_ns = 684ull * 313u * PACING_TEST_SECOND;
    const uint64_t common = (uint64_t)ntsc_num * pal_num;
    static sms m = {.system = SMS_SYSTEM_MS};
    rl_pacing_frame_clock clock = {0};
    uint64_t now = 1;
    for (unsigned i = 1; i <= PACING_TEST_FRAMES; i++) {
        m.vdp.pal = i % 2 == 0;
        m.region = m.vdp.pal ? SMS_REGION_PAL : SMS_REGION_NTSC_U;
        now += sms_frame_wait(&clock, now, &m);
        rl_u128 sum = (rl_u128)((i + 1u) / 2u) * ntsc_ns * pal_num + (rl_u128)(i / 2u) * pal_ns * ntsc_num;
        CHECK_EQ(now - 1, sum / common);
        CHECK(common % clock.denominator == 0);
        CHECK(clock.remainder * (common / clock.denominator) == sum % common);
    }
}

/* The NTSC video clock is 3 × 315/88 MHz, not rounded to whole Hz. */
TEST(sms_muted_ntsc_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_NTSC_U, 262, 118125000, 11); }
TEST(sms_muted_pal_pacing_keeps_pcm_phase) { check_sms_pacing(SMS_REGION_PAL, 313, 10640685, 1); }

TEST(sg_muted_pal_pacing_uses_the_guest_frame_clock)
{
    const sms_config cfg = {.system = SMS_SYSTEM_SG, .region = SMS_REGION_PAL, .mapper = SMS_MAPPER_SEGA};
    const uint8_t rom[0x2000] = {0};
    static sms m;
    CHECK_EQ(sms_init(&m, &cfg, rom, sizeof rom), 0);
    rl_pacing_frame_clock clock = {0};
    uint64_t now = 1;
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        now += sms_frame_wait(&clock, now, &m);
        CHECK_EQ(now - 1, i * 684u * 313u * PACING_TEST_SECOND / 10640685u);
    }
    sms_free(&m);
}
