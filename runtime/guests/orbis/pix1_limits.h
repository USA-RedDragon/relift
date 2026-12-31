/** @file pix1_limits.h
 * @brief Device requirements shared by detached PIX1 recipes and private draws. */
#ifndef RL_ORBIS_PIX1_LIMITS_H
#define RL_ORBIS_PIX1_LIMITS_H

#include "draw.h"
#include "vkg_types.h"

/** @brief Combined descriptors count once as resources, but against both
 * descriptor classes. The sampler budget counts objects, not bindings. */
typedef struct {
    uint32_t slots, samplers, storage, colors;
    uint32_t other_samplers, other_images, other_buffers;
} pix1_layout_need;

static inline const char *pix1_layout_limits(const VkPhysicalDeviceLimits *l, pix1_layout_need n)
{
    uint64_t k = n.slots, buffers = n.storage;
#define PIX1_MIN(field, amount) if (l->field < (amount)) return "PIX1 " #field
    PIX1_MIN(maxBoundDescriptorSets, 2u);
    PIX1_MIN(maxSamplerAllocationCount, n.samplers);
    PIX1_MIN(maxPerStageDescriptorSamplers, k);
    PIX1_MIN(maxPerStageDescriptorSampledImages, k);
    PIX1_MIN(maxDescriptorSetSamplers, k + n.other_samplers);
    PIX1_MIN(maxDescriptorSetSampledImages, k + n.other_images);
    PIX1_MIN(maxPerStageDescriptorStorageBuffers, buffers);
    PIX1_MIN(maxDescriptorSetStorageBuffers, buffers + n.other_buffers);
    PIX1_MIN(maxFragmentOutputAttachments, n.colors);
    PIX1_MIN(maxColorAttachments, n.colors);
    PIX1_MIN(maxPerStageResources, k + buffers + n.colors);
    PIX1_MIN(maxFragmentCombinedOutputResources, buffers + n.colors);
    return NULL;
}

static inline const char *pix1_sample_limits(const VkPhysicalDeviceLimits *l, bool depth)
{
    if (depth && !(l->sampledImageDepthSampleCounts & VK_SAMPLE_COUNT_1_BIT))
        return "PIX1 sampledImageDepthSampleCounts";
    if (!depth && !(l->sampledImageColorSampleCounts & VK_SAMPLE_COUNT_1_BIT))
        return "PIX1 sampledImageColorSampleCounts";
    return NULL;
}

static inline const char *pix1_private_limits(const VkPhysicalDeviceLimits *l, pix1_layout_need n,
                                              VkExtent2D extent, uint32_t input_components, bool depth)
{
    const char *why = pix1_layout_limits(l, n);
    if (why)
        return why;
    PIX1_MIN(maxVertexOutputComponents, 4u);
    PIX1_MIN(maxFragmentInputComponents, input_components);
    PIX1_MIN(maxMemoryAllocationCount, n.storage + 1 + 2 * (1 + n.slots + depth));
    PIX1_MIN(maxFramebufferWidth, extent.width);
    PIX1_MIN(maxFramebufferHeight, extent.height);
    PIX1_MIN(maxFramebufferLayers, 1u);
    PIX1_MIN(maxImageArrayLayers, 1u);
    PIX1_MIN(maxViewports, 1u);
    PIX1_MIN(maxViewportDimensions[0], extent.width);
    PIX1_MIN(maxViewportDimensions[1], extent.height);
    if (l->viewportBoundsRange[0] > 0)
        return "PIX1 viewportBoundsRange[0]";
    PIX1_MIN(viewportBoundsRange[1], (float)(extent.width > extent.height ? extent.width : extent.height));
#undef PIX1_MIN
    if (!(l->framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT))
        return "PIX1 framebufferColorSampleCounts";
    if (depth && !(l->framebufferDepthSampleCounts & VK_SAMPLE_COUNT_1_BIT))
        return "PIX1 framebufferDepthSampleCounts";
    return n.slots ? pix1_sample_limits(l, false) : NULL;
}

static inline const char *pix1_image_limits(const VkImageFormatProperties *caps, uint32_t w, uint32_t h, uint64_t bytes)
{
#define PIX1_CAP(field, amount) if (caps->field < (amount)) return "PIX1 " #field
    PIX1_CAP(maxExtent.width, w);
    PIX1_CAP(maxExtent.height, h);
    PIX1_CAP(maxExtent.depth, 1u);
    PIX1_CAP(maxMipLevels, 1u);
    PIX1_CAP(maxArrayLayers, 1u);
    PIX1_CAP(maxResourceSize, bytes);
#undef PIX1_CAP
    return caps->sampleCounts & VK_SAMPLE_COUNT_1_BIT ? NULL : "PIX1 sampleCounts";
}

static inline const char *pix1_enabled(unsigned flags, bool integer64, bool writable)
{
    if (!(flags & RL_DRAW_VK12))
        return "PIX1 Vulkan 1.2";
    if (!integer64)
        return "PIX1 shaderInt64";
    if (!writable)
        return "PIX1 fragmentStoresAndAtomics not enabled";
    if (!(flags & RL_DRAW_RTE))
        return "PIX1 shaderRoundingModeRTEFloat32";
    if (!(flags & RL_DRAW_PRESERVE))
        return "PIX1 shaderSignedZeroInfNanPreserveFloat32";
    return NULL;
}

#endif
