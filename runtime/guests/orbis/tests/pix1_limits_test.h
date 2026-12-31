/** @file pix1_limits_test.h
 * @brief Lower one advertised bound on an otherwise real private draw. */
#include "pix1_limits.h"

static VkPhysicalDeviceLimits simulated;
static unsigned creations, allocations, queries, fail_plane, unsupported_plane;
static VkImageFormatProperties *short_caps;
static PFN_vkGetPhysicalDeviceProperties native_properties;
static PFN_vkGetPhysicalDeviceImageFormatProperties native_formats;

static void RLVK_CALL simulated_properties(VkPhysicalDevice phys, VkPhysicalDeviceProperties *out)
{
    native_properties(phys, out);
    out->limits = simulated;
}

static VkResult RLVK_CALL simulated_formats(VkPhysicalDevice phys, VkFormat format, VkImageType type,
                                           VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
                                           VkImageFormatProperties *out)
{
    VkResult status = native_formats(phys, format, type, tiling, usage, flags, out);
    if (status == VK_SUCCESS && ++queries == fail_plane) {
        if (short_caps)
            *out = *short_caps;
        else
            out->maxMipLevels = 0;
    }
    return queries == unsupported_plane && unsupported_plane ? VK_ERROR_FORMAT_NOT_SUPPORTED : status;
}

static rlvk_proc RLVK_CALL simulated_query(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (rlvk_proc)simulated_properties;
    if (!strcmp(name, "vkGetPhysicalDeviceImageFormatProperties"))
        return (rlvk_proc)simulated_formats;
    return real->gipa(instance, name);
}

static rlvk_result RLVK_CALL observed_buffer(rlvk_handle d, const rlvk_buffer_create_info *info,
                                            const void *callbacks, rlvk_handle *handle)
{
    ++creations;
    return real->vkCreateBuffer(d, info, callbacks, handle);
}

static rlvk_result RLVK_CALL observed_image(rlvk_handle d, const rlvk_image_create_info *info,
                                           const void *callbacks, rlvk_handle *handle)
{
    ++creations;
    return real->vkCreateImage(d, info, callbacks, handle);
}

static rlvk_result RLVK_CALL observed_allocation(rlvk_handle d, const rlvk_memory_allocate_info *info,
                                                const void *callbacks, rlvk_handle *handle)
{
    ++allocations;
    return real->vkAllocateMemory(d, info, callbacks, handle);
}

static bool simulate_limits(bool texture)
{
    if (!fixture(texture))
        return false;
    native_properties = (PFN_vkGetPhysicalDeviceProperties)real->gipa(real->instance, "vkGetPhysicalDeviceProperties");
    native_formats = (PFN_vkGetPhysicalDeviceImageFormatProperties)real->gipa(real->instance, "vkGetPhysicalDeviceImageFormatProperties");
    if (!native_properties || !native_formats)
        return false;
    VkPhysicalDeviceProperties info;
    native_properties((VkPhysicalDevice)(uintptr_t)real->phys, &info);
    simulated = info.limits;
    device.gipa = simulated_query;
    device.vkCreateBuffer = observed_buffer;
    device.vkCreateImage = observed_image;
    device.vkAllocateMemory = observed_allocation;
    return true;
}

static bool limit_stop(const char *expected)
{
    queries = 0;
    const char *why = run();
    fprintf(stderr, "PIXLIMIT expected=%s actual=%s allocations=%u submits=%u\n",
            expected, why ? why : "published", allocations, submits);
    return why && !strcmp(why, expected) && !creations && !allocations && !submits && !waits && !flushes && !invalidations &&
           unchanged() && rl_orbis_unchanged(base, sizeof seed, owner.ranges[0].token) &&
           (!pair_depth || rl_orbis_unchanged(base + sizeof seed, sizeof zseed / 2, owner.ranges[1].token));
}

TEST(orbis_pix_limits_rules)
{
    const unsigned features = RL_DRAW_VK12 | RL_DRAW_RTE | RL_DRAW_PRESERVE;
    CHECK(!pix1_enabled(features, true, true));
    CHECK(!strcmp(pix1_enabled(features, false, true), "PIX1 shaderInt64"));
    CHECK(!strcmp(pix1_enabled(features, true, false), "PIX1 fragmentStoresAndAtomics not enabled"));
    CHECK(!strcmp(pix1_enabled(features ^ RL_DRAW_VK12, true, true), "PIX1 Vulkan 1.2"));
    CHECK(!strcmp(pix1_enabled(features ^ RL_DRAW_RTE, true, true), "PIX1 shaderRoundingModeRTEFloat32"));
    CHECK(!strcmp(pix1_enabled(features ^ RL_DRAW_PRESERVE, true, true), "PIX1 shaderSignedZeroInfNanPreserveFloat32"));
    VkImageFormatProperties caps = { .maxExtent = { 17, 19, 1 }, .maxMipLevels = 1, .maxArrayLayers = 1,
        .sampleCounts = VK_SAMPLE_COUNT_1_BIT, .maxResourceSize = 17 * 19 * 8 };
    CHECK(!pix1_image_limits(&caps, 17, 19, 17 * 19 * 8));
#define SHORT_IMAGE(field) do { \
        --caps.field; \
        const char *why = pix1_image_limits(&caps, 17, 19, 17 * 19 * 8); \
        CHECK(why && !strcmp(why, "PIX1 " #field)); \
        ++caps.field; \
    } while (0)
    SHORT_IMAGE(maxExtent.width);
    SHORT_IMAGE(maxExtent.height);
    SHORT_IMAGE(maxExtent.depth);
    SHORT_IMAGE(maxMipLevels);
    SHORT_IMAGE(maxArrayLayers);
    SHORT_IMAGE(sampleCounts);
    SHORT_IMAGE(maxResourceSize);
#undef SHORT_IMAGE
    VkPhysicalDeviceLimits limits = { .maxBoundDescriptorSets = 2, .maxColorAttachments = 8,
        .maxPerStageDescriptorSamplers = 128, .maxPerStageDescriptorSampledImages = 128,
        .maxDescriptorSetSamplers = 129, .maxDescriptorSetSampledImages = 130, .maxSamplerAllocationCount = 128,
        .maxPerStageDescriptorStorageBuffers = 5, .maxDescriptorSetStorageBuffers = 8,
        .maxFragmentOutputAttachments = 8, .maxFragmentCombinedOutputResources = 13, .maxPerStageResources = 141 };
    pix1_layout_need need = { .slots = 128, .samplers = 128, .storage = 5, .colors = 8,
        .other_samplers = 1, .other_images = 2, .other_buffers = 3 };
    CHECK(!pix1_layout_limits(&limits, need));
#define SHORT_LAYOUT(field) do { \
        --limits.field; \
        const char *why = pix1_layout_limits(&limits, need); \
        CHECK(why && !strcmp(why, "PIX1 " #field)); \
        ++limits.field; \
    } while (0)
    SHORT_LAYOUT(maxBoundDescriptorSets);
    SHORT_LAYOUT(maxPerStageDescriptorSamplers);
    SHORT_LAYOUT(maxPerStageDescriptorSampledImages);
    SHORT_LAYOUT(maxDescriptorSetSamplers);
    SHORT_LAYOUT(maxDescriptorSetSampledImages);
    SHORT_LAYOUT(maxSamplerAllocationCount);
    SHORT_LAYOUT(maxPerStageDescriptorStorageBuffers);
    SHORT_LAYOUT(maxDescriptorSetStorageBuffers);
    SHORT_LAYOUT(maxPerStageResources);
    SHORT_LAYOUT(maxFragmentCombinedOutputResources);
    SHORT_LAYOUT(maxColorAttachments);
    SHORT_LAYOUT(maxFragmentOutputAttachments);
#undef SHORT_LAYOUT
}

TEST(orbis_pixvk_limits)
{
    CHECK(simulate_limits(true));
    simulated.maxFragmentInputComponents = 4;
    bool helper_counted = limit_stop("PIX1 maxFragmentInputComponents");
    CHECK(helper_counted);
    simulated.maxFragmentInputComponents = 5;
    size_t coord = 0, color = 0;
    for (size_t i = 5; i < row.fragment.count;) {
        unsigned n = fragment[i] >> 16;
        CHECK(n && n <= row.fragment.count - i);
        if ((fragment[i] & 65535) == 71 && n == 4) {
            if (fragment[i + 2] == 11 && fragment[i + 3] == 15)
                coord = i;
            if (fragment[i + 2] == 30 && !fragment[i + 3])
                color = i;
        }
        i += n;
    }
    CHECK(coord && color);
    fragment[coord + 3] = 17;
    CHECK(limit_stop("PIX1 fragment built-in"));
    fragment[coord + 3] = 15;
    fragment[color + 3] = 1;
    CHECK(limit_stop("PIX1 private location"));
    fragment[color + 3] = 0;
    uint32_t output = fragment[color + 1];
    fragment[color + 1] = fragment[coord + 1];
    CHECK(limit_stop("PIX1 private location"));
    fragment[color + 1] = output;
    simulated.maxVertexOutputComponents = 4;
    simulated.maxBoundDescriptorSets = simulated.maxPerStageDescriptorSampledImages = 2;
    simulated.maxDescriptorSetSampledImages = simulated.maxPerStageDescriptorSamplers = simulated.maxDescriptorSetSamplers = 2;
    simulated.maxSamplerAllocationCount = simulated.maxColorAttachments = simulated.maxFragmentOutputAttachments = 1;
    simulated.maxPerStageDescriptorStorageBuffers = simulated.maxDescriptorSetStorageBuffers = 4;
    simulated.maxPerStageResources = 7;
    simulated.maxFragmentCombinedOutputResources = 5;
    simulated.maxFramebufferWidth = simulated.maxFramebufferHeight = simulated.maxImageDimension2D = 64;
    simulated.maxViewportDimensions[0] = simulated.maxViewportDimensions[1] = 64;
    simulated.viewportBoundsRange[0] = 0;
    simulated.viewportBoundsRange[1] = 64;
    simulated.maxFramebufferLayers = simulated.maxImageArrayLayers = simulated.maxViewports = 1;
    simulated.framebufferColorSampleCounts = simulated.sampledImageColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    simulated.maxMemoryAllocationCount = 11;
    simulated.maxStorageBufferRange = 212;
#define SHORT(field) do { --simulated.field; CHECK(limit_stop("PIX1 " #field)); ++simulated.field; } while (0)
    SHORT(maxVertexOutputComponents);
    SHORT(maxBoundDescriptorSets);
    SHORT(maxPerStageDescriptorSampledImages);
    SHORT(maxDescriptorSetSampledImages);
    SHORT(maxPerStageDescriptorSamplers);
    SHORT(maxDescriptorSetSamplers);
    SHORT(maxSamplerAllocationCount);
    SHORT(maxPerStageDescriptorStorageBuffers);
    SHORT(maxDescriptorSetStorageBuffers);
    SHORT(maxPerStageResources);
    SHORT(maxFragmentCombinedOutputResources);
    SHORT(maxFramebufferWidth);
    SHORT(maxFramebufferHeight);
    SHORT(maxImageDimension2D);
    SHORT(maxViewportDimensions[0]);
    SHORT(maxViewportDimensions[1]);
    SHORT(viewportBoundsRange[1]);
    simulated.viewportBoundsRange[0] = 1;
    CHECK(limit_stop("PIX1 viewportBoundsRange[0]"));
    simulated.viewportBoundsRange[0] = 0;
    SHORT(maxFramebufferLayers);
    SHORT(maxImageArrayLayers);
    SHORT(maxViewports);
    SHORT(maxColorAttachments);
    SHORT(maxFragmentOutputAttachments);
    SHORT(framebufferColorSampleCounts);
    SHORT(sampledImageColorSampleCounts);
    SHORT(maxMemoryAllocationCount);
    SHORT(maxStorageBufferRange);
#undef SHORT
    for (fail_plane = 1; fail_plane <= 3; ++fail_plane)
        CHECK(limit_stop("PIX1 maxMipLevels") && queries == fail_plane);
    VkImageFormatProperties caps = { .maxExtent = { 1, 1, 1 }, .maxMipLevels = 1, .maxArrayLayers = 1,
        .sampleCounts = VK_SAMPLE_COUNT_1_BIT, .maxResourceSize = 4 };
    fail_plane = 3;
    short_caps = &caps;
#define INERT_SHORT(field) do { --caps.field; CHECK(limit_stop("PIX1 " #field)); ++caps.field; } while (0)
    INERT_SHORT(maxExtent.width);
    INERT_SHORT(maxExtent.height);
    INERT_SHORT(maxExtent.depth);
    INERT_SHORT(maxArrayLayers);
    INERT_SHORT(sampleCounts);
    INERT_SHORT(maxResourceSize);
#undef INERT_SHORT
    short_caps = NULL;
    fail_plane = 0;
    unsupported_plane = 1;
    CHECK(limit_stop("PIX1 RGBA8 usage"));
    unsupported_plane = 2;
    CHECK(limit_stop("PIX1 sampled RGBA8 usage"));
    unsupported_plane = queries = 0;
    CHECK(!run() && exact(true) && queries == 3 && submits == 1 && creations == 11 && allocations == 11);
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_pixvk_limits_depth)
{
    pair_depth = half_target = true;
    CHECK(simulate_limits(false));
    simulated.maxSamplerAllocationCount = simulated.sampledImageColorSampleCounts = 0;
    simulated.maxFragmentInputComponents = 0;
    CHECK(limit_stop("PIX1 maxFragmentInputComponents"));
    simulated.maxFragmentInputComponents = 1;
    simulated.framebufferDepthSampleCounts = 0;
    CHECK(limit_stop("PIX1 framebufferDepthSampleCounts"));
    simulated.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    fail_plane = 2;
    CHECK(limit_stop("PIX1 maxMipLevels") && queries == 2);
    fail_plane = 0;
    unsupported_plane = 1;
    CHECK(limit_stop("PIX1 RGBA16F usage"));
    unsupported_plane = 2;
    CHECK(limit_stop("PIX1 D32 usage"));
    unsupported_plane = 0;
    CHECK((fragment[5] & 65535) == 17 && (fragment[5] >> 16) == 2);
    uint32_t saved = fragment[6];
    fragment[6] = 5379;
    CHECK(limit_stop("PIX1 shaderDemoteToHelperInvocation"));
    fragment[6] = saved;
    queries = 0;
    simulated.maxMemoryAllocationCount = 8;
    CHECK(!run() && queries == 2 && submits == 1 && creations == 8 && allocations == 8);
    orbis_ci_test_device(NULL);
    rl_orbis_pm4_free(p);
}
