#include "draw_checked.h"

const char *rl_orbis_checked_draw_features(unsigned features, bool int64)
{
    if (!(features & RL_DRAW_FRAGMENT_STORES))
        return "checked draw requires fragmentStoresAndAtomics";
    if (!(features & RL_DRAW_VERTEX_STORES))
        return "checked draw requires vertexPipelineStoresAndAtomics";
    if (!(features & RL_DRAW_VK12) || !int64)
        return "checked draw requires Vulkan 1.2 and shaderInt64";
    if (!(features & RL_DRAW_RTE) || !(features & RL_DRAW_PRESERVE))
        return "checked draw requires FP32 RTE and signed zero/Inf/NaN preservation";
    return NULL;
}

/** @brief Restrict validated compiler output to the scalar profile. This is not a SPIR-V validator. */
static const char *checked_module(const uint32_t *code, size_t bytes, bool pixel)
{
    if (!code || bytes < 20 || bytes % 4 || code[0] != 0x07230203 || code[1] > 0x10500)
        return "checked draw invalid module";
    uint32_t bindings[4] = { 0 };
    size_t words = bytes / 4;
    for (size_t i = 5, n; i < words; i += n) {
        n = code[i] >> 16;
        unsigned op = code[i] & 0xffff;
        if (!n || n > words - i)
            return "checked draw invalid instruction";
        if (op == 17 && n == 2) {
            uint32_t cap = code[i + 1];
            if (cap != 1 && cap != 11 && cap != 4466 && cap != 4467)
                return "checked draw unsupported SPIR-V capability";
        }
        if (op == 71 && n == 4 && code[i + 2] == 33) {
            unsigned b = code[i + 3];
            if (b > 1 && (!pixel || (b != 135 && b != 136)))
                return "checked draw unexpected binding";
            unsigned slot = b < 2 ? b : b - 133;
            if (bindings[slot])
                return "checked draw duplicate binding";
            bindings[slot] = code[i + 1];
        }
    }
    if (pixel && (!bindings[0] || !bindings[2] || !bindings[3]))
        return "checked draw requires bindings 0, 135 and 136";
    for (unsigned b = 0; b < 4; ++b) {
        if (!bindings[b])
            continue;
        bool set = false, storage = false, readonly = false;
        for (size_t i = 5; i < words; i += code[i] >> 16) {
            unsigned op = code[i] & 0xffff, n = code[i] >> 16;
            if (op == 59 && n >= 4 && code[i + 2] == bindings[b])
                storage = code[i + 3] == 12;
            if (op == 71 && n >= 3 && code[i + 1] == bindings[b]) {
                if (code[i + 2] == 34 && n == 4)
                    set = code[i + 3] == (uint32_t)pixel;
                if (code[i + 2] == 24)
                    readonly = true;
            }
        }
        if (!set || !storage || (b != 1 && readonly != (b == 3)))
            return "checked draw incompatible storage binding";
    }
    return NULL;
}

static const char *checked_limits(const rl_checked_plan *plan, const rl_orbis_color *color, size_t bytes,
                                  image_limit *limit)
{
    const rlvk_dev *v = plan->device;
    PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFormatProperties format = (PFN_vkGetPhysicalDeviceFormatProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties");
    if (!get || !format)
        return "checked draw missing Vulkan properties";
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)v->phys;
    VkPhysicalDeviceProperties props;
    get(phys, &props);
    const VkPhysicalDeviceLimits *l = &props.limits;
    if (l->maxBoundDescriptorSets < 2 || l->maxDescriptorSetStorageBuffers < 6 ||
        l->maxPerStageDescriptorStorageBuffers < 4 || l->maxPerStageResources < 5 ||
        l->maxFragmentCombinedOutputResources < 5 || l->maxStorageBufferRange < sizeof plan->abi[0])
        return "checked draw descriptor limits";
    uint32_t w = plan->width, h = plan->height;
    if (!l->maxColorAttachments || !l->maxFragmentOutputAttachments || w > l->maxFramebufferWidth ||
        h > l->maxFramebufferHeight || w > l->maxImageDimension2D || h > l->maxImageDimension2D ||
        w > l->maxViewportDimensions[0] || h > l->maxViewportDimensions[1] ||
        w > l->viewportBoundsRange[1] || h > l->viewportBoundsRange[1])
        return "checked draw framebuffer limits";
    VkFormatProperties rgba;
    VkImageCreateInfo image = attachment_info(&color->image, color_format(color), false);
    format(phys, image.format, &rgba);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((rgba.optimalTilingFeatures & need) != need)
        return "checked draw RGBA8 attachment or transfer unsupported";
    PFN_vkGetPhysicalDeviceImageFormatProperties query = (PFN_vkGetPhysicalDeviceImageFormatProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    if (!query)
        return "checked draw missing vkGetPhysicalDeviceImageFormatProperties";
    VkImageFormatProperties caps;
    VkResult result = query(phys, image.format, image.imageType, image.tiling, image.usage, image.flags, &caps);
    if (result == VK_ERROR_FORMAT_NOT_SUPPORTED)
        return "checked draw RGBA8 image format unsupported";
    if (result != VK_SUCCESS)
        return "checked draw RGBA8 image query failed";
    if (image.extent.width > caps.maxExtent.width)
        return "checked draw RGBA8 maxExtent.width";
    if (image.extent.height > caps.maxExtent.height)
        return "checked draw RGBA8 maxExtent.height";
    if (image.extent.depth > caps.maxExtent.depth)
        return "checked draw RGBA8 maxExtent.depth";
    if (image.mipLevels > caps.maxMipLevels)
        return "checked draw RGBA8 maxMipLevels";
    if (image.arrayLayers > caps.maxArrayLayers)
        return "checked draw RGBA8 maxArrayLayers";
    if (!(image.samples & caps.sampleCounts))
        return "checked draw RGBA8 sampleCounts";
    if (bytes > caps.maxResourceSize)
        return "checked draw RGBA8 maxResourceSize";
    limit->maximum = caps.maxResourceSize;
    return NULL;
}

static bool checked_upload(draw_job *j, rlvk_buf *buf, uint32_t usage, const void *src, size_t bytes)
{
    if (!draw_buf(j, buf, bytes, usage))
        return false;
    memcpy(buf->map, src, bytes);
    if (buf->coherent)
        return true;
    rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = buf->memory, .size = UINT64_MAX };
    return !rl_vkdev_result(j->v->vkFlushMappedMemoryRanges(j->v->device, 1, &range));
}

/** @brief The two unused memory windows share a private word. Neither module may access guest memory. */
static bool checked_bind(draw_job *j, const rl_checked_plan *plan, const uint32_t *request, const uint32_t *view)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    const uint32_t zero = 0;
    const void *src[] = { plan->abi[0], plan->abi[1], &zero, request, view };
    const size_t size[] = { sizeof plan->abi[0], sizeof plan->abi[1], sizeof zero, 12 * sizeof zero, 33 * sizeof zero };
    for (unsigned i = 0; i < 5; ++i)
        if (!checked_upload(j, &j->storage[i], RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, src[i], size[i]))
            return false;
    const unsigned binding[] = { 0, 1, 0, 1, 135, 136 };
    const unsigned storage[] = { 0, 2, 1, 2, 3, 4 };
    rlvk_descriptor_set_layout_binding layout[6];
    for (unsigned i = 0; i < 6; ++i)
        layout[i] = (rlvk_descriptor_set_layout_binding){ .binding = binding[i], .descriptorCount = 1,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .stageFlags = i < 2 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT };
    for (unsigned i = 0; i < 2; ++i) {
        rlvk_descriptor_set_layout_create_info info = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = i ? 4 : 2, .pBindings = layout + 2 * i };
        if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &info, NULL, &j->stages.bindings[i])))
            return false;
    }
    rlvk_descriptor_pool_size pool = { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 };
    rlvk_descriptor_pool_create_info dp = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &pool };
    if (rl_vkdev_result(v->vkCreateDescriptorPool(dev, &dp, NULL, &j->stages.pool)))
        return false;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = j->stages.pool, .descriptorSetCount = 2, .pSetLayouts = j->stages.bindings };
    if (rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &da, j->stages.sets)))
        return false;
    for (unsigned i = 0; i < 6; ++i) {
        const rlvk_buf *buf = &j->storage[storage[i]];
        rlvk_descriptor_buffer_info info = { .buffer = buf->buffer, .range = buf->size };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[i >= 2],
            .dstBinding = binding[i], .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1, .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    return true;
}

static bool checked_prepare(draw_job *j, const rl_checked_plan *plan, const uint32_t *request, const uint32_t *view,
                            const void *seed, size_t bytes, VkCommandBuffer *cmd, const rl_orbis_pm4_draw *draw,
                            image_limit *limit)
{
    const rlvk_dev *v = j->v;
    j->device = (VkDevice)(uintptr_t)v->device;
#define LOAD(name) if (!(j->name = (PFN_vk##name)DRAW_PROC(v, name))) return false;
    DRAW_PROCS(LOAD)
#undef LOAD
    const rl_orbis_draw_programs programs = { .vertex = plan->vertex, .pixel = plan->pixel,
        .vertex_bytes = plan->vertex_bytes, .pixel_bytes = plan->pixel_bytes, .abi = plan->abi, .device = v };

    j->colors = 1;
    const rl_orbis_color *color = &draw->color[0];
    if (!create_image_limited(j, &color->image, 0, color_format(color), NULL, limit))
        return false;
    uint32_t usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!checked_upload(j, &j->staging, usage, seed, bytes) || !checked_bind(j, plan, request, view) ||
        !target(j, draw) || !pipeline(j, draw, &programs, NULL) || !record(j, draw, cmd))
        return false;
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    return !rl_vkdev_result(v->vkCreateFence(v->device, &fi, NULL, &j->fence));
}

static bool checked_collect(draw_job *j, void *pixels, size_t bytes, rl_checked_result *result)
{
    const rlvk_dev *v = j->v;
    rl_checked_result out = { 0 };
    for (unsigned i = 0; i < 2; ++i) {
        if (rl_vkdev_read_begin(v, &j->storage[i]))
            return false;
        uint32_t status = ((const uint32_t *)j->storage[i].map)[33];
        rl_vkdev_read_end();
        if (i)
            out.pixel_status = status;
        else
            out.vertex_status = status;
    }
    if (rl_vkdev_read_begin(v, &j->storage[3]))
        return false;
    memcpy(out.request, j->storage[3].map, sizeof out.request);
    rl_vkdev_read_end();
    if (rl_vkdev_read_begin(v, &j->staging))
        return false;
    memcpy(pixels, j->staging.map, bytes);
    *result = out;
    rl_vkdev_read_end();
    return true;
}

const char *rl_orbis_draw_checked(const rl_checked_plan *plan, const uint32_t *request, size_t request_words,
                                  const uint32_t *view, size_t view_words, const void *seed, void *pixels,
                                  size_t bytes, rl_checked_result *result)
{
    if (!plan || !seed || !pixels || !result || !plan->width || !plan->height || plan->width > UINT32_MAX / 4 ||
        plan->height > SIZE_MAX / (4 * plan->width) || bytes != (size_t)4 * plan->width * plan->height ||
        plan->abi[0][33] || plan->abi[1][33])
        return "checked draw invalid plan or seed";
    if (!request || request_words != 12 || memcmp(request, (uint32_t[12]){ 0 }, 12 * sizeof *request))
        return "checked draw requires empty binding 135";
    if (!view || view_words != 33)
        return "checked draw requires one-site binding 136";
    const rlvk_dev *v = plan->device;
    if (!v || !v->device || !v->gipa || !v->checked_QueueSubmit || !v->checked_WaitForFences || rl_vkdev_lost())
        return "checked draw device unavailable or lost";
    const char *stop = rl_orbis_checked_draw_features(draw_features, shader_int64);
    if (!stop)
        stop = checked_module(plan->vertex, plan->vertex_bytes, false);
    if (!stop)
        stop = checked_module(plan->pixel, plan->pixel_bytes, true);
    uint32_t w = plan->width, h = plan->height;
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .count = 3, .instances = 1,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = w, .height = h,
                    .max_depth = 1, .right = w, .bottom = h },
        .color[0] = { .image = { 0, w, h, 4 * w, 4, 0, 0, h }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    image_limit limit = { 0 };
    if (!stop)
        stop = checked_limits(plan, &draw.color[0], bytes, &limit);
    if (stop)
        return stop;
    draw_job *j = calloc(1, sizeof *j);
    if (!j)
        return "checked draw allocation failed";
    j->v = v;
    VkCommandBuffer cmd;
    if (!checked_prepare(j, plan, request, view, seed, bytes, &cmd, &draw, &limit)) {
        destroy(&j->retired);
        return limit.exceeded ? "checked draw RGBA8 maxResourceSize" : "checked draw preparation failed";
    }
    rlvk_handle handle = (uintptr_t)cmd;
    rlvk_submit_info submit = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &handle };
    rl_vkdev_guest_queue_lock();
    rlvk_result submitted = rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &submit, j->fence));
    rl_vkdev_guest_queue_unlock();
    if (submitted) {
        stop = "checked draw vkQueueSubmit failed";
    } else if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
        rl_vkdev_retire(&j->retired, destroy);
        return "checked draw vkWaitForFences failed";
    } else if (!checked_collect(j, pixels, bytes, result)) {
        stop = "checked draw readback failed";
    }
    destroy(&j->retired);
    return stop;
}
