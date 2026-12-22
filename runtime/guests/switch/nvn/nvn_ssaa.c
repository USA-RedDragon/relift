#include "nvn_memory.h"
#include "nvn_ssaa.h"

#include <string.h>

typedef struct {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    VkFormat format;
    VkExtent2D extent;
    bool busy, initialized;
} scratch;

typedef struct {
    scratch *large, *half;
    const vimg *guest;
} attachment;

static scratch pool[48];
static VkDeviceSize reserved, budget;
static uint32_t used, max_dim;
static struct {
    attachment a[MAX_RT + 1];
    VkExtent2D native;
    uint32_t scale;
} pass;

static void limits(void)
{
    VkPhysicalDeviceProperties p;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &p);
    max_dim = p.limits.maxImageDimension2D;
    if (max_dim > p.limits.maxFramebufferWidth)
        max_dim = p.limits.maxFramebufferWidth;
    if (max_dim > p.limits.maxFramebufferHeight)
        max_dim = p.limits.maxFramebufferHeight;
    if (max_dim > p.limits.maxViewportDimensions[0])
        max_dim = p.limits.maxViewportDimensions[0];
    if (max_dim > p.limits.maxViewportDimensions[1])
        max_dim = p.limits.maxViewportDimensions[1];
    for (uint32_t i = 0; i < g.memprops.memoryHeapCount; i++) {
        const VkMemoryHeap *h = &g.memprops.memoryHeaps[i];
        if ((h->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && h->size / 4 > budget)
            budget = h->size / 4;
    }
    if (budget > (2ull << 30))
        budget = 2ull << 30;
}

static scratch *acquire(VkFormat format, VkImageAspectFlags aspect, VkExtent2D size)
{
    for (uint32_t i = 0; i < used; i++) {
        scratch *s = &pool[i];
        if (!s->busy && s->format == format && s->extent.width == size.width && s->extent.height == size.height) {
            s->busy = true;
            return s;
        }
    }
    if (used == sizeof pool / sizeof pool[0] || reserved >= budget)
        return NULL;
    bool color = aspect == VK_IMAGE_ASPECT_COLOR_BIT;
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, format, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                (color ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                             VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                       : VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    if ((fp.optimalTilingFeatures & need) != need)
        return NULL;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                             .format = format, .extent = { size.width, size.height, 1 }, .mipLevels = 1,
                             .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      (color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) };
    scratch s = { .extent = size, .format = format, .busy = true };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &s.image) != VK_SUCCESS)
        return NULL;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, s.image, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size, .memoryTypeIndex = (uint32_t)type };
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s.image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                 .subresourceRange = { aspect, 0, 1, 0, 1 } };
    if (type < 0 || req.size > budget - reserved ||
        VK(vkAllocateMemory)(g.dev, &ai, NULL, &s.memory) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, s.image, s.memory, 0) != VK_SUCCESS ||
        VK(vkCreateImageView)(g.dev, &vi, NULL, &s.view) != VK_SUCCESS) {
        VK(vkDestroyImage)(g.dev, s.image, NULL);
        if (s.memory)
            VK(vkFreeMemory)(g.dev, s.memory, NULL);
        return NULL;
    }
    reserved += req.size;
    pool[used] = s;
    return &pool[used++];
}

static void initialize(scratch *s, VkImageAspectFlags aspect)
{
    if (s->initialized)
        return;
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = s->image,
                               .subresourceRange = { aspect, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, NULL, 0, NULL, 1, &b);
    s->initialized = true;
}

static void blit(VkImage src, VkExtent2D from, VkImage dst, VkExtent2D to, VkImageAspectFlags aspect, VkFilter filter)
{
    VkImageBlit b = { .srcSubresource = { aspect, 0, 0, 1 }, .dstSubresource = { aspect, 0, 0, 1 },
                      .srcOffsets = { { 0, 0, 0 }, { (int32_t)from.width, (int32_t)from.height, 1 } },
                      .dstOffsets = { { 0, 0, 0 }, { (int32_t)to.width, (int32_t)to.height, 1 } } };
    VK(vkCmdBlitImage)(g.cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &b, filter);
}

void nvn_ssaa_begin(const nvn_gfx *st, uint32_t scale, VkRenderingInfo *ri, VkRenderingAttachmentInfo *ca,
                    VkRenderingAttachmentInfo *da)
{
    if (!scale || !st->depth.v || !st->ncolor || !st->color[0].v || ri->layerCount != 1 || ri->pNext ||
        ri->pStencilAttachment || !ri->pDepthAttachment)
        return;
    if (!max_dim)
        limits();
    VkExtent2D size = ri->renderArea.extent;
    if (size.width > (max_dim * 2) / scale || size.height > (max_dim * 2) / scale ||
        (scale == 3 && ((size.width | size.height) & 1)))
        return;
    VkExtent2D large = { size.width * scale / 2, size.height * scale / 2 };
    memset(&pass, 0, sizeof pass);
    for (uint32_t i = 0; i < used; i++)
        pool[i].busy = false;
    for (uint32_t i = 0; i <= MAX_RT; i++) {
        if (i >= st->ncolor && i < MAX_RT)
            continue;
        const rt *t = i == MAX_RT ? &st->depth : &st->color[i];
        const vimg *v = t->v;
        if (!v)
            continue;
        VkImageAspectFlags aspect = i == MAX_RT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (t->level || t->layer || t->layers > 1 || v->d.target != 1 || v->d.samples > 1 || v->aspect != aspect ||
            v->d.width != size.width || v->d.height != size.height || (t->format && t->format != v->format))
            return;
        for (uint32_t j = 0; j < i; j++) {
            const vimg *old = pass.a[j].guest;
            if (old && (old->image == v->image || (old->storage < v->storage + v->d.size &&
                                                   v->storage < old->storage + old->d.size)))
                return;
        }
        attachment *a = &pass.a[i];
        a->guest = v;
        a->large = acquire(v->format, aspect, large);
        if (!a->large)
            return;
        if (scale == 8 && i < MAX_RT) {
            a->half = acquire(v->format, aspect, (VkExtent2D){ size.width * 2, size.height * 2 });
            if (!a->half)
                return;
        }
    }
    nvn_vk_barrier(g.cb);
    for (uint32_t i = 0; i <= MAX_RT; i++) {
        attachment *a = &pass.a[i];
        if (!a->large)
            continue;
        VkImageAspectFlags aspect = a->guest->aspect;
        initialize(a->large, aspect);
        if (a->half)
            initialize(a->half, aspect);
        (i == MAX_RT ? da : &ca[i])->imageView = a->large->view;
        blit(a->guest->image, size, a->large->image, large, aspect, VK_FILTER_NEAREST);
    }
    nvn_vk_barrier(g.cb);
    pass.scale = scale;
    pass.native = size;
    ri->renderArea.extent = large;
}

void nvn_ssaa_end(uint32_t writes)
{
    if (!pass.scale)
        return;
    for (uint32_t i = 0; i <= MAX_RT; i++) {
        const attachment *a = &pass.a[i];
        if (!a->large || !(writes & (1u << i)))
            continue;
        scratch *s = a->large;
        if (a->half) {
            blit(s->image, s->extent, a->half->image, a->half->extent, a->guest->aspect, VK_FILTER_LINEAR);
            nvn_vk_barrier(g.cb);
            s = a->half;
        }
        blit(s->image, s->extent, a->guest->image, pass.native, a->guest->aspect,
             i == MAX_RT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    nvn_vk_barrier(g.cb);
    pass.scale = 0;
}

void nvn_ssaa_viewports(VkViewport *vp, VkRect2D *sc, uint32_t count)
{
    uint32_t k = pass.scale;
    if (!k)
        return;
    float scale = (float)k * 0.5f;
    for (uint32_t i = 0; i < count; i++) {
        vp[i].x *= scale;
        vp[i].y *= scale;
        vp[i].width *= scale;
        vp[i].height *= scale;
        uint32_t x = (uint32_t)sc[i].offset.x, y = (uint32_t)sc[i].offset.y;
        sc[i].offset.x = (int32_t)(x * k / 2);
        sc[i].offset.y = (int32_t)(y * k / 2);
        sc[i].extent.width = (x + sc[i].extent.width) * k / 2 - x * k / 2;
        sc[i].extent.height = (y + sc[i].extent.height) * k / 2 - y * k / 2;
    }
}
