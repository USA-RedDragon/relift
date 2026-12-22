/**
 * @file test_hwprofile.c
 * @brief The hardware profile (relift/hwprofile.h): the tier and upscaler rules, the GPU facts, the settings' profile
 * layer and the profile file.
 */
#include "runner.h"

#include "../dlss.h"
#include "../hwprofile_int.h"
#include "../vendorup.h"

#include <relift/hwprofile.h>
#include <relift/post.h>
#include <relift/sceneup.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fresh(void)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
}

/** @brief A discrete NVIDIA card with mb of memory, matrix units and the DLSS file, on a PC with 32 GB of RAM. */
static rl_hw rtx(uint32_t mb, bool dlss)
{
    rl_hw h;
    memset(&h, 0, sizeof h);
    h.vendor_id = RL_HW_NVIDIA;
    h.vram_mb = mb;
    h.matrix = true;
    h.mesh = true;
    h.dlss_ready = dlss;
    h.ram_mb = 32768;
    h.threads = 16;
    return h;
}

TEST(hwprofile_tiers_follow_gpu_memory)
{
    static const struct {
        uint32_t mb;
        int tier;
    } cases[] = { { 2048, 1 }, { 4096, 1 }, { 4608, 1 }, { 6144, 2 }, { 8192, 3 }, { 10240, 3 },
                  { 11776, 3 }, { 12288, 4 }, { 16384, 5 }, { 24576, 5 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_hw h = rtx(cases[i].mb, true);
        CHECK_EQ(rl_hw_tier(&h), cases[i].tier);
    }
}

TEST(hwprofile_shared_memory_and_little_ram_lower_the_tier)
{
    rl_hw h = rtx(24576, true);
    h.shared_memory = true;
    CHECK_EQ(rl_hw_tier(&h), 1);
    h = rtx(16384, true);
    h.ram_mb = 8192;
    CHECK_EQ(rl_hw_tier(&h), 2);
    h.ram_mb = 0;
    CHECK_EQ(rl_hw_tier(&h), 5);
    h.vram_mb = 0;
    CHECK_EQ(rl_hw_tier(&h), 1);
}

static void check_sceneup_size(uint32_t fit_w, uint32_t fit_h,
                               uint32_t expected_w, uint32_t expected_h) {
  uint32_t w = 0, h = 0;
  CHECK(rl_sceneup_size(1280, 720, fit_w, fit_h, &w, &h));
  CHECK_EQ(w, expected_w);
  CHECK_EQ(h, expected_h);
}

TEST(hwprofile_high_tiers_use_fitted_scene_size_for_each_vendor) {
  static const struct {
    uint32_t vendor;
    uint32_t upscaler;
  } cases[] = {{RL_HW_AMD, RL_UPSCALE_FSR4},
               {RL_HW_NVIDIA, RL_UPSCALE_DLSS},
               {RL_HW_INTEL, RL_UPSCALE_XESS},
               {0x106b, RL_UPSCALE_AUTO}};
  static const uint32_t vram[] = {12288, 16384};
  static const char *const scales[] = {"2", "3", "4"};
  unsetenv("RELIFT_PROFILE");
  unsetenv("RELIFT_UPSCALE_SCALE");
  T_SCOPED_DIR(dir);
  CHECK(t_scoped_dir_make(&dir, "rl_fit_XXXXXX"));
  char file[PATH_MAX + 16];
  snprintf(file, sizeof file, "%s/profile.json", dir.path);
  setenv("RELIFT_PROFILE_FILE", file, 1);
  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    for (size_t t = 0; t < sizeof vram / sizeof vram[0]; t++) {
      fresh();
      rl_hw h = rtx(vram[t], cases[i].upscaler == RL_UPSCALE_DLSS);
      h.vendor_id = cases[i].vendor;
      h.fsr4_ready = cases[i].upscaler == RL_UPSCALE_FSR4;
      h.xess_ready = cases[i].upscaler == RL_UPSCALE_XESS;
      CHECK_EQ(rl_hw_tier(&h), (int)t + 4);
      rl_hwprofile_apply(&h);
      CHECK_EQ(rl_setting_enum("picture.upscaler"), cases[i].upscaler);
      check_sceneup_size(2560, 1440, 2560, 1440);
      check_sceneup_size(3840, 2160, 3840, 2160);
      uint32_t w, height;
      CHECK(!rl_sceneup_size(1280, 720, 1280, 720, &w, &height));
      for (size_t s = 0; s < sizeof scales / sizeof scales[0]; s++) {
        CHECK_EQ(rl_settings_set("picture.upscale_scale", scales[s]),
                 RL_SETTING_OK);
        rl_hwprofile_apply(&h);
        check_sceneup_size(3840, 2160, 1280 * ((uint32_t)s + 2),
                           720 * ((uint32_t)s + 2));
      }
    }
  }
  unsetenv("RELIFT_PROFILE_FILE");
  rl_settings_reset();
}

TEST(hwprofile_lower_tiers_keep_their_fixed_scale) {
  rl_hw_choice c;
  rl_hw h = rtx(4096, true);
  rl_hw_choose(&h, &c);
  CHECK_EQ(c.upscale_scale, 2);
  h.vram_mb = 6144;
  rl_hw_choose(&h, &c);
  CHECK_EQ(c.upscale_scale, 3);
  h.vram_mb = 8192;
  rl_hw_choose(&h, &c);
  CHECK_EQ(c.upscale_scale, 3);
}

TEST(hwprofile_uses_a_confirmed_fsr4_provider_even_without_fp8)
{
    rl_hw h = rtx(12288, false);
    h.vendor_id = RL_HW_AMD;
    h.fsr4_ready = true;
    rl_hw_choice c;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.upscaler, RL_UPSCALE_FSR4);
    CHECK(strstr(c.why, "FSR 4"));
}

TEST(hwprofile_vendor_choice_gets_a_scene_without_a_quality_setting)
{
    static const char *const choices[] = { "xess", "fsr4", "dlss" };
    for (size_t i = 0; i < sizeof choices / sizeof choices[0]; i++) {
        fresh();
        CHECK_EQ(rl_settings_set("picture.upscaler", choices[i]), RL_SETTING_OK);
        CHECK(rl_upscale_share() == rl_upscale_quality_share(RL_UPSCALE_QUALITY_QUALITY));
        CHECK_EQ(rl_settings_set("picture.upscale_quality", "performance"), RL_SETTING_OK);
        CHECK(rl_upscale_share() == 0.5f);
    }
    fresh();
    CHECK(rl_upscale_share() == 0.0f);
    rl_settings_reset();
}

TEST(hwprofile_xess_follows_dlss_and_fsr4_on_every_gpu)
{
    static const uint32_t vendors[] = { RL_HW_NVIDIA, RL_HW_AMD, RL_HW_INTEL, RL_HW_QUALCOMM };
    for (size_t i = 0; i < sizeof vendors / sizeof vendors[0]; i++) {
        rl_hw h = rtx(24576, false);
        h.vendor_id = vendors[i];
        h.shared_memory = i == 3;
        uint64_t before = rl_hw_fingerprint(&h);
        h.xess_ready = true;
        rl_hw_choice c;
        rl_hw_choose(&h, &c);
        CHECK_EQ(c.upscaler, RL_UPSCALE_XESS);
        CHECK_EQ(c.quality, h.shared_memory ? RL_UPSCALE_QUALITY_PERFORMANCE : RL_UPSCALE_QUALITY_QUALITY);
        CHECK(before != rl_hw_fingerprint(&h));
        if (h.vendor_id == RL_HW_AMD || h.vendor_id == RL_HW_NVIDIA) {
            h.fsr4_ready = h.vendor_id == RL_HW_AMD;
            h.dlss_ready = h.vendor_id == RL_HW_NVIDIA;
            rl_hw_choose(&h, &c);
            CHECK_EQ(c.upscaler, h.dlss_ready ? RL_UPSCALE_DLSS : RL_UPSCALE_FSR4);
        }
    }
}


TEST(hwprofile_native_aa_selects_the_stage_and_its_input_size)
{
    fresh();
    CHECK_EQ(rl_settings_set("picture.upscale_quality", "performance"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "nearest"), RL_SETTING_OK);
    static const struct {
        const char *aa;
        uint32_t stage;
    } cases[] = { { "taa", RL_UPSCALE_TAA }, { "dlaa", RL_UPSCALE_DLSS }, { "fsr2", RL_UPSCALE_FSR2 },
                  { "fsr3", RL_UPSCALE_FSR3 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK_EQ(rl_settings_set("picture.aa", cases[i].aa), RL_SETTING_OK);
        CHECK_EQ(rl_upscale_resolve(rl_setting_enum("picture.upscaler"), true, true), cases[i].stage);
        CHECK(rl_upscale_share() == 1.0f);
        CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_NEAREST);
        CHECK_EQ(rl_upscale_resolve(RL_UPSCALE_NEAREST, false, false), (uint32_t)RL_UPSCALE_NEAREST);
    }
    CHECK_EQ(rl_settings_set("picture.aa", "fxaa"), RL_SETTING_OK);
    CHECK(rl_upscale_share() == 0.5f);
    CHECK_EQ(rl_upscale_resolve(RL_UPSCALE_NEAREST, true, true), (uint32_t)RL_UPSCALE_NEAREST);
    rl_settings_reset();
}

TEST(hwprofile_ssaa_overrides_scale_only_when_selected_and_available)
{
    fresh();
    CHECK_EQ(rl_settings_set("picture.upscale_quality", "performance"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.aa", "ssaa2"), RL_SETTING_OK);
    CHECK(rl_upscale_share() == 0.5f);
    rl_post_ssaa_support(true);
    CHECK(rl_upscale_share() == 1.0f);
    CHECK_EQ(rl_setting_enum("picture.upscale_quality"), RL_UPSCALE_QUALITY_PERFORMANCE);
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    CHECK(rl_upscale_share() == 0.5f);
    rl_post_ssaa_support(false);
    rl_settings_reset();
}

TEST(hwprofile_dlss_quality_by_tier)
{
    static const struct {
        uint32_t mb, quality;
    } cases[] = { { 6144, RL_UPSCALE_QUALITY_PERFORMANCE },
                  { 8192, RL_UPSCALE_QUALITY_BALANCED },
                  { 12288, RL_UPSCALE_QUALITY_QUALITY },
                  { 24576, RL_UPSCALE_QUALITY_QUALITY } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        rl_hw h = rtx(cases[i].mb, true);
        rl_hw_choice c;
        rl_hw_choose(&h, &c);
        CHECK_EQ(c.upscaler, (uint32_t)RL_UPSCALE_DLSS);
        CHECK_EQ(c.quality, cases[i].quality);
        CHECK(strstr(c.why, "DLSS") != NULL);
    }
    rl_hw h = rtx(4096, true);
    rl_hw_choice c;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.upscaler, (uint32_t)RL_UPSCALE_AUTO);
    CHECK_EQ(c.quality, (uint32_t)RL_UPSCALE_QUALITY_GAME);
}

TEST(hwprofile_fresh_upscaler_is_temporal_in_the_frame_and_never_spatial_in_the_window)
{
    fresh();
    uint32_t u = rl_setting_enum("picture.upscaler");
    CHECK_EQ(u, (uint32_t)RL_UPSCALE_AUTO);
    /* In the frame: the game's own temporal upscaler where it runs, else auto's GPU pick (DLSS, FSR 2, TAA). */
    CHECK_EQ(rl_upscale_resolve(u, true, true), (uint32_t)RL_UPSCALE_GAME);
    CHECK_EQ(rl_upscale_resolve(u, true, false), (uint32_t)RL_UPSCALE_AUTO);
    /* In the window: no spatial pass of its own by default, so a jittered picture is never upscaled spatially. */
    CHECK_EQ(rl_upscale_resolve(u, false, true), (uint32_t)RL_UPSCALE_OFF);
    CHECK(rl_settings_set("picture.upscaler", "fsr2") == RL_SETTING_OK);
    CHECK_EQ(rl_upscale_resolve(rl_setting_enum("picture.upscaler"), true, true), (uint32_t)RL_UPSCALE_FSR2);
    rl_settings_reset();
}

TEST(hwprofile_no_dlss_without_its_file_or_matrix_units)
{
    rl_hw h = rtx(24576, false);
    rl_hw_choice c;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.upscaler, (uint32_t)RL_UPSCALE_AUTO);
    CHECK(strstr(c.why, "DLSS file") != NULL);
    h.vendor_id = RL_HW_AMD;
    h.matrix = false;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.upscaler, (uint32_t)RL_UPSCALE_AUTO);
    CHECK_EQ(c.tier, 5);
}

TEST(hwprofile_a_shared_gpu_beside_four_threads_draws_a_third)
{
    rl_hw h = rtx(8192, false);
    h.vendor_id = RL_HW_INTEL;
    h.shared_memory = true;
    h.threads = 4;
    rl_hw_choice c;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.tier, 1);
    CHECK_EQ(c.quality, (uint32_t)RL_UPSCALE_QUALITY_ULTRA_PERFORMANCE);
    CHECK_EQ(c.upscale_scale, 2);
    h.threads = 8;
    rl_hw_choose(&h, &c);
    CHECK_EQ(c.quality, (uint32_t)RL_UPSCALE_QUALITY_GAME);
}

TEST(hwprofile_gpu_facts_come_from_the_device)
{
    static const char *const exts[] = { "VK_KHR_swapchain", "VK_KHR_cooperative_matrix", "VK_EXT_mesh_shader" };
    rl_hw_gpu_in g = { .vendor_id = RL_HW_NVIDIA,
                       .device_id = 0x2204,
                       .driver_version = (615u << 22) | (78u << 14),
                       .device_type = 2,
                       .name = "NVIDIA GeForce RTX 3090",
                       .heap_count = 3,
                       .heap_size = { 24ull << 30, 46ull << 30, 214ull << 20 },
                       .heap_flags = { 1, 0, 1 },
                       .exts = exts,
                       .ext_count = 3,
                       .dlss_installed = true };
    rl_hw h;
    memset(&h, 0, sizeof h);
    rl_hw_gpu_facts(&h, &g);
    CHECK_EQ(h.vram_mb, 24576u);
    CHECK(!h.shared_memory);
    CHECK(h.matrix && h.mesh && h.dlss_ready);
    CHECK(!strcmp(h.driver, "615.78"));
    g.device_type = 1;
    g.vendor_id = 0x5143;
    g.ext_count = 1;
    rl_hw_gpu_facts(&h, &g);
    CHECK(h.shared_memory && !h.matrix && !h.dlss_ready);
    g.vendor_id = RL_HW_AMD;
    g.fsr4_provider = true;
    g.xess_ready = true;
    rl_hw_gpu_facts(&h, &g);
    CHECK(h.xess_ready);
    CHECK(h.fsr4_ready && !h.fp8_matrix);
    g.fsr4_provider = false;
    rl_hw_gpu_facts(&h, &g);
    CHECK(!h.fsr4_ready);
}

TEST(hwprofile_a_qualcomm_gpu_picks_native_shader_math)
{
    rl_hw_choice c;
    rl_hw h = rtx(24576, true);
    rl_hw_choose(&h, &c);
    CHECK(!c.native_math);
    h.vendor_id = RL_HW_AMD;
    rl_hw_choose(&h, &c);
    CHECK(!c.native_math);
    memset(&h, 0, sizeof h);
    h.vendor_id = RL_HW_QUALCOMM;
    h.shared_memory = true;
    rl_hw_choose(&h, &c);
    CHECK(c.native_math);
    CHECK(strstr(c.why, "native shader math") != NULL);
}

TEST(hwprofile_native_math_is_a_default_the_player_keeps)
{
    fresh();
    unsetenv("RELIFT_GPU_MATH");
    unsetenv("RELIFT_PROFILE");
    setenv("RELIFT_PROFILE_FILE", "", 1);
    rl_hw h;
    memset(&h, 0, sizeof h);
    h.vendor_id = RL_HW_QUALCOMM;
    h.shared_memory = true;
    rl_hwprofile_apply(&h);
    CHECK_EQ(rl_setting_enum("gpu.math"), 1u);
    CHECK_EQ(rl_settings_set("gpu.math", "exact"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("gpu.math"), 0u);
    fresh();
    h = rtx(24576, true);
    rl_hwprofile_apply(&h);
    CHECK_EQ(rl_setting_enum("gpu.math"), 0u);
    unsetenv("RELIFT_PROFILE_FILE");
}

TEST(hwprofile_fingerprint_follows_the_facts_that_matter)
{
    rl_hw a = rtx(24576, true), b = a;
    CHECK(rl_hw_fingerprint(&a) == rl_hw_fingerprint(&b));
    b.threads = 32;
    CHECK(rl_hw_fingerprint(&a) == rl_hw_fingerprint(&b));
    b.dlss_ready = false;
    CHECK(rl_hw_fingerprint(&a) != rl_hw_fingerprint(&b));
    b = a;
    b.vram_mb = 12288;
    CHECK(rl_hw_fingerprint(&a) != rl_hw_fingerprint(&b));
}

TEST(hwprofile_shares)
{
    CHECK(rl_upscale_quality_share(RL_UPSCALE_QUALITY_GAME) == 0.0f);
    CHECK(rl_upscale_quality_share(RL_UPSCALE_QUALITY_NATIVE) == 1.0f);
    CHECK(fabsf(rl_upscale_quality_share(RL_UPSCALE_QUALITY_QUALITY) - 0.6667f) < 1e-3f);
    CHECK(rl_upscale_quality_share(RL_UPSCALE_QUALITY_BALANCED) == 0.58f);
    CHECK(rl_upscale_quality_share(RL_UPSCALE_QUALITY_PERFORMANCE) == 0.5f);
    CHECK(rl_upscale_quality_share(99) == 0.0f);
}

TEST(hwprofile_layer_sits_under_every_set_value)
{
    fresh();
    unsetenv("RELIFT_UPSCALER");
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_AUTO);
    CHECK_EQ(rl_settings_origin("picture.upscaler"), RL_SETTING_FROM_DEFAULT);
    CHECK_EQ(rl_settings_profile("picture.upscaler", "dlss"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_DLSS);
    CHECK_EQ(rl_settings_origin("picture.upscaler"), RL_SETTING_FROM_PROFILE);
    CHECK_EQ(rl_settings_set("picture.upscaler", "taa"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_TAA);
    CHECK_EQ(rl_settings_origin("picture.upscaler"), RL_SETTING_FROM_SET);
    CHECK_EQ(rl_settings_profile("picture.upscaler", "fsr2"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_TAA);
    setenv("RELIFT_UPSCALER", "off", 1);
    CHECK_EQ(rl_settings_origin("picture.upscaler"), RL_SETTING_FROM_ENV);
    unsetenv("RELIFT_UPSCALER");
    CHECK_EQ(rl_settings_profile("picture.upscaler", "nonsense"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_profile("no.such", "1"), RL_SETTING_UNKNOWN);
}

TEST(hwprofile_apply_sets_defaults_and_keeps_the_file)
{
    fresh();
    unsetenv("RELIFT_UPSCALER");
    unsetenv("RELIFT_UPSCALE_QUALITY");
    unsetenv("RELIFT_PROFILE");
    char dir[512], file[600];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/rl_hwp_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    snprintf(file, sizeof file, "%s/profile.json", dir);
    setenv("RELIFT_PROFILE_FILE", file, 1);
    rl_hw h = rtx(8192, true);
    rl_hwprofile_apply(&h);
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_DLSS);
    CHECK_EQ(rl_setting_enum("picture.upscale_quality"), (uint32_t)RL_UPSCALE_QUALITY_BALANCED);
    CHECK(fabsf(rl_upscale_share() - 0.58f) < 1e-6f);
    CHECK_EQ(rl_setting_int("picture.upscale_scale"), 3);
    FILE *f = fopen(file, "r");
    CHECK(f != NULL);
    char buf[4096] = { 0 };
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = 0;
        fclose(f);
    }
    CHECK(strstr(buf, "\"fingerprint\"") != NULL);
    CHECK(strstr(buf, "\"tier\": 3") != NULL);
    rl_hw got;
    CHECK(rl_hwprofile_get(&got));
    CHECK_EQ(got.vram_mb, 8192u);
    /* The player's choice stays theirs when the hardware changes. */
    CHECK_EQ(rl_settings_set("picture.upscale_quality", "performance"), RL_SETTING_OK);
    h = rtx(24576, true);
    rl_hwprofile_apply(&h);
    CHECK_EQ(rl_setting_enum("picture.upscale_quality"), (uint32_t)RL_UPSCALE_QUALITY_PERFORMANCE);
    CHECK_EQ(rl_setting_int("picture.upscale_scale"), 0);
    /* profile=false: relift's own defaults. */
    fresh();
    setenv("RELIFT_PROFILE", "false", 1);
    rl_hwprofile_apply(&h);
    CHECK_EQ(rl_setting_enum("picture.upscaler"), (uint32_t)RL_UPSCALE_AUTO);
    unsetenv("RELIFT_PROFILE");
    unsetenv("RELIFT_PROFILE_FILE");
    unlink(file);
    rmdir(dir);
}

TEST(hwprofile_records_device_upscalers_when_only_readiness_changes)
{
    fresh();
    unsetenv("RELIFT_PROFILE");
    char dir[512], file[600];
    snprintf(dir, sizeof dir, "%s/rl_caps_XXXXXX", t_tmpdir());
    CHECK(mkdtemp(dir) != NULL);
    snprintf(file, sizeof file, "%s/profile.json", dir);
    setenv("RELIFT_PROFILE_FILE", file, 1);
    rl_hw_gpu_in gpu = { .name = "test device", .vendor_id = RL_HW_AMD, .device = 5 };
    uint64_t last = 0;
    const unsigned states[] = { 0, 1, 3, 2, 0 };
    for (size_t i = 0; i < sizeof states / sizeof states[0]; ++i) {
        rl_vendor_status(RL_VENDOR_FSR4, (states[i] & 1) ? 5 : 0, NULL);
        rl_vendor_status(RL_VENDOR_XESS, (states[i] & 2) ? 5 : 0, NULL);
        rl_hwprofile_device(&gpu);
        rl_hw got;
        CHECK(rl_hwprofile_get(&got));
        CHECK(rl_hw_fingerprint(&got) != last);
        last = rl_hw_fingerprint(&got);
        FILE *f = fopen(file, "r");
        CHECK(f != NULL);
        char buf[4096];
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = 0;
        fclose(f);
        bool fsr4 = rl_upscale_available(RL_UPSCALE_FSR4, NULL, 0);
        bool xess = rl_upscale_available(RL_UPSCALE_XESS, NULL, 0);
        CHECK(strstr(buf, fsr4 ? "\"fsr4_ready\": true" : "\"fsr4_ready\": false") != NULL);
        CHECK(strstr(buf, xess ? "\"xess_ready\": true" : "\"xess_ready\": false") != NULL);
    }
    unsetenv("RELIFT_PROFILE_FILE");
    unlink(file);
    rmdir(dir);
}

TEST(hwprofile_dlss_model_and_quality_values)
{
    uint32_t current = rl_dlss_generation("/game/libnvidia-ngx-dlss.so.310.9.16");
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_TRANSFORMER, 6144, current, 0), 13u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_TRANSFORMER, 6144, current, 2), 11u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_CNN, 24576, current, 2), 5u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_TRANSFORMER, 24576, 6, 2), 5u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 24576, current, 2), 11u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 6144, current, 2), 5u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 0, current, 0), 13u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 0, current, 3), 12u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_DEFAULT, 24576, current, 0), 0u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_J, 24576, current, 0), 10u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_F, 24576, current, 1), 6u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_M, 24576, current, 5), 13u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_L, 24576, current, 2), 12u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_E, 24576, current, 2), 5u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_K, 24576, current, 0), 11u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_M, 0, rl_dlss_generation("libnvidia-ngx-dlss.so.310.4.0"), 0), 11u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_K, 0, rl_dlss_generation("libnvidia-ngx-dlss.so.310.1.0"), 2), 10u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 0, rl_dlss_generation("libnvidia-ngx-dlss.so.3.7.20"), 2), 5u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 0, rl_dlss_generation("libnvidia-ngx-dlss.so.3.5.0"), 2), 0u);
    CHECK_EQ(rl_dlss_preset(RL_DLSS_MODEL_AUTO, 0, rl_dlss_generation("libnvidia-ngx-dlss.so.310.9.bak"), 2), 0u);
    CHECK_EQ(rl_dlss_quality_value(3840, 3840), 5u);
    CHECK_EQ(rl_dlss_quality_value(2560, 3840), 2u);
    CHECK_EQ(rl_dlss_quality_value(2227, 3840), 1u);
    CHECK_EQ(rl_dlss_quality_value(1920, 3840), 0u);
    CHECK_EQ(rl_dlss_quality_value(1280, 3840), 3u);
}

TEST(hwprofile_lod_bias_follows_the_reference_rule)
{
    CHECK(fabsf(rl_upscale_lod_bias_for(RL_UPSCALE_DLSS, 2.0f / 3.0f, 0.75f) - (log2f(0.8888889f) - 1.0f)) < 1e-4f);
    CHECK(fabsf(rl_upscale_lod_bias_for(RL_UPSCALE_DLSS, 0.5f, 0.75f) - -1.585f) < 1e-3f);
    CHECK(fabsf(rl_upscale_lod_bias_for(RL_UPSCALE_DLSS, 1.0f, 0.75f) - -0.585f) < 1e-3f);
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_FSR2, 1.0f, 0.75f) == 0.0f);
    CHECK(fabsf(rl_upscale_lod_bias_for(RL_UPSCALE_FSR2, 0.5f, 0.75f) - -0.585f) < 1e-3f);
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_BILINEAR, 0.5f, 0.75f) == 0.0f);
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_DLSS, 0.5f, 0.0f) == 0.0f);
    fresh();
    CHECK(rl_upscale_lod_bias() == 0.0f);
}

TEST(hwprofile_cpu_facts_are_read)
{
    rl_hw h;
    memset(&h, 0, sizeof h);
    rl_hw_cpu(&h);
    CHECK(h.threads > 0);
    CHECK(h.ram_mb > 0);
    CHECK(h.big_cores <= h.cores);
}
