/**
 * @file test_nvn_motion.c
 * @brief The camera search's log setting (nvn_motion.c): unset or 0 logs nothing.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <string.h>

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
    CHECK(!nvn_motion_watch_ui(true, true));
    CHECK(!nvn_motion_watch_ui(false, false));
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
