/**
 * @file test_dlss.c
 * @brief Record the actual NGX creation parameters and feature lifetime without an NVIDIA driver.
 */
#include "runner.h"
#include "dlss_internal.h"

#include <relift/settings.h>

struct ngx_handle {
    unsigned releases;
};

typedef struct recorder {
    ngx_params params;
    ngx_handle handle;
    unsigned hints[6], writes, creates, evaluations;
    int quality, reset;
} recorder;

static void number(ngx_params *p, const char *name, unsigned value)
{
    recorder *r = (recorder *)p;
    static const char *const keys[] = {
        "DLSS.Hint.Render.Preset.Performance", "DLSS.Hint.Render.Preset.Balanced",
        "DLSS.Hint.Render.Preset.Quality", "DLSS.Hint.Render.Preset.UltraPerformance",
        "DLSS.Hint.Render.Preset.UltraQuality", "DLSS.Hint.Render.Preset.DLAA",
    };
    for (unsigned i = 0; i < 6; ++i)
        if (!strcmp(name, keys[i])) {
            r->hints[i] = value;
            r->writes |= 1u << i;
        }
}

static void integer(ngx_params *p, const char *name, int value)
{
    recorder *r = (recorder *)p;
    if (!strcmp(name, "PerfQualityValue"))
        r->quality = value;
    if (!strcmp(name, "Reset"))
        r->reset = value;
}

static void scalar(ngx_params *p, const char *key, float value)
{
    (void)p;
    (void)key;
    (void)value;
}

static void pointer(ngx_params *p, const char *key, void *value)
{
    (void)p;
    (void)key;
    (void)value;
}

static uint32_t create(uint64_t device, uint64_t cmd, int32_t feature, ngx_params *p, ngx_handle **out)
{
    recorder *r = (recorder *)p;
    if (!device || !cmd || feature != 1)
        return 0;
    *out = &r->handle;
    r->creates++;
    return 1;
}

static uint32_t evaluate(uint64_t cmd, const ngx_handle *feature, const ngx_params *p, void *callback)
{
    recorder *r = (recorder *)p;
    if (!cmd || feature != &r->handle || callback)
        return 0;
    r->evaluations++;
    return 1;
}

static uint32_t release(ngx_handle *h)
{
    h->releases++;
    return 1;
}

TEST(dlss_sends_six_hints_and_waits_for_retirement_on_live_change)
{
    void *table[] = { [1] = (void *)scalar, [3] = (void *)number, [4] = (void *)integer, [7] = (void *)pointer };
    recorder r = { .params = { table }, .quality = -1 };
    rl_dlss d = { .params = &r.params, .device = 1, .f = { .create = create, .evaluate = evaluate, .release = release } };
    rl_upscale_image image = { .handle = 1, .image = 2 };
    rl_upscale_inputs in = { .color = image, .depth = image, .motion = image, .out = image,
                             .in = { 0, 0, 960, 540 }, .out_rect = { 0, 0, 1920, 1080 } };
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.dlss_model", "k"), RL_SETTING_OK);
    CHECK(rl_dlss_record(&d, 1, &in));
    CHECK_EQ(r.writes, 63u);
    CHECK_EQ(r.quality, 0);
    for (unsigned i = 0; i < 6; ++i)
        CHECK_EQ(r.hints[i], 11u);
    const rl_setting_def *def = rl_settings_def("picture.dlss_model");
    CHECK(def && def->audience == RL_AUDIENCE_PLAYER && def->page && !strcmp(def->page, "Graphics"));
    CHECK(def->choice_labels && def->choice_help && def->nchoices == 10);
    for (uint32_t i = 0; i < def->nchoices; ++i)
        CHECK(def->choice_help[i] && *def->choice_help[i]);
    CHECK_EQ(rl_setting_choice("picture.dlss_model", "j"), 7);
    CHECK_EQ(rl_settings_set("picture.dlss_model", "cnn"), RL_SETTING_OK);
    CHECK(!rl_dlss_record(&d, 1, &in));
    CHECK_EQ(r.handle.releases, 0u);
    rl_dlss_retire(&d);
    CHECK(rl_dlss_record(&d, 1, &in));
    CHECK_EQ(r.reset, 1);
    CHECK_EQ(r.handle.releases, 1u);
    CHECK_EQ(r.creates, 2u);
    CHECK_EQ(r.evaluations, 2u);
    for (unsigned i = 0; i < 6; ++i)
        CHECK_EQ(r.hints[i], 5u);
    rl_dlss_retire(&d);
    d.generation = rl_dlss_generation("libnvidia-ngx-dlss.so.310.9.16");
    CHECK_EQ(rl_settings_set("picture.dlss_model", "transformer"), RL_SETTING_OK);
    r.writes = 0;
    CHECK(rl_dlss_record(&d, 1, &in));
    CHECK_EQ(r.writes, 63u);
    const unsigned expected[] = { 13, 11, 11, 12, 11, 11 };
    CHECK(!memcmp(r.hints, expected, sizeof expected));
    CHECK(rl_dlss_record(&d, 1, &in));
    CHECK_EQ(r.creates, 3u);
    CHECK_EQ(r.reset, 0);
    rl_dlss_retire(&d);
    CHECK_EQ(rl_settings_set("picture.dlss_model", "default"), RL_SETTING_OK);
    CHECK(rl_dlss_record(&d, 1, &in));
    for (unsigned i = 0; i < 6; ++i)
        CHECK_EQ(r.hints[i], 0u);
}
