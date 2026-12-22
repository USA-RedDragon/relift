/**
 * @file test_nvn_depth_formats.c
 * @brief Read back independent stencil and depth ramps from native and fallback NVN textures.
 */
#include "hos.h"
#include "nvn_test_vm.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <math.h>
#include <string.h>

static PFN_vkGetPhysicalDeviceFormatProperties actual_format_properties;
static PFN_vkCreateImageView actual_create_view;
static VkImageAspectFlags sampled_aspect;

static void VKAPI_PTR restricted_formats(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *properties)
{
    actual_format_properties(phys, format, properties);
    if (format == VK_FORMAT_S8_UINT || format == VK_FORMAT_X8_D24_UNORM_PACK32)
        properties->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
}

static VkResult VKAPI_PTR record_sampled_aspect(VkDevice device, const VkImageViewCreateInfo *ci,
                                                  const VkAllocationCallbacks *alloc, VkImageView *view)
{
    sampled_aspect = ci->subresourceRange.aspectMask;
    return actual_create_view(device, ci, alloc, view);
}

static void read_ramp(bool stencil, bool restricted)
{
    uint32_t guest_format = stencil ? 0x31 : 0x33;
    VkFormat native = stencil ? VK_FORMAT_S8_UINT : VK_FORMAT_X8_D24_UNORM_PACK32;
    VkImageAspectFlags logical = stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    VkFormatProperties props;
    actual_format_properties(g.phys, native, &props);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    bool fallback = restricted || (props.optimalTilingFeatures & need) != need;
    VkImageAspectFlags aspect;
    VkFormat host = nvn_vk_format(guest_format, &aspect);
    CHECK_EQ(host, fallback ? VK_FORMAT_D32_SFLOAT_S8_UINT : native);
    CHECK_EQ(aspect, fallback ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : logical);

    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    static replay r;
    nvn_gfx st = { 0 };
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint64_t pool = 0x100 + guest_format * 4 + restricted;
    uint64_t tex = pool + 0x100;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    nvn_tex_desc d = { .target = 4, .format = guest_format, .width = 4, .height = 4, .depth = 4, .levels = 1,
                       .pool = pool, .offset = 0x4000 + 8192 * restricted, .swizzle = { 6, 6, 6, 6 } };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_vk_can_image(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    CHECK_EQ(v->format, host);
    CHECK_EQ(v->aspect, aspect);
    CHECK(v->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);

    void (*saved_view)(void) = g.fns.f[VKG_vkCreateImageView];
    actual_create_view = (PFN_vkCreateImageView)saved_view;
    g.fns.f[VKG_vkCreateImageView] = (void (*)(void))record_sampled_aspect;
    sampled_aspect = 0;
    VkImageView view = nvn_vk_view(v, VK_IMAGE_VIEW_TYPE_2D_ARRAY, NULL);
    g.fns.f[VKG_vkCreateImageView] = saved_view;
    CHECK(view != NULL);
    CHECK_EQ(sampled_aspect, logical);

    /* Different values and opposite order for depth and stencil distinguish copying the wrong aspect. */
    const VkClearDepthStencilValue clear[4] = { { 0.125f, 0xdf }, { 0.375f, 0x91 }, { 0.625f, 0x45 }, { 0.875f, 0x12 } };
    staging out;
    CHECK(nvn_vk_readback_new(&out, 16));
    CHECK(nvn_vk_begin(&r));
    for (uint32_t layer = 0; layer < 4; layer++) {
        VkImageSubresourceRange range = { aspect, 0, 1, layer, 1 };
        VK(vkCmdClearDepthStencilImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &clear[layer], 1, &range);
    }
    nvn_vk_barrier(g.cb);
    VkBufferImageCopy regions[4];
    for (uint32_t layer = 0; layer < 4; layer++)
        regions[layer] = (VkBufferImageCopy){ .bufferOffset = 4 * layer, .imageSubresource = { logical, 0, layer, 1 },
                                             .imageExtent = { 1, 1, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 4, regions);
    nvn_vk_barrier(g.cb);
    bool complete = nvn_vk_flush(&r);
    uint32_t readback[4];
    memcpy(readback, out.map, sizeof readback);
    nvn_vk_staging_free(&out);
    CHECK(complete);
    for (uint32_t layer = 0; layer < 4; layer++) {
        if (stencil) {
            CHECK_EQ(readback[layer] & 0xff, clear[layer].stencil);
        } else {
            float depth;
            if (fallback)
                memcpy(&depth, &readback[layer], sizeof depth);
            else
                depth = (readback[layer] & 0xffffff) / 16777215.f;
            CHECK(fabsf(depth - clear[layer].depth) <= 2e-7f);
        }
    }
    if (fallback) {
        /* A raw guest upload must not pretend a single-aspect payload holds two Vulkan planes. */
        CHECK(!nvn_vk_fill_plain(&r, v));
        CHECK(!nvn_vk_store_plain(&r, v));
    }
}

static void run_depth_ramp(bool stencil, bool restricted)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    void (*saved_properties)(void) = g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties];
    actual_format_properties = (PFN_vkGetPhysicalDeviceFormatProperties)saved_properties;
    if (restricted)
        g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))restricted_formats;
    nvn_vk_probe_depth_variants();
    read_ramp(stencil, restricted);
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = saved_properties;
    nvn_vk_probe_depth_variants();
}

TEST(nvn_depth_format_stencil8_reads_an_independent_ramp) { run_depth_ramp(true, false); }
TEST(nvn_depth_format_depth24_reads_an_independent_ramp) { run_depth_ramp(false, false); }
TEST(nvn_depth_format_stencil8_falls_back_to_the_stencil_aspect) { run_depth_ramp(true, true); }
TEST(nvn_depth_format_depth24_falls_back_to_the_depth_aspect) { run_depth_ramp(false, true); }
