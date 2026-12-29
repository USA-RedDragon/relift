#include "arm64.h"
#include "nvn_module.h"
#include "nvn_pipe.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "nvn_test_vm.h"
#include "runner.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint32_t plane[] = {
#include "subpixel_plane.vert.h"
};
static const uint32_t varying[] = {
#include "subpixel_plane.frag.h"
};

TEST(nvn_conservative_dilated_triangle_preserves_interpolants_without_depth_attachment)
{
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("geometry shaders and depth clamp", g.geometry_shader && g.depth_clamp))
        return;
    static const rl_guest_desc guest = { .name = "span-test", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    static rl_ctx c;
    static uint8_t mem[0x20000];
    static nvn_gfx st;
    replay r = { .c = &c, .mem = mem, .st = &st };
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx_init(&st);
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    char dir[512], path[2][640], key[65], why[256];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_depth_span_XXXXXX"));
    CHECK_EQ(setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1), 0);
    nvn_shader_id mods[2];
    for (unsigned i = 0; i < 2; ++i) {
        nvn_tex_desc d = { .target = 1, .format = i ? 52 : 37, .width = 32, .height = 32, .depth = 1, .levels = 1,
                           .pool = 0x100, .offset = 0x4000 + 0x8000 * i, .swizzle = { 2, 3, 4, 5 } };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(0x200 + i * 0x100, &d, NULL));
        vimg *v = nvn_vk_image(&r, 0x200 + i * 0x100);
        CHECK(v);
        rt *target = i ? &st.depth : &st.color[0];
        *target = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
        snprintf(key, sizeof key, "%064x", 0xa450 + i);
        snprintf(path[i], sizeof path[i], "%s/%s.spv", dir, key);
        FILE *file = fopen(path[i], "wb");
        CHECK(file);
        CHECK_EQ(fwrite(i ? varying : plane, i ? sizeof varying : sizeof plane, 1, file), 1u);
        CHECK_EQ(fclose(file), 0);
        nvn_module *m = nvn_module_get(key, i, why, sizeof why);
        CHECK(m);
        mods[i] = m->id;
    }
    static const uint32_t no_depth[] = {
#include "subpixel_no_depth.frag.h"
    };
    char no_depth_path[640];
    snprintf(key, sizeof key, "%064x", 0xa452);
    snprintf(no_depth_path, sizeof no_depth_path, "%s/%s.spv", dir, key);
    FILE *file = fopen(no_depth_path, "wb");
    CHECK(file);
    CHECK_EQ(fwrite(no_depth, sizeof no_depth, 1, file), 1u);
    CHECK_EQ(fclose(file), 0);
    nvn_module *no_z = nvn_module_get(key, 1, why, sizeof why);
    CHECK(no_z);
    st.ncolor = 1;
    rt depth = st.depth;
    st.depth = (rt){ 0 };
    st.last_viewport = g.multi_viewport ? 7 : 0;
    st.depth_clamp = true;
    st.conservative_control = 3u << 16;
    st.conservative_raster = true;
    for (unsigned trial = 0; trial < 8; ++trial) {
        unsigned q = 3 - trial % 4;
        st.conservative_dilate = q;
        bool bias = trial < 4;
        nvn_pipe_key k = { .mods = { mods[0], bias ? no_z->id : mods[1] }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                           .depth_test = 1, .depth_write = 1, .bias_enable = bias };
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
        CHECK(k.depth_test && !k.depth && k.depth_clamp);
        k.depth_func = VK_COMPARE_OP_GREATER;
        k.negative_one_to_one = 0;
        CHECK_EQ(nvn_subpixel_plan(&r, &k), RL_OK);
        VkPipeline pipe = nvn_pipe_graphics(&k);
        CHECK(pipe);
        VkRect2D area;
        CHECK(nvn_vk_begin(&r));
        CHECK(nvn_vk_begin_rendering(&r, &area));
        VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        VkClearRect cr = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &cr);
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        nvn_pipe_set_dynamic(g.cb, &k);
        VkViewport vp = { 0, 0, 32, 32, 0, 1 };
        if (nvn_pipe_dynamic_count(&k)) {
            VK(vkCmdSetViewportWithCount)(g.cb, 1, &vp);
            VK(vkCmdSetScissorWithCount)(g.cb, 1, &area);
        } else {
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
        }
        VK(vkCmdSetLineWidth)(g.cb, 1);
        VK(vkCmdSetDepthBias)(g.cb, bias ? 4096 : 0, 0, bias ? 2 : 0);
        VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
        float pc[12] = { 8.75f / 16 - 1, 6.75f / 16 - 1, 24.75f / 16 - 1, 18.75f / 16 - 1, 0, 0, 0, 0, 0, 0, 32, 32 };
        nvn_draw_push_fixed(pc, sizeof pc);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        CHECK(nvn_vk_flush(&r));
        CHECK(nvn_vk_settle());
        uint8_t *px = nvn_vk_read_rgba8(&r, st.color[0].v);
        CHECK(px);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x) {
                int left = x * 4 - (int)q, bottom = y * 4 + 4 + (int)q;
                bool hit = 4 * (x + 1) + (int)q >= 35 && left <= 99 && 4 * y - (int)q <= 75 &&
                           bottom >= 27 && 4 * (bottom - 27) >= 3 * (left - 35);
                uint8_t *p = px + 4 * (32 * y + x);
                CHECK_EQ(p[0], hit ? 255 : 0);
                unsigned green = hit ? (2u * (unsigned)x + 1) * 255 : 0;
                unsigned blue = hit ? (2u * (unsigned)y + 1) * 255 : 0;
                CHECK(p[1] >= green / 64 && p[1] <= (green + 63) / 64);
                CHECK(p[2] >= blue / 64 && p[2] <= (blue + 63) / 64);
                CHECK_EQ(p[3], hit ? 255 : 0);
            }
        free(px);
    }
    bool native = g.conservative_raster;
    g.conservative_raster = false;
    st.conservative_dilate = 3;
    nvn_pipe_key rejected = { .mods = { mods[0], mods[1] }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                              .depth_test = 1, .depth_write = 1, .bias_enable = 1 };
    CHECK_EQ(nvn_draw_fixed_state(&r, &rejected), RL_PENDING);
    rejected.mods[1] = no_z->id;
    st.depth = depth;
    CHECK_EQ(nvn_draw_fixed_state(&r, &rejected), RL_PENDING);
    g.conservative_raster = native;
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    CHECK_EQ(remove(no_depth_path), 0);
    CHECK_EQ(remove(path[0]), 0);
    CHECK_EQ(remove(path[1]), 0);
    CHECK_EQ(rmdir(dir), 0);
}
static const uint32_t flat_vert[] = {
#include "subpixel_flat.vert.h"
};
static const uint32_t flat_frag[] = {
#include "subpixel_flat.frag.h"
};
static const uint32_t flat_store[] = {
#include "subpixel_flat_store.frag.h"
};

/**
 * @brief Post-snap conservative coverage of pixel (x, y) by the triangle v (window coordinates in 1/256 pixel): the
 * pixel square, grown by q quarter pixels, meets the closed triangle.
 */
static bool flat_covered(const int64_t v[3][2], int x, int y, int q)
{
    int64_t lo[2] = { (int64_t)x * 256 - 64 * q, (int64_t)y * 256 - 64 * q };
    int64_t hi[2] = { (int64_t)(x + 1) * 256 + 64 * q, (int64_t)(y + 1) * 256 + 64 * q };
    for (int a = 0; a < 2; ++a) {
        int64_t mn = v[0][a], mx = v[0][a];
        for (int i = 1; i < 3; ++i) {
            mn = v[i][a] < mn ? v[i][a] : mn;
            mx = v[i][a] > mx ? v[i][a] : mx;
        }
        if (mx < lo[a] || mn > hi[a])
            return false;
    }
    int64_t area = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[1][1] - v[0][1]) * (v[2][0] - v[0][0]);
    int64_t s = area > 0 ? 1 : -1;
    for (int i = 0; i < 3; ++i) {
        const int64_t *a = v[i], *b = v[(i + 1) % 3];
        int64_t dx = b[0] - a[0], dy = b[1] - a[1];
        int64_t cx = s * dy > 0 ? lo[0] : hi[0], cy = s * dx > 0 ? hi[1] : lo[1];
        if (s * (dx * (cy - a[1]) - dy * (cx - a[0])) < 0)
            return false;
    }
    return true;
}

static nvn_shader_id flat_module(const char *dir, unsigned n, int stage, const uint32_t *code, size_t bytes)
{
    char key[65], path[640], why[256];
    snprintf(key, sizeof key, "%064x", 0xf1a0 + n);
    snprintf(path, sizeof path, "%s/%s.spv", dir, key);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(code, bytes, 1, file) != 1 || fclose(file))
        return 0;
    nvn_module *m = nvn_module_get(key, stage, why, sizeof why);
    return m ? m->id : 0;
}

static void flat_remove(const char *dir, unsigned n)
{
    char path[640];
    snprintf(path, sizeof path, "%s/%064x.spv", dir, 0xf1a0 + n);
    remove(path);
}

TEST(nvn_conservative_flat_inputs_cover_each_pixel_once_with_the_provoking_values)
{
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("geometry shaders and indexed viewports",
                                               g.geometry_shader && g.multi_viewport))
        return;
    static const rl_guest_desc guest = { .name = "flat-span-test", .page_size = 4096, .address_bits = 36,
                                         .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    enum { side = 96 };
    static rl_ctx c;
    static uint8_t mem[0x30000];
    static nvn_gfx st;
    replay r = { .c = &c, .mem = mem, .st = &st };
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx_init(&st);
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = side, .height = side, .depth = 1, .levels = 1,
                       .pool = 0x100, .offset = 0x4000, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(0x200, &d, NULL));
    vimg *v = nvn_vk_image(&r, 0x200);
    CHECK(v);
    if (!v)
        return;
    char dir[512];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_flat_span_XXXXXX"));
    CHECK_EQ(setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1), 0);
    nvn_shader_id vs = flat_module(dir, 0, 0, flat_vert, sizeof flat_vert);
    nvn_shader_id fs = flat_module(dir, 1, 1, flat_frag, sizeof flat_frag);
    nvn_shader_id store = flat_module(dir, 2, 1, flat_store, sizeof flat_store);
    CHECK(vs && fs && store);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.last_viewport = 1;
    st.conservative_control = 3u << 16;
    st.conservative_raster = true;
    bool native = g.conservative_raster;
    float base = g.conservative_base;
    g.conservative_raster = true;
    g.conservative_base = 1.0f / 512;
    nvn_pipe_key writes = { .mods = { vs, store }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    CHECK_EQ(nvn_draw_fixed_state(&r, &writes), RL_OK);
    CHECK(nvn_subpixel_flat(&writes));
    static const float tris[][6] = {
        { 10.3f, 7.9f, 83.6f, 21.15f, 30.05f, 88.7f },
        { 85.2f, 80.4f, 4.7f, 60.35f, 51.6f, 3.2f },
        { 40.0f, 40.0f, 41.5f, 70.25f, 40.6f, 40.1f },
    };
    static const VkViewport views[3] = { { 0, 0, side, side, 0, 1 }, { 4.25f, 3.5f, 64, 32, 0, 1 },
                                         { 0, 60.5f, 72, -40.5f, 0, 1 } };
    static const int32_t want_clip[3][4] = { { 0, 0, side, side }, { 4, 3, 69, 36 }, { 0, 20, 72, 61 } };
    for (unsigned view = 0; view < 3; ++view) {
        int32_t clip[4];
        nvn_subpixel_clip(&views[view], (VkRect2D){ { 0, 0 }, { side, side } }, (VkExtent2D){ side, side }, clip);
        CHECK_EQ(memcmp(clip, want_clip[view], sizeof clip), 0);
    }
    int32_t cut[4];
    nvn_subpixel_clip(&views[1], (VkRect2D){ { 10, 0 }, { 20, 90 } }, (VkExtent2D){ side, side }, cut);
    CHECK(cut[0] == 10 && cut[1] == 3 && cut[2] == 30 && cut[3] == 36);
    nvn_subpixel_clip(&views[1], (VkRect2D){ { 80, 0 }, { 5, 5 } }, (VkExtent2D){ side, side }, cut);
    CHECK(!cut[0] && !cut[1] && !cut[2] && !cut[3]);
    VkQueryPool query = NULL;
    if (g.query_ok) {
        VkQueryPoolCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
            .queryCount = 1,
            .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT,
        };
        CHECK_EQ(VK(vkCreateQueryPool)(g.dev, &info, NULL, &query), VK_SUCCESS);
    }
    for (unsigned trial = 0; trial < 3 * 3 * 4 * 2; ++trial) {
        unsigned q = trial % 4, t = trial / 8 % 3, view = trial / 24;
        const VkViewport *gv = &views[view];
        const int32_t *cl = want_clip[view];
        bool last = (trial / 4) % 2 && g.provoking_last;
        st.conservative_dilate = q;
        st.provoking_last = last;
        nvn_pipe_key k = { .mods = { vs, fs }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        k.blend[0] = (VkPipelineColorBlendAttachmentState){ .blendEnable = VK_TRUE,
            .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
            .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xf };
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
        CHECK(nvn_subpixel_flat(&k));
        CHECK_EQ(k.last_viewport, 1u);
        k.negative_one_to_one = 0;
        VkPipeline pipe = nvn_pipe_graphics(&k);
        CHECK(pipe);
        if (!pipe)
            break;
        VkRect2D area;
        CHECK(nvn_vk_begin(&r));
        if (query)
            VK(vkCmdResetQueryPool)(g.cb, query, 0, 1);
        CHECK(nvn_vk_begin_rendering(&r, &area));
        VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        VkClearRect cr = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &cr);
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        nvn_pipe_set_dynamic(g.cb, &k);
        VkViewport vp[2] = { { (float)cl[0], (float)cl[1], (float)(cl[2] - cl[0]), (float)(cl[3] - cl[1]), 0, 1 },
                             { 0, 0, 1, 1, 0, 1 } };
        VkRect2D sc[2] = { area, { { 0, 0 }, { 1, 1 } } };
        if (nvn_pipe_dynamic_count(&k)) {
            VK(vkCmdSetViewportWithCount)(g.cb, 2, vp);
            VK(vkCmdSetScissorWithCount)(g.cb, 2, sc);
        } else {
            VK(vkCmdSetViewport)(g.cb, 0, 2, vp);
            VK(vkCmdSetScissor)(g.cb, 0, 2, sc);
        }
        VK(vkCmdSetLineWidth)(g.cb, 1);
        VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
        VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
        float pc[16] = { 0, 0, 0, 0, 0, 0, 0, 0, gv->x, gv->y, gv->width, gv->height };
        memcpy(pc + 12, cl, 4 * sizeof *cl);
        int64_t snapped[3][2];
        for (unsigned i = 0; i < 6; ++i) {
            float o = i % 2 ? gv->y : gv->x, size = i % 2 ? gv->height : gv->width;
            pc[i] = (tris[t][i] - o) * 2.0f / size - 1.0f;
            snapped[i / 2][i % 2] = (int64_t)rintf(tris[t][i] * 256.0f);
        }
        nvn_draw_push_fixed(pc, sizeof pc);
        if (query)
            VK(vkCmdBeginQuery)(g.cb, query, 0, 0);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        if (query)
            VK(vkCmdEndQuery)(g.cb, query, 0);
        CHECK(nvn_vk_flush(&r));
        CHECK(nvn_vk_settle());
        bool expect_coverage = view != 1 || t != 2;
        if (query && expect_coverage) {
            uint64_t primitives = 0;
            CHECK_EQ(VK(vkGetQueryPoolResults)(g.dev, query, 0, 1, sizeof primitives, &primitives, sizeof primitives,
                                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), VK_SUCCESS);
            if (!primitives)
                t_note("flat spans emitted no geometry primitives: view %u triangle %u dilation %u last %u\n", view, t,
                       q, (unsigned)last);
            CHECK(primitives > 0);
        }
        uint8_t *px = nvn_vk_read_rgba8(&r, st.color[0].v);
        CHECK(px);
        unsigned lit = 0, wrong = 0;
        uint8_t provoking = last ? 192 : 64;
        for (int y = 0; px && y < side; ++y)
            for (int x = 0; x < side; ++x) {
                bool hit = flat_covered(snapped, x, y, (int)q) && x >= cl[0] && x < cl[2] && y >= cl[1] && y < cl[3];
                const uint8_t *p = px + 4 * (side * y + x);
                uint8_t want[4] = { hit ? provoking : 0, hit ? (uint8_t)x : 0, hit ? (uint8_t)y : 0,
                                    hit ? provoking : 0 };
                lit += hit;
                if (memcmp(p, want, 4)) {
                    if (!wrong)
                        t_note("flat spans: view %u triangle %u dilation %u last %u pixel (%d,%d) %u %u %u %u want %u "
                               "%u %u %u", view, t, q, (unsigned)last, x, y, p[0], p[1], p[2], p[3], want[0], want[1],
                               want[2], want[3]);
                    wrong++;
                }
            }
        CHECK(expect_coverage ? lit > 16 : lit == 0);
        CHECK_EQ(wrong, 0u);
        free(px);
    }
    if (query)
        VK(vkDestroyQueryPool)(g.dev, query, NULL);
    g.conservative_raster = native;
    g.conservative_base = base;
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    for (unsigned i = 0; i < 3; ++i)
        flat_remove(dir, i);
    CHECK_EQ(rmdir(dir), 0);
}
