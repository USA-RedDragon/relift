/** @file compute_image_run.inc
 * @brief Private image ABI. No VM operations, window retries or legacy pipeline cache. */
#include "compute_image_run.h"
#include "draw_procs.h"
#include "resident_budget.h"
#include <relift/hwprofile.h>

typedef struct {
    rlvk_handle image, memory;
    VkImageView view;
    rlvk_buf stage;
    rlvk_buffer_image_copy copy;
    VkDeviceSize maximum;
} ci_plane;

typedef struct {
    job common;
    ci_plane plane[2];
    PFN_vkCreateImageView create_view;
    PFN_vkDestroyImageView destroy_view;
} ci_job;

static void ci_release(rlvk_retired *entry)
{
    ci_job *j = (ci_job *)entry;
    const rlvk_dev *v = j->common.v;
    for (unsigned i = 0; i < 2; ++i) {
        ci_plane *p = &j->plane[i];
        if (p->view)
            j->destroy_view((VkDevice)(uintptr_t)v->device, p->view, NULL);
        if (p->image)
            v->vkDestroyImage(v->device, p->image, NULL);
        if (p->memory)
            v->vkFreeMemory(v->device, p->memory, NULL);
        rl_vkdev_buf_free(v, &p->stage);
    }
    destroy(entry);
}

static const char *ci_validate(const rl_ci_request *r)
{
    if (!r || !r->witness || !r->witness->owner.count || !r->cancelled || (!r->sampled && !r->storage) ||
        !r->spv || r->spv_bytes < 20 || r->spv_bytes % 4 || r->spv[0] != 0x07230203 ||
        r->input_words != r->witness->input_words || r->input_words > 16 + 8 * RL_CI_SITES ||
        r->input_words % 8 || r->input_words < 16u + 8u * (r->sampled + r->storage))
        return "image_program";
    for (unsigned i = 0; i < 2; ++i) {
        const rl_orbis_gfx10_level *l = &r->witness->level[i];
        if ((i ? r->storage : r->sampled) != (l->slice_stride != 0))
            return "image_binding";
        if (r->bytes[i] != l->slice_stride || !!r->snapshot[i] != !!l->slice_stride)
            return "image_snapshot";
        if (l->slice_stride) {
            rl_orbis_gfx10_level checked;
            if (l->view.format != 20 || l->bytes != 4 || rl_orbis_gfx10_describe(&l->view, r->bytes[i], &checked) ||
                checked.slice_stride != l->slice_stride || checked.pitch != l->pitch || checked.rows != l->rows)
                return "image_layout";
        }
    }
    return r->cancelled() ? "image_cancelled" : NULL;
}

static VkImageUsageFlags ci_usage(unsigned i)
{
    return VK_IMAGE_USAGE_TRANSFER_DST_BIT | (i ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT :
                                                 VK_IMAGE_USAGE_SAMPLED_BIT);
}

static const char *ci_support(ci_job *j, const rl_ci_request *r)
{
    const rlvk_dev *v = j->common.v;
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)v->phys;
    PFN_vkGetPhysicalDeviceProperties properties = (PFN_vkGetPhysicalDeviceProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFormatProperties format = (PFN_vkGetPhysicalDeviceFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties image = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    j->create_view = (PFN_vkCreateImageView)DRAW_PROC(v, CreateImageView);
    j->destroy_view = (PFN_vkDestroyImageView)DRAW_PROC(v, DestroyImageView);
    if (!properties || !format || !image || !j->create_view || !j->destroy_view)
        return "image_entry_points";
    VkPhysicalDeviceProperties info;
    properties(phys, &info);
    const VkPhysicalDeviceLimits *limits = &info.limits;
    if (!r->local_size || r->local_size > max_local_x || r->local_size > limits->maxComputeWorkGroupSize[0] ||
        r->local_size > limits->maxComputeWorkGroupInvocations || !limits->maxBoundDescriptorSets ||
        limits->maxPerStageResources < 2u + r->sampled + r->storage ||
        limits->maxPerStageDescriptorStorageBuffers < 2 || limits->maxDescriptorSetStorageBuffers < 2 ||
        (r->sampled && (!limits->maxPerStageDescriptorSampledImages || !limits->maxDescriptorSetSampledImages)) ||
        (r->storage && (!limits->maxPerStageDescriptorStorageImages || !limits->maxDescriptorSetStorageImages)) ||
        r->input_words * 4 > limits->maxStorageBufferRange)
        return "image_limits";
    for (unsigned i = 0; i < 3; ++i)
        if (!r->grid[i] || r->grid[i] > limits->maxComputeWorkGroupCount[i])
            return "image_limits";
    VkFormatProperties features;
    format(phys, VK_FORMAT_R32_UINT, &features);
    VkFormatFeatureFlags flags = features.optimalTilingFeatures;
    if (!(flags & VK_FORMAT_FEATURE_TRANSFER_DST_BIT))
        return "image_transfer_dst";
    if (r->sampled && !(flags & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        return "image_sampled_format";
    if (r->storage && !(flags & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
        return "image_storage_format";
    if (r->storage && !(flags & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT))
        return "image_transfer_src";
    for (unsigned i = 0; i < 2; ++i) {
        if (!r->bytes[i])
            continue;
        VkImageFormatProperties caps;
        if (rl_vkdev_result(image(phys, VK_FORMAT_R32_UINT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                  ci_usage(i), 0, &caps)))
            return i ? "image_storage_usage" : "image_sampled_usage";
        const rl_orbis_gfx10_view *view = &r->witness->level[i].view;
        if (view->width > limits->maxImageDimension2D || view->height > limits->maxImageDimension2D ||
            view->width > caps.maxExtent.width || view->height > caps.maxExtent.height || !caps.maxExtent.depth ||
            !caps.maxMipLevels || !caps.maxArrayLayers || !(caps.sampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
            (uint64_t)view->width * view->height * 4 > caps.maxResourceSize)
            return "image_limits";
        j->plane[i].maximum = caps.maxResourceSize;
        j->plane[i].copy = (rlvk_buffer_image_copy){
            .imageExtent = { view->width, view->height, 1 },
            .imageSubresource = { .aspectMask = RLVK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1 }
        };
    }
    return NULL;
}

static const char *ci_allocate_plane(ci_job *j, unsigned i, rl_orbis_target_budget *budget)
{
    ci_plane *p = &j->plane[i];
    const rlvk_dev *v = j->common.v;
    rlvk_handle dev = v->device;
    rlvk_image_create_info info = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO, .imageType = RLVK_IMAGE_TYPE_2D, .format = RLVK_FORMAT_R32_UINT,
        .extent = p->copy.imageExtent, .mipLevels = 1, .arrayLayers = 1, .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL, .usage = ci_usage(i)
    };
    rlvk_handle handle;
    if (rl_vkdev_result(v->vkCreateImage(dev, &info, NULL, &handle)))
        return "image_create";
    p->image = handle;
    rlvk_memory_requirements req;
    v->vkGetImageMemoryRequirements(dev, p->image, &req);
    if (req.size > p->maximum)
        return "image_limits";
    if (req.size > budget->item || req.size > budget->device)
        return "image_budget";
    budget->device -= (size_t)req.size;
    int type = rl_vkdev_memory_type(v, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0)
        return "image_memory_type";
    rlvk_memory_allocate_info alloc = { .sType = RLVK_ST_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                        .memoryTypeIndex = (unsigned)type };
    if (rl_vkdev_result(v->vkAllocateMemory(dev, &alloc, NULL, &handle)))
        return "image_memory";
    p->memory = handle;
    if (rl_vkdev_result(v->vkBindImageMemory(dev, p->image, p->memory, 0)))
        return "image_bind";
    VkImageViewCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = (VkImage)p->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32_UINT,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkImageView made;
    if (rl_vkdev_result(j->create_view((VkDevice)(uintptr_t)dev, &view, NULL, &made)))
        return "image_view";
    p->view = made;
    size_t bytes = (size_t)info.extent.width * info.extent.height * 4;
    uint32_t usage = RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT | (i ? RLVK_BUFFER_USAGE_TRANSFER_DST_BIT : 0);
    if (bytes > budget->host)
        return "image_budget";
    if (!rl_vkdev_buf_make(v, &p->stage, bytes, usage, true, true))
        return "image_staging";
    if (p->stage.allocation > budget->host)
        return "image_budget";
    budget->host -= (size_t)p->stage.allocation;
    return NULL;
}

static int32_t ci_layout(unsigned i)
{
    return i ? RLVK_IMAGE_LAYOUT_GENERAL : RLVK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

static const char *ci_prepare(ci_job *j, const rl_ci_request *r, rlvk_handle *set)
{
    const char *why = ci_support(j, r);
    if (why)
        return why;
    rl_hw hw = { 0 };
    bool known = rl_hwprofile_get(&hw);
    const rlvk_dev *v = j->common.v;
    rl_orbis_target_budget budget = rl_orbis_target_limits(&v->mem, known ? hw.ram_mb : 0, !known || hw.shared_memory);
    for (unsigned i = 0; i < 2; ++i) {
        size_t bytes = r->bytes[i];
        if (bytes > budget.item || bytes > budget.host / (i + 1))
            return "image_budget";
        budget.host -= bytes * (i + 1);
    }
    rlvk_descriptor_set_layout_binding bindings[4];
    rlvk_descriptor_pool_size sizes[3] = { { .type = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 2 } };
    unsigned count = 2;
    for (unsigned i = 0; i < 2; ++i) {
        rlvk_buf *buf = &j->common.buf[i];
        if (!make_storage(v, buf, i ? r->input_words * 4 : 4, false))
            return "image_ssbo";
        if (buf->allocation > budget.host)
            return "image_budget";
        budget.host -= (size_t)buf->allocation;
        bindings[i] = (rlvk_descriptor_set_layout_binding){
            .binding = i, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1, .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT
        };
        if (!r->bytes[i])
            continue;
        why = ci_allocate_plane(j, i, &budget);
        if (why)
            return why;
        int32_t type = i ? RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE : RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        sizes[count - 1] = (rlvk_descriptor_pool_size){ .type = type, .descriptorCount = 1 };
        bindings[count++] = (rlvk_descriptor_set_layout_binding){
            .binding = i + 2, .descriptorType = type, .descriptorCount = 1, .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT
        };
    }
    if (!create_bound_pipeline(v, &j->common.program, r->spv, r->spv_bytes, count, bindings, false))
        return "image_pipeline";
    if (!compute_set(&j->common, count - 1, sizes, set))
        return "image_descriptors";
    for (unsigned i = 0; i < count; ++i) {
        unsigned binding = bindings[i].binding;
        rlvk_write_descriptor_set write = {
            .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = binding,
            .descriptorCount = 1, .descriptorType = bindings[i].descriptorType
        };
        rlvk_descriptor_buffer_info buffer;
        rlvk_descriptor_image_info image;
        if (binding < 2) {
            const rlvk_buf *buf = &j->common.buf[binding];
            buffer = (rlvk_descriptor_buffer_info){ .buffer = buf->buffer, .range = buf->size };
            write.pBufferInfo = &buffer;
        } else {
            const ci_plane *p = &j->plane[binding - 2];
            image = (rlvk_descriptor_image_info){ .imageView = (rlvk_handle)p->view, .imageLayout = ci_layout(binding - 2) };
            write.pImageInfo = &image;
        }
        v->vkUpdateDescriptorSets(v->device, 1, &write, 0, NULL);
    }
    return NULL;
}

static void ci_transition(const rlvk_dev *v, rlvk_handle cmd, const ci_plane *p,
                          uint32_t from, int32_t old, uint32_t src, uint32_t to, int32_t next, uint32_t dst)
{
    rlvk_image_memory_barrier barrier = {
        .sType = RLVK_ST_IMAGE_MEMORY_BARRIER, .srcAccessMask = src, .dstAccessMask = dst,
        .oldLayout = old, .newLayout = next, .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED, .image = p->image,
        .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    v->vkCmdPipelineBarrier(cmd, from, to, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static const char *ci_upload(ci_job *j, const rl_ci_request *r, rlvk_handle set)
{
    const rlvk_dev *v = j->common.v;
    memset(j->common.buf[0].map, 0, 4);
    memcpy(j->common.buf[1].map, r->witness->input, r->input_words * 4);
    for (unsigned i = 0; i < 2; ++i)
        if (!flush_compute(v, &j->common.buf[i]) || (r->bytes[i] && !flush_compute(v, &j->plane[i].stage)))
            return "image_flush";
    rlvk_handle cmd;
    if (!begin_compute(&j->common, set, &cmd))
        return "image_commands";
    const uint32_t transfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT, compute = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    for (unsigned i = 0; i < 2; ++i) {
        if (!r->bytes[i])
            continue;
        const ci_plane *p = &j->plane[i];
        ci_transition(v, cmd, p, RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, RLVK_IMAGE_LAYOUT_UNDEFINED, 0,
                      transfer, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_ACCESS_TRANSFER_WRITE_BIT);
        v->vkCmdCopyBufferToImage(cmd, p->stage.buffer, p->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &p->copy);
        ci_transition(v, cmd, p, transfer, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                      compute, ci_layout(i), i ? RLVK_ACCESS_SHADER_WRITE_BIT : RLVK_ACCESS_SHADER_READ_BIT);
    }
    v->vkCmdDispatch(cmd, r->grid[0], r->grid[1], r->grid[2]);
    if (r->storage) {
        const ci_plane *p = &j->plane[1];
        ci_transition(v, cmd, p, compute | transfer, RLVK_IMAGE_LAYOUT_GENERAL,
                      RLVK_ACCESS_SHADER_WRITE_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT,
                      transfer, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_ACCESS_TRANSFER_READ_BIT);
        v->vkCmdCopyImageToBuffer(cmd, p->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->stage.buffer, 1, &p->copy);
    }
    rlvk_memory_barrier host = { .sType = RLVK_ST_MEMORY_BARRIER,
                                 .srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT,
                                 .dstAccessMask = RLVK_ACCESS_HOST_READ_BIT };
    v->vkCmdPipelineBarrier(cmd, compute | transfer, RLVK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    if (rl_vkdev_result(v->vkEndCommandBuffer(cmd)))
        return "image_commands";
    if (r->cancelled())
        return "image_cancelled";
    if (rl_vkdev_lost())
        return "image_device_lost";
    return submit_compute(&j->common, cmd) == RLVK_SUCCESS ? NULL : "image_submit";
}

static uint64_t ci_stamp(const rl_ci_request *r)
{
    return r->cpu_ns ? r->cpu_ns() : 0;
}

static const char *ci_record(ci_job *j, const rl_ci_request *r, rl_ci_result *out)
{
    rlvk_handle set;
    const char *why = ci_prepare(j, r, &set);
    if (why)
        return why;
    uint64_t start = ci_stamp(r);
    for (unsigned i = 0; i < 2; ++i) {
        const rl_orbis_gfx10_level *level = &r->witness->level[i];
        const rlvk_buf *stage = &j->plane[i].stage;
        if (r->bytes[i] && !rl_orbis_gfx10_gather(level, r->snapshot[i], r->bytes[i], stage->map,
                                                  (size_t)stage->size, level->view.width * 4))
            return "image_gather";
    }
    uint64_t gathered = ci_stamp(r);
    out->gather = gathered - start;
    why = ci_upload(j, r, set);
    out->upload = ci_stamp(r) - gathered;
    return why;
}

static const char *ci_collect(const ci_job *j, const rl_ci_request *r, rl_ci_result *out)
{
    const rlvk_dev *v = j->common.v;
    if (r->cancelled())
        return "image_cancelled";
    if (rl_vkdev_read_begin(v, &j->common.buf[0]) != RLVK_SUCCESS)
        return "image_fault_read";
    uint32_t fault;
    memcpy(&fault, j->common.buf[0].map, sizeof fault);
    rl_vkdev_read_end();
    if (fault)
        return fault == 1 ? "image_witness_mismatch" : "image_shader_fault";
    if (!r->storage)
        return NULL;
    uint64_t start = ci_stamp(r);
    const rl_orbis_gfx10_level *level = &r->witness->level[1];
    const rlvk_buf *stage = &j->plane[1].stage;
    uint8_t *bytes = malloc(r->bytes[1]);
    if (!bytes)
        return "image_private_copy";
    memcpy(bytes, r->snapshot[1], r->bytes[1]);
    if (rl_vkdev_read_begin(v, stage) != RLVK_SUCCESS) {
        free(bytes);
        return "image_readback";
    }
    bool copied = rl_orbis_gfx10_scatter(level, stage->map, (size_t)stage->size, level->view.width * 4,
                                         bytes, r->bytes[1]);
    rl_vkdev_read_end();
    if (!copied) {
        free(bytes);
        return "image_scatter";
    }
    out->scatter = ci_stamp(r) - start;
    out->bytes = bytes;
    out->size = r->bytes[1];
    return NULL;
}

const char *rl_ci_run(const rl_ci_request *r, rl_ci_result *out)
{
    if (!out)
        return "image_result";
    *out = (rl_ci_result){ 0 };
    const char *why = ci_validate(r);
    if (why)
        return why;
    if (!registered)
        return "image_compute_registration";
    const rlvk_dev *v = rl_vkdev();
    if (missing_shader_int64)
        return "image_shader_int64";
    if (!v || rl_vkdev_lost())
        return "image_device";
    ci_job *j = calloc(1, sizeof *j);
    if (!j)
        return "image_job";
    j->common.v = v;
    rl_ci_result pending = { 0 };
    why = ci_record(j, r, &pending);
    if (!why) {
        uint64_t start = ci_stamp(r);
        rlvk_result waited = rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->common.fence, 1, UINT64_MAX));
        pending.wait = ci_stamp(r) - start;
        if (waited != RLVK_SUCCESS) {
            rl_vkdev_retire(&j->common.retired, ci_release);
            return "image_fence";
        }
        why = ci_collect(j, r, &pending);
    }
    ci_release(&j->common.retired);
    if (!why && r->cancelled())
        why = "image_cancelled";
    if (!why && rl_vkdev_lost())
        why = "image_device_lost";
    if (why)
        free(pending.bytes);
    else
        *out = pending;
    return why;
}
