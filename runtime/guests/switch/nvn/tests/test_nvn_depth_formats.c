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

static void VKAPI_PTR no_d24s8(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *properties)
{
    actual_format_properties(phys, format, properties);
    if (format == VK_FORMAT_D24_UNORM_S8_UINT)
        properties->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
}

static uint32_t z24s8_ramp(uint32_t x, uint32_t y)
{
    return ((x * 977u + y * 7919u + 12345u) & 0xffffffu) << 8 | ((x * 31u + y * 17u + 5u) & 0xffu);
}

static vimg *z24s8_image(replay *r, uint64_t tex, nvn_tex_desc *d)
{
    if (!nvn_tex_layout(d) || !nvn_vk_can_image(d) || !nvn_texture_record(tex, d, NULL))
        return NULL;
    return nvn_vk_image(r, tex);
}

/** @brief The texels of v's two aspects, depth as its 24-bit value, joined into Z24S8 words. */
static bool z24s8_read(replay *r, vimg *v, uint32_t *words)
{
    uint64_t n = (uint64_t)v->d.width * v->d.height;
    staging out;
    if (!nvn_vk_readback_new(&out, n * 5) || !nvn_vk_begin(r))
        return false;
    VkBufferImageCopy regions[2] = {
        { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = { v->d.width, v->d.height, 1 } },
        { .bufferOffset = n * 4, .imageSubresource = { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 },
          .imageExtent = { v->d.width, v->d.height, 1 } },
    };
    nvn_vk_barrier(g.cb);
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 2, regions);
    nvn_vk_barrier(g.cb);
    bool ok = nvn_vk_flush(r) && VK(vkQueueWaitIdle)(g.queue) == VK_SUCCESS;
    const uint8_t *p = out.map;
    for (uint64_t i = 0; ok && i < n; i++) {
        uint32_t depth;
        memcpy(&depth, p + 4 * i, 4);
        if (v->format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
            float f;
            memcpy(&f, &depth, 4);
            depth = (uint32_t)(f * 16777215.0 + 0.5);
        }
        words[i] = (depth & 0xffffffu) << 8 | p[n * 4 + i];
    }
    nvn_vk_staging_free(&out);
    return ok;
}

/**
 * A 64x40 depth target and a 16x16 texture over its first bytes (other row layout): the texture's sync writes the
 * target back into guest bytes and fills itself from them, both as Z24S8 words.
 */
static void alias_z24s8(bool fallback)
{
    static rl_ctx c;
    static uint8_t mem[0x40000];
    nvn_test_guest_memory(mem, sizeof mem);
    static replay r;
    nvn_gfx st = { 0 };
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint64_t pool = 0x900 + fallback, at = 0x8000 + 0x10000 * fallback;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    nvn_tex_desc big = { .target = 1, .format = 53, .width = 64, .height = 40, .depth = 1, .levels = 1,
                         .pool = pool, .offset = at, .swizzle = { 6, 6, 6, 6 } };
    nvn_tex_desc small = big;
    small.width = small.height = 16;
    vimg *target = z24s8_image(&r, pool + 0x100, &big);
    vimg *tex = z24s8_image(&r, pool + 0x200, &small);
    CHECK(target && tex && target != tex);
    if (!target || !tex)
        return;
    CHECK(big.size <= 0x10000);
    CHECK_EQ(target->format, fallback ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT);
    CHECK_EQ(target->aspect, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);

    static uint32_t ramp[64 * 40], got[64 * 40], small_want[16 * 16];
    for (uint32_t y = 0; y < 40; y++)
        for (uint32_t x = 0; x < 64; x++)
            ramp[y * 64 + x] = z24s8_ramp(x, y);
    nvn_region all = { 0, 0, 0, 64, 40, 1 }, corner = { 0, 0, 0, 16, 16, 1 };
    CHECK(nvn_tex_guest_copy(&big, mem, target->storage, 0, 0, &all, (uint8_t *)ramp, true));
    CHECK(nvn_vk_fill_plain(&r, target));
    CHECK(nvn_vk_flush(&r));
    CHECK(z24s8_read(&r, target, got));
    CHECK(!memcmp(got, ramp, sizeof ramp));

    memset(mem + target->storage, 0, big.size);
    nvn_vk_written(target);
    CHECK(nvn_vk_image_sync(&r, tex) == tex);
    CHECK(nvn_vk_flush(&r));
    memset(got, 0, sizeof got);
    CHECK(nvn_tex_read(&big, mem + target->storage, 0, 0, &all, (uint8_t *)got));
    CHECK(!memcmp(got, ramp, sizeof ramp));
    CHECK(nvn_tex_read(&small, mem + tex->storage, 0, 0, &corner, (uint8_t *)small_want));
    memset(got, 0, sizeof got);
    CHECK(z24s8_read(&r, tex, got));
    CHECK(!memcmp(got, small_want, sizeof small_want));

    static const uint32_t words[4] = { 0xabcdef5au, 0x000000ffu, 0xffffff00u, 0x0123457fu };
    memcpy(mem + 0x3000, words, sizeof words);
    memset(mem + 0x3100, 0, sizeof words);
    nvn_region box = { 0, 0, 0, 4, 1, 1 };
    nvn_cmdset set = { .bytes = (uint8_t *)&box, .nbytes = sizeof box };
    r.s = &set;
    nvn_cmd in = { .op = NVN_CMD_COPY_BUFFER_TO_TEXTURE, .x = { 0, 0x3000, pool + 0x200, 0, NVN_SNAP | sizeof box } };
    CHECK_EQ(nvn_vk_cmd(&r, &in), RL_OK);
    CHECK(z24s8_read(&r, tex, got));
    CHECK(!memcmp(got, words, sizeof words));
    nvn_cmd out = { .op = NVN_CMD_COPY_TEXTURE_TO_BUFFER, .x = { 0, pool + 0x200, 0, NVN_SNAP | sizeof box, 0x3100 } };
    CHECK_EQ(nvn_vk_cmd(&r, &out), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK(!memcmp(mem + 0x3100, words, sizeof words));

    CHECK(nvn_vk_begin(&r));
    VkImageSubresourceRange range = { target->aspect, 0, 1, 0, 1 };
    VK(vkCmdClearDepthStencilImage)(g.cb, target->image, VK_IMAGE_LAYOUT_GENERAL,
                                    &(VkClearDepthStencilValue){ 1.0f, 0x5a }, 1, &range);
    nvn_vk_barrier(g.cb);
    nvn_vk_written(target);
    CHECK_EQ(nvn_vk_reading_buffer(&r, target->storage, big.size), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_tex_read(&big, mem + target->storage, 0, 0, &all, (uint8_t *)got));
    for (uint32_t i = 0; i < 64 * 40; i++)
        if (got[i] != 0xffffff5au) {
            t_note("texel %u: 0x%08x\n", i, got[i]);
            CHECK(false);
            break;
        }
}

static void run_alias_z24s8(bool fallback)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    void (*saved_properties)(void) = g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties];
    actual_format_properties = (PFN_vkGetPhysicalDeviceFormatProperties)saved_properties;
    VkFormatProperties props;
    actual_format_properties(g.phys, VK_FORMAT_D24_UNORM_S8_UINT, &props);
    if (!fallback && nvn_vk_depth24_pick(props.optimalTilingFeatures) != VK_FORMAT_D24_UNORM_S8_UINT) {
        t_note("the device has no D24S8: only the fallback runs\n");
        return;
    }
    if (fallback)
        g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))no_d24s8;
    nvn_vk_probe_depth_variants();
    alias_z24s8(fallback);
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = saved_properties;
    nvn_vk_probe_depth_variants();
}

TEST(nvn_depth_format_depth24_stencil8_alias_moves_z24s8_words) { run_alias_z24s8(false); }
TEST(nvn_depth_format_depth24_stencil8_float_fallback_moves_z24s8_words) { run_alias_z24s8(true); }
TEST(nvn_depth_format_stencil8_reads_an_independent_ramp) { run_depth_ramp(true, false); }
TEST(nvn_depth_format_depth24_reads_an_independent_ramp) { run_depth_ramp(false, false); }
TEST(nvn_depth_format_stencil8_falls_back_to_the_stencil_aspect) { run_depth_ramp(true, true); }
TEST(nvn_depth_format_depth24_falls_back_to_the_depth_aspect) { run_depth_ramp(false, true); }
