/**
 * @file test_nvn_mesh_ind.c
 * @brief Indirect mesh draws on the device (nvn_mesh_ind_convert, nvn_mesh_ind_draw, the draw layer's path for
 * nvnCommandBufferDrawMeshTasksIndirect and its multi and count forms): records and a count that a dispatch earlier
 * in the same command buffer writes draw the same pixels as the CPU path's direct draws of each record
 * (vkCmdDrawMeshTasksEXT of the record's task count, its first task pushed), for counts 0, 1, max and above max, and
 * without a count. The mesh program reads its first task as the translator's do: the pushed first task plus, when
 * the push constants' address at PUSH_FIRST_TASKS (32) is not 0, the u32 there at 4 * DrawIndex.
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <string.h>

/**
 * @brief One point per task at pixel (t % 16, t / 16), ind.mesh by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 460
 * #extension GL_EXT_mesh_shader : require
 * #extension GL_EXT_buffer_reference : require
 * #extension GL_EXT_buffer_reference_uvec2 : require
 * layout(local_size_x = 1) in;
 * layout(points, max_vertices = 1, max_primitives = 1) out;
 * layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer Firsts { uint v[]; };
 * layout(push_constant) uniform P { uint first; uint pad[7]; uvec2 firsts; } p;
 * void main()
 * {
 *     uint first = p.first;
 *     if ((p.firsts.x | p.firsts.y) != 0u)
 *         first += Firsts(p.firsts).v[gl_DrawID];
 *     uint t = first + gl_WorkGroupID.x;
 *     SetMeshOutputsEXT(1, 1);
 *     vec2 px = (vec2(float(t % 16u), float(t / 16u)) + 0.5) / 16.0 * 2.0 - 1.0;
 *     gl_MeshVerticesEXT[0].gl_Position = vec4(px, 0.0, 1.0);
 *     gl_MeshVerticesEXT[0].gl_PointSize = 1.0;
 *     gl_PrimitivePointIndicesEXT[0] = 0u;
 * }
 */
static const uint32_t ind_mesh_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000006b, 0x00000000, 0x00020011, 0x0000114b, 0x00020011,
    0x000014a3, 0x00020011, 0x000014e3, 0x0006000a, 0x5f565053, 0x5f545845, 0x6873656d, 0x6168735f,
    0x00726564, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x000a000f, 0x000014f5, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000f,
    0x00000028, 0x00000033, 0x00000054, 0x00000061, 0x0006014b, 0x00000004, 0x00000026, 0x00000007,
    0x00000007, 0x00000007, 0x00040010, 0x00000004, 0x0000001a, 0x00000001, 0x00040010, 0x00000004,
    0x00001496, 0x00000001, 0x00030010, 0x00000004, 0x0000001b, 0x00040047, 0x0000000b, 0x00000006,
    0x00000004, 0x00030047, 0x0000000d, 0x00000002, 0x00050048, 0x0000000d, 0x00000000, 0x00000023,
    0x00000000, 0x00050048, 0x0000000d, 0x00000001, 0x00000023, 0x00000004, 0x00050048, 0x0000000d,
    0x00000002, 0x00000023, 0x00000020, 0x00040047, 0x00000024, 0x00000006, 0x00000004, 0x00030047,
    0x00000025, 0x00000002, 0x00040048, 0x00000025, 0x00000000, 0x00000018, 0x00050048, 0x00000025,
    0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x00000028, 0x0000000b, 0x0000114a, 0x00040047,
    0x00000033, 0x0000000b, 0x0000001a, 0x00030047, 0x00000051, 0x00000002, 0x00050048, 0x00000051,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x00000051, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x00000051, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x00000051, 0x00000003,
    0x0000000b, 0x00000004, 0x00040047, 0x00000061, 0x0000000b, 0x000014ae, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x0004002b,
    0x00000006, 0x00000007, 0x00000001, 0x0004002b, 0x00000006, 0x0000000a, 0x00000007, 0x0004001c,
    0x0000000b, 0x00000006, 0x0000000a, 0x00040017, 0x0000000c, 0x00000006, 0x00000002, 0x0005001e,
    0x0000000d, 0x00000006, 0x0000000b, 0x0000000c, 0x00040020, 0x0000000e, 0x00000009, 0x0000000d,
    0x0004003b, 0x0000000e, 0x0000000f, 0x00000009, 0x00040015, 0x00000010, 0x00000020, 0x00000001,
    0x0004002b, 0x00000010, 0x00000011, 0x00000000, 0x00040020, 0x00000012, 0x00000009, 0x00000006,
    0x0004002b, 0x00000010, 0x00000015, 0x00000002, 0x0004002b, 0x00000006, 0x00000016, 0x00000000,
    0x00020014, 0x0000001c, 0x00040020, 0x00000020, 0x00000009, 0x0000000c, 0x00030027, 0x00000023,
    0x000014e5, 0x0003001d, 0x00000024, 0x00000006, 0x0003001e, 0x00000025, 0x00000024, 0x00040020,
    0x00000023, 0x000014e5, 0x00000025, 0x00040020, 0x00000027, 0x00000001, 0x00000010, 0x0004003b,
    0x00000027, 0x00000028, 0x00000001, 0x00040020, 0x0000002a, 0x000014e5, 0x00000006, 0x00040017,
    0x00000031, 0x00000006, 0x00000003, 0x00040020, 0x00000032, 0x00000001, 0x00000031, 0x0004003b,
    0x00000032, 0x00000033, 0x00000001, 0x00040020, 0x00000034, 0x00000001, 0x00000006, 0x00030016,
    0x00000038, 0x00000020, 0x00040017, 0x00000039, 0x00000038, 0x00000002, 0x0004002b, 0x00000006,
    0x0000003d, 0x00000010, 0x0004002b, 0x00000038, 0x00000044, 0x3f000000, 0x0004002b, 0x00000038,
    0x0000004a, 0x40000000, 0x0004002b, 0x00000038, 0x0000004c, 0x3f800000, 0x00040017, 0x0000004f,
    0x00000038, 0x00000004, 0x0004001c, 0x00000050, 0x00000038, 0x00000007, 0x0006001e, 0x00000051,
    0x0000004f, 0x00000038, 0x00000050, 0x00000050, 0x0004001c, 0x00000052, 0x00000051, 0x00000007,
    0x00040020, 0x00000053, 0x00000003, 0x00000052, 0x0004003b, 0x00000053, 0x00000054, 0x00000003,
    0x0004002b, 0x00000038, 0x00000056, 0x00000000, 0x00040020, 0x0000005a, 0x00000003, 0x0000004f,
    0x0004002b, 0x00000010, 0x0000005c, 0x00000001, 0x00040020, 0x0000005d, 0x00000003, 0x00000038,
    0x0004001c, 0x0000005f, 0x00000006, 0x00000007, 0x00040020, 0x00000060, 0x00000003, 0x0000005f,
    0x0004003b, 0x00000060, 0x00000061, 0x00000003, 0x00040020, 0x00000062, 0x00000003, 0x00000006,
    0x0005002c, 0x00000039, 0x00000066, 0x00000044, 0x00000044, 0x0005002c, 0x00000039, 0x00000068,
    0x0000004c, 0x0000004c, 0x0004002b, 0x00000038, 0x00000069, 0x3d800000, 0x0005002c, 0x00000039,
    0x0000006a, 0x00000069, 0x00000069, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x00050041, 0x00000012, 0x00000013, 0x0000000f, 0x00000011, 0x0004003d,
    0x00000006, 0x00000014, 0x00000013, 0x00060041, 0x00000012, 0x00000017, 0x0000000f, 0x00000015,
    0x00000016, 0x0004003d, 0x00000006, 0x00000018, 0x00000017, 0x00060041, 0x00000012, 0x00000019,
    0x0000000f, 0x00000015, 0x00000007, 0x0004003d, 0x00000006, 0x0000001a, 0x00000019, 0x000500c5,
    0x00000006, 0x0000001b, 0x00000018, 0x0000001a, 0x000500ab, 0x0000001c, 0x0000001d, 0x0000001b,
    0x00000016, 0x000300f7, 0x0000001f, 0x00000000, 0x000400fa, 0x0000001d, 0x0000001e, 0x0000001f,
    0x000200f8, 0x0000001e, 0x00050041, 0x00000020, 0x00000021, 0x0000000f, 0x00000015, 0x0004003d,
    0x0000000c, 0x00000022, 0x00000021, 0x0004007c, 0x00000023, 0x00000026, 0x00000022, 0x0004003d,
    0x00000010, 0x00000029, 0x00000028, 0x00060041, 0x0000002a, 0x0000002b, 0x00000026, 0x00000011,
    0x00000029, 0x0006003d, 0x00000006, 0x0000002c, 0x0000002b, 0x00000002, 0x00000004, 0x00050080,
    0x00000006, 0x0000002e, 0x00000014, 0x0000002c, 0x000200f9, 0x0000001f, 0x000200f8, 0x0000001f,
    0x000700f5, 0x00000006, 0x00000065, 0x00000014, 0x00000005, 0x0000002e, 0x0000001e, 0x00050041,
    0x00000034, 0x00000035, 0x00000033, 0x00000016, 0x0004003d, 0x00000006, 0x00000036, 0x00000035,
    0x00050080, 0x00000006, 0x00000037, 0x00000065, 0x00000036, 0x000314af, 0x00000007, 0x00000007,
    0x00050089, 0x00000006, 0x0000003e, 0x00000037, 0x0000003d, 0x00040070, 0x00000038, 0x0000003f,
    0x0000003e, 0x00050086, 0x00000006, 0x00000041, 0x00000037, 0x0000003d, 0x00040070, 0x00000038,
    0x00000042, 0x00000041, 0x00050050, 0x00000039, 0x00000043, 0x0000003f, 0x00000042, 0x00050081,
    0x00000039, 0x00000046, 0x00000043, 0x00000066, 0x00050085, 0x00000039, 0x00000049, 0x00000046,
    0x0000006a, 0x0005008e, 0x00000039, 0x0000004b, 0x00000049, 0x0000004a, 0x00050083, 0x00000039,
    0x0000004e, 0x0000004b, 0x00000068, 0x00050051, 0x00000038, 0x00000057, 0x0000004e, 0x00000000,
    0x00050051, 0x00000038, 0x00000058, 0x0000004e, 0x00000001, 0x00070050, 0x0000004f, 0x00000059,
    0x00000057, 0x00000058, 0x00000056, 0x0000004c, 0x00060041, 0x0000005a, 0x0000005b, 0x00000054,
    0x00000011, 0x00000011, 0x0003003e, 0x0000005b, 0x00000059, 0x00060041, 0x0000005d, 0x0000005e,
    0x00000054, 0x00000011, 0x0000005c, 0x0003003e, 0x0000005e, 0x0000004c, 0x00050041, 0x00000062,
    0x00000063, 0x00000061, 0x00000011, 0x0003003e, 0x00000063, 0x00000016, 0x000100fd, 0x00010038,
};

/**
 * @brief one.frag by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(location = 0) out vec4 o;
 * void main() { o = vec4(1.0); }
 */
static const uint32_t one_frag_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000000c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0006000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00030010, 0x00000004,
    0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009,
    0x00000003, 0x0004002b, 0x00000006, 0x0000000a, 0x3f800000, 0x0007002c, 0x00000007, 0x0000000b,
    0x0000000a, 0x0000000a, 0x0000000a, 0x0000000a, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0003003e, 0x00000009, 0x0000000b, 0x000100fd, 0x00010038,
};

/**
 * @brief The dispatch that writes the records and the count, copy.comp by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(local_size_x = 64) in;
 * layout(binding = 0) readonly buffer Src { uint s[]; };
 * layout(binding = 1) writeonly buffer Dst { uint d[]; };
 * layout(push_constant) uniform P { uint n; } p;
 * void main() { uint i = gl_GlobalInvocationID.x; if (i < p.n) d[i] = s[i]; }
 */
static const uint32_t copy_comp_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000002b, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0009000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00000013, 0x00000020,
    0x00000025, 0x00060010, 0x00000004, 0x00000011, 0x00000040, 0x00000001, 0x00000001, 0x00040047,
    0x0000000b, 0x0000000b, 0x0000001c, 0x00030047, 0x00000011, 0x00000002, 0x00050048, 0x00000011,
    0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000001d, 0x00000006, 0x00000004, 0x00030047,
    0x0000001e, 0x00000002, 0x00040048, 0x0000001e, 0x00000000, 0x00000019, 0x00050048, 0x0000001e,
    0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000020, 0x00000019, 0x00040047, 0x00000020,
    0x00000021, 0x00000001, 0x00040047, 0x00000020, 0x00000022, 0x00000000, 0x00040047, 0x00000022,
    0x00000006, 0x00000004, 0x00030047, 0x00000023, 0x00000002, 0x00040048, 0x00000023, 0x00000000,
    0x00000018, 0x00050048, 0x00000023, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000025,
    0x00000018, 0x00040047, 0x00000025, 0x00000021, 0x00000000, 0x00040047, 0x00000025, 0x00000022,
    0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x00040017, 0x00000009, 0x00000006, 0x00000003, 0x00040020, 0x0000000a,
    0x00000001, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x0004002b, 0x00000006,
    0x0000000c, 0x00000000, 0x00040020, 0x0000000d, 0x00000001, 0x00000006, 0x0003001e, 0x00000011,
    0x00000006, 0x00040020, 0x00000012, 0x00000009, 0x00000011, 0x0004003b, 0x00000012, 0x00000013,
    0x00000009, 0x00040015, 0x00000014, 0x00000020, 0x00000001, 0x0004002b, 0x00000014, 0x00000015,
    0x00000000, 0x00040020, 0x00000016, 0x00000009, 0x00000006, 0x00020014, 0x00000019, 0x0003001d,
    0x0000001d, 0x00000006, 0x0003001e, 0x0000001e, 0x0000001d, 0x00040020, 0x0000001f, 0x0000000c,
    0x0000001e, 0x0004003b, 0x0000001f, 0x00000020, 0x0000000c, 0x0003001d, 0x00000022, 0x00000006,
    0x0003001e, 0x00000023, 0x00000022, 0x00040020, 0x00000024, 0x0000000c, 0x00000023, 0x0004003b,
    0x00000024, 0x00000025, 0x0000000c, 0x00040020, 0x00000027, 0x0000000c, 0x00000006, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x0000000d,
    0x0000000e, 0x0000000b, 0x0000000c, 0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x00050041,
    0x00000016, 0x00000017, 0x00000013, 0x00000015, 0x0004003d, 0x00000006, 0x00000018, 0x00000017,
    0x000500b0, 0x00000019, 0x0000001a, 0x0000000f, 0x00000018, 0x000300f7, 0x0000001c, 0x00000000,
    0x000400fa, 0x0000001a, 0x0000001b, 0x0000001c, 0x000200f8, 0x0000001b, 0x00060041, 0x00000027,
    0x00000028, 0x00000025, 0x00000015, 0x0000000f, 0x0004003d, 0x00000006, 0x00000029, 0x00000028,
    0x00060041, 0x00000027, 0x0000002a, 0x00000020, 0x00000015, 0x0000000f, 0x0003003e, 0x0000002a,
    0x00000029, 0x000200f9, 0x0000001c, 0x000200f8, 0x0000001c, 0x000100fd, 0x00010038,
};

#define SIDE 16u
/** @brief Records, their stride in words, and the word of the count (after the records). */
#define MAXREC 4u
#define STRIDE_WORDS 4u
#define COUNT_WORD (MAXREC * STRIDE_WORDS)
#define WORDS (COUNT_WORD + 1u)

typedef struct mrig {
    VkImage img;
    VkImageView view;
    VkDeviceMemory img_mem;
    VkBuffer stage, pool, back;
    VkDeviceMemory stage_mem, pool_mem, back_mem;
    uint32_t *stage_map;
    float *back_map;
    VkPipelineLayout gpl, cpl;
    VkPipeline gpipe, cpipe;
    VkDescriptorSetLayout dsl;
    VkDescriptorPool dpool;
    VkDescriptorSet set;
} mrig;

static VkShaderModule mod_of(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code };
    VkShaderModule m = NULL;
    VK(vkCreateShaderModule)(g.dev, &ci, NULL, &m);
    return m;
}

static bool buffer_of(VkBuffer *b, VkDeviceMemory *m, uint64_t size, VkBufferUsageFlags use, bool host, void **map)
{
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, b) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, *b, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                         : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, m) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, *b, *m, 0) != VK_SUCCESS)
        return false;
    return !host || VK(vkMapMemory)(g.dev, *m, 0, size, 0, map) == VK_SUCCESS;
}

static bool mrig_up(mrig *k)
{
    memset(k, 0, sizeof *k);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                              .format = VK_FORMAT_R32_SFLOAT, .extent = { SIDE, SIDE, 1 }, .mipLevels = 1,
                              .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                              .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    if (VK(vkCreateImage)(g.dev, &ici, NULL, &k->img) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, k->img, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits,
                                                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    if (VK(vkAllocateMemory)(g.dev, &mai, NULL, &k->img_mem) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, k->img, k->img_mem, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = k->img,
                                  .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32_SFLOAT,
                                  .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &k->view) != VK_SUCCESS)
        return false;
    if (!buffer_of(&k->stage, &k->stage_mem, 4 * WORDS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true,
                   (void **)&k->stage_map) ||
        !buffer_of(&k->pool, &k->pool_mem, 4 * WORDS,
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, NULL) ||
        !buffer_of(&k->back, &k->back_mem, 4 * SIDE * SIDE, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true,
                   (void **)&k->back_map))
        return false;
    VkPushConstantRange gpr = { VK_SHADER_STAGE_MESH_BIT_EXT, 0, 40 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1, .pPushConstantRanges = &gpr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &k->gpl) != VK_SUCCESS)
        return false;
    VkShaderModule ms = mod_of(ind_mesh_spv, sizeof ind_mesh_spv), fs = mod_of(one_frag_spv, sizeof one_frag_spv);
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_MESH_BIT_EXT,
          .module = ms, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = "main" },
    };
    VkViewport vp = { 0, 0, SIDE, SIDE, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { SIDE, SIDE } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .pViewports = &vp, .scissorCount = 1,
                                              .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo msi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                 .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .colorBlendOp = VK_BLEND_OP_ADD,
                                               .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cbs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                .attachmentCount = 1, .pAttachments = &ba };
    VkFormat f = VK_FORMAT_R32_SFLOAT;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &f };
    VkGraphicsPipelineCreateInfo gpi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                         .stageCount = 2, .pStages = st, .pViewportState = &vps,
                                         .pRasterizationState = &rs, .pMultisampleState = &msi,
                                         .pColorBlendState = &cbs, .layout = k->gpl };
    bool ok = VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &gpi, NULL, &k->gpipe) == VK_SUCCESS;
    VK(vkDestroyShaderModule)(g.dev, ms, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    if (!ok)
        return false;
    VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
                                          { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 2, .pBindings = b };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &k->dsl) != VK_SUCCESS)
        return false;
    VkPushConstantRange cpr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo cli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                       .pSetLayouts = &k->dsl, .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &cpr };
    if (VK(vkCreatePipelineLayout)(g.dev, &cli, NULL, &k->cpl) != VK_SUCCESS)
        return false;
    VkShaderModule cs = mod_of(copy_comp_spv, sizeof copy_comp_spv);
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs,
                                                   .pName = "main" },
                                        .layout = k->cpl };
    ok = VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &k->cpipe) == VK_SUCCESS;
    VK(vkDestroyShaderModule)(g.dev, cs, NULL);
    if (!ok)
        return false;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                       .poolSizeCount = 1, .pPoolSizes = &ps };
    if (VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &k->dpool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = k->dpool, .descriptorSetCount = 1, .pSetLayouts = &k->dsl };
    if (VK(vkAllocateDescriptorSets)(g.dev, &dai, &k->set) != VK_SUCCESS)
        return false;
    VkDescriptorBufferInfo bi[2] = { { k->stage, 0, VK_WHOLE_SIZE }, { k->pool, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet w[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = k->set, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = k->set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1] },
    };
    VK(vkUpdateDescriptorSets)(g.dev, 2, w, 0, NULL);
    return true;
}

static void mrig_down(mrig *k)
{
    VK(vkDestroyDescriptorPool)(g.dev, k->dpool, NULL);
    VK(vkDestroyPipeline)(g.dev, k->cpipe, NULL);
    VK(vkDestroyPipeline)(g.dev, k->gpipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, k->cpl, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, k->gpl, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, k->dsl, NULL);
    VK(vkDestroyImageView)(g.dev, k->view, NULL);
    VK(vkDestroyImage)(g.dev, k->img, NULL);
    VK(vkFreeMemory)(g.dev, k->img_mem, NULL);
    VkBuffer bufs[3] = { k->stage, k->pool, k->back };
    VkDeviceMemory mems[3] = { k->stage_mem, k->pool_mem, k->back_mem };
    for (int i = 0; i < 3; i++) {
        VK(vkDestroyBuffer)(g.dev, bufs[i], NULL);
        VK(vkFreeMemory)(g.dev, mems[i], NULL);
    }
}

/** @brief The push constants of the mesh program: the first task, then the first-task array's address at 32. */
typedef struct mpush {
    uint32_t first, pad[7];
    uint64_t firsts;
} mpush;

/**
 * @brief One command buffer: the dispatch copies the staged records and count into the device-local pool, then
 * the records are drawn into the cleared target, on the device (gpu: nvn_mesh_ind_convert and nvn_mesh_ind_draw,
 * with the count when counted) or as the CPU path draws them (each of the first min(count, MAXREC) records with a
 * nonzero task count, as vkCmdDrawMeshTasksEXT with its first task); the target lands in k->back_map.
 */
static void draw_records(mrig *k, bool gpu, bool counted)
{
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkCommandBuffer cb;
    CHECK_EQ(VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb), VK_SUCCESS);
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &cbi);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, k->cpipe);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, k->cpl, 0, 1, &k->set, 0, NULL);
    uint32_t n = WORDS;
    VK(vkCmdPushConstants)(cb, k->cpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n);
    VK(vkCmdDispatch)(cb, 1, 1, 1);
    nvn_mesh_ind ind = { .src = k->pool, .src_off = 0, .max = MAXREC, .stride = 4 * STRIDE_WORDS,
                         .cnt = counted ? k->pool : NULL, .cnt_off = 4ull * COUNT_WORD };
    if (gpu)
        CHECK(nvn_mesh_ind_convert(cb, &ind));
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = k->img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = k->view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                           .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, k->gpipe);
    if (gpu) {
        mpush p = { .firsts = nvn_mesh_ind_first_tasks() };
        VK(vkCmdPushConstants)(cb, k->gpl, VK_SHADER_STAGE_MESH_BIT_EXT, 0, sizeof p, &p);
        nvn_mesh_ind_draw(cb, &ind);
    } else {
        /* The CPU path: what the CPU reads of the staged words once the dispatch is done (the same words). */
        uint32_t c = counted ? k->stage_map[COUNT_WORD] : MAXREC;
        for (uint32_t i = 0; i < (c < MAXREC ? c : MAXREC); i++) {
            const uint32_t *rec = k->stage_map + i * STRIDE_WORDS;
            if (!rec[0])
                continue;
            mpush p = { .first = rec[1] };
            VK(vkCmdPushConstants)(cb, k->gpl, VK_SHADER_STAGE_MESH_BIT_EXT, 0, sizeof p, &p);
            nvn_vk_command_note();
            g.draw_mesh_tasks(cb, rec[0], 1, 1);
        }
    }
    VK(vkCmdEndRendering)(cb);
    nvn_vk_barrier(cb);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                              .imageExtent = { SIDE, SIDE, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, k->img, VK_IMAGE_LAYOUT_GENERAL, k->back, 1, &bic);
    nvn_vk_barrier(cb);
    VK(vkEndCommandBuffer)(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    CHECK_EQ(VK(vkQueueSubmit)(g.queue, 1, &si, g.fence), VK_SUCCESS);
    CHECK_EQ(VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull), VK_SUCCESS);
    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
}

TEST(nvn_indirect_mesh_draws_on_the_device_draw_what_the_cpu_path_draws)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("mesh shaders", g.mesh_shader) ||
        !T_NEED_FEATURE("indirect mesh draw", g.draw_mesh_indirect) ||
        !T_NEED_FEATURE("indirect mesh draw count", g.draw_mesh_indirect_count))
        return;
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, VK_FORMAT_R32_SFLOAT, &fp);
    if (!T_NEED_FEATURE("R32_SFLOAT color attachment blending",
                        fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT))
        return;
    mrig k;
    CHECK(mrig_up(&k));
    /* {task count, first task, 2 words the draw does not read}: the third record draws nothing. */
    static const uint32_t recs[MAXREC][2] = { { 3, 0 }, { 2, 17 }, { 0, 40 }, { 5, 60 } };
    memset(k.stage_map, 0xee, 4 * WORDS);
    for (uint32_t i = 0; i < MAXREC; i++) {
        k.stage_map[i * STRIDE_WORDS] = recs[i][0];
        k.stage_map[i * STRIDE_WORDS + 1] = recs[i][1];
    }
    static const struct {
        bool counted;
        uint32_t count;
    } cases[] = { { true, 0 }, { true, 1 }, { true, MAXREC }, { true, 9 }, { false, 0 } };
    float cpu[SIDE * SIDE];
    for (uint32_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        k.stage_map[COUNT_WORD] = cases[c].count;
        draw_records(&k, false, cases[c].counted);
        memcpy(cpu, k.back_map, sizeof cpu);
        memset(k.back_map, 0xff, sizeof cpu);
        draw_records(&k, true, cases[c].counted);
        /* What either path must draw: one hit per task of each drawn record. */
        uint32_t n = cases[c].counted ? (cases[c].count < MAXREC ? cases[c].count : MAXREC) : MAXREC;
        float want[SIDE * SIDE] = { 0 }, drawn = 0, tasks = 0;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t t = 0; t < recs[i][0]; t++) {
                want[recs[i][1] + t] += 1.0f;
                tasks += 1.0f;
            }
        for (uint32_t p = 0; p < SIDE * SIDE; p++)
            drawn += k.back_map[p];
        CHECK(drawn == tasks);
        static const float total[] = { 0, 3, 10, 10, 10 };
        CHECK(tasks == total[c]);
        for (uint32_t p = 0; p < SIDE * SIDE; p++) {
            if (k.back_map[p] != cpu[p] || cpu[p] != want[p])
                t_note("case %u pixel %u: device %g, cpu %g, want %g", c, p, k.back_map[p],
                       cpu[p], want[p]);
            CHECK(k.back_map[p] == cpu[p] && cpu[p] == want[p]);
        }
    }
    mrig_down(&k);
}
