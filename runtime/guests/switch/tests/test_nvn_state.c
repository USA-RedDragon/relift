/**
 * @file test_nvn_state.c
 * @brief The command buffer state setters that record into relift's command
 * stream and what replay keeps of them: the sample mask, alpha reference,
 * point size, render enable, patch size, tessellation levels, viewport swizzles,
 * conservative dilate and provoking vertex. Each test records the procs as
 * lifted code calls them, then replays the command set onto a queue's draw
 * state (no host device needed: the setters only change state).
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_module.h"
#include "nvn/nvn_pipe.h"
#include "nvn_index_test.h"
#include "nvn/nvn_sched.h"
#include "nvn/nvn_watch.h"
#include "nvn/nvn.h"
#include "nvn/nvn_async.h"
#include "tc.h"
#include "vkdev.h"

#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/scene_upscale.h>
#include <relift/sceneup.h>

#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <ftw.h>
#include <pthread.h>
#include <time.h>

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = RET;
    return fn(c, t_mem());
}

static uint64_t bits(float x)
{
    uint32_t v;
    memcpy(&v, &x, sizeof v);
    return v;
}

/** @brief Declares c, heap and cb: a context with a command buffer recording. */
#define RECORDING(c, heap, cb)                                                                                         \
    rl_ctx *c = t_boot(NULL);                                                                                          \
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;                                                           \
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);                                           \
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);                                \
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET)

/** @brief Declares s: the command set recording ended with. */
#define FINISHED(s, c, cb)                                                                                             \
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);                                            \
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);                                                                      \
    CHECK(s != NULL)

/** @brief Replays every command of s onto st. */
static void replay_state(const nvn_cmdset *s, nvn_gfx *st)
{
    replay r = { .s = s, .st = st };
    for (uint32_t i = 0; i < s->n; i++)
        CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[i]), RL_OK);
}

TEST(nvn_sample_mask_alpha_ref_and_point_size_record_their_values)
{
    RECORDING(c, heap, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSampleMask, cb, 0x1ffff5, 0, 0), RET);
    c->v[0].d[0] = bits(0.5f);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetAlphaRef, cb, 0, 0, 0), RET);
    c->v[0].d[0] = bits(4.0f);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetPointSize, cb, 0, 0, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    CHECK_EQ(s->cmds[0].op, NVN_CMD_SET_SAMPLE_MASK);
    CHECK_EQ(s->cmds[1].op, NVN_CMD_SET_ALPHA_REF);
    CHECK_EQ(s->cmds[2].op, NVN_CMD_SET_POINT_SIZE);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(st.sample_mask, 0xffff);
    CHECK_EQ(bits(st.point_size), bits(1.0f));
    CHECK_EQ(bits(st.alpha_ref), bits(0.0f));
    replay_state(s, &st);
    CHECK_EQ(st.sample_mask, 0xfff5);
    CHECK_EQ(bits(st.alpha_ref), bits(0.5f));
    CHECK_EQ(bits(st.point_size), bits(4.0f));
}

TEST(nvn_render_enable_follows_the_last_of_enable_and_conditional)
{
    RECORDING(c, heap, cb);
    uint64_t counters = heap + 0x1000;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnableConditional, cb, 1, counters, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnableConditional, cb, 7, counters + 64, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnableConditional, cb, 0, counters, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 5);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(st.render_mode, NVN_RENDER_ALWAYS);
    replay r = { .s = s, .st = &st };
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[0]), RL_OK);
    CHECK_EQ(st.render_mode, NVN_RENDER_NEVER);
    bool run = true;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(!run);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[1]), RL_OK);
    CHECK_EQ(st.render_mode, NVN_RENDER_IF_NOT_EQUAL);
    CHECK_EQ(st.render_addr, counters);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[2]), RL_OK);
    CHECK_EQ(st.render_mode, NVN_RENDER_IF_NOT_EQUAL);
    CHECK_EQ(st.render_addr, counters);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[3]), RL_OK);
    CHECK_EQ(st.render_mode, NVN_RENDER_ALWAYS);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[4]), RL_OK);
    CHECK_EQ(st.render_mode, NVN_RENDER_IF_EQUAL);
}

TEST(nvn_conditional_render_compares_the_two_counters)
{
    RECORDING(c, heap, cb);
    uint64_t counters = heap + 0x1000;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    st.render_addr = counters;
    bool run;
    rl_st64(t_mem(), counters, 0x1234);
    rl_st64(t_mem(), counters + 8, 111);
    rl_st64(t_mem(), counters + 16, 0x1234);
    rl_st64(t_mem(), counters + 24, 222);
    st.render_mode = NVN_RENDER_IF_EQUAL;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(run);
    st.render_mode = NVN_RENDER_IF_NOT_EQUAL;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(!run);
    rl_st64(t_mem(), counters + 16, 0);
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(run);
    st.render_mode = NVN_RENDER_IF_EQUAL;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(!run);
    st.render_mode = NVN_RENDER_ALWAYS;
    CHECK_EQ(nvn_draw_render_enabled(&r, &run), RL_OK);
    CHECK(run);
}

TEST(nvn_a_draw_with_render_disabled_does_nothing)
{
    RECORDING(c, heap, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 0, 0, 0), RET);
    c->x[4] = 3;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 2);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay_state(s, &st);
    CHECK_EQ(st.render_mode, NVN_RENDER_NEVER);
}

TEST(nvn_tessellation_levels_and_viewport_swizzles_keep_the_arrays_they_point_at)
{
    RECORDING(c, heap, cb);
    float inner[2] = { 2.0f, 3.0f }, outer[4] = { 4.0f, 5.0f, 6.0f, 7.0f };
    memcpy(t_mem() + heap + 0x2000, inner, sizeof inner);
    memcpy(t_mem() + heap + 0x2100, outer, sizeof outer);
    uint32_t sw[8] = { 1, 2, 4, 6, 0, 3, 5, 7 };
    memcpy(t_mem() + heap + 0x2200, sw, sizeof sw);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetInnerTessellationLevels, cb, heap + 0x2000, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetOuterTessellationLevels, cb, heap + 0x2100, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetViewportSwizzles, cb, 1, 2, heap + 0x2200), RET);
    memset(t_mem() + heap + 0x2000, 0, 0x300);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK_EQ(bits(st.tess_inner[0]), bits(1.0f));
    CHECK_EQ(bits(st.tess_outer[3]), bits(1.0f));
    replay_state(s, &st);
    CHECK_EQ(bits(st.tess_inner[0]), bits(2.0f));
    CHECK_EQ(bits(st.tess_inner[1]), bits(3.0f));
    CHECK_EQ(bits(st.tess_outer[0]), bits(4.0f));
    CHECK_EQ(bits(st.tess_outer[3]), bits(7.0f));
    CHECK_EQ(st.viewport_swizzle[0], NVN_VIEWPORT_SWIZZLE_IDENTITY);
    CHECK_EQ(st.viewport_swizzle[1], 1u | 2u << 4 | 4u << 8 | 6u << 12);
    CHECK_EQ(st.viewport_swizzle[2], 0u | 3u << 4 | 5u << 8 | 7u << 12);
    CHECK_EQ(st.viewport_swizzle[3], NVN_VIEWPORT_SWIZZLE_IDENTITY);
}

TEST(nvn_blend_color_is_the_four_floats_its_argument_points_at)
{
    RECORDING(c, heap, cb);
    float color[4] = { 0.25f, 0.5f, 0.75f, 0.125f };
    memcpy(t_mem() + heap + 0x2000, color, sizeof color);
    /* the float argument registers hold something else, as they do when the game calls it */
    for (int i = 0; i < 4; i++)
        c->v[i].d[0] = bits(9.0f + (float)i);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetBlendColor, cb, heap + 0x2000, 0, 0), RET);
    memset(t_mem() + heap + 0x2000, 0, sizeof color);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 1);
    CHECK_EQ(s->cmds[0].op, NVN_CMD_SET_BLEND_COLOR);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay_state(s, &st);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(bits(st.blend_color[i]), bits(color[i]));
}

TEST(nvn_conservative_dilate_is_quarter_pixels_to_three)
{
    static const struct {
        float dilate;
        uint32_t quarters;
    } cases[] = { { 0.0f, 0 }, { -1.0f, 0 }, { 0.1f, 1 }, { 0.25f, 1 }, { 0.26f, 2 }, { 0.5f, 2 },
                  { 0.75f, 3 }, { 2.0f, 3 }, { NAN, 0 } };
    const unsigned n = sizeof cases / sizeof cases[0];
    RECORDING(c, heap, cb);
    for (unsigned i = 0; i < n; i++) {
        c->v[0].d[0] = bits(cases[i].dilate);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetConservativeRasterDilate, cb, 0, 0, 0), RET);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, n);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .s = s, .st = &st };
    for (unsigned i = 0; i < n; i++) {
        CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[i]), RL_OK);
        CHECK_EQ(st.conservative_dilate, cases[i].quarters);
    }
}

TEST(nvn_patch_size_replays_each_recorded_count)
{
    RECORDING(c, heap, cb);
    const uint32_t sizes[] = { 3, 4, 3 };
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetPatchSize, cb, sizes[i], 0, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .s = s, .st = &st };
    nvn_stats_reset(NULL, true);
    for (unsigned i = 0; i < 3; i++) {
        nvn_stats_begin();
        CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[i]), RL_OK);
        nvn_stats_end(NVN_CMD_SET_PATCH_SIZE, RL_OK, false);
        CHECK_EQ(st.patch_points, sizes[i]);
    }
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_PATCH_SIZE, NVN_STATS_OK), 3);
    nvn_stats_reset(NULL, false);
}

TEST(nvn_provoking_vertex_and_the_no_effect_setters_replay)
{
    RECORDING(c, heap, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetProvokingVertexMode, cb, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetGeometryProcessingMode, cb, 1, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindCoverageModulationTable, cb, heap + 0x2000, 0, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    CHECK(!st.provoking_last);
    replay_state(s, &st);
    CHECK(st.provoking_last);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetProvokingVertexMode, cb, 0, 0, 0), RET);
    FINISHED(s2, c, cb);
    replay_state(s2, &st);
    CHECK(!st.provoking_last);
}

static int depth, begins, ends;
static char labels[8][32], named[32];

static void RLVK_CALL begin_label(VkCommandBuffer cb, const VkDebugUtilsLabelEXT *info)
{
    (void)cb;
    CHECK(depth >= 0 && depth < 8);
    snprintf(labels[depth++], sizeof labels[0], "%s", info->pLabelName);
    begins++;
}

static void RLVK_CALL end_label(VkCommandBuffer cb)
{
    (void)cb;
    CHECK(depth > 0);
    depth--;
    ends++;
}

static VkResult RLVK_CALL name_object(VkDevice device, const VkDebugUtilsObjectNameInfoEXT *info)
{
    (void)device;
    if (info->objectType == VK_OBJECT_TYPE_IMAGE && info->objectHandle == 42)
        snprintf(named, sizeof named, "%s", info->pObjectName);
    return VK_SUCCESS;
}

static rlvk_proc RLVK_CALL label_proc(rlvk_handle instance, const char *name)
{
    (void)instance;
    if (!strcmp(name, "vkCmdEndDebugUtilsLabelEXT"))
        return (rlvk_proc)end_label;
    if (!strcmp(name, "vkSetDebugUtilsObjectNameEXT"))
        return (rlvk_proc)name_object;
    return (rlvk_proc)begin_label;
}

static _Thread_local unsigned *sched_alloc_probe;
void *nvn_sched_test_realloc(void *ptr, size_t size);
void *nvn_sched_test_realloc(void *ptr, size_t size)
{
    if (sched_alloc_probe)
        ++*sched_alloc_probe;
    return realloc(ptr, size);
}

TEST(nvn_deferred_snapshot_does_not_allocate_a_flat_view_of_nonbind_packets)
{
    RECORDING(c, heap, cb);
    for (unsigned i = 0; i < 257; i++)
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetStencilRef, cb, 1, i, 0), RET);
    FINISHED(plain, c, cb);
    nvn_deferred_snap snap;
    unsigned allocations = 0;
    sched_alloc_probe = &allocations;
    nvn_deferred_take(&snap, t_mem(), plain);
    sched_alloc_probe = NULL;
    CHECK_EQ(snap.n, 0);
    CHECK(!snap.e && !snap.at && !snap.bytes);
    CHECK_EQ(allocations, 0);
}

TEST(nvn_deferred_snapshot_preserves_nested_bind_order_and_bytes)
{
    RECORDING(c, heap, cb);
    uint64_t addr = heap + 0x100000;
    CHECK(nvn_pool_make(heap + 0x100, addr, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap + 0x100);
    uint8_t expected[48];
    for (unsigned i = 0; i < sizeof expected; i++)
        expected[i] = (uint8_t)(i * 13 + 3);
    memcpy(t_mem() + addr, expected, sizeof expected);
    c->x[4] = gpu + 16;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindUniformBuffersDeferred, cb, 0, 2, 2), RET);
    FINISHED(inner, c, cb);
    rl_st64(t_mem(), heap + 0x1f00, c->x[0]);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    c->x[4] = gpu;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindUniformBuffersDeferred, cb, 0, 0, 1), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, cb, 1, heap + 0x1f00, 0), RET);
    FINISHED(outer, c, cb);
    nvn_deferred_snap snap;
    uint32_t inner_refs = atomic_load(&inner->refs);
    nvn_deferred_take(&snap, t_mem(), outer);
    CHECK_EQ(atomic_load(&inner->refs), inner_refs + 1);
    memset(t_mem() + addr, 0, sizeof expected);
    CHECK_EQ(snap.n, 2);
    CHECK(snap.e[0] == &outer->cmds[0] && snap.e[1] == &inner->cmds[0]);
    CHECK_EQ(snap.at[0], 0);
    CHECK_EQ(snap.at[1], 16);
    CHECK(!memcmp(snap.bytes, expected, sizeof expected));
    nvn_deferred_drop(&snap);
    CHECK_EQ(atomic_load(&inner->refs), inner_refs);
}

TEST(nvn_replay_stacks_fit_below_occupied_code_top)
{
    t_boot(NULL);
    uint64_t hp = hos.vm.host_page, top = 0;
    CHECK_EQ(rl_hos_reserve_code_top(hos.lay.code_start, hp, &top), KR_SUCCESS);
    CHECK_EQ(rl_hos_reserved_set(top, hp, RL_VM_RW, RL_VM_FRESH), 0);
    t_mem()[top] = 73;
    uint64_t base = 0x9000000ull, lo, hi;
    const rl_switch_hook *hooks = rl_nvn_switch_hook();
    CHECK_EQ(hooks->start(hooks->user, &base), 0);
    nvn_par_stack_block(&lo, &hi);
    CHECK(lo >= base && lo < hi);
    CHECK_EQ(hi, top);
    CHECK_EQ(t_mem()[top], 73);
}

TEST(nvn_inline_copy_keeps_nested_debug_text_in_destination_storage)
{
    RECORDING(c, heap, cb);
    uint64_t base = 0x9000000ull, args = heap + 0x1f00, label = heap + 0x2000;
    const rl_switch_hook *hooks = rl_nvn_switch_hook();
    CHECK_EQ(hooks->start(hooks->user, &base), 0);
    rl_dispatch_view(c);
    rlvk_dev core = { .debug_utils = true, .gipa = label_proc };
    nvn_label_init(&core);
    strcpy((char *)t_mem() + label, "immutable");
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPushDebugGroupDynamic, cb, 7, label, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPopDebugGroupId, cb, 7, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t inner = c->x[0];
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommand, cb, inner, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t outer = c->x[0];
    rl_st64(t_mem(), args, outer);
    uint64_t dst = cb + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, dst, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, dst, 0, 0, 0), RET);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferCopyCommands", (uint64_t[]){dst, 1, args}, 3, NULL), RL_OK);
    nvn_cmdset_free(inner);
    nvn_cmdset_free(outer);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferFinalize, cb, 0, 0, 0), RET);
    memset(t_mem() + label, 0, 10);
    rl_st64(t_mem(), args, 0);
    FINISHED(set, c, dst);
    CHECK_EQ(set->n, 2);
    replay stream = { .s = set };
    nvn_label_event(&stream, (VkCommandBuffer)1, &set->cmds[0]);
    CHECK_EQ(depth, 1);
    CHECK(!strcmp(labels[0], "immutable"));
    nvn_label_event(&stream, (VkCommandBuffer)1, &set->cmds[1]);
    CHECK_EQ(depth, 0);
}

TEST(nvn_debug_labels_snapshot_names_and_balance_engine_domains)
{
    RECORDING(c, heap, cb);
    uint64_t str = heap + 0x800, tex = heap + 0x1000;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPushDebugGroup, cb, 7, 0, 0), RET);
    rlvk_dev core = { .debug_utils = true, .gipa = label_proc };
    nvn_label_init(&core);
    strcpy((char *)t_mem() + str, "scene");
    CHECK(nvn_obj_publish(nvn_obj_new(tex, NVN_TEXTURE, sizeof(nvn_obj))));
    CHECK_EQ(call(c, nvnh_nvnTextureSetDebugLabel, tex, str, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPushDebugGroupDynamic, cb, 7, str, 0), RET);
    strcpy((char *)t_mem() + str, "sky");
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPushDebugGroupGraphics, cb, 7, str, 0), RET);
    strcpy((char *)t_mem() + str, "blur");
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPushDebugGroupCompute, cb, 7, str, 0), RET);
    strcpy((char *)t_mem() + str, "overwritten");
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPopDebugGroupCompute, cb, 8, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPopDebugGroupCompute, cb, 7, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPopDebugGroupGraphics, cb, 7, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferPopDebugGroupId, cb, 7, 0, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 7);
    nvn_label_apply(tex, NVN_TEXTURE, VK_OBJECT_TYPE_IMAGE, 42);
    CHECK(!strcmp(named, "scene"));
    replay stream = { .s = s };
    for (unsigned i = 0; i < s->n; i++) {
        nvn_label_event(&stream, (VkCommandBuffer)1, &s->cmds[i]);
        if (i < 6)
            CHECK(!strcmp(labels[0], "scene"));
        if (i == 1)
            CHECK(depth == 2 && !strcmp(labels[1], "sky"));
        if (i == 2 || i == 3)
            CHECK(depth == 2 && !strcmp(labels[1], "blur"));
        if (i == 4)
            CHECK_EQ(depth, 1);
    }
    CHECK_EQ(depth, 0);
    CHECK_EQ(begins, ends);
    nvn_label_finish(&stream);
}

static bool named_without_lock;

static VkResult RLVK_CALL name_object_locked(VkDevice device, const VkDebugUtilsObjectNameInfoEXT *info)
{
    (void)device;
    (void)info;
    /* The lock is not recursive: a thread that can take it here was not holding it while naming the object. */
    if (pthread_mutex_trylock(&g.lock) == 0) {
        pthread_mutex_unlock(&g.lock);
        named_without_lock = true;
    }
    return VK_SUCCESS;
}

static rlvk_proc RLVK_CALL locked_label_proc(rlvk_handle instance, const char *name)
{
    (void)instance;
    return !strcmp(name, "vkSetDebugUtilsObjectNameEXT") ? (rlvk_proc)name_object_locked : label_proc(instance, name);
}

TEST(nvn_debug_names_of_the_device_and_queue_go_out_under_the_nvn_lock)
{
    RECORDING(c, heap, cb);
    (void)cb;
    uint64_t str = heap + 0x800, dev = heap + 0x1000, queue = heap + 0x1100;
    rlvk_dev core = { .debug_utils = true, .gipa = locked_label_proc };
    nvn_label_init(&core);
    VkDevice saved_dev = g.dev;
    VkQueue saved_queue = g.queue;
    g.dev = (VkDevice)(uintptr_t)1;
    g.queue = (VkQueue)(uintptr_t)2;
    strcpy((char *)t_mem() + str, "named");
    CHECK(nvn_obj_publish(nvn_obj_new(dev, NVN_DEVICE, sizeof(nvn_obj))));
    CHECK(nvn_obj_publish(nvn_obj_new(queue, NVN_QUEUE, sizeof(nvn_obj))));
    named_without_lock = false;
    CHECK_EQ(call(c, nvnh_nvnDeviceSetDebugLabel, dev, str, 0, 0), RET);
    CHECK(!named_without_lock);
    CHECK_EQ(call(c, nvnh_nvnQueueSetDebugLabel, queue, str, 0, 0), RET);
    CHECK(!named_without_lock);
    g.dev = saved_dev;
    g.queue = saved_queue;
}

TEST(nvn_debug_group_procs_for_either_engine_are_implemented)
{
    static const char *const implemented[] = {
#define NVN_NAME(n) #n,
        NVN_PROCS(NVN_NAME)
#undef NVN_NAME
    };
    static const char *const want[] = { "nvnCommandBufferPushDebugGroupCompute", "nvnCommandBufferPushDebugGroupGraphics",
                                        "nvnCommandBufferPopDebugGroupCompute", "nvnCommandBufferPopDebugGroupGraphics" };
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
        bool found = false;
        for (unsigned j = 0; j < sizeof implemented / sizeof implemented[0]; j++)
            found |= !strcmp(implemented[j], want[i]);
        CHECK(found);
    }
}

/** @brief Declares gpu and mem: a memory pool imported into the host device, or returns when there is none. */
#define IMPORTED_POOL(c, heap, gpu, mem, name)                                                                         \
    uint64_t mem = (heap) + 0x100000, gpu;                                                                             \
    do {                                                                                                               \
        if (!T_NEED_NVN_READY())                                                                                \
            return;                                                                                                    \
        CHECK(nvn_pool_make((heap) + 0x100, mem, 0x10000, 0x18c));                                                     \
        gpu = nvn_pool_gpu((heap) + 0x100);                                                                            \
        CHECK(gpu != mem);                                                                                              \
    } while (0)

static void update_uniform_buffer(rl_ctx *c, uint64_t cb, uint64_t gpu, uint64_t offset, uint64_t data, uint64_t size)
{
    c->x[0] = cb;
    c->x[1] = gpu;
    c->x[2] = 0x1000;
    c->x[3] = offset;
    c->x[4] = size;
    c->x[5] = data;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferUpdateUniformBuffer(c, t_mem()), RET);
}

/* The indirect record is decoded before render enable is tested. Disable rendering so this needs no shaders. */
TEST(nvn_an_indirect_draw_waits_for_a_clear_in_its_own_range)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_an_indirect_draw_waits_for_a_clear_in_its_own_range);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 6), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, gpu, 0), RET);
    FINISHED(s, c, cb);
    bool gpu_indirect = g.indirect_first_instance;
    g.indirect_first_instance = false;
    for (int par = 0; par <= 1; par++) {
        uint64_t before[3], after[3], t0, j0, t1, j1;
        memset(t_mem() + mem, 0, 16);
        rl_st32(t_mem(), mem, 3);
        rl_st32(t_mem(), mem + 4, 1);
        nvn_vk_par_counts(&t0, &j0);
        nvn_draw_indirect_counts(before);
        uint64_t submitted = nvn_vk_submitted(), finished = nvn_vk_finished();
        nvn_vk_par_force(par, 1);
        nvn_rec_test_mode(2, true);
        int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
        CHECK(nvn_vk_settle());
        nvn_rec_test_mode(-1, true);
        nvn_vk_par_force(-1, 1);
        CHECK_EQ(rc, RL_OK);
        nvn_vk_par_counts(&t1, &j1);
        nvn_draw_indirect_counts(after);
        CHECK_EQ(rl_ld32(t_mem(), mem), 6u);
        CHECK_EQ(t1 - t0, (uint64_t)par);
        /* The fill lands eventually either way. Its consumer must wait, not read the old three vertices. */
        CHECK_EQ(j1 - j0, 0u);
        /* The refused worker flush does not submit a second batch or complete a second settle. */
        CHECK_EQ(nvn_vk_submitted() - submitted, 1u);
        CHECK_EQ(nvn_vk_finished() - finished, 1u);
        CHECK_EQ(after[0] - before[0], 1u);
        CHECK_EQ(after[1] - before[1], 0u);
        CHECK_EQ(after[2] - before[2], 0u);
    }
    g.indirect_first_instance = gpu_indirect;
}

TEST(nvn_clear_buffer_in_a_pool_fills_the_value_in_command_order)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_clear_buffer_in_a_pool_fills_the_value_in_command_order);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x100, 32, 0xa1b2c3d4), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 0x100, gpu + 0x200, 16), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x110, 16, 0x01020304), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    memset(t_mem() + mem, 0, 0x1000);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned i = 0; i < 16; i++) {
        CHECK_EQ(t_mem()[mem + 0x100 + i], (uint8_t)(0xa1b2c3d4u >> (8 * (i % 4))));
        CHECK_EQ(t_mem()[mem + 0x200 + i], (uint8_t)(0xa1b2c3d4u >> (8 * (i % 4))));
        CHECK_EQ(t_mem()[mem + 0x110 + i], (uint8_t)(0x01020304u >> (8 * (i % 4))));
    }
}

/** A conditional render whose counters a batch in flight may write: the device compares them where the queue reaches the draw. */
TEST(nvn_a_conditional_render_behind_a_batch_in_flight_compares_the_counters_on_the_device)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_conditional_render_behind_a_batch_in_flight_compares_the_counters_on_the_device);
    (void)gpu;
    if (!T_NEED_FEATURE("conditional rendering", g.cond_render))
        return;
    CHECK_EQ(nvn_counters_cond_mem_check(t_mem(), mem + 0x400), 0);
}

/** A buffer texture read through the arena while a batch that may write anywhere is in flight: no wait, one check, no mismatch. */
TEST(nvn_a_buffer_texture_read_without_waiting_keeps_bytes_the_writer_left_alone)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_read_without_waiting_keeps_bytes_the_writer_left_alone);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 0), 0);
}

/** The batch in flight really rewrites the bytes on the device after the read, and no CPU write follows: the check finds them changed and the copy takes the writer's bytes. */
TEST(nvn_a_buffer_texture_rewritten_on_the_device_after_a_read_without_waiting_takes_the_new_bytes)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_rewritten_on_the_device_after_a_read_without_waiting_takes_the_new_bytes);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 1), 0);
}

/** With RELIFT_NVN_POOL_TEX_DEVICE, copied from its pool on the device after the writer in queue order, a buffer texture needs no CPU read: no wait, no check, the writer's bytes. */
TEST(nvn_a_buffer_texture_in_a_pool_read_without_waiting_takes_what_the_device_wrote)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_in_a_pool_read_without_waiting_takes_what_the_device_wrote);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 2), 0);
}

/** A program key that differs at the check stops before the batch is submitted. */
TEST(nvn_a_program_keyed_without_waiting_that_changed_stops_before_its_batch_is_submitted)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_program_keyed_without_waiting_that_changed_stops_before_its_batch_is_submitted);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 3), 0);
}

/** Without RELIFT_NVN_POOL_TEX_DEVICE the same texture waits for the writer at the read, and takes the same texels as the copy made without waiting. */
TEST(nvn_a_buffer_texture_in_a_pool_that_waits_for_its_writer_takes_the_same_bytes)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_in_a_pool_that_waits_for_its_writer_takes_the_same_bytes);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 4), 0);
}

/** The guest CPU writes the texture's second page after the read, the writer only bytes on its first: the check takes the writer's bytes there and keeps the second page's bytes as read, not the CPU's later ones. */
TEST(nvn_a_buffer_texture_read_without_waiting_keeps_its_bytes_past_a_later_cpu_write)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_read_without_waiting_keeps_its_bytes_past_a_later_cpu_write);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 5), 0);
}

/** The guest CPU writes a page of the texture after the read that the writer may also write: the bytes after the writer cannot be told from the CPU's, so the submit stops with a report. */
TEST(nvn_a_buffer_texture_written_by_its_writer_and_later_by_the_cpu_stops_before_its_batch_is_submitted)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_buffer_texture_written_by_its_writer_and_later_by_the_cpu_stops_before_its_batch_is_submitted);
    (void)gpu;
    CHECK_EQ(nvn_vk_spec_check(t_mem(), heap + 0x100, mem, 6), 0);
}

TEST(nvn_update_uniform_buffer_in_a_pool_lands_in_the_order_the_commands_run)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_update_uniform_buffer_in_a_pool_lands_in_the_order_the_commands_run);
    uint64_t data = heap + 0x2000;
    for (unsigned i = 0; i < 16; i++) {
        t_mem()[data + i] = (uint8_t)(0x10 + i);
        t_mem()[data + 16 + i] = (uint8_t)(0x40 + i);
    }
    update_uniform_buffer(c, cb, gpu, 0x100, data, 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 0x100, gpu + 0x200, 16), RET);
    update_uniform_buffer(c, cb, gpu, 0x100, data + 16, 16);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    memset(t_mem() + mem, 0, 0x1000);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned i = 0; i < 16; i++) {
        CHECK_EQ(t_mem()[mem + 0x200 + i], 0x10 + i);
        CHECK_EQ(t_mem()[mem + 0x100 + i], 0x40 + i);
    }
}

/** @brief The number of times needle is in the file at path (0 when it cannot be read). */
static uint32_t count_in_file(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    static char buf[1 << 16];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    uint32_t k = 0;
    for (const char *p = buf; (p = strstr(p, needle)) != NULL; p += strlen(needle))
        k++;
    return k;
}

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

/** With a frame trace on, the replay notes every command it reaches in the order file, through the direct pump too. */
TEST(nvn_a_traced_replay_notes_every_command_in_the_order_file)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_traced_replay_notes_every_command_in_the_order_file);
    char dir[512];
    const char *base = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/relift-order-XXXXXX", base && *base ? base : "/tmp");
    CHECK(mkdtemp(dir) != NULL);
    char spec[600];
    snprintf(spec, sizeof spec, "%s:0", dir);
    setenv("RELIFT_NVN_TRACE", spec, 1);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSampleMask, cb, 0x5, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x100, 32, 0x11223344), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSampleMask, cb, 0x7, 0, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 3);
    uint64_t pumps = nvn_vk_sched_direct_pumps();
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    nvn_trace_present(NULL);
    CHECK(!nvn_trace_active);
    /* RELIFT_NVN_SCHED_DIRECT is on by default: the run went through the direct pump */
    CHECK(nvn_vk_sched_direct_pumps() > pumps);
    char path[700];
    snprintf(path, sizeof path, "%s/frame-0/order.jsonl", dir);
    CHECK_EQ(count_in_file(path, "\"kind\":\"command\""), 3u);
    CHECK_EQ(count_in_file(path, "\"name\":\"nvnCommandBufferSetSampleMask\""), 2u);
    CHECK_EQ(count_in_file(path, "\"name\":\"nvnCommandBufferClearBuffer\""), 1u);
    CHECK_EQ(count_in_file(path, "\"pos\":2,"), 1u);
    unsetenv("RELIFT_NVN_TRACE");
    CHECK_EQ(nftw(dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
}

/** @brief Records into cb a wait for an event's value to equal value, or a signal writing it (the event is set later). */
static void record_event(rl_ctx *c, uint64_t cb, bool wait, uint32_t value)
{
    c->x[0] = cb;
    c->x[1] = 0;
    c->x[2] = wait ? NVN_EVENT_WAIT_EQUAL : NVN_EVENT_SIGNAL_WRITE;
    c->x[3] = value;
    c->x[4] = 0;
    c->x[5] = value;
    c->x[30] = RET;
    CHECK_EQ((wait ? nvnh_nvnCommandBufferWaitEvent : nvnh_nvnCommandBufferSignalEvent)(c, t_mem()), RET);
}

TEST(nvn_a_command_set_resumed_inside_another_run_is_submitted)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_command_set_resumed_inside_another_run_is_submitted);
    uint64_t data = heap + 0x2000, word = mem + 0x800;
    for (unsigned i = 0; i < 16; i++)
        t_mem()[data + i] = (uint8_t)(0x60 + i);
    record_event(c, cb, true, 1);
    update_uniform_buffer(c, cb, gpu, 0x100, data, 16);
    FINISHED(waiting, c, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    record_event(c, cb, false, 1);
    FINISHED(signaling, c, cb);
    /* No event object exists here: the commands get the event word nvn_event_word would give one. */
    ((nvn_cmd *)&waiting->cmds[0])->x[1] = word;
    ((nvn_cmd *)&signaling->cmds[0])->x[1] = word;
    memset(t_mem() + mem, 0, 0x1000);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, waiting), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(t_mem()[mem + 0x100], 0);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x900, signaling), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(t_mem(), word), 1);
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(t_mem()[mem + 0x100 + i], 0x60 + i);
}

/**
 * A command set queued behind an event by one guest thread and resumed when another thread's submit signals it runs
 * on the signaling thread's context: replay calls driver code and writes scratch below its context's stack pointer,
 * and the first thread may be running guest code on its own stack by then.
 */
TEST(nvn_a_run_resumed_by_another_threads_submit_replays_on_that_thread)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_run_resumed_by_another_threads_submit_replays_on_that_thread);
    uint64_t data = heap + 0x2000, word = mem + 0x800;
    record_event(c, cb, true, 1);
    update_uniform_buffer(c, cb, gpu, 0x100, data, 16);
    FINISHED(waiting, c, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    record_event(c, cb, false, 1);
    FINISHED(signaling, c, cb);
    ((nvn_cmd *)&waiting->cmds[0])->x[1] = word;
    ((nvn_cmd *)&signaling->cmds[0])->x[1] = word;
    memset(t_mem() + mem, 0, 0x1000);
    rl_ctx *other = calloc(1, sizeof *other);
    CHECK(other != NULL);
    memcpy(other, c, sizeof *other);
    other->sp = c->sp - 0x10000;
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, waiting), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(nvn_vk_run(other, t_mem(), heap + 0x900, signaling), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(t_mem(), word), 1);
    CHECK(nvn_vk_exec_ctx() == other);
    free(other);
}

/** @brief One guest thread of the render thread test: submits its set to its queue n times. */
typedef struct rt_submitter {
    rl_ctx *c;
    uint64_t queue, handle;
    uint32_t n;
    int rc;
} rt_submitter;

/* Only when comparing traces, feed the same interleaving to both processes.
 * The ordinary fixture still races the two submitters without this lock. */
static pthread_mutex_t rt_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rt_go = PTHREAD_COND_INITIALIZER;
static int rt_turn;
static void *rt_submit_main(void *arg)
{
    rt_submitter *t = arg;
    bool ordered = getenv("NVN_FIXTURE_TRACE") != NULL;
    int who = (int)((t->queue >> 8) & 1);
    for (uint32_t i = 0; i < t->n && t->rc == RL_OK; i++) {
        if (ordered) {
            pthread_mutex_lock(&rt_lock);
            while (rt_turn != who && rt_turn >= 0)
                pthread_cond_wait(&rt_go, &rt_lock);
            if (rt_turn < 0) {
                pthread_mutex_unlock(&rt_lock);
                break;
            }
        }
        t->rc = nvn_cmd_submit(t->c, t_mem(), t->queue, t->handle);
        if (ordered) {
            rt_turn = t->rc == RL_OK ? 1 - who : -1;
            pthread_cond_signal(&rt_go);
            pthread_mutex_unlock(&rt_lock);
        }
    }
    return NULL;
}

/** @brief Records a set that clears 32 bytes at gpu + at to v and copies the first 16 to gpu + at + 0x200; returns its handle. */
static uint64_t rt_record(rl_ctx *c, uint64_t cb, uint64_t gpu, uint64_t at, uint32_t v)
{
    if (call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0) != RET ||
        call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + at, 32, v) != RET ||
        call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + at, gpu + at + 0x200, 16) != RET ||
        call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0) != RET)
        return 0;
    return c->x[0];
}

/**
 * With the render thread on, two guest threads submitting at once only post jobs: no game thread holds the NVN lock
 * across a device wait (the replay and nvnQueueFinish's settle run on the render thread), and the pool holds the same
 * bytes as when the same submits replay inline on the game's threads.
 */
TEST(nvn_render_thread_submits_of_two_threads_wait_on_the_device_only_on_the_render_thread)
{
    /* the inline arm keeps the lock across its fence waits, so they count as waits under it */
    nvn_vk_lock_poll_force(0);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_render_thread_submits_of_two_threads_wait_on_the_device_only_on_the_render_thread);
    uint64_t h[2] = { rt_record(c, cb, gpu, 0x100, 0xa1b2c3d4), rt_record(c, cb, gpu, 0x400, 0x01020304) };
    CHECK(h[0] && h[1]);
    uint8_t got[2][0x1000];
    for (int arm = 1; arm >= 0; arm--) {
        nvn_render_thread_force(arm);
        memset(t_mem() + mem, 0, 0x1000);
        uint64_t before = nvn_vk_game_lock_device_waits();
        rl_ctx *ctx[2];
        rt_submitter t[2];
        pthread_t th[2];
        for (int k = 0; k < 2; k++) {
            ctx[k] = malloc(sizeof *ctx[k]);
            CHECK(ctx[k] != NULL);
            memcpy(ctx[k], c, sizeof *c);
            ctx[k]->sp = c->sp - 0x10000 * (uint64_t)(k + 1);
            t[k] = (rt_submitter){ ctx[k], heap + 0x800 + 0x100 * (uint64_t)k, h[k], 16, RL_OK };
            CHECK_EQ(pthread_create(&th[k], NULL, rt_submit_main, &t[k]), 0);
        }
        for (int k = 0; k < 2; k++) {
            pthread_join(th[k], NULL);
            CHECK_EQ(t[k].rc, RL_OK);
            free(ctx[k]);
        }
        CHECK_EQ(call(c, nvnh_nvnQueueFinish, heap + 0x800, 0, 0, 0), RET);
        CHECK_EQ(nvn_async_pending(), 0u);
        nvn_render_thread_report(1);
        if (arm)
            CHECK_EQ(nvn_vk_game_lock_device_waits() - before, 0u);
        else
            CHECK(nvn_vk_game_lock_device_waits() > before);
        memcpy(got[arm], t_mem() + mem, 0x1000);
    }
    nvn_render_thread_force(-1);
    nvn_vk_lock_poll_force(-1);
    for (unsigned i = 0; i < 16; i++) {
        CHECK_EQ(got[1][0x300 + i], (uint8_t)(0xa1b2c3d4u >> (8 * (i % 4))));
        CHECK_EQ(got[1][0x600 + i], (uint8_t)(0x01020304u >> (8 * (i % 4))));
    }
    CHECK(!memcmp(got[0], got[1], sizeof got[0]));
}

/**
 * A submit whose last command comes from a called set lets go of the set it held, not the called one: the called set
 * stays alive under its handle (Scarlet's boot freed a called set still in the table and crashed in the next
 * EndRecording).
 */
TEST(nvn_a_finished_submit_releases_the_set_it_held_not_the_last_called_one)
{
    /* a submit runs on the host device: with none, the replay stops the game, as it should */
    if (!T_NEED_NVN_READY()) {
        return;
    }
    RECORDING(c, heap, cb);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetSampleMask, cb, 0xffff, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t inner = c->x[0], handles = heap + 0x1000;
    rl_st64(t_mem(), handles, inner);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCallCommands, cb, 1, handles, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t outer = c->x[0];
    const nvn_cmdset *si = nvn_cmdset_acquire(inner), *so = nvn_cmdset_acquire(outer);
    CHECK(si != NULL && so != NULL);
    uint32_t ri = atomic_load(&((nvn_cmdset *)si)->refs), ro = atomic_load(&((nvn_cmdset *)so)->refs);
    CHECK_EQ(nvn_cmd_submit(c, t_mem(), heap + 0x800, outer), RL_OK);
    CHECK_EQ(call(c, nvnh_nvnQueueFinish, heap + 0x800, 0, 0, 0), RET);
    CHECK_EQ(atomic_load(&((nvn_cmdset *)si)->refs), ri);
    CHECK_EQ(atomic_load(&((nvn_cmdset *)so)->refs), ro);
    nvn_cmdset_release(si);
    nvn_cmdset_release(so);
}

static _Atomic uint32_t rt_exits, rt_stop_code;
static void rt_exit_hook(uint32_t code)
{
    atomic_store(&rt_stop_code, code);
    atomic_fetch_add(&rt_exits, 1);
}

/** A submit that stops on the render thread ends the game, as it does when the game's own thread replays it. */
TEST(nvn_a_stop_on_the_render_thread_ends_the_game)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    /* a color clear with no render target set stops the replay */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 0xf), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t h = c->x[0];
    rl_set_exit_hook(rt_exit_hook);
    atomic_store(&rt_exits, 0);
    nvn_render_thread_force(1);
    CHECK_EQ(nvn_cmd_submit(c, t_mem(), heap + 0x800, h), RL_OK);
    CHECK_EQ(call(c, nvnh_nvnQueueFinish, heap + 0x800, 0, 0, 0), RET);
    nvn_render_thread_force(-1);
    rl_set_exit_hook(NULL);
    CHECK_EQ(atomic_load(&rt_exits), 1u);
}

typedef struct failed_queue_retry {
    rl_ctx submit, fence;
    const nvn_cmdset *set;
    uint64_t queue;
    int submit_rc, fence_rc;
    bool posted;
} failed_queue_retry;

static void failed_queue_retry_run(void *arg)
{
    failed_queue_retry *r = arg;
    r->submit_rc = nvn_vk_run(&r->submit, t_mem(), r->queue, r->set);
    r->fence_rc = nvn_vk_queue_sync(&r->fence, t_mem(), r->queue, 0, false);
}

static void *failed_queue_retry_thread(void *arg)
{
    failed_queue_retry_run(arg);
    return NULL;
}

TEST(nvn_a_failed_queue_head_does_not_park_finish_or_block_another_queue)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), cb = heap + 0x400, failed = heap + 0x800, other = heap + 0x900;
    uint64_t word = heap + 0xa00;
    CHECK(heap);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap, 0xf), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    uint64_t bad = c->x[0];
    nvn_cmdset *good = calloc(1, sizeof *good + sizeof(nvn_cmd));
    CHECK(good);
    good->refs = 1;
    good->n = 1;
    good->cmds[0] = (nvn_cmd){ .op = NVN_CMD_SIGNAL_EVENT, .x = { 0, word, NVN_EVENT_SIGNAL_WRITE, 0, 0, 42 } };
    rl_st32(t_mem(), word, 0);
    rl_set_exit_hook(rt_exit_hook);
    atomic_store(&rt_exits, 0);
    nvn_render_thread_force(1);
    int first = nvn_cmd_submit(c, t_mem(), failed, bad);
    nvn_async_drain();
    uint64_t waits = nvn_vk_replay_waits();
    uint64_t finish = call(c, nvnh_nvnQueueFinish, failed, 0, 0, 0);
    failed_queue_retry direct = { .submit = *c, .fence = *c, .set = good, .queue = failed };
    failed_queue_retry async = direct;
    pthread_t retry;
    CHECK_EQ(pthread_create(&retry, NULL, failed_queue_retry_thread, &direct), 0);
    pthread_join(retry, NULL);
    async.posted = nvn_async_post_wait("nvnQueueFenceSync", failed_queue_retry_run, &async);
    int second = nvn_vk_run(c, t_mem(), other, good);
    uint64_t other_finish = call(c, nvnh_nvnQueueFinish, other, 0, 0, 0);
    nvn_cmdset_release(good);
    nvn_render_thread_force(-1);
    rl_set_exit_hook(NULL);
    CHECK_EQ(first, RL_OK);
    CHECK_EQ(finish, RET);
    CHECK_EQ(second, RL_OK);
    CHECK_EQ(other_finish, RET);
    CHECK(async.posted);
    CHECK_EQ(direct.submit_rc, RL_PENDING);
    CHECK_EQ(direct.fence_rc, RL_PENDING);
    CHECK_EQ(direct.submit.pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(direct.fence.pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(async.submit_rc, RL_PENDING);
    CHECK_EQ(async.fence_rc, RL_PENDING);
    CHECK_EQ(async.submit.pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(async.fence.pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(rl_ld32(t_mem(), word), 42);
    CHECK_EQ(nvn_vk_replay_waits(), waits);
    CHECK_EQ(atomic_load(&rt_exits), 1u);
    CHECK_EQ(atomic_load(&rt_stop_code), RL_EXIT_SOFTWARE);
}

TEST(nvn_a_square_2d_array_of_six_layers_is_also_sampled_as_a_cube)
{
    enum { DIM_CUBE = 3, DIM_2D_ARRAY = 5, DIM_CUBE_ARRAY = 6 };
    uint32_t cube = 1u << DIM_CUBE, array = 1u << DIM_2D_ARRAY, cubes = 1u << DIM_CUBE_ARRAY;
    CHECK_EQ(nvn_texset_fit(DIM_2D_ARRAY, 64, 64, 6) & (cube | cubes), cube | cubes);
    CHECK_EQ(nvn_texset_fit(DIM_2D_ARRAY, 64, 64, 12) & (cube | cubes), cube | cubes);
    CHECK_EQ(nvn_texset_fit(DIM_2D_ARRAY, 64, 64, 8) & (cube | cubes), cube);
    CHECK_EQ(nvn_texset_fit(DIM_2D_ARRAY, 64, 64, 5) & (cube | cubes), 0u);
    CHECK_EQ(nvn_texset_fit(DIM_2D_ARRAY, 64, 32, 6) & (cube | cubes), 0u);
    CHECK(nvn_texset_fit(DIM_2D_ARRAY, 64, 32, 1) & array);
}

TEST(nvn_dispatch_compute_indirect_takes_its_counts_from_the_pool_buffer_on_the_gpu)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(nvn_gpu_guest(gpu + 0x40), 12, &buf, &off));
    CHECK(buf != NULL);
    CHECK_EQ(off, 0x40);
    CHECK(!nvn_guest_buffer(nvn_gpu_guest(gpu + 0x3fffc), 12, &buf, &off));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    nvn_cmd e = { .op = NVN_CMD_DISPATCH_COMPUTE_INDIRECT, .x = { 0, gpu + 0x40 } };
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_PENDING);
    e.x[1] = gpu + 0x3fffc;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_PENDING);
}

static _Thread_local struct {
    uint8_t *words[6];
    unsigned seen[6];
    unsigned unexpected;
} indirect_change;

static void *replace_indirect_word(void *word)
{
    rl_st32(word, 0, UINT32_MAX);
    return NULL;
}

void nvn_test_indirect_read(const uint8_t *word)
{
    if (!indirect_change.words[0])
        return;
    for (unsigned i = 0; i < 6; ++i) {
        if (word != indirect_change.words[i])
            continue;
        indirect_change.seen[i]++;
        pthread_t writer;
        CHECK_EQ(pthread_create(&writer, NULL, replace_indirect_word, indirect_change.words[i]), 0);
        CHECK_EQ(pthread_join(writer, NULL), 0);
        return;
    }
    indirect_change.unexpected++;
}

TEST(nvn_indirect_words_survive_a_concurrent_rewrite)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_indirect_words_survive_a_concurrent_rewrite);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    CHECK(nvn_vk_settle() && nvn_vk_begin(&r));
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    uint64_t addr = gpu + 0x101, param = gpu + 0x43;
    const nvn_cmd commands[] = {
        { .op = NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT, .x = { 0, 4, addr, param, 2, 32 } },
        { .op = NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT, .x = { 0, 4, 2, gpu, addr, param, 2, 32 } },
        { .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT, .x = { 0, addr, param, 2, 33 } },
    };
    for (unsigned worker = 0; worker < 2; ++worker) {
        for (unsigned kind = 0; kind < 3; ++kind) {
            unsigned fields = kind == 2 ? 2 : kind == 1 ? 5 : 4;
            st.render_mode = kind == 2 ? NVN_RENDER_ALWAYS : NVN_RENDER_NEVER;
            st.inst_count = st.inst_base = 0;
            memset(&indirect_change, 0, sizeof indirect_change);
            memset(t_mem() + mem + 0x101, 0, 64);
            indirect_change.words[0] = t_mem() + mem + 0x43;
            rl_st32(indirect_change.words[0], 0, 1);
            for (unsigned i = 1; i <= fields; ++i) {
                indirect_change.words[i] = t_mem() + mem + 0x101 + 4 * (i - 1);
                rl_st32(indirect_change.words[i], 0, kind == 2 && i == 1 ? 0 : i);
            }
            if (worker) {
                nvn_vk_rctx_copy(rc, NULL);
                nvn_vk_rctx_use(rc);
            }
            int result = nvn_draw_range_cmd(&r, &commands[kind]);
            nvn_vk_rctx_use(NULL);
            indirect_change.words[0] = NULL;
            CHECK_EQ(result, RL_OK);
            CHECK(!worker || !nvn_vk_rctx_failed(rc, NULL));
            CHECK_EQ(indirect_change.unexpected, 0u);
            for (unsigned i = 0; i <= fields; ++i)
                CHECK_EQ(indirect_change.seen[i], 1u);
            if (kind != 2) {
                CHECK_EQ(st.inst_count, 2u);
                CHECK_EQ(st.inst_base, fields);
            }
        }
    }
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_mesh_dispatch_rounds_without_wrapping)
{
    static const struct {
        uint32_t n, slots, x, y;
        bool fits;
    } cases[] = {
        { UINT32_MAX, 1, 65535, 65537, false },
        { UINT32_MAX - 65533, 1, 65535, 65537, false },
        { UINT32_MAX - 65534, 1, 65535, 65537, false },
        { UINT32_MAX - 65535, 1, 65535, 65536, false },
        { 65535u * 65535u + 1, 1, 65535, 65536, false },
        { 65535u * 65535u, 1, 65535, 65535, true },
        { 65535u * 32768u * 2u, 2, 65535, 32768, true },
        { 65535u * 32768u * 2u + 1, 2, 65535, 32769, false },
        { UINT32_MAX, 2, 65535, 32769, false },
        { UINT32_MAX, 4, 65535, 16385, false },
        { 65535, 0, 65535, 1, true },
        { 65536, 1, 65535, 2, true },
        { 65536, 2, 32768, 1, true },
        { 0, 0, 1, 1, true },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint32_t x, y;
        int fits = nvn_test_dispatch_dims(cases[i].n, cases[i].slots, &x, &y);
        CHECK_EQ(x, cases[i].x);
        CHECK_EQ(y, cases[i].y);
        CHECK_EQ(fits, cases[i].fits);
    }
}

TEST(nvn_indirect_mesh_draws_stop_when_their_records_or_count_leave_the_pool)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.render_mode = NVN_RENDER_ALWAYS;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    rl_st32(t_mem(), storage + 0x40, 0);
    nvn_cmd e = { .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT, .x = { 0, gpu + 0x100, gpu + 0x40, 4, 16 } };
    /* No mesh program is bound: the device path leaves the draw to the CPU path, which draws nothing for count 0. */
    uint64_t was[NVN_MESH_IND_KINDS], now[NVN_MESH_IND_KINDS];
    nvn_draw_mesh_ind_counts(was);
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    nvn_draw_mesh_ind_counts(now);
    uint64_t cpu = 0;
    for (int i = 1; i < NVN_MESH_IND_KINDS; i++)
        cpu += now[i] - was[i];
    CHECK_EQ(now[0], was[0]);
    CHECK_EQ(cpu, 1);
    e.x[2] = gpu + 0x40000;
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_PENDING);
    nvn_cmd m = { .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT, .x = { 0, gpu + 0x3fff0, 4, 16 } };
    CHECK_EQ(nvn_draw_cmd(&r, &m), RL_PENDING);
}

TEST(nvn_integer_attributes_widen_to_four_words)
{
    const uint8_t b8[8] = { 0x80, 0x7f, 0xff, 0x00, 0x01, 0xfe, 0x02, 0x00 };
    uint32_t out[8];
    nvn_expand_integer(b8, 4, VK_FORMAT_R8G8B8_SINT, 2, out);
    const uint32_t w8[8] = { 0xffffff80u, 0x7fu, 0xffffffffu, 1u, 1u, 0xfffffffeu, 2u, 1u };
    CHECK(memcmp(out, w8, sizeof out) == 0);
    nvn_expand_integer(b8, 4, VK_FORMAT_R8G8_UINT, 2, out);
    const uint32_t u8w[8] = { 0x80u, 0x7fu, 0u, 1u, 1u, 0xfeu, 0u, 1u };
    CHECK(memcmp(out, u8w, sizeof out) == 0);
    const uint16_t b16[4] = { 0x8000, 0x1234, 0xffff, 0x0001 };
    nvn_expand_integer((const uint8_t *)b16, 4, VK_FORMAT_R16G16_SINT, 2, out);
    const uint32_t w16[8] = { 0xffff8000u, 0x1234u, 0u, 1u, 0xffffffffu, 1u, 0u, 1u };
    CHECK(memcmp(out, w16, sizeof out) == 0);
    nvn_expand_integer((const uint8_t *)b16, 4, VK_FORMAT_R16G16_UINT, 2, out);
    const uint32_t u16[8] = { 0x8000u, 0x1234u, 0u, 1u, 0xffffu, 1u, 0u, 1u };
    CHECK(memcmp(out, u16, sizeof out) == 0);
    const uint32_t b32[4] = { 0x80000000u, 7u, 0xdeadbeefu, 9u };
    nvn_expand_integer((const uint8_t *)b32, 16, VK_FORMAT_R32G32B32A32_SINT, 1, out);
    CHECK(memcmp(out, b32, 16) == 0);
    const uint32_t packed = 1023u | (511u << 10) | (26u << 20) | (3u << 30);
    nvn_expand_integer((const uint8_t *)&packed, 4, VK_FORMAT_A2B10G10R10_UINT_PACK32, 1, out);
    CHECK(memcmp(out, (uint32_t[]){ 1023, 511, 26, 3 }, 16) == 0);
}

TEST(nvn_vertex_pull_stages_without_waiting_on_vertices_or_indices)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_vertex_pull_stages_without_waiting_on_vertices_or_indices);
    if (!T_NEED_FEATURE("buffer device address", g.bda))
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.stream_state = st.attrib_state = 1;
    st.gen_streams[0] = st.gen_attribs[0] = 1;
    st.dec.afmt[0].m.at = st.dec.astream[0].m.at = st.dec.stride[0].m.at = st.dec.div[0].m.at = 1;
    st.dec.afmt[0].out[0] = 35;
    st.dec.afmt[0].out[1] = 2;
    st.dec.stride[0].ret = 15;
    st.vb[0].addr = gpu + 17;
    st.vb[0].size = 59;
    st.inst_base = 2;
    st.inst_count = 6;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    nvn_draw_shadow_force(1);
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write_range(mem, 512);
    uint64_t flushes = g.flushes;
    void *buffer;
    uint64_t offset;
    CHECK(nvn_guest_buffer(mem, 512, &buffer, &offset));
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer };
    uint64_t address = VK(vkGetBufferDeviceAddress)(g.dev, &ai) + offset;
    uint32_t push[32];
    for (uint32_t rate = 0; rate <= 3; ++rate) {
        nvn_pipe_key k = { 0 };
        st.dec.div[0].ret = rate;
        CHECK_EQ(nvn_test_vertex_stage(&r, &k, push, gpu + 256, 1), RL_OK);
        CHECK_EQ(k.nspec[0], 1);
        CHECK_EQ(k.spec_map[0][0].constantID, VERTEX_PULL_SPEC);
        CHECK_EQ(k.spec[0][0] >> 16, 3);
        CHECK_EQ(k.bind[0].stride, 0);
        CHECK_EQ(push[16], rate);
        CHECK_EQ(push[19], 2);
        CHECK_EQ(rl_ld64((const uint8_t *)push, 80), address + 16);
        CHECK_EQ(push[22], 15);
        CHECK_EQ(push[23], 60);
        CHECK_EQ(g.flushes, flushes);
        CHECK(nvn_vk_recording_writes(mem, 512));
    }
    CHECK(nvn_vk_flush(&r));
    memset(t_mem() + mem, 0, 512);
    nvn_pipe_key fallback = { 0 };
    CHECK_EQ(nvn_test_vertex_stage(&r, &fallback, push, gpu + 256, 0), RL_OK);
    CHECK_EQ(fallback.nspec[0], 0);
    CHECK_EQ(fallback.bind[0].stride, 16);
    st.dec.afmt[0].out[0] = 3;
    st.dec.div[0].ret = 1;
    nvn_pipe_key native = { 0 };
    CHECK_EQ(nvn_test_vertex_stage(&r, &native, push, gpu + 256, 1), RL_OK);
    CHECK_EQ(native.nspec[0], 0);
    CHECK_EQ(native.attr[0].format, VK_FORMAT_R8_USCALED);
    CHECK_EQ(native.bind[0].stride, 15);
    CHECK_EQ(push[2], 1);
    st.dec.div[0].ret = 3;
    nvn_pipe_key divided = { 0 };
    CHECK_EQ(nvn_test_vertex_stage(&r, &divided, push, gpu + 256, 1), RL_OK);
    CHECK_EQ(divided.nspec[0], 1);
    CHECK_EQ(push[16], 3);
    CHECK(nvn_vk_flush(&r));
    nvn_draw_shadow_force(-1);
}

TEST(nvn_float_and_normalized_instance_divisors)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_float_and_normalized_instance_divisors);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.stream_state = st.attrib_state = 1;
    st.gen_streams[0] = st.gen_attribs[0] = 1;
    st.dec.afmt[0].m.at = st.dec.astream[0].m.at = st.dec.stride[0].m.at = st.dec.div[0].m.at = 1;
    st.dec.stride[0].ret = 4;
    st.vb[0].addr = gpu;
    st.inst_base = 2;
    st.inst_count = 6;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    nvn_draw_shadow_force(1);
    CHECK(nvn_vk_begin(&r));
    uint32_t push[32];
    for (unsigned format = 0; format < 2; ++format) {
        st.dec.afmt[0].out[0] = format ? 37 : 10;
        for (uint32_t div = 2; div <= 3; ++div) {
            st.dec.div[0].ret = div;
            st.vb[0].size = 4 * (st.inst_base + 1 + (st.inst_count - 1) / div);
            uint32_t maximum = g.max_vertex_divisor;
            for (uint32_t i = 0; i < 5; ++i)
                rl_st32(t_mem(), mem + 4 * i, 0x3f000001u + 0x01010203u * i);
            for (uint32_t disabled = 0; disabled < 2; ++disabled) {
                nvn_pipe_key k = { 0 };
                g.max_vertex_divisor = disabled ? 0 : maximum;
                CHECK_EQ(nvn_test_vertex_stage(&r, &k, push, gpu + 256, 1), RL_OK);
                CHECK_EQ(k.attr[0].format, format ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R32_SFLOAT);
                bool native = g.divisor_first_instance && g.max_vertex_divisor >= div;
                CHECK_EQ(k.nint, !native);
                if (!native)
                    for (uint32_t i = 0; i < st.inst_count; ++i)
                        CHECK_EQ(push[i], rl_ld32(t_mem(), mem + 4 * (st.inst_base + i / div)));
            }
            g.max_vertex_divisor = maximum;
        }
    }
    CHECK(nvn_vk_flush(&r));
    nvn_draw_shadow_force(-1);
}

TEST(nvn_vertices_and_indices_in_an_imported_pool_are_read_from_the_pool)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_vertices_and_indices_in_an_imported_pool_are_read_from_the_pool);
    void *buf;
    uint64_t base;
    CHECK(nvn_guest_buffer(mem, 0x10000, &buf, &base));
    VkDeviceSize off = 0;
    CHECK(nvn_draw_pool_span(gpu + 0x200, 0x100, 4, &off) == (VkBuffer)buf);
    CHECK_EQ(off, base + 0x200);
    CHECK(nvn_draw_pool_span(gpu + 0x202, 0x100, 2, &off) == (VkBuffer)buf);
    CHECK_EQ(off, base + 0x202);
    CHECK(nvn_draw_pool_span(gpu + 0x202, 0x100, 4, &off) == NULL);
    CHECK(nvn_draw_pool_span(gpu + 0xff00, 0x200, 4, &off) == NULL);
    CHECK(nvn_draw_pool_span(gpu + 0x200, 0, 4, &off) == NULL);
}

static const uint32_t spv_bda_load[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000006, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014e3, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0005000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060010,
    0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x000100fd, 0x00010038,
};

static const uint32_t spv_bda_store[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000001c, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014e3, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0007000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000c,
    0x00000014, 0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047,
    0x00000007, 0x00000002, 0x00050048, 0x00000007, 0x00000000, 0x00000023, 0x00000000, 0x00040047,
    0x00000009, 0x00000006, 0x00000004, 0x00030047, 0x0000000a, 0x00000002, 0x00050048, 0x0000000a,
    0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x00000014, 0x0000000b, 0x0000001c, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030027, 0x00000006, 0x000014e5, 0x0003001e,
    0x00000007, 0x00000006, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0003001d, 0x00000009,
    0x00000008, 0x0003001e, 0x0000000a, 0x00000009, 0x00040020, 0x00000006, 0x000014e5, 0x0000000a,
    0x00040020, 0x0000000b, 0x00000009, 0x00000007, 0x0004003b, 0x0000000b, 0x0000000c, 0x00000009,
    0x00040015, 0x0000000d, 0x00000020, 0x00000001, 0x0004002b, 0x0000000d, 0x0000000e, 0x00000000,
    0x00040020, 0x0000000f, 0x00000009, 0x00000006, 0x00040017, 0x00000012, 0x00000008, 0x00000003,
    0x00040020, 0x00000013, 0x00000001, 0x00000012, 0x0004003b, 0x00000013, 0x00000014, 0x00000001,
    0x0004002b, 0x00000008, 0x00000015, 0x00000000, 0x00040020, 0x00000016, 0x00000001, 0x00000008,
    0x0004002b, 0x00000008, 0x00000019, 0x00000007, 0x00040020, 0x0000001a, 0x000014e5, 0x00000008,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041,
    0x0000000f, 0x00000010, 0x0000000c, 0x0000000e, 0x0004003d, 0x00000006, 0x00000011, 0x00000010,
    0x00050041, 0x00000016, 0x00000017, 0x00000014, 0x00000015, 0x0004003d, 0x00000008, 0x00000018,
    0x00000017, 0x00060041, 0x0000001a, 0x0000001b, 0x00000011, 0x0000000e, 0x00000018, 0x0005003e,
    0x0000001b, 0x00000019, 0x00000002, 0x00000004, 0x000100fd, 0x00010038,
};

static const uint32_t spv_image_store[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000018, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00000012, 0x00060010,
    0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047, 0x00000009, 0x00000019,
    0x00040047, 0x00000009, 0x00000021, 0x00000001, 0x00040047, 0x00000009, 0x00000022, 0x00000000,
    0x00040047, 0x0000000f, 0x00000006, 0x00000004, 0x00030047, 0x00000010, 0x00000002, 0x00040048,
    0x00000010, 0x00000000, 0x00000018, 0x00050048, 0x00000010, 0x00000000, 0x00000023, 0x00000000,
    0x00030047, 0x00000012, 0x00000018, 0x00040047, 0x00000012, 0x00000021, 0x00000000, 0x00040047,
    0x00000012, 0x00000022, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00090019, 0x00000007, 0x00000006, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000021, 0x00040020, 0x00000008, 0x00000000,
    0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000000, 0x00040015, 0x0000000b, 0x00000020,
    0x00000001, 0x00040017, 0x0000000c, 0x0000000b, 0x00000002, 0x0004002b, 0x0000000b, 0x0000000d,
    0x00000000, 0x0005002c, 0x0000000c, 0x0000000e, 0x0000000d, 0x0000000d, 0x0003001d, 0x0000000f,
    0x00000006, 0x0003001e, 0x00000010, 0x0000000f, 0x00040020, 0x00000011, 0x0000000c, 0x00000010,
    0x0004003b, 0x00000011, 0x00000012, 0x0000000c, 0x00040020, 0x00000013, 0x0000000c, 0x00000006,
    0x00040017, 0x00000016, 0x00000006, 0x00000004, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x0000000a, 0x00000009, 0x00060041,
    0x00000013, 0x00000014, 0x00000012, 0x0000000d, 0x0000000d, 0x0004003d, 0x00000006, 0x00000015,
    0x00000014, 0x00070050, 0x00000016, 0x00000017, 0x00000015, 0x00000015, 0x00000015, 0x00000015,
    0x00050063, 0x0000000a, 0x0000000e, 0x00000017, 0x00002000, 0x000100fd, 0x00010038,
};

static const uint32_t spv_mesh_buffer[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000017, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000a, 0x0000000f, 0x00060010,
    0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000007, 0x00000006,
    0x00000004, 0x00030047, 0x00000008, 0x00000002, 0x00050048, 0x00000008, 0x00000000, 0x00000023,
    0x00000000, 0x00040047, 0x0000000a, 0x00000021, 0x00000002, 0x00040047, 0x0000000a, 0x00000022,
    0x00000003, 0x00040047, 0x0000000f, 0x0000000b, 0x0000001c, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x0003001d, 0x00000007,
    0x00000006, 0x0003001e, 0x00000008, 0x00000007, 0x00040020, 0x00000009, 0x0000000c, 0x00000008,
    0x0004003b, 0x00000009, 0x0000000a, 0x0000000c, 0x00040015, 0x0000000b, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000b, 0x0000000c, 0x00000000, 0x00040017, 0x0000000d, 0x00000006, 0x00000003,
    0x00040020, 0x0000000e, 0x00000001, 0x0000000d, 0x0004003b, 0x0000000e, 0x0000000f, 0x00000001,
    0x0004002b, 0x00000006, 0x00000010, 0x00000000, 0x00040020, 0x00000011, 0x00000001, 0x00000006,
    0x0004002b, 0x00000006, 0x00000014, 0x00000001, 0x00040020, 0x00000015, 0x0000000c, 0x00000006,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041,
    0x00000011, 0x00000012, 0x0000000f, 0x00000010, 0x0004003d, 0x00000006, 0x00000013, 0x00000012,
    0x00060041, 0x00000015, 0x00000016, 0x0000000a, 0x0000000c, 0x00000013, 0x0003003e, 0x00000016,
    0x00000014, 0x000100fd, 0x00010038,
};

static const uint32_t spv_ssbo_atomic[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000012, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0006000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000a, 0x00060010, 0x00000004,
    0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000007, 0x00000006, 0x00000004,
    0x00030047, 0x00000008, 0x00000002, 0x00050048, 0x00000008, 0x00000000, 0x00000023, 0x00000000,
    0x00040047, 0x0000000a, 0x00000021, 0x00000000, 0x00040047, 0x0000000a, 0x00000022, 0x00000000,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000000, 0x0003001d, 0x00000007, 0x00000006, 0x0003001e, 0x00000008, 0x00000007, 0x00040020,
    0x00000009, 0x0000000c, 0x00000008, 0x0004003b, 0x00000009, 0x0000000a, 0x0000000c, 0x00040015,
    0x0000000b, 0x00000020, 0x00000001, 0x0004002b, 0x0000000b, 0x0000000c, 0x00000000, 0x00040020,
    0x0000000d, 0x0000000c, 0x00000006, 0x0004002b, 0x00000006, 0x0000000f, 0x00000001, 0x0004002b,
    0x00000006, 0x00000010, 0x00000000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x00060041, 0x0000000d, 0x0000000e, 0x0000000a, 0x0000000c, 0x0000000c,
    0x000700ea, 0x00000006, 0x00000011, 0x0000000e, 0x0000000f, 0x00000010, 0x0000000f, 0x000100fd,
    0x00010038,
};

/**
 * @brief Records nvnCommandBufferCopyTextureToBuffer(cb, tex, no view, region, buffer, flags 0) as lifted code calls
 * it.
 */
static void copy_texture_to_buffer(rl_ctx *c, uint64_t cb, uint64_t tex, uint64_t region, uint64_t buffer)
{
    c->x[4] = buffer;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToBuffer, cb, tex, 0, region), RET);
}

/**
 * The console's copy writes each row of the region's texels at the row stride and leaves the bytes between rows as
 * they are: a region put in a block-linear texture by CopyBufferToTexture comes back the same through
 * CopyTextureToBuffer, by a GPU copy into the pool (aligned) and by a readback (an address no Vulkan copy may start
 * at), and a cleared region comes back as the clear color's bytes.
 */
TEST(nvn_copy_texture_to_buffer_returns_the_texels_in_the_strides_rows)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_texture_to_buffer_returns_the_texels_in_the_strides_rows);
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 8, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(d.offset + d.size <= 0x10000);
    uint64_t tex = heap + 0x3000, region = heap + 0x600, clear = heap + 0x700, color = heap + 0x780;
    nvn_region rg = { 2, 1, 0, 8, 4, 1 }, cr = { 0, 6, 0, 4, 2, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    memcpy(t_mem() + clear, &cr, sizeof cr);
    const float rgba[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    memcpy(t_mem() + color, rgba, sizeof rgba);
    CHECK(nvn_texture_record(tex, &d, NULL));
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    for (unsigned y = 0; y < 4; y++)
        for (unsigned i = 0; i < 32; i++)
            m[0x100 + 64 * y + i] = (uint8_t)(y * 32 + i + 1);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 64, 0, 0), RET);
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100, tex, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 48, 0, 0), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x2002);
    c->x[4] = color;
    c->x[5] = 0xf;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearTexture, cb, tex, 0, clear), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 0, 0, 0), RET);
    copy_texture_to_buffer(c, cb, tex, clear, gpu + 0x3000);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 5);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned y = 0; y < 4; y++) {
        for (unsigned i = 0; i < 32; i++) {
            CHECK_EQ(m[0x1000 + 48 * y + i], (uint8_t)(y * 32 + i + 1));
            CHECK_EQ(m[0x2002 + 48 * y + i], (uint8_t)(y * 32 + i + 1));
        }
        for (unsigned i = 32; i < 48; i++) {
            CHECK_EQ(m[0x1000 + 48 * y + i], 0xee);
            CHECK_EQ(m[0x2002 + 48 * y + i], 0xee);
        }
    }
    CHECK_EQ(m[0x1000 + 48 * 3 + 48], 0xee);
    CHECK_EQ(m[0x2001], 0xee);
    static const uint8_t red[4] = { 0xff, 0x00, 0x00, 0xff };
    for (unsigned i = 0; i < 2 * 4 * 4; i++)
        CHECK_EQ(m[0x3000 + i], red[i % 4]);
    CHECK_EQ(m[0x3000 + 32], 0xee);
}

/** A GPU copy from array layers into volume slices reverses Z, with independent X/Y flips on the padded buffers. */
TEST(nvn_copy_array_to_volume_mirrors_only_region_texels)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_array_to_volume_mirrors_only_region_texels);
    nvn_tex_desc d = { .target = 4, .format = 37, .width = 8, .height = 8, .depth = 4, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 };
    uint64_t src = heap + 0x3000, dst = heap + 0x4000, a = heap + 0x600, b = heap + 0x700;
    CHECK(nvn_tex_layout(&d));
    CHECK(d.size <= 0x4000);
    CHECK(nvn_texture_record(src, &d, NULL));
    d.target = 2;
    d.offset = 0xc000;
    CHECK(nvn_tex_layout(&d));
    CHECK(d.size <= 0x4000);
    CHECK(nvn_texture_record(dst, &d, NULL));
    nvn_region ar = { 1, 2, 1, 3, 2, 3 }, br = { 3, 1, 0, 3, 2, 3 };
    memcpy(t_mem() + a, &ar, sizeof ar);
    memcpy(t_mem() + b, &br, sizeof br);
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    for (unsigned z = 0; z < 3; z++)
        for (unsigned y = 0; y < 2; y++)
            for (unsigned i = 0; i < 12; i++)
                m[0x100 + z * 64 + y * 16 + i] = (uint8_t)(z * 32 + y * 16 + i);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 16, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyImageStride, cb, 64, 0, 0), RET);
    c->x[4] = a;
    c->x[5] = NVN_COPY_MIRROR_X;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100, src, 0), RET);
    c->x[4] = dst;
    c->x[5] = 0;
    c->x[6] = b;
    c->x[7] = NVN_COPY_MIRROR_Z;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, src, 0, a), RET);
    c->x[4] = gpu + 0x1000;
    c->x[5] = NVN_COPY_MIRROR_Y;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToBuffer, cb, dst, 0, b), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(m[0xfff], 0xee);
    for (unsigned z = 0; z < 3; z++)
        for (unsigned i = 0; i < 64; i++) {
            unsigned want = i < 32 && i % 16 < 12 ? (2 - z) * 32 + (1 - i / 16) * 16 +
                                                        (2 - i % 16 / 4) * 4 + i % 4 : 0xee;
            CHECK_EQ(m[0x1000 + z * 64 + i], want);
        }
}

TEST(nvn_depth32_color_copy_keeps_raw_payload_words)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_depth32_color_copy_keeps_raw_payload_words);
    const uint64_t depth_tex = heap + 0x3000, color_tex = heap + 0x4000, region = heap + 0x600;
    const nvn_region rect = { 0, 0, 0, 4, 1, 1 };
    memcpy(t_mem() + region, &rect, sizeof rect);
    const uint32_t words[2][4] = {
        { 0x7fc01234, 0x80000000, 0xdeadbeef, 0x3f800000 },
        { 0x7fc0abcd, 0x80000001, 0x01234567, 0xff812345 },
    };
    uint8_t *pool = t_mem() + mem;
    memset(pool, 0xa5, 0x4000);
    const uint64_t textures[] = { depth_tex, color_tex };
    for (unsigned i = 0; i < 2; ++i) {
        nvn_tex_desc d = { .target = 1, .format = i ? 11 : 52,
                           .width = 4, .height = 1, .depth = 1, .levels = 1, .swizzle = { 2, 3, 4, 5 },
                           .pool = heap + 0x100, .offset = 0x8000 + i * 0x4000 };
        CHECK(nvn_tex_layout(&d) && d.size <= 0x4000);
        CHECK(nvn_texture_record(textures[i], &d, NULL));
    }
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t src = textures[i], dst = textures[i ^ 1u];
        uint64_t input = 0x100 + i * 0x100, output = 0x1000 + i * 0x1000;
        memcpy(pool + input, words[i], sizeof words[i]);
        c->x[4] = region;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + input, src, 0), RET);
        c->x[4] = dst;
        c->x[5] = 0;
        c->x[6] = region;
        c->x[7] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, src, 0, region), RET);
        copy_texture_to_buffer(c, cb, dst, region, gpu + output);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t output = 0x1000 + i * 0x1000;
        CHECK(!memcmp(pool + output, words[i], sizeof words[i]));
        CHECK_EQ(pool[output + sizeof words[i]], 0xa5);
    }
}

/** A stencil-only GPU clear changes just the stencil byte of each packed depth/stencil texel. */
TEST(nvn_copy_packed_depth_stencil_preserves_depth_across_gpu_clear)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_packed_depth_stencil_preserves_depth_across_gpu_clear);
    uint64_t region = heap + 0x600;
    nvn_region rg = { 0, 0, 0, 3, 1, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    uint32_t d24[] = { 0x11000001, 0x22876543, 0x33ffffff };
    uint32_t d32[] = { 0x3e800000, 0x44, 0x3f000000, 0x55, 0x3f800000, 0x66 };
    memcpy(m + 0x100, d24, sizeof d24);
    memcpy(m + 0x200, d32, sizeof d32);
    for (unsigned k = 0; k < 2; k++) {
        uint64_t tex = heap + 0x3000 + k * 0x1000;
        nvn_tex_desc d = { .target = 1, .format = 53 + k, .width = 3, .height = 1, .depth = 1, .levels = 1,
                           .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 + k * 0x4000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(d.size <= 0x4000);
        CHECK(nvn_texture_record(tex, &d, NULL));
        c->x[4] = region;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100 + k * 0x100, tex, 0), RET);
        copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000 + k * 0x100);
        c->x[4] = tex;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 0, 0, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearDepthStencil, cb, 0, 0xab, 0xff), RET);
        copy_texture_to_buffer(c, cb, tex, region, gpu + 0x2000 + k * 0x100);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned k = 0; k < 2; k++) {
        unsigned bytes = k ? 8 : 4;
        for (unsigned i = 0; i < 3 * bytes; i++) {
            uint8_t value = m[0x100 + k * 0x100 + i];
            CHECK_EQ(m[0x1000 + k * 0x100 + i], value);
            CHECK_EQ(m[0x2000 + k * 0x100 + i], i % bytes == (k ? 4 : 0) ? 0xab : value);
        }
        CHECK_EQ(m[0x2000 + k * 0x100 + 3 * bytes], 0xee);
    }
}

TEST(nvn_copy_depth32f_and_32bit_color_reinterpret_texel_bits_both_ways)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_depth32f_and_32bit_color_reinterpret_texel_bits_both_ways);
    uint64_t dtex = heap + 0x3000, color = heap + 0x4000, region = heap + 0x600;
    nvn_region rg = { 0, 0, 0, 4, 1, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    const uint32_t down[4] = { 0x3e800000, 0x3f000000, 0x3f800000, 0x3f7fffff };
    const uint32_t up[4] = { 0x3f400000, 0x3e000000, 0x00000000, 0x3f800001 };
    memcpy(m + 0x100, down, sizeof down);
    memcpy(m + 0x200, up, sizeof up);
    for (unsigned k = 0; k < 2; k++) {
        nvn_tex_desc d = { .target = 1, .format = k ? 11 : 52, .width = 4, .height = 1, .depth = 1, .levels = 1,
                           .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 + k * 0x4000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(d.size <= 0x4000);
        CHECK(nvn_texture_record(k ? color : dtex, &d, NULL));
    }
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100, dtex, 0), RET);
    c->x[4] = color;
    c->x[5] = 0;
    c->x[6] = region;
    c->x[7] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, dtex, 0, region), RET);
    copy_texture_to_buffer(c, cb, color, region, gpu + 0x1000);
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x200, color, 0), RET);
    c->x[4] = dtex;
    c->x[5] = 0;
    c->x[6] = region;
    c->x[7] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, color, 0, region), RET);
    copy_texture_to_buffer(c, cb, dtex, region, gpu + 0x2000);
    FINISHED(s, c, cb);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK(!memcmp(m + 0x1000, down, sizeof down));
    CHECK(!memcmp(m + 0x2000, up, sizeof up));
    CHECK_EQ(m[0x1010], 0xee);
    CHECK_EQ(m[0x2010], 0xee);
}

static unsigned same_copy_calls;

static void observe_same_copy(VkCommandBuffer cmd, VkImage src, VkImageLayout sl,
                              VkImage dst, VkImageLayout dl, uint32_t count, const VkImageCopy *regions)
{
    (void)cmd;
    (void)sl;
    (void)dl;
    (void)regions;
    if (src == dst)
        same_copy_calls += count;
}

static void same_image_copy(uint32_t target, int32_t dst_x, int32_t dst_z, bool overlap)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, same_image_copy);
    (void)gpu;
    (void)mem;
    const uint64_t tex = heap + 0x3000, a = heap + 0x600, b = heap + 0x700;
    const nvn_region src = { 0, 0, 0, 2, 2, target == 1 ? 1 : 2 };
    const nvn_region dst = { dst_x, 0, dst_z, 2, 2, src.depth };
    memcpy(t_mem() + a, &src, sizeof src);
    memcpy(t_mem() + b, &dst, sizeof dst);
    nvn_tex_desc d = { .target = target, .format = 37, .width = 8, .height = 8, .depth = target == 1 ? 1 : 4,
                       .levels = 1, .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d) && d.size <= 0x8000);
    CHECK(nvn_texture_record(tex, &d, NULL));
    CHECK(nvn_vk_settle());
    c->x[4] = tex;
    c->x[5] = 0;
    c->x[6] = b;
    c->x[7] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, tex, 0, a), RET);
    FINISHED(s, c, cb);
    PFN_vkVoidFunction raw = g.fns.f[VKG_vkCmdCopyImage];
    g.fns.f[VKG_vkCmdCopyImage] = (PFN_vkVoidFunction)observe_same_copy;
    same_copy_calls = 0;
    int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
    bool settled = nvn_vk_settle();
    g.fns.f[VKG_vkCmdCopyImage] = raw;
    CHECK(settled);
    CHECK_EQ(same_copy_calls, overlap ? 0u : (unsigned)src.depth);
    CHECK_EQ(rc == RL_OK, !overlap);
}

TEST(nvn_copy_same_image_rejects_overlapping_rectangles) { same_image_copy(1, 1, 0, true); }
TEST(nvn_copy_same_image_accepts_touching_rectangles) { same_image_copy(1, 2, 0, false); }
TEST(nvn_copy_same_array_rejects_overlapping_layer_intervals) { same_image_copy(4, 0, 1, true); }
TEST(nvn_copy_same_array_accepts_disjoint_layer_intervals) { same_image_copy(4, 0, 2, false); }
TEST(nvn_copy_same_volume_rejects_overlapping_slice_intervals) { same_image_copy(2, 0, 1, true); }
TEST(nvn_copy_same_volume_accepts_disjoint_slice_intervals) { same_image_copy(2, 0, 2, false); }

static PFN_vkGetImageMemoryRequirements2 real_image_requirements;
static PFN_vkAllocateMemory real_image_allocate;
static PFN_vkBindImageMemory real_image_bind;
static VkImage checked_image, dedicated_image;
static VkDeviceSize image_bind_offset;
static bool force_dedicated;

static void require_image_memory(VkDevice dev, const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
    real_image_requirements(dev, info, req);
    VkMemoryDedicatedRequirements *dedicated = req->pNext;
    if (dedicated && dedicated->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
        dedicated->requiresDedicatedAllocation = force_dedicated;
        checked_image = info->image;
    }
}

static VkResult observe_image_allocate(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *cb,
                                       VkDeviceMemory *memory)
{
    const VkMemoryDedicatedAllocateInfo *dedicated = info->pNext;
    if (dedicated && dedicated->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
        dedicated_image = dedicated->image;
    return real_image_allocate(dev, info, cb, memory);
}

static VkResult observe_image_bind(VkDevice dev, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
    if (image == checked_image)
        image_bind_offset = offset;
    return real_image_bind(dev, image, memory, offset);
}

static void check_dedicated_texture(bool required)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, check_dedicated_texture);
    (void)mem;
    CHECK(nvn_vk_settle());
    uint64_t tex = heap + 0x3000, region = heap + 0x600;
    const nvn_region rect = { 0, 0, 0, 4, 1, 1 };
    memcpy(t_mem() + region, &rect, sizeof rect);
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 1, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu, tex, 0), RET);
    FINISHED(s, c, cb);
    real_image_requirements = (PFN_vkGetImageMemoryRequirements2)g.fns.f[VKG_vkGetImageMemoryRequirements2];
    real_image_allocate = (PFN_vkAllocateMemory)g.fns.f[VKG_vkAllocateMemory];
    real_image_bind = (PFN_vkBindImageMemory)g.fns.f[VKG_vkBindImageMemory];
    CHECK(real_image_requirements && real_image_allocate && real_image_bind);
    force_dedicated = required;
    checked_image = dedicated_image = NULL;
    image_bind_offset = VK_WHOLE_SIZE;
    g.fns.f[VKG_vkGetImageMemoryRequirements2] = (PFN_vkVoidFunction)require_image_memory;
    g.fns.f[VKG_vkAllocateMemory] = (PFN_vkVoidFunction)observe_image_allocate;
    g.fns.f[VKG_vkBindImageMemory] = (PFN_vkVoidFunction)observe_image_bind;
    int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
    g.fns.f[VKG_vkGetImageMemoryRequirements2] = (PFN_vkVoidFunction)real_image_requirements;
    g.fns.f[VKG_vkAllocateMemory] = (PFN_vkVoidFunction)real_image_allocate;
    g.fns.f[VKG_vkBindImageMemory] = (PFN_vkVoidFunction)real_image_bind;
    CHECK_EQ(rc, RL_OK);
    CHECK(checked_image);
    CHECK_EQ((uintptr_t)dedicated_image, required ? (uintptr_t)checked_image : 0u);
    CHECK_EQ(image_bind_offset, 0u);
    CHECK(nvn_vk_settle());
}

TEST(nvn_texture_allocation_obeys_required_dedicated_memory) { check_dedicated_texture(true); }
TEST(nvn_texture_allocation_keeps_optional_memory_ordinary) { check_dedicated_texture(false); }

static void expect_copy_stops(uint32_t sf, uint32_t df)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, expect_copy_stops);
    (void)gpu;
    (void)mem;
    uint64_t src = heap + 0x3000, dst = heap + 0x4000, region = heap + 0x600;
    nvn_region rg = { 0, 0, 0, 4, 1, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    for (unsigned i = 0; i < 2; i++) {
        nvn_tex_desc d = { .target = 1, .format = i ? df : sf, .width = 4, .height = 1, .depth = 1, .levels = 1,
                           .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 + i * 0x4000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(i ? dst : src, &d, NULL));
    }
    c->x[4] = dst;
    c->x[5] = 0;
    c->x[6] = region;
    c->x[7] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, src, 0, region), RET);
    FINISHED(s, c, cb);
    CHECK(nvn_vk_run(c, t_mem(), heap + 0x800, s) != RL_OK);
}

TEST(nvn_copy_between_packed_depth_stencil_and_color_still_stops)
{
    expect_copy_stops(53, 63);
}

TEST(nvn_copy_between_color_and_packed_depth_stencil_still_stops)
{
    expect_copy_stops(63, 53);
}

TEST(nvn_copy_between_depth32f_and_64bit_color_still_stops)
{
    expect_copy_stops(52, 41);
}

TEST(nvn_copy_between_64bit_color_and_depth32f_still_stops)
{
    expect_copy_stops(41, 52);
}

/** Different compressed blocks can decode to the same pixels. Copy their exact bytes, including partial-edge blocks. */
TEST(nvn_copy_astc_preserves_original_blocks_through_two_textures)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_astc_preserves_original_blocks_through_two_textures);
    uint64_t src = heap + 0x3000, dst = heap + 0x4000, region = heap + 0x600;
    nvn_tex_desc d = { .target = 1, .format = 121, .width = 7, .height = 6, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(d.size <= 0x4000);
    CHECK(nvn_texture_record(src, &d, NULL));
    d.offset = 0xc000;
    CHECK(nvn_texture_record(dst, &d, NULL));
    nvn_region rg = { 0, 0, 0, 7, 6, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    for (unsigned i = 0; i < 64; i++)
        m[0x100 + i / 32 * 48 + i % 32] = (uint8_t)(i * 3);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 48, 0, 0), RET);
    c->x[4] = region;
    c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100, src, 0), RET);
    c->x[4] = dst;
    c->x[5] = 0;
    c->x[6] = region;
    c->x[7] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToTexture, cb, src, 0, region), RET);
    copy_texture_to_buffer(c, cb, dst, region, gpu + 0x1000);
    FINISHED(s, c, cb);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (unsigned i = 0; i < 96; i++)
        CHECK_EQ(m[0x1000 + i], m[0x100 + i]);
}

/**
 * The guest write watch names what writes into its range: a write that meets it counts, one beside it does not, and a
 * memory pool made over watched bytes (whose device buffer the GPU writes in place) is one.
 */
TEST(nvn_guest_write_watch_counts_writes_into_its_range_and_pools_over_it)
{
    RECORDING(c, heap, cb);
    (void)cb;
    nvn_wwatch_set(heap + 0x100800, 8);
    CHECK(!nvn_wwatch_note(heap + 0x100808, 8, "a write beside it"));
    CHECK(!nvn_wwatch_note(heap + 0x1007f8, 8, "a write before it"));
    CHECK(nvn_wwatch_note(heap + 0x1007fc, 8, "a write over its start"));
    CHECK_EQ(nvn_wwatch_hits(), 1);
    CHECK(nvn_pool_make(heap + 0x100, heap + 0x100000, 0x10000, 0x18c));
    CHECK_EQ(nvn_wwatch_hits(), 2);
    nvn_wwatch_add(heap + 0x20000, 0x10);
    CHECK(nvn_wwatch_note(heap + 0x2000c, 4, "a write into a second range"));
    CHECK_EQ(nvn_wwatch_hits(), 3);
    nvn_wwatch_set(0, 0);
    CHECK(!nvn_wwatch_note(heap + 0x100800, 8, "a write with no watch"));
}

/**
 * The watch the environment names starts inside the first note (RELIFT_GUEST_WRITE_WATCH), so starting it must not
 * wait on itself: with the variable set before any note, a note returns and a write into either of two ranges counts.
 * Run in a child process, whose first note is this test's.
 */
TEST(nvn_guest_write_watch_from_the_environment_starts_inside_the_first_note)
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("RELIFT_GUEST_WRITE_WATCH", "0x5000:0x10,0x9000:8", 1);
        alarm(10);
        bool ok = !nvn_wwatch_note(0x4000, 8, "a write before both");
        ok &= nvn_wwatch_note(0x9004, 4, "a write into the second range");
        ok &= nvn_wwatch_note(0x500c, 8, "a write over the end of the first");
        ok &= nvn_wwatch_hits() == 2;
        ok &= !nvn_wwatch_parse("0x5000");
        _exit(ok ? 0 : 1);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

TEST(nvn_a_program_writes_guest_memory_only_when_it_stores_to_a_guest_buffer)
{
    CHECK(nvn_spirv_stores(spv_bda_store, sizeof spv_bda_store / 4));
    CHECK(!nvn_spirv_stores(spv_bda_load, sizeof spv_bda_load / 4));
    CHECK(nvn_spirv_stores(spv_ssbo_atomic, sizeof spv_ssbo_atomic / 4));
    CHECK(!nvn_spirv_stores(spv_image_store, sizeof spv_image_store / 4));
    CHECK(!nvn_spirv_stores(spv_mesh_buffer, sizeof spv_mesh_buffer / 4));
}

TEST(nvn_after_a_lost_device_a_stop_names_the_loss_and_its_fault_first)
{
    CHECK(nvn_vk_lost_text() == NULL);
    CHECK(strcmp(nvn_vk_fault_type(5), "a shader program counter, invalid") == 0);
    CHECK(strcmp(nvn_vk_fault_type(2), "an invalid write") == 0);
    CHECK(strcmp(nvn_vk_fault_type(99), "an unknown kind") == 0);
    const int types[1] = { 5 };
    const uint64_t addrs[1] = { 0xdf00519190ull };
    const char *const where[1] = { "0xffae6e70 before the span 0xe000000000+0x1f000000" };
    nvn_vk_lost_note("CTX SWITCH TIMEOUT", types, addrs, where, 1);
    const char *s = nvn_vk_lost_text();
    CHECK(s != NULL);
    CHECK(strstr(s, "the host device was lost: CTX SWITCH TIMEOUT") == s);
    CHECK(strstr(s, "a shader program counter, invalid 0xdf00519190") != NULL);
    CHECK(strstr(s, "before the span 0xe000000000") != NULL);
    nvn_vk_lost_note("a second loss", NULL, NULL, NULL, 0);
    CHECK(strstr(nvn_vk_lost_text(), "a second loss") == NULL);
}

/** @brief The GPU trace report shows 64 hits by default; RELIFT_NVN_GPU_TRACE_LINES and _PCS move the window. */
TEST(nvn_gpu_trace_report_window_comes_from_the_environment)
{
    uint32_t lines, from, to;
    unsetenv("RELIFT_NVN_GPU_TRACE_LINES");
    unsetenv("RELIFT_NVN_GPU_TRACE_PCS");
    trace_window(&lines, &from, &to);
    CHECK_EQ(lines, 64u);
    CHECK_EQ(from, 0u);
    CHECK_EQ(to, UINT32_MAX);
    setenv("RELIFT_NVN_GPU_TRACE_LINES", "500", 1);
    setenv("RELIFT_NVN_GPU_TRACE_PCS", "c00-ce0", 1);
    trace_window(&lines, &from, &to);
    CHECK_EQ(lines, 500u);
    CHECK_EQ(from, 0xc00u);
    CHECK_EQ(to, 0xce0u);
    setenv("RELIFT_NVN_GPU_TRACE_PCS", "0x62f0", 1);
    trace_window(&lines, &from, &to);
    CHECK_EQ(from, 0x62f0u);
    CHECK_EQ(to, 0x62f0u);
    unsetenv("RELIFT_NVN_GPU_TRACE_LINES");
    unsetenv("RELIFT_NVN_GPU_TRACE_PCS");
}

struct pool_maker {
    uint64_t pool, storage;
    int done;
};

static void *make_pool_later(void *arg)
{
    struct pool_maker *m = arg;
    (void)nvn_pool_make(m->pool, m->storage, 0x40000, 0x18c);
    __atomic_store_n(&m->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/**
 * A pool joins or leaves the pool table only once no snapshot of it is held (nvn_pools_hold): the pool table's
 * descriptors are written from such a snapshot, and a pool that left meanwhile would have its buffer destroyed
 * under the update.
 */
TEST(nvn_a_pool_table_change_waits_for_a_held_snapshot)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    struct pool_maker m = { heap, heap + 0x100000, 0 };
    nvn_pools_hold();
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, make_pool_later, &m), 0);
    struct timespec wait = { 0, 100 * 1000 * 1000 };
    nanosleep(&wait, NULL);
    CHECK_EQ(__atomic_load_n(&m.done, __ATOMIC_ACQUIRE), 0);
    nvn_pools_release();
    CHECK_EQ(pthread_join(t, NULL), 0);
    CHECK_EQ(m.done, 1);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, m.pool, 0, 0, 0), RET);
}

static unsigned snapshots;
static void count_snapshot(void) { snapshots++; }

static bool test_pool_layout_available(void)
{
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    if (!T_NEED_FEATURE("update-after-bind storage buffer capacity",
                        p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers > 512 &&
                        p12.maxDescriptorSetUpdateAfterBindStorageBuffers > 512))
        return false;
    return T_CHECK_SETUP(nvn_pools_layout() != NULL);
}

TEST(nvn_pool_slots_share_one_piece_snapshot_until_the_generation_changes)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    bool up = T_NEED_NVN_READY();
    if (!up || !T_FIXTURE(test_pool_layout_available()))
        return;
    CHECK(nvn_pool_make(heap, heap + 0x100000, 0x40000, 0x18c));
    snapshots = 0;
    extern uint64_t nvn_pool_index_builds;
    uint64_t builds = nvn_pool_index_builds;
    nvn_pools_between_hook = count_snapshot;
    VkDescriptorSet a = nvn_pools_set(0), b = nvn_pools_set(1);
    CHECK(a && b && a != b);
    CHECK_EQ(snapshots, 1u);
    CHECK(nvn_pool_make(heap + 0x100, heap + 0x180000, 0x40000, 0x18c));
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    nvn_vk_rctx_use(rc);
    VkDescriptorSet stale = nvn_pools_set(1);
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(snapshots, 1u);
    CHECK(!stale && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_copy(rc, NULL);
    CHECK(nvn_pools_set(1) == b && nvn_pools_set(0) == a);
    nvn_vk_rctx_use(rc);
    VkDescriptorSet current = nvn_pools_set(1);
    nvn_vk_rctx_use(NULL);
    CHECK(current == b && !nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
    CHECK_EQ(snapshots, 2u);
    uint64_t gen = nvn_pool_generation();
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, heap, 0, 0, 0), RET);
    /* Finalization may keep the import live. Discard its pages to force an actual removal. */
    uint64_t at = heap + 0x100000;
    CHECK_EQ(rl_vm_set(&hos.vm, at, 0x40000, RL_VM_RW, rl_vm_query(&hos.vm, at).tag, RL_VM_DISCARD), 0);
    CHECK(nvn_pool_generation() != gen);
    CHECK(nvn_pools_set(0) == a && nvn_pools_set(1) == b);
    CHECK_EQ(snapshots, 3u);
    CHECK_EQ(nvn_pool_index_builds - builds, 3u);
    nvn_pools_between_hook = NULL;
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, heap + 0x100, 0, 0, 0), RET);
}

static struct pool_maker between_maker;
static pthread_t between_thread;
static int between_done_at_hook = -1;

static void make_a_pool_between(void)
{
    CHECK_EQ(pthread_create(&between_thread, NULL, make_pool_later, &between_maker), 0);
    struct timespec wait = { 0, 100 * 1000 * 1000 };
    nanosleep(&wait, NULL);
    between_done_at_hook = __atomic_load_n(&between_maker.done, __ATOMIC_ACQUIRE);
}

/**
 * The pool table's descriptor update writes the pools it snapshotted: a pool made (or finalized) on another thread
 * between the snapshot and the update waits until the update is done, so no buffer of the snapshot is destroyed under
 * it. The hook runs between the two; the other thread's pool change must not have finished when it looks.
 */
TEST(nvn_the_pool_table_update_holds_its_snapshot_until_written)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    bool up = T_NEED_NVN_READY();
    if (!up || !T_FIXTURE(test_pool_layout_available()))
        return; /* no host device, or one without the pool table */
    between_maker = (struct pool_maker){ heap, heap + 0x100000, 0 };
    between_done_at_hook = -1;
    /* a pool change first, so the slot's table is written again */
    CHECK(nvn_pool_make(heap + 0x100, heap + 0x180000, 0x40000, 0x18c));
    nvn_pools_between_hook = make_a_pool_between;
    VkDescriptorSet s = nvn_pools_set(0);
    nvn_pools_between_hook = NULL;
    CHECK(s != NULL);
    CHECK_EQ(pthread_join(between_thread, NULL), 0);
    CHECK_EQ(between_done_at_hook, 0);
    CHECK_EQ(between_maker.done, 1);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, between_maker.pool, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, heap + 0x100, 0, 0, 0), RET);
}

/* The sample location grid replays when the 16 stored slots already repeat as the driver writes them without it. */
TEST(nvn_sample_location_grid_is_plain_when_the_slots_repeat)
{
    uint8_t loc[16];
    for (unsigned i = 0; i < 16; i++)
        loc[i] = (uint8_t)(i % 4 * 0x11 + 0x22);
    CHECK(nvn_ms_grid_is_plain(loc, 4));
    CHECK(nvn_ms_grid_is_plain(loc, 16));
    CHECK(!nvn_ms_grid_is_plain(loc, 2));
    CHECK(nvn_ms_grid_is_plain(loc, 8));
    CHECK(!nvn_ms_grid_is_plain(loc, 1));
    loc[13] = 0x88;
    CHECK(!nvn_ms_grid_is_plain(loc, 4));
    CHECK(!nvn_ms_grid_is_plain(loc, 8));
    CHECK(nvn_ms_grid_is_plain(loc, 16));
    for (unsigned i = 0; i < 16; i++)
        loc[i] = 0x88;
    CHECK(nvn_ms_grid_is_plain(loc, 1));
    CHECK(nvn_ms_grid_is_plain(loc, 2));
    CHECK(nvn_ms_grid_is_plain(loc, 6));
}

TEST(nvn_copy_pitched_rgb3_rows_never_writes_the_host_alpha)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_copy_pitched_rgb3_rows_never_writes_the_host_alpha);
    uint8_t *m = t_mem() + mem;
    memset(m, 0xee, 0x8000);
    uint64_t region = heap + 0x600;
    const nvn_region rg = { 1, 1, 0, 3, 2, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    const uint32_t formats[] = { 0x19, 0x1e, 0x23 };
    for (uint32_t k = 0; k < 3; k++) {
        uint32_t payload = 9u << k;
        uint64_t tex = heap + 0x3000 + k * 0x100;
        nvn_tex_desc d = { .target = 1, .format = formats[k], .width = 8, .height = 4, .depth = 1, .levels = 1,
                           .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x100, .offset = 0x8000 + k * 0x2000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex, &d, NULL));
        /* Copy pitches are specified in bytes and must be a whole number of guest texels. */
        uint32_t source_stride = 60, dest_stride = 48;
        for (uint32_t y = 0; y < 2; y++)
            for (uint32_t i = 0; i < payload; i++)
                m[0x100 + k * 0x100 + source_stride * y + i] = (uint8_t)(k * 19 + y * 67 + i + 1);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, source_stride, 0, 0), RET);
        c->x[4] = region;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToTexture, cb, gpu + 0x100 + k * 0x100, tex, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, dest_stride, 0, 0), RET);
        copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000 + k * 0x100);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 6);
    CHECK_EQ(nvn_vk_run(c, t_mem(), heap + 0x800, s), RL_OK);
    CHECK(nvn_vk_settle());
    for (uint32_t k = 0; k < 3; k++) {
        uint32_t payload = 9u << k;
        CHECK_EQ(m[0x1000 + k * 0x100 - 1], 0xee);
        for (uint32_t y = 0; y < 2; y++) {
            const uint8_t *row = m + 0x1000 + k * 0x100 + y * 48;
            for (uint32_t i = 0; i < payload; i++)
                CHECK_EQ(row[i], (uint8_t)(k * 19 + y * 67 + i + 1));
            for (uint32_t i = payload; i < 48; i++)
                CHECK_EQ(row[i], 0xee);
        }
    }
}

/**
 * A chunk that comes due inside a replay range is handed off at the range's end, not in its middle: two runs of buffer
 * clears, each ended by a buffer copy (which ends a range), with a chunk due after every command, make one split per
 * range, just before the copy that ends it, instead of one per clear. The batches then hold whole ranges, which another
 * thread can prepare.
 */
TEST(nvn_a_chunk_due_inside_a_replay_range_is_split_at_the_ranges_end)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_chunk_due_inside_a_replay_range_is_split_at_the_ranges_end);
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < 5; i++)
            CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x100 + 0x40 * (uint64_t)(5 * k + i), 32,
                          0xa0b0c0d0u + (uint32_t)i),
                     RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 0x100, gpu + 0x800 + 0x40 * (uint64_t)k, 16),
                 RET);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 12);
    memset(t_mem() + mem, 0, 0x1000);
    uint64_t sp0, d0, m0, sp1, d1, m1;
    nvn_vk_chunk_split_counts(&sp0, &d0, &m0);
    nvn_vk_par_force(1, 0);
    nvn_rec_test_mode(2, true);
    nvn_vk_chunk_force_due(1);
    int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
    nvn_vk_chunk_force_due(0);
    nvn_rec_test_mode(-1, true);
    nvn_vk_par_force(-1, 4);
    CHECK_EQ(rc, RL_OK);
    CHECK(nvn_vk_settle());
    nvn_vk_chunk_split_counts(&sp1, &d1, &m1);
    t_note("  chunk splits %llu, asked inside a range %llu, made at a range's end %llu\n",
           (unsigned long long)(sp1 - sp0), (unsigned long long)(d1 - d0), (unsigned long long)(m1 - m0));
    /* one split per range, each just before the copy that ends it */
    CHECK_EQ(d1 - d0, 2u);
    CHECK_EQ(m1 - m0, 2u);
    CHECK_EQ(sp1 - sp0, 2u);
    /* and the clears and copies wrote what they write without the splits */
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(t_mem()[mem + 0x800 + i], (uint8_t)(0xa0b0c0d0u >> (8 * (i % 4))));
    for (unsigned i = 0; i < 32; i++)
        CHECK_EQ(t_mem()[mem + 0x100 + 0x40 * 9 + i], (uint8_t)((0xa0b0c0d0u + 4) >> (8 * (i % 4))));
}

/* ---- Queue state copies for replay ranges prepared by other threads: each owns its host bank copies. ---- */

/* A submitted batch can finish after the range snapshots queue state. Its
 * completion owns live totals; the range owns only recorded counter policy. */
TEST(nvn_range_publication_merges_draw_flags_without_rewinding_completed_counters)
{
    static nvn_gfx owner, worker;
    owner.counter_acc[2] = 6;
    owner.counter_valid = 1u << 2;
    CHECK(nvn_gfx_range_copy(&worker, &owner));
    CHECK_EQ(worker.counter_valid, 1u << 2);
    uint64_t sampled = worker.counter_acc[2];
    owner.counter_acc[2] = 0; /* queued reset completed */
    owner.counter_acc[14] += 5; /* another stream completed */
    worker.counter_inexact = 1u << 9;
    worker.counter_list = 1u << 2;
    worker.drew_uncounted = true;
    CHECK(nvn_gfx_range_adopt(&owner, &worker));
    CHECK_EQ(owner.counter_acc[2], 0u);
    CHECK_EQ(owner.counter_acc[14], 5u);
    CHECK_EQ(sampled, 0u);
    CHECK_EQ(owner.counter_inexact, 1u << 9);
    CHECK_EQ(owner.counter_list, 1u << 2);
    CHECK(owner.drew_uncounted);
}

TEST(nvn_range_copies_of_a_queues_state_own_their_host_bank_buffers)
{
    static nvn_gfx owner, w1, w2;
    memset(&owner, 0, sizeof owner);
    memset(&w1, 0, sizeof w1);
    memset(&w2, 0, sizeof w2);
    nvn_gfx_init(&owner);
    /* the owner holds a patched copy of stage 1's bank 2 and an unpatched one of stage 0's bank 0 */
    owner.ubo_host[1][2] = malloc(NVN_UBO_HOST_BYTES);
    owner.ubo_host[0][0] = malloc(NVN_UBO_HOST_BYTES);
    CHECK(owner.ubo_host[1][2] && owner.ubo_host[0][0]);
    memset(owner.ubo_host[1][2], 0x5a, NVN_UBO_HOST_BYTES);
    memset(owner.ubo_host[0][0], 0x11, NVN_UBO_HOST_BYTES);
    owner.ubo_patched[1] = 1u << 2;
    owner.line_width = 3.0f;
    /* Fail both before the first allocation and after one successful allocation.
     * A retry must not reuse any pointer borrowed from the source. */
    extern int nvn_test_bank_budget;
    owner.ubo_patched[0] = 1;
    for (int budget = 0; budget < 2; budget++) {
        nvn_test_bank_budget = budget;
        CHECK(!nvn_gfx_range_copy(&w1, &owner));
        CHECK(!memcmp(&w1, &w2, sizeof w1));
    }
    nvn_test_bank_budget = -1;
    owner.ubo_patched[0] = 0;
    CHECK(nvn_gfx_range_copy(&w1, &owner));
    CHECK(nvn_gfx_range_copy(&w2, &owner));
    /* the copies have the owner's state and bytes, in buffers of their own */
    CHECK(w1.line_width == 3.0f && w2.line_width == 3.0f);
    CHECK(w1.ubo_host[1][2] && w2.ubo_host[1][2]);
    CHECK(w1.ubo_host[1][2] != owner.ubo_host[1][2] && w2.ubo_host[1][2] != owner.ubo_host[1][2]);
    CHECK(w1.ubo_host[1][2] != w2.ubo_host[1][2]);
    CHECK_EQ(w1.ubo_host[1][2][100], 0x5au);
    /* a bank the owner has not patched names no buffer of the owner's in the copies */
    CHECK(w1.ubo_host[0][0] != owner.ubo_host[0][0] && w2.ubo_host[0][0] != owner.ubo_host[0][0]);
    /* the ranges write their copies; the owner's buffers are untouched */
    memset(w1.ubo_host[1][2], 0x77, NVN_UBO_HOST_BYTES);
    memset(w2.ubo_host[1][2], 0x99, NVN_UBO_HOST_BYTES);
    CHECK_EQ(owner.ubo_host[1][2][100], 0x5au);
    CHECK_EQ(owner.ubo_host[0][0][100], 0x11u);
    /* a second copy into the same range state reuses its buffer */
    uint8_t *kept = w1.ubo_host[1][2];
    CHECK(nvn_gfx_range_copy(&w1, &owner));
    CHECK(w1.ubo_host[1][2] == kept);
    CHECK_EQ(w1.ubo_host[1][2][100], 0x5au);
    /* the owner adopts range 2's end state: its bytes, in the owner's own buffer */
    uint8_t *mine = owner.ubo_host[1][2];
    w2.line_width = 5.0f;
    CHECK(nvn_gfx_range_adopt(&owner, &w2));
    CHECK(owner.line_width == 5.0f);
    CHECK(owner.ubo_host[1][2] == mine);
    CHECK_EQ(owner.ubo_host[1][2][100], 0x99u);
    CHECK(owner.ubo_host[1][2] != w2.ubo_host[1][2]);
    nvn_gfx_range_free(&w1);
    nvn_gfx_range_free(&w2);
    nvn_gfx_range_free(&owner);
}

/** @brief Replays s on queue q (heap + 0x800) with ranges on the worker thread (par) or in place; hash of the calls. */
static int par_replay(rl_ctx *c, uint64_t heap, const nvn_cmdset *s, uint64_t mem, bool par, uint64_t *hash,
                      uint64_t *joined, uint64_t *batches, uint64_t *mismatches)
{
    nvn_rec_stats st0, st1;
    nvn_rec_stats_get(&st0);
    memset(t_mem() + mem, 0, 0x1000);
    uint64_t t0, j0, t1, j1;
    nvn_vk_par_counts(&t0, &j0);
    nvn_vk_par_force(par ? 1 : 0, 0);
    nvn_rec_test_mode(2, true);
    uint64_t hs[64];
    nvn_rec_test_hashes(hs, 64);
    int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
    if (rc == RL_OK && !nvn_vk_settle())
        rc = -1;
    uint32_t n = nvn_rec_test_hashes(hs, 64);
    *hash = n;
    nvn_rec_stats_get(&st1);
    *batches = st1.batches - st0.batches;
    *mismatches = st1.mismatches - st0.mismatches;
    nvn_rec_test_mode(-1, true);
    nvn_vk_par_force(-1, 4);
    nvn_vk_par_counts(&t1, &j1);
    *joined = j1 - j0;
    return rc;
}

/* The first fill models a storage write to an owned import. Even a second
 * command in that range must not be published against the old backing. */
TEST(nvn_worker_pool_migration_precedes_the_next_range)
{
    RECORDING(c, heap, cb);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t mem = heap + 0x100000;
    CHECK(nvn_pool_make(heap + 0x100, mem, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap + 0x100);
    CHECK(gpu && gpu != mem);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 11), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 4, 4, 22), RET);
    FINISHED(s, c, cb);
    uint64_t hash, joins[2], batches, mismatches, t0, j0, t1, j1;
    uint64_t reads = nvn_pool_stored_setting_reads();
    bool due[2];
    nvn_vk_par_counts(&t0, &j0);
    for (unsigned i = 0; i < 2; i++) {
        nvn_test_store_gpu = i ? 0 : gpu;
        CHECK_EQ(par_replay(c, heap, s, mem, true, &hash, &joins[i], &batches, &mismatches), RL_OK);
        due[i] = nvn_pool_migrations_due();
        CHECK_EQ(rl_ld32(t_mem(), mem), 11u);
        CHECK_EQ(rl_ld32(t_mem(), mem + 4), 22u);
        CHECK_EQ(mismatches, 0u);
        t_note("range %u joins=%llu due=%d reads=%llu\n", i, (unsigned long long)joins[i], due[i],
               (unsigned long long)(nvn_pool_stored_setting_reads() - reads));
    }
    nvn_vk_par_counts(&t1, &j1);
    CHECK_EQ(nvn_pool_stored_setting_reads() - reads, 1u);
    CHECK(!due[0] && !due[1]);
    /* The first submission splits after the store; only its tail may
     * join. The next submission can join both fills as a single range. */
    CHECK_EQ(t1 - t0, 3u);
    CHECK_EQ(joins[0], NVN_TEST_JOINS(1));
    CHECK_EQ(joins[1], NVN_TEST_JOINS(1));
}

/**
 * Replay ranges prepared on the worker thread and joined write the bytes of the same ranges replayed in place, in the
 * same batches, and the recorder runs every joined call as encoded (check mode): three runs of buffer clears (each a
 * range), ended by buffer copies, replayed with every range handed to the worker. (The calls themselves were compared
 * one by one when this was written: the same barriers and fills with the same arguments; two runs differ only in the
 * batch's command buffer and its done word's sequence, serial runs too, so a whole-batch hash cannot compare them.)
 */
TEST(nvn_replay_ranges_prepared_on_a_worker_thread_make_the_calls_of_the_ranges_in_place)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_replay_ranges_prepared_on_a_worker_thread_make_the_calls_of_the_ranges_in_place);
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < 6; i++)
            CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x100 + 0x40 * (uint64_t)(6 * k + i), 32,
                          0x11223344u * (uint32_t)(k + 1) + (uint32_t)i),
                     RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 0x100 + 0x40 * (uint64_t)(6 * k),
                      gpu + 0xa00 + 0x40 * (uint64_t)k, 16),
                 RET);
    }
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 21);
    static uint8_t ser[0x1000];
    uint64_t h_ser, h_par, j_ser, j_par, b_ser, b_par, m_ser, m_par;
    CHECK_EQ(par_replay(c, heap, s, mem, false, &h_ser, &j_ser, &b_ser, &m_ser), RL_OK);
    CHECK_EQ(m_ser, 0u);
    memcpy(ser, t_mem() + mem, sizeof ser);
    CHECK_EQ(j_ser, 0u);
    for (int it = 0; it < 5; it++) {
        CHECK_EQ(par_replay(c, heap, s, mem, true, &h_par, &j_par, &b_par, &m_par), RL_OK);
        /* every range went to the worker and was joined, in the same batches, each run as encoded */
        CHECK_EQ(h_par, h_ser);
        CHECK_EQ(j_par, getenv("RELIFT_NVN_SYNC") ? 0u : NVN_TEST_JOINS(3u));
        CHECK_EQ(b_par, b_ser);
        CHECK_EQ(m_par, 0u);
        CHECK(memcmp(t_mem() + mem, ser, sizeof ser) == 0);
    }
    CHECK_EQ(t_mem()[mem + 0xa00 + 0x40 * 2], (uint8_t)(0x11223344u * 3));
}

typedef struct {
    nvn_rctx *rc;
    bool texset, draws, image;
    const char *why;
} lazy_job;

static void *lazy_worker(void *arg)
{
    lazy_job *j = arg;
    nvn_vk_rctx_use(j->rc);
    j->texset = nvn_texset_layout() != NULL;
    j->draws = nvn_draw_layouts();
    replay r = { 0 };
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1 };
    j->image = nvn_vk_image_desc(&r, &d, 0x1000) != NULL;
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(j->rc, &j->why);
    return NULL;
}

/**
 * The objects the replay makes once, at the first draw (the texture set, the draws' layouts), and images, are never
 * made or found by a thread preparing a range: it leaves the range to the replay thread instead (in Scarlet's battle the first range went
 * to the worker before any draw had run, and the worker made the texture set while the replay thread could use it).
 */
TEST(nvn_a_range_worker_never_makes_the_objects_the_first_draw_makes)
{
    static lazy_job j;
    memset(&j, 0, sizeof j);
    j.rc = nvn_vk_rctx_new();
    CHECK(j.rc != NULL);
    nvn_vk_rctx_copy(j.rc, NULL);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, lazy_worker, &j), 0);
    pthread_join(th, NULL);
    CHECK(!j.texset);
    CHECK(!j.draws);
    /* nor finds or makes an image (finding one retires, syncs or moves images) */
    CHECK(!j.image);
    CHECK(j.why != NULL);
    nvn_vk_rctx_free(j.rc);
}

/**
 * A range the worker thread refuses is counted under the reason it recorded, never as unexplained: a range of draws
 * with no program bound fails on the worker (the stop it would make is the replay thread's) and the refusal names it.
 */
TEST(nvn_a_range_refused_on_the_worker_thread_names_its_reason)
{
    RECORDING(c, heap, cb);
    if (!T_NEED_NVN_READY())
        return;
    for (int i = 0; i < 3; i++)
        CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 3), RET);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_a_range_refused_on_the_worker_thread_names_its_reason);
    (void)mem;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu, gpu + 0x100, 16), RET);
    FINISHED(s, c, cb);
    uint64_t t0, j0, t1, j1;
    /* A cold draw may stage descriptors outside the recorder. Explicitly
     * supply the batch this worker-refusal test requires. */
    replay batch = { .c = c, .mem = t_mem(), .s = s };
    CHECK(nvn_vk_begin(&batch));
    nvn_vk_par_counts(&t0, &j0);
    nvn_vk_par_force(1, 0);
    (void)nvn_vk_run(c, t_mem(), heap + 0x800, s);
    nvn_vk_par_force(-1, 1);
    (void)nvn_vk_settle();
    nvn_vk_par_counts(&t1, &j1);
    CHECK(t1 - t0 >= 1u);
    CHECK_EQ(j1 - j0, 0u);
    const char *why = nvn_vk_par_last_why();
    CHECK(why != NULL);
    if (why)
        t_note("  refused: %s\n", why);
    CHECK(why && !strstr(why, "no reason"));
}

typedef struct {
    nvn_rctx *rc;
    int calls, rc_stage;
    const char *why;
} stage_job;

static int count_stage(replay *r, void *arg)
{
    (void)r;
    ((stage_job *)arg)->calls++;
    return RL_OK;
}

static void *stage_worker(void *arg)
{
    stage_job *j = arg;
    nvn_vk_rctx_use(j->rc);
    replay r = { 0 };
    j->rc_stage = nvn_vk_stage(&r, count_stage, j, "a test stage");
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(j->rc, &j->why);
    return NULL;
}

/**
 * A thread preparing a range stages a draw's data (nvn_vk_stage) when the memory mirrors' sync has nothing to do: the
 * stage runs once on the worker and the range does not fail (in Scarlet's battle every draw's staging failed its range
 * before this, 54 ranges a present).
 */
TEST(nvn_a_range_worker_stages_a_draw_when_the_mirrors_have_nothing_to_sync)
{
    CHECK(nvn_mirror_sync_idle());
    static stage_job j;
    memset(&j, 0, sizeof j);
    j.rc = nvn_vk_rctx_new();
    CHECK(j.rc != NULL);
    nvn_vk_rctx_copy(j.rc, NULL);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, stage_worker, &j), 0);
    pthread_join(th, NULL);
    CHECK_EQ(j.rc_stage, RL_OK);
    CHECK_EQ(j.calls, 1);
    CHECK(j.why == NULL);
    nvn_vk_rctx_free(j.rc);
}

typedef struct {
    nvn_rctx *rc;
    const char *why;
} mark_job;

static void *mark_worker(void *arg)
{
    mark_job *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_vk_mark_write_range(0x5000000, 64);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(j->rc, &j->why);
    return NULL;
}

/**
 * The batch's write marks are the replay thread's: a thread preparing a range logs the guest writes it marks and
 * leaves the batch's marks as they were (a refused range leaves nothing behind); joining the range makes them.
 */
TEST(nvn_a_range_worker_leaves_the_batchs_write_marks_alone)
{
    RECORDING(c, heap, cb);
    (void)cb;
    if (!T_NEED_NVN_READY())
        return;
    replay r = { .c = c, .mem = t_mem() };
    CHECK(nvn_vk_begin(&r));
    CHECK(!nvn_vk_recording_writes(0x5000000, 64));
    static mark_job j;
    memset(&j, 0, sizeof j);
    j.rc = nvn_vk_rctx_new();
    CHECK(j.rc != NULL);
    nvn_vk_rctx_copy(j.rc, NULL);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, mark_worker, &j), 0);
    pthread_join(th, NULL);
    CHECK(j.why == NULL);
    CHECK(!nvn_vk_recording_writes(0x5000000, 64));
    nvn_vk_rctx_join_marks(j.rc);
    CHECK(nvn_vk_recording_writes(0x5000000, 64));
    CHECK(nvn_vk_flush(&r));
    nvn_vk_rctx_free(j.rc);
    (void)heap;
}

typedef struct {
    nvn_rctx *rc;
    bool left;
} core_job;

static void *core_worker(void *arg)
{
    core_job *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_core_leave();
    j->left = nvn_core_left();
    nvn_core_return();
    nvn_vk_rctx_use(NULL);
    return NULL;
}

/**
 * A thread preparing a replay range holds no guest core, so the draw path's leave and return of the core (around a
 * pipeline make) do nothing there; giving up a core it does not hold stalled Scarlet's presents at 776.
 */
TEST(nvn_a_range_worker_never_leaves_a_guest_core)
{
    static core_job j;
    memset(&j, 0, sizeof j);
    j.rc = nvn_vk_rctx_new();
    CHECK(j.rc != NULL);
    nvn_vk_rctx_copy(j.rc, NULL);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, core_worker, &j), 0);
    pthread_join(th, NULL);
    CHECK(!j.left);
    nvn_vk_rctx_free(j.rc);
}

/** Write a tiny uncompressed shader table. The guest programs just identify the stages and keys;
 * the fixture supplies the translations. Use normal SetShaders, BindProgram and module lookup. */
static void indirect_table(const char *dir, uint64_t mem)
{
    /* glslc -O -mfmt=c on each shader:
     * #version 450
     * void main() {
     *     const vec2 p[6]=vec2[6](vec2(0,-1),vec2(1,-1),vec2(0,1),vec2(0,1),vec2(1,-1),vec2(1,1));
     *     gl_Position=vec4(p[gl_VertexIndex%6]+vec2(float(gl_VertexIndex/6)-1.,0),0,1);
     * }
     */
    static const uint32_t vs[] = {
        0x07230203, 0x00010000, 0x000d000b, 0x00000030, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
        0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000,
        0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x0000001c, 0x00030047, 0x0000000b, 0x00000002, 0x00050048,
        0x0000000b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001,
        0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b,
        0x00000004, 0x00040047, 0x0000001c, 0x0000000b, 0x0000002a, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
        0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015,
        0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a,
        0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x00040020,
        0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e,
        0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040017, 0x00000010, 0x00000006,
        0x00000002, 0x0004002b, 0x00000008, 0x00000011, 0x00000006, 0x0004001c, 0x00000012, 0x00000010, 0x00000011,
        0x0004002b, 0x00000006, 0x00000013, 0x00000000, 0x0004002b, 0x00000006, 0x00000014, 0xbf800000, 0x0005002c,
        0x00000010, 0x00000015, 0x00000013, 0x00000014, 0x0004002b, 0x00000006, 0x00000016, 0x3f800000, 0x0005002c,
        0x00000010, 0x00000017, 0x00000016, 0x00000014, 0x0005002c, 0x00000010, 0x00000018, 0x00000013, 0x00000016,
        0x0005002c, 0x00000010, 0x00000019, 0x00000016, 0x00000016, 0x0009002c, 0x00000012, 0x0000001a, 0x00000015,
        0x00000017, 0x00000018, 0x00000018, 0x00000017, 0x00000019, 0x00040020, 0x0000001b, 0x00000001, 0x0000000e,
        0x0004003b, 0x0000001b, 0x0000001c, 0x00000001, 0x0004002b, 0x0000000e, 0x0000001e, 0x00000006, 0x00040020,
        0x00000020, 0x00000007, 0x00000012, 0x00040020, 0x00000022, 0x00000007, 0x00000010, 0x00040020, 0x0000002e,
        0x00000003, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
        0x0004003b, 0x00000020, 0x00000021, 0x00000007, 0x0004003d, 0x0000000e, 0x0000001d, 0x0000001c, 0x0005008b,
        0x0000000e, 0x0000001f, 0x0000001d, 0x0000001e, 0x0003003e, 0x00000021, 0x0000001a, 0x00050041, 0x00000022,
        0x00000023, 0x00000021, 0x0000001f, 0x0004003d, 0x00000010, 0x00000024, 0x00000023, 0x00050087, 0x0000000e,
        0x00000026, 0x0000001d, 0x0000001e, 0x0004006f, 0x00000006, 0x00000027, 0x00000026, 0x00050083, 0x00000006,
        0x00000028, 0x00000027, 0x00000016, 0x00050050, 0x00000010, 0x00000029, 0x00000028, 0x00000013, 0x00050081,
        0x00000010, 0x0000002a, 0x00000024, 0x00000029, 0x00050051, 0x00000006, 0x0000002b, 0x0000002a, 0x00000000,
        0x00050051, 0x00000006, 0x0000002c, 0x0000002a, 0x00000001, 0x00070050, 0x00000007, 0x0000002d, 0x0000002b,
        0x0000002c, 0x00000013, 0x00000016, 0x00050041, 0x0000002e, 0x0000002f, 0x0000000d, 0x0000000f, 0x0003003e,
        0x0000002f, 0x0000002d, 0x000100fd, 0x00010038
    };
    /* #version 450
     * layout(location=0) out vec4 c;
     * void main(){ c=gl_FragCoord.x<8.?vec4(1,0,0,1):vec4(0,1,0,1); }
     */
    static const uint32_t fs[] = {
        0x07230203, 0x00010000, 0x000d000b, 0x0000001b, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
        0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004,
        0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x00030010, 0x00000004, 0x00000007, 0x00040047,
        0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000b, 0x0000000b, 0x0000000f, 0x00020013, 0x00000002,
        0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
        0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003,
        0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x00040015,
        0x0000000c, 0x00000020, 0x00000000, 0x0004002b, 0x0000000c, 0x0000000d, 0x00000000, 0x00040020, 0x0000000e,
        0x00000001, 0x00000006, 0x0004002b, 0x00000006, 0x00000011, 0x41000000, 0x00020014, 0x00000012, 0x0004002b,
        0x00000006, 0x00000014, 0x3f800000, 0x0004002b, 0x00000006, 0x00000015, 0x00000000, 0x0007002c, 0x00000007,
        0x00000016, 0x00000014, 0x00000015, 0x00000015, 0x00000014, 0x0007002c, 0x00000007, 0x00000017, 0x00000015,
        0x00000014, 0x00000015, 0x00000014, 0x00040017, 0x00000018, 0x00000012, 0x00000004, 0x00050036, 0x00000002,
        0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x0000000e, 0x0000000f, 0x0000000b,
        0x0000000d, 0x0004003d, 0x00000006, 0x00000010, 0x0000000f, 0x000500b8, 0x00000012, 0x00000013, 0x00000010,
        0x00000011, 0x00070050, 0x00000018, 0x00000019, 0x00000013, 0x00000013, 0x00000013, 0x00000013, 0x000600a9,
        0x00000007, 0x0000001a, 0x00000019, 0x00000016, 0x00000017, 0x0003003e, 0x00000009, 0x0000001a, 0x000100fd,
        0x00010038
    };
    static const uint8_t bra_self[16] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    char key[2][65];
    for (unsigned i = 0; i < 2; i++) {
        uint64_t code = mem + 256 * i, len;
        memset(t_mem() + code, 0, 128);
        rl_st32(t_mem(), code, 1u | (4u << 5) | ((i ? 5u : 1u) << 10));
        memcpy(t_mem() + code + 128, bra_self, sizeof bra_self);
        CHECK(nvn_shader_key(t_mem(), code, key[i], &len));
        CHECK_EQ(nvn_shader_stage(t_mem(), code), (int)i);
    }
    enum { HEAD = 12 + 2 * 40 };
    uint8_t spv[HEAD + sizeof vs + sizeof fs] = "RLSPV001", spi[HEAD] = "RLSPI006";
    rl_st32(spv, 8, 2);
    rl_st32(spi, 8, 2);
    uint32_t at = HEAD;
    for (unsigned i = 0; i < 2; i++) {
        unsigned stage = i ^ (strcmp(key[0], key[1]) > 0);
        unsigned e = 12 + 40 * i;
        for (unsigned j = 0; j < 32; j++) {
            unsigned byte;
            CHECK_EQ(sscanf(key[stage] + 2 * j, "%2x", &byte), 1);
            spi[e + j] = spv[e + j] = (uint8_t)byte;
        }
        uint32_t n = stage ? sizeof fs : sizeof vs;
        rl_st32(spv, e + 32, at);
        rl_st32(spv, e + 36, n / 4);
        memcpy(spv + at, stage ? fs : vs, n);
        at += n;
    }
    for (unsigned i = 0; i < 2; i++) {
        char path[560];
        int written = snprintf(path, sizeof path, "%s/table.%s", dir, i ? "rlspi" : "rlspv");
        CHECK(written >= 0 && (size_t)written < sizeof path);
        FILE *fp = fopen(path, "wb");
        CHECK(fp != NULL);
        CHECK_EQ(fwrite(i ? spi : spv, i ? sizeof spi : sizeof spv, 1, fp), 1u);
        CHECK_EQ(fclose(fp), 0);
    }
}

static void replay_pixels(rl_ctx *c, uint64_t heap, const nvn_cmdset *s, unsigned mode, unsigned tries,
                          unsigned joins, unsigned flushes, unsigned immediate)
{
    uint64_t t0, j0, t1, j1, before[3], after[3];
    nvn_vk_par_counts(&t0, &j0);
    nvn_draw_indirect_counts(before);
    /* During the external fixture pair, the first run remains a serial
     * warmup in both processes. Compare the second replay across policies. */
    if (getenv("NVN_FIXTURE_WORKER") && *getenv("NVN_FIXTURE_WORKER") == '0')
        mode = 0;
    nvn_vk_par_force(mode, 1);
    nvn_rec_test_mode(2, true);
    nvn_vk_chunk_force_due(-1);
    int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
    bool done = nvn_vk_settle();
    nvn_vk_chunk_force_due(0);
    nvn_rec_test_mode(-1, true);
    nvn_vk_par_force(-1, 1);
    CHECK_EQ(rc, RL_OK);
    CHECK(done);
    nvn_vk_par_counts(&t1, &j1);
    nvn_draw_indirect_counts(after);
    t_note("mode=%u attempts=%llu joins=%llu\n", mode, (unsigned long long)(t1 - t0), (unsigned long long)(j1 - j0));
    CHECK_EQ(t1 - t0, tries * mode);
    CHECK_EQ(after[0] - before[0], flushes);
    CHECK_EQ(after[1] - before[1], 0u);
    CHECK_EQ(after[2] - before[2], immediate);
    if (j1 - j0 != NVN_TEST_JOINS(joins * mode))
        t_note("unexpected joins, last refusal: %s\n", nvn_vk_par_last_why());
    CHECK_EQ(j1 - j0, NVN_TEST_JOINS(joins * mode));
}

static void array_pixels(rl_ctx *c, uint64_t heap, uint64_t cb, uint64_t gpu, uint64_t tex, uint64_t region, bool fault)
{
    uint64_t mem = heap + 0x100000;
    /* Ordinary float data that looks exactly like the worker upload handle. */
    memset(t_mem() + heap + 0x760, 0, 16);
    rl_st32(t_mem(), heap + 0x764, 0xfff60000u);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetBlendColor, cb, heap + 0x760, 0, 0), RET);
    memset(t_mem() + heap + 0x740, 0, 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    c->x[4] = 2;
    c->x[5] = 32;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawArraysIndirectCount, cb, 4, gpu + 32, gpu), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);
    FINISHED(s, c, cb);

    uint8_t serial[16 * 8 * 4];
    for (unsigned mode = 0; mode < 2; mode++) {
        memset(t_mem() + mem, 0, 0x2000);
        /* Both triangles on the right must draw. A third record would paint the left red. */
        rl_st32(t_mem(), mem, 3);
        memcpy(t_mem() + mem + 32, (uint32_t[]){ 3, 1, 6 }, 12);
        memcpy(t_mem() + mem + 64, (uint32_t[]){ 3, 1, 9 }, 12);
        memcpy(t_mem() + mem + 96, (uint32_t[]){ 6, 1, 0 }, 12);
        if (mode && fault) {
            nvn_vk_par_force(1, 1);
            nvn_rec_test_mode(2, true);
            nvn_vk_test_join_failure(true);
            int rc = nvn_vk_run(c, t_mem(), heap + 0x800, s);
            /* A failed scheduler item remains queued. A subsequent pump
             * must not send it to the worker (or to serial replay) again. */
            uint64_t t0, j0, t1, j1;
            nvn_vk_par_counts(&t0, &j0);
            int again = NVN_TEST_JOINS(1) ? nvn_vk_run(c, t_mem(), heap + 0x800, s) : RL_OK;
            nvn_vk_par_counts(&t1, &j1);
            unsigned reentries = nvn_vk_test_join_failure(false);
            CHECK_EQ(t0, t1);
            CHECK_EQ(again, rc);
            nvn_rec_test_mode(-1, true);
            nvn_vk_par_force(-1, 1);
            CHECK_EQ(reentries, 0u);
            if (NVN_TEST_JOINS(1)) {
                CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
                CHECK_EQ(rc, RL_PENDING);
            } else {
                /* Forced refusal never reaches the injection site. */
                CHECK_EQ(rc, RL_OK);
                CHECK_EQ(c->pend.kind, 0);
            }
            return;
        }
        replay_pixels(c, heap, s, mode, 1, 1, 0, 2);
        uint8_t *pixels = t_mem() + mem + 0x1000;
        if (!mode)
            memcpy(serial, pixels, sizeof serial);
        else
            CHECK(!memcmp(serial, pixels, sizeof serial));
        for (unsigned i = 0; i < 16 * 8; i++)
            CHECK_EQ(rl_ld32(pixels, 4 * i), i % 16 < 8 ? 0u : 0xff00ff00u);
    }
}

enum pixel_case { INDEXED_MULTI, ARRAY_MULTI, JOIN_FAILURE, BYTE_INDICES, CONDITIONAL, SCENE, MOTION, OBJECT, LATE_BIND };

/* The first draw can record successfully. The following byte-index draw must read the clear,
 * forcing a late refusal if posted. Warm the pipeline, prove the retry, then enable one
 * feature: even the first draw must now run on the owner only. */
static void refusal_after_draw(rl_ctx *c, uint64_t heap, uint64_t cb, uint64_t gpu, uint64_t tex, uint64_t region,
                               enum pixel_case which)
{
    uint64_t mem = heap + 0x100000;
    memset(t_mem() + heap + 0x740, 0, 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 6, 6), RET);
    if (which == LATE_BIND)
        CHECK_EQ(call(c, nvnh_nvnCommandBufferBindProgram, cb, heap + 0x4000, 3, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 0x03020100), RET);
    c->x[4] = gpu;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawElements, cb, 4, 0, 6), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);
    FINISHED(s, c, cb);
    for (unsigned i = 0; i < 3; i++) {
        if (i == 1 && which == LATE_BIND)
            continue;
        if (i == 2 && which == SCENE) {
            rl_scene_upscale d = { .game_share = 1 };
            rl_scene_upscale_ask(&d);
            CHECK(rl_scene_upscale_asked(&d));
        }
        if (i == 2 && (which == MOTION || which == OBJECT)) {
            CHECK_EQ(rl_settings_set("picture.upscaler", "fsr2"), RL_SETTING_OK);
            CHECK(rl_motion_wanted());
            CHECK_EQ(nvn_objmotion_on(), which == OBJECT);
        }
        memset(t_mem() + mem, 0, 0x2000);
        rl_st32(t_mem(), mem + 4, 0x0504);
        replay_pixels(c, heap, s, i != 0, i == 1, 0, 0, 0);
        for (unsigned j = 0; j < 16 * 8; j++)
            CHECK_EQ(rl_ld32(t_mem(), mem + 0x1000 + 4 * j), j % 16 < 8 ? 0xff0000ffu : 0xff00ff00u);
    }
    if (which == SCENE)
        rl_scene_upscale_drop();
    if (which == MOTION || which == OBJECT)
        CHECK_EQ(rl_settings_set("picture.upscaler", "auto"), RL_SETTING_OK);
}

/** The clear and CPU read share a worker range. Neither the old indices nor the old predicate
 * would paint the left half. A correct replay must reject the range and paint it red. */
static void local_write_pixels(rl_ctx *c, uint64_t heap, uint64_t cb, uint64_t gpu, uint64_t tex,
                               uint64_t region, enum pixel_case which)
{
    uint64_t mem = heap + 0x100000;
    memset(t_mem() + heap + 0x740, 0, 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    if (which == BYTE_INDICES) {
        /* Replace the first four indices; the two trailing bytes already hold 4 and 5. */
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 0x03020100), RET);
        c->x[4] = gpu;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawElements, cb, 4, 0, 6), RET);
    } else {
        /* The two reports become equal only after the clear. */
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 1), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnableConditional, cb, 0, gpu, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArrays, cb, 4, 0, 6), RET);
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderEnable, cb, 1, 0, 0), RET);
    }
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);
    FINISHED(s, c, cb);

    uint8_t serial[16 * 8 * 4];
    for (unsigned mode = 0; mode < 2; mode++) {
        memset(t_mem() + mem, 0, 0x2000);
        if (which == BYTE_INDICES)
            rl_st32(t_mem(), mem + 4, 0x0504);
        else
            rl_st64(t_mem(), mem + 16, 1);
        replay_pixels(c, heap, s, mode, 1, 0, 0, 0);
        uint8_t *pixels = t_mem() + mem + 0x1000;
        if (!mode)
            memcpy(serial, pixels, sizeof serial);
        else
            CHECK(!memcmp(serial, pixels, sizeof serial));
        for (unsigned i = 0; i < 16 * 8; i++)
            CHECK_EQ(rl_ld32(pixels, 4 * i), i % 16 < 8 ? 0xff0000ffu : 0u);
    }
}

static void indirect_pixels(rl_ctx *c, uint64_t heap, uint64_t cb, const char *dir, enum pixel_case which)
{
    uint64_t mem = heap + 0x100000;
    indirect_table(dir, mem + 0x6000);
    if (t_stopped())
        return;
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import()))
        return;
    CHECK(nvn_pool_make(heap + 0x100, mem, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap + 0x100);
    CHECK(gpu && gpu != mem);
    uint64_t prog = heap + 0x4000, stages = heap + 0x5000;
    rl_st64(t_mem(), stages, gpu + 0x6000);
    rl_st64(t_mem(), stages + 8, 0);
    rl_st64(t_mem(), stages + 16, gpu + 0x6100);
    rl_st64(t_mem(), stages + 24, 0);
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, heap, 0, 0), RET);
    CHECK_EQ(c->x[0], 1u);
    CHECK_EQ(call(c, nvnh_nvnProgramSetShaders, prog, 2, stages, 0), RET);
    CHECK_EQ(c->x[0], 1u);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindProgram, cb, prog, 3, 0), RET);
    nvn_tex_desc d = { .target = 1,
                       .format = 37,
                       .width = 16,
                       .height = 8,
                       .depth = 1,
                       .levels = 1,
                       .swizzle = { 2, 3, 4, 5 },
                       .pool = heap + 0x100,
                       .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x3000, region = heap + 0x600, list = heap + 0x700;
    nvn_region rg = { 0, 0, 0, 16, 8, 1 };
    memcpy(t_mem() + region, &rg, sizeof rg);
    rl_st64(t_mem(), list, tex);
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[4] = c->x[5] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetRenderTargets, cb, 1, list, 0), RET);
    c->x[4] = 8;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetViewport, cb, 0, 0, 16), RET);
    c->x[4] = 8;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetScissor, cb, 0, 0, 16), RET);

    if (which >= SCENE) {
        refusal_after_draw(c, heap, cb, gpu, tex, region, which);
        return;
    }
    if (which == BYTE_INDICES || which == CONDITIONAL) {
        local_write_pixels(c, heap, cb, gpu, tex, region, which);
        return;
    }
    if (which == ARRAY_MULTI || which == JOIN_FAILURE) {
        array_pixels(c, heap, cb, gpu, tex, region, which == JOIN_FAILURE);
        return;
    }
    /* The GPU raises the first record from three vertices to six, covering the entire left half. */
    memset(t_mem() + heap + 0x740, 0, 16);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 6), RET);
    c->x[4] = gpu;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawElementsIndirect, cb, 4, 2, gpu + 1024), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x1000);

    /* One to two indexed records, 32 bytes apart. Each paints one triangle on the right. */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 64, 4, 2), RET);
    c->x[4] = gpu + 96;
    c->x[5] = gpu + 64;
    c->x[6] = 3;
    c->x[7] = 32;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawElementsIndirectCount, cb, 4, 2, gpu + 1024), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x2000);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    /* Zero to five, limited to two array draws. Repaint both halves. */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 288, 4, 5), RET);
    c->x[4] = 2;
    c->x[5] = 32;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawArraysIndirectCount, cb, 4, gpu + 320, gpu + 288), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x3000);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferClearColor, cb, 0, heap + 0x740, 15), RET);
    /* Same two indexed records with a CPU count and a fresh clear: only green should survive. */
    c->x[4] = gpu + 96;
    c->x[5] = gpu + 384;
    c->x[6] = 3;
    c->x[7] = 32;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferMultiDrawElementsIndirectCount, cb, 4, 2, gpu + 1024), RET);
    copy_texture_to_buffer(c, cb, tex, region, gpu + 0x4000);
    FINISHED(s, c, cb);

    enum { BYTES = 16 * 8 * 4 };
    uint8_t serial[4][BYTES];
    bool gpu_indirect = g.indirect_first_instance;
    g.indirect_first_instance = false;
    for (unsigned mode = 0; mode < 2; mode++) {
        memset(t_mem() + mem, 0, 0x5000);
        memcpy(t_mem() + mem, (uint32_t[]){ 3, 1, 0 }, 12);
        rl_st32(t_mem(), mem + 64, 1);
        memcpy(t_mem() + mem + 96, (uint32_t[]){ 3, 1, 6 }, 12);
        memcpy(t_mem() + mem + 128, (uint32_t[]){ 6, 1, 9 }, 12);
        /* Vertices 0..5 form the left rectangle, 6..11 the right. Repeat the last triangle
         * to keep the second record at six indices without changing coverage. */
        for (unsigned i = 0; i < 12; i++)
            rl_st32(t_mem(), mem + 1024 + i * 4, i);
        for (unsigned i = 12; i < 15; i++)
            rl_st32(t_mem(), mem + 1024 + i * 4, i - 3);
        memcpy(t_mem() + mem + 320, (uint32_t[]){ 6, 1, 0, 0, 0, 0, 0, 0, 6, 1, 6, 0 }, 48);
        rl_st32(t_mem(), mem + 384, 2);

        /* Refusals do not count twice: three flushes, two immediate record reads and the final count and records. */
        replay_pixels(c, heap, s, mode, 4, 1, 3, 4);
        for (unsigned z = 0; z < 4; z++) {
            uint8_t *pixels = t_mem() + mem + 0x1000 * (z + 1);
            if (!mode)
                memcpy(serial[z], pixels, BYTES);
            else
                CHECK(!memcmp(serial[z], pixels, BYTES));
            uint32_t left = z == 3 ? 0 : 0xff0000ffu, right = z == 0 ? 0 : 0xff00ff00u;
            for (unsigned i = 0; i < 16 * 8; i++)
                CHECK_EQ(rl_ld32(pixels, 4 * i), i % 16 < 8 ? left : right);
        }
    }
    g.indirect_first_instance = gpu_indirect;
}

static void draw_pixels(enum pixel_case which)
{
    RECORDING(c, heap, cb);
    char dir[512];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-indirect-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_NVN_SHADERS", dir, 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_TABLES", dir, 1), 0);
    indirect_pixels(c, heap, cb, dir, which);
    CHECK_EQ(nftw(dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
}

TEST(nvn_worker_refusal_after_draw_scene)
{
    draw_pixels(SCENE);
}

TEST(nvn_worker_refusal_after_draw_motion)
{
    CHECK_EQ(setenv("RELIFT_OBJECT_MOTION", "0", 1), 0);
    draw_pixels(MOTION);
}

TEST(nvn_worker_refusal_after_draw_object)
{
    CHECK_EQ(setenv("RELIFT_OBJECT_MOTION", "allcapture", 1), 0);
    draw_pixels(OBJECT);
}

TEST(nvn_worker_refusal_after_draw_late_bind)
{
    draw_pixels(LATE_BIND);
}

/** Only the last of four draw ranges can join: each earlier draw needs a flush to see its own
 * range's GPU write. Compare every intermediate readback with the serial replay and a fixed oracle. */
TEST(nvn_indexed_multidraw_on_the_worker_matches_serial_pixels)
{
    draw_pixels(INDEXED_MULTI);
}

/** A single array range with no prior GPU writes must join, respect the stride and clamp the count. */
TEST(nvn_array_multidraw_on_the_worker_matches_serial_pixels)
{
    draw_pixels(ARRAY_MULTI);
}

TEST(nvn_worker_fatal_join_never_replays_a_published_range)
{
    draw_pixels(JOIN_FAILURE);
}

TEST(nvn_worker_clear_before_byte_indices_matches_serial_pixels)
{
    draw_pixels(BYTE_INDICES);
}

TEST(nvn_worker_clear_before_conditional_matches_serial_pixels)
{
    draw_pixels(CONDITIONAL);
}

#ifdef RL_CHECKS
TEST(nvn_predicate_completion_does_not_touch_the_recording_cache)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t at = t_heap(c, 0x200000);
    CHECK(at != 0);
    CHECK(nvn_counters_test_predicate_completion(at));
}

TEST(nvn_predicate_only_batches_do_not_exhaust_the_slot)
{
    CHECK(nvn_counters_test_predicate_capacity());
}

TEST(nvn_predicate_slot_reuse_drops_the_old_cache_entry)
{
    CHECK(nvn_counters_test_predicate_reuse());
}

static PFN_vkEndCommandBuffer counter_end;
static unsigned counter_ends;

static VkResult reject_counter_end(VkCommandBuffer cmd)
{
    VkResult result = counter_end(cmd);
    if (result != VK_SUCCESS)
        return result;
    counter_ends++;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

TEST(nvn_failed_batch_end_abandons_reports)
{
    CHECK_EQ(setenv("RELIFT_NVN_TIMELINE_SIGNAL", "gpu", 1), 0);
    RECORDING(c, heap, cb);
    (void)cb;
    if (!T_NEED_NVN_READY())
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    uint64_t at = heap + 0x100000;
    rl_st32(t_mem(), at, 17);
    CHECK(nvn_vk_settle() && nvn_vk_begin(&r));
    CHECK_EQ(nvn_counters_report_value(&r, 41, at), RL_OK);
    CHECK(nvn_counters_report_due(at, 16) && nvn_counters_have_reports());
    CHECK_EQ(nvn_counters_reports_pending(), 1u);
    uint64_t before = nvn_vk_submitted();
    counter_ends = 0;
    counter_end = (PFN_vkEndCommandBuffer)g.fns.f[VKG_vkEndCommandBuffer];
    g.fns.f[VKG_vkEndCommandBuffer] = (PFN_vkVoidFunction)reject_counter_end;
    bool accepted = nvn_vk_submit(&r);
    g.fns.f[VKG_vkEndCommandBuffer] = (PFN_vkVoidFunction)counter_end;
    CHECK(!accepted && !nvn_vk_recording());
    CHECK_EQ(counter_ends, 1u);
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK_EQ(nvn_counters_reports_pending(), 0u);
    CHECK(!nvn_counters_need_submit() && !nvn_counters_have_reports() && !nvn_counters_report_due(at, 16));
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK(nvn_vk_begin(&r));
    CHECK_EQ(nvn_counters_report_value(&r, 73, at + 64), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(nvn_vk_submitted(), before + 1);
    CHECK_EQ(rl_ld32(t_mem(), at), 17u);
    CHECK_EQ(rl_ld32(t_mem(), at + 64), 73u);
}

static PFN_vkWaitForFences counter_wait;
static unsigned counter_waits;

static VkResult timeout_completed_fence(VkDevice dev, uint32_t n, const VkFence *fences, VkBool32 all,
                                        uint64_t timeout)
{
    VkResult result = counter_wait(dev, n, fences, all, timeout);
    if (result != VK_SUCCESS)
        return result;
    counter_waits++;
    return VK_TIMEOUT;
}

TEST(nvn_checked_wait_failure_retains_open_reports)
{
    CHECK_EQ(setenv("RELIFT_NVN_TIMELINE_SIGNAL", "gpu", 1), 0);
    RECORDING(c, heap, cb);
    (void)cb;
    if (!T_NEED_NVN_READY())
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    uint64_t at = heap + 0x100000, code = at + 4096, len;
    static const uint8_t end[16] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    memcpy(t_mem() + code + 128, end, sizeof end);
    char key[65];
    CHECK(nvn_shader_key(t_mem(), code, key, &len));
    rl_st32(t_mem(), at, 17);
    uint64_t seq = nvn_vk_test_submit_batch();
    CHECK(seq && nvn_vk_begin(&r));
    CHECK_EQ(nvn_counters_report_value(&r, 41, at), RL_OK);
    CHECK(nvn_counters_report_due(at, 16));
    nvn_vk_spec_code(seq, t_mem(), code, key);
    VkCommandBuffer open = g.cb;
    counter_waits = 0;
    counter_wait = (PFN_vkWaitForFences)g.fns.f[VKG_vkWaitForFences];
    g.fns.f[VKG_vkWaitForFences] = (PFN_vkVoidFunction)timeout_completed_fence;
    bool accepted = nvn_vk_submit(&r);
    g.fns.f[VKG_vkWaitForFences] = (PFN_vkVoidFunction)counter_wait;
    CHECK(!accepted && nvn_vk_recording() && g.cb == open);
    CHECK_EQ(counter_waits, 1u);
    CHECK_EQ(nvn_vk_submitted(), seq);
    CHECK_EQ(nvn_counters_reports_pending(), 1u);
    CHECK(nvn_counters_have_reports() && nvn_counters_report_due(at, 16));
    CHECK_EQ(rl_ld32(t_mem(), at), 17u);
    CHECK(nvn_vk_submit(&r) && nvn_vk_flush(&r));
    CHECK_EQ(nvn_vk_submitted(), seq + 1);
    CHECK(!nvn_counters_have_reports() && !nvn_vk_recording());
    CHECK_EQ(rl_ld32(t_mem(), at), 41u);
}

static struct {
    unsigned calls;
    uint32_t instances, first;
} indirect_watch;

static void watch_indirect(uint32_t instances, uint32_t first)
{
    indirect_watch.calls++;
    indirect_watch.instances = instances;
    indirect_watch.first = first;
}

static void *reregister_indirect_watch(void *unused)
{
    (void)unused;
    nvn_draw_indirect_watch_for_test(watch_indirect);
    return NULL;
}

TEST(nvn_indirect_watch_is_owner_only)
{
    RECORDING(c, heap, cb);
    IMPORTED_POOL(c, heap, gpu, mem, nvn_indirect_watch_is_owner_only);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferDrawArraysIndirect, cb, 4, gpu, 0), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 1u);
    CHECK_EQ(s->cmds[0].op, NVN_CMD_DRAW_ARRAYS_INDIRECT);
    memset(t_mem() + mem, 0, 16);
    rl_st32(t_mem(), mem + 4, 1);
    rl_st32(t_mem(), mem + 8, 13);

    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st, .s = s };
    CHECK(nvn_vk_settle() && nvn_vk_begin(&r));
    CHECK(!nvn_vk_unsettled(mem, 16));
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_rec_seg_reset(seg, g.cb);

    indirect_watch.calls = 0;
    nvn_draw_indirect_watch_for_test(watch_indirect);
    pthread_t writer;
    CHECK_EQ(pthread_create(&writer, NULL, reregister_indirect_watch, NULL), 0);
    nvn_vk_rctx_use(rc);
    nvn_rec_seg_begin(seg);
    int worker = nvn_draw_range_cmd(&r, &s->cmds[0]);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(pthread_join(writer, NULL), 0);
    unsigned worker_calls = indirect_watch.calls;
    bool worker_refused = nvn_vk_rctx_failed(rc, NULL) && !nvn_rec_seg_calls(seg);
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);

    int owner = nvn_draw_range_cmd(&r, &s->cmds[0]);
    nvn_draw_indirect_watch_for_test(NULL);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(worker, RL_PENDING);
    CHECK(worker_refused);
    CHECK_EQ(owner, RL_OK);
    CHECK_EQ(worker_calls, 0u);
    CHECK_EQ(indirect_watch.calls - worker_calls, 1u);
    CHECK_EQ(indirect_watch.instances, 1u);
    CHECK_EQ(indirect_watch.first, 13u);
}
#endif

/* Use the same TLS and disposable segment as par_job. Resetting the context per observation makes
 * each refusal independent; an earlier failure cannot mask a later stale read. */
TEST(nvn_worker_deferred_reports_are_writers_before_join)
{
    RECORDING(c, heap, cb);
    (void)cb;
    if (!T_NEED_NVN_READY())
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    uint64_t at = heap + 0x100000, value;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    CHECK(nvn_vk_begin(&r));
    /* Create the slot's timestamp pool and reporting thread before the worker starts. */
    CHECK_EQ(nvn_counters_report(&r, 0, at + 64), RL_OK);
    CHECK(nvn_counters_report_due(at + 64, 16));
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_counters_ctx *cc = nvn_counters_ctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && cc && seg);
    unsigned refused_mask = 0;
    for (unsigned i = 0; i < 6; i++) {
        nvn_vk_rctx_copy(rc, NULL);
        CHECK(nvn_counters_ctx_start(cc));
        nvn_rec_seg_reset(seg, g.cb);
        nvn_vk_rctx_use(rc);
        nvn_counters_ctx_use(cc);
        nvn_rec_seg_begin(seg);
        int report = nvn_counters_report(&r, 0, at);
        /* Neither report covers this word; checking it must not force a retry. */
        bool clean = nvn_vk_reading_guest(at + 16, 8) && !nvn_vk_rctx_failed(rc, NULL) && !nvn_counters_ctx_failed(cc);
        bool refused, run;
        st.render_addr = at;
        st.render_mode = NVN_RENDER_IF_EQUAL;
        switch (i) {
        case 0: refused = nvn_counters_report_due(at + 15, 1); break;
        case 1: refused = nvn_counters_known(at, &value) < 0; break;
        case 2: refused = nvn_draw_render_enabled_gpu(&r, &run) != RL_OK; break;
        case 3: refused = !nvn_draw_indirect_settle(&r, at, 4); break;
        case 4: refused = !nvn_vk_reading_guest(at + 8, 8); break;
        default: refused = !nvn_vk_reading_guest(at + 64, 8); break;
        }
        nvn_rec_seg_end();
        nvn_counters_ctx_use(NULL);
        nvn_vk_rctx_use(NULL);
        CHECK_EQ(report, RL_OK);
        CHECK(clean && nvn_rec_seg_calls(seg));
        t_note("report probe %u refused=%d\n", i, refused);
        if (refused && nvn_vk_rctx_failed(rc, NULL))
            refused_mask |= 1u << i;
        CHECK(!nvn_counters_report_due(at, 16));
    }
    nvn_rec_seg_free(seg);
    CHECK_EQ(refused_mask, 0x3fu);
    nvn_counters_ctx_free(cc);
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_worker_uniform_views_respect_local_writes)
{
    RECORDING(c, heap, cb);
    (void)cb;
    CHECK_EQ(setenv("RELIFT_NVN_UB_OVERLAY", "1", 1), 0);
    if (!T_NEED_NVN_READY())
        return;
    replay r = { .c = c, .mem = t_mem() };
    CHECK(nvn_vk_begin(&r));
    uint64_t at = heap + 0x100000;
    uint8_t scratch[16], bytes[4] = { 1 };
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    unsigned refused_mask = 0;
    for (int i = 0; i < 3; i++) {
        g.uniform_pending = i != 0;
        nvn_vk_rctx_copy(rc, NULL);
        nvn_vk_rctx_use(rc);
        bool readable = nvn_vk_uniform_view(&r, at, 16, i == 2, scratch) != NULL;
        if (!i)
            nvn_vk_mark_write_range(at + 12, 4);
        else
            nvn_vk_mark_uniform_update(at + 12, 4, bytes);
        const uint8_t *p = nvn_vk_uniform_view(&r, at, 16, i == 2, scratch);
        nvn_vk_rctx_use(NULL);
        g.uniform_pending = false;
        t_note("uniform overlay=%d wait=%d refused=%d\n", i != 0, i == 2, !p);
        CHECK(readable);
        if (!p && nvn_vk_rctx_failed(rc, NULL))
            refused_mask |= 1u << i;
    }
    CHECK_EQ(refused_mask, 7u);
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_flush(&r));
}

static void worker_mirror_command(bool uniform)
{
    RECORDING(c, heap, cb);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t at = heap + 0x100000, pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, 0x40000, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(nvn_mirror_guest(at, 4));
    if (uniform)
        update_uniform_buffer(c, cb, gpu, 0, heap + 0x800, 4);
    else
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu, 4, 1), RET);
    FINISHED(s, c, cb);
    CHECK_EQ(s->n, 1u);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st, .s = s };
    CHECK(nvn_vk_begin(&r));
    CHECK(!nvn_mirror_sync_idle());
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_rec_seg_reset(seg, g.cb);
    nvn_vk_rctx_use(rc);
    nvn_rec_seg_begin(seg);
    int status = nvn_vk_cmd(&r, &s->cmds[0]);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    bool idle = nvn_mirror_sync_idle();
    t_note("mirror status=%d idle=%d calls=%u\n", status, idle, nvn_rec_seg_calls(seg));
    CHECK(status != RL_OK && nvn_vk_rctx_failed(rc, NULL));
    CHECK(!idle && !nvn_rec_seg_calls(seg));
    CHECK(!g.uniform_pending);
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);
    CHECK_EQ(nvn_vk_cmd(&r, &s->cmds[0]), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

TEST(nvn_worker_mirrored_clear_preserves_dirty_tracking) { worker_mirror_command(false); }
TEST(nvn_worker_mirrored_update_preserves_dirty_tracking) { worker_mirror_command(true); }

/* The earlier draw is disposable. The last element starts at 4 + 2*12,
 * so an R32G32_UINT needs 36 bound bytes, even when the pool is larger. */
TEST(nvn_worker_refusal_after_draw_integer_span)
{
    RECORDING(c, heap, cb);
    (void)cb;
    IMPORTED_POOL(c, heap, gpu, mem, nvn_worker_refusal_after_draw_integer_span);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.vb[0].addr = gpu;
    memset(t_mem() + mem, 7, 64);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    nvn_rec_test_mode(2, true);
    CHECK(nvn_vk_begin(&r));
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg);
    uint64_t off;
    unsigned refused = 0;
    for (unsigned i = 0; i < 4; i++) {
        uint32_t stride = i < 2 ? 12 : 0;
        st.vb[0].size = (i < 2 ? 36 : 12) - (i & 1);
        nvn_vk_rctx_copy(rc, NULL);
        nvn_rec_seg_reset(seg, g.cb);
        nvn_vk_rctx_use(rc);
        nvn_rec_seg_begin(seg);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        int status = nvn_draw_stage_integer(&r, 0, 4, stride, VK_FORMAT_R32G32_UINT, 3, &off);
        nvn_rec_seg_end();
        nvn_vk_rctx_use(NULL);
        CHECK_EQ(nvn_rec_seg_calls(seg), 1u);
        if (status != RL_OK && nvn_vk_rctx_failed(rc, NULL))
            refused |= 1u << i;
        else
            CHECK(status == RL_OK && !nvn_vk_rctx_failed(rc, NULL));
    }
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);
    st.vb[0].size = 36;
    CHECK_EQ(nvn_draw_stage_integer(&r, 0, 4, 12, VK_FORMAT_R32G32_UINT, 3, &off), RL_OK);
    st.vb[0].size--;
    int serial = nvn_draw_stage_integer(&r, 0, 4, 12, VK_FORMAT_R32G32_UINT, 3, &off);
    nvn_rec_test_mode(-1, true);
    t_note("integer refusal mask=%x serial=%d\n", refused, serial);
    CHECK_EQ(refused, 0xau);
    CHECK(serial != RL_OK);
}

TEST(nvn_worker_shader_key_and_mesh_ranges_validate_inputs)
{
    RECORDING(c, heap, cb);
    (void)cb;
    if (!T_NEED_NVN_READY())
        return;
    static nvn_gfx st;
    static nvn_module m;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    uint64_t at = heap + 0x100000, len;
    static const uint8_t end[16] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    memcpy(t_mem() + at + 128, end, sizeof end);
    char key[65];
    CHECK(nvn_shader_key(t_mem(), at, key, &len));
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    bool readable = nvn_shader_key(t_mem(), at, key, &len);
    nvn_vk_mark_write_range(at + 128, 4);
    bool keyed = nvn_shader_key(t_mem(), at, key, &len);
    nvn_vk_rctx_use(NULL);
    bool key_failed = !keyed && nvn_vk_rctx_failed(rc, NULL);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    nvn_vk_mark_write_range(at + 4, 4);
    st.consts[0].addr = at;
    st.consts[0].size = 16;
    nvn_draw_mesh_store_ranges_at(&r, &st, &m, 0);
    nvn_vk_rctx_use(NULL);
    t_note("key refused=%d mesh refused=%d\n", key_failed, nvn_vk_rctx_failed(rc, NULL));
    CHECK(readable && key_failed && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
}

TEST(nvn_worker_uniform_pending_is_published_only_at_join)
{
    RECORDING(c, heap, cb);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t at = heap + 0x100000, pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, 0x10000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at && !nvn_mirror_guest(at, 4));
    update_uniform_buffer(c, cb, gpu, 0, heap + 0x800, 4);
    FINISHED(s, c, cb);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st, .s = s };
    CHECK(nvn_vk_begin(&r));
    nvn_rctx *rc = nvn_vk_rctx_new();
    nvn_rec_seg *seg = nvn_rec_seg_new();
    CHECK(rc && seg && !g.uniform_pending);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_rec_seg_reset(seg, g.cb);
    nvn_vk_rctx_use(rc);
    nvn_rec_seg_begin(seg);
    int status = nvn_vk_cmd(&r, &s->cmds[0]);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(status, RL_OK);
    CHECK(!nvn_vk_rctx_failed(rc, NULL));
    CHECK(!g.uniform_pending);
    nvn_vk_rctx_join_marks(rc);
    CHECK(g.uniform_pending);
    nvn_rec_seg_free(seg);
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_worker_mirror_spans_are_owner_only)
{
    RECORDING(c, heap, cb);
    (void)cb;
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t at = heap + 0x100000, pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, 0x40000, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(nvn_mirror_guest(at, 4));
    replay r = { .c = c, .mem = t_mem() };
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_begin(&r));
    CHECK(!nvn_mirror_readback_pending());
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    nvn_mirror_binding_by(gpu, 16, NVN_MW_BASE, false);
    nvn_vk_rctx_use(NULL);
    bool clean = nvn_vk_rctx_failed(rc, NULL) && !nvn_mirror_readback_pending();
    nvn_mirror_written(gpu, 16);
    CHECK(nvn_mirror_readback_pending());
    nvn_vk_rctx_copy(rc, NULL);
    nvn_vk_rctx_use(rc);
    bool read = nvn_vk_reading_guest(at, 4);
    nvn_vk_rctx_use(NULL);
    t_note("mirror clean=%d read=%d\n", clean, read);
    CHECK(clean && !read && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

#include "nvn_random.inc"
