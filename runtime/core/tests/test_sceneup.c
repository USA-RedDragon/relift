/**
 * @file test_sceneup.c
 * @brief The scene upscale stage (sceneup.h): which choice runs on a guest's scene, the size it writes, and that it
 * asks for the one camera motion field frame generation also reads.
 */
#include "runner.h"

#include <relift/framegen.h>
#include <relift/sceneup.h>
#include <relift/settings.h>
#include <relift/upscale.h>

TEST(sceneup_runs_only_a_temporal_choice_on_the_scene)
{
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("picture.upscaler", "fsr3") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_FSR3);
    CHECK(rl_settings_set("picture.upscaler", "fsr4") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_FSR4);
    CHECK(rl_settings_set("picture.upscaler", "fsr2") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_FSR2);
    /* Spatial choices stay in the window; auto and game keep today's picture. */
    CHECK(rl_settings_set("picture.upscaler", "bilinear") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_OFF);
    CHECK(rl_settings_set("picture.upscaler", "fsr1") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_OFF);
    CHECK(rl_settings_set("picture.upscaler", "auto") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_OFF);
    CHECK(rl_settings_set("picture.upscaler", "game") == RL_SETTING_OK);
    CHECK_EQ(rl_sceneup_choice(), (uint32_t)RL_UPSCALE_OFF);
}

TEST(sceneup_writes_the_size_the_window_shows_never_below_the_scene)
{
    rl_settings_declare_runtime();
    uint32_t w = 0, h = 0;
    CHECK(rl_settings_set("picture.upscale_scale", "0") == RL_SETTING_OK);
    CHECK(rl_sceneup_size(1280, 720, 2560, 1440, &w, &h));
    CHECK_EQ(w, 2560u);
    CHECK_EQ(h, 1440u);
    /* A window no larger than the scene: nothing to upscale. */
    CHECK(!rl_sceneup_size(1280, 720, 1280, 720, &w, &h));
    CHECK(!rl_sceneup_size(1280, 720, 960, 540, &w, &h));
    /* Unknown window size: nothing. */
    CHECK(!rl_sceneup_size(1280, 720, 0, 0, &w, &h));
    CHECK(rl_settings_set("picture.upscale_scale", "2") == RL_SETTING_OK);
    CHECK(rl_sceneup_size(1280, 720, 0, 0, &w, &h));
    CHECK_EQ(w, 2560u);
    CHECK_EQ(h, 1440u);
    CHECK(rl_settings_set("picture.upscale_scale", "0") == RL_SETTING_OK);
}

TEST(sceneup_motion_draws_read_live_settings_without_name_lookups)
{
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video.frame_generation", "off"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "game"), RL_SETTING_OK);
    CHECK(!rl_motion_wanted());
    uint64_t before = rl_settings_lookups();
    for (unsigned i = 0; i < 2000; ++i)
        CHECK(!rl_motion_wanted());
    CHECK_EQ(rl_settings_lookups(), before);
    CHECK_EQ(rl_settings_set("picture.upscaler", "fsr2"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK(rl_motion_wanted());
    CHECK_EQ(rl_settings_set("picture.upscaler", "game"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("video.frame_generation", "2x"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK(rl_motion_wanted());
    CHECK_EQ(rl_settings_set("video.frame_generation", "off"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "auto"), RL_SETTING_OK);
    rl_settings_frame();
    CHECK(!rl_motion_wanted());
}

TEST(sceneup_asks_for_camera_motion_with_frame_generation_off)
{
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.frame_generation", "off") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "fsr3") == RL_SETTING_OK);
    CHECK(!rl_fg_wanted());
    CHECK(rl_motion_wanted());
    CHECK(rl_settings_set("picture.upscaler", "bilinear") == RL_SETTING_OK);
    CHECK(!rl_motion_wanted());
    CHECK(rl_settings_set("video.frame_generation", "2x") == RL_SETTING_OK);
    CHECK(rl_motion_wanted());
    CHECK(rl_settings_set("video.frame_generation", "off") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "auto") == RL_SETTING_OK);
}
