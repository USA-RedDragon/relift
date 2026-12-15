/**
 * @file test_nvn_motion.c
 * @brief The camera search's log setting (nvn_motion.c): unset or 0 logs nothing.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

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
