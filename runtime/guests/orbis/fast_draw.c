/** @file fast_draw.c
 * @brief Single-use, private FAST raster transaction for authored geometry. */
#include "fast_unit_draw_internal.h"
#include "fast_unit_store.h"
#include "fast_unit_resources.h"
#include "compute.h"
#include "draw.h"
#include "vkg_types.h"
#include "draw_procs.h"
#include <stdlib.h>
#include <string.h>

#define FAST_GRAPHICS(X) \
    X(CreateImage) X(GetImageMemoryRequirements) X(AllocateMemory) X(BindImageMemory) X(CreateImageView) \
    X(CreateRenderPass) X(CreateFramebuffer) X(CreateGraphicsPipelines) X(DestroyRenderPass) \
    X(DestroyFramebuffer) X(DestroyImageView) X(CmdCopyBufferToImage) X(CmdBeginRenderPass) \
    X(CmdBindIndexBuffer) X(CmdDrawIndexedIndirect) X(CmdEndRenderPass) X(CmdCopyImageToBuffer)

typedef struct {
    rlvk_retired retired;
    rl_fast_geometry geometry;
    rl_fast_picture_sizes picture;
    VkDevice dev;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkRenderPass pass;
    VkFramebuffer fb;
    VkRect2D rect;
    VkPipeline pipeline;
    rlvk_buf abi, dummy, upload, readback;
    rlvk_handle sets[2], layouts[2], modules[2], layout, descriptors, commands, fence;
#define FAST_FIELD(name) PFN_vk##name name;
    FAST_GRAPHICS(FAST_FIELD)
#undef FAST_FIELD
} fast_raster;

static void release_raster(rlvk_retired *entry)
{
    fast_raster *j = (fast_raster *)entry;
    const rlvk_dev *v = j->geometry.device;
    rlvk_handle dev = v->device;
    v->vkDestroyFence(dev, j->fence, NULL);
    v->vkDestroyCommandPool(dev, j->commands, NULL);
    v->vkDestroyPipeline(dev, (rlvk_handle)j->pipeline, NULL);
    v->vkDestroyPipelineLayout(dev, j->layout, NULL);
    v->vkDestroyDescriptorPool(dev, j->descriptors, NULL);
    for (unsigned i = 0; i < 2; ++i) {
        v->vkDestroyShaderModule(dev, j->modules[i], NULL);
        v->vkDestroyDescriptorSetLayout(dev, j->layouts[i], NULL);
    }
    if (j->fb)
        j->DestroyFramebuffer(j->dev, j->fb, NULL);
    if (j->pass)
        j->DestroyRenderPass(j->dev, j->pass, NULL);
    if (j->view)
        j->DestroyImageView(j->dev, j->view, NULL);
    v->vkDestroyImage(dev, (rlvk_handle)j->image, NULL);
    v->vkFreeMemory(dev, (rlvk_handle)j->memory, NULL);
    rl_vkdev_buf_free(v, &j->geometry.buffer);
    rl_vkdev_buf_free(v, &j->abi);
    rl_vkdev_buf_free(v, &j->dummy);
    rl_vkdev_buf_free(v, &j->upload);
    rl_vkdev_buf_free(v, &j->readback);
    free(j);
}

const char *rl_fast_draw_pair(const rl_fast_pair_input *draw, rl_fast_pair *pair)
{
    if (draw && draw->layer)
        return "FAST layer";
    const char *why = rl_orbis_fast_pair(draw ? draw->match : NULL, draw, pair);
    if (why)
        return why;
    const rl_fast_candidate *c = pair->candidate;
    if (c->publication_abi == 1)
        return pair->profile == RL_FAST_PS_CATALOG && !pair->count ? NULL : "FAST POS0 catalog only";
    if (c->link_key[6] != draw->input_written)
        return "FAST smooth interpolation";
    return NULL;
}

static const char *support(fast_raster *j, const rl_fast_pair *pair)
{
    const rlvk_dev *v = j->geometry.device;
    j->dev = (VkDevice)(uintptr_t)v->device;
    j->rect.extent = (VkExtent2D){ pair->width, pair->height };
    if (!v->vkGetDeviceProcAddr || !v->vkCmdFillBuffer)
        return "FAST graphics device procedure";
#define FAST_RESOLVE(name) if (!(j->name = (PFN_vk##name)DRAW_PROC(v, name))) return "FAST missing vk" #name;
    FAST_GRAPHICS(FAST_RESOLVE)
#undef FAST_RESOLVE
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures)v->gipa(v->instance, "vkGetPhysicalDeviceFeatures");
    if (!props || !features)
        return "FAST graphics device queries";
    VkPhysicalDeviceProperties info;
    VkPhysicalDeviceFeatures have;
    props((VkPhysicalDevice)(uintptr_t)v->phys, &info);
    features((VkPhysicalDevice)(uintptr_t)v->phys, &have);
    if (!have.fragmentStoresAndAtomics || !have.vertexPipelineStoresAndAtomics)
        return "FAST writable stages";
    if (pair->candidate->link_key[1] && !have.shaderClipDistance)
        return "FAST shaderClipDistance";
    return rl_fast_raster_limits(pair, j->geometry.buffer.size, &info.limits);
}

const char *rl_fast_raster_limits(const rl_fast_pair *pair, uint64_t reader, const VkPhysicalDeviceLimits *l)
{
    uint32_t clip = pair->candidate->link_key[1];
    uint32_t distances = clip == 15 ? 4 : clip;
    const struct {
        uint64_t required, available;
        const char *reason;
    } limits[] = {
        { distances, l->maxClipDistances, "FAST maxClipDistances" },
        { distances, l->maxCombinedClipAndCullDistances, "FAST maxCombinedClipAndCullDistances" },
        { rl_fast_vertex_components(pair->count, clip), l->maxVertexOutputComponents, "FAST maxVertexOutputComponents" },
        { 4 * pair->count, l->maxFragmentInputComponents, "FAST maxFragmentInputComponents" },
        { 2, l->maxBoundDescriptorSets, "FAST graphics descriptors" },
        { 2, l->maxPerStageDescriptorStorageBuffers, "FAST graphics descriptors" },
        { 3, l->maxDescriptorSetStorageBuffers, "FAST graphics descriptors" },
        { 3, l->maxPerStageResources, "FAST graphics descriptors" },
        { reader, l->maxStorageBufferRange, "FAST maxStorageBufferRange" },
        { 1, l->maxColorAttachments, "FAST fragment outputs" },
        { 1, l->maxFragmentOutputAttachments, "FAST fragment outputs" },
        { pair->profile == RL_FAST_PS_CATALOG ? 3u : 1u, l->maxFragmentCombinedOutputResources, "FAST fragment outputs" }
    };
    for (size_t i = 0; i < sizeof limits / sizeof limits[0]; ++i)
        if (limits[i].required > limits[i].available)
            return limits[i].reason;
    if (pair->width > l->maxFramebufferWidth || pair->height > l->maxFramebufferHeight ||
        pair->width > l->maxImageDimension2D || pair->height > l->maxImageDimension2D ||
        pair->width > l->maxViewportDimensions[0] || pair->height > l->maxViewportDimensions[1] ||
        (float)pair->width > l->viewportBoundsRange[1] || (float)pair->height > l->viewportBoundsRange[1])
        return "FAST framebuffer limits";
    return NULL;
}

static bool pixel_buffers(fast_raster *j, uint32_t abi, uint32_t dummy)
{
    const rlvk_dev *v = j->geometry.device;
    uint32_t usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    return rl_vkdev_buf_make(v, &j->abi, abi, usage, true, true) &&
           rl_vkdev_buf_make(v, &j->dummy, dummy, usage, false, false);
}

static const char *attachment(fast_raster *j, const rl_fast_target *target)
{
    const rlvk_dev *v = j->geometry.device;
    VkExtent2D extent = j->rect.extent;
    VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { extent.width, extent.height, 1 }, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    PFN_vkGetPhysicalDeviceImageFormatProperties query = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    VkImageFormatProperties format;
    if (!query || query((VkPhysicalDevice)(uintptr_t)v->phys, image.format, image.imageType, image.tiling,
                        image.usage, image.flags, &format) != VK_SUCCESS)
        return "FAST color format";
    if (image.extent.width > format.maxExtent.width || image.extent.height > format.maxExtent.height ||
        image.extent.depth > format.maxExtent.depth || image.mipLevels > format.maxMipLevels ||
        image.arrayLayers > format.maxArrayLayers || !(image.samples & format.sampleCounts) ||
        target->bytes > format.maxResourceSize)
        return "FAST color extent";
    if (!rl_vkdev_buf_make(v, &j->upload, target->bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false) ||
        !rl_vkdev_buf_make(v, &j->readback, target->bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        return "FAST staging";
    if (j->picture.target) {
        if (!pixel_buffers(j, j->picture.abi, j->picture.dummy))
            return "FAST private PS bindings";
        const char *why = rl_fast_unit_staging(&j->picture, &j->geometry.buffer, &j->upload, &j->readback,
                                               &j->abi, &j->dummy);
        if (why)
            return why;
        if (!j->readback.coherent) {
            rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE,
                .memory = j->readback.memory, .size = UINT64_MAX };
            if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)))
                return "FAST readback flush";
        }
    }
    memcpy(j->upload.map, target->seed, target->bytes);
    if (!j->upload.coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE,
            .memory = j->upload.memory, .size = UINT64_MAX };
        if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)))
            return "FAST seed flush";
    }
    if (rl_vkdev_result(j->CreateImage(j->dev, &image, NULL, &j->image)))
        return "FAST color image";
    VkMemoryRequirements req;
    j->GetImageMemoryRequirements(j->dev, j->image, &req);
    int type = rl_vkdev_memory_type(v, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0)
        return "FAST color memory type";
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = (unsigned)type };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = j->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = image.format, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (rl_vkdev_result(j->AllocateMemory(j->dev, &alloc, NULL, &j->memory)) ||
        rl_vkdev_result(j->BindImageMemory(j->dev, j->image, j->memory, 0)) ||
        rl_vkdev_result(j->CreateImageView(j->dev, &view, NULL, &j->view)))
        return "FAST color view";
    VkAttachmentDescription color = { .format = image.format, .samples = image.samples,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &ref };
    VkRenderPassCreateInfo rp = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
        .pAttachments = &color, .subpassCount = 1, .pSubpasses = &sub };
    if (rl_vkdev_result(j->CreateRenderPass(j->dev, &rp, NULL, &j->pass)))
        return "FAST render pass";
    VkFramebufferCreateInfo fb = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = j->pass,
        .attachmentCount = 1, .pAttachments = &j->view, .width = extent.width, .height = extent.height, .layers = 1 };
    return rl_vkdev_result(j->CreateFramebuffer(j->dev, &fb, NULL, &j->fb)) ? "FAST framebuffer" : NULL;
}

static const char *descriptors(fast_raster *j)
{
    const rlvk_dev *v = j->geometry.device;
    rlvk_handle dev = v->device;
    if (!j->picture.target && !pixel_buffers(j, 36 * 4, 4))
        return "FAST private PS bindings";
    rlvk_descriptor_set_layout_binding b[3];
    for (unsigned i = 0; i < 3; ++i)
        b[i] = (rlvk_descriptor_set_layout_binding){ .binding = i, .descriptorCount = 1,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .stageFlags = i == 2 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT };
    for (unsigned i = 0; i < 2; ++i) {
        rlvk_descriptor_set_layout_create_info sl = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = i ? 2 : 1, .pBindings = i ? b : &b[2] };
        if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &sl, NULL, &j->layouts[i])))
            return "FAST draw set layout";
    }
    rlvk_pipeline_layout_create_info pl = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 2, .pSetLayouts = j->layouts };
    rlvk_descriptor_pool_size ps = { .type = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 3 };
    rlvk_descriptor_pool_create_info dp = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &ps };
    if (rl_vkdev_result(v->vkCreatePipelineLayout(dev, &pl, NULL, &j->layout)) ||
        rl_vkdev_result(v->vkCreateDescriptorPool(dev, &dp, NULL, &j->descriptors)))
        return "FAST draw descriptor pool";
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = j->descriptors, .descriptorSetCount = 2, .pSetLayouts = j->layouts };
    if (rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &da, j->sets)))
        return "FAST draw sets";
    const rlvk_buf *buffers[] = { &j->abi, &j->dummy, &j->geometry.buffer };
    for (unsigned i = 0; i < 3; ++i) {
        rlvk_descriptor_buffer_info info = { .buffer = buffers[i]->buffer, .range = buffers[i]->size };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->sets[i != 2],
            .dstBinding = i, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1, .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    return NULL;
}

static const char *graphics(fast_raster *j, const rl_fast_pair *pair)
{
    const rlvk_dev *v = j->geometry.device;
    const rl_fast_words code[] = { pair->reader, pair->fragment };
    for (unsigned i = 0; i < 2; ++i) {
        rlvk_shader_module_create_info sm = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO,
            .codeSize = code[i].count * 4, .pCode = code[i].data };
        if (rl_vkdev_result(v->vkCreateShaderModule(v->device, &sm, NULL, &j->modules[i])))
            return "FAST graphics module";
    }
    uint32_t mask = 1;
    VkSpecializationMapEntry spec = { .constantID = 0x554e, .size = sizeof mask };
    VkSpecializationInfo unorm = { .mapEntryCount = 1, .pMapEntries = &spec, .dataSize = sizeof mask, .pData = &mask };
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = (VkShaderModule)j->modules[0], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = (VkShaderModule)j->modules[1], .pName = "main",
          .pSpecializationInfo = pair->profile == RL_FAST_PS_CATALOG ? &unorm : NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, (float)pair->width, (float)pair->height, 0, 1 };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &j->rect };
    VkPipelineRasterizationStateCreateInfo raster = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState color = { .colorWriteMask = 15 };
    VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &color };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &viewport, .pRasterizationState = &raster, .pMultisampleState = &ms,
        .pColorBlendState = &blend, .layout = (VkPipelineLayout)j->layout, .renderPass = j->pass, .basePipelineIndex = -1 };
    VkPipelineCache cache = (VkPipelineCache)v->pipeline_cache;
    if (rl_vkdev_result(j->CreateGraphicsPipelines(j->dev, cache, 1, &info, NULL, &j->pipeline)))
        return "FAST graphics pipeline";
    if (cache)
        rl_vkdev_cache_updated();
    return NULL;
}

static void record_draw(fast_raster *j, rlvk_handle cmd)
{
    const rlvk_dev *v = j->geometry.device;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)cmd;
    VkBuffer output = (VkBuffer)j->geometry.buffer.buffer;
    rlvk_memory_barrier geometry = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
        0, 1, &geometry, 0, NULL, 0, NULL);
    v->vkCmdFillBuffer(cmd, j->abi.buffer, 0, j->abi.size, 0);
    v->vkCmdFillBuffer(cmd, j->dummy.buffer, 0, j->dummy.size, 0);
    VkImageMemoryBarrier image = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = j->image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 0, NULL, 0, NULL, 1, &image);
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { j->rect.extent.width, j->rect.extent.height, 1 } };
    j->CmdCopyBufferToImage(cb, (VkBuffer)j->upload.buffer, j->image, image.newLayout, 1, &copy);
    image.oldLayout = image.newLayout;
    image.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    rlvk_memory_barrier clear = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 1, &clear, 0, NULL, 1, &image);
    VkRenderPassBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = j->pass, .framebuffer = j->fb, .renderArea = j->rect };
    j->CmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
    v->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, (rlvk_handle)j->pipeline);
    v->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, j->layout, 0, 2, j->sets, 0, NULL);
    j->CmdBindIndexBuffer(cb, output, 512 * 4, VK_INDEX_TYPE_UINT32);
    j->CmdDrawIndexedIndirect(cb, output, 896 * 4, 1, 5 * 4);
    j->CmdEndRenderPass(cb);
    image.oldLayout = image.newLayout;
    image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 0, NULL, 0, NULL, 1, &image);
    j->CmdCopyImageToBuffer(cb, j->image, image.newLayout, (VkBuffer)j->readback.buffer, 1, &copy);
    rlvk_memory_barrier host = { .sType = RLVK_ST_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
}

static const char *submit(fast_raster *j, const rl_fast_inputs *in, const rl_fast_token *token)
{
    const rlvk_dev *v = j->geometry.device;
    rlvk_handle dev = v->device, cmd;
    rlvk_command_pool_create_info pool = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = v->family };
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (rl_vkdev_result(v->vkCreateCommandPool(dev, &pool, NULL, &j->commands)) ||
        rl_vkdev_result(v->vkCreateFence(dev, &fi, NULL, &j->fence)))
        return "FAST draw command resources";
    rlvk_command_buffer_allocate_info alloc = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = j->commands, .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    rlvk_command_buffer_begin_info begin = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
        .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (rl_vkdev_result(v->vkAllocateCommandBuffers(dev, &alloc, &cmd)) || rl_vkdev_result(v->vkBeginCommandBuffer(cmd, &begin)))
        return "FAST draw command begin";
    record_draw(j, cmd);
    if (rl_vkdev_result(v->vkEndCommandBuffer(cmd)))
        return "FAST draw command end";
    const char *why = rl_fast_recheck(in, token);
    if (why)
        return why;
    rlvk_submit_info sub = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    rlvk_result rc = rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &sub, j->fence));
    rl_vkdev_guest_queue_unlock();
    return rc ? "FAST draw submit" : NULL;
}

static const char *read_pixels(fast_raster *j, const rl_fast_inputs *in, const rl_fast_token *token, rl_fast_pixels *out)
{
    const rlvk_dev *v = j->geometry.device;
    if (rl_vkdev_read_begin(v, &j->abi))
        return "FAST fragment status read";
    uint32_t fault;
    memcpy(&fault, (const uint8_t *)j->abi.map + 33 * 4, sizeof fault);
    rl_vkdev_read_end();
    if (fault)
        return "FAST fragment fault";
    size_t bytes = (size_t)j->readback.size;
    uint8_t *pixels = malloc(bytes);
    if (!pixels)
        return "FAST pixel copy";
    if (rl_vkdev_read_begin(v, &j->readback)) {
        free(pixels);
        return "FAST pixel read";
    }
    memcpy(pixels, j->readback.map, bytes);
    rl_vkdev_read_end();
    const char *why = rl_fast_recheck(in, token);
    if (why)
        free(pixels);
    else
        *out = (rl_fast_pixels){ pixels, bytes };
    return why;
}

static const char *draw_private(const rl_fast_unit_draw_input *unit, const rl_fast_unit_linked_match *linked,
                                const rl_fast_pair_input *draw,
                                const rl_fast_inputs *in, const rl_fast_target *target, rl_fast_pixels *out,
                                uint32_t *tail)
{
    if (!out)
        return "FAST pixel result";
    *out = (rl_fast_pixels){ 0 };
    if (!target || !target->authored_group)
        return "FAST wave to group mapping";
    if (!target->authored_vectors)
        return "FAST start vectors";
    if (draw && draw->blend)
        return "FAST blend";
    rl_fast_pair pair;
    const char *why = unit ? rl_fast_unit_pair(unit, linked, &pair) : rl_fast_draw_pair(draw, &pair);
    if (why)
        return why;
    bool store = unit && unit->match->pin->adapter == RL_FAST_UNIT_STORE;
    if (store != (tail != NULL))
        return "FAST store requires owner";
    rl_fast_picture_sizes picture = { 0 };
    if (unit) {
        why = rl_fast_unit_picture(&pair, target, &picture);
        if (why)
            return why;
    } else if (!target->seed || target->bytes != (size_t)pair.width * pair.height * 4)
        return "FAST target seed";
    if (!rl_orbis_draw_require() || !rl_orbis_compute_require())
        return "FAST graphics registration";
    fast_raster *j = calloc(1, sizeof *j);
    if (!j)
        return "FAST raster job";
    j->picture = picture;
    rl_fast_token token;
    why = unit ? rl_fast_unit_compute(unit->match, linked, in, &token, &j->geometry) :
                 rl_fast_compute(draw->match, in, &token, &j->geometry);
    if (why) {
        free(j);
        return why;
    }
    const rlvk_dev *v = j->geometry.device;
    rl_fast_words record = { token.data, token.words };
    if (token.candidate != pair.candidate || token.variant != pair.variant || j->geometry.buffer.size != record.count * 4)
        why = "FAST geometry identity";
    if (!why && store) {
        if (pair.count || pair.candidate->publication_abi != 1 || !record.data ||
            record.count != 901 + RL_FAST_STORE_TAIL || record.count != pair.candidate->publication_words)
            why = "FAST store record extent";
        else
            record.count = 901;
    } else if (!why) {
        why = rl_orbis_fast_pair_record(&pair, record);
    }
    if (!why)
        why = rl_fast_check_command(record, j->geometry.vertices, j->geometry.triangles, 64 * pair.variant->waves);
    if (!why && unit)
        why = rl_fast_unit_draw_record(unit, linked, in, &j->geometry, record);
    if (!why)
        why = support(j, &pair);
    if (!why)
        why = attachment(j, target);
    if (!why)
        why = descriptors(j);
    if (!why)
        why = graphics(j, &pair);
    if (!why)
        why = submit(j, in, &token);
    if (!why) {
        if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
            rl_vkdev_retire(&j->retired, release_raster);
            free(token.data);
            return "FAST draw fence";
        }
        why = read_pixels(j, in, &token, out);
        if (!why && store)
            memcpy(tail, token.data + record.count, RL_FAST_STORE_TAIL * sizeof *tail);
    }
    free(token.data);
    release_raster(&j->retired);
    return why;
}

const char *rl_fast_draw(const rl_fast_pair_input *draw, const rl_fast_inputs *in,
                         const rl_fast_target *target, rl_fast_pixels *out)
{
    return draw_private(NULL, NULL, draw, in, target, out, NULL);
}

const char *rl_fast_unit_draw(const rl_fast_unit_draw_input *unit, const rl_fast_inputs *in,
                              const rl_fast_target *target, rl_fast_pixels *out)
{
    if (!unit) {
        if (out)
            *out = (rl_fast_pixels){ 0 };
        return "FAST unit draw";
    }
    return draw_private(unit, NULL, &unit->raster, in, target, out, NULL);
}

const char *rl_fast_unit_linked_draw(const rl_fast_unit_linked_match *match, const rl_fast_pair_input *raster,
                                    const rl_fast_inputs *in, const rl_fast_target *target, rl_fast_pixels *out)
{
    if (!match || !raster) {
        if (out)
            *out = (rl_fast_pixels){ 0 };
        return "FAST unit linked draw";
    }
    const rl_fast_unit_draw_input unit = { &match->unit, match->link.pixel, *raster };
    return draw_private(&unit, match, &unit.raster, in, target, out, NULL);
}

#include "fast_unit_store.inc"
