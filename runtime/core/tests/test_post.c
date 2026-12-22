/**
 * @file test_post.c
 * @brief The core picture pipeline: its Vulkan declarations (vkmin.h, with the
 * presenter's) match the API's,
 * with every option off a window shows the frame it was given, byte for
 * byte, the FXAA pass on the host's device keeps flat pictures byte for
 * byte and matches the C reference, and SMAA at every preset keeps flat
 * pictures and softens only the pixels along edges, and an upscaler stage
 * runs first and sets the size the anti-aliasing passes and the window get.
 */
#include "runner.h"

#include "fsr1_ref.h"
#include "fxaa_ref.h"
#include "png.h"
#include "hostlib.h"
#include "postgpu.h"
#include "vkmin.h"

#include <relift/frame.h>
#include <relift/grade.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if __has_include(<vulkan/vulkan.h>)
#include <vulkan/vulkan.h>

#define SAME(ours, theirs)                                                                                           \
    _Static_assert(sizeof(ours) == sizeof(theirs), #ours " has the size of " #theirs)
#define AT(ours, theirs, f)                                                                                          \
    _Static_assert(offsetof(ours, f) == offsetof(theirs, f), #ours "." #f " is where " #theirs " has it")

SAME(rlvk_application_info, VkApplicationInfo);
AT(rlvk_application_info, VkApplicationInfo, apiVersion);
SAME(rlvk_instance_create_info, VkInstanceCreateInfo);
AT(rlvk_instance_create_info, VkInstanceCreateInfo, ppEnabledExtensionNames);
SAME(rlvk_queue_family_properties, VkQueueFamilyProperties);
SAME(rlvk_memory_properties, VkPhysicalDeviceMemoryProperties);
AT(rlvk_memory_properties, VkPhysicalDeviceMemoryProperties, memoryHeaps);
SAME(rlvk_extension_properties, VkExtensionProperties);
SAME(rlvk_device_queue_create_info, VkDeviceQueueCreateInfo);
SAME(rlvk_device_create_info, VkDeviceCreateInfo);
AT(rlvk_device_create_info, VkDeviceCreateInfo, pEnabledFeatures);
SAME(rlvk_buffer_create_info, VkBufferCreateInfo);
AT(rlvk_buffer_create_info, VkBufferCreateInfo, usage);
SAME(rlvk_memory_requirements, VkMemoryRequirements);
SAME(rlvk_memory_allocate_info, VkMemoryAllocateInfo);
SAME(rlvk_mapped_memory_range, VkMappedMemoryRange);
SAME(rlvk_shader_module_create_info, VkShaderModuleCreateInfo);
AT(rlvk_shader_module_create_info, VkShaderModuleCreateInfo, pCode);
SAME(rlvk_descriptor_set_layout_binding, VkDescriptorSetLayoutBinding);
SAME(rlvk_descriptor_set_layout_create_info, VkDescriptorSetLayoutCreateInfo);
SAME(rlvk_push_constant_range, VkPushConstantRange);
SAME(rlvk_pipeline_layout_create_info, VkPipelineLayoutCreateInfo);
SAME(rlvk_pipeline_shader_stage_create_info, VkPipelineShaderStageCreateInfo);
SAME(rlvk_compute_pipeline_create_info, VkComputePipelineCreateInfo);
AT(rlvk_compute_pipeline_create_info, VkComputePipelineCreateInfo, layout);
AT(rlvk_compute_pipeline_create_info, VkComputePipelineCreateInfo, basePipelineIndex);
SAME(rlvk_descriptor_pool_size, VkDescriptorPoolSize);
SAME(rlvk_descriptor_pool_create_info, VkDescriptorPoolCreateInfo);
SAME(rlvk_descriptor_set_allocate_info, VkDescriptorSetAllocateInfo);
SAME(rlvk_descriptor_buffer_info, VkDescriptorBufferInfo);
SAME(rlvk_write_descriptor_set, VkWriteDescriptorSet);
AT(rlvk_write_descriptor_set, VkWriteDescriptorSet, pBufferInfo);
SAME(rlvk_command_pool_create_info, VkCommandPoolCreateInfo);
SAME(rlvk_command_buffer_allocate_info, VkCommandBufferAllocateInfo);
SAME(rlvk_command_buffer_begin_info, VkCommandBufferBeginInfo);
SAME(rlvk_memory_barrier, VkMemoryBarrier);
SAME(rlvk_buffer_copy, VkBufferCopy);
SAME(rlvk_submit_info, VkSubmitInfo);
AT(rlvk_submit_info, VkSubmitInfo, pSignalSemaphores);
SAME(rlvk_fence_create_info, VkFenceCreateInfo);
SAME(rlvk_surface_capabilities, VkSurfaceCapabilitiesKHR);
AT(rlvk_surface_capabilities, VkSurfaceCapabilitiesKHR, supportedUsageFlags);
SAME(rlvk_surface_format, VkSurfaceFormatKHR);
SAME(rlvk_swapchain_create_info, VkSwapchainCreateInfoKHR);
AT(rlvk_swapchain_create_info, VkSwapchainCreateInfoKHR, imageExtent);
AT(rlvk_swapchain_create_info, VkSwapchainCreateInfoKHR, oldSwapchain);
SAME(rlvk_present_info, VkPresentInfoKHR);
AT(rlvk_present_info, VkPresentInfoKHR, pResults);
SAME(rlvk_image_create_info, VkImageCreateInfo);
AT(rlvk_image_create_info, VkImageCreateInfo, initialLayout);
SAME(rlvk_image_memory_barrier, VkImageMemoryBarrier);
AT(rlvk_image_memory_barrier, VkImageMemoryBarrier, subresourceRange);
SAME(rlvk_buffer_image_copy, VkBufferImageCopy);
AT(rlvk_buffer_image_copy, VkBufferImageCopy, imageExtent);
SAME(rlvk_image_blit, VkImageBlit);
AT(rlvk_image_blit, VkImageBlit, dstOffsets);
SAME(rlvk_clear_color, VkClearColorValue);
SAME(rlvk_semaphore_create_info, VkSemaphoreCreateInfo);
_Static_assert(RLVK_ST_SWAPCHAIN_CREATE_INFO_KHR == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, "sType");
_Static_assert(RLVK_ST_PRESENT_INFO_KHR == VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, "sType");
_Static_assert(RLVK_ST_IMAGE_MEMORY_BARRIER == VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, "sType");
_Static_assert(RLVK_ST_IMAGE_CREATE_INFO == VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, "sType");
_Static_assert(RLVK_ST_SEMAPHORE_CREATE_INFO == VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, "sType");
_Static_assert(RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, "layout");
_Static_assert(RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, "layout");
_Static_assert(RLVK_FORMAT_B8G8R8A8_SRGB == VK_FORMAT_B8G8R8A8_SRGB, "format");
_Static_assert(RLVK_FORMAT_R8G8B8A8_UNORM == VK_FORMAT_R8G8B8A8_UNORM, "format");
_Static_assert(RLVK_ERROR_OUT_OF_DATE_KHR == VK_ERROR_OUT_OF_DATE_KHR, "result");
_Static_assert(RLVK_SUBOPTIMAL_KHR == VK_SUBOPTIMAL_KHR, "result");
_Static_assert(RLVK_ERROR_SURFACE_LOST_KHR == VK_ERROR_SURFACE_LOST_KHR, "result");
_Static_assert(RLVK_PRESENT_MODE_MAILBOX_KHR == VK_PRESENT_MODE_MAILBOX_KHR, "mode");
SAME(rlvk_descriptor_image_info, VkDescriptorImageInfo);
SAME(rlvk_sampler_create_info, VkSamplerCreateInfo);
AT(rlvk_sampler_create_info, VkSamplerCreateInfo, unnormalizedCoordinates);
SAME(rlvk_image_subresource_range, VkImageSubresourceRange);
SAME(rlvk_image_view_create_info, VkImageViewCreateInfo);
AT(rlvk_image_view_create_info, VkImageViewCreateInfo, subresourceRange);
SAME(rlvk_subgroup_properties, VkPhysicalDeviceSubgroupProperties);
_Static_assert(RLVK_ST_IMAGE_VIEW_CREATE_INFO == VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, "sType");
_Static_assert(RLVK_ST_SAMPLER_CREATE_INFO == VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, "sType");
_Static_assert(RLVK_ST_PHYSICAL_DEVICE_PROPERTIES_2 == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, "sType");
_Static_assert(RLVK_ST_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,
               "sType");
_Static_assert(RLVK_FORMAT_R16G16B16A16_SFLOAT == VK_FORMAT_R16G16B16A16_SFLOAT, "format");
_Static_assert(RLVK_FORMAT_R32G32_SFLOAT == VK_FORMAT_R32G32_SFLOAT, "format");
_Static_assert(RLVK_FORMAT_R8G8_UNORM == VK_FORMAT_R8G8_UNORM, "format");
_Static_assert(RLVK_FORMAT_R16G16_SFLOAT == VK_FORMAT_R16G16_SFLOAT, "format");
_Static_assert(RLVK_FORMAT_R32_UINT == VK_FORMAT_R32_UINT, "format");
_Static_assert(RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, "descriptor type");
_Static_assert(RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, "descriptor type");
_Static_assert(RLVK_SUBGROUP_FEATURE_QUAD_BIT == VK_SUBGROUP_FEATURE_QUAD_BIT, "subgroup feature");
_Static_assert(RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO == VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, "sType");
_Static_assert(RLVK_ST_WRITE_DESCRIPTOR_SET == VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, "sType");
_Static_assert(RLVK_ST_MEMORY_BARRIER == VK_STRUCTURE_TYPE_MEMORY_BARRIER, "sType");
_Static_assert(RLVK_ST_COMMAND_BUFFER_BEGIN_INFO == VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, "sType");
_Static_assert(RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, "sType");
_Static_assert(RLVK_ST_FENCE_CREATE_INFO == VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, "sType");
_Static_assert(RLVK_ST_MAPPED_MEMORY_RANGE == VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, "sType");
_Static_assert(RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, "descriptor type");
_Static_assert(RLVK_PIPELINE_STAGE_HOST_BIT == VK_PIPELINE_STAGE_HOST_BIT, "stage");
_Static_assert(RLVK_ACCESS_HOST_READ_BIT == VK_ACCESS_HOST_READ_BIT, "access");
_Static_assert(RLVK_ERROR_EXTENSION_NOT_PRESENT == VK_ERROR_EXTENSION_NOT_PRESENT, "result");
_Static_assert(RLVK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR == VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
               "flag");
_Static_assert(RLVK_API_VERSION_1_0 == VK_API_VERSION_1_0, "version");
#endif

#define W 96
#define H 72

/** @brief A picture with edges in every direction: a dark diagonal stair, a bright disc and color bands. */
static void scene(uint8_t *rgb)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = rgb + (y * W + x) * 3;
            int dx = x - 64, dy = y - 30;
            if (dx * dx + dy * dy < 400) {
                p[0] = 250, p[1] = 230, p[2] = 40;
            } else if (x * 2 > y * 3 + 10) {
                p[0] = 20, p[1] = 40, p[2] = 120;
            } else {
                p[0] = (uint8_t)(x * 2), p[1] = (uint8_t)(160 + (y & 8) * 8), p[2] = 90;
            }
        }
}

/** @brief rl_post_apply on a W by H picture, which must come back W by H. */
static const uint8_t *apply(const uint8_t *rgb)
{
    uint32_t w = 0, h = 0;
    const uint8_t *out = rl_post_apply(rgb, W, H, &w, &h);
    return w == W && h == H ? out : NULL;
}

/** @brief Whether the pipeline runs on this host (a Vulkan loader and a device with a compute queue); else only the off
 * path is tested. */
static bool have_vulkan(void)
{
    static uint8_t tiny[4 * 4 * 3];
    rl_settings_reset();
    rl_settings_declare_runtime();
    bool ok = rl_hostlib_vulkan_gipa() && rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK;
    uint32_t w = 0, h = 0;
    ok = ok && rl_post_apply(tiny, 4, 4, &w, &h) != tiny;
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!ok)
        printf("    (no Vulkan device: the passes are not run)\n");
    return ok;
}

static const uint8_t *g_shown;
static uint8_t g_shown_copy[W * H * 3];

static void fake_present(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    (void)w, (void)sw, (void)sh;
    g_shown = rgb;
    memcpy(g_shown_copy, rgb, (size_t)width * height * 3);
}

static const rl_window_backend g_fake = { .name = "fake", .present_rgb = fake_present };

TEST(post_off_a_window_shows_the_frame_it_was_given)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    static uint8_t rgb[W * H * 3];
    scene(rgb);
    rl_window win = { .b = &g_fake };
    CHECK(rl_window_present_rgb_shown(&win, rgb, W, H, W * 2, H * 2));
    CHECK(g_shown == rgb);
    CHECK(memcmp(g_shown_copy, rgb, sizeof rgb) == 0);
    if (have_vulkan()) {
        CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
        CHECK(rl_window_present_rgb_shown(&win, rgb, W, H, W, H));
        CHECK(g_shown != rgb);
        CHECK(memcmp(g_shown_copy, rgb, sizeof rgb) != 0);
        CHECK(rl_settings_set("picture.aa", "off") == RL_SETTING_OK);
        CHECK(rl_window_present_rgb(&win, rgb, W, H));
        CHECK(g_shown == rgb);
        CHECK(memcmp(g_shown_copy, rgb, sizeof rgb) == 0);
    }
    rl_settings_reset();
}

TEST(post_with_every_option_off_gives_the_frame_itself)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    static uint8_t rgb[W * H * 3];
    scene(rgb);
    CHECK(apply(rgb) == rgb);
    CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.aa", "off") == RL_SETTING_OK);
    CHECK(apply(rgb) == rgb);
    rl_settings_reset();
}

TEST(post_cmaa2_keeps_a_flat_picture_byte_for_byte)
{
    if (!have_vulkan())
        return;
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_settings_set("picture.upscaler", "off");
    rl_settings_set("picture.aa", "off");
    static uint8_t rgb[W * H * 3];
    for (size_t i = 0; i < sizeof rgb; i++)
        rgb[i] = (uint8_t)(i % 3 * 70 + 13);
    CHECK(rl_settings_set("picture.aa", "cmaa2") == RL_SETTING_OK);
    const uint8_t *out = apply(rgb);
    CHECK(out != rgb);
    CHECK(memcmp(out, rgb, sizeof rgb) == 0);
    rl_settings_reset();
}

/** @brief Reads tests/data/cmaa2/<name>_<kind>.png as RGB; NULL when missing. */
static uint8_t *cmaa2_png(const char *name, const char *kind, uint32_t *w, uint32_t *h)
{
    char path[512];
    snprintf(path, sizeof path, "%.*s/data/cmaa2/%s_%s.png", (int)(strrchr(__FILE__, '/') ? strrchr(__FILE__, '/') - __FILE__ : 0),
             __FILE__, name, kind);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    static uint8_t buf[1 << 16];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    uint8_t *rgba = rl_png_read_rgba(buf, n, w, h);
    if (!rgba)
        return NULL;
    uint8_t *rgb = malloc((size_t)*w * *h * 3);
    for (size_t i = 0; rgb && i < (size_t)*w * *h; i++)
        memcpy(rgb + 3 * i, rgba + 4 * i, 3);
    free(rgba);
    return rgb;
}

/*
 * CMAA2's output against Intel's own shader: the references are the output of the unmodified CMAA2.hlsl (version 2.3,
 * runtime/third_party/cmaa2, the HIGH preset, luma edge detection, sRGB input and output) compiled by glslang's HLSL
 * front end and run on a GPU in the original's pass order. Three pictures: a hard diagonal (256x144), a disk on a
 * gradient (255x143) and a checker with one-pixel strokes (255x143), odd sizes included. Color matches within 1 except the outer three pixels.
 */
TEST(post_cmaa2_matches_intels_shader_on_three_pictures)
{
    if (!have_vulkan())
        return;
    static const char *const names[] = { "diag", "disk", "checker" };
    for (int k = 0; k < 3; k++) {
        rl_settings_reset();
        rl_settings_declare_runtime();
        rl_settings_set("picture.upscaler", "off");
        rl_settings_set("picture.aa", "off");
        uint32_t w = 0, h = 0, rw = 0, rh = 0;
        uint8_t *in = cmaa2_png(names[k], "in", &w, &h), *want = cmaa2_png(names[k], "ref", &rw, &rh);
        CHECK(in && want && w == rw && h == rh);
        if (!in || !want) {
            free(in);
            free(want);
            continue;
        }
        CHECK(rl_settings_set("picture.aa", "cmaa2") == RL_SETTING_OK);
        uint32_t ow = 0, oh = 0;
        const uint8_t *got = rl_post_apply(in, w, h, &ow, &oh);
        CHECK(got != in && ow == w && oh == h);
        int worst = 0, off = 0, changed = 0;
        for (size_t i = 0; got && i < (size_t)w * h * 3; i++) {
            /* The outer three rows and columns differ on purpose: a Load outside the picture is black in Direct3D, so
             * the original blends a white border pixel toward black; relift reads the nearest pixel instead. */
            size_t x = i / 3 % w, y = i / 3 / w;
            if (x < 3 || y < 3 || x + 3 > w || y + 3 > h)
                continue;
            int d = abs((int)got[i] - (int)want[i]);
            worst = d > worst ? d : worst;
            off += d > 0;
            changed += got[i] != in[i];
        }
        printf("    cmaa2 %s %ux%u: %d bytes changed from the input, %d differ from Intel's shader, by at most %d (the outer three pixels aside)\n", names[k], w,
               h, changed, off, worst);
        CHECK(changed > 0);
        CHECK(worst <= 1);
        free(in);
        free(want);
        rl_settings_reset();
    }
}

/** @brief Scalar reference for AMD's CasSetup and CasFilter (ffx_cas.h, MIT), no scaling, exact math,
 * green coefficients. The window's sRGB bytes become linear before filtering. */
static void cas_reference(const uint8_t *src, uint8_t *dst, float strength)
{
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int p = y * W + x;
            int taps[] = { p, y ? p - W : p, x ? p - 1 : p, x + 1 < W ? p + 1 : p, y + 1 < H ? p + W : p };
            float lo = 1, hi = 0, v[5][3];
            for (int i = 0; i < 5; i++) {
                for (int c = 0; c < 3; c++) {
                    float s = src[taps[i] * 3 + c] / 255.0f;
                    v[i][c] = s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
                }
                lo = fminf(lo, v[i][1]);
                hi = fmaxf(hi, v[i][1]);
            }
            float weight = hi > 0 ? -sqrtf(fminf(lo, 1 - hi) / hi) / (8 - 3 * strength) : 0;
            for (int c = 0; c < 3; c++) {
                float sum = v[1][c] + v[2][c] + v[3][c] + v[4][c];
                float l = (v[0][c] + weight * sum) / (1 + 4 * weight);
                l = fminf(1, fmaxf(0, l));
                float s = l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
                dst[3 * p + c] = (uint8_t)lroundf(s * 255);
            }
        }
    }
}

TEST(post_cas_matches_reference_alone_and_after_smaa)
{
    if (!have_vulkan())
        return;
    static uint8_t src[W * H * 3], want[W * H * 3], before[W * H * 3];
    for (size_t i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)((i * 13 + i / 31) % 256);
    memset(src, 0, W * 9);
    for (int aa = 0; aa < 2; aa++) {
        CHECK(rl_settings_set("picture.aa", aa ? "smaa" : "off") == RL_SETTING_OK);
        CHECK(rl_settings_set("picture.sharpening", "off") == RL_SETTING_OK);
        memcpy(before, apply(src), sizeof before);
        CHECK(rl_settings_set("picture.sharpening", "cas") == RL_SETTING_OK);
        CHECK(rl_settings_set("picture.sharpness", "0") == RL_SETTING_OK);
        CHECK(memcmp(apply(src), before, sizeof before) == 0);
        for (int s = 1; s <= 2; s++) {
            CHECK(rl_settings_set("picture.sharpness", s == 1 ? "50" : "100") == RL_SETTING_OK);
            CHECK(rl_post_gpu_wanted());
            cas_reference(before, want, s * 0.5f);
            const uint8_t *got = apply(src);
            CHECK(got && memcmp(got, before, sizeof before) != 0);
            int worst = 0;
            for (size_t i = 0; i < sizeof src; i++) {
                int d = abs((int)got[i] - (int)want[i]);
                worst = d > worst ? d : worst;
            }
            printf("    CAS (SMAA %d, strength %.1f) vs reference: max error %d\n", aa, s * 0.5, worst);
            CHECK(worst <= 1);
        }
    }
    rl_settings_reset();
}

TEST(post_rcas_matches_the_fsr1_reference_without_scaling)
{
    if (!have_vulkan())
        return;
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    static uint8_t src[W * H * 3], want[W * H * 3];
    for (size_t i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)(30 + (i * 7 + i / 13) % 190);
    CHECK(rl_settings_set("picture.sharpening", "rcas") == RL_SETTING_OK);
    for (int s = 0; s < 2; s++) {
        CHECK(rl_settings_set("picture.sharpness", s ? "100" : "50") == RL_SETTING_OK);
        rcas_ref(src, want, W, H, s ? 0.0f : 1.0f);
        const uint8_t *got = apply(src);
        CHECK(got && memcmp(got, src, sizeof src) != 0);
        int worst = 0;
        for (size_t i = 0; i < sizeof src; i++) {
            int d = abs((int)got[i] - (int)want[i]);
            worst = d > worst ? d : worst;
        }
        printf("    RCAS vs reference: max error %d\n", worst);
        CHECK(worst <= 1);
    }
    rl_settings_reset();
}

TEST(post_fxaa_keeps_a_flat_picture_byte_for_byte)
{
    if (!have_vulkan())
        return;
    rl_settings_reset();
    rl_settings_declare_runtime();
    static uint8_t rgb[W * H * 3];
    for (size_t i = 0; i < sizeof rgb; i++)
        rgb[i] = (uint8_t)(i % 3 * 70 + 13);
    CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
    const uint8_t *out = apply(rgb);
    CHECK(out != rgb);
    CHECK(memcmp(out, rgb, sizeof rgb) == 0);
    rl_settings_reset();
}

TEST(post_fxaa_matches_the_c_reference)
{
    if (!have_vulkan())
        return;
    rl_settings_reset();
    rl_settings_declare_runtime();
    static uint8_t in[W * H * 3], want[W * H * 3];
    scene(in);
    CHECK(fxaa_ref(in, want, W, H));
    CHECK(memcmp(in, want, sizeof in) != 0);
    CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
    const uint8_t *got = apply(in);
    CHECK(got != in);
    int worst = 0, off = 0;
    for (size_t i = 0; i < sizeof in; i++) {
        int d = abs((int)got[i] - (int)want[i]);
        worst = d > worst ? d : worst;
        off += d > 0;
    }
    printf("    fxaa vs reference: %d of %zu bytes differ, by at most %d\n", off, sizeof in, worst);
    CHECK(worst <= 2);
    CHECK(off * 100 <= (int)sizeof in);
    rl_settings_reset();
}

/** @brief One pixel of the colour vision correction in C: linear light, the error moved onto the opponent axis at 0.75,
 * chroma compressed into the gamut, luminance kept. */
static void cv_ref(const uint8_t *in, uint8_t *out, int mode)
{
    const float wr = 0.2126f, wg = 0.7152f, wb = 0.0722f, yellow = -wb / (1.0f - wb);
    float c[3];
    for (int i = 0; i < 3; i++) {
        float v = in[i] / 255.0f;
        c[i] = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
    }
    float r = c[0], g = c[1], b = c[2];
    float error = mode == 1 ? 0.847714f * (r - g) + 0.204868f * (b - g)
                : mode == 2 ? 0.632678f * (r - g) + 0.227968f * (b - g)
                            : -0.004733f * (r - g) + 0.696100f * (b - g);
    float axis[3] = { yellow, yellow, 1.0f };
    if (mode == 3)
        axis[0] = 1.0f, axis[1] = -wr / wg, axis[2] = 0.0f;
    float y = wr * r + wg * g + wb * b, low = 1e9f, high = -1e9f;
    for (int i = 0; i < 3; i++) {
        c[i] += 0.75f * error * axis[i] - y;
        low = c[i] < low ? c[i] : low;
        high = c[i] > high ? c[i] : high;
    }
    float scale = fminf(1.0f, fminf(y / fmaxf(-low, 1e-9f), (1.0f - y) / fmaxf(high, 1e-9f)));
    for (int i = 0; i < 3; i++) {
        float v = fminf(fmaxf(y + fmaxf(scale, 0.0f) * c[i], 0.0f), 1.0f);
        v = v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
        out[i] = (uint8_t)(v * 255.0f + 0.5f);
    }
}

TEST(post_colour_vision_matches_the_c_reference_alone_and_after_fxaa)
{
    if (!have_vulkan())
        return;
    static uint8_t in[W * H * 3], want[W * H * 3];
    for (int mode = 1; mode <= 3; mode++) {
        rl_settings_reset();
        rl_settings_declare_runtime();
        CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
        scene(in);
        for (size_t i = 0; i < sizeof in; i += 3)
            cv_ref(in + i, want + i, mode);
        CHECK(memcmp(in, want, sizeof in) != 0);
        CHECK(rl_settings_set("picture.colour_vision", mode == 1 ? "protan" : mode == 2 ? "deutan" : "tritan") ==
              RL_SETTING_OK);
        const uint8_t *got = apply(in);
        CHECK(got != in);
        int worst = 0;
        for (size_t i = 0; i < sizeof in; i++) {
            int d = abs((int)got[i] - (int)want[i]);
            worst = d > worst ? d : worst;
        }
        printf("    colour vision %d vs reference: at most %d off\n", mode, worst);
        CHECK(worst <= 2);
        CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
        CHECK(apply(in) != in);
    }
    rl_settings_reset();
}

TEST(post_colour_vision_keeps_greys_and_is_off_by_default)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    static uint8_t rgb[W * H * 3];
    for (size_t i = 0; i < sizeof rgb; i++)
        rgb[i] = (uint8_t)(i / 3 % 251);
    CHECK_EQ(rl_setting_enum("picture.colour_vision"), RL_POST_CV_OFF);
    CHECK(apply(rgb) == rgb);
    if (have_vulkan()) {
        CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
        CHECK(rl_settings_set("picture.colour_vision", "protan") == RL_SETTING_OK);
        const uint8_t *out = apply(rgb);
        CHECK(out != rgb);
        int worst = 0;
        for (size_t i = 0; i < sizeof rgb; i++) {
            int d = abs((int)out[i] - (int)rgb[i]);
            worst = d > worst ? d : worst;
        }
        CHECK(worst <= 1);
    }
    rl_settings_reset();
}

TEST(post_smaa_keeps_flat_pictures_and_softens_only_edges)
{
    if (!have_vulkan())
        return;
    static const char *const presets[] = { "low", "medium", "high", "ultra" };
    static uint8_t flat[W * H * 3], in[W * H * 3];
    for (size_t i = 0; i < sizeof flat; i++)
        flat[i] = (uint8_t)(i % 3 * 70 + 13);
    scene(in);
    for (int q = 0; q < 4; q++) {
        rl_settings_reset();
        rl_settings_declare_runtime();
        CHECK(rl_settings_set("picture.aa", "smaa") == RL_SETTING_OK);
        CHECK(rl_settings_set("picture.aa_quality", presets[q]) == RL_SETTING_OK);
        const uint8_t *out = apply(flat);
        CHECK(out != flat);
        CHECK(memcmp(out, flat, sizeof flat) == 0);
        out = apply(in);
        int changed = 0, far = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                size_t i = ((size_t)y * W + (size_t)x) * 3;
                if (!memcmp(out + i, in + i, 3))
                    continue;
                changed++;
                bool edge = false;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int nx = x + dx, ny = y + dy;
                        if (nx >= 0 && ny >= 0 && nx < W && ny < H &&
                            memcmp(in + ((size_t)ny * W + (size_t)nx) * 3, in + i, 3))
                            edge = true;
                    }
                far += !edge;
            }
        printf("    smaa %s: %d pixels changed, %d away from an edge\n", presets[q], changed, far);
        CHECK(changed > H);
        CHECK(far == 0);
    }
    rl_settings_reset();
}

typedef struct fake_stage {
    int starts, plans, records;
    uint32_t in_w, in_h;
    void(RLVK_CALL *fill)(rlvk_handle cmd, rlvk_handle buffer, rlvk_size offset, rlvk_size size, uint32_t data);
} fake_stage;

#define FILL 0xff336699u

static bool fake_start(void *user, const rl_post_device *d)
{
    fake_stage *f = user;
    f->starts++;
    void *(RLVK_CALL *gdpa)(rlvk_handle, const char *) = (void *(RLVK_CALL *)(rlvk_handle, const char *))d->get_device_proc_addr;
    f->fill = (void(RLVK_CALL *)(rlvk_handle, rlvk_handle, rlvk_size, rlvk_size, uint32_t))gdpa(d->device, "vkCmdFillBuffer");
    return f->fill != NULL && d->device && d->queue;
}

static bool fake_plan(void *user, uint32_t w, uint32_t h, uint32_t *ow, uint32_t *oh)
{
    fake_stage *f = user;
    f->plans++;
    *ow = w * 2;
    *oh = h * 2;
    return true;
}

static void fake_record(void *user, uint64_t cmd, uint64_t in, uint64_t out, uint32_t w, uint32_t h, uint32_t ow,
                        uint32_t oh)
{
    fake_stage *f = user;
    (void)in;
    f->records++;
    f->in_w = w;
    f->in_h = h;
    f->fill(cmd, out, 0, (rlvk_size)ow * oh * 4, FILL);
}

static const rl_post_stage g_fake_stage = { "fake", fake_start, fake_plan, fake_record };

TEST(post_an_upscaler_runs_first_and_sets_the_size)
{
    if (!have_vulkan())
        return;
    rl_settings_reset();
    rl_settings_declare_runtime();
    static uint8_t rgb[W * H * 3];
    scene(rgb);
    fake_stage f = { 0 };
    rl_post_set_upscaler(&g_fake_stage, &f);
    for (int aa = 0; aa < 3; aa++) {
        CHECK(rl_settings_set("picture.aa", aa == 0 ? "off" : aa == 1 ? "fxaa" : "smaa") == RL_SETTING_OK);
        uint32_t w = 0, h = 0;
        const uint8_t *out = rl_post_apply(rgb, W, H, &w, &h);
        CHECK(out != rgb);
        CHECK_EQ(w, 2 * W);
        CHECK_EQ(h, 2 * H);
        CHECK_EQ(f.in_w, W);
        CHECK_EQ(f.in_h, H);
        bool flat = true;
        for (uint32_t i = 0; out && i < w * h; i++)
            flat = flat && out[3 * i] == 0x99 && out[3 * i + 1] == 0x66 && out[3 * i + 2] == 0x33;
        CHECK(flat);
    }
    CHECK_EQ(f.starts, 1);
    CHECK_EQ(f.records, 3);
    rl_post_set_upscaler(NULL, NULL);
    CHECK(rl_settings_set("picture.aa", "off") == RL_SETTING_OK);
    uint32_t w = 0, h = 0;
    CHECK(rl_post_apply(rgb, W, H, &w, &h) == rgb);
    CHECK_EQ(w, W);
    CHECK_EQ(h, H);
    rl_settings_reset();
}

/** @brief A w by h RGBA picture of vertical stripes, 2 pixels red and 2 blue, rows stride w * 4. */
static uint8_t *stripes(uint32_t w, uint32_t h)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    for (uint32_t i = 0; px && i < w * h; i++) {
        bool red = (i % w) / 2 % 2 == 0;
        px[i * 4] = red ? 255 : 0;
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = red ? 0 : 255;
        px[i * 4 + 3] = 255;
    }
    return px;
}

TEST(post_sides_black_and_blurred_cover_only_the_sides)
{
    const uint32_t w = 64, h = 16;
    float x0 = 1.0f;
    rl_post_sides(0.0f, RL_SIDES_BLACK);
    CHECK_EQ(rl_post_sides_now(&x0), RL_SIDES_OFF);
    CHECK(x0 == 0.0f);
    rl_post_sides(0.9f, RL_SIDES_BLACK);
    CHECK_EQ(rl_post_sides_now(&x0), RL_SIDES_BLACK);
    CHECK(x0 == 0.5f);
    CHECK_EQ(rl_post_sides_width(0.25f, 64), 16u);
    CHECK_EQ(rl_post_sides_width(0.5f, 7), 3u);
    uint8_t *ref = stripes(w, h), *px = stripes(w, h);
    CHECK(ref && px);
    if (!ref || !px)
        goto out;
    rl_post_sides(0.0f, RL_SIDES_OFF);
    rl_post_sides_apply(px, w, h, w * 4, false);
    CHECK(!memcmp(px, ref, (size_t)w * h * 4));
    rl_post_sides(0.25f, RL_SIDES_BLACK);
    rl_post_sides_apply(px, w, h, w * 4, false);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *a = px + ((size_t)y * w + x) * 4, *b = ref + ((size_t)y * w + x) * 4;
            if (x < 16 || x >= 48)
                CHECK(a[0] == 0 && a[1] == 0 && a[2] == 0);
            else
                CHECK(!memcmp(a, b, 4));
        }
    memcpy(px, ref, (size_t)w * h * 4);
    rl_post_sides(0.25f, RL_SIDES_BLUR);
    rl_post_sides_apply(px, w, h, w * 4, false);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *a = px + ((size_t)y * w + x) * 4, *b = ref + ((size_t)y * w + x) * 4;
            if (x < 16 || x >= 48) {
                CHECK(a[0] > 100 && a[0] < 155 && a[2] > 100 && a[2] < 155);
                CHECK(a[3] == 255);
            } else {
                CHECK(!memcmp(a, b, 4));
            }
        }
out:
    rl_post_sides(0.0f, RL_SIDES_OFF);
    free(ref);
    free(px);
}

/** @brief grade.comp in C: one picture of w by h RGB888 pixels, the neighbours clamped at the edges. */
static void grade_ref(const uint8_t *in, uint8_t *out, int w, int h, const rl_grade *g)
{
    static const float wt[3] = { 0.2126f, 0.7152f, 0.0722f };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float c[3];
            for (int k = 0; k < 3; k++)
                c[k] = (float)in[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)k] / 255.0f;
            if (g->sharpness > 0.0f) {
                float avg[3] = { 0, 0, 0 };
                static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
                for (int n = 0; n < 4; n++) {
                    int nx = x + dx[n] < 0 ? 0 : x + dx[n] >= w ? w - 1 : x + dx[n];
                    int ny = y + dy[n] < 0 ? 0 : y + dy[n] >= h ? h - 1 : y + dy[n];
                    for (int k = 0; k < 3; k++)
                        avg[k] += (float)in[((size_t)ny * (size_t)w + (size_t)nx) * 3 + (size_t)k] / 255.0f;
                }
                float d = 0;
                for (int k = 0; k < 3; k++)
                    d += (c[k] - 0.25f * avg[k]) * wt[k];
                d = fminf(fmaxf(d * g->sharpness, -0.045f), 0.045f);
                for (int k = 0; k < 3; k++)
                    c[k] += d;
            }
            for (int k = 0; k < 3; k++) {
                float v = fminf(fmaxf(c[k], 0.0f), 1.0f);
                v = v * g->exposure / (1.0f + (g->exposure - 1.0f) * v);
                v = fminf(fmaxf((255.0f * v - g->levels[0]) / (g->levels[1] - g->levels[0]), 0.0f), 1.0f);
                v = fminf(fmaxf((v + 0.5f * (g->lift[k] - 1.0f) * (1.0f - v)) * g->gain[k], 0.0f), 1.0f);
                c[k] = powf(v, 1.0f / g->gamma[k]);
            }
            float luma = c[0] * wt[0] + c[1] * wt[1] + c[2] * wt[2], centered = luma - 0.5f;
            float contrast_luma = 0.5f + centered / (0.5f + fabsf(centered));
            float film_luma = luma * luma * (3.0f - 2.0f * luma);
            for (int k = 0; k < 3; k++)
                c[k] += (contrast_luma - luma) * g->contrast + (film_luma - luma) * g->film;
            luma = c[0] * wt[0] + c[1] * wt[1] + c[2] * wt[2];
            float hi = fmaxf(c[0], fmaxf(c[1], c[2])), lo = fminf(c[0], fminf(c[1], c[2]));
            float s = g->saturation * (1.0f + g->vibrance * (1.0f - fminf(fmaxf(hi - lo, 0.0f), 1.0f)));
            for (int k = 0; k < 3; k++) {
                float v = fminf(fmaxf(luma + (c[k] - luma) * s, 0.0f), 1.0f);
                out[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)k] = (uint8_t)(v * 255.0f + 0.5f);
            }
        }
}

static int worst_diff(const uint8_t *a, const uint8_t *b, size_t n)
{
    int worst = 0;
    for (size_t i = 0; i < n; i++) {
        int d = abs((int)a[i] - (int)b[i]);
        worst = d > worst ? d : worst;
    }
    return worst;
}

TEST(post_grade_is_off_by_default_and_neutral_numbers_change_nothing)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    rl_grade_drop();
    static uint8_t in[W * H * 3];
    scene(in);
    CHECK_EQ(rl_setting_enum("picture.grade"), RL_GRADE_OFF);
    CHECK(apply(in) == in);
    rl_grade neutral;
    rl_grade_neutral(&neutral);
    rl_grade_ask(&neutral);
    CHECK(apply(in) == in);
    rl_grade_drop();
    rl_settings_reset();
}

TEST(post_grade_matches_the_c_reference_for_built_in_looks_and_a_mods_grade)
{
    if (!have_vulkan())
        return;
    static uint8_t in[W * H * 3], want[W * H * 3];
    scene(in);
    for (int look = 0; look < 4; look++) {
        rl_settings_reset();
        rl_settings_declare_runtime();
        CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
        rl_grade_drop();
        rl_grade g;
        rl_grade_neutral(&g);
        if (look < 2) {
            CHECK(rl_settings_set("picture.grade", look ? "cool" : "warm") == RL_SETTING_OK);
            g.gain[look ? 2 : 0] = look ? 1.04f : 1.04f;
            if (look) {
                g.gain[0] = 0.95f;
                g.gain[2] = 1.04f;
                g.saturation = 0.88f;
            } else {
                g.gain[2] = 0.94f;
                g.saturation = 1.12f;
            }
        } else {
            g.exposure = look == 2 ? 1.06f : 0.92f;
            g.levels[0] = look == 2 ? 5.0f : 2.0f;
            g.levels[1] = look == 2 ? 232.0f : 285.0f;
            g.lift[0] = g.lift[1] = g.lift[2] = 0.98f;
            g.gamma[0] = 0.91f;
            g.gamma[1] = look == 2 ? 0.91f : 1.0f;
            g.gamma[2] = 0.99f;
            g.gain[0] = 1.06f;
            g.contrast = look == 2 ? 0.2f : -0.35f;
            g.saturation = 0.95f;
            g.vibrance = 0.45f;
            g.film = 0.22f;
            g.sharpness = look == 2 ? 0.45f : 0.0f;
            rl_grade_ask(&g);
        }
        grade_ref(in, want, W, H, &g);
        CHECK(memcmp(in, want, sizeof in) != 0);
        const uint8_t *got = apply(in);
        CHECK(got != in);
        int worst = worst_diff(got, want, sizeof in);
        printf("    grade look %d vs reference: at most %d off\n", look, worst);
        CHECK(worst <= 2);
        CHECK(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
        CHECK(apply(in) != in);
        CHECK(rl_settings_set("picture.colour_vision", "protan") == RL_SETTING_OK);
        CHECK(apply(in) != in);
    }
    rl_grade_drop();
    rl_settings_reset();
}

TEST(post_grade_ask_lapses_after_thirty_frames)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    CHECK(!rl_post_gpu_wanted());
    rl_frame_reset();
    rl_grade g;
    rl_grade_neutral(&g);
    g.saturation = 1.3f;
    rl_grade_ask(&g);
    CHECK(rl_post_gpu_wanted());
    for (int i = 0; i < 31; i++)
        rl_frame_presented();
    CHECK(!rl_post_gpu_wanted());
    rl_grade_drop();
    rl_settings_reset();
}
