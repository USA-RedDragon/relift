static struct {
    VkImageFormatProperties limits;
    VkResult outcome;
    unsigned lookups, queries, requirements, allocations, destroys;
    bool missing, mismatch, padded;
} checked_probe;

static VkResult RLVK_CALL checked_image_query(VkPhysicalDevice phys, VkFormat format, VkImageType type,
                                              VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
                                              VkImageFormatProperties *properties)
{
    ++checked_probe.queries;
    if (phys != (VkPhysicalDevice)(uintptr_t)pipeline_device->phys || format != VK_FORMAT_R8G8B8A8_UNORM ||
        type != VK_IMAGE_TYPE_2D || tiling != VK_IMAGE_TILING_OPTIMAL || flags ||
        usage != (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        checked_probe.mismatch = true;
    *properties = checked_probe.limits;
    return checked_probe.outcome;
}

static rlvk_proc RLVK_CALL checked_image_proc(rlvk_handle instance, const char *name)
{
    if (strcmp(name, "vkGetPhysicalDeviceImageFormatProperties"))
        return pipeline_device->gipa(instance, name);
    ++checked_probe.lookups;
    if (instance != pipeline_device->instance)
        checked_probe.mismatch = true;
    if (checked_probe.missing)
        return NULL;
    return (rlvk_proc)checked_image_query;
}

static void RLVK_CALL checked_image_requirements(VkDevice device, VkImage image, VkMemoryRequirements *req)
{
    PFN_vkGetImageMemoryRequirements get = (PFN_vkGetImageMemoryRequirements)DRAW_PROC(pipeline_device, GetImageMemoryRequirements);
    ++checked_probe.requirements;
    get(device, image, req);
    if (checked_probe.padded && req->size < 129)
        req->size = 129;
}

static VkResult RLVK_CALL checked_image_allocate(VkDevice device, const VkMemoryAllocateInfo *info,
                                                 const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory)
{
    PFN_vkAllocateMemory allocate = (PFN_vkAllocateMemory)DRAW_PROC(pipeline_device, AllocateMemory);
    ++checked_probe.allocations;
    return allocate(device, info, callbacks, memory);
}

static void RLVK_CALL checked_image_destroy(rlvk_handle device, rlvk_handle image, const void *alloc)
{
    ++checked_probe.destroys;
    pipeline_device->vkDestroyImage(device, image, alloc);
}

TEST(pm4_checked_draw_image_limits)
{
#include "draw_triangle.inc"
    static const uint32_t pixel[] = {
#include "checked_width1.inc"
    };
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    CHECK(rl_vkdev_probe() == 1);
    pipeline_device = rl_vkdev();
    CHECK(pipeline_device && strstr(rl_vkdev_active_name(), "llvmpipe"));
    static rlvk_dev device;
    device = *pipeline_device;
    rl_orbis_draw_load(&device);
    device.gipa = checked_image_proc;
    device.vkCreateBuffer = count_stage;
    device.vkDestroyImage = checked_image_destroy;
    device.extra.entries[DRAW_SLOT_AllocateMemory] = (rlvk_proc)checked_image_allocate;
    device.extra.entries[DRAW_SLOT_GetImageMemoryRequirements] = (rlvk_proc)checked_image_requirements;
    const rl_checked_plan plan = { .device = &device, .vertex = quad, .vertex_bytes = sizeof quad,
        .pixel = pixel, .pixel_bytes = sizeof pixel, .width = 8, .height = 4, .abi = { { 0 }, { 0x10000, 3 } } };
    const uint32_t empty[12] = { 0 }, data[33] = { 7, 8, 1, 9, 0x4000 };
    const uint32_t expected[12] = { 1, 1, 7, 8, 1, 0, 0, 9, 0x3ffc, 0x13ffc, 3, 1 };
    uint32_t seed[32], pixels[32];
    for (unsigned i = 0; i < 32; ++i)
        seed[i] = 0x40112200u + i;
    const char *const reason[] = {
        "checked draw RGBA8 image format unsupported", "checked draw RGBA8 maxExtent.width",
        "checked draw RGBA8 maxExtent.height", "checked draw RGBA8 maxExtent.depth",
        "checked draw RGBA8 maxMipLevels", "checked draw RGBA8 maxArrayLayers",
        "checked draw RGBA8 sampleCounts", "checked draw RGBA8 maxResourceSize",
        "checked draw missing vkGetPhysicalDeviceImageFormatProperties", "checked draw RGBA8 image query failed",
        "checked draw RGBA8 maxResourceSize", NULL
    };
    for (unsigned i = 0; i < sizeof reason / sizeof *reason; ++i) {
        memset(&checked_probe, 0, sizeof checked_probe);
        checked_probe.limits = (VkImageFormatProperties){ .maxExtent = { 8, 4, 1 }, .maxMipLevels = 1,
            .maxArrayLayers = 1, .sampleCounts = VK_SAMPLE_COUNT_1_BIT, .maxResourceSize = UINT64_MAX };
        switch (i) {
        case 0: checked_probe.outcome = VK_ERROR_FORMAT_NOT_SUPPORTED; break;
        case 1: checked_probe.limits.maxExtent.width--; break;
        case 2: checked_probe.limits.maxExtent.height--; break;
        case 3: checked_probe.limits.maxExtent.depth--; break;
        case 4: checked_probe.limits.maxMipLevels--; break;
        case 5: checked_probe.limits.maxArrayLayers--; break;
        case 6: checked_probe.limits.sampleCounts = VK_SAMPLE_COUNT_2_BIT; break;
        case 7: checked_probe.limits.maxResourceSize = sizeof pixels - 1; break;
        case 8: checked_probe.missing = true; break;
        case 9: checked_probe.outcome = VK_ERROR_OUT_OF_HOST_MEMORY; break;
        case 10:
            checked_probe.padded = true;
            checked_probe.limits.maxResourceSize = sizeof pixels;
            break;
        }
        tile_stages = 0;
        rl_checked_result result;
        memset(&result, 0xcd, sizeof result);
        memset(pixels, 0xcd, sizeof pixels);
        const char *stop = rl_orbis_draw_checked(&plan, empty, 12, data, 33, seed, pixels, sizeof pixels, &result);
        CHECK_EQ(checked_probe.lookups, 1);
        CHECK_EQ(checked_probe.queries, !checked_probe.missing);
        CHECK(!checked_probe.mismatch);
        CHECK_EQ(checked_probe.requirements, checked_probe.padded || !reason[i]);
        CHECK_EQ(checked_probe.destroys, checked_probe.requirements);
        CHECK_EQ(checked_probe.allocations, !reason[i]);
        if (reason[i]) {
            CHECK(stop && !strcmp(stop, reason[i]));
            CHECK_EQ(tile_stages, 0);
            for (size_t b = 0; b < sizeof result; ++b)
                CHECK_EQ(((uint8_t *)&result)[b], 0xcd);
            for (unsigned b = 0; b < 32; ++b)
                CHECK_EQ(pixels[b], 0xcdcdcdcdu);
        } else {
            CHECK(!stop);
            CHECK_EQ(tile_stages, 1);
            CHECK_EQ(result.vertex_status, 0);
            CHECK_EQ(result.pixel_status, 0);
            CHECK(!memcmp(result.request, expected, sizeof expected));
            CHECK(!memcmp(pixels, seed, sizeof pixels));
        }
    }
}
