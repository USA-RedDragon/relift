/**
 * @file test_nvn_scratch.c
 * @brief Rebind guest scratch between dispatches using 4 KiB of dynamically indexed Private storage per lane.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <string.h>

/* Like the translator's LDL/STL array (gpus/nv/src/translate/mem/scratch.rs): Private, SpecId 4.
 * glslangValidator -V --target-env vulkan1.2 -g0 scratch.comp -o scratch.spv
 * #version 450
 * #extension GL_EXT_buffer_reference : require
 * layout(local_size_x = 32) in;
 * layout(buffer_reference, std430) buffer Output { uint value[]; };
 * layout(push_constant) uniform Args { Output dst; };
 * layout(constant_id = 4) const uint words = 1024;
 * uint localWords[words];
 * void main() {
 *     uint lane = gl_GlobalInvocationID.x;
 *     for (uint i = 0; i < words; ++i)
 *         localWords[i] = lane * 1237u + i;
 *     uint hash = 0;
 *     for (uint i = 0; i < words; ++i)
 *         hash = hash * 33u + localWords[(i * 17u + lane) % words];
 *     dst.value[lane] = hash;
 * }
 */
static const uint32_t scratch_spv[] = {
    0x07230203, 0x00010500, 0x0008000b, 0x00000051, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014e3, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b,
    0x0000001c, 0x00000045, 0x00060010, 0x00000004, 0x00000011, 0x00000020, 0x00000001, 0x00000001,
    0x00040047, 0x0000000b, 0x0000000b, 0x0000001c, 0x00040047, 0x00000017, 0x00000001, 0x00000004,
    0x00030047, 0x00000041, 0x00000002, 0x00050048, 0x00000041, 0x00000000, 0x00000023, 0x00000000,
    0x00040047, 0x00000042, 0x00000006, 0x00000004, 0x00030047, 0x00000043, 0x00000002, 0x00050048,
    0x00000043, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x00000050, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000000, 0x00040020, 0x00000007, 0x00000007, 0x00000006, 0x00040017, 0x00000009, 0x00000006,
    0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b,
    0x00000001, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000, 0x00040020, 0x0000000d, 0x00000001,
    0x00000006, 0x00040032, 0x00000006, 0x00000017, 0x00000400, 0x00020014, 0x00000018, 0x0004001c,
    0x0000001a, 0x00000006, 0x00000017, 0x00040020, 0x0000001b, 0x00000006, 0x0000001a, 0x0004003b,
    0x0000001b, 0x0000001c, 0x00000006, 0x0004002b, 0x00000006, 0x0000001f, 0x000004d5, 0x00040020,
    0x00000023, 0x00000006, 0x00000006, 0x00040015, 0x00000026, 0x00000020, 0x00000001, 0x0004002b,
    0x00000026, 0x00000027, 0x00000001, 0x0004002b, 0x00000006, 0x00000033, 0x00000021, 0x0004002b,
    0x00000006, 0x00000036, 0x00000011, 0x00030027, 0x00000040, 0x000014e5, 0x0003001e, 0x00000041,
    0x00000040, 0x0003001d, 0x00000042, 0x00000006, 0x0003001e, 0x00000043, 0x00000042, 0x00040020,
    0x00000040, 0x000014e5, 0x00000043, 0x00040020, 0x00000044, 0x00000009, 0x00000041, 0x0004003b,
    0x00000044, 0x00000045, 0x00000009, 0x0004002b, 0x00000026, 0x00000046, 0x00000000, 0x00040020,
    0x00000047, 0x00000009, 0x00000040, 0x00040020, 0x0000004c, 0x000014e5, 0x00000006, 0x0004002b,
    0x00000006, 0x0000004e, 0x00000020, 0x0004002b, 0x00000006, 0x0000004f, 0x00000001, 0x0006002c,
    0x00000009, 0x00000050, 0x0000004e, 0x0000004f, 0x0000004f, 0x00050036, 0x00000002, 0x00000004,
    0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b, 0x00000007, 0x00000008, 0x00000007,
    0x0004003b, 0x00000007, 0x00000010, 0x00000007, 0x0004003b, 0x00000007, 0x00000029, 0x00000007,
    0x0004003b, 0x00000007, 0x0000002a, 0x00000007, 0x00050041, 0x0000000d, 0x0000000e, 0x0000000b,
    0x0000000c, 0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x0003003e, 0x00000008, 0x0000000f,
    0x0003003e, 0x00000010, 0x0000000c, 0x000200f9, 0x00000011, 0x000200f8, 0x00000011, 0x000400f6,
    0x00000013, 0x00000014, 0x00000000, 0x000200f9, 0x00000015, 0x000200f8, 0x00000015, 0x0004003d,
    0x00000006, 0x00000016, 0x00000010, 0x000500b0, 0x00000018, 0x00000019, 0x00000016, 0x00000017,
    0x000400fa, 0x00000019, 0x00000012, 0x00000013, 0x000200f8, 0x00000012, 0x0004003d, 0x00000006,
    0x0000001d, 0x00000010, 0x0004003d, 0x00000006, 0x0000001e, 0x00000008, 0x00050084, 0x00000006,
    0x00000020, 0x0000001e, 0x0000001f, 0x0004003d, 0x00000006, 0x00000021, 0x00000010, 0x00050080,
    0x00000006, 0x00000022, 0x00000020, 0x00000021, 0x00050041, 0x00000023, 0x00000024, 0x0000001c,
    0x0000001d, 0x0003003e, 0x00000024, 0x00000022, 0x000200f9, 0x00000014, 0x000200f8, 0x00000014,
    0x0004003d, 0x00000006, 0x00000025, 0x00000010, 0x00050080, 0x00000006, 0x00000028, 0x00000025,
    0x00000027, 0x0003003e, 0x00000010, 0x00000028, 0x000200f9, 0x00000011, 0x000200f8, 0x00000013,
    0x0003003e, 0x00000029, 0x0000000c, 0x0003003e, 0x0000002a, 0x0000000c, 0x000200f9, 0x0000002b,
    0x000200f8, 0x0000002b, 0x000400f6, 0x0000002d, 0x0000002e, 0x00000000, 0x000200f9, 0x0000002f,
    0x000200f8, 0x0000002f, 0x0004003d, 0x00000006, 0x00000030, 0x0000002a, 0x000500b0, 0x00000018,
    0x00000031, 0x00000030, 0x00000017, 0x000400fa, 0x00000031, 0x0000002c, 0x0000002d, 0x000200f8,
    0x0000002c, 0x0004003d, 0x00000006, 0x00000032, 0x00000029, 0x00050084, 0x00000006, 0x00000034,
    0x00000032, 0x00000033, 0x0004003d, 0x00000006, 0x00000035, 0x0000002a, 0x00050084, 0x00000006,
    0x00000037, 0x00000035, 0x00000036, 0x0004003d, 0x00000006, 0x00000038, 0x00000008, 0x00050080,
    0x00000006, 0x00000039, 0x00000037, 0x00000038, 0x00050089, 0x00000006, 0x0000003a, 0x00000039,
    0x00000017, 0x00050041, 0x00000023, 0x0000003b, 0x0000001c, 0x0000003a, 0x0004003d, 0x00000006,
    0x0000003c, 0x0000003b, 0x00050080, 0x00000006, 0x0000003d, 0x00000034, 0x0000003c, 0x0003003e,
    0x00000029, 0x0000003d, 0x000200f9, 0x0000002e, 0x000200f8, 0x0000002e, 0x0004003d, 0x00000006,
    0x0000003e, 0x0000002a, 0x00050080, 0x00000006, 0x0000003f, 0x0000003e, 0x00000027, 0x0003003e,
    0x0000002a, 0x0000003f, 0x000200f9, 0x0000002b, 0x000200f8, 0x0000002d, 0x00050041, 0x00000047,
    0x00000048, 0x00000045, 0x00000046, 0x0004003d, 0x00000040, 0x00000049, 0x00000048, 0x0004003d,
    0x00000006, 0x0000004a, 0x00000008, 0x0004003d, 0x00000006, 0x0000004b, 0x00000029, 0x00060041,
    0x0000004c, 0x0000004d, 0x00000049, 0x00000046, 0x0000004a, 0x0005003e, 0x0000004d, 0x0000004b,
    0x00000002, 0x00000004, 0x000100fd, 0x00010038,
};

TEST(nvn_shader_scratch_rebind_preserves_private_outputs_and_guest_guards)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("buffer device address", g.bda))
        return;
    static uint8_t mem[0x50000];
    if (!hos.vm.host_page)
        hos.vm.host_page = rl_os_page_size();
    hos.vm.base = mem;
    hos.vm.size = sizeof mem;
    static rl_ctx c;
    static nvn_gfx st;
    static replay r;
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    memset(mem, 0xa5, sizeof mem);
    memset(mem + 0x10000, 0x11, 0x10000);
    memset(mem + 0x30000, 0x22, 0x10000);

    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint64_t) };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
    VkPipelineLayout layout;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout), VK_SUCCESS);
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof scratch_spv, .pCode = scratch_spv };
    VkShaderModule mod;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &mi, NULL, &mod), VK_SUCCESS);
    VkComputePipelineCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main" },
                                       .layout = layout };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &pi, NULL, &pipe), VK_SUCCESS);
    enum { LANES = 32, BYTES = LANES * sizeof(uint32_t) };
    staging out;
    uint64_t gpu;
    CHECK(nvn_vk_xfb_scratch_new(&out, 2 * BYTES, &gpu));
    memset(out.map, 0, 2 * BYTES);
    nvn_stats_reset(NULL, true);
    CHECK(nvn_vk_begin(&r));
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    for (uint32_t k = 0; k < 2; k++) {
        nvn_cmd e = { .op = NVN_CMD_SET_SHADER_SCRATCH_MEMORY, .x = { 0, pool, 0x10000 + k * 0x20000, 0x10000 } };
        CHECK_EQ(nvn_vk_cmd(&r, &e), RL_OK);
        uint64_t dst = gpu + k * BYTES;
        nvn_cmd_push(layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof dst, &dst);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    }
    CHECK(nvn_vk_flush(&r));
    for (uint32_t lane = 0; lane < LANES; lane++) {
        uint32_t hash = 0;
        for (uint32_t i = 0; i < 1024; i++)
            hash = hash * 33u + (lane * 1237u + (i * 17u + lane) % 1024u);
        CHECK_EQ(rl_ld32(out.map, 4 * lane), hash);
        CHECK_EQ(rl_ld32(out.map, BYTES + 4 * lane), hash);
    }
    for (uint32_t i = 0; i < sizeof mem; i++)
        CHECK_EQ(mem[i], i / 0x10000 == 1 ? 0x11 : i / 0x10000 == 3 ? 0x22 : 0xa5);
    nvn_vk_staging_free(&out);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, mod, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_SHADER_SCRATCH_MEMORY, NVN_STATS_OK), 2);
    nvn_stats_reset(NULL, false);
}
