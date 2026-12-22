#include "nvn_memory.h"
#include "nvn_depth.h"
#include "nvn_priv.h"
#include "nvn_depth_bounds_spv.h"

#include <string.h>

float nvn_depth_bound(float value) { return value < 0 ? 0 : value > 1 ? 1 : value; }

bool nvn_depth_plan(nvn_pipe_key *k, const nvn_gfx *st, bool clamp, bool bounds, bool clip, bool zero_one)
{
    k->depth_clamp = k->depth_bounds = 0;
    if (st->rasterizer_discard)
        return true;
    if (st->depth_clamp) {
        if (!clamp) {
            if (!clip)
                return false;
            if (k->depth_test && k->depth != VK_FORMAT_UNDEFINED) {
                if (!zero_one)
                    return false;
                for (uint32_t i = 0; i <= st->last_viewport; i++) {
                    float a = st->depth_ranges[i][0], b = st->depth_ranges[i][1];
                    if (!((a == 0 && b == 1) || (a == 1 && b == 0)))
                        return false;
                }
            }
        }
        k->depth_clamp = clamp ? 1 : 2;
    }
    if (!st->depth_bounds || k->depth == VK_FORMAT_UNDEFINED)
        return true;
    if (bounds) {
        k->depth_bounds = 1;
        return true;
    }
    if (k->mesh_mode || k->stencil_test || (k->depth_test && k->depth_write) || k->samples > 1 || k->raster_samples)
        return false;
    if (k->depth == VK_FORMAT_D16_UNORM) {
        if (k->depth_test)
            return false;
        k->depth = VK_FORMAT_D32_SFLOAT_S8_UINT;
    } else if (k->depth == VK_FORMAT_D32_SFLOAT)
        k->depth = VK_FORMAT_D32_SFLOAT_S8_UINT;
    else if (k->depth != VK_FORMAT_D32_SFLOAT_S8_UINT && k->depth != VK_FORMAT_D24_UNORM_S8_UINT)
        return false;
    k->stencil = k->depth;
    k->stencil_test = 1;
    k->front_ops = k->back_ops = (VkStencilOpState){ .compareOp = VK_COMPARE_OP_EQUAL };
    return true;
}

bool nvn_depth_attachment(vimg *v, VkFormat format, VkExtent3D size)
{
    VkFormatProperties props;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, format, &props);
    if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return false;
    v->format = format;
    v->aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT)
        v->aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    v->d.width = size.width;
    v->d.height = size.height;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = size,
                             .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                             .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &v->image) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, v->image, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size, .memoryTypeIndex = (uint32_t)type };
    if (type < 0 || VK(vkAllocateMemory)(g.dev, &ai, NULL, &v->memory) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, v->image, v->memory, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = v->image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                 .subresourceRange = { v->aspect, 0, 1, 0, 1 } };
    return VK(vkCreateImageView)(g.dev, &vi, NULL, &v->view) == VK_SUCCESS;
}

typedef struct depth_scratch {
    vimg image;
    VkBuffer buffer;
    VkDeviceMemory memory;
    nvn_buffer_pass pass;
    uint64_t after;
    uint32_t pixels;
    bool expanded, initialized;
} depth_scratch;

typedef struct bounds_push {
    uint32_t count, bits, input_word;
    float lo, hi;
} bounds_push;

static void destroy_image(vimg *v)
{
    if (v->view)
        VK(vkDestroyImageView)(g.dev, v->view, NULL);
    if (v->image)
        VK(vkDestroyImage)(g.dev, v->image, NULL);
    if (v->memory)
        VK(vkFreeMemory)(g.dev, v->memory, NULL);
}

static void destroy_scratch(depth_scratch *s)
{
    nvn_buffer_pass_free(&s->pass);
    if (s->buffer)
        VK(vkDestroyBuffer)(g.dev, s->buffer, NULL);
    if (s->memory)
        VK(vkFreeMemory)(g.dev, s->memory, NULL);
    destroy_image(&s->image);
    memset(s, 0, sizeof *s);
}

static depth_scratch *scratch_for(VkFormat format, VkExtent3D size, bool expand)
{
    static depth_scratch cache[4];
    const uint64_t cap = 32ull << 20, count = (uint64_t)size.width * size.height;
    if (!count || count > cap)
        return NULL;
    uint64_t bytes = 4 * (count + (count + 3) / 4 + (expand ? (count + 1) / 2 : 0));
    if (bytes > g.max_storage_range)
        return NULL;
    uint64_t live = 0, finished = nvn_vk_finished();
    depth_scratch *slot = NULL;
    for (unsigned i = 0; i < sizeof cache / sizeof cache[0]; i++) {
        depth_scratch *s = &cache[i];
        if (s->image.format == format && s->image.d.width == size.width && s->image.d.height == size.height &&
            s->expanded == expand)
            return s;
        live += s->pixels;
        if (s->after <= finished && (!slot || s->after < slot->after))
            slot = s;
    }
    if (!slot)
        return NULL;
    live -= slot->pixels;
    destroy_scratch(slot);
    for (unsigned i = 0; live + count > cap && i < sizeof cache / sizeof cache[0]; i++) {
        if (cache[i].after <= finished && cache[i].pixels) {
            live -= cache[i].pixels;
            destroy_scratch(&cache[i]);
        }
    }
    if (live + count > cap)
        return NULL;
    if (!nvn_depth_attachment(&slot->image, format, size) || !nvn_vk_gpu_buffer(&slot->buffer, &slot->memory, bytes) ||
        !nvn_buffer_pass_make(&slot->pass, slot->buffer, bytes, nvn_depth_bounds_spv, sizeof nvn_depth_bounds_spv,
                              sizeof(bounds_push))) {
        destroy_scratch(slot);
        return NULL;
    }
    slot->pixels = (uint32_t)count;
    slot->expanded = expand;
    return slot;
}

bool nvn_depth_snapshot(replay *r, nvn_depth_mask *mask, VkFormat format)
{
    const rt *t = &r->st->depth;
    vimg *src = t->v;
    uint32_t w = src->d.width >> t->level, h = src->d.height >> t->level;
    VkExtent3D size = { w ? w : 1, h ? h : 1, 1 };
    if ((src->sync_pending && !nvn_vk_image_sync(r, src)) || !nvn_vk_begin(r))
        return false;
    depth_scratch *s = scratch_for(format, size, src->format == VK_FORMAT_D16_UNORM);
    if (!s)
        return false;
    mask->owner = s;
    mask->image = s->image;
    s->after = nvn_vk_fence_seq();
    uint32_t count = s->pixels;
    bounds_push push = { .count = count,
                         .bits = s->expanded ? 16 : src->format == VK_FORMAT_D24_UNORM_S8_UINT ? 24 : 32,
                         .input_word = s->expanded ? count + (count + 3) / 4 : 0,
                         .lo = nvn_depth_bound(r->st->depth_bounds_range[0]),
                         .hi = nvn_depth_bound(r->st->depth_bounds_range[1]) };
    nvn_vk_barrier(g.cb);
    if (!s->initialized) {
        VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .image = s->image.image, .subresourceRange = { s->image.aspect, 0, 1, 0, 1 } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, NULL, 0, NULL, 1, &barrier);
        s->initialized = true;
    }
    VkBufferImageCopy copy = { .bufferOffset = 4ull * push.input_word,
                               .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, t->level, t->layer, 1 },
                               .imageExtent = size };
    VK(vkCmdCopyImageToBuffer)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, s->buffer, 1, &copy);
    nvn_vk_barrier(g.cb);
    uint32_t groups = (count + 255) / 256, x = groups < 32768 ? groups : 32768;
    nvn_buffer_pass_run(g.cb, &s->pass, &push, sizeof push, x, (groups + x - 1) / x);
    nvn_vk_barrier(g.cb);
    copy.bufferOffset = 0;
    copy.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 };
    VkBufferImageCopy parts[2] = { copy, copy };
    parts[1].bufferOffset = 4ull * count;
    parts[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    VK(vkCmdCopyBufferToImage)(g.cb, s->buffer, s->image.image, VK_IMAGE_LAYOUT_GENERAL, 2, parts);
    nvn_vk_barrier(g.cb);
    return true;
}

bool nvn_depth_release(replay *r, nvn_depth_mask *mask)
{
    (void)r;
    if (mask->owner) {
        nvn_vk_end_rendering();
        mask->owner->after = nvn_vk_fence_seq();
    } else {
        if (mask->data.map)
            nvn_vk_staging_free(&mask->data);
        destroy_image(&mask->image);
    }
    memset(mask, 0, sizeof *mask);
    return true;
}
