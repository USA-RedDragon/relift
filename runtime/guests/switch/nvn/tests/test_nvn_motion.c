/**
 * @file test_nvn_motion.c
 * @brief The camera search's log setting (nvn_motion.c): unset or 0 logs nothing.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <relift/settings.h>
#include <stdlib.h>
#include <string.h>

TEST(nvn_motion_keeps_scene_across_color_targets_until_depth_changes)
{
    CHECK_EQ(setenv("RELIFT_NVN_LEAN", "0", 1), 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video.frame_generation", "off"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "fsr2"), RL_SETTING_OK);
    vimg color = { .d = { .width = 64, .height = 64 } }, smaller = { .d = { .width = 32, .height = 32 } };
    vimg depth = { .aspect = VK_IMAGE_ASPECT_DEPTH_BIT }, other = { .aspect = VK_IMAGE_ASPECT_DEPTH_BIT };
    nvn_gfx gs = { .ncolor = 1, .color = { { .v = &color } }, .depth = { .v = &depth } };
    replay r = { .st = &gs };
    uint32_t count = 3;
    bool bytecount = false;
    CHECK_EQ(nvn_motion_draw(&r, true, VK_COMPARE_OP_LESS, false, &bytecount, &count), RL_OK);
    gs.color[0].v = &smaller;
    CHECK_EQ(nvn_motion_draw(&r, true, VK_COMPARE_OP_LESS, false, &bytecount, &count), RL_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "bilinear"), RL_SETTING_OK);
    CHECK(nvn_motion_active());
    CHECK_EQ(rl_settings_set("picture.upscaler", "fsr2"), RL_SETTING_OK);
    gs.depth.v = &other;
    CHECK_EQ(nvn_motion_draw(&r, true, VK_COMPARE_OP_LESS, false, &bytecount, &count), RL_OK);
    CHECK_EQ(rl_settings_set("picture.upscaler", "bilinear"), RL_SETTING_OK);
    CHECK(!nvn_motion_active());
}

TEST(nvn_motion_camera_limits_tracking_to_complete_aligned_rows)
{
    CHECK_EQ(nvn_motion_live_rows(64, false, 1, 2, 16), UINT64_MAX);
    CHECK_EQ(nvn_motion_live_rows(64, true, 1, 2, 16), 0u);
    CHECK_EQ(nvn_motion_live_rows(64, true, 2, 2, 16), 0x1eu);
    CHECK_EQ(nvn_motion_live_rows(4, true, 2, 2, 16), 0u);
    CHECK_EQ(nvn_motion_live_rows(64, true, 2, 2, 17), 0u);
    CHECK_EQ(nvn_motion_live_rows(64, true, 2, 2, 960), UINT64_C(0xf) << 60);
}

TEST(nvn_motion_camera_samples_one_in_eight_after_first_sixteen)
{
    unsigned compared = 0;
    for (uint32_t i = 0; i < 40; ++i) {
        compared += nvn_camera_compare_draw(false, i);
        CHECK(nvn_camera_compare_draw(true, i));
    }
    CHECK_EQ(compared, 19u);
    CHECK(nvn_camera_compare_draw(false, 16));
    CHECK(!nvn_camera_compare_draw(false, 17));
    CHECK(nvn_camera_compare_draw(false, 24));
}

TEST(nvn_motion_camera_counts_three_of_last_eight_informative_checks)
{
    nvn_camera_votes window = { 0 };
    nvn_camera_key a = { .bank = 2, .off = 32 }, b = { .bank = 2, .off = 48 };
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    CHECK(!nvn_camera_vote(&window, b, true, 0.9, 0.5));
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    for (size_t i = 0; i < 12; ++i) {
        CHECK(!nvn_camera_vote(&window, b, false, 0.9, 0.5));
        CHECK(!nvn_camera_vote(&window, b, true, 0.96, 0.95));
    }
    CHECK(nvn_camera_vote(&window, a, true, 0.9, 0.5));

    window = (nvn_camera_votes){ 0 };
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    for (size_t i = 0; i < 7; ++i)
        CHECK(!nvn_camera_vote(&window, b, true, 0.65, 0.65));
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    CHECK(nvn_camera_vote(&window, a, true, 0.9, 0.5));
}

TEST(nvn_motion_camera_does_not_pool_votes_from_different_programs)
{
    nvn_camera_votes window = { 0 };
    nvn_camera_key a = { .program = 0x1000, .bank = 2, .off = 32 };
    nvn_camera_key b = { .program = 0x2000, .bank = 2, .off = 32 };
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    CHECK(!nvn_camera_vote(&window, b, true, 0.9, 0.5));
    CHECK(!nvn_camera_vote(&window, a, true, 0.9, 0.5));
    CHECK(nvn_camera_vote(&window, a, true, 0.9, 0.5));
}

TEST(nvn_motion_camera_snapshots_held_program_whichever_draws_first)
{
    CHECK_EQ(nvn_camera_draw_action(true, 0x1000, false, 0, 0x2000), NVN_CAMERA_IGNORE);
    CHECK_EQ(nvn_camera_draw_action(true, 0x1000, false, 0, 0x1000), NVN_CAMERA_SNAPSHOT);
    CHECK_EQ(nvn_camera_draw_action(true, 0x1000, true, 0x1000, 0x2000), NVN_CAMERA_IGNORE);
    CHECK_EQ(nvn_camera_draw_action(true, 0x1000, true, 0x1000, 0x1000), NVN_CAMERA_COMPARE);
    CHECK_EQ(nvn_camera_draw_action(false, 0, false, 0, 0x2000), NVN_CAMERA_SNAPSHOT);
    CHECK_EQ(nvn_camera_draw_action(false, 0, true, 0x2000, 0x1000), NVN_CAMERA_IGNORE);
}

TEST(nvn_motion_log_unset_or_zero_logs_nothing)
{
    CHECK_EQ(nvn_motion_log_level(NULL), 0);
    CHECK_EQ(nvn_motion_log_level(""), 0);
    CHECK_EQ(nvn_motion_log_level("0"), 0);
    CHECK_EQ(nvn_motion_log_level("1"), 1);
    CHECK_EQ(nvn_motion_log_level("objects"), 2);
}

TEST(nvn_motion_keeps_the_scene_for_optical_flow_while_seeking_a_camera)
{
    /* Camera discovery must not be an input: both camera and optical-flow fields need this snapshot. */
    CHECK(nvn_motion_watch_ui(true, false));
    CHECK(!nvn_motion_watch_ui(false, false));
}

TEST(nvn_motion_r158_watches_for_exact_hud_after_an_upscaler)
{
    CHECK(nvn_motion_watch_ui(true, true));
    CHECK(nvn_motion_watch_ui(false, true));
}

TEST(nvn_motion_ui_replay_accumulates_coverage_not_squared_alpha)
{
    VkPipelineColorBlendAttachmentState b = { .blendEnable = true, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .colorWriteMask = 7 };
    CHECK(nvn_motion_ui_blend(&b));
    CHECK_EQ(b.srcAlphaBlendFactor, VK_BLEND_FACTOR_ONE);
    CHECK_EQ(b.dstAlphaBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    CHECK_EQ(b.srcColorBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
    CHECK_EQ(b.colorWriteMask, 15);
    b.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    CHECK(nvn_motion_ui_blend(&b));
    CHECK_EQ(b.srcColorBlendFactor, VK_BLEND_FACTOR_ONE);
}

TEST(nvn_motion_ui_starts_at_blended_quads_over_a_resolved_scene)
{
    CHECK(nvn_motion_ui_boundary(true, false, true, 30, 1));
    CHECK(!nvn_motion_ui_boundary(false, false, true, 30, 1));
    CHECK(!nvn_motion_ui_boundary(true, true, true, 30, 1));
    CHECK(!nvn_motion_ui_boundary(true, false, false, 30, 1));
    CHECK(nvn_motion_ui_boundary(true, false, true, 6, 1));
    CHECK(!nvn_motion_ui_boundary(false, false, true, 6, 1));
    CHECK(!nvn_motion_ui_boundary(true, true, true, 6, 1));
    CHECK(!nvn_motion_ui_boundary(true, false, false, 6, 1));
    CHECK(!nvn_motion_ui_boundary(true, false, true, 3, 1));
    CHECK(!nvn_motion_ui_boundary(true, false, true, 6, 8));
}

TEST(nvn_motion_retarget_scales_viewports_and_scissors_from_the_crop_to_the_native_image)
{
    /* A 1280x720 scene at 0,0 of a 1920x1080 target, drawn again at 2560x1440. */
    const uint32_t crop[4] = { 0, 0, 1280, 720 };
    VkViewport vp[2] = { { 0, 720, 1280, -720, 0, 1 }, { 100, 50, 200, 100, 0.25f, 0.75f } };
    VkRect2D sc[2] = { { { 0, 0 }, { 1280, 720 } }, { { 101, 51 }, { 3, 5 } } };
    nvn_motion_retarget_scale(crop, 2560, 1440, vp, sc, 2);
    CHECK(vp[0].x == 0 && vp[0].y == 1440 && vp[0].width == 2560 && vp[0].height == -1440);
    CHECK(vp[1].x == 200 && vp[1].y == 100 && vp[1].width == 400 && vp[1].height == 200);
    CHECK(vp[1].minDepth == 0.25f && vp[1].maxDepth == 0.75f);
    CHECK(sc[0].offset.x == 0 && sc[0].offset.y == 0 && sc[0].extent.width == 2560 && sc[0].extent.height == 1440);
    CHECK(sc[1].offset.x == 202 && sc[1].offset.y == 102 && sc[1].extent.width == 6 && sc[1].extent.height == 10);
    /* A crop away from the origin, an odd ratio: scissors cover every native pixel the guest's covered, inside it. */
    const uint32_t off[4] = { 10, 20, 100, 100 };
    VkViewport v2 = { 10, 20, 100, 100, 0, 1 };
    VkRect2D s2[2] = { { { 15, 25 }, { 1, 1 } }, { { 0, 0 }, { 1920, 1080 } } };
    nvn_motion_retarget_scale(off, 150, 150, &v2, s2, 1);
    CHECK(v2.x == 0 && v2.y == 0 && v2.width == 150 && v2.height == 150);
    CHECK(s2[0].offset.x == 7 && s2[0].offset.y == 7 && s2[0].extent.width == 2 && s2[0].extent.height == 2);
    VkViewport v3 = { 0, 0, 1, 1, 0, 1 };
    nvn_motion_retarget_scale(off, 150, 150, &v3, s2 + 1, 1);
    CHECK(s2[1].offset.x == 0 && s2[1].offset.y == 0 && s2[1].extent.width == 150 && s2[1].extent.height == 150);
}

TEST(nvn_motion_retarget_swaps_only_the_scene_target_drawn_alone)
{
    vimg scene = { 0 }, other = { 0 };
    rt one[1] = { { .v = &scene } }, two[2] = { { .v = &scene }, { .v = &other } }, else_[1] = { { .v = &other } };
    CHECK(nvn_motion_retargets(&scene, one, 1));
    CHECK(!nvn_motion_retargets(&scene, two, 2));
    CHECK(!nvn_motion_retargets(&scene, else_, 1));
    CHECK(!nvn_motion_retargets(NULL, one, 1));
    one[0].level = 1;
    CHECK(!nvn_motion_retargets(&scene, one, 1));
}
