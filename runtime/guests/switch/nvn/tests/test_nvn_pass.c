/**
 * @file test_nvn_pass.c
 * @brief Render passes follow what the console orders: draws into the same
 * attachments share one host pass, and the pass ends, with its barrier, only
 * where the game changes targets, calls a barrier or reads a target the pass
 * drew into; dispatches the game puts no barrier between run without one unless
 * one touches what another writes. With the flash trigger on, a texture clear's passes and a pass of draws each
 * leave a thumbnail record of the level and layer they wrote. The device calls go to recording stand-ins.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct {
    unsigned begins, ends, barriers, shader_edges;
    bool rate;
    char order[64];
    unsigned n;
    /** @brief The layer count of the last pass begun, and the type, first layer and layers of the last view made. */
    uint32_t pass_layers, view_type, view_layer, view_layers, views;
} calls;

static void note(char c)
{
    if (calls.n + 1 < sizeof calls.order)
        calls.order[calls.n++] = c;
}

/* The fixture records no dispatch: each nvn_vk_dispatched() is followed by nvn_vk_command_note(), the call the real one made. */
static void fake_begin(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
    (void)cb;
    calls.begins++;
    calls.pass_layers = ri->layerCount;
    calls.rate = ri->pNext != NULL;
    note('B');
}

static VkResult fake_view(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out)
{
    (void)dev, (void)a;
    calls.views++;
    calls.view_type = (uint32_t)ci->viewType;
    calls.view_layer = ci->subresourceRange.baseArrayLayer;
    calls.view_layers = ci->subresourceRange.layerCount;
    *out = (VkImageView)(uintptr_t)(0x1000 + calls.views);
    return VK_SUCCESS;
}

static void fake_end(VkCommandBuffer cb)
{
    (void)cb;
    calls.ends++;
    note('E');
}

static void fake_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                    VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                    const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    (void)cb, (void)dep, (void)nm, (void)m, (void)nb, (void)b, (void)ni, (void)i;
    const VkAccessFlags full = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    if (src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && dst == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT &&
        nm == 1 && m[0].srcAccessMask == full && m[0].dstAccessMask == full)
        calls.barriers++;
    if (src == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && dst == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT &&
        nm == 1 && m[0].srcAccessMask == VK_ACCESS_SHADER_WRITE_BIT &&
        m[0].dstAccessMask == (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT))
        calls.shader_edges++;
    note('|');
}

/** @brief A recording replay over two color images of 64x32, with stand-ins for the pass and barrier calls. */
typedef struct fixture {
    vkf_fns saved;
    nvn_gfx st;
    replay r;
    vimg a, b;
} fixture;

static void setup(fixture *f)
{
    memset(f, 0, sizeof *f);
    memset(&calls, 0, sizeof calls);
    f->saved = g.fns;
    g.fns.f[VKG_vkCmdBeginRendering] = (void (*)(void))fake_begin;
    g.fns.f[VKG_vkCmdEndRendering] = (void (*)(void))fake_end;
    g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))fake_barrier;
    g.fns.f[VKG_vkCreateImageView] = (void (*)(void))fake_view;
    f->a.d.width = f->b.d.width = 64;
    f->a.d.height = f->b.d.height = 32;
    f->st.ncolor = 1;
    f->st.color[0] = (rt){ .v = &f->a, .view = (VkImageView)(uintptr_t)0x10 };
    f->st.compute_overlap = 1;
    f->r.st = &f->st;
    nvn_vk_assume_recording(true);
}

static void teardown(fixture *f)
{
    nvn_vk_end_rendering();
    nvn_vk_assume_recording(false);
    g.fns = f->saved;
}

static void fake_direct(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    (void)cb, (void)x, (void)y, (void)z;
}

TEST(nvn_shader_invalidate_orders_compute_reads_and_preserves_graphics_boundaries)
{
    static fixture f;
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_vk_begin(&f.r));
    nvn_rec_sync();
    setup(&f);
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))fake_direct;
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_game_barrier_bits(&f.r, 0x21);
    nvn_rec_sync();
    CHECK_EQ(calls.ends, 1u);
    CHECK_EQ(calls.barriers, 1u);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x100000, 512, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_dispatched();
    nvn_vk_game_barrier_bits(&f.r, 0x20);
    nvn_vk_dispatch_buffer(0x100000, 512, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_rec_sync();
    CHECK_EQ(calls.shader_edges, 1u);
    CHECK_EQ(calls.barriers, 1u);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_dispatched();
    nvn_vk_game_barrier_bits(&f.r, 0x20);
    nvn_vk_dispatch_buffer(0x200000, 512, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_rec_sync();
    CHECK_EQ(calls.shader_edges, 2u);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_dispatched();
    nvn_vk_game_barrier_bits(&f.r, 0x20);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_rec_sync();
    CHECK_EQ(calls.barriers, 2u);
    CHECK_EQ(calls.begins, 2u);
    nvn_vk_game_barrier_bits(&f.r, 0x20);
    nvn_rec_sync();
    CHECK_EQ(calls.ends, 2u);
    CHECK_EQ(calls.barriers, 3u);
    teardown(&f);
}

static void fake_indirect(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off)
{
    (void)cb, (void)buf, (void)off;
    note('I');
}

static void fake_fill(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize size, uint32_t data)
{
    (void)cb, (void)buf, (void)off, (void)size, (void)data;
    note('F');
}

TEST(nvn_shader_invalidate_does_not_narrow_indirect_transfer_or_mixed_barriers)
{
    static fixture f;
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_vk_begin(&f.r));
    nvn_rec_sync();
    setup(&f);
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))fake_direct;
    g.fns.f[VKG_vkCmdDispatchIndirect] = (void (*)(void))fake_indirect;
    g.fns.f[VKG_vkCmdFillBuffer] = (void (*)(void))fake_fill;
    VkBuffer buf = (VkBuffer)(uintptr_t)0x1000;
    for (unsigned i = 0; i < 3; i++) {
        nvn_vk_dispatch_reset();
        nvn_vk_dispatch_buffer(0x100000, 512, true);
        CHECK(nvn_vk_begin_dispatch(&f.r));
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_dispatched();
        nvn_vk_game_barrier_bits(&f.r, 0x20);
        if (i == 0) {
            CHECK(nvn_vk_begin(&f.r));
            nvn_vk_dispatch_indirect(g.cb, buf, 0, NULL, 0);
        } else if (i == 1) {
            CHECK(nvn_vk_begin(&f.r));
            CHECK(nvn_vk_fill(g.cb, buf, 0, 512, 0));
        } else {
            nvn_vk_game_barrier_bits(&f.r, 0x21);
        }
        nvn_rec_sync();
        CHECK_EQ(calls.barriers, i + 1);
        CHECK_EQ(calls.shader_edges, 0u);
    }
    CHECK(!strcmp(calls.order, "|I|F|"));
    teardown(&f);
}

static const uint32_t hazard_spv[] = {
    0x07230203, 0x00010500, 0x0008000b, 0x00000033, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014e3, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0007000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b,
    0x00000016, 0x00060010, 0x00000004, 0x00000011, 0x00000020, 0x00000001, 0x00000001, 0x00040047,
    0x0000000b, 0x0000000b, 0x0000001c, 0x00030047, 0x00000012, 0x00000002, 0x00050048, 0x00000012,
    0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000012, 0x00000001, 0x00000023, 0x00000008,
    0x00050048, 0x00000012, 0x00000002, 0x00000023, 0x00000010, 0x00040047, 0x00000013, 0x00000006,
    0x00000004, 0x00030047, 0x00000014, 0x00000002, 0x00050048, 0x00000014, 0x00000000, 0x00000023,
    0x00000000, 0x00040047, 0x00000031, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00040017, 0x00000009,
    0x00000006, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a,
    0x0000000b, 0x00000001, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000, 0x00040020, 0x0000000d,
    0x00000001, 0x00000006, 0x00030027, 0x00000011, 0x000014e5, 0x0005001e, 0x00000012, 0x00000011,
    0x00000011, 0x00000011, 0x0003001d, 0x00000013, 0x00000006, 0x0003001e, 0x00000014, 0x00000013,
    0x00040020, 0x00000011, 0x000014e5, 0x00000014, 0x00040020, 0x00000015, 0x00000009, 0x00000012,
    0x0004003b, 0x00000015, 0x00000016, 0x00000009, 0x00040015, 0x00000017, 0x00000020, 0x00000001,
    0x0004002b, 0x00000017, 0x00000018, 0x00000000, 0x00040020, 0x00000019, 0x00000009, 0x00000011,
    0x00040020, 0x0000001d, 0x000014e5, 0x00000006, 0x0004002b, 0x00000006, 0x00000020, 0x00000001,
    0x0004002b, 0x00000017, 0x00000022, 0x00000001, 0x0004002b, 0x00000017, 0x00000028, 0x00000002,
    0x0004002b, 0x00000006, 0x00000030, 0x00000020, 0x0006002c, 0x00000009, 0x00000031, 0x00000030,
    0x00000020, 0x00000020, 0x0004002b, 0x00000006, 0x00000032, 0x00000008, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x0000000d, 0x0000000e,
    0x0000000b, 0x0000000c, 0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x00050041, 0x00000019,
    0x0000001a, 0x00000016, 0x00000018, 0x0004003d, 0x00000011, 0x0000001b, 0x0000001a, 0x00060041,
    0x0000001d, 0x0000001e, 0x0000001b, 0x00000018, 0x0000000f, 0x0006003d, 0x00000006, 0x0000001f,
    0x0000001e, 0x00000002, 0x00000004, 0x00050080, 0x00000006, 0x00000021, 0x0000001f, 0x00000020,
    0x00050041, 0x00000019, 0x00000023, 0x00000016, 0x00000022, 0x0004003d, 0x00000011, 0x00000024,
    0x00000023, 0x00060041, 0x0000001d, 0x00000027, 0x00000024, 0x00000018, 0x0000000f, 0x0005003e,
    0x00000027, 0x00000021, 0x00000002, 0x00000004, 0x00050041, 0x00000019, 0x00000029, 0x00000016,
    0x00000028, 0x0004003d, 0x00000011, 0x0000002a, 0x00000029, 0x00050080, 0x00000006, 0x0000002e,
    0x0000001f, 0x00000032, 0x00060041, 0x0000001d, 0x0000002f, 0x0000002a, 0x00000018, 0x0000000f,
    0x0005003e, 0x0000002f, 0x0000002e, 0x00000002, 0x00000004, 0x000100fd, 0x00010038,
};

static PFN_vkCmdPipelineBarrier forward_barrier;

static void observe_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                            VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                            const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    fake_barrier(cb, src, dst, dep, nm, m, nb, b, ni, i);
    forward_barrier(cb, src, dst, dep, nm, m, nb, b, ni, i);
}

TEST(nvn_shader_invalidate_shared_storage_matches_full_barriers_and_submit_closes_compute)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("buffer device address", g.bda))
        return;
    static nvn_gfx st;
    replay r = { .st = &st };
    st.compute_overlap = 1;
    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 3 * sizeof(uint64_t) };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
    VkPipelineLayout layout;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout), VK_SUCCESS);
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof hazard_spv, .pCode = hazard_spv };
    VkShaderModule mod;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &mi, NULL, &mod), VK_SUCCESS);
    VkComputePipelineCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main" },
                                       .layout = layout };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &pi, NULL, &pipe), VK_SUCCESS);
    enum { LANES = 32, BYTES = LANES * sizeof(uint32_t) };
    uint32_t reference[4 * LANES];
    staging out;
    uint64_t gpu;
    CHECK(nvn_vk_xfb_scratch_new(&out, sizeof reference, &gpu));
    for (unsigned narrow = 0; narrow < 2; narrow++) {
        memset(out.map, 0, sizeof reference);
        CHECK(nvn_vk_begin(&r));
        nvn_rec_sync();
        memset(&calls, 0, sizeof calls);
        forward_barrier = (PFN_vkCmdPipelineBarrier)g.fns.f[VKG_vkCmdPipelineBarrier];
        g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))observe_barrier;
        for (unsigned k = 0; k < 256; k++) {
            uint64_t args[] = { gpu + (k % 2) * BYTES, gpu + (1 - k % 2) * BYTES, gpu + 2 * BYTES };
            nvn_vk_dispatch_reset();
            for (unsigned j = 0; j < 3; j++)
                nvn_vk_dispatch_buffer(args[j], BYTES, j != 0);
            CHECK(nvn_vk_begin_dispatch(&r));
            nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            nvn_cmd_push(layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof args, args);
            VK(vkCmdDispatch)(g.cb, 1, 1, 1);
            nvn_vk_dispatched();
            nvn_vk_game_barrier_bits(&r, narrow ? 0x20 : 0x21);
        }
        nvn_rec_sync();
        CHECK_EQ(calls.shader_edges, narrow ? 255u : 0u);
        CHECK_EQ(calls.barriers, narrow ? 0u : 256u);
        CHECK(nvn_vk_submit(&r));
        nvn_rec_sync();
        g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))forward_barrier;
        CHECK_EQ(calls.barriers, narrow ? 1u : 256u);
        CHECK(nvn_vk_settle());
        if (!narrow)
            memcpy(reference, out.map, sizeof reference);
        else
            CHECK(!memcmp(reference, out.map, sizeof reference));
    }
    for (unsigned i = 0; i < LANES; i++) {
        CHECK_EQ(reference[i], 256u);
        CHECK_EQ(reference[LANES + i], 255u);
        CHECK_EQ(reference[2 * LANES + i], 263u);
        CHECK_EQ(reference[3 * LANES + i], 0u);
    }
    nvn_vk_staging_free(&out);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, mod, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
}

TEST(nvn_khr_rate_attachment_changes_split_a_pass)
{
    fixture f;
    setup(&f);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(!calls.rate);
    f.st.shading.attachment = (VkImageView)(uintptr_t)0x123;
    f.st.shading.grid = (VkExtent2D){ 3, 2 };
    CHECK(!nvn_vk_begin_rendering(&f.r, &area));
    f.st.shading.grid.width = 4;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(calls.rate);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    f.st.shading.attachment = NULL;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(!calls.rate);
    CHECK_EQ(calls.begins, 3);
    teardown(&f);
}

static void target(fixture *f, vimg *v, uintptr_t view)
{
    f->st.color[0] = (rt){ .v = v, .view = (VkImageView)view };
}

TEST(nvn_many_texture_reads_only_split_on_a_real_attachment_hazard)
{
    static fixture f;
    static vimg textures[33];
    setup(&f);
    VkRect2D area;
    for (unsigned i = 0; i < 54; ++i)
        nvn_vk_reading(&textures[i % 22]);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 1u);
    nvn_vk_game_barrier(&f.r);

    for (unsigned i = 0; i < 54; ++i)
        nvn_vk_reading(&textures[i % 22]);
    nvn_vk_reading(&f.a);
    nvn_vk_pass_next_writes(0);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 3u);
    nvn_vk_reading(&f.a);
    CHECK_EQ(calls.ends, 3u);

    for (unsigned i = 0; i < 33; ++i)
        nvn_vk_reading(&textures[i]);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 5u);
    teardown(&f);
}

TEST(nvn_draws_into_the_same_targets_share_one_pass)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    for (unsigned i = 0; i < 5; i++)
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 1u);
    CHECK_EQ(calls.ends, 0u);
    CHECK_EQ(area.extent.width, 64u);
    CHECK_EQ(area.extent.height, 32u);
    teardown(&f);
    CHECK_EQ(calls.ends, 1u);
    CHECK_EQ(calls.barriers, 1u);
}

TEST(nvn_mesh_draws_into_the_same_targets_share_the_pass_of_the_draws)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    uint64_t kept = nvn_vk_mesh_draws_kept();
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_pass_drew(NULL, NULL, 3);
    for (unsigned i = 0; i < 3; i++) {
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
        nvn_vk_mesh_drew(NULL, NULL, 1);
    }
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_pass_drew(NULL, NULL, 3);
    CHECK_EQ(calls.begins, 1u);
    CHECK_EQ(calls.ends, 0u);
    CHECK_EQ(nvn_vk_mesh_draws_kept() - kept, 3u);
    /* What ends an ordinary draw's pass ends it: new targets. */
    target(&f, &f.b, 0x20);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    CHECK_EQ(calls.ends, 1u);
    teardown(&f);
}

TEST(nvn_a_layered_draw_renders_every_layer_the_targets_share)
{
    static fixture f;
    setup(&f);
    f.a.d.target = 8;
    f.a.d.levels = 1;
    f.b.d = f.a.d;
    f.st.color[0] = (rt){ .v = &f.a, .layer = 0, .layers = 6, .view = (VkImageView)(uintptr_t)0x10 };
    f.st.depth = (rt){ .v = &f.b, .layer = 2, .layers = 4, .view = (VkImageView)(uintptr_t)0x20 };
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.pass_layers, 1u);
    CHECK_EQ(calls.views, 0u);
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    bool began = nvn_vk_begin_rendering_layered(&f.r, &area, true);
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(calls.views, 0u);
    CHECK(!f.a.sub && !f.b.sub && !began && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_begin_rendering_layered(&f.r, &area, true));
    CHECK_EQ(calls.begins, 2u);
    CHECK_EQ(calls.pass_layers, 4u);
    CHECK_EQ(calls.views, 2u);
    CHECK_EQ(calls.view_type, (uint32_t)VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    CHECK_EQ(calls.view_layer, 2u);
    CHECK_EQ(calls.view_layers, 4u);
    CHECK(nvn_vk_begin_rendering_layered(&f.r, &area, true));
    CHECK_EQ(calls.begins, 2u);
    CHECK_EQ(calls.views, 2u);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 3u);
    CHECK_EQ(calls.pass_layers, 1u);
    teardown(&f);
    free(f.a.sub);
    free(f.b.sub);
}

TEST(nvn_a_layered_draw_into_one_layer_is_a_plain_pass)
{
    static fixture f;
    setup(&f);
    f.st.color[0].layers = 1;
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering_layered(&f.r, &area, true));
    CHECK_EQ(calls.pass_layers, 1u);
    CHECK_EQ(calls.views, 0u);
    teardown(&f);
}

TEST(nvn_new_render_targets_end_the_pass_with_its_barrier)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    target(&f, &f.b, 0x20);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    CHECK_EQ(calls.ends, 1u);
    CHECK(!strncmp(calls.order, "BE|B", 4));
    teardown(&f);
}

TEST(nvn_a_game_barrier_ends_the_pass_and_the_next_draw_opens_another)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_game_barrier(&f.r);
    CHECK_EQ(calls.ends, 1u);
    CHECK_EQ(calls.barriers, 1u);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    nvn_vk_end_rendering();
    /* nothing recorded since the pass end's barrier: the game's barrier adds none */
    nvn_vk_game_barrier(&f.r);
    CHECK_EQ(calls.barriers, 2u);
    CHECK(!strcmp(calls.order, "BE|BE|"));
    teardown(&f);
}

TEST(nvn_reading_a_target_of_the_open_pass_ends_it_first)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_reading(&f.b);
    CHECK_EQ(calls.ends, 0u);
    nvn_vk_reading(&f.a);
    CHECK_EQ(calls.ends, 1u);
    CHECK_EQ(calls.barriers, 1u);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    teardown(&f);
}

/**
 * Draws that sample the depth target without writing it (soft particles) stay in the pass, as no op of the pass wrote
 * those bytes; a draw that writes depth after them ends the pass first, and a read after that write ends it again.
 */
TEST(nvn_sampling_an_attachment_no_op_of_the_pass_wrote_keeps_the_pass)
{
    static fixture f;
    setup(&f);
    f.st.depth = (rt){ .v = &f.b, .view = (VkImageView)(uintptr_t)0x20 };
    f.b.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    const uint32_t color = 1u, depth = 1u << MAX_RT;
    VkRect2D area;
    nvn_vk_pass_next_writes(color);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    for (unsigned i = 0; i < 4; i++) {
        nvn_vk_reading(&f.b);
        nvn_vk_pass_next_writes(color);
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
    }
    CHECK_EQ(calls.begins, 1u);
    CHECK_EQ(calls.ends, 0u);
    /* a depth write after the reads: the pass ends with its barrier before it */
    nvn_vk_pass_next_writes(color | depth);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    CHECK_EQ(calls.ends, 1u);
    CHECK(!strncmp(calls.order, "BE|B", 4));
    /* a read after that write ends the pass, as before */
    nvn_vk_reading(&f.b);
    CHECK_EQ(calls.ends, 2u);
    /* a draw that samples depth and writes it itself opens a pass of its own; the next reader ends that one */
    nvn_vk_pass_next_writes(color | depth);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 3u);
    nvn_vk_reading(&f.b);
    CHECK_EQ(calls.ends, 3u);
    teardown(&f);
}

TEST(nvn_sampled_image_tracking_falls_back_only_when_distinct_images_overflow)
{
    static fixture f;
    static vimg samples[33];
    unsigned repeated_fallbacks = 0, distinct_fallbacks = 0;
    setup(&f);
    for (unsigned i = 0; i < 64; i++) {
        VkRect2D area;
        const bool distinct = i % 4 == 0;
        for (unsigned j = 0; j < 33; j++)
            nvn_vk_reading(&samples[distinct ? j : j % 4]);
        nvn_vk_pass_next_writes(1u);
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
        unsigned before = calls.ends;
        nvn_vk_pass_next_writes(1u);
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
        if (distinct)
            distinct_fallbacks += calls.ends - before;
        else
            repeated_fallbacks += calls.ends - before;
        nvn_vk_end_rendering();
    }
    teardown(&f);
    t_note("full sampled-image tracking: repeated %u/48, distinct %u/16\n", repeated_fallbacks, distinct_fallbacks);
    CHECK_EQ(repeated_fallbacks, 0u);
    CHECK_EQ(distinct_fallbacks, 16u);
}

TEST(nvn_a_command_outside_a_pass_ends_the_open_one)
{
    static fixture f;
    setup(&f);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(nvn_vk_begin(&f.r));
    CHECK_EQ(calls.ends, 1u);
    CHECK_EQ(calls.barriers, 1u);
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.begins, 2u);
    teardown(&f);
}

/** @brief A 2D color array of two layers with two levels each: level 0 at 0, level 1 at 0x1000, layers 0x2000 apart. */
static void array_image(vimg *v, uint64_t storage)
{
    memset(v, 0, sizeof *v);
    v->storage = storage;
    v->d.target = 4;
    v->d.levels = 2;
    v->d.depth = 2;
    v->d.layer_stride = 0x2000;
    v->d.size = 0x4000;
    v->d.level_offset[1] = 0x1000;
}

TEST(nvn_dispatches_without_a_hazard_or_barrier_between_them_overlap)
{
    static fixture f;
    setup(&f);
    vimg img;
    array_image(&img, 0x100000);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 0, 1, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 1, 1, true);
    nvn_vk_dispatch_buffer(0x200000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 1, true, 0, 1, true);
    nvn_vk_dispatch_buffer(0x300000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_game_barrier(&f.r);
    CHECK_EQ(calls.barriers, before + 1);
    teardown(&f);
}

TEST(nvn_a_dispatch_touching_what_an_open_one_writes_waits_for_it)
{
    static fixture f;
    setup(&f);
    vimg img;
    array_image(&img, 0x100000);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 1, true, 0, 1, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, false, 0, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x200000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x2000f0, 0x10, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 2);
    teardown(&f);
}

TEST(nvn_any_other_command_after_open_dispatches_waits_for_them)
{
    static fixture f;
    setup(&f);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x200000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK_EQ(calls.barriers, before + 1);
    CHECK_EQ(calls.begins, 1u);
    teardown(&f);
}

TEST(nvn_a_view_of_every_layer_covers_each_layers_levels)
{
    static fixture f;
    setup(&f);
    vimg img;
    array_image(&img, 0x100000);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 1, 1, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 1, true, 0, 0, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, false, 0, 0, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    teardown(&f);
}

TEST(nvn_dispatches_writing_other_levels_of_every_face_overlap)
{
    static fixture f;
    setup(&f);
    vimg cube;
    array_image(&cube, 0x100000);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 0, true, 0, 0, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 1, true, 0, 0, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 0, false, 1, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    teardown(&f);
}

TEST(nvn_dispatches_writing_other_faces_of_a_cube_overlap)
{
    static fixture f;
    setup(&f);
    vimg cube;
    memset(&cube, 0, sizeof cube);
    cube.storage = 0x100000;
    cube.d.target = NVN_TARGET_CUBEMAP;
    cube.d.levels = 2;
    cube.d.depth = 1;
    cube.d.layer_stride = 0x2000;
    cube.d.size = 0xc000;
    cube.d.level_offset[1] = 0x1000;
    unsigned before = 0;
    for (uint32_t face = 0; face < 6; face++) {
        nvn_vk_dispatch_reset();
        nvn_vk_dispatch_image(&cube, 0, true, face, 1, true);
        CHECK(nvn_vk_begin_dispatch(&f.r));
        nvn_vk_dispatched();
        nvn_vk_command_note();
        if (face == 0)
            before = calls.barriers;
    }
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 0, true, 5, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    teardown(&f);
}

TEST(nvn_a_dispatch_storing_through_global_addresses_waits_and_is_waited_for)
{
    static fixture f;
    setup(&f);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x200000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_anywhere();
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x900000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 2);
    teardown(&f);
}

TEST(nvn_a_dispatch_writing_an_image_through_a_register_handle_is_ordered_before_a_later_reader)
{
    CHECK(nvn_dispatch_unbounded(NVN_IFACE_BINDLESS));
    CHECK(nvn_dispatch_unbounded(NVN_IFACE_GLOBAL_MEMORY));
    CHECK(nvn_dispatch_unbounded(NVN_IFACE_GLOBAL_STORE));
    CHECK(!nvn_dispatch_unbounded(NVN_IFACE_TEXTURE));
    static fixture f;
    setup(&f);
    vimg img;
    array_image(&img, 0x100000);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_anywhere();
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 0, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    teardown(&f);
}

TEST(nvn_dispatches_run_one_after_another_unless_the_game_set_the_overlap_mode)
{
    static fixture f;
    setup(&f);
    f.st.compute_overlap = 0;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x200000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x300000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_cmd mode = { .op = NVN_CMD_SET_COMPUTE_OVERLAP_MODE, .x = { 0, 1 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &mode), RL_OK);
    CHECK_EQ(f.st.compute_overlap, 1u);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x400000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 1);
    mode.x[1] = 0;
    CHECK_EQ(nvn_draw_cmd(&f.r, &mode), RL_OK);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x500000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    CHECK_EQ(calls.barriers, before + 2);
    teardown(&f);
}

TEST(nvn_a_clear_of_a_whole_one_level_target_writes_all_of_it)
{
    static fixture f;
    setup(&f);
    f.a.d.target = 1;
    f.a.d.levels = 1;
    CHECK(nvn_vk_clears_all(&f.r, &f.st.color[0]));
    f.st.scissor_set = true;
    f.st.scissor = (VkRect2D){ { 0, 0 }, { 64, 32 } };
    CHECK(nvn_vk_clears_all(&f.r, &f.st.color[0]));
    f.st.scissor.extent.width = 63;
    CHECK(!nvn_vk_clears_all(&f.r, &f.st.color[0]));
    f.st.scissor_set = false;
    f.st.ncolor = 2;
    f.b.d.width = 32;
    f.st.color[1] = (rt){ .v = &f.b, .view = (VkImageView)(uintptr_t)0x20 };
    CHECK(!nvn_vk_clears_all(&f.r, &f.st.color[0]));
    f.st.ncolor = 1;
    f.a.d.levels = 2;
    CHECK(!nvn_vk_clears_all(&f.r, &f.st.color[0]));
    teardown(&f);
}

TEST(nvn_a_target_with_its_sync_pending_is_brought_up_to_date_when_its_pass_begins)
{
    static fixture f;
    setup(&f);
    f.a.sync_pending = true;
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    CHECK(!f.a.sync_pending);
    CHECK_EQ(calls.begins, 1u);
    teardown(&f);
}

static unsigned g_clears;

static void fake_clear(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *rr)
{
    (void)cb, (void)na, (void)a, (void)nr, (void)rr;
    g_clears++;
}

/**
 * @brief Clears obey the render enable as draws do: with rendering off (nvnCommandBufferSetRenderEnable false, or a
 * conditional render whose condition fails), a depth or color clear leaves its target as it was, so a game's pass
 * setup that clears a depth target it then tests EQUAL keeps the depth it copied there. With rendering on, both clear.
 */
TEST(nvn_clears_obey_the_render_enable)
{
    static fixture f;
    setup(&f);
    g.fns.f[VKG_vkCmdClearAttachments] = (void (*)(void))fake_clear;
    g_clears = 0;
    f.a.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    f.b.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    f.st.depth = (rt){ .v = &f.b, .view = (VkImageView)(uintptr_t)0x20 };
    static float rgba[4] = { 0, 0, 0, 0 };
    nvn_cmdset *s = calloc(1, sizeof *s + 2 * sizeof(nvn_cmd));
    s->n = 2;
    s->bytes = (uint8_t *)rgba;
    s->nbytes = sizeof rgba;
    nvn_cmd *depth = &s->cmds[0], *color = &s->cmds[1];
    float one = 1.0f;
    depth->op = NVN_CMD_CLEAR_DEPTH_STENCIL;
    depth->x[1] = 1;
    memcpy(&depth->d[0], &one, 4);
    color->op = NVN_CMD_CLEAR_COLOR;
    color->x[1] = 0;
    color->x[3] = 0xf;
    f.r.s = s;
    color->x[2] = NVN_SNAP;
    f.st.render_mode = NVN_RENDER_NEVER;
    CHECK_EQ(nvn_vk_cmd(&f.r, depth), RL_OK);
    CHECK_EQ(nvn_vk_cmd(&f.r, color), RL_OK);
    CHECK_EQ(g_clears, 0);
    f.st.render_mode = NVN_RENDER_ALWAYS;
    CHECK_EQ(nvn_vk_cmd(&f.r, depth), RL_OK);
    CHECK_EQ(g_clears, 1);
    CHECK_EQ(nvn_vk_cmd(&f.r, color), RL_OK);
    CHECK_EQ(g_clears, 2);
    teardown(&f);
    free(s);
}

static void workload_dispatch(fixture *f, bool write)
{
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(f->a.storage, f->a.d.size, write);
    CHECK(nvn_vk_begin_dispatch(&f->r));
    nvn_vk_dispatched();
    nvn_vk_command_note();
    note('D');
}

static VkClearColorValue workload_color;
static VkRect2D cleared;

static void workload_clear(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *rr)
{
    (void)cb, (void)na, (void)nr, (void)rr;
    cleared = rr->rect;
    workload_color = a->clearValue.color;
    note('C');
}

TEST(nvn_pass_damage_limits_a_repeat_display_clear_only_after_a_bounded_draw)
{
    static fixture f;
    setup(&f);
    float rgba[4] = { 0, 0, 0, 1 };
    nvn_cmdset set = { .bytes = (uint8_t *)rgba, .nbytes = sizeof rgba };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
    f.r.s = &set;
    f.st.render_mode = NVN_RENDER_ALWAYS;
    f.a.d.flags = 1;
    f.a.d.target = 1;
    f.a.d.size = 3840u * 2160u * 4u;
    f.a.d.width = 3840;
    f.a.d.height = 2160;
    f.a.format = VK_FORMAT_R8G8B8A8_SRGB;
    f.a.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    g.fns.f[VKG_vkCmdClearAttachments] = (void (*)(void))workload_clear;
    for (unsigned i = 0; i < 8; ++i) {
        rgba[1] = i == 2 ? 1.f : 0.f;
        if (i == 4)
            nvn_vk_written(&f.a);
        f.st.ncolor = 1;
        f.st.scissor_set = false;
        cleared = (VkRect2D){ 0 };
        CHECK_EQ(nvn_vk_cmd(&f.r, &clear), RL_OK);
        nvn_vk_end_rendering();
        CHECK_EQ(cleared.extent.width, i == 1 ? 1280 : 3840);
        CHECK_EQ(cleared.extent.height, i == 1 ? 720 : 2160);
        f.st.scissor_set = true;
        CHECK_EQ(cleared.offset.x, i == 1 ? 64 : 0);
        CHECK_EQ(cleared.offset.y, i == 1 ? 720 : 0);
        f.st.scissor = (VkRect2D){ { 64, 720 }, { 1280, 720 } };
        f.st.last_viewport = i == 4 ? 1 : 0;
        f.st.ncolor = i == 6 ? 2 : 1;
        VkRect2D area;
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
        nvn_vk_pass_drew(NULL, NULL, 3);
        if (i == 5) {
            f.st.scissor.offset.x = 640;
            CHECK(nvn_vk_begin_rendering(&f.r, &area));
        }
        nvn_vk_end_rendering();
    }
    teardown(&f);
}

/** @brief Compute writes a target, graphics clears it, then compute reads it. Neither priority nor the share of
 * resources requested may change the clear data or either dependency compared with the stream without hints. */
TEST(nvn_workload_hints_preserve_compute_graphics_dependencies_and_color)
{
    static fixture f;
    float rgba[4] = { 0.25f, 0.5f, 0.75f, 1.f };
    nvn_cmdset set = { .bytes = (uint8_t *)rgba, .nbytes = sizeof rgba };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
    nvn_stats_reset(NULL, true);
    for (unsigned i = 0; i < 3; i++) {
        setup(&f);
        f.r.s = &set;
        f.a.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        f.a.storage = 0x100000;
        f.a.d.size = 0x2000;
        f.st.render_mode = NVN_RENDER_ALWAYS;
        g.fns.f[VKG_vkCmdClearAttachments] = (void (*)(void))workload_clear;
        memset(&workload_color, 0, sizeof workload_color);
        nvn_cmd compute = { .op = NVN_CMD_SET_COMPUTE_WORKLOAD_PRIORITY, .x = { 0, i == 1 } };
        nvn_cmd graphics = { .op = NVN_CMD_SET_GRAPHICS_WORKLOAD_PRIORITY, .x = { 0, i == 2 } };
        nvn_cmd occupancy = { .op = NVN_CMD_SET_RESOURCE_OCCUPANCY };
        float fraction = i == 1 ? 0.25f : 1.f;
        memcpy(&occupancy.d[0], &fraction, sizeof fraction);
        if (i)
            CHECK_EQ(nvn_vk_cmd(&f.r, &compute), RL_OK);
        workload_dispatch(&f, true);
        if (i)
            CHECK_EQ(nvn_vk_cmd(&f.r, &graphics), RL_OK);
        CHECK(!strcmp(calls.order, "D"));
        CHECK_EQ(nvn_vk_cmd(&f.r, &clear), RL_OK);
        if (i)
            CHECK_EQ(nvn_vk_cmd(&f.r, &occupancy), RL_OK);
        CHECK(!strcmp(calls.order, "D|BC"));
        workload_dispatch(&f, false);
        CHECK(nvn_vk_begin(&f.r));
        CHECK(!strcmp(calls.order, "D|BCE|D|"));
        CHECK(!memcmp(&workload_color, rgba, sizeof rgba));
        teardown(&f);
    }
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_COMPUTE_WORKLOAD_PRIORITY, NVN_STATS_OK), 2);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_GRAPHICS_WORKLOAD_PRIORITY, NVN_STATS_OK), 2);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_RESOURCE_OCCUPANCY, NVN_STATS_OK), 2);
    nvn_stats_reset(NULL, false);
}

/* glslangValidator -V -Os -g0: one group writes src=41 (push word 0) or dst=src+1 (push word 1). */
static const uint32_t dispatch_dependency_spv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x00000023, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0005000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060010, 0x00000004, 0x00000011,
    0x00000001, 0x00000001, 0x00000001, 0x00030047, 0x00000007, 0x00000002, 0x00050048, 0x00000007,
    0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000014, 0x00000003, 0x00050048, 0x00000014,
    0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000014, 0x00000001, 0x00000023, 0x00000004,
    0x00040047, 0x00000016, 0x00000021, 0x00000000, 0x00040047, 0x00000016, 0x00000022, 0x00000000,
    0x00040047, 0x00000022, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
    0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x0003001e, 0x00000007, 0x00000006,
    0x00040020, 0x00000008, 0x00000009, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000009,
    0x00040015, 0x0000000a, 0x00000020, 0x00000001, 0x0004002b, 0x0000000a, 0x0000000b, 0x00000000,
    0x00040020, 0x0000000c, 0x00000009, 0x00000006, 0x0004002b, 0x00000006, 0x0000000f, 0x00000000,
    0x00020014, 0x00000010, 0x0004001e, 0x00000014, 0x00000006, 0x00000006, 0x00040020, 0x00000015,
    0x00000002, 0x00000014, 0x0004003b, 0x00000015, 0x00000016, 0x00000002, 0x0004002b, 0x00000006,
    0x00000017, 0x00000029, 0x00040020, 0x00000018, 0x00000002, 0x00000006, 0x0004002b, 0x0000000a,
    0x0000001b, 0x00000001, 0x0004002b, 0x00000006, 0x0000001e, 0x00000001, 0x00040017, 0x00000021,
    0x00000006, 0x00000003, 0x0006002c, 0x00000021, 0x00000022, 0x0000001e, 0x0000001e, 0x0000001e,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041,
    0x0000000c, 0x0000000d, 0x00000009, 0x0000000b, 0x0004003d, 0x00000006, 0x0000000e, 0x0000000d,
    0x000500aa, 0x00000010, 0x00000011, 0x0000000e, 0x0000000f, 0x000300f7, 0x00000013, 0x00000000,
    0x000400fa, 0x00000011, 0x00000012, 0x0000001a, 0x000200f8, 0x00000012, 0x00050041, 0x00000018,
    0x00000019, 0x00000016, 0x0000000b, 0x0003003e, 0x00000019, 0x00000017, 0x000200f9, 0x00000013,
    0x000200f8, 0x0000001a, 0x00050041, 0x00000018, 0x0000001c, 0x00000016, 0x0000000b, 0x0004003d,
    0x00000006, 0x0000001d, 0x0000001c, 0x00050080, 0x00000006, 0x0000001f, 0x0000001d, 0x0000001e,
    0x00050041, 0x00000018, 0x00000020, 0x00000016, 0x0000001b, 0x0003003e, 0x00000020, 0x0000001f,
    0x000200f9, 0x00000013, 0x000200f8, 0x00000013, 0x000100fd, 0x00010038,
};

static PFN_vkCmdPipelineBarrier dispatch_dependency_barrier;
static PFN_vkCmdFillBuffer dispatch_dependency_fill;
static unsigned dispatch_dependency_narrow, dispatch_dependency_full, dispatch_dependency_full_at_fill;

static void count_dispatch_dependency(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                      VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                      const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    if (src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && dst == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
        dispatch_dependency_full++;
    if (src == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && dst == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && nm == 1 &&
        m->srcAccessMask == VK_ACCESS_SHADER_WRITE_BIT &&
        m->dstAccessMask == (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT))
        dispatch_dependency_narrow++;
    dispatch_dependency_barrier(cb, src, dst, dep, nm, m, nb, b, ni, i);
}

static void observe_dispatch_fill(VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize off, VkDeviceSize size, uint32_t data)
{
    dispatch_dependency_full_at_fill = dispatch_dependency_full;
    dispatch_dependency_fill(cb, buffer, off, size, data);
}

TEST(nvn_guest_barrier_makes_producer_visible_to_next_dispatch)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    staging buf;
    CHECK(nvn_vk_staging_new(&buf, 8));
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo sl = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = 1, .pBindings = &binding };
    VkDescriptorSetLayout set_layout;
    CHECK_EQ(VK(vkCreateDescriptorSetLayout)(g.dev, &sl, NULL, &set_layout), VK_SUCCESS);
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                     .poolSizeCount = 1, .pPoolSizes = &pool_size };
    VkDescriptorPool pool;
    CHECK_EQ(VK(vkCreateDescriptorPool)(g.dev, &pc, NULL, &pool), VK_SUCCESS);
    VkDescriptorSetAllocateInfo sa = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                     .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
    VkDescriptorSet set;
    CHECK_EQ(VK(vkAllocateDescriptorSets)(g.dev, &sa, &set), VK_SUCCESS);
    VkDescriptorBufferInfo bi = { buf.buf, 0, 8 };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wr, 0, NULL);
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VkPipelineLayout layout;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pl, NULL, &layout), VK_SUCCESS);
    VkShaderModuleCreateInfo sc = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .pCode = dispatch_dependency_spv, .codeSize = sizeof dispatch_dependency_spv };
    VkShaderModule shader;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &sc, NULL, &shader), VK_SUCCESS);
    VkComputePipelineCreateInfo cp = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" } };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cp, NULL, &pipe), VK_SUCCESS);

    static nvn_gfx st;
    replay r = { .st = &st };
    /* A raw transfer between the two dispatches also consumes the full barrier, before it touches the buffer. */
    for (unsigned mixed = 0; mixed < 2; mixed++) {
        memset(buf.map, 0, 8);
        CHECK(nvn_vk_begin(&r));
        VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        uint32_t phase = 0;
        VK(vkCmdPushConstants)(g.cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &phase);
        dispatch_dependency_barrier = (PFN_vkCmdPipelineBarrier)g.fns.f[VKG_vkCmdPipelineBarrier];
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_dispatched();
        dispatch_dependency_narrow = dispatch_dependency_full = 0;
        g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))count_dispatch_dependency;
        CHECK(!nvn_vk_chunk_due(3000000, false, true, 2000000, false));
        nvn_vk_game_barrier_bits(&r, 0x20);
        CHECK(nvn_vk_chunk_due(3000000, false, true, 2000000, false));
        CHECK(!nvn_vk_chunk_due(3000000, false, true, 2000000, true));
        phase = 1;
        VK(vkCmdPushConstants)(g.cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &phase);
        if (mixed) {
            dispatch_dependency_fill = (PFN_vkCmdFillBuffer)g.fns.f[VKG_vkCmdFillBuffer];
            g.fns.f[VKG_vkCmdFillBuffer] = (void (*)(void))observe_dispatch_fill;
            VK(vkCmdFillBuffer)(g.cb, buf.buf, 0, 4, 99);
            nvn_rec_sync();
            g.fns.f[VKG_vkCmdFillBuffer] = (void (*)(void))dispatch_dependency_fill;
            CHECK_EQ(dispatch_dependency_full_at_fill, 1u);
            nvn_vk_barrier(g.cb);
        }
        CHECK(nvn_vk_begin_dispatch(&r));
        nvn_rec_sync();
        CHECK_EQ(dispatch_dependency_narrow, mixed ? 0u : 1u);
        CHECK(!nvn_vk_chunk_due(3000000, false, true, 2000000, false));
        if (!mixed)
            CHECK_EQ(dispatch_dependency_full, 0u);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_dispatched();
        g.fns.f[VKG_vkCmdPipelineBarrier] = (void (*)(void))dispatch_dependency_barrier;
        CHECK(nvn_vk_begin(&r));
        VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 1, &host, 0, NULL, 0, NULL);
        CHECK(nvn_vk_flush(&r));
        CHECK_EQ(((const uint32_t *)buf.map)[1], mixed ? 100u : 42u);
    }
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, shader, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
    VK(vkDestroyDescriptorPool)(g.dev, pool, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, set_layout, NULL);
    nvn_vk_staging_free(&buf);
}

static unsigned g_blits;

static VkResult fake_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    (void)d, (void)ci, (void)a;
    *out = (VkImage)(uintptr_t)0x7000;
    return VK_SUCCESS;
}

static void fake_reqs(VkDevice d, VkImage i, VkMemoryRequirements *req)
{
    (void)d, (void)i;
    *req = (VkMemoryRequirements){ .size = 4096, .alignment = 256, .memoryTypeBits = 1 };
}

static VkResult fake_alloc(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{
    (void)d, (void)ai, (void)a;
    *m = (VkDeviceMemory)(uintptr_t)0x8000;
    return VK_SUCCESS;
}

static VkResult fake_bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o)
{
    (void)d, (void)i, (void)m, (void)o;
    return VK_SUCCESS;
}

static void fake_clear_color(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *c, uint32_t n,
                             const VkImageSubresourceRange *r)
{
    (void)cb, (void)i, (void)l, (void)c, (void)n, (void)r;
}

static void fake_clear_attachments(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr,
                                   const VkClearRect *r)
{
    (void)cb, (void)na, (void)a, (void)nr, (void)r;
    g_clears++;
}

static void fake_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n,
                      const VkImageBlit *b, VkFilter f)
{
    (void)cb, (void)s, (void)sl, (void)d, (void)dl, (void)b, (void)f;
    g_blits += n;
}

static void fake_format(VkPhysicalDevice p, VkFormat f, VkFormatProperties *out)
{
    (void)p, (void)f;
    *out = (VkFormatProperties){ .optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT };
}

TEST(nvn_flash_thumbnails_name_a_texture_clear_and_each_layer_it_wrote)
{
    static fixture f;
    setup(&f);
    char dir[PATH_MAX];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-flash-%d", base && *base ? base : "/tmp", (int)getpid());
    setenv("RELIFT_NVN_FLASH", dir, 1);
    g.fns.f[VKG_vkCreateImage] = (void (*)(void))fake_image;
    g.fns.f[VKG_vkGetImageMemoryRequirements] = (void (*)(void))fake_reqs;
    g.fns.f[VKG_vkAllocateMemory] = (void (*)(void))fake_alloc;
    g.fns.f[VKG_vkBindImageMemory] = (void (*)(void))fake_bind;
    g.fns.f[VKG_vkCmdClearColorImage] = (void (*)(void))fake_clear_color;
    g.fns.f[VKG_vkCmdClearAttachments] = (void (*)(void))fake_clear_attachments;
    g.fns.f[VKG_vkCmdBlitImage] = (void (*)(void))fake_blit;
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))fake_format;
    g.memprops.memoryTypeCount = 1;
    g.memprops.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    g.presents = 7;
    CHECK(nvn_flash_on());
    static vimg arr;
    array_image(&arr, 0x40000);
    arr.d.width = 64;
    arr.d.height = 32;
    arr.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    arr.format = VK_FORMAT_R8G8B8A8_UNORM;
    arr.image = (VkImage)(uintptr_t)0x6000;
    f.a.storage = 0x10000;
    f.a.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    f.a.format = VK_FORMAT_R8G8B8A8_UNORM;
    f.a.image = (VkImage)(uintptr_t)0x6100;
    static const uint8_t black[16];
    CHECK_EQ(nvn_vk_clear_image(&f.r, &arr, 1, 0, 2, (VkRect2D){ { 0, 0 }, { 32, 16 } }, black, "clear"), RL_OK);
    CHECK_EQ(g_clears, 2u);
    CHECK(f.st.color[0].v == &f.a);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&f.r, &area));
    nvn_vk_end_rendering();
    const char *what;
    uint64_t storage;
    uint32_t level, layer;
    CHECK(nvn_flash_thumb_of(7, 0, &what, &storage, &level, &layer));
    CHECK(!strcmp(what, "clear"));
    CHECK_EQ(storage, 0x40000);
    CHECK_EQ(level, 1);
    CHECK_EQ(layer, 0);
    CHECK(nvn_flash_thumb_of(7, 1, &what, &storage, &level, &layer));
    CHECK(!strcmp(what, "clear"));
    CHECK_EQ(layer, 1);
    CHECK(nvn_flash_thumb_of(7, 2, &what, &storage, &level, &layer));
    CHECK(!strcmp(what, "pass"));
    CHECK_EQ(storage, 0x10000);
    CHECK(!nvn_flash_thumb_of(7, 3, &what, &storage, &level, &layer));
    CHECK(!nvn_flash_thumb_of(6, 0, &what, &storage, &level, &layer));
    CHECK_EQ(g_blits, 3u);
    teardown(&f);
    unsetenv("RELIFT_NVN_FLASH");
    rmdir(dir);
}

TEST(nvn_calibrated_timestamps_take_the_khr_extension_else_the_ext_one)
{
    VkExtensionProperties e[3];
    memset(e, 0, sizeof e);
    snprintf(e[0].extensionName, sizeof e[0].extensionName, "VK_KHR_swapchain");
    CHECK_EQ(nvn_vk_calibrated_pick(e, 1), 0);
    snprintf(e[1].extensionName, sizeof e[1].extensionName, "VK_EXT_calibrated_timestamps");
    CHECK_EQ(nvn_vk_calibrated_pick(e, 2), 'E');
    snprintf(e[2].extensionName, sizeof e[2].extensionName, "VK_KHR_calibrated_timestamps");
    CHECK_EQ(nvn_vk_calibrated_pick(e, 3), 'K');
}
