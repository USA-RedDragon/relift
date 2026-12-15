/**
 * @file test_nvn_xfb_draw.c
 * @brief A DrawTransformFeedback's vertex count on the host device: points captured with transform feedback (nvn's
 * nvn_xfb_draw_begin/end, the queue's counter buffer) are drawn again by the byte count, once with the count read on the
 * CPU (vkCmdDraw over counter / stride, the path before the device counted) and once with vkCmdDrawIndirectByteCountEXT
 * (g.draw_indirect_byte_count, the path nvn_xfb.c's draw_auto records when Begin wrote the stride on the device). Each
 * point lands on its own pixel of a 64 by 1 target, so the pixels drawn are the vertices drawn. Two strides, two
 * captured counts and a Resume from a count already in the counter buffer (a vertex offset) must each give captured
 * plus preloaded vertices; a draw with the wrong stride must not (the test sees the stride).
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 64u

/* VK_EXT_transform_feedback's flags, which the layer's own header lacks */
#define XFB_BUFFER_BIT 0x800u
#define XFB_COUNTER_BUFFER_BIT 0x1000u
#define XFB_STAGE_BIT 0x1000000u
#define XFB_COUNTER_WRITE 0x8000000u

/* cap16/cap32.vert: `glslc -O --target-env=vulkan1.3 -mfmt=num`; point i at pixel i of a 64 wide target, captured as a
 * vec4 into buffer 0 with xfb_stride 16 or 32 (the position again): void main() { float x = (float(gl_VertexIndex) + 0.5)
 * / 64.0 * 2.0 - 1.0; gl_Position = vec4(x, 0, 0, 1); gl_PointSize = 1.0; cap = gl_Position; }. cap_frag_spv: o = vec4(1). */
static const uint32_t cap16_vert_spv[] = {
    0x07230203,0x00010600,0x000d000b,0x0000002b,
    0x00000000,0x00020011,0x00000001,0x00020011,
    0x00000035,0x0006000b,0x00000001,0x4c534c47,
    0x6474732e,0x3035342e,0x00000000,0x0003000e,
    0x00000000,0x00000001,0x0008000f,0x00000000,
    0x00000004,0x6e69616d,0x00000000,0x0000000b,
    0x0000001c,0x00000026,0x00030010,0x00000004,
    0x0000000b,0x00040047,0x0000000b,0x0000000b,
    0x0000002a,0x00030047,0x0000001a,0x00000002,
    0x00050048,0x0000001a,0x00000000,0x0000000b,
    0x00000000,0x00050048,0x0000001a,0x00000001,
    0x0000000b,0x00000001,0x00050048,0x0000001a,
    0x00000002,0x0000000b,0x00000003,0x00050048,
    0x0000001a,0x00000003,0x0000000b,0x00000004,
    0x00040047,0x0000001c,0x00000024,0x00000000,
    0x00040047,0x0000001c,0x00000025,0x00000010,
    0x00040047,0x00000026,0x0000001e,0x00000000,
    0x00040047,0x00000026,0x00000023,0x00000000,
    0x00040047,0x00000026,0x00000024,0x00000000,
    0x00040047,0x00000026,0x00000025,0x00000010,
    0x00020013,0x00000002,0x00030021,0x00000003,
    0x00000002,0x00030016,0x00000006,0x00000020,
    0x00040015,0x00000009,0x00000020,0x00000001,
    0x00040020,0x0000000a,0x00000001,0x00000009,
    0x0004003b,0x0000000a,0x0000000b,0x00000001,
    0x0004002b,0x00000006,0x0000000e,0x3f000000,
    0x0004002b,0x00000006,0x00000014,0x3f800000,
    0x00040017,0x00000016,0x00000006,0x00000004,
    0x00040015,0x00000017,0x00000020,0x00000000,
    0x0004002b,0x00000017,0x00000018,0x00000001,
    0x0004001c,0x00000019,0x00000006,0x00000018,
    0x0006001e,0x0000001a,0x00000016,0x00000006,
    0x00000019,0x00000019,0x00040020,0x0000001b,
    0x00000003,0x0000001a,0x0004003b,0x0000001b,
    0x0000001c,0x00000003,0x0004002b,0x00000009,
    0x0000001d,0x00000000,0x0004002b,0x00000006,
    0x0000001f,0x00000000,0x00040020,0x00000021,
    0x00000003,0x00000016,0x0004002b,0x00000009,
    0x00000023,0x00000001,0x00040020,0x00000024,
    0x00000003,0x00000006,0x0004003b,0x00000021,
    0x00000026,0x00000003,0x0004002b,0x00000006,
    0x0000002a,0x3d000000,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,
    0x00000005,0x0004003d,0x00000009,0x0000000c,
    0x0000000b,0x0004006f,0x00000006,0x0000000d,
    0x0000000c,0x00050081,0x00000006,0x0000000f,
    0x0000000d,0x0000000e,0x00050085,0x00000006,
    0x00000013,0x0000000f,0x0000002a,0x00050083,
    0x00000006,0x00000015,0x00000013,0x00000014,
    0x00070050,0x00000016,0x00000020,0x00000015,
    0x0000001f,0x0000001f,0x00000014,0x00050041,
    0x00000021,0x00000022,0x0000001c,0x0000001d,
    0x0003003e,0x00000022,0x00000020,0x00050041,
    0x00000024,0x00000025,0x0000001c,0x00000023,
    0x0003003e,0x00000025,0x00000014,0x0004003d,
    0x00000016,0x00000028,0x00000022,0x0003003e,
    0x00000026,0x00000028,0x000100fd,0x00010038
};

static const uint32_t cap32_vert_spv[] = {
    0x07230203,0x00010600,0x000d000b,0x0000002b,
    0x00000000,0x00020011,0x00000001,0x00020011,
    0x00000035,0x0006000b,0x00000001,0x4c534c47,
    0x6474732e,0x3035342e,0x00000000,0x0003000e,
    0x00000000,0x00000001,0x0008000f,0x00000000,
    0x00000004,0x6e69616d,0x00000000,0x0000000b,
    0x0000001c,0x00000026,0x00030010,0x00000004,
    0x0000000b,0x00040047,0x0000000b,0x0000000b,
    0x0000002a,0x00030047,0x0000001a,0x00000002,
    0x00050048,0x0000001a,0x00000000,0x0000000b,
    0x00000000,0x00050048,0x0000001a,0x00000001,
    0x0000000b,0x00000001,0x00050048,0x0000001a,
    0x00000002,0x0000000b,0x00000003,0x00050048,
    0x0000001a,0x00000003,0x0000000b,0x00000004,
    0x00040047,0x0000001c,0x00000024,0x00000000,
    0x00040047,0x0000001c,0x00000025,0x00000020,
    0x00040047,0x00000026,0x0000001e,0x00000000,
    0x00040047,0x00000026,0x00000023,0x00000000,
    0x00040047,0x00000026,0x00000024,0x00000000,
    0x00040047,0x00000026,0x00000025,0x00000020,
    0x00020013,0x00000002,0x00030021,0x00000003,
    0x00000002,0x00030016,0x00000006,0x00000020,
    0x00040015,0x00000009,0x00000020,0x00000001,
    0x00040020,0x0000000a,0x00000001,0x00000009,
    0x0004003b,0x0000000a,0x0000000b,0x00000001,
    0x0004002b,0x00000006,0x0000000e,0x3f000000,
    0x0004002b,0x00000006,0x00000014,0x3f800000,
    0x00040017,0x00000016,0x00000006,0x00000004,
    0x00040015,0x00000017,0x00000020,0x00000000,
    0x0004002b,0x00000017,0x00000018,0x00000001,
    0x0004001c,0x00000019,0x00000006,0x00000018,
    0x0006001e,0x0000001a,0x00000016,0x00000006,
    0x00000019,0x00000019,0x00040020,0x0000001b,
    0x00000003,0x0000001a,0x0004003b,0x0000001b,
    0x0000001c,0x00000003,0x0004002b,0x00000009,
    0x0000001d,0x00000000,0x0004002b,0x00000006,
    0x0000001f,0x00000000,0x00040020,0x00000021,
    0x00000003,0x00000016,0x0004002b,0x00000009,
    0x00000023,0x00000001,0x00040020,0x00000024,
    0x00000003,0x00000006,0x0004003b,0x00000021,
    0x00000026,0x00000003,0x0004002b,0x00000006,
    0x0000002a,0x3d000000,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,
    0x00000005,0x0004003d,0x00000009,0x0000000c,
    0x0000000b,0x0004006f,0x00000006,0x0000000d,
    0x0000000c,0x00050081,0x00000006,0x0000000f,
    0x0000000d,0x0000000e,0x00050085,0x00000006,
    0x00000013,0x0000000f,0x0000002a,0x00050083,
    0x00000006,0x00000015,0x00000013,0x00000014,
    0x00070050,0x00000016,0x00000020,0x00000015,
    0x0000001f,0x0000001f,0x00000014,0x00050041,
    0x00000021,0x00000022,0x0000001c,0x0000001d,
    0x0003003e,0x00000022,0x00000020,0x00050041,
    0x00000024,0x00000025,0x0000001c,0x00000023,
    0x0003003e,0x00000025,0x00000014,0x0004003d,
    0x00000016,0x00000028,0x00000022,0x0003003e,
    0x00000026,0x00000028,0x000100fd,0x00010038
};

static const uint32_t white_frag_spv[] = {
    0x07230203,0x00010600,0x000d000b,0x0000000c,
    0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,
    0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0006000f,0x00000004,0x00000004,0x6e69616d,
    0x00000000,0x00000009,0x00030010,0x00000004,
    0x00000007,0x00040047,0x00000009,0x0000001e,
    0x00000000,0x00020013,0x00000002,0x00030021,
    0x00000003,0x00000002,0x00030016,0x00000006,
    0x00000020,0x00040017,0x00000007,0x00000006,
    0x00000004,0x00040020,0x00000008,0x00000003,
    0x00000007,0x0004003b,0x00000008,0x00000009,
    0x00000003,0x0004002b,0x00000006,0x0000000a,
    0x3f800000,0x0007002c,0x00000007,0x0000000b,
    0x0000000a,0x0000000a,0x0000000a,0x0000000a,
    0x00050036,0x00000002,0x00000004,0x00000000,
    0x00000003,0x000200f8,0x00000005,0x0003003e,
    0x00000009,0x0000000b,0x000100fd,0x00010038
};

typedef struct rig {
    VkImage img;
    VkDeviceMemory img_mem;
    VkImageView view;
    VkBuffer xfb, counter, out;
    VkDeviceMemory xfb_mem, counter_mem, out_mem;
    uint8_t *out_map;
    uint32_t *counter_map;
    VkPipelineLayout pl;
    VkPipeline capture[2], draw[2];
} rig;

static VkDeviceMemory mem_for(VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits, want) };
    VkDeviceMemory m = NULL;
    return VK(vkAllocateMemory)(g.dev, &mai, NULL, &m) == VK_SUCCESS ? m : NULL;
}

static bool buffer_up(VkBuffer *b, VkDeviceMemory *m, VkDeviceSize size, VkBufferUsageFlags usage, void **map)
{
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    VkMemoryRequirements req;
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, b) != VK_SUCCESS)
        return false;
    VK(vkGetBufferMemoryRequirements)(g.dev, *b, &req);
    *m = mem_for(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    return *m && VK(vkBindBufferMemory)(g.dev, *b, *m, 0) == VK_SUCCESS &&
           (!map || VK(vkMapMemory)(g.dev, *m, 0, size, 0, map) == VK_SUCCESS);
}

static VkPipeline pipe_of(VkPipelineLayout pl, const uint32_t *vs_code, size_t vs_size, bool discard)
{
    VkShaderModuleCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = vs_size,
                                    .pCode = vs_code };
    VkShaderModuleCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof white_frag_spv, .pCode = white_frag_spv };
    VkShaderModule vm = NULL, fm = NULL;
    if (VK(vkCreateShaderModule)(g.dev, &vi, NULL, &vm) != VK_SUCCESS ||
        VK(vkCreateShaderModule)(g.dev, &fi, NULL, &fm) != VK_SUCCESS)
        return NULL;
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fm, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vin = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST };
    VkViewport vp = { 0, 0, W, 1, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { W, 1 } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .rasterizerDiscardEnable = discard, .polygonMode = VK_POLYGON_MODE_FILL,
                                                  .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkFormat f = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &f };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = st, .pVertexInputState = &vin,
                                        .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
                                        .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = pl };
    VkPipeline p = NULL;
    VkResult vr = VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &p);
    VK(vkDestroyShaderModule)(g.dev, vm, NULL);
    VK(vkDestroyShaderModule)(g.dev, fm, NULL);
    return vr == VK_SUCCESS ? p : NULL;
}

static bool rig_up(rig *k)
{
    memset(k, 0, sizeof *k);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                              .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { W, 1, 1 }, .mipLevels = 1, .arrayLayers = 1,
                              .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                              .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkMemoryRequirements req;
    if (VK(vkCreateImage)(g.dev, &ici, NULL, &k->img) != VK_SUCCESS)
        return false;
    VK(vkGetImageMemoryRequirements)(g.dev, k->img, &req);
    k->img_mem = mem_for(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!k->img_mem || VK(vkBindImageMemory)(g.dev, k->img, k->img_mem, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = k->img,
                                  .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                  .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &k->view) != VK_SUCCESS)
        return false;
    void *map;
    if (!buffer_up(&k->xfb, &k->xfb_mem, 4096, XFB_BUFFER_BIT, NULL) ||
        !buffer_up(&k->counter, &k->counter_mem, 256,
                   XFB_COUNTER_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                   &map))
        return false;
    k->counter_map = map;
    if (!buffer_up(&k->out, &k->out_mem, W * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &map))
        return false;
    k->out_map = map;
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &k->pl) != VK_SUCCESS)
        return false;
    k->capture[0] = pipe_of(k->pl, cap16_vert_spv, sizeof cap16_vert_spv, true);
    k->capture[1] = pipe_of(k->pl, cap32_vert_spv, sizeof cap32_vert_spv, true);
    k->draw[0] = pipe_of(k->pl, cap16_vert_spv, sizeof cap16_vert_spv, false);
    k->draw[1] = pipe_of(k->pl, cap32_vert_spv, sizeof cap32_vert_spv, false);
    return k->capture[0] && k->capture[1] && k->draw[0] && k->draw[1];
}

static void rig_down(rig *k)
{
    for (int i = 0; i < 2; i++) {
        VK(vkDestroyPipeline)(g.dev, k->capture[i], NULL);
        VK(vkDestroyPipeline)(g.dev, k->draw[i], NULL);
    }
    VK(vkDestroyPipelineLayout)(g.dev, k->pl, NULL);
    VK(vkDestroyBuffer)(g.dev, k->xfb, NULL);
    VK(vkFreeMemory)(g.dev, k->xfb_mem, NULL);
    VK(vkDestroyBuffer)(g.dev, k->counter, NULL);
    VK(vkFreeMemory)(g.dev, k->counter_mem, NULL);
    VK(vkDestroyBuffer)(g.dev, k->out, NULL);
    VK(vkFreeMemory)(g.dev, k->out_mem, NULL);
    VK(vkDestroyImageView)(g.dev, k->view, NULL);
    VK(vkDestroyImage)(g.dev, k->img, NULL);
    VK(vkFreeMemory)(g.dev, k->img_mem, NULL);
}

static void begin_rendering(VkCommandBuffer cb, const rig *k, VkAttachmentLoadOp load)
{
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = k->view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = load,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, 1 } },
                           .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
    VK(vkCmdBeginRendering)(cb, &ri);
}

/** @brief Submits cb and waits; false when the device failed (the checks of a helper that returns a value). */
static bool submit_wait(VkCommandBuffer cb)
{
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    return VK(vkQueueSubmit)(g.queue, 1, &si, g.fence) == VK_SUCCESS &&
           VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
}

/**
 * @brief Captures n points with the pipeline of the stride's size into buffer 0, starting the counter at preload bytes
 * (a Resume: the draw then covers preload / stride more vertices), then draws them again by the byte count with
 * draw_stride as the stride the draw divides by: on the device (vkCmdDrawIndirectByteCountEXT) or, when device is
 * false, by a count the CPU read from the counter buffer after the capture was submitted. Returns the pixels drawn.
 */
static uint32_t run(rig *k, uint32_t stride_idx, uint32_t n, uint32_t preload, uint32_t draw_stride, bool device)
{
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb;
    if (VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb) != VK_SUCCESS)
        return UINT32_MAX;
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &cbi);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = k->img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    VK(vkCmdFillBuffer)(cb, k->counter, 0, 16, preload);
    nvn_vk_barrier(cb);
    nvn_xfb_draw x;
    memset(&x, 0, sizeof x);
    x.n = 1;
    x.buf[0] = k->xfb;
    x.size[0] = 4096;
    x.counters = k->counter;
    begin_rendering(cb, k, VK_ATTACHMENT_LOAD_OP_CLEAR);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, k->capture[stride_idx]);
    nvn_xfb_draw_begin(cb, &x);
    VK(vkCmdDraw)(cb, n, 1, 0, 0);
    nvn_xfb_draw_end(cb, &x);
    VK(vkCmdEndRendering)(cb);
    /* the counter the capture wrote is read by the draw: transform feedback counter write to indirect command read */
    VkBufferMemoryBarrier bb = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                                 .srcAccessMask = XFB_COUNTER_WRITE,
                                 .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT,
                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = k->counter,
                                 .size = VK_WHOLE_SIZE };
    VK(vkCmdPipelineBarrier)(cb, XFB_STAGE_BIT,
                             VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &bb, 0, NULL);
    uint32_t count = 0;
    if (!device) {
        VK(vkEndCommandBuffer)(cb);
        if (!submit_wait(cb)) /* the wait the CPU path makes (nvn_draw_indirect_settle) */
            return UINT32_MAX;
        count = k->counter_map[0] / draw_stride;
        VK(vkResetCommandBuffer)(cb, 0);
        VK(vkBeginCommandBuffer)(cb, &cbi);
    }
    begin_rendering(cb, k, VK_ATTACHMENT_LOAD_OP_CLEAR);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, k->draw[stride_idx]);
    if (device)
        g.draw_indirect_byte_count(cb, 1, 0, k->counter, 0, 0, draw_stride);
    else
        VK(vkCmdDraw)(cb, count, 1, 0, 0);
    VK(vkCmdEndRendering)(cb);
    nvn_vk_barrier(cb);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, 1, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, k->img, VK_IMAGE_LAYOUT_GENERAL, k->out, 1, &bic);
    nvn_vk_barrier(cb);
    VK(vkEndCommandBuffer)(cb);
    bool done = submit_wait(cb);
    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    if (!done)
        return UINT32_MAX;
    uint32_t px = 0;
    for (uint32_t i = 0; i < W; i++)
        px += k->out_map[4 * i] != 0;
    return px;
}

/** @brief Whether the host device has what the test draws with; *required says it must (RELIFT_VK_REQUIRE). */
static bool device_has(bool *required)
{
    bool up = nvn_vk_ready();
    *required = getenv("RELIFT_VK_REQUIRE") != NULL;
    return up && g.transform_feedback && g.xfb_draw_stride_limit >= 32;
}

TEST(nvn_xfb_draw_by_byte_count_draws_the_vertices_captured_at_each_stride)
{
    bool required;
    bool has = device_has(&required);
    CHECK(has || !required);
    if (!has) {
        printf("  skipped: no host Vulkan device with transform feedback and vkCmdDrawIndirectByteCountEXT\n");
        return;
    }
    static rig k;
    CHECK(rig_up(&k));
    static const struct { uint32_t stride_idx, n, preload; } cases[] = {
        { 0, 5, 0 }, { 1, 5, 0 }, { 0, 11, 0 }, { 1, 11, 0 },
        /* a Resume from a byte count already in the counter buffer: 3 vertices before the capture */
        { 0, 7, 3 * 16 }, { 1, 7, 3 * 32 },
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint32_t stride = 16u << cases[i].stride_idx, want = cases[i].n + cases[i].preload / stride;
        CHECK_EQ(run(&k, cases[i].stride_idx, cases[i].n, cases[i].preload, stride, false), want);
        CHECK_EQ(run(&k, cases[i].stride_idx, cases[i].n, cases[i].preload, stride, true), want);
    }
    rig_down(&k);
}

/** The check above sees the stride: a draw that divides by another stride gives another count. */
TEST(nvn_xfb_draw_by_byte_count_gives_another_count_for_another_stride)
{
    bool required;
    bool has = device_has(&required);
    CHECK(has || !required);
    if (!has) {
        printf("  skipped: no host Vulkan device with transform feedback and vkCmdDrawIndirectByteCountEXT\n");
        return;
    }
    static rig k;
    CHECK(rig_up(&k));
    CHECK_EQ(run(&k, 1, 8, 0, 16, true), 16u); /* 8 vertices of 32 bytes, divided by 16: 16 */
    CHECK_EQ(run(&k, 0, 8, 0, 32, true), 4u);  /* 8 vertices of 16 bytes, divided by 32: 4 */
    CHECK_EQ(run(&k, 1, 8, 0, 16, false), 16u);
    CHECK_EQ(run(&k, 0, 8, 0, 32, false), 4u);
    rig_down(&k);
}
