/**
 * @file test_nvn_qpass.c
 * @brief Counter resets and reports between draws into one target binding stay inside the
 * open render pass. Real draws of pixel-aligned rectangles on the host device, with the setting off and on: the
 * reports' values are the same both ways (and the exact sample counts where the device counts precisely), including
 * a report whose span crosses a forced pass break and a conditional render on a report, and the passes drop.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_rec.h"
#include "tc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

/*
 * rect_vert_spv: `glslc -O --target-env=vulkan1.3 -mfmt=num` of
 *     layout(push_constant) uniform P { vec4 rect; } p;
 *     void main() { uint i = uint(gl_VertexIndex); uint c = (0x34u >> i) & 1u, r = (0x26u >> i) & 1u;
 *                   gl_Position = vec4(c == 1u ? p.rect.z : p.rect.x, r == 1u ? p.rect.w : p.rect.y, 0, 1); }
 * (two triangles over the rectangle x0 y0 x1 y1 in clip space); white_frag_spv: `o = vec4(1)` to location 0.
 */
static const uint32_t rect_vert_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000046, 0x00000000, 0x00020011,
    0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x0000001e, 0x00000029,
    0x00040047, 0x0000000b, 0x0000000b, 0x0000002a, 0x00030047, 0x0000001c,
    0x00000002, 0x00050048, 0x0000001c, 0x00000000, 0x0000000b, 0x00000000,
    0x00050048, 0x0000001c, 0x00000001, 0x0000000b, 0x00000001, 0x00050048,
    0x0000001c, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000001c,
    0x00000003, 0x0000000b, 0x00000004, 0x00030047, 0x00000027, 0x00000002,
    0x00050048, 0x00000027, 0x00000000, 0x00000023, 0x00000000, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x00040015, 0x00000009, 0x00000020, 0x00000001,
    0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a,
    0x0000000b, 0x00000001, 0x0004002b, 0x00000006, 0x0000000f, 0x00000034,
    0x0004002b, 0x00000006, 0x00000012, 0x00000001, 0x0004002b, 0x00000006,
    0x00000015, 0x00000026, 0x00030016, 0x00000019, 0x00000020, 0x00040017,
    0x0000001a, 0x00000019, 0x00000004, 0x0004001c, 0x0000001b, 0x00000019,
    0x00000012, 0x0006001e, 0x0000001c, 0x0000001a, 0x00000019, 0x0000001b,
    0x0000001b, 0x00040020, 0x0000001d, 0x00000003, 0x0000001c, 0x0004003b,
    0x0000001d, 0x0000001e, 0x00000003, 0x0004002b, 0x00000009, 0x0000001f,
    0x00000000, 0x00020014, 0x00000021, 0x0003001e, 0x00000027, 0x0000001a,
    0x00040020, 0x00000028, 0x00000009, 0x00000027, 0x0004003b, 0x00000028,
    0x00000029, 0x00000009, 0x0004002b, 0x00000006, 0x0000002a, 0x00000002,
    0x00040020, 0x0000002b, 0x00000009, 0x00000019, 0x0004002b, 0x00000006,
    0x0000002f, 0x00000000, 0x0004002b, 0x00000006, 0x00000038, 0x00000003,
    0x0004002b, 0x00000019, 0x0000003f, 0x00000000, 0x0004002b, 0x00000019,
    0x00000040, 0x3f800000, 0x00040020, 0x00000042, 0x00000003, 0x0000001a,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x00000009, 0x0000000c, 0x0000000b, 0x0004007c,
    0x00000006, 0x0000000d, 0x0000000c, 0x000500c2, 0x00000006, 0x00000011,
    0x0000000f, 0x0000000d, 0x000500c7, 0x00000006, 0x00000013, 0x00000011,
    0x00000012, 0x000500c2, 0x00000006, 0x00000017, 0x00000015, 0x0000000d,
    0x000500c7, 0x00000006, 0x00000018, 0x00000017, 0x00000012, 0x000500aa,
    0x00000021, 0x00000022, 0x00000013, 0x00000012, 0x000300f7, 0x00000026,
    0x00000000, 0x000400fa, 0x00000022, 0x00000025, 0x0000002e, 0x000200f8,
    0x00000025, 0x00060041, 0x0000002b, 0x0000002c, 0x00000029, 0x0000001f,
    0x0000002a, 0x0004003d, 0x00000019, 0x0000002d, 0x0000002c, 0x000200f9,
    0x00000026, 0x000200f8, 0x0000002e, 0x00060041, 0x0000002b, 0x00000030,
    0x00000029, 0x0000001f, 0x0000002f, 0x0004003d, 0x00000019, 0x00000031,
    0x00000030, 0x000200f9, 0x00000026, 0x000200f8, 0x00000026, 0x000700f5,
    0x00000019, 0x00000044, 0x0000002d, 0x00000025, 0x00000031, 0x0000002e,
    0x000500aa, 0x00000021, 0x00000034, 0x00000018, 0x00000012, 0x000300f7,
    0x00000037, 0x00000000, 0x000400fa, 0x00000034, 0x00000036, 0x0000003b,
    0x000200f8, 0x00000036, 0x00060041, 0x0000002b, 0x00000039, 0x00000029,
    0x0000001f, 0x00000038, 0x0004003d, 0x00000019, 0x0000003a, 0x00000039,
    0x000200f9, 0x00000037, 0x000200f8, 0x0000003b, 0x00060041, 0x0000002b,
    0x0000003c, 0x00000029, 0x0000001f, 0x00000012, 0x0004003d, 0x00000019,
    0x0000003d, 0x0000003c, 0x000200f9, 0x00000037, 0x000200f8, 0x00000037,
    0x000700f5, 0x00000019, 0x00000045, 0x0000003a, 0x00000036, 0x0000003d,
    0x0000003b, 0x00070050, 0x0000001a, 0x00000041, 0x00000044, 0x00000045,
    0x0000003f, 0x00000040, 0x00050041, 0x00000042, 0x00000043, 0x0000001e,
    0x0000001f, 0x0003003e, 0x00000043, 0x00000041, 0x000100fd, 0x00010038,
};

static const uint32_t white_frag_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000000c, 0x00000000, 0x00020011,
    0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000004,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00030010, 0x00000004,
    0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020,
    0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009,
    0x00000003, 0x0004002b, 0x00000006, 0x0000000a, 0x3f800000, 0x0007002c,
    0x00000007, 0x0000000b, 0x0000000a, 0x0000000a, 0x0000000a, 0x0000000a,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0003003e, 0x00000009, 0x0000000b, 0x000100fd, 0x00010038,
};

/** @brief The rectangle pipeline into one color target of format f, made the first time. */
static VkPipeline rect_pipe(VkFormat f, VkPipelineLayout *layout)
{
    static VkPipeline p;
    static VkPipelineLayout pl;
    static VkFormat made;
    *layout = pl;
    if (p && made == f)
        return p;
    VkShaderModuleCreateInfo vi_ = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof rect_vert_spv, .pCode = rect_vert_spv };
    VkShaderModuleCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof white_frag_spv, .pCode = white_frag_spv };
    VkShaderModule vm = NULL, fm = NULL;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if ((!pl && VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &pl) != VK_SUCCESS) ||
        VK(vkCreateShaderModule)(g.dev, &vi_, NULL, &vm) != VK_SUCCESS ||
        VK(vkCreateShaderModule)(g.dev, &fi, NULL, &fm) != VK_SUCCESS)
        return NULL;
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fm, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &f };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                        .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds,
                                        .layout = pl };
    VkPipeline np = NULL;
    VkResult vr = VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &np);
    VK(vkDestroyShaderModule)(g.dev, vm, NULL);
    VK(vkDestroyShaderModule)(g.dev, fm, NULL);
    if (vr != VK_SUCCESS)
        return NULL;
    p = np;
    made = f;
    *layout = pl;
    return p;
}

/** @brief A counted draw of the w by h pixels at x, y of the 8 by 8 target, as a game's draw records it. */
static bool rect(replay *r, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    VkPipelineLayout pl;
    VkPipeline p = rect_pipe(r->st->color[0].format, &pl);
    VkRect2D area;
    if (!p || nvn_counters_prepare(r) != RL_OK || !nvn_vk_begin_rendering(r, &area))
        return false;
    if (nvn_counters_begin(r->st, false, false) == UINT32_MAX)
        return false;
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    nvn_dyn_reset();
    VkViewport vp = { 0, 0, 8, 8, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { 8, 8 } };
    VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &sc);
    float pc[4] = { x / 4.0f - 1, y / 4.0f - 1, (x + w) / 4.0f - 1, (y + h) / 4.0f - 1 };
    nvn_cmd_push(pl, VK_SHADER_STAGE_VERTEX_BIT, sizeof pc, pc);
    VK(vkCmdDraw)(g.cb, 6, 1, 0, 0);
    return true;
}

/** @brief The reports' values: the counts of the spans below, and the conditional render's decision. */
#define REPORTS 7u
static const uint64_t want[REPORTS] = { 16, 12, 8, 64, 65, 0, 5 };

typedef struct qrun {
    uint64_t value[REPORTS];
    uint64_t passes, breaks, kept;
    bool run, on_device;
    uint32_t pred;
} qrun;

/**
 * @brief Records into one target binding: reset, A, report; reset, B, C, report; reset, D, a forced pass break, E,
 * report (the span crosses the break); reset, F, report, a conditional render on that report; G, report (no reset:
 * F and G); reset, report (no draw); H, report. Then waits for the batch and reads the reports.
 */
static int qpass_run(replay *r, uint64_t at, qrun *q)
{
    nvn_gfx *st = r->st;
    uint8_t *mem = (uint8_t *)r->mem; /* Test fixture initializes guest memory as the CPU. */
    memset(mem + at, 0xaa, 32 * REPORTS);
    for (uint32_t i = 0; i < REPORTS; i++)
        rl_st64(mem, at + 32 * i + 16, 0);
    uint64_t p0 = nvn_vk_passes_begun(), b0, k0;
    nvn_counters_pass_counts(&b0, &k0);
    int rc = 0;
#define STEP(n, e)                                                                                                     \
    do {                                                                                                               \
        if (!rc && !(e))                                                                                               \
            rc = n;                                                                                                    \
    } while (0)
    STEP(1, nvn_vk_begin(r));
    STEP(2, nvn_counters_reset(r, 1) == RL_OK);
    STEP(3, rect(r, 0, 0, 4, 4));
    STEP(4, nvn_counters_report(r, 1, at) == RL_OK);
    STEP(5, nvn_counters_reset(r, 1) == RL_OK);
    STEP(6, rect(r, 4, 0, 4, 2));
    STEP(7, rect(r, 0, 4, 2, 2));
    STEP(8, nvn_counters_report(r, 1, at + 32) == RL_OK);
    STEP(9, nvn_counters_reset(r, 1) == RL_OK);
    STEP(10, rect(r, 6, 6, 2, 1));
    if (!rc)
        nvn_vk_end_rendering();
    STEP(11, rect(r, 2, 5, 3, 2));
    STEP(12, nvn_counters_report(r, 1, at + 64) == RL_OK);
    STEP(13, nvn_counters_reset(r, 1) == RL_OK);
    STEP(14, rect(r, 0, 0, 8, 8));
    STEP(15, nvn_counters_report(r, 1, at + 96) == RL_OK);
    st->render_mode = NVN_RENDER_IF_EQUAL;
    st->render_addr = at + 96;
    st->cond_buf = NULL;
    q->run = true;
    STEP(16, nvn_draw_render_enabled_gpu(r, &q->run) == RL_OK);
    q->on_device = st->cond_buf != NULL;
    uint64_t off = st->cond_off;
    st->cond_buf = NULL;
    st->render_mode = 0;
    STEP(17, rect(r, 7, 7, 1, 1));
    STEP(18, nvn_counters_report(r, 1, at + 128) == RL_OK);
    STEP(19, nvn_counters_reset(r, 1) == RL_OK);
    STEP(20, nvn_counters_report(r, 1, at + 160) == RL_OK);
    STEP(21, rect(r, 1, 3, 5, 1));
    STEP(22, nvn_counters_report(r, 1, at + 192) == RL_OK);
    q->passes = nvn_vk_passes_begun() - p0;
    nvn_counters_pass_counts(&q->breaks, &q->kept);
    q->breaks -= b0;
    q->kept -= k0;
    STEP(23, nvn_vk_flush(r));
    STEP(24, nvn_vk_settle());
#undef STEP
    for (uint32_t i = 0; i < REPORTS; i++)
        q->value[i] = rl_ld64(mem, at + 32 * i);
    q->pred = q->on_device ? nvn_counters_cond_word(off) : UINT32_MAX;
    return rc;
}

TEST(nvn_counter_events_stay_in_the_open_pass_and_report_what_they_did_outside_it)
{
    rl_ctx *c = t_boot(NULL);
    bool up = nvn_vk_ready();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up || !g.query_ok) {
        printf("  skipped: no host Vulkan device with counter queries\n");
        return;
    }
    setenv("RELIFT_NVN_COND_GPU", "1", 1);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t tat = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800, at = heap + 0x1000;
    CHECK(nvn_pool_make(pool, tat, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    qrun off, on;
    memset(&off, 0, sizeof off);
    memset(&on, 0, sizeof on);
    nvn_lock();
    nvn_counters_query_in_pass_force(0);
    int rc_off = qpass_run(&r, at, &off);
    nvn_counters_query_in_pass_force(1);
    int rc_on = qpass_run(&r, at + 0x400, &on);
    nvn_counters_query_in_pass_force(-1);
    nvn_unlock();
    CHECK_EQ(rc_off, 0);
    CHECK_EQ(rc_on, 0);
    printf("  passes off %llu (%llu ended by a counter event), on %llu (%llu events kept in a pass); precise %d, "
           "predicate on the device %d\n",
           (unsigned long long)off.passes, (unsigned long long)off.breaks, (unsigned long long)on.passes,
           (unsigned long long)on.kept, g.occlusion_precise, on.on_device);
    for (uint32_t i = 0; i < REPORTS; i++) {
        CHECK_EQ(on.value[i], off.value[i]);
        if (g.occlusion_precise)
            CHECK_EQ(on.value[i], want[i]);
    }
    /* The conditional render on F's report (64 samples) against 0: not equal, so not run, both ways. */
    CHECK_EQ(on.on_device, off.on_device);
    if (on.on_device) {
        CHECK_EQ(on.pred, off.pred);
        CHECK_EQ(on.pred, (uint32_t)(on.value[3] == 0));
    } else {
        CHECK_EQ(on.run, off.run);
        CHECK_EQ(on.run, on.value[3] == 0);
    }
    /* Off: each report ends the pass it follows. On: the passes break only where they must (the forced break and the
     * conditional render's copy), and no counter event ends one. */
    CHECK_EQ(off.breaks, 6u);
    CHECK_EQ(on.breaks, 0u);
    CHECK(on.passes < off.passes);
    CHECK_EQ(on.passes, 3u);
    CHECK_EQ(on.kept, 11u);
}

/* The device decides: on for an immediate-mode vendor, off for a tiler. */
TEST(nvn_counter_events_stay_in_the_pass_by_default_on_immediate_mode_devices)
{
    (void)t_boot(NULL);
    bool up = nvn_vk_ready();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    nvn_counters_query_in_pass_force(-1);
    CHECK_EQ(nvn_counters_query_in_pass_now(), g.immediate);
    nvn_counters_query_in_pass_force(0);
    CHECK(!nvn_counters_query_in_pass_now());
    nvn_counters_query_in_pass_force(-1);
}

/* ---- A counted range prepared on another thread: its queries and reports get the batch's next ones at the join. ---- */

/** @brief The range: reset, A, report; reset, B, C, report (the reports at at and at + 32). */
static int prange(replay *r, uint64_t at)
{
    int rc = 0;
    if (nvn_counters_reset(r, 1) != RL_OK)
        rc = 1;
    else if (!rect(r, 0, 0, 4, 4))
        rc = 2;
    else if (nvn_counters_report(r, 1, at) != RL_OK)
        rc = 3;
    else if (nvn_counters_reset(r, 1) != RL_OK)
        rc = 4;
    else if (!rect(r, 4, 0, 4, 2) || !rect(r, 0, 4, 2, 2))
        rc = 5;
    else if (nvn_counters_report(r, 1, at + 32) != RL_OK)
        rc = 6;
    return rc;
}

typedef struct {
    replay r;
    nvn_gfx st;
    nvn_rctx *rc;
    nvn_counters_ctx *cc;
    nvn_rec_seg *seg;
    uint64_t at;
    int rc_range;
} pjob;

static void *prange_worker(void *arg)
{
    pjob *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_counters_ctx_use(j->cc);
    nvn_rec_seg_begin(j->seg);
    j->rc_range = prange(&j->r, j->at);
    nvn_rec_seg_end();
    nvn_counters_ctx_use(NULL);
    nvn_vk_rctx_use(NULL);
    return NULL;
}

/**
 * @brief A prefix (reset, draw, report at at + 64) in place, then the range recorded into a segment, on this thread
 * with the batch's counters or on a worker with its own (par); the reports, and the hash of the range's calls as they
 * join the batch (the worker's after the join moved its query and timestamp indices to the batch's).
 */
static int prange_run(replay *r, uint64_t at, bool par, uint64_t value[3], uint64_t *hash, uint32_t *calls, uint32_t *slot)
{
    uint8_t *mem = t_mem();
    memset(mem + at, 0xaa, 96);
    nvn_rec_test_mode(1, true);
    int rc = 0;
    if (!nvn_vk_begin(r))
        return 9;
    *slot = g.slot;
    if (nvn_counters_reset(r, 1) != RL_OK || !rect(r, 2, 2, 2, 2) || nvn_counters_report(r, 1, at + 64) != RL_OK)
        rc = 10;
    /* a range starts with the query pair closed (nvn_vk.c's range start) */
    nvn_counters_close_query();
    static pjob j;
    memset(&j, 0, sizeof j);
    j.seg = nvn_rec_seg_new();
    if (!rc && (!j.seg || !nvn_rec_seg_ready()))
        rc = 11;
    if (!rc)
        nvn_rec_seg_reset(j.seg, g.cb);
    if (!rc && !par) {
        nvn_rec_seg_begin(j.seg);
        rc = prange(r, at);
        nvn_rec_seg_end();
    } else if (!rc) {
        if (!nvn_gfx_range_copy(&j.st, r->st))
            rc = 18;
        j.r = *r;
        j.r.st = &j.st;
        j.at = at;
        j.rc = nvn_vk_rctx_new();
        j.cc = nvn_counters_ctx_new();
        if (!j.rc || !j.cc || !nvn_counters_ctx_start(j.cc))
            rc = 12;
        if (!rc) {
            nvn_vk_rctx_copy(j.rc, NULL);
            pthread_t th;
            if (pthread_create(&th, NULL, prange_worker, &j) != 0)
                rc = 13;
            else
                pthread_join(th, NULL);
        }
        if (!rc && (j.rc_range || nvn_counters_ctx_failed(j.cc)))
            rc = 20 + j.rc_range;
        if (!rc && !nvn_counters_ctx_join(j.cc, j.seg, &j.st, r->st))
            rc = 14;
        if (!rc) {
            nvn_vk_rctx_adopt(j.rc);
            if (!nvn_gfx_range_adopt(r->st, &j.st))
                rc = 19;
        }
    }
    if (!rc && !nvn_rec_seg_ok(j.seg))
        rc = 15;
    *hash = rc ? 0 : nvn_rec_seg_hash(j.seg);
    *calls = rc ? 0 : nvn_rec_seg_calls(j.seg);
    if (!rc && !nvn_rec_seg_join(j.seg))
        rc = 16;
    if (!rc && (!nvn_vk_flush(r) || !nvn_vk_settle()))
        rc = 17;
    nvn_rec_drain();
    nvn_rec_seg_free(j.seg);
    nvn_counters_ctx_free(j.cc);
    nvn_vk_rctx_free(j.rc);
    for (uint32_t i = 0; i < 3; i++)
        value[i] = rl_ld64(mem, at + 32 * i);
    nvn_rec_test_mode(-1, true);
    return rc;
}

TEST(nvn_counters_of_a_range_prepared_on_another_thread_report_what_in_place_reports)
{
    rl_ctx *c = t_boot(NULL);
    bool up = nvn_vk_ready();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up || !g.query_ok) {
        printf("  skipped: no host Vulkan device with counter queries\n");
        return;
    }
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t tat = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800, at = heap + 0x1000;
    CHECK(nvn_pool_make(pool, tat, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    /* each way once per batch slot: a range's calls name its slot's command buffer and pools, so a worker's range is
     * compared with the in-place range of the same slot */
    uint64_t ser[NVN_SLOTS][3], par[NVN_SLOTS][3], h_ser[NVN_SLOTS], h_par[NVN_SLOTS];
    uint32_t n_ser[NVN_SLOTS], n_par[NVN_SLOTS], s_ser[NVN_SLOTS], s_par[NVN_SLOTS];
    int rc_ser = 0, rc_par = 0;
    nvn_lock();
    nvn_counters_query_in_pass_force(1);
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        rc_ser |= prange_run(&r, at, false, ser[i], &h_ser[i], &n_ser[i], &s_ser[i]);
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        rc_par |= prange_run(&r, at + 0x100, true, par[i], &h_par[i], &n_par[i], &s_par[i]);
    /* many more ranges on a worker: each gives the in-place calls of its slot (a race would show as a different hash) */
    for (uint32_t it = 0; it < 200 && !rc_par; it++) {
        uint64_t vv[3], hh;
        uint32_t nn, ss;
        rc_par |= prange_run(&r, at + 0x100, true, vv, &hh, &nn, &ss);
        for (uint32_t k = 0; k < NVN_SLOTS; k++)
            if (s_ser[k] == ss && (hh != h_ser[k] || vv[0] != ser[k][0] || vv[1] != ser[k][1] || vv[2] != ser[k][2]))
                rc_par |= 1 << 8;
    }
    nvn_counters_query_in_pass_force(-1);
    nvn_unlock();
    CHECK_EQ(rc_ser, 0);
    CHECK_EQ(rc_par, 0);
    /* every worker range is compared with the in-place ranges of its slot, and has at least one */
    for (uint32_t i = 0; i < NVN_SLOTS; i++) {
        bool found = false;
        for (uint32_t k = 0; k < NVN_SLOTS; k++) {
            if (s_par[i] != s_ser[k])
                continue;
            found = true;
            for (int q = 0; q < 3; q++)
                CHECK_EQ(par[i][q], ser[k][q]);
            /* the range's calls as they join: the worker's query and timestamp indices became the batch's */
            CHECK(n_ser[k] > 10u);
            CHECK_EQ(n_par[i], n_ser[k]);
            CHECK_EQ(h_par[i], h_ser[k]);
        }
        CHECK(found);
    }
    printf("  reports %llu %llu %llu each way, %u calls in the range\n", (unsigned long long)ser[0][0],
           (unsigned long long)ser[0][1], (unsigned long long)ser[0][2], n_ser[0]);
    if (g.occlusion_precise) {
        CHECK_EQ(ser[0][0], 16u);
        CHECK_EQ(ser[0][1], 12u);
        CHECK_EQ(ser[0][2], 4u);
    }
}

/* ---- A range's uploads prepared on another thread: joined where a serial replay puts them, bytes and calls alike. ---- */

/** @brief The range: uploads of several sizes, alignments and pads (one bank twice: a memo hit), binds of them, a copy. */
static int arange(replay *r)
{
    static uint8_t a[700], b[64], c[300];
    for (unsigned i = 0; i < sizeof a; i++)
        a[i] = (uint8_t)(i * 7 + 1);
    for (unsigned i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)(i ^ 0x5a);
    for (unsigned i = 0; i < sizeof c; i++)
        c[i] = (uint8_t)(i * 3);
    uint64_t o1, o2, o3, o4, o5;
    if (!nvn_vk_upload_bytes(r, a, sizeof a, 0, 4, &o1) || !nvn_vk_upload_bank(r, b, sizeof b, 256, 256, &o2) ||
        !nvn_vk_upload_bytes(r, c, sizeof c, 512, 16, &o3) || !nvn_vk_upload_bank(r, b, sizeof b, 256, 256, &o4) ||
        !nvn_vk_upload_bytes(r, a, 33, 0, 64, &o5))
        return 1;
    if (o4 != o2)
        return 2;
    nvn_cmd_bind_vertex(0, nvn_vk_arena_buf(), o1);
    nvn_cmd_bind_vertex(1, nvn_vk_arena_buf(), o3);
    nvn_cmd_bind_index(nvn_vk_arena_buf(), o5, VK_INDEX_TYPE_UINT16);
    VkBufferCopy cp = { o3, o3 + 400, 64 };
    VK(vkCmdCopyBuffer)(g.cb, nvn_vk_arena_buf(), nvn_vk_arena_buf(), 1, &cp);
    return 0;
}

typedef struct {
    replay r;
    nvn_rctx *rc;
    nvn_rec_seg *seg;
    int rc_range;
} ajob;

static void *arange_worker(void *arg)
{
    ajob *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_rec_seg_begin(j->seg);
    j->rc_range = arange(&j->r);
    nvn_rec_seg_end();
    nvn_vk_rctx_use(NULL);
    return NULL;
}

/** @brief A prefix upload, then the range in place or on a worker; the range's calls' hash, arena bytes and end. */
static int arange_run(replay *r, bool par, uint64_t *hash, uint8_t *bytes, uint64_t *lo, uint64_t *hi)
{
    nvn_rec_test_mode(1, true);
    int rc = 0;
    uint64_t pre;
    static const uint8_t prefix[100] = { 9 };
    if (!nvn_vk_begin(r))
        rc = 9;
    /* the arena holds nothing an earlier run left: the bytes compared are the ones this run put there */
    if (!rc)
        memset(g.arena.map + g.arena_used, 0xcd, g.arena.size - g.arena_used);
    if (!rc && !nvn_vk_upload_bytes(r, prefix, sizeof prefix, 0, 4, &pre))
        rc = 10;
    static ajob j;
    memset(&j, 0, sizeof j);
    j.seg = nvn_rec_seg_new();
    if (!rc && (!j.seg || !nvn_rec_seg_ready()))
        rc = 11;
    if (!rc)
        nvn_rec_seg_reset(j.seg, g.cb);
    uint64_t start = (g.arena_used + 255) / 256 * 256;
    if (!rc && !par) {
        /* in place: the range starts at the next 256-byte boundary, as range_start puts it */
        g.arena_used = start;
        nvn_rec_seg_begin(j.seg);
        rc = arange(r);
        nvn_rec_seg_end();
    } else if (!rc) {
        j.r = *r;
        j.rc = nvn_vk_rctx_new();
        if (!j.rc)
            rc = 12;
        nvn_vk_rctx_copy(j.rc, NULL);
        pthread_t th;
        if (!rc && pthread_create(&th, NULL, arange_worker, &j) == 0)
            pthread_join(th, NULL);
        else if (!rc)
            rc = 13;
        if (!rc && (j.rc_range || nvn_vk_rctx_failed(j.rc, NULL)))
            rc = 20 + j.rc_range;
        if (!rc && !nvn_vk_rctx_join_arena(j.rc, j.seg))
            rc = 14;
        if (!rc)
            nvn_vk_rctx_adopt(j.rc);
    }
    if (!rc && !nvn_rec_seg_ok(j.seg))
        rc = 15;
    *hash = rc ? 0 : nvn_rec_seg_hash(j.seg);
    *lo = start;
    *hi = g.arena_used;
    if (!rc && *hi > *lo && *hi - *lo <= 4096)
        memcpy(bytes, g.arena.map + *lo, *hi - *lo);
    if (!rc && !nvn_rec_seg_join(j.seg))
        rc = 16;
    if (!rc && (!nvn_vk_flush(r) || !nvn_vk_settle()))
        rc = 17;
    nvn_rec_drain();
    nvn_rec_seg_free(j.seg);
    nvn_vk_rctx_free(j.rc);
    nvn_rec_test_mode(-1, true);
    return rc;
}

TEST(nvn_a_ranges_uploads_prepared_on_another_thread_join_where_in_place_puts_them)
{
    rl_ctx *c = t_boot(NULL);
    bool up = nvn_vk_ready();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up) {
        printf("  skipped: no host Vulkan device\n");
        return;
    }
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    static uint8_t b_ser[NVN_SLOTS][4096], b_par[NVN_SLOTS][4096];
    uint64_t h_ser[NVN_SLOTS], h_par[NVN_SLOTS], lo_s[NVN_SLOTS], hi_s[NVN_SLOTS], lo_p[NVN_SLOTS], hi_p[NVN_SLOTS];
    uint32_t sl_s[NVN_SLOTS], sl_p[NVN_SLOTS];
    int rc = 0;
    nvn_lock();
    for (uint32_t i = 0; i < NVN_SLOTS; i++) {
        rc |= arange_run(&r, false, &h_ser[i], b_ser[i], &lo_s[i], &hi_s[i]);
        sl_s[i] = g.slot;
    }
    for (uint32_t i = 0; i < NVN_SLOTS; i++) {
        rc |= arange_run(&r, true, &h_par[i], b_par[i], &lo_p[i], &hi_p[i]);
        sl_p[i] = g.slot;
    }
    nvn_unlock();
    CHECK_EQ(rc, 0);
    for (uint32_t i = 0; i < NVN_SLOTS; i++) {
        bool found = false;
        for (uint32_t k = 0; k < NVN_SLOTS; k++) {
            if (sl_p[i] != sl_s[k])
                continue;
            found = true;
            /* the same calls with the same arena offsets, the same arena bytes, the same end */
            CHECK(h_ser[k] != 0);
            CHECK_EQ(h_par[i], h_ser[k]);
            CHECK_EQ(lo_p[i], lo_s[k]);
            CHECK_EQ(hi_p[i], hi_s[k]);
            CHECK(hi_s[k] - lo_s[k] > 1000);
            CHECK(memcmp(b_par[i], b_ser[k], hi_s[k] - lo_s[k]) == 0);
        }
        CHECK(found);
    }
}
