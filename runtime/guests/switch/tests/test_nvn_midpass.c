/**
 * @file test_nvn_midpass.c
 * @brief A chunk handed to the device inside an open render pass (nvn_vk_chunk_split, RELIFT_NVN_MIDPASS): the pass
 * ends, the batch is submitted, and the next draw begins the pass again in the next batch. Real draws on the host
 * device into a color and a depth target, with clears before, depth testing, order-dependent blending and a sample
 * count around the split: the pixels and the count are the same as the unsplit pass's.
 */
#include "nvn/nvn.h"
#include "nvn/nvn_attr.h"
#include "nvn/nvn_module.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_pipe.h"
#include "tc.h"
#include "ubo_remap_shaders.h"

#include <relift/settings.h>

/** @brief Observes the actual descriptor write and the destruction of the old backing, not the guest bind call. */
static struct {
    PFN_vkUpdateDescriptorSets update;
    PFN_vkDestroyBuffer destroy;
    VkBuffer old;
    VkFence fence;
    VkBuffer bound[2];
    uint64_t generation[2];
    unsigned frame, binds[2], destroys;
    VkResult fence_at_destroy;
    uint64_t retired;
} remap_probe;

static void VKAPI_PTR remap_update(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *writes,
                                    uint32_t copies, const VkCopyDescriptorSet *copy)
{
    unsigned f = remap_probe.frame;
    for (uint32_t i = 0; i < n; i++)
        if (f < 2 && writes[i].dstBinding == USER_BINDINGS &&
            writes[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && writes[i].pBufferInfo) {
            remap_probe.bound[f] = writes[i].pBufferInfo->buffer;
            remap_probe.generation[f] = nvn_pool_generation();
            remap_probe.binds[f]++;
        }
    remap_probe.update(dev, n, writes, copies, copy);
}

static void VKAPI_PTR remap_destroy(VkDevice dev, VkBuffer buf, const VkAllocationCallbacks *alloc)
{
    if (buf == remap_probe.old) {
        remap_probe.destroys++;
        remap_probe.fence_at_destroy = remap_probe.fence ? VK(vkGetFenceStatus)(dev, remap_probe.fence) : VK_NOT_READY;
        remap_probe.retired = nvn_vk_finished();
    }
    remap_probe.destroy(dev, buf, alloc);
}

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * rectz_vert_spv: `glslc -O --target-env=vulkan1.3 -mfmt=num` of
 *     layout(push_constant) uniform P { vec4 rect; float z; } p;
 *     void main() { uint i = uint(gl_VertexIndex); uint c = (0x34u >> i) & 1u, r = (0x26u >> i) & 1u;
 *                   gl_Position = vec4(c == 1u ? p.rect.z : p.rect.x, r == 1u ? p.rect.w : p.rect.y, p.z, 1); }
 * (two triangles over the rectangle x0 y0 x1 y1 in clip space at depth z); white_frag_spv: `o = vec4(1)`.
 */
static const uint32_t rectz_vert_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000048, 0x00000000, 0x00020011,
    0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x0000001e, 0x00000029,
    0x00040047, 0x0000000b, 0x0000000b, 0x0000002a, 0x00030047, 0x0000001c,
    0x00000002, 0x00050048, 0x0000001c, 0x00000000, 0x0000000b, 0x00000000,
    0x00050048, 0x0000001c, 0x00000001, 0x0000000b, 0x00000001, 0x00050048,
    0x0000001c, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000001c,
    0x00000003, 0x0000000b, 0x00000004, 0x00030047, 0x00000027, 0x00000002,
    0x00050048, 0x00000027, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
    0x00000027, 0x00000001, 0x00000023, 0x00000010, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000000, 0x00040015, 0x00000009, 0x00000020, 0x00000001, 0x00040020,
    0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b,
    0x00000001, 0x0004002b, 0x00000006, 0x0000000f, 0x00000034, 0x0004002b,
    0x00000006, 0x00000012, 0x00000001, 0x0004002b, 0x00000006, 0x00000015,
    0x00000026, 0x00030016, 0x00000019, 0x00000020, 0x00040017, 0x0000001a,
    0x00000019, 0x00000004, 0x0004001c, 0x0000001b, 0x00000019, 0x00000012,
    0x0006001e, 0x0000001c, 0x0000001a, 0x00000019, 0x0000001b, 0x0000001b,
    0x00040020, 0x0000001d, 0x00000003, 0x0000001c, 0x0004003b, 0x0000001d,
    0x0000001e, 0x00000003, 0x0004002b, 0x00000009, 0x0000001f, 0x00000000,
    0x00020014, 0x00000021, 0x0004001e, 0x00000027, 0x0000001a, 0x00000019,
    0x00040020, 0x00000028, 0x00000009, 0x00000027, 0x0004003b, 0x00000028,
    0x00000029, 0x00000009, 0x0004002b, 0x00000006, 0x0000002a, 0x00000002,
    0x00040020, 0x0000002b, 0x00000009, 0x00000019, 0x0004002b, 0x00000006,
    0x0000002f, 0x00000000, 0x0004002b, 0x00000006, 0x00000038, 0x00000003,
    0x0004002b, 0x00000009, 0x0000003f, 0x00000001, 0x0004002b, 0x00000019,
    0x00000042, 0x3f800000, 0x00040020, 0x00000044, 0x00000003, 0x0000001a,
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
    0x00000019, 0x00000046, 0x0000002d, 0x00000025, 0x00000031, 0x0000002e,
    0x000500aa, 0x00000021, 0x00000034, 0x00000018, 0x00000012, 0x000300f7,
    0x00000037, 0x00000000, 0x000400fa, 0x00000034, 0x00000036, 0x0000003b,
    0x000200f8, 0x00000036, 0x00060041, 0x0000002b, 0x00000039, 0x00000029,
    0x0000001f, 0x00000038, 0x0004003d, 0x00000019, 0x0000003a, 0x00000039,
    0x000200f9, 0x00000037, 0x000200f8, 0x0000003b, 0x00060041, 0x0000002b,
    0x0000003c, 0x00000029, 0x0000001f, 0x00000012, 0x0004003d, 0x00000019,
    0x0000003d, 0x0000003c, 0x000200f9, 0x00000037, 0x000200f8, 0x00000037,
    0x000700f5, 0x00000019, 0x00000047, 0x0000003a, 0x00000036, 0x0000003d,
    0x0000003b, 0x00050041, 0x0000002b, 0x00000040, 0x00000029, 0x0000003f,
    0x0004003d, 0x00000019, 0x00000041, 0x00000040, 0x00070050, 0x0000001a,
    0x00000043, 0x00000046, 0x00000047, 0x00000041, 0x00000042, 0x00050041,
    0x00000044, 0x00000045, 0x0000001e, 0x0000001f, 0x0003003e, 0x00000045,
    0x00000043, 0x000100fd, 0x00010038,};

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

/**
 * @brief The rectangle pipeline into an RGBA8 color and a D32F depth target, made once: depth test less with writes,
 * and color = k * 1 + (1 - k) * color with k the blend constant, so the result depends on the draws' order.
 */
static VkPipeline rect_pipe(VkPipelineLayout *layout, bool lines, int quarters, const nvn_pipe_key *sample_key)
{
    static VkPipeline pipes[6];
    int slot = quarters < 0 ? (int)lines : 2 + quarters;
    VkPipeline p = sample_key ? NULL : pipes[slot];
    static VkPipelineLayout pl;
    *layout = pl;
    if (p)
        return p;
    VkShaderModuleCreateInfo vi_ = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof rectz_vert_spv, .pCode = rectz_vert_spv };
    VkShaderModuleCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof white_frag_spv, .pCode = white_frag_spv };
    VkShaderModule vm = NULL, fm = NULL;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 20 };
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
                                                  .topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f };
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        int mode;
        float extra;
    } conservative = { (VkStructureType)1000101001, NULL, 0, 1, 0.25f * quarters };
    if (quarters >= 0)
        rs.pNext = &conservative;
    VkSampleLocationEXT loc[16];
    VkPipelineSampleLocationsStateCreateInfoEXT sl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT };
    if (sample_key && sample_key->has_locations) {
        sl.sampleLocationsEnable = VK_TRUE;
        sl.sampleLocationsInfo = nvn_pipe_locations(sample_key, loc);
    }
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .pNext = sl.sampleLocationsEnable ? &sl : NULL,
                                                .rasterizationSamples = sample_key ? sample_key->samples : VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo dss = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                  .depthTestEnable = !sample_key, .depthWriteEnable = !sample_key,
                                                  .depthCompareOp = VK_COMPARE_OP_LESS };
    VkPipelineColorBlendAttachmentState ba = { .blendEnable = VK_TRUE,
                                               .srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
                                               .colorBlendOp = VK_BLEND_OP_ADD,
                                               .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
                                               .alphaBlendOp = VK_BLEND_OP_ADD,
                                               .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                             VK_DYNAMIC_STATE_LINE_WIDTH };
    VkPipelineDynamicStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = lines ? 4 : 3, .pDynamicStates = dyn };
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf,
                                         .depthAttachmentFormat = sample_key ? VK_FORMAT_UNDEFINED : VK_FORMAT_D32_SFLOAT };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                        .pMultisampleState = &ms, .pDepthStencilState = &dss,
                                        .pColorBlendState = &cb, .pDynamicState = &ds, .layout = pl };
    VkPipeline np = NULL;
    VkResult vr = VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &np);
    VK(vkDestroyShaderModule)(g.dev, vm, NULL);
    VK(vkDestroyShaderModule)(g.dev, fm, NULL);
    if (vr != VK_SUCCESS)
        return NULL;
    if (!sample_key)
        pipes[slot] = np;
    *layout = pl;
    return np;
}

static VkPipeline rectz_pipe(VkPipelineLayout *layout, bool lines, int quarters)
{
    return rect_pipe(layout, lines, quarters, NULL);
}

/** @brief A counted draw of the w by h pixels at x, y of the 8 by 8 targets at depth z with blend constant k. */
static bool rectz(replay *r, uint32_t x, uint32_t y, uint32_t w, uint32_t h, float z, float k)
{
    VkPipelineLayout pl;
    VkPipeline p = rectz_pipe(&pl, false, -1);
    VkRect2D area;
    if (!p || nvn_counters_prepare(r) != RL_OK || !nvn_vk_begin_rendering(r, &area))
        return false;
    if (nvn_counters_begin(r->st, false, false) == UINT32_MAX)
        return false;
    /* bound state does not carry into the next batch's command buffer: set it at each draw, as the replay does */
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VkViewport vp = { 0, 0, 8, 8, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { 8, 8 } };
    VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &sc);
    float bc[4] = { k, k, k, k };
    VK(vkCmdSetBlendConstants)(g.cb, bc);
    float pc[5] = { x / 4.0f - 1, y / 4.0f - 1, (x + w) / 4.0f - 1, (y + h) / 4.0f - 1, z };
    nvn_cmd_push(pl, VK_SHADER_STAGE_VERTEX_BIT, sizeof pc, pc);
    VK(vkCmdDraw)(g.cb, 6, 1, 0, 0);
    return true;
}

typedef struct mrun {
    uint8_t px[8 * 8 * 4];
    uint64_t samples, submits, passes;
} mrun;

/**
 * @brief Clears color to black and depth to 1 inside the pass, resets the sample count, draws A (top half, z 0.2),
 * B (left half, z 0.1), [the hand-off when split], C (all, z 0.3: only where nothing was drawn), D (the middle 4 by
 * 4, z 0.15), reports the count, waits and reads the color target back.
 */
static int midpass_run(replay *r, uint64_t at, bool split, vimg *cv, mrun *m)
{
    uint8_t *mem = (uint8_t *)r->mem; /* Test fixture initializes guest memory as the CPU. */
    memset(mem + at, 0xaa, 32);
    rl_st64(mem, at + 16, 0);
    uint64_t s0 = nvn_vk_submitted(), p0 = nvn_vk_passes_begun();
    int rc = 0;
#define STEP(n, e)                                                                                                     \
    do {                                                                                                               \
        if (!rc && !(e))                                                                                               \
            rc = n;                                                                                                    \
    } while (0)
    VkRect2D area;
    STEP(1, nvn_vk_begin(r));
    STEP(2, nvn_vk_begin_rendering(r, &area));
    if (!rc) {
        VkClearAttachment ca[2] = { { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color = { { 0, 0, 0, 1 } } },
                                    { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil = { 1, 0 } } };
        VkClearRect cr = { .rect = { { 0, 0 }, { 8, 8 } }, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 2, ca, 1, &cr);
    }
    STEP(3, nvn_counters_reset(r, 1) == RL_OK);
    STEP(4, rectz(r, 0, 0, 8, 4, 0.2f, 0.5f));
    STEP(5, rectz(r, 0, 0, 4, 8, 0.1f, 0.25f));
    STEP(6, nvn_vk_pass_open());
    if (split)
        STEP(7, nvn_vk_chunk_split(r) && !nvn_vk_pass_open());
    STEP(8, rectz(r, 0, 0, 8, 8, 0.3f, 0.5f));
    STEP(9, rectz(r, 2, 2, 4, 4, 0.15f, 0.75f));
    STEP(10, nvn_counters_report(r, 1, at) == RL_OK);
    m->passes = nvn_vk_passes_begun() - p0;
    STEP(11, nvn_vk_flush(r));
    STEP(12, nvn_vk_settle());
    m->submits = nvn_vk_submitted() - s0;
    m->samples = rl_ld64(mem, at);
    uint8_t *px = rc ? NULL : nvn_vk_read_rgba8(r, cv);
    STEP(13, px != NULL);
    if (px)
        memcpy(m->px, px, sizeof m->px);
    free(px);
#undef STEP
    return rc;
}

/** @brief Shared 8x8 color and D32F targets. Leave out->st null if unavailable. */
static void rectz_setup(rl_ctx *c, replay *out, uint64_t *counter)
{
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t tat = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800, dtex = heap + 0x900,
             at = heap + 0x1000;
    CHECK(nvn_pool_make(pool, tat, 0x20000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_tex_desc dd = { .target = 1, .format = 52, .width = 8, .height = 8, .depth = 1, .levels = 1,
                        .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x10000 };
    CHECK(nvn_tex_layout(&dd));
    CHECK(nvn_texture_record(dtex, &dd, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex), *dv = nvn_vk_image(&r, dtex);
    CHECK(v != NULL && dv != NULL);
    if (!v || !dv)
        return;
    CHECK_EQ((int)dv->format, (int)VK_FORMAT_D32_SFLOAT);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.depth = (rt){ .v = dv, .layers = 1, .view = dv->view, .format = dv->format };
    *out = r;
    *counter = at;
}

static bool remap_spv(replay *r, const char *dir, uint64_t code, unsigned stage, char path[640])
{
    static const uint8_t bra[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    char key[65];
    uint64_t length;
    rl_st32(t_mem(), code, 1u | 4u << 5 | (stage ? 5u : 1u) << 10);
    memcpy(t_mem() + code + 0x80, bra, sizeof bra);
    if (!nvn_shader_key(r->mem, code, key, &length) || snprintf(path, 640, "%s/%s.spv", dir, key) >= 640)
        return false;
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    size_t n = stage ? sizeof remap_frag : sizeof remap_vert;
    bool ok = fwrite(stage ? remap_frag : remap_vert, 1, n, f) == n;
    r->st->code[stage] = code;
    return fclose(f) == 0 && ok;
}

static bool remap_page(rl_ctx *c, uint64_t req, uint64_t virt, uint64_t phys)
{
    const uint64_t request[5] = { phys, 0, 0, 0x10000, 0x100 };
    memcpy(t_mem() + req, request, sizeof request);
    c->x[0] = virt;
    c->x[1] = 1;
    c->x[2] = req;
    c->x[30] = 0x7000000;
    return nvnh_nvnMemoryPoolMapVirtual(c, t_mem()) == c->x[30] && c->x[0] == 1;
}

typedef struct finalize_gate {
    VkEvent event;
    atomic_bool finalized;
    bool returned_before_signal;
    VkResult held, release;
} finalize_gate;

/** @brief Releases the Vulkan event even if pool finalization is blocked inside the driver. */
static void *release_for_finalize(void *arg)
{
    finalize_gate *gate = arg;
    struct timespec remaining = { 0, 250000000 };
    while (nanosleep(&remaining, &remaining) != 0 && errno == EINTR)
        ;
    gate->returned_before_signal = atomic_load(&gate->finalized);
    gate->held = VK(vkGetFenceStatus)(g.dev, remap_probe.fence);
    gate->release = VK(vkSetEvent)(g.dev, gate->event);
    return NULL;
}

static void uniform_backing_lifetime(bool virtual)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    CHECK_EQ(setenv("RELIFT_NVN_SUBMIT_THREAD", "0", 1), 0);
    if (!T_NEED_NVN_READY())
        return;
    replay r = { 0 };
    uint64_t at;
    rectz_setup(c, &r, &at);
    CHECK(r.st);
    r.st->depth = (rt){ 0 };
    const rt first = r.st->color[0];
    nvn_tex_desc second = first.v->d;
    second.offset = 0x18000;
    CHECK(nvn_texture_record(at + 0x400, &second, NULL));
    vimg *next = nvn_vk_image(&r, at + 0x400);
    CHECK(next && next != first.v);
    char dir[PATH_MAX], path[2][640];
    CHECK(t_mkdtemp(dir, sizeof dir, "ubo-remap-XXXXXX"));
    CHECK(remap_spv(&r, dir, at + 0x100, 0, path[0]));
    CHECK(remap_spv(&r, dir, at + 0x200, 1, path[1]));
    CHECK_EQ(setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1), 0);

    static const int32_t ints[] = { 7, 0x10000 };
    static const uint8_t device[] = { 0, 0 };
    static const struct rl_nvn_layout layout = { .nints = 2, .ints = ints, .int_device = device, .pool_page_info = 1 };
    rl_nvn_set_layout(&layout);
    nvn_mirror_keep_force(0);
    uint64_t heap = at + 0x80000, pa = heap, pb = heap + 0x100, virt = heap + 0x200, req = heap + 0x300;
    uint64_t sa = (heap + 0x1ffff) & ~0xffffull, sb = sa + 0x10000;
    memcpy(t_mem() + sa, (float[]){ 1, 0, 0, 1 }, 16);
    memcpy(t_mem() + sb, (float[]){ 0, 1, 0, 1 }, 16);
    CHECK(nvn_pool_make(pa, sa, 0x10000, 0x18c));
    if (virtual) {
        CHECK(nvn_pool_make(pb, sb, 0x10000, 0x18c));
        CHECK(nvn_pool_make(virt, 0, 0x10000, 0x2a1));
        CHECK(remap_page(c, req, virt, pa));
    }
    uint64_t gpu = nvn_pool_gpu(virtual ? virt : pa);
    CHECK(gpu && nvn_gpu_guest(gpu) == sa);
    nvn_lock();
    bool staged = nvn_mirror_sync(&r, false) && nvn_vk_flush(&r);
    nvn_unlock();
    CHECK(staged);
    void *buf[2] = { 0 };
    uint64_t off;
    CHECK(nvn_guest_buffer(sa, 0x10000, &buf[0], &off));
    if (virtual) {
        CHECK(nvn_guest_buffer(sb, 0x10000, &buf[1], &off));
        CHECK(buf[0] != buf[1]);
    }
    nvn_cmd bind = { .op = NVN_CMD_BIND_UNIFORM_BUFFER, .x = { 0, 1, 0, gpu, 0x10000 } };
    const nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, NVN_DRAW_TRIANGLES, 0, 3 } };
    VkEvent event;
    const VkEventCreateInfo ei = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
    CHECK_EQ(VK(vkCreateEvent)(g.dev, &ei, NULL, &event), VK_SUCCESS);
    memset(&remap_probe, 0, sizeof remap_probe);
    remap_probe.old = buf[0];
    remap_probe.update = (PFN_vkUpdateDescriptorSets)g.fns.f[VKG_vkUpdateDescriptorSets];
    remap_probe.destroy = (PFN_vkDestroyBuffer)g.fns.f[VKG_vkDestroyBuffer];
    g.fns.f[VKG_vkUpdateDescriptorSets] = (PFN_vkVoidFunction)remap_update;
    g.fns.f[VKG_vkDestroyBuffer] = (PFN_vkVoidFunction)remap_destroy;

    uint64_t base = nvn_vk_submitted(), submit[2] = { 0 }, generation[2] = { 0 };
    VkResult held[2] = { VK_ERROR_UNKNOWN, VK_ERROR_UNKNOWN };
    nvn_lock();
    bool ok = nvn_vk_begin(&r);
    if (ok) {
        nvn_vk_command_note();
        VK(vkCmdWaitEvents)(g.cb, 1, &event, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            0, NULL, 0, NULL, 0, NULL);
        ok = nvn_draw_cmd(&r, &bind) == RL_OK && nvn_draw_cmd(&r, &draw) == RL_OK;
    }
    if (ok) {
        remap_probe.fence = g.fence;
        generation[0] = nvn_pool_generation();
        ok = nvn_vk_submit(&r);
        submit[0] = nvn_vk_submitted();
        held[0] = VK(vkGetFenceStatus)(g.dev, remap_probe.fence);
    }
    nvn_unlock();
    uint64_t finalized = 0;
    unsigned early = remap_probe.destroys;
    finalize_gate gate = { .event = event, .held = VK_ERROR_UNKNOWN, .release = VK_ERROR_UNKNOWN };
    if (virtual) {
        ok = ok && remap_page(c, req, virt, pb) && nvn_pool_gpu(virt) == gpu && nvn_gpu_guest(gpu) == sb;
    } else if (ok) {
        pthread_t release_thread;
        bool started = pthread_create(&release_thread, NULL, release_for_finalize, &gate) == 0;
        if (started) {
            c->x[0] = pa;
            c->x[30] = 0x7000000;
            finalized = nvnh_nvnMemoryPoolFinalize(c, r.mem);
            atomic_store(&gate.finalized, true);
            pthread_join(release_thread, NULL);
            held[1] = gate.held;
            nvn_lock();
            ok = nvn_vk_settle();
            nvn_unlock();
        }
        ok = started && ok;
        if (ok) {
            memcpy(t_mem() + sa, (float[]){ 0, 1, 0, 1 }, 16);
            ok = nvn_pool_make(pa, sa, 0x10000, 0x18c);
            bind.x[3] = nvn_pool_gpu(pa);
            ok = ok && bind.x[3] && nvn_gpu_guest(bind.x[3]) == sa;
            nvn_lock();
            ok = ok && nvn_mirror_sync(&r, false) && nvn_vk_flush(&r);
            nvn_unlock();
            ok = ok && nvn_guest_buffer(sa, 0x10000, &buf[1], &off);
        }
    }
    uint64_t second_base = nvn_vk_submitted();
    nvn_lock();
    if (ok) {
        remap_probe.frame = 1;
        r.st->color[0] = (rt){ .v = next, .layers = 1, .view = next->view, .format = next->format };
        ok = nvn_draw_cmd(&r, &bind) == RL_OK && nvn_draw_cmd(&r, &draw) == RL_OK;
        generation[1] = nvn_pool_generation();
        ok = ok && nvn_vk_submit(&r);
        submit[1] = nvn_vk_submitted();
        if (virtual)
            held[1] = VK(vkGetFenceStatus)(g.dev, remap_probe.fence);
    }
    if (virtual)
        early = remap_probe.destroys;
    VkResult release = gate.release == VK_SUCCESS ? gate.release : VK(vkSetEvent)(g.dev, event);
    bool settled = nvn_vk_settle();
    VK(vkDestroyEvent)(g.dev, event, NULL);
    nvn_unlock();
    remap_probe.frame = 2;
    if (virtual) {
        c->x[0] = pa;
        finalized = nvnh_nvnMemoryPoolFinalize(c, r.mem);
    }
    g.fns.f[VKG_vkDestroyBuffer] = (PFN_vkVoidFunction)remap_probe.destroy;
    g.fns.f[VKG_vkUpdateDescriptorSets] = (PFN_vkVoidFunction)remap_probe.update;

    CHECK(ok && settled);
    CHECK_EQ(release, VK_SUCCESS);
    CHECK_EQ(submit[0], base + 1);
    CHECK_EQ(submit[1], second_base + 1);
    if (virtual)
        CHECK_EQ(second_base, base + 1);
    else
        CHECK(!gate.returned_before_signal);
    CHECK_EQ(held[0], VK_NOT_READY);
    CHECK_EQ(held[1], VK_NOT_READY);
    CHECK_EQ(early, 0);
    CHECK_EQ(finalized, c->x[30]);
    CHECK_EQ(remap_probe.destroys, 1);
    CHECK_EQ(remap_probe.fence_at_destroy, VK_SUCCESS);
    if (virtual)
        CHECK(remap_probe.retired >= submit[0]);
    CHECK(generation[0] < generation[1]);
    for (unsigned f = 0; f < 2; f++) {
        CHECK_EQ(remap_probe.binds[f], 1);
        CHECK(remap_probe.bound[f] == buf[f]);
        CHECK_EQ(remap_probe.generation[f], generation[f]);
    }
    nvn_lock();
    uint8_t *px[2] = { nvn_vk_read_rgba8(&r, first.v), nvn_vk_read_rgba8(&r, next) };
    nvn_unlock();
    const uint32_t old_color = getenv("RELIFT_TEST_WRONG_UBO_COLOR") ? 0xff00ff00u : 0xff0000ffu;
    bool pixels = px[0] && px[1];
    for (unsigned i = 0; pixels && i < 64; i++)
        pixels = rl_ld32(px[0], 4 * i) == old_color && rl_ld32(px[1], 4 * i) == 0xff00ff00u;
    free(px[0]);
    free(px[1]);
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    CHECK_EQ(remove(path[0]), 0);
    CHECK_EQ(remove(path[1]), 0);
    CHECK_EQ(rmdir(dir), 0);
    CHECK(pixels);
    t_note("  UBO bind generations %llu/%llu, submit batches %llu/%llu, one destroy at retirement %llu\n",
           (unsigned long long)generation[0], (unsigned long long)generation[1], (unsigned long long)submit[0],
           (unsigned long long)submit[1], (unsigned long long)remap_probe.retired);
}

TEST(nvn_inflight_uniform_draw_keeps_its_backing_across_virtual_remap)
{
    uniform_backing_lifetime(true);
}

TEST(nvn_pool_finalize_waits_for_the_old_uniform_draw_before_reuse)
{
    uniform_backing_lifetime(false);
}

TEST(nvn_a_chunk_handed_off_inside_a_pass_draws_what_the_unsplit_pass_draws)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("counter queries", g.query_ok))
        return;
    replay r = { 0 };
    uint64_t at = 0;
    rectz_setup(c, &r, &at);
    CHECK(r.st);
    vimg *v = r.st->color[0].v;
    mrun whole, split;
    memset(&whole, 0, sizeof whole);
    memset(&split, 0, sizeof split);
    nvn_lock();
    nvn_counters_query_in_pass_force(1);
    int rc_whole = midpass_run(&r, at, false, v, &whole);
    /* Known answer for the frame attribution: the chunk submit is its own exact phase. A 1 ms spin injected where it
     * begins must show as one 'submit: chunk' entry of at least 1 ms on the frame's busy part, the parts still summing
     * to the frame (before, a chunk submit hid inside a sampled pump piece). */
    nvn_attr_force(1);
    nvn_attr_thread();
    nvn_attr_present(-1);
    nvn_attr_spin_set("submit: chunk", 1000000);
    int rc_split = midpass_run(&r, at + 0x100, true, v, &split);
    nvn_attr_spin_set(NULL, 0);
    nvn_attr_present(-1);
    nvn_attr_totals at_t;
    nvn_attr_totals_get(-1, &at_t);
    uint64_t chunk_ns = 0, chunk_n = 0;
    bool chunk_seen = nvn_attr_part_get(-1, "submit: chunk", &chunk_ns, &chunk_n);
    nvn_attr_force(0);
    nvn_counters_query_in_pass_force(-1);
    nvn_unlock();
    CHECK(chunk_seen);
    CHECK_EQ(chunk_n, 1u);
    CHECK(chunk_ns >= 1000000u);
    CHECK_EQ(at_t.presents, 1u);
    CHECK(at_t.busy_ns >= chunk_ns);
    CHECK_EQ(at_t.frame_ns, at_t.game_ns + at_t.gpu_ns + at_t.display_ns + at_t.busy_ns);
    CHECK_EQ(rc_whole, 0);
    CHECK_EQ(rc_split, 0);
    t_note("  whole: %llu submits, %llu passes, %llu samples; split: %llu submits, %llu passes, %llu samples\n",
           (unsigned long long)whole.submits, (unsigned long long)whole.passes, (unsigned long long)whole.samples,
           (unsigned long long)split.submits, (unsigned long long)split.passes, (unsigned long long)split.samples);
    /* the same pixels and the same count, from two batches and two pass instances */
    CHECK(!memcmp(whole.px, split.px, sizeof whole.px));
    CHECK_EQ(split.samples, whole.samples);
    CHECK_EQ(split.submits, whole.submits + 1);
    CHECK_EQ(split.passes, whole.passes + 1);
    if (g.occlusion_precise)
        CHECK_EQ(whole.samples, 32u + 32u + 16u + 8u);
    /* The split kept depth: C drew only the bottom right quarter (A and B's depth held it off elsewhere), and D
     * blended over what A, B and C left where its z 0.15 passed (all but B's left half). */
    const uint8_t *tl = whole.px + (0 * 8 + 0) * 4, *tr = whole.px + (0 * 8 + 7) * 4, *bl = whole.px + (7 * 8 + 0) * 4,
                  *br = whole.px + (7 * 8 + 7) * 4, *mid_r = whole.px + (3 * 8 + 5) * 4;
    CHECK(tl[0] >= 158 && tl[0] <= 161); /* A 0.5 then B: 0.25 + 0.75 * 0.5 */
    CHECK(tr[0] >= 127 && tr[0] <= 129); /* A only */
    CHECK(bl[0] >= 63 && bl[0] <= 65);   /* B only */
    CHECK(br[0] >= 127 && br[0] <= 129); /* C only */
    CHECK(mid_r[0] >= 222 && mid_r[0] <= 225); /* A then D: 0.75 + 0.25 * 0.5 */
    for (uint32_t i = 0; i < 64; i++)
        CHECK_EQ(whole.px[i * 4 + 3], 255);
}

TEST(nvn_resolve_depth_ends_the_pass_and_retains_depth_for_dependent_draws)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("counter queries", g.query_ok))
        return;
    replay r = { 0 };
    uint64_t at = 0;
    rectz_setup(c, &r, &at);
    CHECK(r.st);
    uint64_t code_free = 0x9000000ull, cb = at + 0x400, used, handle;
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(r.c);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferInitialize", (uint64_t[]){cb, at}, 2, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferAddCommandMemory", (uint64_t[]){cb, at, 0x1000, 256}, 4, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferBeginRecording", &cb, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferResolveDepthBuffer", &cb, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferGetCommandMemoryUsed", &cb, 1, &used), RL_OK);
    CHECK_EQ(used, 4);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferEndRecording", &cb, 1, &handle), RL_OK);
    const nvn_cmdset *set = nvn_cmdset_of(handle);
    CHECK(set && set->n == 1);
    CHECK(!strcmp(nvn_cmd_name(set->cmds[0].op), "nvnCommandBufferResolveDepthBuffer"));
    CHECK(set->cmds[0].op != NVN_CMD_BARRIER && set->cmds[0].op != NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW);
    r.s = set;
    vimg *depth = r.st->depth.v;
    VkRect2D area;
    nvn_lock();
    bool ok = nvn_vk_begin(&r) && nvn_vk_begin_rendering(&r, &area);
    if (ok) {
        VkClearAttachment clear[] = { { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color = { { 0, 0, 0, 1 } } },
                                     { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil = { 1, 0 } } };
        VkClearRect rect = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 2, clear, 1, &rect);
        ok = nvn_counters_reset(&r, 1) == RL_OK && rectz(&r, 0, 0, 4, 8, 0.25f, 0.0f) && nvn_vk_pass_open();
    }
    uint64_t passes = nvn_vk_passes_begun();
    ok = ok && nvn_vk_cmd(&r, &set->cmds[0]) == RL_OK && !nvn_vk_pass_open() && r.st->depth.v == depth &&
         nvn_vk_passes_begun() == passes;
    ok = ok && rectz(&r, 0, 0, 8, 8, 0.5f, 1.0f) && nvn_vk_store_plain(&r, depth) && nvn_vk_flush(&r);
    uint8_t *px = ok ? nvn_vk_read_rgba8(&r, r.st->color[0].v) : NULL;
    nvn_unlock();
    CHECK(ok && px);
    float values[64];
    memcpy(values, r.mem + depth->storage, sizeof values);
    for (unsigned i = 0; i < 64; i++) {
        CHECK(values[i] == (i % 8 < 4 ? 0.25f : 0.5f));
        CHECK_EQ(px[i * 4], i % 8 < 4 ? 0 : 255);
    }
    free(px);
}

TEST(nvn_draw_texture_uses_frozen_flipped_coordinates_and_scissor)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    replay r = { 0 };
    uint64_t at = 0;
    rectz_setup(c, &r, &at);
    CHECK(r.st);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull, cb = at + 0x400, src = at + 0x800, handle = 0;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(r.c);
    vimg *out = r.st->color[0].v;
    nvn_tex_desc d = out->d;
    d.offset = 0x8000;
    CHECK(nvn_texture_record(src, &d, NULL));
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++)
            rl_st32(t_mem(), out->storage + d.offset + y * d.stride + x * 4, 0xff002010u + x + (y << 8));
    r.st->texture_pool = at + 0xc00;
    r.c->x[0] = r.st->texture_pool;
    r.c->x[1] = 11;
    r.c->x[2] = src;
    r.c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(r.c, r.mem);
    const float rects[] = { 0, 0, 8, 8, 4, 0, 0, 8 };
    memcpy(t_mem() + at, rects, sizeof rects);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferInitialize", (uint64_t[]){cb, at}, 2, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferAddCommandMemory", (uint64_t[]){cb, at, 0x1000, 512}, 4, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferBeginRecording", &cb, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferDrawTexture", (uint64_t[]){cb, 11, at, at + 16}, 4, NULL), RL_OK);
    uint64_t used;
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferGetCommandMemoryUsed", &cb, 1, &used), RL_OK);
    CHECK_EQ(used, 0xbc);
    CHECK_EQ(nvn_proc_call(r.c, r.mem, "nvnCommandBufferEndRecording", &cb, 1, &handle), RL_OK);
    memset(t_mem() + at, 0, sizeof rects);
    r.s = nvn_cmdset_of(handle);
    CHECK(r.s && r.s->n == 1);
    r.st->scissor = (VkRect2D){ { 1, 2 }, { 6, 4 } };
    r.st->scissor_set = true;
    const float narrow_viewport[] = { 1, 1, 2, 3 };
    memcpy(r.st->viewports[0], narrow_viewport, sizeof narrow_viewport);
    nvn_lock();
    VkRect2D area;
    bool ok = nvn_vk_begin(&r) && nvn_vk_begin_rendering(&r, &area);
    if (ok) {
        VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        VkClearRect clip = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &clip);
        ok = nvn_vk_cmd(&r, &r.s->cmds[0]) == RL_OK && nvn_vk_store_plain(&r, out) && nvn_vk_flush(&r);
    }
    nvn_unlock();
    CHECK(ok);
    CHECK(nvn_device_origin_mode() != NVN_ORIGIN_UPPER_LEFT);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            uint32_t expected = x >= 1 && x < 7 && y >= 2 && y < 6 ? 0xff002013u + ((7 - y) << 8) - x / 2 : 0;
            CHECK_EQ(rl_ld32(r.mem, out->storage + y * d.stride + 4 * x), expected);
        }
}

TEST(nvn_zcull_zf32_compression_preserves_depth_and_samples)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("counter queries", g.query_ok))
        return;
    replay r = { 0 };
    uint64_t at = 0;
    rectz_setup(c, &r, &at);
    CHECK(r.st);
    vimg *depth = r.st->depth.v;
    float z[2][8 * 8];
    mrun runs[2] = { 0 };
    nvn_lock();
    nvn_counters_query_in_pass_force(1);
    nvn_stats_reset(NULL, true);
    bool ok = true;
    for (unsigned on = 0; ok && on < 2; on++) {
        nvn_cmd hint = { .op = NVN_CMD_SET_ZCULL_ZF32_COMPRESSION_ENABLE, .x = { 0, on } };
        ok = nvn_vk_cmd(&r, &hint) == RL_OK &&
             midpass_run(&r, at, false, r.st->color[0].v, &runs[on]) == 0 &&
             nvn_vk_store_plain(&r, depth) && nvn_vk_flush(&r);
        if (ok)
            memcpy(z[on], r.mem + depth->storage, sizeof z[on]);
    }
    uint64_t handled = nvn_stats_count(NVN_CMD_SET_ZCULL_ZF32_COMPRESSION_ENABLE, NVN_STATS_OK);
    nvn_stats_reset(NULL, false);
    nvn_counters_query_in_pass_force(-1);
    nvn_unlock();
    CHECK(ok);
    CHECK(!memcmp(z[0], z[1], sizeof z[0]));
    /* B wins on the left; D wins in the middle of the right half, otherwise A above and C below. */
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            float expected = x < 4 ? 0.1f : x < 6 && y >= 2 && y < 6 ? 0.15f : y < 4 ? 0.2f : 0.3f;
            CHECK(z[0][y * 8 + x] == expected);
        }
    }
    t_note("  ZF32 off/on: identical D32F, %llu/%llu samples (precise: %d)\n",
           (unsigned long long)runs[0].samples, (unsigned long long)runs[1].samples, g.occlusion_precise);
    CHECK_EQ(runs[0].samples, runs[1].samples);
    CHECK(runs[0].samples > 0);
    if (g.occlusion_precise)
        CHECK_EQ(runs[0].samples, 32u + 32u + 16u + 8u);
    CHECK_EQ(handled, 2u);
}
/* The rectangle shader's vertices 1..3 are upper left, upper right, lower left. Each column has one width;
 * the rows are a horizontal segment, a diagonal, and a strip crossing the left clip plane. */
static void line_masks(replay *r, bool native, uint8_t masks[24][32][4])
{
    VkPipelineLayout pl;
    VkPipeline pipe = rectz_pipe(&pl, true, -1);
    CHECK(pipe);
    VkRect2D area;
    CHECK(nvn_vk_begin(r));
    CHECK(nvn_vk_begin_rendering(r, &area));
    VkClearAttachment ca[] = { { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
                               { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil = { 1, 0 } } };
    VkClearRect cr = { .rect = area, .layerCount = 1 };
    VK(vkCmdClearAttachments)(g.cb, 2, ca, 1, &cr);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    float bc[] = { 1, 1, 1, 1 };
    VK(vkCmdSetBlendConstants)(g.cb, bc);
    const float widths[] = { 1, 2, 4, 1 };
    for (int i = 0; i < 4; i++) {
        if (native) {
            VK(vkCmdSetLineWidth)(g.cb, widths[i]);
        } else {
            nvn_cmd set = { .op = NVN_CMD_SET_LINE_WIDTH };
            memcpy(&set.d[0], &widths[i], sizeof(float));
            CHECK_EQ(nvn_draw_cmd(r, &set), RL_OK);
            nvn_pipe_key key = { .topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP };
            CHECK_EQ(nvn_draw_fixed_state(r, &key), RL_OK);
            nvn_draw_line_width(r->st);
        }
        for (int j = 0; j < 3; j++) {
            VkViewport vp = { 8 * i, 8 * j, 8, 8, 0, 1 };
            VkRect2D sc = { { 8 * i, 8 * j }, { 8, 8 } };
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, &sc);
            float pc[] = { j == 2 ? -1.5f : -0.75f, -0.75f, 0.75f, j ? 0.5f : 0.0625f, 0.5f };
            nvn_cmd_push(pl, VK_SHADER_STAGE_VERTEX_BIT, sizeof pc, pc);
            VK(vkCmdDraw)(g.cb, j == 2 ? 3 : 2, 1, j == 1 ? 2 : 1, 0);
        }
    }
    CHECK(nvn_vk_flush(r));
    CHECK(nvn_vk_settle());
    uint8_t *px = nvn_vk_read_rgba8(r, r->st->color[0].v);
    CHECK(px);
    memcpy(masks, px, 24 * 32 * 4);
    free(px);
}

static void mask_target(rl_ctx *c, replay *out)
{
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t tat = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800, dtex = heap + 0x900;
    CHECK(nvn_pool_make(pool, tat, 0x20000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 32, .height = 24, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 128, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_tex_desc dd = { .target = 1, .format = 52, .width = 32, .height = 24, .depth = 1, .levels = 1,
                        .flags = 1u << 4, .stride = 128, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x10000 };
    CHECK(nvn_tex_layout(&dd));
    CHECK(nvn_texture_record(dtex, &dd, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex), *dv = nvn_vk_image(&r, dtex);
    CHECK(v != NULL && dv != NULL);
    if (!v || !dv)
        return;
    CHECK_EQ((int)dv->format, (int)VK_FORMAT_D32_SFLOAT);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.depth = (rt){ .v = dv, .layers = 1, .view = dv->view, .format = dv->format };
    *out = r;
}

TEST(nvn_wide_lines_match_native_masks_and_reset_without_rebinding)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("wide lines", g.wide_lines && g.line_max >= 4))
        return;
    replay r = { 0 };
    mask_target(c, &r);
    CHECK(r.st);
    uint8_t expected[24][32][4], actual[24][32][4];
    line_masks(&r, true, expected);
    line_masks(&r, false, actual);
    CHECK(!memcmp(actual, expected, sizeof actual));
    for (int row = 0; row < 3; row++) {
        unsigned n[4] = { 0 };
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 32; x++)
                n[x / 8] += actual[row * 8 + y][x][0] != 0;
        CHECK(n[0] && n[0] < n[1] && n[1] < n[2]);
        CHECK_EQ(n[0], n[3]);
    }
}
static void check_subpixel_mask(const uint8_t *px, unsigned xb, unsigned yb)
{
    double left = 8 + (xb ? 1.0 / 1024 : 0);
    double bottom = 18 - (yb ? 1.0 / 1024 : 0);
    for (unsigned y = 0; y < 24; ++y)
        for (unsigned x = 0; x < 32; ++x) {
            double diagonal = 6 + (fmax(x, left) - left) * (bottom - 6) / (24 - left);
            bool covered = x + 1 >= left && x <= 24 && y <= bottom && y + 1 >= diagonal;
            CHECK_EQ(px[4 * (y * 32 + x)], covered ? 255 : 0);
        }
}

TEST(nvn_conservative_subpixel_bias_preserves_the_closed_pixel_footprint)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("geometry shaders", g.geometry_shader))
        return;
    replay r = { 0 };
    mask_target(c, &r);
    CHECK(r.st);
    r.st->depth = (rt){ 0 };
    r.st->conservative_raster = true;
    rt single = r.st->color[0];
    uint64_t cb = t_heap(c, 0x10000), lr = 0x7000000;
    c->x[30] = lr;
    c->x[0] = cb;
    c->x[1] = cb + 0x1000;
    CHECK_EQ(nvnh_nvnCommandBufferInitialize(c, t_mem()), lr);
    c->x[0] = cb;
    CHECK_EQ(nvnh_nvnCommandBufferBeginRecording(c, t_mem()), lr);
    const unsigned bias[][2] = { {0, 0}, {8, 0}, {0, 8}, {8, 8}, {0, 0} };
    for (unsigned i = 0; i < sizeof bias / sizeof *bias; ++i) {
        c->x[0] = cb;
        c->x[1] = bias[i][0];
        c->x[2] = bias[i][1];
        CHECK_EQ(nvnh_nvnCommandBufferSetSubpixelPrecisionBias(c, t_mem()), lr);
    }
    c->x[0] = cb;
    CHECK_EQ(nvnh_nvnCommandBufferEndRecording(c, t_mem()), lr);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set);
    CHECK_EQ(set->n, sizeof bias / sizeof *bias);

    char dir[512], path[640], key[65], why[256];
    CHECK(snprintf(dir, sizeof dir, "%s/subpixel-XXXXXX", t_tmpdir()) < (int)sizeof dir);
    CHECK(mkdtemp(dir));
    snprintf(key, sizeof key, "%064x", 0x5219);
    snprintf(path, sizeof path, "%s/%s.spv", dir, key);
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(white_frag_spv, sizeof white_frag_spv, 1, f), 1u);
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1), 0);
    nvn_module *frag = nvn_module_get(key, 1, why, sizeof why);
    CHECK(frag);
    char vert_path[640];
    snprintf(key, sizeof key, "%064x", 0x5220);
    snprintf(vert_path, sizeof vert_path, "%s/%s.spv", dir, key);
    f = fopen(vert_path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(rectz_vert_spv, sizeof rectz_vert_spv, 1, f), 1u);
    CHECK_EQ(fclose(f), 0);
    nvn_module *vert = nvn_module_get(key, 0, why, sizeof why);
    CHECK(vert);
    static const uint32_t crossing[] = {
#include "subpixel_cross.vert.h"
    };
    static const uint32_t early[] = {
#include "subpixel_early.frag.h"
    };
    nvn_module *extra[2];
    char extra_path[2][640];
    for (int j = 0; j < 2; ++j) {
        snprintf(key, sizeof key, "%064x", 0x5221 + j);
        snprintf(extra_path[j], sizeof extra_path[j], "%s/%s.spv", dir, key);
        f = fopen(extra_path[j], "wb");
        CHECK(f);
        CHECK_EQ(fwrite(j ? early : crossing, j ? sizeof early : sizeof crossing, 1, f), 1u);
        CHECK_EQ(fclose(f), 0);
        extra[j] = nvn_module_get(key, j, why, sizeof why);
        CHECK(extra[j]);
    }
    VkPhysicalDeviceProperties props;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &props);
    vimg *multi = NULL;
    if (props.limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_4_BIT) {
        nvn_tex_desc d = { .target = NVN_TARGET_2D_MULTISAMPLE, .format = 37, .width = 32, .height = 24,
                           .depth = 1, .levels = 1, .samples = 4, .pool = single.v->d.pool, .offset = 0x4000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(cb + 0x2000, &d, NULL));
        multi = nvn_vk_image(&r, cb + 0x2000);
        CHECK(multi);
    }
    bool native = g.conservative_raster;
    float base = g.conservative_base;
    for (unsigned samples = 1; samples <= (multi ? 4u : 1u); samples *= 4) {
        for (unsigned trial = 0; trial < 16; ++trial) {
            unsigned shape = trial % 8;
            bool corner = shape == 5 || shape == 6;
            bool clipped = shape == 7;
            unsigned i = shape < 5 ? shape : shape == 5 ? 0 : 3;
            CHECK_EQ(nvn_draw_cmd(&r, &set->cmds[i]), RL_OK);
            r.st->color[0] = single;
            nvn_pipe_key k = { .mods = { clipped ? extra[0]->id : vert->id, trial >= 8 ? extra[1]->id : frag->id },
                               .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
            g.conservative_raster = trial == 0;
            g.conservative_base = 1.0f / 512;
            CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
            CHECK(!k.conservative_raster);
            if (samples == 4) {
                k.samples = 4;
                k.sample_mask = 15;
                r.st->color[0] = (rt){ .v = multi, .layers = 1, .view = multi->view, .format = multi->format };
            }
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
            VkViewport vp[16];
            VkRect2D sc[16];
            nvn_draw_viewports(r.st, area, nvn_device_origin_mode(), vp, sc);
            VK(vkCmdSetViewport)(g.cb, 0, 1, vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, sc);
            VK(vkCmdSetLineWidth)(g.cb, 1);
            VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
            VK(vkCmdSetBlendConstants)(g.cb, r.st->blend_color);
            const float x = corner ? 3.0f / 1024 : 1.0f / 1024;
            const float y = corner ? 9.0f / 4096 : 0;
            float pc[12] = { (8 + x) / 16 - 1, 1 - (6 + y) / 12,
                             (24 + (corner ? x : 0)) / 16 - 1,
                             1 - (18 + (corner ? y : -1.0f / 1024)) / 12, 0.5f };
            memcpy(pc + 8, vp, 4 * sizeof *pc);
            nvn_draw_push_fixed(pc, sizeof pc);
            VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
            CHECK(nvn_vk_flush(&r));
            CHECK(nvn_vk_settle());
            if (samples == 4) {
                const char *reason = NULL;
                CHECK(nvn_msaa_resolve(&r, multi, 0, single.view, single.format, 32, 24, &reason));
                nvn_vk_written(single.v);
            }
            uint8_t *px = nvn_vk_read_rgba8(&r, single.v);
            CHECK(px);
            if (clipped) {
                for (unsigned row = 0; row < 24; ++row)
                    for (unsigned col = 0; col < 32; ++col)
                        CHECK_EQ(px[4 * (row * 32 + col)], row <= 18 && col >= 7 && col <= 24 ? 255 : 0);
            } else if (corner)
                CHECK_EQ(px[4 * (8 * 32 + 12)], i ? 255 : 0);
            else
                check_subpixel_mask(px, bias[i][0], bias[i][1]);
            free(px);
        }
    }
    g.conservative_raster = native;
    g.conservative_base = base;
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(remove(vert_path), 0);
    CHECK_EQ(remove(extra_path[0]), 0);
    CHECK_EQ(remove(extra_path[1]), 0);
    CHECK_EQ(rmdir(dir), 0);
}

enum memo_input { MEMO_XFB, MEMO_ORIGIN, MEMO_DEPTH };

static void draw_memo(enum memo_input input)
{
    nvn_draw_shadow_force(1);
    CHECK_EQ(setenv("RELIFT_NVN_STATE_MEMO", "1", 1), 0);
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    replay r = { 0 };
    mask_target(c, &r);
    CHECK(r.st);

    uint64_t code = r.st->color[0].v->d.pool + 0x1000;
    static const uint8_t bra[] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    rl_st32(t_mem(), code, 1u | 4u << 5 | 1u << 10);
    memcpy(t_mem() + code + 0x80, bra, sizeof bra);
    char dir[512], key[65], path[640];
    uint64_t len;
    CHECK(nvn_shader_key(r.mem, code, key, &len));
    CHECK(snprintf(dir, sizeof dir, "%s/subpixel-memo-XXXXXX", t_tmpdir()) < (int)sizeof dir);
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/%s.spv", dir, key);
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(rectz_vert_spv, 1, sizeof rectz_vert_spv, f), sizeof rectz_vert_spv);
    CHECK_EQ(fclose(f), 0);
    setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1);
    r.st->code[0] = code;
    r.st->ncolor = 0;
    const nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, NVN_DRAW_TRIANGLES, 0, 3 } };
    CHECK_EQ(nvn_draw_cmd(&r, &draw), RL_OK);
    uint64_t fixed = __atomic_load_n(&nvn_s1.fixed, __ATOMIC_RELAXED);
    CHECK_EQ(nvn_draw_cmd(&r, &draw), RL_OK);
    CHECK_EQ(__atomic_load_n(&nvn_s1.fixed, __ATOMIC_RELAXED), fixed);
    uint64_t (*set_mode)(rl_ctx *, const uint8_t *) = input == MEMO_ORIGIN ? nvnh_nvnDeviceSetWindowOriginMode
                                                                          : nvnh_nvnDeviceSetDepthMode;
    if (input == MEMO_XFB) {
        r.st->xfb.on = true;
    } else {
        c->x[0] = 0;
        c->x[1] = 1;
        CHECK_EQ(set_mode(c, t_mem()), c->x[30]);
    }
    CHECK_EQ(nvn_draw_cmd(&r, &draw), RL_OK);
    CHECK_EQ(__atomic_load_n(&nvn_s1.fixed, __ATOMIC_RELAXED), fixed + 1);
    if (input == MEMO_XFB) {
        r.st->xfb.on = false;
    } else {
        c->x[0] = 0;
        c->x[1] = 0;
        CHECK_EQ(set_mode(c, t_mem()), c->x[30]);
    }
    CHECK_EQ(nvn_draw_cmd(&r, &draw), RL_OK);
    CHECK_EQ(__atomic_load_n(&nvn_s1.fixed, __ATOMIC_RELAXED), fixed + 1);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_settle());
    nvn_draw_shadow_force(-1);
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(remove(dir), 0);
}

TEST(nvn_draw_memo_separates_transform_feedback) { draw_memo(MEMO_XFB); }
TEST(nvn_draw_memo_separates_changed_device_origin) { draw_memo(MEMO_ORIGIN); }
TEST(nvn_draw_memo_separates_changed_device_depth_mode) { draw_memo(MEMO_DEPTH); }

static uint64_t sample_state_flags(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = mem[c->x[0] + (c->pc == t_code(2))];
    return c->x[30];
}

static uint64_t sample_state_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return c->x[30];
}

/* Model an SDK with the metadata getters but no separate locations getter. */
static uint64_t sample_state_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnMultisampleStateGetSamples") ? t_code(1)
        : !strcmp(name, "nvnMultisampleStateGetSampleLocationsEnable") ? t_code(2)
        : !strcmp(name, "nvnMultisampleStateGetSampleLocations") ? 0 : t_code(3);
    return c->x[30];
}

static void resolve_sample_edge(bool custom)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    VkPhysicalDeviceProperties props;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &props);
    bool positions = custom ? g.sample_locations && (g.sample_location_counts & VK_SAMPLE_COUNT_4_BIT)
                            : g.standard_samples;
    if (!T_NEED_FEATURE(custom ? "programmable 4x sample positions" : "standard 4x sample positions",
                        (props.limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_4_BIT) && positions))
        return;
    if (!custom)
        g.sample_locations = false; /* Exercise the non-extension path even on supporting hosts. */
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100;
    c->sp = heap + 0x100000;
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2), t_code(3) }, code_free = 0x9000000ull;
    rl_fn fns[] = { sample_state_loader, sample_state_flags, sample_state_flags, sample_state_zero };
    t_guest_fns(addrs, fns, 4);
    const rl_switch_hook *hook = rl_nvn_switch_hook();
    CHECK_EQ(hook->start(hook->user, &code_free), 0);
    rl_dispatch_view(c);
    hook->defined(hook->user, "nvnBootstrapLoaderInternal", t_code(0));
    CHECK(nvn_pool_make(pool, heap + 0x20000, 0x20000, 0));
    nvn_tex_desc d = { .target = NVN_TARGET_2D_MULTISAMPLE, .format = 37, .width = 4, .height = 4,
                       .depth = 1, .levels = 1, .samples = 4, .pool = pool, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(heap + 0x200, &d, NULL));
    d.target = 1;
    d.samples = 1;
    d.offset = 0x10000;
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(heap + 0x400, &d, NULL));
    static nvn_gfx st;
    nvn_gfx_init(&st);
    uint8_t state[24] = { 4, custom, 0, 0, 0x21, 0x62, 0xa3, 0xec };
    nvn_cmdset set = { .bytes = state, .nbytes = sizeof state };
    static replay r;
    r = (replay){ .c = c, .mem = t_mem(), .st = &st, .s = &set };
    nvn_cmd bind = { .op = NVN_CMD_BIND_MULTISAMPLE_STATE, .x = { 0, NVN_SNAP } };
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    memset(state, 0, sizeof state); /* Replay must not refer to the source bytes again. */
    vimg *src = nvn_vk_image(&r, heap + 0x200), *dst = nvn_vk_image(&r, heap + 0x400);
    CHECK(src && dst);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = src, .layers = 1, .view = src->view, .format = src->format };
    nvn_pipe_key key = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    CHECK_EQ(nvn_draw_fixed_state(&r, &key), RL_OK);
    CHECK_EQ(key.has_locations, custom);
    if (custom)
        CHECK(!memcmp(key.locations, (uint8_t[]){0x21, 0x62, 0xa3, 0xec}, 4));
    VkPipelineLayout pl;
    VkPipeline pipe = rect_pipe(&pl, false, -1, &key);
    CHECK(pipe);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
    VkClearRect cr = { .rect = area, .layerCount = 1 };
    VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &cr);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { 0, 0, 4, 4, 0, 1 };
    VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
    VK(vkCmdSetBlendConstants)(g.cb, (float[]){ 1, 1, 1, 1 });
    const float pc[5] = { -1, -1, 0.25f, 1, 0.5f }; /* Right edge at x = 2.5. */
    nvn_cmd_push(pl, VK_SHADER_STAGE_VERTEX_BIT, sizeof pc, pc);
    VK(vkCmdDraw)(g.cb, 6, 1, 0, 0);
    nvn_vk_end_rendering();
    const char *why = NULL;
    CHECK(nvn_msaa_resolve(&r, src, 0, dst->view, dst->format, 4, 4, &why));
    uint8_t *pixels = nvn_vk_read_rgba8(&r, dst);
    CHECK(pixels);
    CHECK(nvn_vk_flush(&r));
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    unsigned expected = custom ? 191 : 128;
    for (unsigned y = 0; y < 4; y++) {
        const uint8_t *row = pixels + y * 16;
        CHECK_EQ(row[4], 255);
        CHECK(abs((int)row[8] - (int)expected) <= 1);
        CHECK_EQ(row[12], 0);
    }
    t_note("  %s 4x samples: resolved edge %u\n", custom ? "programmable" : "standard", pixels[8]);
    free(pixels);
}

TEST(nvn_sample_locations_resolve_the_recorded_custom_edge) { resolve_sample_edge(true); }
TEST(nvn_sample_locations_unchanged_control_resolve_standard_edge_without_extension) { resolve_sample_edge(false); }

TEST(nvn_conservative_masks_include_edge_contact_but_not_degenerates)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY() ||
        !T_NEED_FEATURE("conservative rasterization", g.conservative_raster && !g.conservative_base && !g.conservative_degenerate_triangles))
        return;
    replay r = { 0 };
    mask_target(c, &r);
    CHECK(r.st);
    r.st->conservative_raster = true;
    for (unsigned q = 0; q <= 3; q++) {
        float extra = q * 0.25f;
        if (extra > g.conservative_extra_max || (g.conservative_step && fmodf(extra, g.conservative_step)))
            continue;
        r.st->conservative_dilate = q;
        nvn_pipe_key key = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        CHECK_EQ(nvn_draw_fixed_state(&r, &key), RL_OK);
        CHECK(key.conservative_raster);
        VkPipelineLayout pl;
        VkPipeline pipe = rectz_pipe(&pl, false, (int)key.conservative_dilate);
        CHECK(pipe);
        VkRect2D area;
        CHECK(nvn_vk_begin(&r));
        CHECK(nvn_vk_begin_rendering(&r, &area));
        VkClearAttachment ca[] = { { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
                                   { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil = { 1, 0 } } };
        VkClearRect cr = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 2, ca, 1, &cr);
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        float bc[] = { 1, 1, 1, 1 };
        VK(vkCmdSetBlendConstants)(g.cb, bc);
        for (int row = 0; row < 3; row++) {
            VkViewport vp = { 0, row * 8, 8, 8, 0, 1 };
            VkRect2D sc = { { 0, row * 8 }, { 8, 8 } };
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, &sc);
            /* A 1/8 pixel sliver just touching column 2 after dilation, one just beyond it, then zero area. */
            float x = (3 + extra + (row == 1 ? 0.125f : 0)) / 4 - 1;
            float pc[] = { x, -0.75f, x + (row == 2 ? 0 : 0.03125f), 0.75f, 0.5f };
            nvn_cmd_push(pl, VK_SHADER_STAGE_VERTEX_BIT, sizeof pc, pc);
            VK(vkCmdDraw)(g.cb, 6, 1, 0, 0);
        }
        CHECK(nvn_vk_flush(&r));
        CHECK(nvn_vk_settle());
        uint8_t *px = nvn_vk_read_rgba8(&r, r.st->color[0].v);
        CHECK(px);
        CHECK_EQ(px[(3 * 32 + 2) * 4], 255);
        CHECK_EQ(px[(11 * 32 + 2) * 4], 0);
        CHECK_EQ(px[(11 * 32 + 3) * 4], 255);
        CHECK_EQ(px[(19 * 32 + 3) * 4], 0);
        free(px);
    }
}
