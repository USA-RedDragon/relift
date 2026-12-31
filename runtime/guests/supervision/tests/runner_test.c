/** @file runner_test.c
 * @brief Run the native LCD path against a synthetic monotonic clock and display.
 */
#include "core.h"
#include "runner.h"
#include "pacing_test.h"
#include <relift/audio.h>
#include <relift/frame.h>

static uint64_t wall_ns;

static inline uint64_t read_clock(void) { return wall_ns; }
static inline void wait_ns(uint64_t ns) { wall_ns += ns; }

static bool resumed, primed;

static void resume(rl_audio_out *out, bool paused)
{
    if (!paused) {
        resumed = true;
        primed = !rl_pacing_audio_drained(out, 44100u / 20u - 1u);
    }
    rl_audio_pause(out, paused);
}

#define rl_audio_pause resume
#define rl_clock_ns read_clock
#define rl_sleep_ns wait_ns
#include "../run/svmain.c"
#undef rl_sleep_ns
#undef rl_audio_pause
#undef rl_clock_ns

static uint8_t rom[SV_BANK_SIZE];
static const rl_sv_program program = {.rom = rom, .rom_len = sizeof rom};
static rl_window window;

static void boot_runner(bool live, bool sound)
{
    memset(&H, 0, sizeof H);
    H.p = &program;
    H.want_audio = sound;
    H.win = live ? &window : NULL;
    wall_ns = 1000000000;
    CHECK_EQ(start(&H), 0);
}

static void end_runner(void)
{
    sv_cpu_free(&H.cpu);
    free(H.code);
    free(H.mem);
}

TEST(sv_window_follows_elapsed_clocks_through_resize_and_pause)
{
    boot_runner(true, false);
    uint64_t t = 2 * sv_field_clocks(&H.m);
    catch_up(&H, t);
    CHECK_EQ(H.frames, 1);
    CHECK_EQ(read_clock(), 1019680000);
    sv_write(&H.m, 0x2000, 128, t);
    sv_write(&H.m, 0x2001, 100, t);
    wait_ns(6000000);
    t += 2 * sv_field_clocks(&H.m);
    catch_up(&H, t);
    CHECK_EQ(H.frames, 2);
    CHECK_EQ(wall_ns, 1029580000);
    wall_ns += 5000000000ull;
    catch_up(&H, t + 2 * sv_field_clocks(&H.m));
    CHECK_EQ(wall_ns, 6039480000ull);
    end_runner();
}

TEST(sv_window_keeps_pcm_and_lcd_in_phase)
{
    boot_runner(true, false);
    pacing_test_sink sink = pacing_test_start(44100, 0);
    for (uint64_t i = 1; i <= PACING_TEST_FRAMES; i++) {
        uint64_t before = wall_ns;
        catch_up(&H, (2 * i - 1) * 39360);
        catch_up(&H, 2 * i * 39360);
        pacing_test_frame(&sink, wall_ns - before, i * 19680000);
        CHECK_EQ(H.frames, i);
        CHECK_EQ(H.m.snd.frames, (i * 78720 * 44100 + 3999999) / 4000000);
    }
    CHECK_EQ(H.m.snd.dropped, 0);
    CHECK_EQ(sink.wrong_deadlines, 0);
    CHECK_EQ(sink.drops, 0);
    CHECK_EQ(sink.underruns, 0);
    CHECK_EQ(wall_ns, 1000000000ull + PACING_TEST_FRAMES * 19680000ull);
    end_runner();
}

TEST(sv_fields_track_the_guest_on_slow_and_fast_displays)
{
    static const unsigned refresh[] = {60, 120, 144};
    for (unsigned i = 0; i < sizeof refresh / sizeof refresh[0]; i++) {
        boot_runner(true, false);
        uint64_t start_ns = wall_ns;
        uint64_t period = 1000000000u / refresh[i];
        uint64_t field = sv_field_clocks(&H.m);
        for (unsigned j = 1; j <= 200; j++) {
            catch_up(&H, j * field);
            CHECK_EQ(H.frames, j / 2);
            uint64_t due = start_ns + j * field * 250u;
            CHECK(wall_ns >= due && wall_ns < due + period);
            if (j % 2 == 0)
                wait_ns(period - (wall_ns - start_ns) % period);
        }
        end_runner();
    }
}

TEST(sv_headless_has_no_player_wait)
{
    boot_runner(false, false);
    catch_up(&H, 2 * sv_field_clocks(&H.m));
    CHECK_EQ(H.frames, 1);
    CHECK_EQ(wall_ns, 1000000000);
    end_runner();
}

TEST(sv_audio_starts_with_pcm_queued_after_window_startup)
{
    rl_audio_set_backend(rl_audio_null_backend());
    resumed = primed = false;
    boot_runner(true, true);
    CHECK(!resumed);
    for (uint64_t t = POLL_CLOCKS; t < 336000; t += POLL_CLOCKS) {
        catch_up(&H, t);
        CHECK(!resumed);
    }
    catch_up(&H, 83u * POLL_CLOCKS);
    CHECK(resumed && primed);
    CHECK_EQ(wall_ns, 1084992000);
    rl_audio_close(H.audio);
    rl_audio_set_backend(NULL);
    end_runner();
}

/** @brief A pull device can be a full 1024-sample read ahead of the playback cursor. */
static uint64_t started_ns, written, presented[64];
static unsigned pictures, dry;

static uint32_t remaining(rl_audio_out *out)
{
    (void)out;
    uint64_t played = started_ns ? pacing_test_played(wall_ns - started_ns, 0, AUDIO_RATE) : 0;
    return pacing_test_queued(written, played);
}

static void submit(rl_audio_out *out, const int16_t *pcm, uint32_t frames)
{
    (void)pcm;
    if (started_ns) {
        uint32_t available = remaining(out);
        for (unsigned ahead = 1; ahead <= 1024; ahead++)
            if (available <= ahead)
                dry++;
    }
    written += frames;
}

static void start_device(rl_audio_out *out, bool paused)
{
    (void)out;
    if (!paused)
        started_ns = wall_ns;
}

static void stall(rl_window *w, const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    (void)w;
    (void)pixels;
    (void)width;
    (void)height;
    (void)sw;
    (void)sh;
    if (pictures == 11 || pictures == 39)
        wait_ns(60000000);
    presented[pictures++] = wall_ns;
}

TEST(sv_stalled_present_recovers_without_dry_audio_or_a_picture_burst)
{
    static const rl_audio_backend sound = {.write = submit, .pause = start_device, .queued = remaining};
    static const rl_window_backend screen = {.present_rgb = stall};
    rl_audio_out out = {.b = &sound};
    boot_runner(true, false);
    H.audio = &out;
    window.b = &screen;
    written = started_ns = pictures = dry = 0;
    uint64_t cycles = 0;
    while (pictures < 64) {
        cycles += POLL_CLOCKS;
        catch_up(&H, cycles);
    }
    CHECK_EQ(dry, 0);
    CHECK_EQ(pictures, 64);
    CHECK_EQ(written, (cycles * AUDIO_RATE + SV_CLOCK_HZ - 1) / SV_CLOCK_HZ);
    CHECK_EQ(H.m.snd.dropped, 0);
    CHECK_EQ(wall_ns, 1000000000ull + cycles * 250u);
    for (unsigned i = 2; i < pictures; i++)
        CHECK(presented[i] - presented[i - 2] >= 20000000);
    CHECK_EQ(started_ns, 1084992000);
    window.b = NULL;
    end_runner();
}

TEST(sv_recovery_budget_includes_100_ms_but_not_a_longer_pause)
{
    for (uint64_t extra = 0; extra <= 1; extra++) {
        boot_runner(true, false);
        uint64_t field = sv_field_clocks(&H.m);
        catch_up(&H, 2 * field);
        wait_ns(100000000 + extra);
        uint64_t before = wall_ns;
        catch_up(&H, 3 * field);
        CHECK_EQ(wall_ns - before, extra ? field * 250u : 0);
        end_runner();
    }
}

TEST(sv_one_frame_notification_per_pair)
{
    boot_runner(true, false);
    uint64_t first = rl_frame_count();
    catch_up(&H, sv_field_clocks(&H.m));
    CHECK_EQ(rl_frame_count(), first);
    catch_up(&H, 2 * sv_field_clocks(&H.m));
    CHECK_EQ(rl_frame_count(), first + 1);
    end_runner();
}

TEST(sv_scripted_buttons_reach_the_joypad_on_the_requested_frame)
{
    boot_runner(false, false);
    CHECK(rl_ports_declare(sv_ports, sv_ports_count));
    CHECK(rl_ports_set_script("1+1:pad.a,2+1:pad.b"));
    uint64_t period = 2 * sv_field_clocks(&H.m);
    catch_up(&H, period);
    CHECK_EQ(sv_read(&H.m, 0x2020, period), (uint8_t)~SV_PAD_A);
    catch_up(&H, 2 * period);
    CHECK_EQ(sv_read(&H.m, 0x2020, 2 * period), (uint8_t)~SV_PAD_B);
    catch_up(&H, 3 * period);
    CHECK_EQ(sv_read(&H.m, 0x2020, 3 * period), 0xFF);
    CHECK(rl_ports_set_script(""));
    rl_ports_reset();
    end_runner();
}
