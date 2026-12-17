/**
 * @file test_nvn_prim_gpu.c
 * @brief The host draws of line loops, quads, quad strips and polygons (nvn_prim_expand) on the host device: each
 * covers the pixels its reference draw does (a triangle fan, triangles, a triangle strip, a line strip) and takes its
 * flat color from the vertex the GL rules name, in either host provoking slot, with the winding culling sees kept.
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <math.h>
#include <string.h>

/**
 * @brief prim.vert by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(location = 0) in vec2 pos;
 * layout(location = 1) in vec4 color;
 * layout(location = 0) flat out vec4 flat_color;
 * layout(location = 1) out vec4 smooth_color;
 * void main() { gl_Position = vec4(pos, 0.0, 1.0); flat_color = color; smooth_color = color; }
 */
static const uint32_t prim_vert_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000020, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x000a000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000012, 0x0000001b,
    0x0000001d, 0x0000001f, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000,
    0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048,
    0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b,
    0x00000004, 0x00040047, 0x00000012, 0x0000001e, 0x00000000, 0x00030047, 0x0000001b, 0x0000000e,
    0x00040047, 0x0000001b, 0x0000001e, 0x00000000, 0x00040047, 0x0000001d, 0x0000001e, 0x00000001,
    0x00040047, 0x0000001f, 0x0000001e, 0x00000001, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
    0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004,
    0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001,
    0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006,
    0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c,
    0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e,
    0x0000000f, 0x00000000, 0x00040017, 0x00000010, 0x00000006, 0x00000002, 0x00040020, 0x00000011,
    0x00000001, 0x00000010, 0x0004003b, 0x00000011, 0x00000012, 0x00000001, 0x0004002b, 0x00000006,
    0x00000014, 0x00000000, 0x0004002b, 0x00000006, 0x00000015, 0x3f800000, 0x00040020, 0x00000019,
    0x00000003, 0x00000007, 0x0004003b, 0x00000019, 0x0000001b, 0x00000003, 0x00040020, 0x0000001c,
    0x00000001, 0x00000007, 0x0004003b, 0x0000001c, 0x0000001d, 0x00000001, 0x0004003b, 0x00000019,
    0x0000001f, 0x00000003, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x00000010, 0x00000013, 0x00000012, 0x00050051, 0x00000006, 0x00000016,
    0x00000013, 0x00000000, 0x00050051, 0x00000006, 0x00000017, 0x00000013, 0x00000001, 0x00070050,
    0x00000007, 0x00000018, 0x00000016, 0x00000017, 0x00000014, 0x00000015, 0x00050041, 0x00000019,
    0x0000001a, 0x0000000d, 0x0000000f, 0x0003003e, 0x0000001a, 0x00000018, 0x0004003d, 0x00000007,
    0x0000001e, 0x0000001d, 0x0003003e, 0x0000001b, 0x0000001e, 0x0003003e, 0x0000001f, 0x0000001e,
    0x000100fd, 0x00010038,
};

/**
 * @brief prim.frag by `glslc --target-env=vulkan1.3 -O`:
 *
 * #version 450
 * layout(location = 0) flat in vec4 flat_color;
 * layout(location = 1) in vec4 smooth_color;
 * layout(push_constant) uniform P { uint smooth_on; } p;
 * layout(location = 0) out vec4 o;
 * void main() { o = p.smooth_on != 0u ? smooth_color : flat_color; }
 */
static const uint32_t prim_frag_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000001c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0009000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000d, 0x00000017,
    0x00000019, 0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000,
    0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x00000023, 0x00000000,
    0x00040047, 0x00000017, 0x0000001e, 0x00000001, 0x00030047, 0x00000019, 0x0000000e, 0x00040047,
    0x00000019, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020,
    0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040015,
    0x0000000a, 0x00000020, 0x00000000, 0x0003001e, 0x0000000b, 0x0000000a, 0x00040020, 0x0000000c,
    0x00000009, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000009, 0x00040015, 0x0000000e,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040020, 0x00000010,
    0x00000009, 0x0000000a, 0x0004002b, 0x0000000a, 0x00000013, 0x00000000, 0x00020014, 0x00000014,
    0x00040020, 0x00000016, 0x00000001, 0x00000007, 0x0004003b, 0x00000016, 0x00000017, 0x00000001,
    0x0004003b, 0x00000016, 0x00000019, 0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000010, 0x00000011, 0x0000000d, 0x0000000f,
    0x0004003d, 0x0000000a, 0x00000012, 0x00000011, 0x000500ab, 0x00000014, 0x00000015, 0x00000012,
    0x00000013, 0x0004003d, 0x00000007, 0x00000018, 0x00000017, 0x0004003d, 0x00000007, 0x0000001a,
    0x00000019, 0x000600a9, 0x00000007, 0x0000001b, 0x00000015, 0x00000018, 0x0000001a, 0x0003003e,
    0x00000009, 0x0000001b, 0x000100fd, 0x00010038,
};

#define SIDE 32u
#define MAXV 64u

static VkShaderModule module_of(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code };
    VkShaderModule m = NULL;
    VK(vkCreateShaderModule)(g.dev, &ci, NULL, &m);
    return m;
}

/** @brief A vertex: clip-space position and color. */
typedef struct vtx {
    float x, y, r, gc, b, a;
} vtx;

/** @brief A 32 by 32 target, its read-back buffer, and the vertex and index buffers of one draw. */
typedef struct rig {
    VkImage img;
    VkDeviceMemory img_mem, buf_mem;
    VkImageView view;
    VkBuffer buf;
    uint8_t *map;
    VkPipelineLayout layout;
    VkShaderModule vs, fs;
} rig;

static bool alloc_bind_buffer(VkBuffer b, VkDeviceMemory *mem, void **map, VkDeviceSize size)
{
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, b, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits,
                                                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    return VK(vkAllocateMemory)(g.dev, &mai, NULL, mem) == VK_SUCCESS &&
           VK(vkBindBufferMemory)(g.dev, b, *mem, 0) == VK_SUCCESS &&
           VK(vkMapMemory)(g.dev, *mem, 0, size, 0, map) == VK_SUCCESS;
}

/* layout of the read-back buffer: pixels, then vertices, then indices */
#define PIX_BYTES (SIDE * SIDE * 4u)
#define VTX_AT PIX_BYTES
#define IDX_AT (VTX_AT + MAXV * sizeof(vtx))
#define BUF_BYTES (IDX_AT + 4u * 3u * MAXV)

static bool rig_up(rig *k)
{
    memset(k, 0, sizeof *k);
    VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                              .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { SIDE, SIDE, 1 }, .mipLevels = 1,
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
                                  .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                  .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &k->view) != VK_SUCCESS)
        return false;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = BUF_BYTES,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &k->buf) != VK_SUCCESS ||
        !alloc_bind_buffer(k->buf, &k->buf_mem, (void **)&k->map, BUF_BYTES))
        return false;
    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &k->layout) != VK_SUCCESS)
        return false;
    k->vs = module_of(prim_vert_spv, sizeof prim_vert_spv);
    k->fs = module_of(prim_frag_spv, sizeof prim_frag_spv);
    return k->vs && k->fs;
}

static void rig_down(rig *k)
{
    VK(vkDestroyShaderModule)(g.dev, k->vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, k->fs, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, k->layout, NULL);
    VK(vkDestroyImageView)(g.dev, k->view, NULL);
    VK(vkDestroyImage)(g.dev, k->img, NULL);
    VK(vkFreeMemory)(g.dev, k->img_mem, NULL);
    VK(vkDestroyBuffer)(g.dev, k->buf, NULL);
    VK(vkFreeMemory)(g.dev, k->buf_mem, NULL);
}

/** @brief How one draw runs: topology, culling, the host's provoking slot, flat or smooth color. */
typedef struct how {
    VkPrimitiveTopology topo;
    VkCullModeFlags cull;
    bool host_last, smooth;
} how;

static VkPipeline pipeline(rig *k, const how *h)
{
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = k->vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = k->fs, .pName = "main" },
    };
    VkVertexInputBindingDescription bd = { 0, sizeof(vtx), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription ad[2] = { { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 },
                                                { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 8 } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                .vertexBindingDescriptionCount = 1,
                                                .pVertexBindingDescriptions = &bd,
                                                .vertexAttributeDescriptionCount = 2,
                                                .pVertexAttributeDescriptions = ad };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = h->topo };
    VkViewport vp = { 0, 0, SIDE, SIDE, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { SIDE, SIDE } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .pViewports = &vp, .scissorCount = 1,
                                              .pScissors = &sc };
    struct {
        VkStructureType sType;
        const void *pNext;
        int provokingVertexMode;
    } pv = { (VkStructureType)1000254001, NULL, 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .pNext = h->host_last ? &pv : NULL,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = h->cull,
                                                  .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo cbs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                .attachmentCount = 1, .pAttachments = &ba };
    VkFormat f = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &f };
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

/**
 * @brief Draws the vertices v over a cleared target, indexed by idx (n of them) or, without idx, n vertices from the
 * first, and reads the target into out.
 */
static bool render(rig *k, const how *h, const vtx *v, uint32_t nv, const uint32_t *idx, uint32_t n,
                   uint32_t out[SIDE * SIDE])
{
    VkPipeline p = pipeline(k, h);
    if (!p || nv > MAXV || n > 3 * MAXV)
        return false;
    memcpy(k->map + VTX_AT, v, nv * sizeof *v);
    if (idx)
        memcpy(k->map + IDX_AT, idx, 4u * n);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkCommandBuffer cb;
    if (VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb) != VK_SUCCESS)
        return false;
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
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = k->view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                           .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    uint32_t smooth_on = h->smooth;
    VK(vkCmdPushConstants)(cb, k->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &smooth_on);
    VkDeviceSize vo = VTX_AT;
    VK(vkCmdBindVertexBuffers)(cb, 0, 1, &k->buf, &vo);
    if (idx) {
        VK(vkCmdBindIndexBuffer)(cb, k->buf, IDX_AT, VK_INDEX_TYPE_UINT32);
        VK(vkCmdDrawIndexed)(cb, n, 1, 0, 0, 0);
    } else {
        VK(vkCmdDraw)(cb, n, 1, 0, 0);
    }
    VK(vkCmdEndRendering)(cb);
    nvn_vk_barrier(cb);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { SIDE, SIDE, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, k->img, VK_IMAGE_LAYOUT_GENERAL, k->buf, 1, &bic);
    nvn_vk_barrier(cb);
    VK(vkEndCommandBuffer)(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    bool ok = VK(vkQueueSubmit)(g.queue, 1, &si, g.fence) == VK_SUCCESS &&
              VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    VK(vkDestroyPipeline)(g.dev, p, NULL);
    memcpy(out, k->map, PIX_BYTES);
    return ok;
}

static uint32_t rgba(const vtx *v)
{
    return (uint32_t)(v->r * 255.0f + 0.5f) | (uint32_t)(v->gc * 255.0f + 0.5f) << 8 |
           (uint32_t)(v->b * 255.0f + 0.5f) << 16 | (uint32_t)(v->a * 255.0f + 0.5f) << 24;
}

/**
 * @brief Whether two pixels are the same within one step of each channel: smooth colors interpolated over a triangle
 * whose vertices were turned may round the last bit the other way on some hosts (llvmpipe).
 */
static bool near(uint32_t a, uint32_t b)
{
    for (uint32_t c = 0; c < 32; c += 8) {
        int d = (int)(a >> c & 0xffu) - (int)(b >> c & 0xffu);
        if (d < -1 || d > 1)
            return false;
    }
    return true;
}

static uint32_t lit(const uint32_t *px)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        n += px[i] != 0;
    return n;
}

/** @brief The host provoking slots the device can take: first always, last with VK_EXT_provoking_vertex. */
static uint32_t host_slots(void) { return g.provoking_last ? 2u : 1u; }

/* a convex pentagon, counterclockwise on screen in Vulkan's y-down space */
static const vtx pentagon[5] = {
    { 0.05f, -0.9f, 1, 0, 0, 1 }, { -0.85f, -0.2f, 0, 1, 0, 1 }, { -0.5f, 0.8f, 0, 0, 1, 1 },
    { 0.6f, 0.75f, 1, 1, 0, 1 },  { 0.9f, -0.25f, 0, 1, 1, 1 },
};

TEST(nvn_prim_polygon_draws_as_its_fan_with_the_first_vertex_flat_color)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rig k;
    CHECK(rig_up(&k));
    static uint32_t ref[SIDE * SIDE], got[SIDE * SIDE];
    uint32_t idx[3 * MAXV];
    for (uint32_t hl = 0; hl < host_slots(); hl++) {
        for (uint32_t sm = 0; sm < 2; sm++) {
            how fan = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_CULL_MODE_NONE, false, sm != 0 };
            CHECK(render(&k, &fan, pentagon, 5, NULL, 5, ref));
            how list = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_NONE, hl != 0, sm != 0 };
            uint32_t n = nvn_prim_expand(NVN_DRAW_POLYGON, NULL, 0, 5, false, hl != 0, hl != 0, idx);
            CHECK_EQ(n, 9u);
            CHECK(render(&k, &list, pentagon, 5, idx, n, got));
            CHECK(lit(got) > SIDE * SIDE / 3);
            uint32_t want = rgba(&pentagon[0]), off = 0;
            for (uint32_t i = 0; i < SIDE * SIDE; i++) {
                if (sm)
                    off += (ref[i] != 0) != (got[i] != 0) || !near(got[i], ref[i]);
                else
                    off += (ref[i] != 0) != (got[i] != 0) || (got[i] && got[i] != want);
            }
            CHECK_EQ(off, 0u);
        }
    }
    /* winding kept: back faces culled, the counterclockwise pentagon stays and the clockwise one goes */
    how front = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_BACK_BIT, false, false };
    uint32_t n = nvn_prim_expand(NVN_DRAW_POLYGON, NULL, 0, 5, false, false, false, idx);
    CHECK(render(&k, &front, pentagon, 5, idx, n, got));
    uint32_t ccw = lit(got);
    vtx cw[5];
    for (uint32_t i = 0; i < 5; i++)
        cw[i] = pentagon[4 - i];
    CHECK(render(&k, &front, cw, 5, idx, n, got));
    uint32_t cwn = lit(got);
    CHECK((ccw == 0) != (cwn == 0));
    rig_down(&k);
}

/* two quads side by side, each vertex its own color */
static const vtx quads[8] = {
    { -0.9f, -0.8f, 1, 0, 0, 1 }, { -0.9f, 0.8f, 0, 1, 0, 1 }, { -0.1f, 0.7f, 0, 0, 1, 1 }, { -0.2f, -0.6f, 1, 1, 0, 1 },
    { 0.1f, -0.8f, 1, 0, 1, 1 },  { 0.15f, 0.8f, 0, 1, 1, 1 }, { 0.9f, 0.9f, 1, 1, 1, 1 },  { 0.85f, -0.7f, 0.25f, 0, 0, 1 },
};

TEST(nvn_prim_quads_split_along_v0_v2_and_take_v0s_flat_color_first)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rig k;
    CHECK(rig_up(&k));
    static uint32_t ref[SIDE * SIDE], got[SIDE * SIDE];
    uint32_t idx[3 * MAXV];
    static const uint32_t tris[12] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
    how plain = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_NONE, false, true };
    CHECK(render(&k, &plain, quads, 8, tris, 12, ref));
    for (uint32_t gl = 0; gl < 2; gl++) {
        for (uint32_t hl = 0; hl < host_slots(); hl++) {
            for (uint32_t sm = 0; sm < 2; sm++) {
                if (gl && !sm)
                    continue;
                how list = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_NONE, hl != 0, sm != 0 };
                uint32_t n = nvn_prim_expand(NVN_DRAW_QUADS, NULL, 0, 8, false, gl != 0, hl != 0, idx);
                CHECK_EQ(n, 12u);
                CHECK(render(&k, &list, quads, 8, idx, n, got));
                uint32_t q0 = rgba(&quads[0]), q1 = rgba(&quads[4]), off = 0, n0 = 0, n1 = 0;
                for (uint32_t i = 0; i < SIDE * SIDE; i++) {
                    if (sm) {
                        off += (ref[i] != 0) != (got[i] != 0) || !near(got[i], ref[i]);
                        continue;
                    }
                    off += (ref[i] != 0) != (got[i] != 0);
                    if (got[i])
                        off += got[i] != q0 && got[i] != q1;
                    n0 += (i % SIDE) < SIDE / 2 && got[i] == q0;
                    n1 += (i % SIDE) >= SIDE / 2 && got[i] == q1;
                }
                CHECK_EQ(off, 0u);
                CHECK(sm || (n0 > 0 && n1 > 0));
            }
        }
    }
    rig_down(&k);
}

TEST(nvn_prim_quad_strip_and_restarted_polygons_cover_what_their_triangles_do)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rig k;
    CHECK(rig_up(&k));
    static uint32_t ref[SIDE * SIDE], got[SIDE * SIDE];
    uint32_t idx[3 * MAXV];
    /* a strip of three quads down the target, each pair one color: quad i's flat color is vertex 2i+3's */
    vtx strip[8];
    for (uint32_t i = 0; i < 8; i++)
        strip[i] = (vtx){ (i & 1) ? 0.8f : -0.8f, -0.9f + 0.6f * (float)(i / 2), (float)(i % 3 == 1), (float)(i % 2),
                          (float)(i / 4 > 0), 1 };
    how list = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_NONE, false, false };
    uint32_t n = nvn_prim_expand(NVN_DRAW_QUAD_STRIP, NULL, 0, 8, false, true, false, idx);
    CHECK_EQ(n, 18u);
    CHECK(render(&k, &list, strip, 8, idx, n, got));
    how tstrip = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_CULL_MODE_NONE, false, false };
    CHECK(render(&k, &tstrip, strip, 8, NULL, 8, ref));
    uint32_t off = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++) {
        off += (ref[i] != 0) != (got[i] != 0);
        float y = ((float)(i / SIDE) + 0.5f) / (float)SIDE * 2.0f - 1.0f;
        uint32_t q = y < -0.3f ? 0 : y < 0.3f ? 1 : 2;
        if (got[i] && fabsf(y + 0.3f) > 0.1f && fabsf(y - 0.3f) > 0.1f)
            off += got[i] != rgba(&strip[2 * q + 3]);
    }
    CHECK_EQ(off, 0u);
    /* two polygons in one indexed draw, cut by restart, against the two fans drawn alone */
    static const uint32_t cut[12] = { 0, 1, 2, 3, 4, 0xffffffffu, 5, 6, 7, 8, 0xffffffffu, 9 };
    vtx two[10];
    for (uint32_t i = 0; i < 5; i++) {
        two[i] = pentagon[i];
        two[i].x = pentagon[i].x * 0.45f - 0.5f;
    }
    for (uint32_t i = 0; i < 4; i++)
        two[5 + i] = quads[4 + i];
    two[9] = quads[0];
    n = nvn_prim_expand(NVN_DRAW_POLYGON, cut, 2, 12, true, false, false, idx);
    CHECK_EQ(n, 15u);
    CHECK(render(&k, &list, two, 10, idx, n, got));
    static const uint32_t fans[15] = { 0, 1, 2, 0, 2, 3, 0, 3, 4, 5, 6, 7, 5, 7, 8 };
    CHECK(render(&k, &list, two, 10, fans, 15, ref));
    off = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        off += ref[i] != got[i];
    CHECK_EQ(off, 0u);
    CHECK(lit(got) > 0);
    rig_down(&k);
}

TEST(nvn_prim_restart_by_an_arbitrary_marker_draws_what_split_draws_do)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rig k;
    CHECK(rig_up(&k));
    static uint32_t ref[SIDE * SIDE], got[SIDE * SIDE];
    uint32_t idx[3 * MAXV];
    vtx two[10];
    for (uint32_t i = 0; i < 5; i++) {
        two[i] = pentagon[i];
        two[i].x = pentagon[i].x * 0.45f - 0.5f;
    }
    for (uint32_t i = 0; i < 4; i++)
        two[5 + i] = quads[4 + i];
    two[9] = quads[0];
    how list = { VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_CULL_MODE_NONE, false, false };
    static const uint32_t fans[15] = { 0, 1, 2, 0, 2, 3, 0, 3, 4, 5, 6, 7, 5, 7, 8 };
    CHECK(render(&k, &list, two, 10, fans, 15, ref));
    CHECK(lit(ref) > 0);
    /* half-word indices cut by 0x1234, and byte indices cut by 0x80: all-ones are ordinary vertices there */
    static const uint16_t h[12] = { 0, 1, 2, 3, 4, 0x1234, 5, 6, 7, 8, 0x1234, 9 };
    uint32_t n = nvn_prim_expand_marker(NVN_DRAW_POLYGON, h, 1, 12, true, 0x1234, false, false, idx);
    CHECK_EQ(n, 15u);
    CHECK(render(&k, &list, two, 10, idx, n, got));
    uint32_t off = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        off += ref[i] != got[i];
    CHECK_EQ(off, 0u);
    static const uint8_t b[12] = { 0, 1, 2, 3, 4, 0x80, 5, 6, 7, 8, 0x80, 9 };
    n = nvn_prim_expand_marker(NVN_DRAW_POLYGON, b, 0, 12, true, 0x80, false, false, idx);
    CHECK_EQ(n, 15u);
    CHECK(render(&k, &list, two, 10, idx, n, got));
    off = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        off += ref[i] != got[i];
    CHECK_EQ(off, 0u);
    /* the rewrite to the host sentinel keeps each real index: a list drawn from 32-bit data has no sentinel at all */
    uint32_t w[12];
    CHECK(nvn_restart_rewrite(h, 1, 12, 0x1234, w));
    CHECK_EQ(w[5], 0xffffffffu);
    CHECK_EQ(w[10], 0xffffffffu);
    n = nvn_prim_expand_marker(NVN_DRAW_POLYGON, w, 2, 12, true, 0xffffffffu, false, false, idx);
    CHECK_EQ(n, 15u);
    static const uint32_t custom[] = { 0, 1, 2, 3, 4, 0xabcd1234u, 5, 6, 7, 8, 0xabcd1234u, 9 };
    n = nvn_prim_expand_marker(NVN_DRAW_POLYGON, custom, 2, 12, true, 0xabcd1234u, false, false, idx);
    CHECK_EQ(n, 15u);
    CHECK(render(&k, &list, two, 10, idx, n, got));
    off = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        off += ref[i] != got[i];
    CHECK_EQ(off, 0u);
    static const uint8_t with_nine[12] = { 0, 1, 2, 3, 4, 9, 5, 6, 7, 8, 9, 9 };
    static const uint32_t joined[] = { 0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 9, 0, 9, 5,
                                       0, 5, 6, 0, 6, 7, 0, 7, 8, 0, 8, 9, 0, 9, 9 };
    n = nvn_prim_expand_marker(NVN_DRAW_POLYGON, with_nine, 0, 12, false, 9, false, false, idx);
    CHECK_EQ(n, sizeof joined / sizeof joined[0]);
    CHECK(!memcmp(idx, joined, sizeof joined));
    CHECK(render(&k, &list, two, 10, joined, n, ref));
    CHECK(render(&k, &list, two, 10, idx, n, got));
    CHECK(!memcmp(ref, got, sizeof got));
    rig_down(&k);
}

TEST(nvn_prim_line_loop_draws_its_strip_and_closes)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rig k;
    CHECK(rig_up(&k));
    static uint32_t ref[SIDE * SIDE], got[SIDE * SIDE], open[SIDE * SIDE];
    uint32_t idx[3 * MAXV];
    static const vtx sq[5] = { { -0.7f, -0.7f, 1, 1, 1, 1 }, { 0.7f, -0.65f, 1, 1, 1, 1 }, { 0.65f, 0.7f, 1, 1, 1, 1 },
                               { -0.65f, 0.6f, 1, 1, 1, 1 }, { -0.7f, -0.7f, 1, 1, 1, 1 } };
    how strip = { VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_CULL_MODE_NONE, false, false };
    CHECK(render(&k, &strip, sq, 5, NULL, 5, ref));
    CHECK(render(&k, &strip, sq, 4, NULL, 4, open));
    how lines = { VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_CULL_MODE_NONE, false, false };
    uint32_t n = nvn_prim_expand(NVN_DRAW_LINE_LOOP, NULL, 0, 4, false, false, false, idx);
    CHECK_EQ(n, 8u);
    CHECK(render(&k, &lines, sq, 4, idx, n, got));
    uint32_t off = 0, closed = 0;
    for (uint32_t i = 0; i < SIDE * SIDE; i++) {
        off += (ref[i] != 0) != (got[i] != 0);
        closed += got[i] && !open[i];
    }
    CHECK_EQ(off, 0u);
    CHECK(closed > SIDE / 2);
    rig_down(&k);
}
