/**
 * @file test_nvn_interlock_gpu.c
 * @brief A fragment program's ordered pixel lock on the host device, drawn both ways the runtime draws it: with
 * PixelInterlockOrderedEXT (where the device has fragmentShaderPixelInterlock), and by the fallback, one primitive per
 * render pass in primitive order with a full memory barrier between passes (nvn_interlock_prims, nvn_vk_barrier).
 * Overlapping rectangles, each two triangles, do an order-sensitive read-modify-write of a storage image
 * (v = v * 3 + id + 1, id the rectangle's number); both read-backs must equal, bit for bit, a CPU reference that
 * applies the rectangles in order. RELIFT_INTERLOCK_COST=1 also prints the draw time of each way for N triangles.
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/**
 * @brief lock.vert by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(location = 0) in vec2 pos;
 * layout(location = 1) in uint id;
 * layout(push_constant) uniform P { uint per_instance; float shift; } p;
 * layout(location = 0) flat out uint prim;
 * void main() { gl_Position = vec4(pos.x + p.shift * float(gl_InstanceIndex), pos.y, 0.0, 1.0); prim = id + p.per_instance * uint(gl_InstanceIndex); }
 */
static const uint32_t lock_vert_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000037, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x000b000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000012, 0x00000019,
    0x0000001f, 0x0000002c, 0x0000002e, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003,
    0x0000000b, 0x00000004, 0x00040047, 0x00000012, 0x0000001e, 0x00000000, 0x00030047, 0x00000017,
    0x00000002, 0x00050048, 0x00000017, 0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000017,
    0x00000001, 0x00000023, 0x00000004, 0x00040047, 0x0000001f, 0x0000000b, 0x0000002b, 0x00030047,
    0x0000002c, 0x0000000e, 0x00040047, 0x0000002c, 0x0000001e, 0x00000000, 0x00040047, 0x0000002e,
    0x0000001e, 0x00000001, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015, 0x00000008,
    0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a,
    0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a,
    0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003,
    0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000,
    0x00040017, 0x00000010, 0x00000006, 0x00000002, 0x00040020, 0x00000011, 0x00000001, 0x00000010,
    0x0004003b, 0x00000011, 0x00000012, 0x00000001, 0x0004002b, 0x00000008, 0x00000013, 0x00000000,
    0x00040020, 0x00000014, 0x00000001, 0x00000006, 0x0004001e, 0x00000017, 0x00000008, 0x00000006,
    0x00040020, 0x00000018, 0x00000009, 0x00000017, 0x0004003b, 0x00000018, 0x00000019, 0x00000009,
    0x0004002b, 0x0000000e, 0x0000001a, 0x00000001, 0x00040020, 0x0000001b, 0x00000009, 0x00000006,
    0x00040020, 0x0000001e, 0x00000001, 0x0000000e, 0x0004003b, 0x0000001e, 0x0000001f, 0x00000001,
    0x0004002b, 0x00000006, 0x00000026, 0x00000000, 0x0004002b, 0x00000006, 0x00000027, 0x3f800000,
    0x00040020, 0x00000029, 0x00000003, 0x00000007, 0x00040020, 0x0000002b, 0x00000003, 0x00000008,
    0x0004003b, 0x0000002b, 0x0000002c, 0x00000003, 0x00040020, 0x0000002d, 0x00000001, 0x00000008,
    0x0004003b, 0x0000002d, 0x0000002e, 0x00000001, 0x00040020, 0x00000030, 0x00000009, 0x00000008,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041,
    0x00000014, 0x00000015, 0x00000012, 0x00000013, 0x0004003d, 0x00000006, 0x00000016, 0x00000015,
    0x00050041, 0x0000001b, 0x0000001c, 0x00000019, 0x0000001a, 0x0004003d, 0x00000006, 0x0000001d,
    0x0000001c, 0x0004003d, 0x0000000e, 0x00000020, 0x0000001f, 0x0004006f, 0x00000006, 0x00000021,
    0x00000020, 0x00050085, 0x00000006, 0x00000022, 0x0000001d, 0x00000021, 0x00050081, 0x00000006,
    0x00000023, 0x00000016, 0x00000022, 0x00050041, 0x00000014, 0x00000024, 0x00000012, 0x00000009,
    0x0004003d, 0x00000006, 0x00000025, 0x00000024, 0x00070050, 0x00000007, 0x00000028, 0x00000023,
    0x00000025, 0x00000026, 0x00000027, 0x00050041, 0x00000029, 0x0000002a, 0x0000000d, 0x0000000f,
    0x0003003e, 0x0000002a, 0x00000028, 0x0004003d, 0x00000008, 0x0000002f, 0x0000002e, 0x00050041,
    0x00000030, 0x00000031, 0x00000019, 0x0000000f, 0x0004003d, 0x00000008, 0x00000032, 0x00000031,
    0x0004007c, 0x00000008, 0x00000034, 0x00000020, 0x00050084, 0x00000008, 0x00000035, 0x00000032,
    0x00000034, 0x00050080, 0x00000008, 0x00000036, 0x0000002f, 0x00000035, 0x0003003e, 0x0000002c,
    0x00000036, 0x000100fd, 0x00010038,
};

/**
 * @brief lock_on.frag by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * #extension GL_ARB_fragment_shader_interlock : require
 * layout(pixel_interlock_ordered) in;
 * layout(set = 0, binding = 0, r32ui) uniform coherent uimage2D img;
 * layout(location = 0) flat in uint prim;
 * void main() { ivec2 c = ivec2(gl_FragCoord.xy); beginInvocationInterlockARB(); uint v = imageLoad(img, c).x; imageStore(img, c, uvec4(v * 3u + prim + 1u)); endInvocationInterlockARB(); }
 */
static const uint32_t lock_on_frag_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000002a, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00001502, 0x000a000a, 0x5f565053, 0x5f545845, 0x67617266, 0x746e656d, 0x6168735f, 0x5f726564,
    0x65746e69, 0x636f6c72, 0x0000006b, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000004, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000d, 0x00000017, 0x00000024, 0x00030010, 0x00000004, 0x00000007, 0x00030010,
    0x00000004, 0x000014f6, 0x00040047, 0x0000000d, 0x0000000b, 0x0000000f, 0x00030047, 0x00000017,
    0x00000017, 0x00040047, 0x00000017, 0x00000021, 0x00000000, 0x00040047, 0x00000017, 0x00000022,
    0x00000000, 0x00030047, 0x00000024, 0x0000000e, 0x00040047, 0x00000024, 0x0000001e, 0x00000000,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000001, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00030016, 0x0000000a, 0x00000020,
    0x00040017, 0x0000000b, 0x0000000a, 0x00000004, 0x00040020, 0x0000000c, 0x00000001, 0x0000000b,
    0x0004003b, 0x0000000c, 0x0000000d, 0x00000001, 0x00040017, 0x0000000e, 0x0000000a, 0x00000002,
    0x00040015, 0x00000012, 0x00000020, 0x00000000, 0x00090019, 0x00000015, 0x00000012, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000021, 0x00040020, 0x00000016, 0x00000000,
    0x00000015, 0x0004003b, 0x00000016, 0x00000017, 0x00000000, 0x00040017, 0x0000001a, 0x00000012,
    0x00000004, 0x0004002b, 0x00000012, 0x00000021, 0x00000003, 0x00040020, 0x00000023, 0x00000001,
    0x00000012, 0x0004003b, 0x00000023, 0x00000024, 0x00000001, 0x0004002b, 0x00000012, 0x00000027,
    0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x0000000b, 0x0000000f, 0x0000000d, 0x0007004f, 0x0000000e, 0x00000010, 0x0000000f,
    0x0000000f, 0x00000000, 0x00000001, 0x0004006e, 0x00000007, 0x00000011, 0x00000010, 0x000114f4,
    0x0004003d, 0x00000015, 0x00000018, 0x00000017, 0x00060062, 0x0000001a, 0x0000001b, 0x00000018,
    0x00000011, 0x00002000, 0x00050051, 0x00000012, 0x0000001d, 0x0000001b, 0x00000000, 0x0004003d,
    0x00000015, 0x0000001e, 0x00000017, 0x00050084, 0x00000012, 0x00000022, 0x0000001d, 0x00000021,
    0x0004003d, 0x00000012, 0x00000025, 0x00000024, 0x00050080, 0x00000012, 0x00000026, 0x00000022,
    0x00000025, 0x00050080, 0x00000012, 0x00000028, 0x00000026, 0x00000027, 0x00070050, 0x0000001a,
    0x00000029, 0x00000028, 0x00000028, 0x00000028, 0x00000028, 0x00050063, 0x0000001e, 0x00000011,
    0x00000029, 0x00002000, 0x000114f5, 0x000100fd, 0x00010038,
};

/**
 * @brief lock_off.frag by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(set = 0, binding = 0, r32ui) uniform coherent uimage2D img;
 * layout(location = 0) flat in uint prim;
 * void main() { ivec2 c = ivec2(gl_FragCoord.xy); uint v = imageLoad(img, c).x; imageStore(img, c, uvec4(v * 3u + prim + 1u)); }
 */
static const uint32_t lock_off_frag_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000002a, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000017, 0x00000024,
    0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x0000000d, 0x0000000b, 0x0000000f, 0x00030047,
    0x00000017, 0x00000017, 0x00040047, 0x00000017, 0x00000021, 0x00000000, 0x00040047, 0x00000017,
    0x00000022, 0x00000000, 0x00030047, 0x00000024, 0x0000000e, 0x00040047, 0x00000024, 0x0000001e,
    0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000001, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00030016, 0x0000000a,
    0x00000020, 0x00040017, 0x0000000b, 0x0000000a, 0x00000004, 0x00040020, 0x0000000c, 0x00000001,
    0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000001, 0x00040017, 0x0000000e, 0x0000000a,
    0x00000002, 0x00040015, 0x00000012, 0x00000020, 0x00000000, 0x00090019, 0x00000015, 0x00000012,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000021, 0x00040020, 0x00000016,
    0x00000000, 0x00000015, 0x0004003b, 0x00000016, 0x00000017, 0x00000000, 0x00040017, 0x0000001a,
    0x00000012, 0x00000004, 0x0004002b, 0x00000012, 0x00000021, 0x00000003, 0x00040020, 0x00000023,
    0x00000001, 0x00000012, 0x0004003b, 0x00000023, 0x00000024, 0x00000001, 0x0004002b, 0x00000012,
    0x00000027, 0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x0000000b, 0x0000000f, 0x0000000d, 0x0007004f, 0x0000000e, 0x00000010,
    0x0000000f, 0x0000000f, 0x00000000, 0x00000001, 0x0004006e, 0x00000007, 0x00000011, 0x00000010,
    0x0004003d, 0x00000015, 0x00000018, 0x00000017, 0x00060062, 0x0000001a, 0x0000001b, 0x00000018,
    0x00000011, 0x00002000, 0x00050051, 0x00000012, 0x0000001d, 0x0000001b, 0x00000000, 0x0004003d,
    0x00000015, 0x0000001e, 0x00000017, 0x00050084, 0x00000012, 0x00000022, 0x0000001d, 0x00000021,
    0x0004003d, 0x00000012, 0x00000025, 0x00000024, 0x00050080, 0x00000012, 0x00000026, 0x00000022,
    0x00000025, 0x00050080, 0x00000012, 0x00000028, 0x00000026, 0x00000027, 0x00070050, 0x0000001a,
    0x00000029, 0x00000028, 0x00000028, 0x00000028, 0x00000028, 0x00050063, 0x0000001e, 0x00000011,
    0x00000029, 0x00002000, 0x000100fd, 0x00010038,
};

#define SIDE 64u
#define MAX_RECTS 2048u
#define MAX_INSTANCES 2u

/** @brief A vertex: clip-space position and the number of the rectangle it belongs to. */
typedef struct lvtx {
    float x, y;
    uint32_t id;
} lvtx;

/** @brief A pixel-aligned rectangle: its first and one-past-last columns and rows. */
typedef struct rect {
    uint32_t x0, y0, x1, y1;
} rect;

typedef struct lrig {
    VkImage img;
    VkDeviceMemory img_mem, buf_mem;
    VkImageView view;
    VkBuffer buf;
    uint8_t *map;
    VkDescriptorSetLayout dsl;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VkShaderModule vs, fs_on, fs_off;
    VkPipeline on, off;
} lrig;

#define PIX_BYTES (SIDE * SIDE * 4u)
#define VTX_AT PIX_BYTES
#define VTX_BYTES (6u * MAX_RECTS * sizeof(lvtx))
#define IDX_AT (VTX_AT + VTX_BYTES)
#define BUF_BYTES (IDX_AT + 4u * 6u * MAX_RECTS)

static VkShaderModule lmodule(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code };
    VkShaderModule m = NULL;
    VK(vkCreateShaderModule)(g.dev, &ci, NULL, &m);
    return m;
}

static VkPipeline lpipeline(lrig *k, VkShaderModule fs)
{
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = k->vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = "main" },
    };
    VkVertexInputBindingDescription bd = { 0, sizeof(lvtx), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription ad[2] = { { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R32_UINT, 8 } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                .vertexBindingDescriptionCount = 1,
                                                .pVertexBindingDescriptions = &bd,
                                                .vertexAttributeDescriptionCount = 2,
                                                .pVertexAttributeDescriptions = ad };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, SIDE, SIDE, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { SIDE, SIDE } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .pViewports = &vp, .scissorCount = 1,
                                              .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                  .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendStateCreateInfo cbs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    VkGraphicsPipelineCreateInfo gpi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                         .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                         .pInputAssemblyState = &ia, .pViewportState = &vps,
                                         .pRasterizationState = &rs, .pMultisampleState = &ms,
                                         .pColorBlendState = &cbs, .layout = k->layout };
    VkPipeline p = NULL;
    if (VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &gpi, NULL, &p) != VK_SUCCESS)
        return NULL;
    return p;
}

static bool lrig_up(lrig *k)
{
    memset(k, 0, sizeof *k);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                              .format = VK_FORMAT_R32_UINT, .extent = { SIDE, SIDE, 1 }, .mipLevels = 1,
                              .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                              .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT };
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
                                  .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32_UINT,
                                  .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &k->view) != VK_SUCCESS)
        return false;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = BUF_BYTES,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &k->buf) != VK_SUCCESS)
        return false;
    VK(vkGetBufferMemoryRequirements)(g.dev, k->buf, &req);
    VkMemoryAllocateInfo bai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits,
                                                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    if (VK(vkAllocateMemory)(g.dev, &bai, NULL, &k->buf_mem) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, k->buf, k->buf_mem, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, k->buf_mem, 0, BUF_BYTES, 0, (void **)&k->map) != VK_SUCCESS)
        return false;
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1, .pBindings = &b };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &dli, NULL, &k->dsl) != VK_SUCCESS)
        return false;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                       .poolSizeCount = 1, .pPoolSizes = &ps };
    if (VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &k->pool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = k->pool, .descriptorSetCount = 1, .pSetLayouts = &k->dsl };
    if (VK(vkAllocateDescriptorSets)(g.dev, &dai, &k->set) != VK_SUCCESS)
        return false;
    VkDescriptorImageInfo dii = { NULL, k->view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = k->set, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dii };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                       .pSetLayouts = &k->dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &k->layout) != VK_SUCCESS)
        return false;
    k->vs = lmodule(lock_vert_spv, sizeof lock_vert_spv);
    k->fs_off = lmodule(lock_off_frag_spv, sizeof lock_off_frag_spv);
    k->off = k->vs && k->fs_off ? lpipeline(k, k->fs_off) : NULL;
    if (g.pixel_interlock) {
        k->fs_on = lmodule(lock_on_frag_spv, sizeof lock_on_frag_spv);
        k->on = k->fs_on ? lpipeline(k, k->fs_on) : NULL;
    }
    return k->off && (!g.pixel_interlock || k->on);
}

static void lrig_down(lrig *k)
{
    VK(vkDestroyPipeline)(g.dev, k->on, NULL);
    VK(vkDestroyPipeline)(g.dev, k->off, NULL);
    VK(vkDestroyShaderModule)(g.dev, k->vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, k->fs_on, NULL);
    VK(vkDestroyShaderModule)(g.dev, k->fs_off, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, k->layout, NULL);
    VK(vkDestroyDescriptorPool)(g.dev, k->pool, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, k->dsl, NULL);
    VK(vkDestroyImageView)(g.dev, k->view, NULL);
    VK(vkDestroyImage)(g.dev, k->img, NULL);
    VK(vkFreeMemory)(g.dev, k->img_mem, NULL);
    VK(vkDestroyBuffer)(g.dev, k->buf, NULL);
    VK(vkFreeMemory)(g.dev, k->buf_mem, NULL);
}

/** @brief A scene: rectangles in draw order, drawn indexed or not, instanced, with the shift between instances. */
typedef struct scene {
    const rect *r;
    uint32_t n, instances, shift;
    bool indexed;
} scene;

static float clip_of(uint32_t px) { return -1.0f + 2.0f * (float)px / (float)SIDE; }

/**
 * @brief Writes the scene's vertices (each rectangle two triangles of its own six vertices, stored in reverse
 * rectangle order when indexed so the indices are not the identity) and, when indexed, its indices; returns the
 * vertex or index count of the draw.
 */
static uint32_t fill(lrig *k, const scene *s)
{
    lvtx *v = (lvtx *)(k->map + VTX_AT);
    uint32_t *idx = (uint32_t *)(k->map + IDX_AT);
    for (uint32_t i = 0; i < s->n; i++) {
        const rect *q = &s->r[i];
        float x0 = clip_of(q->x0), x1 = clip_of(q->x1), y0 = clip_of(q->y0), y1 = clip_of(q->y1);
        lvtx six[6] = { { x0, y0, i }, { x1, y0, i }, { x1, y1, i }, { x0, y0, i }, { x1, y1, i }, { x0, y1, i } };
        uint32_t at = s->indexed ? 6u * (s->n - 1u - i) : 6u * i;
        memcpy(v + at, six, sizeof six);
        for (uint32_t c = 0; s->indexed && c < 6; c++)
            idx[6u * i + c] = at + c;
    }
    return 6u * s->n;
}

/** @brief The CPU reference: each instance's rectangles in order, each pixel inside one taking v = v * 3 + id + 1. */
static void reference(const scene *s, uint32_t *out)
{
    memset(out, 0, PIX_BYTES);
    for (uint32_t in = 0; in < s->instances; in++)
        for (uint32_t i = 0; i < s->n; i++) {
            const rect *q = &s->r[i];
            uint32_t id = i + in * s->n, sx = in * s->shift;
            for (uint32_t y = q->y0; y < q->y1; y++)
                for (uint32_t x = q->x0 + sx; x < q->x1 + sx && x < SIDE; x++)
                    out[y * SIDE + x] = out[y * SIDE + x] * 3u + id + 1u;
        }
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/**
 * @brief Draws the scene with the interlock pipeline in one draw (fallback false) or as the runtime's fallback does
 * (one primitive per render pass, nvn_interlock_prims' order for indexed draws, a full barrier between passes), reads
 * the image back into out and gives the time from submit to the fence in ms.
 */
static bool lrender(lrig *k, const scene *s, bool fallback, uint32_t *out, double *ms)
{
    uint32_t count = fill(k, s);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkCommandBuffer cb;
    if (VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &cbi);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = k->img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    VkClearColorValue zero = { .uint32 = { 0, 0, 0, 0 } };
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VK(vkCmdClearColorImage)(cb, k->img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    nvn_vk_command_note();
    nvn_vk_barrier(cb);
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                           .layerCount = 1 };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, fallback ? k->off : k->on);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, k->layout, 0, 1, &k->set, 0, NULL);
    struct {
        uint32_t per_instance;
        float shift;
    } pc = { s->n, 2.0f * (float)s->shift / (float)SIDE };
    VK(vkCmdPushConstants)(cb, k->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);
    VkDeviceSize vo = VTX_AT;
    VK(vkCmdBindVertexBuffers)(cb, 0, 1, &k->buf, &vo);
    uint32_t *tuples = NULL;
    if (s->indexed)
        VK(vkCmdBindIndexBuffer)(cb, k->buf, IDX_AT, VK_INDEX_TYPE_UINT32);
    if (!fallback) {
        if (s->indexed)
            VK(vkCmdDrawIndexed)(cb, count, s->instances, 0, 0, 0);
        else
            VK(vkCmdDraw)(cb, count, s->instances, 0, 0);
    } else {
        uint32_t prims = count / 3;
        if (s->indexed) {
            tuples = malloc(4u * 3u * (count + 1u));
            if (!tuples)
                return false;
            prims = nvn_interlock_prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, k->map + IDX_AT, 2, 0, count, false, 0,
                                        false, tuples);
            if (prims != count / 3 || memcmp(tuples, k->map + IDX_AT, 4u * count))
                return false;
        }
        bool any = false;
        for (uint32_t in = 0; in < s->instances; in++)
            for (uint32_t p = 0; p < prims; p++) {
                if (any) {
                    VK(vkCmdEndRendering)(cb);
                    nvn_vk_command_note();
                    nvn_vk_barrier(cb);
                    VK(vkCmdBeginRendering)(cb, &ri);
                }
                any = true;
                if (s->indexed)
                    VK(vkCmdDrawIndexed)(cb, 3, 1, 3 * p, 0, in);
                else
                    VK(vkCmdDraw)(cb, 3, 1, 3 * p, in);
            }
    }
    VK(vkCmdEndRendering)(cb);
    nvn_vk_command_note();
    nvn_vk_barrier(cb);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { SIDE, SIDE, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, k->img, VK_IMAGE_LAYOUT_GENERAL, k->buf, 1, &bic);
    nvn_vk_command_note();
    nvn_vk_barrier(cb);
    VK(vkEndCommandBuffer)(cb);
    free(tuples);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    double t0 = now_ms();
    bool ok = VK(vkQueueSubmit)(g.queue, 1, &si, g.fence) == VK_SUCCESS &&
              VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 60000000000ull) == VK_SUCCESS;
    *ms = now_ms() - t0;
    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    memcpy(out, k->map, PIX_BYTES);
    return ok;
}

/** @brief n rectangles from a fixed pseudo-random sequence, most of them overlapping the centre. */
static void rects(rect *r, uint32_t n, uint32_t seed)
{
    uint32_t x = seed;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v[4];
        for (uint32_t c = 0; c < 4; c++) {
            x = x * 1664525u + 1013904223u;
            v[c] = (x >> 8) % (SIDE / 2);
        }
        r[i] = (rect){ v[0] / 2, v[1] / 2, SIDE / 2 + v[2], SIDE / 2 + v[3] };
    }
}

static uint32_t differing(const uint32_t *a, const uint32_t *b)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        n += a[i] != b[i];
    return n;
}

TEST(nvn_interlock_fallback_and_interlock_match_the_ordered_reference)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static lrig k;
    static rect r[MAX_RECTS];
    static uint32_t want[SIDE * SIDE], got[SIDE * SIDE];
    CHECK(lrig_up(&k));
    rects(r, 96, 7);
    const scene scenes[] = { { r, 96, 1, 0, false }, { r, 64, 2, 5, true } };
    for (uint32_t i = 0; i < sizeof scenes / sizeof scenes[0]; i++) {
        reference(&scenes[i], want);
        uint32_t layered = 0;
        for (uint32_t p = 0; p < SIDE * SIDE; p++)
            layered += want[p] > 3u * 96u;
        CHECK(layered > SIDE * SIDE / 8);
        double ms;
        CHECK(lrender(&k, &scenes[i], true, got, &ms));
        CHECK_EQ(differing(got, want), 0u);
        if (k.on) {
            CHECK(lrender(&k, &scenes[i], false, got, &ms));
            CHECK_EQ(differing(got, want), 0u);
        }
    }
    if (getenv("RELIFT_INTERLOCK_COST")) {
        t_note("interlock cost on %s (pixel interlock %s):", g.name, g.pixel_interlock ? "on" : "off");
        for (uint32_t n = 16; n <= MAX_RECTS; n *= 4) {
            rects(r, n, 11);
            scene s = { r, n, 1, 0, false };
            double best[2] = { 1e9, 1e9 };
            for (uint32_t run = 0; run < 5; run++)
                for (uint32_t way = 0; way < 2; way++) {
                    double ms;
                    if (way == 0 && !k.on)
                        continue;
                    CHECK(lrender(&k, &s, way == 1, got, &ms));
                    if (ms < best[way])
                        best[way] = ms;
                }
            t_note("  %u triangles: interlock %.3f ms, fallback %.3f ms (best of 5, submit to fence)",
                    2u * n, k.on ? best[0] : 0.0, best[1]);
        }
    }
    lrig_down(&k);
}
