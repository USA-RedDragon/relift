/**
 * @file test_pad_audio.c
 * @brief The controller's sound output and haptics: classes and their routes from settings, the delay line, the
 * voice coils' signal, and the pad stream the backend is given (volume, sync, channels).
 */
#include "runner.h"

#include <relift/pad_audio.h>
#include <relift/settings.h>

#include <stdlib.h>

static const rl_sound_class g_classes[] = { { "pad.voice", "voice" }, { "pad.ui", "ui" } };
static const char *const g_route_choices[] = { "tv", "controller", "both" };
static const rl_setting_def g_defs[] = {
    { .key = "pad.voice", .type = RL_SETTING_ENUM, .choices = g_route_choices, .nchoices = 3 },
    { .key = "pad.ui", .type = RL_SETTING_ENUM, .choices = g_route_choices, .nchoices = 3 },
};

static uint32_t g_asked;

static int32_t classify(void *user, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format, uint32_t *id)
{
    (void)user;
    (void)read;
    (void)size;
    (void)format;
    g_asked++;
    *id = (uint32_t)addr;
    return addr == 0x1000 ? 0 : addr == 0x2000 ? 1 : -1;
}

static void declare(void)
{
    rl_pad_audio_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_settings_declare(g_defs, 2);
}

TEST(classes_route_from_their_settings)
{
    declare();
    CHECK(!rl_pad_audio_wanted());
    CHECK_EQ(rl_pad_audio_classify(0, NULL, 0x1000, 16, 2), -1);
    CHECK_EQ(rl_pad_audio_classes(g_classes, 2, classify, NULL, -1), 0);
    CHECK(rl_pad_audio_wanted());
    CHECK_EQ(rl_pad_audio_classify(3, NULL, 0x1000, 16, 2), 0);
    CHECK_EQ(rl_pad_audio_classify(3, NULL, 0x2000, 16, 2), 1);
    CHECK_EQ(rl_pad_audio_classify(3, NULL, 0x3000, 16, 2), -1);
    CHECK_EQ(g_asked, 3u);
    CHECK_EQ(rl_pad_audio_route(0), RL_PAD_ROUTE_TV);
    CHECK_EQ(rl_settings_set("pad.voice", "controller"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("pad.ui", "both"), RL_SETTING_OK);
    CHECK_EQ(rl_pad_audio_route(0), RL_PAD_ROUTE_PAD);
    CHECK_EQ(rl_pad_audio_route(1), RL_PAD_ROUTE_BOTH);
    CHECK_EQ(rl_pad_audio_route(-1), RL_PAD_ROUTE_TV);
    CHECK_EQ(rl_pad_audio_route(7), RL_PAD_ROUTE_TV);
    CHECK_EQ(rl_pad_audio_classes(g_classes, 2, NULL, NULL, -1), -1);
    rl_pad_audio_reset();
}

TEST(a_delay_line_lags_by_frames_and_starts_silent)
{
    rl_delay d = { 0 };
    rl_delay_set(&d, 3, 2);
    int16_t in[2 * 5], out[2 * 5];
    for (int i = 0; i < 5; i++)
        in[2 * i] = (int16_t)(i + 1), in[2 * i + 1] = (int16_t)-(i + 1);
    rl_delay_run(&d, in, out, 5);
    CHECK(out[0] == 0 && out[2] == 0 && out[4] == 0);
    CHECK(out[6] == 1 && out[7] == -1 && out[8] == 2 && out[9] == -2);
    rl_delay_set(&d, 0, 2);
    rl_delay_run(&d, in, out, 5);
    CHECK(out[0] == 1 && out[8] == 5);
    rl_delay_free(&d);
}

TEST(a_haptic_band_renders_its_frequency_and_amplitude)
{
    rl_haptic h = { 1.0f, 100.0f, 0.0f, 320.0f };
    rl_haptic_phase ph = { 0, 0 };
    int16_t out[4800];
    rl_haptic_render(&ph, &h, 1.0f, 48000, out, 4800);
    int peak = 0, crossings = 0;
    for (int i = 0; i < 4800; i++) {
        int a = out[i] < 0 ? -out[i] : out[i];
        if (a > peak)
            peak = a;
        if (i && (out[i - 1] < 0) != (out[i] < 0))
            crossings++;
    }
    CHECK(peak > 16000 && peak <= 16384);
    CHECK(crossings >= 19 && crossings <= 21);
    rl_haptic quiet = { 0, 100.0f, 0, 320.0f };
    rl_haptic_render(&ph, &quiet, 1.0f, 48000, out, 64);
    for (int i = 0; i < 64; i++)
        CHECK_EQ(out[i], 0);
    rl_haptic_render(&ph, &h, 0.5f, 48000, out, 4800);
    peak = 0;
    for (int i = 0; i < 4800; i++)
        peak = out[i] > peak ? out[i] : peak;
    CHECK(peak > 8000 && peak < 8200);
}

typedef struct fake_out {
    uint32_t channels, frames;
    int16_t *pcm;
    uint32_t opened, volume_calls;
    float volume;
    uint32_t rumbles;
    float low, high;
} fake_out;

static fake_out g_fake;
static uint32_t g_fake_channels = 4;

static rl_pad_out *fake_open(uint32_t rate, const char *device, uint32_t *channels)
{
    (void)rate;
    (void)device;
    g_fake.opened++;
    *channels = g_fake_channels;
    g_fake.channels = g_fake_channels;
    return (rl_pad_out *)&g_fake;
}

static void fake_close(rl_pad_out *o) { (void)o; }

static void fake_write(rl_pad_out *o, const int16_t *pcm, uint32_t frames)
{
    (void)o;
    free(g_fake.pcm);
    g_fake.pcm = malloc((size_t)frames * g_fake.channels * sizeof *pcm);
    for (size_t i = 0; i < (size_t)frames * g_fake.channels; i++)
        g_fake.pcm[i] = pcm[i];
    g_fake.frames = frames;
}

static uint32_t fake_queued(rl_pad_out *o) { (void)o; return 0; }

static void fake_speaker(float volume)
{
    g_fake.volume_calls++;
    g_fake.volume = volume;
}

static void fake_rumble(uint32_t player, float low, float high)
{
    (void)player;
    g_fake.rumbles++;
    g_fake.low = low;
    g_fake.high = high;
}

static const rl_pad_audio_backend g_backend = { "fake", fake_open, fake_close, fake_write, fake_queued };
static const rl_pad_hw g_hw = { .rumble = fake_rumble, .speaker = fake_speaker };

TEST(the_pad_stream_has_volume_sync_and_coil_channels)
{
    declare();
    memset(&g_fake, 0, sizeof g_fake);
    g_fake_channels = 4;
    rl_pad_audio_set_backend(&g_backend);
    rl_pad_hw_set(&g_hw);
    int16_t in[2 * 8];
    for (int i = 0; i < 8; i++)
        in[2 * i] = 1000, in[2 * i + 1] = -1000;
    rl_pad_audio_write(in, 8, 48000);
    CHECK_EQ(g_fake.opened, 0u);
    CHECK(!rl_pad_audio_active());
    CHECK_EQ(rl_pad_audio_classes(g_classes, 2, classify, NULL, -1), 0);
    CHECK_EQ(rl_settings_set("audio.pad_volume", "50"), RL_SETTING_OK);
    rl_pad_audio_write(in, 8, 48000);
    CHECK_EQ(g_fake.opened, 1u);
    CHECK(rl_pad_audio_active());
    CHECK_EQ(g_fake.frames, 8u);
    CHECK(g_fake.pcm[0] == 500 && g_fake.pcm[1] == -500);
    CHECK(g_fake.pcm[2] == 0 && g_fake.pcm[3] == 0);
    CHECK(g_fake.volume == 1.0f);
    rl_haptic h = { 1.0f, 200.0f, 0.0f, 320.0f }, none = { 0 };
    rl_pad_haptics(0, 0, &h);
    rl_pad_haptics(0, 1, &none);
    CHECK_EQ(g_fake.rumbles, 0u);
    rl_pad_audio_write(in, 8, 48000);
    int coil = 0;
    for (int i = 0; i < 8; i++)
        coil |= g_fake.pcm[4 * i + 2] != 0;
    CHECK(coil);
    for (int i = 0; i < 8; i++)
        CHECK_EQ(g_fake.pcm[4 * i + 3], 0);
    CHECK_EQ(rl_settings_set("audio.pad_sync", "5"), RL_SETTING_OK);
    CHECK_EQ(rl_pad_audio_tv_delay(), 0u);
    rl_pad_audio_write(in, 8, 48000);
    CHECK(g_fake.pcm[0] == 0);
    CHECK_EQ(rl_settings_set("audio.pad_sync", "-20"), RL_SETTING_OK);
    CHECK_EQ(rl_pad_audio_tv_delay(), 20u);
    free(g_fake.pcm);
    rl_pad_audio_reset();
}

TEST(a_pad_without_coils_keeps_its_motors)
{
    declare();
    memset(&g_fake, 0, sizeof g_fake);
    g_fake_channels = 2;
    rl_pad_audio_set_backend(&g_backend);
    rl_pad_hw_set(&g_hw);
    rl_haptic h = { 0.5f, 160.0f, 0.25f, 320.0f };
    rl_pad_haptics(0, 0, &h);
    CHECK_EQ(g_fake.rumbles, 1u);
    CHECK(g_fake.low == 0.5f && g_fake.high == 0.25f);
    CHECK_EQ(rl_settings_set("input.rumble_strength", "200"), RL_SETTING_OK);
    rl_pad_haptics(0, 0, &h);
    CHECK(g_fake.low == 1.0f && g_fake.high == 0.5f);
    rl_haptic got = rl_pad_haptics_get(0, 0);
    CHECK(got.low_amp == 0.5f && got.high_freq == 320.0f);
    rl_pad_audio_reset();
}
