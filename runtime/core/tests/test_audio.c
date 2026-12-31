/**
 * @file test_audio.c
 * @brief The host audio interface: the null output drains in real time, the
 * stub decoder returns silence of the packet's length, and packet parsing.
 */
#include "runner.h"
#include "../audio_recovery.h"
#include <relift/settings.h>

#include <relift/audio.h>
#include <relift/pacing.h>

#include "../core.h"

#include <stdlib.h>
#include <time.h>

TEST(pacing_audio_wait_has_a_strict_three_frame_boundary)
{
    CHECK_EQ(rl_pacing_audio_wait_ns(false, 2204, 44100), 0);
    CHECK_EQ(rl_pacing_audio_wait_ns(false, 2205, 44100), 0);
    CHECK_EQ(rl_pacing_audio_wait_ns(false, 2206, 44100), 1000000);
    CHECK_EQ(rl_pacing_audio_wait_ns(false, 1636, 32728), 0);
    CHECK_EQ(rl_pacing_audio_wait_ns(false, 1637, 32728), 1000000);
    CHECK_EQ(rl_pacing_audio_wait_ns(true, 2206, 44100), 0);
}

TEST(pacing_deadline_uses_the_current_interval)
{
    rl_pacing_frame_clock clock = {0};
    CHECK_EQ(rl_pacing_frame_wait_ratio_ns(&clock, 100, 10, 1), 10);
    CHECK_EQ(clock.deadline_ns, 110);
    CHECK_EQ(rl_pacing_frame_wait_ratio_ns(&clock, 130, 5, 1), 0);
    CHECK_EQ(clock.deadline_ns, 115);
    CHECK_EQ(rl_pacing_frame_wait_ratio_ns(&clock, 136, 5, 1), 5);
    CHECK_EQ(clock.deadline_ns, 141);
    CHECK_EQ(rl_pacing_frame_wait_ratio_ns(&clock, 133, 3, 1), 11);
    CHECK_EQ(clock.deadline_ns, 144);
    CHECK_EQ(rl_pacing_frame_wait_ratio_ns(&clock, 160, 0, 1), 0);
    CHECK_EQ(clock.deadline_ns, 160);
}

TEST(pacing_deadline_preserves_fractional_phase_across_rate_changes)
{
    /* Pairwise coprime rates also exercise a common denominator > 64 bits. */
    const uint32_t rates[] = {100000007u, 100000037u, 100000039u};
    const uint64_t periods[] = {1674270692500000ull, 2011978474325000ull, 1531578201135000ull};
    const rl_u128 common = (rl_u128)rates[0] * rates[1] * rates[2];
    rl_pacing_frame_clock clock = {0};
    rl_u128 sum = 0;
    uint64_t now = 1;
    for (unsigned i = 0; i < 3600; i++) {
        unsigned mode = i % 3;
        now += rl_pacing_frame_wait_ratio_ns(&clock, now, periods[mode], rates[mode]);
        sum += periods[mode] * (common / rates[mode]);
        CHECK_EQ(now - 1, sum / common);
        CHECK((rl_u128)clock.remainder * (common / clock.denominator) == sum % common);
    }
}

TEST(pacing_period_grid_indexes_a_boundary_rounded_down_to_its_nanosecond)
{
    /* Boundaries of a 10/3 ns grid are 0, 3, 6, 10, ... */
    CHECK_EQ(rl_pacing_period_index_ns(0, 10, 3), 0);
    CHECK_EQ(rl_pacing_period_index_ns(2, 10, 3), 0);
    CHECK_EQ(rl_pacing_period_index_ns(3, 10, 3), 1);
    CHECK_EQ(rl_pacing_period_index_ns(6, 10, 3), 2);
    CHECK_EQ(rl_pacing_period_index_ns(9, 10, 3), 2);
    CHECK_EQ(rl_pacing_period_index_ns(10, 10, 3), 3);
    CHECK_EQ(rl_pacing_period_elapsed_ns(1, 10, 3), 3);
    CHECK_EQ(rl_pacing_period_elapsed_ns(2, 10, 3), 6);
    CHECK_EQ(rl_pacing_period_elapsed_ns(3, 10, 3), 10);
}

static void sleep_ms(long ms)
{
    struct timespec ts = { 0, ms * 1000000L };
    nanosleep(&ts, NULL);
}

TEST(audio_null_output_drains_at_its_rate)
{
    rl_audio_set_backend(rl_audio_null_backend());
    rl_audio_out *o = rl_audio_open(48000, 2);
    CHECK(o != NULL);
    int16_t pcm[2 * 4800] = { 0 };
    rl_audio_write(o, pcm, 4800);
    CHECK_EQ(rl_audio_queued(o), 4800);
    sleep_ms(50);
    CHECK_EQ(rl_audio_queued(o), 4800);
    uint64_t t_before = rl_clock_ns();
    rl_audio_pause(o, false);
    uint64_t t_after = rl_clock_ns();
    uint64_t t_read;
    do {
        sleep_ms(5);
        t_read = rl_clock_ns();
    } while (t_read - t_after < 20000000ull);
    uint32_t q = rl_audio_queued(o);
    uint64_t t_done = rl_clock_ns();
    uint64_t lo_frames = (t_read - t_after) * 48000ull / 1000000000ull;
    uint64_t hi_frames = (t_done - t_before) * 48000ull / 1000000000ull + 1;
    if (hi_frames > 4800)
        hi_frames = 4800;
    CHECK(4800 - q + 1 >= lo_frames);
    CHECK(4800 - q <= hi_frames);
    rl_audio_close(o);
}

TEST(audio_packet_frames_follow_the_toc)
{
    const uint8_t celt20[] = { 0xF8, 0, 0 };
    const uint8_t silk60x2[] = { 0x19, 0, 0 };
    const uint8_t code3[] = { 0x7B, 0x03, 0 };
    CHECK_EQ(rl_opus_packet_frames(celt20, sizeof celt20, 48000), 960);
    CHECK_EQ(rl_opus_packet_frames(silk60x2, sizeof silk60x2, 48000), 2880 * 2);
    CHECK_EQ(rl_opus_packet_frames(celt20, sizeof celt20, 24000), 480);
    CHECK_EQ(rl_opus_packet_frames(code3, sizeof code3, 48000), 3 * 960);
    CHECK_EQ(rl_opus_packet_frames(celt20, 0, 48000), (unsigned long long)(int64_t)RL_OPUS_BAD_ARG);
}

TEST(audio_stub_decoder_returns_silence)
{
    rl_opus_set_backend(rl_opus_stub_backend());
    CHECK(!rl_opus_available());
    rl_opus *d = rl_opus_open(48000, 2, 0, 0, NULL);
    CHECK(d != NULL);
    const uint8_t pkt[] = { 0xF8, 1, 2, 3 };
    int16_t pcm[2 * 960];
    for (int i = 0; i < 2 * 960; i++)
        pcm[i] = 7;
    CHECK_EQ(rl_opus_decode(d, pkt, sizeof pkt, pcm, 960), 960);
    CHECK_EQ(pcm[0] | pcm[1919], 0);
    CHECK_EQ((int64_t)rl_opus_decode(d, pkt, sizeof pkt, pcm, 480), (unsigned long long)(int64_t)RL_OPUS_BUFFER_TOO_SMALL);
    rl_opus_close(d);
    rl_opus_set_backend(NULL);
}

static rl_audio_out *hang_open(uint32_t rate, uint32_t channels)
{
    (void)rate;
    (void)channels;
    for (;;)
        sleep_ms(1000);
}

static const rl_audio_backend g_hang = { .name = "hang", .open = hang_open };

TEST(audio_open_survives_a_backend_that_never_returns)
{
    setenv("RELIFT_AUDIO_OPEN_MS", "200", 1);
    rl_audio_set_backend(&g_hang);
    uint64_t t0 = rl_clock_ns();
    rl_audio_out *o = rl_audio_open(48000, 2);
    uint64_t took = rl_clock_ns() - t0;
    CHECK(o != NULL);
    CHECK(o->b != &g_hang);
    CHECK(took < 5000000000ull);
    int16_t pcm[2 * 480] = { 0 };
    rl_audio_write(o, pcm, 480);
    CHECK_EQ(rl_audio_queued(o), 480);
    rl_audio_close(o);
}

static _Atomic uint64_t g_fake_frames, g_fake_pauses, g_fake_closed;

/** Waits up to 10 s for a counter the open helper thread sets; the helper's
 * wake-up after the backend's 500 ms open has no bound on a loaded host. */
static uint64_t wait_for(_Atomic uint64_t *counter, uint64_t want)
{
    for (int i = 0; i < 1000 && *counter < want; i++)
        sleep_ms(10);
    return *counter;
}

static rl_audio_out *slow_open(uint32_t rate, uint32_t channels)
{
    (void)rate;
    (void)channels;
    sleep_ms(500);
    rl_audio_out *o = calloc(1, sizeof *o);
    return o;
}

static void slow_close(rl_audio_out *o)
{
    g_fake_closed++;
    free(o);
}

static void slow_write(rl_audio_out *o, const int16_t *pcm, uint32_t frames)
{
    (void)o;
    (void)pcm;
    g_fake_frames += frames;
}

static uint32_t slow_queued(rl_audio_out *o)
{
    (void)o;
    return 0;
}

static void slow_pause(rl_audio_out *o, bool paused)
{
    (void)o;
    (void)paused;
    g_fake_pauses++;
}

static const rl_audio_backend g_slow = {
    .name = "slow",
    .open = slow_open,
    .close = slow_close,
    .write = slow_write,
    .queued = slow_queued,
    .pause = slow_pause,
};

static rl_audio_out *strict_failed_open(uint32_t rate, uint32_t channels)
{
    (void)rate;
    (void)channels;
    return NULL;
}

TEST(audio_strict_rejects_null_output)
{
    rl_audio_set_backend(rl_audio_null_backend());
    CHECK(!rl_audio_open_strict(48000, 2));
}

TEST(audio_strict_rejects_fallback_after_device_failure)
{
    static const rl_audio_backend failed = { .name = "failed", .open = strict_failed_open };
    rl_audio_set_backend(&failed);
    CHECK(!rl_audio_open_strict(48000, 2));
}

TEST(audio_strict_rejects_late_output_and_closes_it)
{
    setenv("RELIFT_AUDIO_OPEN_MS", "100", 1);
    rl_audio_set_backend(&g_slow);
    CHECK(!rl_audio_open_strict(48000, 2));
    CHECK_EQ(wait_for(&g_fake_closed, 1), 1);
    CHECK_EQ(g_fake_frames, 0);
}

TEST(audio_strict_keeps_timely_output_on_the_shared_path)
{
    setenv("RELIFT_AUDIO_OPEN_MS", "3000", 1);
    rl_audio_set_backend(&g_slow);
    rl_audio_out *out = rl_audio_open_strict(48000, 2);
    CHECK(out);
    int16_t samples[32] = {0};
    rl_audio_write(out, samples, 16);
    CHECK_EQ(g_fake_frames, 16);
    rl_audio_close(out);
    CHECK_EQ(g_fake_closed, 1);
}

TEST(audio_late_open_switches_the_stream_to_the_host_backend)
{
    setenv("RELIFT_AUDIO_OPEN_MS", "200", 1);
    rl_audio_set_backend(&g_slow);
    rl_audio_out *o = rl_audio_open(48000, 2);
    CHECK(o != NULL);
    int16_t pcm[2 * 480] = { 0 };
    rl_audio_pause(o, false);
    rl_audio_write(o, pcm, 480);
    CHECK_EQ(g_fake_frames, 0);
    CHECK_EQ(rl_audio_queued(o) > 0, 1);
    CHECK_EQ(wait_for(&g_fake_pauses, 1), 1);
    rl_audio_write(o, pcm, 480);
    CHECK_EQ(g_fake_frames, 480);
    CHECK_EQ(rl_audio_queued(o) > 0 && rl_audio_queued(o) <= 480, 1);
    rl_audio_close(o);
    CHECK_EQ(g_fake_closed, 1);
}

TEST(audio_late_open_after_close_is_closed_by_the_helper)
{
    setenv("RELIFT_AUDIO_OPEN_MS", "100", 1);
    rl_audio_set_backend(&g_slow);
    rl_audio_out *o = rl_audio_open(48000, 2);
    CHECK(o != NULL);
    rl_audio_close(o);
    CHECK_EQ(wait_for(&g_fake_closed, 1), 1);
    CHECK_EQ(g_fake_frames, 0);
}

TEST(audio_lead_is_not_seen_by_the_guest)
{
    CHECK_EQ(rl_audio_lead_visible(2704, 1264), 1440);
    CHECK_EQ(rl_audio_lead_visible(1264, 1264), 0);
    CHECK_EQ(rl_audio_lead_visible(700, 1264), 0);
    CHECK_EQ(rl_audio_lead_visible(0, 1264), 0);
    CHECK_EQ(rl_audio_lead_visible(1440, 0), 1440);
}

TEST(audio_clock_plays_between_device_pulls)
{
    rl_audio_clock c = { .rate = 48000, .device = 2048 };
    rl_audio_clock_run(&c, true, 0, 1000000000ull);
    CHECK_EQ(rl_audio_clock_played(&c, 2048, 1000000000ull), 0);
    CHECK_EQ(rl_audio_clock_played(&c, 2048, 1010000000ull), 480);
    CHECK_EQ(rl_audio_clock_played(&c, 2048, 1020000000ull), 960);
    CHECK_EQ(rl_audio_clock_played(&c, 2048, 1060000000ull), 2048);
    CHECK_EQ(rl_audio_clock_played(&c, 6144, 1061000000ull), 4096);
    rl_audio_clock_run(&c, false, 6144, 1062000000ull);
    CHECK_EQ(rl_audio_clock_played(&c, 6144, 1100000000ull), 4144);
    rl_audio_clock_run(&c, true, 6144, 1100000000ull);
    CHECK_EQ(rl_audio_clock_played(&c, 6144, 1100021000ull), 4145);
}

typedef struct drift_run {
    uint32_t underruns;
    double min_held, max_held, ratio;
} drift_run;

/**
 * A guest writes 5 ms of frames on the system clock; a device off by ppm takes
 * device frames a pull at the steered ratio and is seen up to 1 ms late.
 */
static drift_run run_drift(double ppm, uint32_t device, uint32_t seconds)
{
    rl_audio_drift d = { .rate = 48000 };
    drift_run r = { 0, 1e18, 0, 1.0 };
    double held = device + 240, asked = 0, ratio = 1.0, next_pull = 0;
    double pull_ns = device * 1e9 / (48000.0 * (1.0 + ppm / 1e6));
    uint64_t end = (uint64_t)seconds * 1000000000ull;
    uint32_t seed = 12345;
    for (uint64_t now = 0; now < end;) {
        if (next_pull <= (double)now) {
            seed = seed * 1664525u + 1013904223u;
            ratio = rl_audio_drift_ratio(&d, (uint64_t)asked, (uint64_t)next_pull + (seed >> 12) % 1000000u);
            double need = device * ratio;
            asked += need;
            if (held < need) {
                r.underruns++;
                held = 0;
            } else {
                held -= need;
            }
            if (now >= 60000000000ull && held < r.min_held)
                r.min_held = held;
            next_pull += pull_ns;
            continue;
        }
        held += 240;
        if (now >= 60000000000ull && held > r.max_held)
            r.max_held = held;
        now += 5000000;
    }
    r.ratio = ratio;
    return r;
}

TEST(audio_drift_holds_the_queue_for_an_hour)
{
    static const double ppm[] = { 300, -300, 0 };
    static const uint32_t device[] = { 960, 1024, 2048, 4096 };
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 4; k++) {
            drift_run r = run_drift(ppm[i], device[k], 3600);
            CHECK_EQ(r.underruns, 0);
            CHECK(r.min_held > 60);
            CHECK(r.max_held < device[k] + 240 + 480);
            CHECK(r.ratio > 1.0 - ppm[i] / 1e6 - 20e-6 && r.ratio < 1.0 - ppm[i] / 1e6 + 20e-6);
        }
}

TEST(audio_drift_leaves_out_a_pause)
{
    rl_audio_drift d = { .rate = 48000 };
    uint64_t asked = 0, now = 0;
    for (int i = 0; i < 2000; i++, now += 20000000, asked += 960)
        rl_audio_drift_ratio(&d, asked, now);
    CHECK_EQ(rl_audio_drift_ratio(&d, asked, now), 1.0);
    rl_audio_drift_pause(&d);
    now += 100000000;
    for (int i = 0; i < 2000; i++, now += 20000000, asked += 960)
        rl_audio_drift_ratio(&d, asked, now);
    CHECK_EQ(rl_audio_drift_ratio(&d, asked, now), 1.0);
}

TEST(audio_drift_stays_within_its_bound)
{
    drift_run r = run_drift(16000, 2048, 120);
    CHECK_EQ(r.ratio, 1.0 - RL_AUDIO_DRIFT_BOUND);
    CHECK(r.underruns > 0);
    r = run_drift(-16000, 2048, 120);
    CHECK_EQ(r.ratio, 1.0 + RL_AUDIO_DRIFT_BOUND);
}

TEST(audio_volume_and_background_mute_scale_what_the_host_gets)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_audio_set_focus(true);
    CHECK(rl_audio_gain() == 1.0f);
    CHECK_EQ(rl_settings_set("audio.volume", "50"), RL_SETTING_OK);
    CHECK(rl_audio_gain() == 0.5f);
    rl_audio_set_focus(false);
    CHECK(rl_audio_gain() == 0.0f);
    CHECK_EQ(rl_settings_set("audio.mute_background", "false"), RL_SETTING_OK);
    CHECK(rl_audio_gain() == 0.5f);
    rl_audio_set_focus(true);
    int16_t in[4] = { 1000, -1000, 32767, -32768 }, out[4];
    rl_audio_scale(in, out, 4, 0.5f);
    CHECK(out[0] == 500 && out[1] == -500 && out[2] == 16384 && out[3] == -16384);
    rl_audio_scale(in, out, 4, 0.0f);
    CHECK(out[0] == 0 && out[3] == 0);
    rl_settings_reset();
}
static void pull_device(int stall_ms, int second, int ppm)
{
    rl_audio_recovery recovery = { 0 };
    rl_audio_drift drift = { .rate = 44100 }, control = drift;
    uint64_t asked = 0;
    double phase = 0, baseline = 0, ratio = 1;
    int stopped = 0, extra = 0;
    for (int i = 0; i < 4500; i++) {
        if (i == 700 || (second && i == second))
            stopped += stall_ms;
        double sec = i * 1024.0 / (44100.0 * (1.0 + ppm * 1e-6)) + stopped * 0.001;
        uint64_t now = (uint64_t)(sec * 1e9);
        uint32_t held = (uint32_t)(4000 + (uint64_t)(sec * 44100) - asked);
        CHECK(held >= 1024 && held < 60000);
        if (i == 699)
            baseline = held;
        double learned = drift.learned;
        phase += ratio * 1024;
        uint32_t request = (uint32_t)phase;
        phase -= request;
        ratio = rl_audio_pull_ratio(&recovery, &drift, asked, now, held, request);
        if (!stopped)
            CHECK(ratio == rl_audio_drift_ratio(&control, asked, now));
        if (recovery.active) {
            CHECK(drift.learned == learned);
            CHECK(ratio > drift.ratio && ratio <= drift.ratio + 0.01);
            extra++;
        }
        if (stopped)
            CHECK(held + 180 >= baseline);
        if (i == 700 + stopped * 5 + 300 && stopped)
            CHECK(!recovery.active && held <= baseline + 180);
        asked += request;
    }
    CHECK((extra != 0) == (stall_ms != 0));
}

TEST(audio_device_backlog)
{
    pull_device(0, 0, 0);
    pull_device(200, 0, 0);
    pull_device(250, 0, 0);
    pull_device(500, 0, 0);
    pull_device(200, 701, 0);
    pull_device(200, 950, 0);
    pull_device(200, 0, 300);
    pull_device(200, 0, -300);
}

TEST(audio_device_gap_requires_visible_backlog)
{
    rl_audio_recovery recovery = { 0 };
    rl_audio_drift drift = { .rate = 48000 }, control = drift;
    uint64_t now = 0;
    for (unsigned i = 0; i < 2000; i++) {
        if (i == 400 || i == 1300)
            now += 250000000;
        if (i == 1300) {
            rl_audio_drift_pause(&drift);
            rl_audio_drift_pause(&control);
        }
        uint32_t held = i == 600 || i >= 1300 ? 18000 : 4000;
        uint64_t asked = (uint64_t)i * 480;
        double ratio = rl_audio_pull_ratio(&recovery, &drift, asked, now, held, 480);
        CHECK(!recovery.active && ratio == rl_audio_drift_ratio(&control, asked, now));
        now += i % 2 ? 13000000 : 7000000;
    }
}

static void target_writer(uint32_t before, uint32_t after, uint32_t gap_at)
{
    rl_audio_recovery recovery = { 0 };
    rl_audio_drift drift = { .rate = 48000 };
    unsigned fast = 0;
    uint64_t asked = 0;
    for (uint32_t i = 0; i < 1500; i++) {
        uint64_t now = (uint64_t)i * 10000000 + (i >= gap_at ? 200000000 : 0);
        uint32_t held = i < gap_at ? before : after;
        double ratio = rl_audio_pull_ratio(&recovery, &drift, asked, now, held, 480);
        if (recovery.active)
            fast++;
        asked += (uint32_t)(480 * ratio + 0.5);
    }
    if (gap_at < 100)
        CHECK(fast == 0);
    else
        CHECK(fast > 0 && fast <= 400);
    CHECK(!recovery.active && recovery.baseline == after);
}

TEST(audio_device_refill_stops_recovery)
{
    target_writer(960, 4800, 500);
    target_writer(2400, 9600, 500);
}

TEST(audio_device_starting_empty_is_not_a_backlog)
{
    target_writer(64, 4800, 1);
}
