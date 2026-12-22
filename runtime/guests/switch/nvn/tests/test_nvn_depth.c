#include "nvn_depth.h"
#include "runner.h"

TEST(nvn_depth_clamp_keeps_crossings_for_forward_and_reversed_viewports)
{
    nvn_gfx st = { .depth_clamp = true, .viewports = { { 0, 0, 8, 8 } } };
    nvn_pipe_key k = { .depth = VK_FORMAT_D32_SFLOAT, .depth_test = 1, .depth_write = 1 };
    for (int i = 0; i < 2; i++) {
        st.depth_ranges[0][0] = (float)i;
        st.depth_ranges[0][1] = (float)(1 - i);
        CHECK(nvn_depth_plan(&k, &st, true, false, false, false));
        CHECK_EQ(k.depth_clamp, 1u);
        CHECK(nvn_depth_plan(&k, &st, false, false, true, true));
        CHECK_EQ(k.depth_clamp, 2u);
        CHECK(!nvn_depth_plan(&k, &st, false, false, true, false));
    }
    st.depth_ranges[0][0] = 0.75f;
    CHECK(!nvn_depth_plan(&k, &st, false, false, true, true));
    k.depth_test = 0;
    CHECK(nvn_depth_plan(&k, &st, false, false, true, false));
    CHECK(!nvn_depth_plan(&k, &st, false, false, false, false));
}

TEST(nvn_depth_bounds_use_a_private_stencil_only_for_read_only_depth)
{
    nvn_gfx st = { .depth_bounds = true, .depth_bounds_range = { 0.25f, 0.75f } };
    nvn_pipe_key k = { .depth = VK_FORMAT_D32_SFLOAT, .depth_test = 1 };
    CHECK(nvn_depth_plan(&k, &st, false, true, false, false));
    CHECK_EQ(k.depth_bounds, 1u);
    k.depth_write = 1;
    CHECK(!nvn_depth_plan(&k, &st, false, false, false, false));
    k.depth_write = 0;
    k.stencil_test = 1;
    CHECK(!nvn_depth_plan(&k, &st, false, false, false, false));
    k.stencil_test = 0;
    CHECK(nvn_depth_plan(&k, &st, false, false, false, false));
    CHECK(!k.depth_bounds);
    CHECK(k.stencil_test);
    CHECK_EQ(k.front_ops.compareOp, VK_COMPARE_OP_EQUAL);
    CHECK_EQ(k.back_ops.compareOp, VK_COMPARE_OP_EQUAL);
    CHECK_EQ(k.depth, VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK_EQ(k.stencil, k.depth);
}
