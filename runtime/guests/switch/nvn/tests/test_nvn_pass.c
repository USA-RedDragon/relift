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
    unsigned begins, ends, barriers;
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

/* The fixture records no dispatch: each nvn_vk_dispatched() is followed by nvn_vk_call_note(), the call the real one made. */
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
    if (src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && dst == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
        calls.barriers++;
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 1, 1, true);
    nvn_vk_dispatch_buffer(0x200000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 1, true, 0, 1, true);
    nvn_vk_dispatch_buffer(0x300000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, false, 0, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x200000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x2000f0, 0x10, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 1, true, 0, 0, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, false, 0, 0, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 1, true, 0, 0, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 0, false, 1, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
        nvn_vk_call_note();
        if (face == 0)
            before = calls.barriers;
    }
    CHECK_EQ(calls.barriers, before);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&cube, 0, true, 5, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_anywhere();
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x900000, 0x100, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_image(&img, 0, true, 0, 1, false);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    unsigned before = calls.barriers;
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x300000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before + 1);
    nvn_cmd mode = { .op = NVN_CMD_SET_COMPUTE_OVERLAP_MODE, .x = { 0, 1 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &mode), RL_OK);
    CHECK_EQ(f.st.compute_overlap, 1u);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x400000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
    CHECK_EQ(calls.barriers, before + 1);
    mode.x[1] = 0;
    CHECK_EQ(nvn_draw_cmd(&f.r, &mode), RL_OK);
    nvn_vk_dispatch_reset();
    nvn_vk_dispatch_buffer(0x500000, 0x100, true);
    CHECK(nvn_vk_begin_dispatch(&f.r));
    nvn_vk_dispatched();
    nvn_vk_call_note();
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
    nvn_vk_call_note();
    note('D');
}

static VkClearColorValue workload_color;

static void workload_clear(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *rr)
{
    (void)cb, (void)na, (void)nr, (void)rr;
    workload_color = a->clearValue.color;
    note('C');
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
