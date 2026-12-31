/**
 * @file test_upscale_images.c
 * @brief The upscaler stage on image views, as a guest's frame calls it (place 1): every spatial choice runs on images
 * (nearest picks the pixel the mapping names) and all but nearest take the game's jitter out of a picture drawn with
 * it, FSR 2, the FSR 3 upscaler and relift's TAA with depth and motion vectors keep a still flat picture and a still
 * ramp at ratio 1, and all three rebuild a detailed picture from jittered frames at half size closer with the jitter
 * and motion vectors as DLSS takes them than with either one's sign turned.
 */
#include "runner.h"

#include "changemask.h"
#include "core.h"
#include "framegen.h"
#include "present.h"
#include "vendorup.h"
#include "ffx.h"
#include "ffxfi.h"
#include "hostlib.h"
#include "scenein.h"
#include "vkdev.h"
#include "metalfx.h"
#include "png.h"

#include <relift/sceneup.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if __has_include(<vulkan/vulkan.h>)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vkacct_native.h"

/** @brief A device for the tests and the functions they call. */
static struct {
    bool tried, ok;
    VkInstance inst;
    VkPhysicalDevice phys;
    bool asr_supported;
    VkDevice dev;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkPhysicalDeviceMemoryProperties mem;
    rlvk_gipa_fn gdpa;
#define T_FNS(X)                                                                                                       \
    X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkBindImageMemory) X(vkCreateImageView)     \
    X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkBeginCommandBuffer)   \
    X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage)        \
    X(vkCmdCopyImageToBuffer) X(vkDestroyImageView) X(vkDestroyImage) X(vkFreeMemory) X(vkDestroyBuffer)
#define T_FIELD(n) PFN_##n n;
    T_FNS(T_FIELD)
#undef T_FIELD
} T;

static bool metal_test_interop;

static bool start(void)
{
    if (T.tried)
        return T.ok;
    T.tried = true;
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
    if (!gipa)
        return false;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(0, "vkCreateInstance");
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 };
    VkInstanceCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
#ifdef RL_HAS_METALFX
    rl_metal_export queue_export = RL_METAL_QUEUE_EXPORT;
    if (metal_test_interop)
        ii.pNext = &queue_export;
#else
    (void)metal_test_interop;
#endif
    if (!create || create(&ii, NULL, &T.inst) != VK_SUCCESS)
        return false;
    rlvk_handle instance = (uintptr_t)T.inst;
    PFN_vkEnumeratePhysicalDevices en = (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
    uint32_t n = 1;
    if (en(T.inst, &n, &T.phys) < 0 || !n)
        return false;
    ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties"))(T.phys, &T.mem);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo q = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                  .queueCount = 1,
                                  .pQueuePriorities = &prio };
    VkPhysicalDeviceFeatures feat = { .shaderStorageImageWriteWithoutFormat = VK_TRUE,
                                      .shaderStorageImageReadWithoutFormat = VK_TRUE,
                                      .shaderStorageImageExtendedFormats = VK_TRUE };
    VkPhysicalDeviceProperties props;
    ((PFN_vkGetPhysicalDeviceProperties)gipa(instance, "vkGetPhysicalDeviceProperties"))(T.phys, &props);
    PFN_vkEnumerateDeviceExtensionProperties ext_fn =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(instance, "vkEnumerateDeviceExtensionProperties");
    const char *const *want = NULL;
    if (getenv("RELIFT_UPSCALE_BENCH"))
        printf("    Vulkan image tests: %s\n", props.deviceName);
    uint32_t nwant = rl_upscale_device_extensions(props.vendorID, &want), next = nwant ? 512 : 0, nexts = 0;
    static VkExtensionProperties have[512];
    static const char *exts[64];
    if (nwant && ext_fn(T.phys, NULL, &next, have) < 0)
        next = 0;
    for (uint32_t k = 0; k < nwant && nexts < 64; k++)
        for (uint32_t i = 0; i < next; i++)
            if (!strcmp(have[i].extensionName, want[k])) {
                exts[nexts++] = want[k];
                break;
            }
#ifdef RL_HAS_METALFX
    if (metal_test_interop && nexts < 64) {
        uint32_t count = 512;
        if (ext_fn(T.phys, NULL, &count, have) >= 0)
            for (uint32_t i = 0; i < count; i++)
                if (!strcmp(have[i].extensionName, "VK_EXT_metal_objects")) {
                    exts[nexts++] = "VK_EXT_metal_objects";
                    break;
                }
    }
#endif
    VkPhysicalDeviceShaderFloat16Int8Features half = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES
    };
    VkPhysicalDeviceFeatures2 available = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &half };
    if (props.apiVersion >= VK_API_VERSION_1_2) {
        ((PFN_vkGetPhysicalDeviceFeatures2)gipa(instance, "vkGetPhysicalDeviceFeatures2"))(T.phys, &available);
        T.asr_supported = half.shaderFloat16 && available.features.shaderInt16 &&
                         available.features.shaderStorageImageExtendedFormats &&
                         available.features.shaderStorageImageWriteWithoutFormat;
        feat.shaderInt16 = T.asr_supported;
        half.shaderInt8 = VK_FALSE;
    }
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .pNext = T.asr_supported ? &half : NULL,
                              .enabledExtensionCount = nexts,
                              .ppEnabledExtensionNames = exts,
                              .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &q,
                              .pEnabledFeatures = &feat };
    PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(instance, "vkCreateDevice");
    if (cd(T.phys, &di, NULL, &T.dev) != VK_SUCCESS)
        return false;
    rlvk_handle dev = (uintptr_t)T.dev;
    T.gdpa = (rlvk_gipa_fn)gipa(instance, "vkGetDeviceProcAddr");
#define T_LOAD(name) T.name = (PFN_##name)rl_vkacct_native(T.gdpa(dev, #name));
    T_FNS(T_LOAD)
#undef T_LOAD
    ((PFN_vkGetDeviceQueue)T.gdpa(dev, "vkGetDeviceQueue"))(T.dev, 0, 0, &T.queue);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    if (((PFN_vkCreateCommandPool)rl_vkacct_native(T.gdpa(dev, "vkCreateCommandPool")))(T.dev, &pci, NULL, &T.pool) != VK_SUCCESS)
        return false;
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = T.pool,
                                        .commandBufferCount = 1 };
    T.ok = ((PFN_vkAllocateCommandBuffers)T.gdpa(dev, "vkAllocateCommandBuffers"))(T.dev, &cai, &T.cb) == VK_SUCCESS;
    if (!T.ok)
        printf("    (no Vulkan device: the image stage is not run)\n");
    return T.ok;
}

static uint32_t mtype(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < T.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (T.mem.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return 0;
}

/** @brief An image, its memory and a view of it. */
typedef struct img {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    uint32_t w, h, bpp;
    VkFormat format;
} img;

/** @brief The stage's description of m's view, with its image and format as a vendor library needs them. */
static rl_upscale_image view_of(const img *m)
{
    return (rl_upscale_image){ .handle = (uint64_t)(uintptr_t)m->view,
                               .width = m->w,
                               .height = m->h,
                               .image = (uint64_t)(uintptr_t)m->image,
                               .format = (int32_t)m->format };
}

static img image(uint32_t w, uint32_t h, VkFormat f, uint32_t bpp)
{
    img m = { .w = w, .h = h, .bpp = bpp, .format = f };
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = f,
                             .extent = { w, h, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB)
        ci.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
    T.vkCreateImage(T.dev, &ci, NULL, &m.image);
    VkMemoryRequirements rq;
    T.vkGetImageMemoryRequirements(T.dev, m.image, &rq);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = rq.size,
                                .memoryTypeIndex = mtype(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    T.vkAllocateMemory(T.dev, &ai, NULL, &m.memory);
    T.vkBindImageMemory(T.dev, m.image, m.memory, 0);
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = m.image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = f,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    T.vkCreateImageView(T.dev, &vi, NULL, &m.view);
    return m;
}

static void image_free(img *m)
{
    T.vkDestroyImageView(T.dev, m->view, NULL);
    T.vkDestroyImage(T.dev, m->image, NULL);
    T.vkFreeMemory(T.dev, m->memory, NULL);
}

/** @brief A host-visible buffer of n bytes, mapped. */
typedef struct hbuf {
    VkBuffer buf;
    VkDeviceMemory memory;
    void *map;
} hbuf;

static hbuf hbuf_new(size_t n)
{
    hbuf b = { 0 };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = n,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    T.vkCreateBuffer(T.dev, &bi, NULL, &b.buf);
    VkMemoryRequirements rq;
    T.vkGetBufferMemoryRequirements(T.dev, b.buf, &rq);
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = rq.size,
        .memoryTypeIndex =
            mtype(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
    };
    T.vkAllocateMemory(T.dev, &ai, NULL, &b.memory);
    T.vkBindBufferMemory(T.dev, b.buf, b.memory, 0);
    T.vkMapMemory(T.dev, b.memory, 0, VK_WHOLE_SIZE, 0, &b.map);
    return b;
}

static void hbuf_free(hbuf *b)
{
    T.vkDestroyBuffer(T.dev, b->buf, NULL);
    T.vkFreeMemory(T.dev, b->memory, NULL);
}

static void begin(void)
{
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    T.vkBeginCommandBuffer(T.cb, &bi);
}

static void barrier_all(void)
{
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    T.vkCmdPipelineBarrier(T.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                           NULL, 0, NULL);
}

static void submit(void)
{
    T.vkEndCommandBuffer(T.cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &T.cb };
    T.vkQueueSubmit(T.queue, 1, &si, VK_NULL_HANDLE);
    T.vkQueueWaitIdle(T.queue);
}

/**
 * @brief Moves m to the general layout and fills it with data (m's size times bpp bytes), or leaves it when data is
 * NULL.
 */
static void fill(img *m, const void *data)
{
    size_t n = (size_t)m->w * m->h * m->bpp;
    hbuf b = hbuf_new(n);
    if (data)
        memcpy(b.map, data, n);
    begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = m->image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    T.vkCmdPipelineBarrier(T.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &ib);
    if (data) {
        VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                .imageExtent = { m->w, m->h, 1 } };
        T.vkCmdCopyBufferToImage(T.cb, b.buf, m->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    barrier_all();
    submit();
    hbuf_free(&b);
}

static void read_back(img *m, void *out)
{
    size_t n = (size_t)m->w * m->h * m->bpp;
    hbuf b = hbuf_new(n);
    begin();
    barrier_all();
    VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                            .imageExtent = { m->w, m->h, 1 } };
    T.vkCmdCopyImageToBuffer(T.cb, m->image, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
    barrier_all();
    submit();
    memcpy(out, b.map, n);
    hbuf_free(&b);
}

static rl_post_device device(void)
{
    rl_post_device d = { .instance = (uint64_t)(uintptr_t)T.inst,
                         .physical_device = (uint64_t)(uintptr_t)T.phys,
                         .device = (uint64_t)(uintptr_t)T.dev,
                         .asr_supported = T.asr_supported,
                         .queue = (uint64_t)(uintptr_t)T.queue };
    memcpy(&d.get_device_proc_addr, &T.gdpa, sizeof T.gdpa);
    return d;
}

/** @brief Records in on u and runs it. */
static bool run_stage(rl_upscaler *u, const rl_upscale_inputs *in)
{
    begin();
    barrier_all();
    bool ok = rl_upscaler_record(u, (uint64_t)(uintptr_t)T.cb, in);
    barrier_all();
    submit();
    rl_upscaler_retire(u);
    return ok;
}

static void scene(uint32_t *px, uint32_t w, uint32_t h)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            int dx = (int)x - (int)w / 2, dy = (int)y - (int)h / 3;
            bool disc = dx * dx + dy * dy < (int)(w * w / 16);
            uint32_t r = disc ? 250 : x * 255 / w, g = disc ? 30 : ((x ^ y) & 4 ? 200 : 40), b = y * 255 / h;
            px[y * w + x] = r | g << 8 | b << 16 | 0xff000000u;
        }
}

static void metalfx_png(const char *name, const uint32_t *pixels, uint32_t w, uint32_t h)
{
    const char *dir = getenv("RELIFT_TEST_METALFX_DIR");
    if (dir) {
        char path[1024];
        int n = snprintf(path, sizeof path, "%s/%s.png", dir, name);
        CHECK(n > 0 && (size_t)n < sizeof path);
        CHECK(rl_png_write_rgb(path, w, h, (const uint8_t *)pixels, (size_t)w * 4, false));
    }
}

static void metalfx_compare(uint32_t choice, bool fallback)
{
    metal_test_interop = !fallback;
    bool ready = start();
    metal_test_interop = false;
    CHECK(ready);
    if (!T.ok)
        return;
    enum { W = 240, H = 160, OW = W * 2, OH = H * 2 };
    static uint32_t src[W * H], fsr[OW * OH], got[OW * OH];
    scene(src, W, H);
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img out = image(OW, OH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&color, src);
    fill(&out, NULL);
    rl_post_device d = device();
    rl_upscale_inputs in = { .color = view_of(&color), .out = view_of(&out),
                            .in = { 0, 0, W, H }, .out_rect = { 0, 0, OW, OH } };
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_FSR1, RL_UPSCALE_IMAGES);
    CHECK(run_stage(u, &in));
    read_back(&out, fsr);
    rl_upscaler_free(u);
    fill(&out, NULL);
    img depth = { 0 }, motion = { 0 };
    if (choice == RL_UPSCALE_METALFX_TEMPORAL) {
        static float z[W * H];
        static uint32_t mv[W * H];
        for (size_t i = 0; i < W * H; i++)
            z[i] = 0.5f;
        depth = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
        motion = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
        fill(&depth, z);
        fill(&motion, mv);
        in.depth = view_of(&depth);
        in.motion = view_of(&motion);
        in.motion_scale[0] = in.motion_scale[1] = 1.0f;
    }
    u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    CHECK(run_stage(u, &in));
    CHECK_EQ(rl_upscale_effective(), fallback ? RL_UPSCALE_FSR1 : choice);
    read_back(&out, got);
    uint32_t different = 0;
    for (size_t i = 0; i < OW * OH; i++)
        different += (got[i] & 0xffffffu) != (fsr[i] & 0xffffffu);
    printf("    %s vs FSR1: %u/%u RGB pixels differ\n", rl_upscale_name(choice), different, OW * OH);
    if (fallback)
        CHECK_EQ(memcmp(got, fsr, sizeof got), 0);
    else {
        CHECK(different > OW * OH / 20);
        metalfx_png("fsr1", fsr, OW, OH);
        metalfx_png(rl_upscale_name(choice), got, OW, OH);
    }
    CHECK((got[OH / 3 * OW + OW / 2] & 255) > 230);
    CHECK((got[OH / 3 * OW + 12] & 255) < 30);
    rl_upscaler_free(u);
    if (depth.image) {
        image_free(&depth);
        image_free(&motion);
    }
    image_free(&color);
    image_free(&out);
}

TEST(upscale_images_metalfx_spatial_matches_scene_not_fsr1)
{
    if (!getenv("RELIFT_TEST_METALFX")) {
        t_skip("requires an opted-in MetalFX Mac");
        return;
    }
    metalfx_compare(RL_UPSCALE_METALFX_SPATIAL, false);
}

TEST(upscale_images_metalfx_temporal_matches_scene_not_fsr1)
{
    if (!getenv("RELIFT_TEST_METALFX")) {
        t_skip("requires an opted-in MetalFX Mac");
        return;
    }
    metalfx_compare(RL_UPSCALE_METALFX_TEMPORAL, false);
}

TEST(upscale_images_metalfx_without_interop_matches_fsr1)
{
    if (!start()) {
        t_skip("requires Vulkan readback");
        return;
    }
    metalfx_compare(RL_UPSCALE_METALFX_SPATIAL, true);
    metalfx_compare(RL_UPSCALE_METALFX_TEMPORAL, true);
}

TEST(upscale_images_spatial_choices_run_on_images)
{
    if (!start())
        return;
    enum { W = 37, H = 23, OW = 64, OH = 41 };
    static uint32_t src[W * H], img_out[OW * OH];
    scene(src, W, H);
    img in = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(OW, OH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&in, src);
    fill(&out, NULL);
    rl_post_device d = device();
    for (uint32_t k = 0; k < 7; k++) {
        uint32_t c = k < 4 ? RL_UPSCALE_NEAREST + k : k == 4 ? RL_UPSCALE_FSR1 : k == 5 ? RL_UPSCALE_NIS : RL_UPSCALE_SGSR;
        rl_upscaler *u = rl_upscaler_new(&d, c, RL_UPSCALE_IMAGES);
        CHECK(u != NULL);
        if (!u)
            continue;
        rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)in.view, .width = W, .height = H },
                                 .in = { 0, 0, W, H },
                                 .out = { .handle = (uint64_t)(uintptr_t)out.view, .width = OW, .height = OH },
                                 .out_rect = { 0, 0, OW, OH } };
        CHECK(run_stage(u, &ui));
        read_back(&out, img_out);
        rl_upscale_rect ir = { 0, 0, W, H }, orc = { 0, 0, OW, OH };
        float s[2];
        rl_upscale_map(&ir, &orc, 10, 7, s);
        if (c == RL_UPSCALE_NEAREST)
            CHECK_EQ(img_out[7 * OW + 10], src[(uint32_t)s[1] * W + (uint32_t)s[0]]);
        else
            CHECK(img_out[7 * OW + 10] != 0);
        rl_upscaler_free(u);
    }
    image_free(&in);
    image_free(&out);
}

/**
 * @brief With RELIFT_UPSCALE_BENCH set: the GPU time of each spatial choice for a 960x540 picture to 1920x1080, the
 * median over 9 submits of 50 records each (wall time of submit and wait divided by 50).
 */
TEST(upscale_spatial_choices_gpu_time_at_1080p)
{
    if (!getenv("RELIFT_UPSCALE_BENCH") || !start())
        return;
    enum { W = 960, H = 540, OW = 1920, OH = 1080, RECORDS = 50, ROUNDS = 9 };
    static const uint32_t choices[] = { RL_UPSCALE_BILINEAR, RL_UPSCALE_LANCZOS, RL_UPSCALE_FSR1, RL_UPSCALE_NIS,
                                        RL_UPSCALE_SGSR };
    uint32_t *px = malloc((size_t)W * H * 4);
    CHECK(px != NULL);
    if (!px)
        return;
    scene(px, W, H);
    img in = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(OW, OH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&in, px);
    fill(&out, NULL);
    rl_post_device d = device();
    for (size_t c = 0; c < sizeof choices / sizeof choices[0]; c++) {
        rl_upscaler *u = rl_upscaler_new(&d, choices[c], RL_UPSCALE_IMAGES);
        CHECK(u != NULL);
        if (!u)
            continue;
        rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)in.view, .width = W, .height = H },
                                 .in = { 0, 0, W, H },
                                 .out = { .handle = (uint64_t)(uintptr_t)out.view, .width = OW, .height = OH },
                                 .out_rect = { 0, 0, OW, OH } };
        double ms[ROUNDS];
        for (int r = 0; r < ROUNDS; r++) {
            begin();
            barrier_all();
            for (int i = 0; i < RECORDS; i++) {
                CHECK(rl_upscaler_record(u, (uint64_t)(uintptr_t)T.cb, &ui));
                barrier_all();
            }
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            submit();
            clock_gettime(CLOCK_MONOTONIC, &t1);
            rl_upscaler_retire(u);
            ms[r] = ((double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6) / RECORDS;
        }
        for (int i = 0; i < ROUNDS; i++)
            for (int j = i + 1; j < ROUNDS; j++)
                if (ms[j] < ms[i]) {
                    double t = ms[i];
                    ms[i] = ms[j];
                    ms[j] = t;
                }
        printf("    gpu time %s 960x540 -> 1920x1080: %.3f ms (median of %d)\n", rl_upscale_name(choices[c]),
               ms[ROUNDS / 2], (int)ROUNDS);
        rl_upscaler_free(u);
    }
    image_free(&in);
    image_free(&out);
    free(px);
}

/** @brief A smooth test picture at render pixel position (x, y), for the spatial choices' jitter. */
static float smooth(float x, float y)
{
    const float tau = 6.2831853f;
    return 0.5f + 0.2f * sinf(tau * x / 13.0f) + 0.2f * cosf(tau * y / 11.0f);
}

static void check_bilinear_corners(const uint32_t *frame, const uint32_t *got, uint32_t w, uint32_t h)
{
    uint32_t dw = 2 * w, dh = 2 * h;
    CHECK_EQ(got[0], frame[0]);
    CHECK_EQ(got[dw - 1], frame[w - 1]);
    CHECK_EQ(got[(dh - 1) * dw], frame[(h - 1) * w]);
    CHECK_EQ(got[dh * dw - 1], frame[h * w - 1]);
}

/**
 */
static double spatial_jittered(rl_upscaler *u, float jx, float jy, float jsign)
{
    enum { W = 48, H = 32, DW = 2 * W, DH = 2 * H };
    static uint32_t frame[W * H], got[DW * DH];
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            uint32_t c = (uint32_t)lrintf(smooth((float)x + 0.5f - jx, (float)y + 0.5f - jy) * 255.0f);
            frame[y * W + x] = c | c << 8 | c << 16 | 0xff000000u;
        }
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(DW, DH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&color, frame);
    fill(&dst, NULL);
    double err = INFINITY;
    rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)color.view, .width = W, .height = H },
                             .jitter = { jsign * jx, jsign * jy },
                             .in = { 0, 0, W, H },
                             .out = { .handle = (uint64_t)(uintptr_t)dst.view, .width = DW, .height = DH },
                             .out_rect = { 0, 0, DW, DH } };
    if (run_stage(u, &ui)) {
        read_back(&dst, got);
        if (rl_upscaler_choice(u) == RL_UPSCALE_BILINEAR && jx == 0.0f && jy == 0.0f)
            check_bilinear_corners(frame, got, W, H);
        double sum = 0.0;
        uint32_t n = 0;
        for (uint32_t y = 6; y + 6 < DH; y++)
            for (uint32_t x = 6; x + 6 < DW; x++, n++)
                sum += fabs((double)(got[y * DW + x] & 0xff) -
                            255.0 * (double)smooth(((float)x + 0.5f) / 2.0f, ((float)y + 0.5f) / 2.0f));
        err = sum / n;
    }
    image_free(&color);
    image_free(&dst);
    return err;
}

TEST(upscale_spatial_choices_take_out_the_jitter_inside_a_frame)
{
    if (!start())
        return;
    static const uint32_t choices[] = { RL_UPSCALE_BILINEAR, RL_UPSCALE_SHARP_BILINEAR, RL_UPSCALE_LANCZOS,
                                        RL_UPSCALE_FSR1, RL_UPSCALE_NIS, RL_UPSCALE_SGSR };
    static const float jit[][2] = { { 0.25f, -0.1667f }, { -0.375f, 0.2778f }, { 0.4375f, -0.4630f } };
    rl_post_device d = device();
    for (size_t c = 0; c < sizeof choices / sizeof choices[0]; c++) {
        rl_upscaler *u = rl_upscaler_new(&d, choices[c], RL_UPSCALE_IMAGES);
        CHECK(u != NULL);
        double still = spatial_jittered(u, 0.0f, 0.0f, 1.0f);
        CHECK(isfinite(still));
        for (size_t j = 0; j < sizeof jit / sizeof jit[0]; j++) {
            rl_upscaler *fresh = j == 0 ? rl_upscaler_new(&d, choices[c], RL_UPSCALE_IMAGES) : u;
            CHECK(fresh != NULL);
            double taken = spatial_jittered(fresh, jit[j][0], jit[j][1], 1.0f);
            if (j == 0)
                rl_upscaler_free(fresh);
            double left = spatial_jittered(u, jit[j][0], jit[j][1], 0.0f);
            double turned = spatial_jittered(u, jit[j][0], jit[j][1], -1.0f);
            CHECK(isfinite(taken) && isfinite(left) && isfinite(turned));
            printf("    %s jitter %+.4f,%+.4f: mean difference %.2f taken out, %.2f left in, %.2f turned (%.2f "
                   "without jitter)\n",
                   rl_upscale_name(choices[c]), (double)jit[j][0], (double)jit[j][1], taken, left, turned, still);
            CHECK(taken < left);
            CHECK(left < turned);
            CHECK(taken < still + 1.5);
        }
        rl_upscaler_free(u);
    }
}

/**
 * @brief Choice over 16 frames of a still W by H picture src (zero motion, flat depth) into got (W times H words);
 * false when a frame did not record.
 */
static bool temporal_run(uint32_t choice, const uint32_t *src, uint32_t w, uint32_t h, uint32_t *got);

/** @brief Temporal choice over 16 frames of a still picture (temporal_run); the worst channel difference from src. */
static int temporal_still(uint32_t choice, const uint32_t *src, uint32_t w, uint32_t h)
{
    uint32_t *got = calloc((size_t)w * h, 4);
    int worst = 999;
    if (got && temporal_run(choice, src, w, h, got)) {
        worst = 0;
        for (size_t i = 0; i < (size_t)w * h; i++)
            for (int k = 0; k < 3; k++) {
                int dlt = abs((int)((got[i] >> (8 * k)) & 0xff) - (int)((src[i] >> (8 * k)) & 0xff));
                worst = dlt > worst ? dlt : worst;
            }
    }
    free(got);
    return worst;
}

static bool temporal_run(uint32_t choice, const uint32_t *src, uint32_t w, uint32_t h, uint32_t *got)
{
    uint32_t *zero = calloc((size_t)w * h, 4);
    float *depth = malloc((size_t)w * h * 4);
    bool ran = false;
    if (!zero || !depth)
        goto out;
    for (size_t i = 0; i < (size_t)w * h; i++)
        depth[i] = 0.5f;
    img color = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(w, h, VK_FORMAT_R32_SFLOAT, 4), mv = image(w, h, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&color, src);
    fill(&dst, NULL);
    fill(&dep, depth);
    fill(&mv, zero);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    if (u) {
        rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)color.view, .width = w, .height = h },
                                 .depth = { .handle = (uint64_t)(uintptr_t)dep.view, .width = w, .height = h },
                                 .motion = { .handle = (uint64_t)(uintptr_t)mv.view, .width = w, .height = h },
                                 .motion_display_size = true,
                                 .motion_scale = { 1.0f, 1.0f },
                                 .pre_exposure = 1.0f,
                                 .in = { 0, 0, w, h },
                                 .out = { .handle = (uint64_t)(uintptr_t)dst.view, .width = w, .height = h },
                                 .out_rect = { 0, 0, w, h } };
        ran = true;
        for (int frame = 0; frame < 16; frame++) {
            ui.reset = frame == 0;
            ran = run_stage(u, &ui) && ran;
        }
        read_back(&dst, got);
        rl_upscaler_free(u);
    }
    image_free(&color);
    image_free(&dst);
    image_free(&dep);
    image_free(&mv);
out:
    free(zero);
    free(depth);
    return ran;
}

/** @brief The worst differences of choice over a still flat picture and a still ramp at ratio 1, printed as name. */
static void still_pictures(uint32_t choice, const char *name, int *flat_worst, int *ramp_worst)
{
    enum { W = 64, H = 48 };
    static uint32_t flat[W * H], ramp[W * H];
    for (uint32_t i = 0; i < W * H; i++) {
        flat[i] = 0xff2050c8u;
        ramp[i] = 0xff000000u | (i % W) * 4 | (i / W) * 5 << 8 | (255 - (i % W) * 2) << 16;
    }
    *flat_worst = temporal_still(choice, flat, W, H);
    *ramp_worst = temporal_still(choice, ramp, W, H);
    printf("    %s 64x48 still, 16 frames: flat worst difference %d, ramp worst difference %d\n", name, *flat_worst,
           *ramp_worst);
}

TEST(upscale_fsr2_keeps_still_pictures_at_ratio_one)
{
    if (!start())
        return;
    int a, b;
    still_pictures(RL_UPSCALE_FSR2, "fsr2", &a, &b);
    CHECK_EQ(a, 0);
    CHECK(b <= 2);
}

/** @brief The native colour target contains sRGB bytes, including its UI. The final guest draw samples those
 * bytes as sRGB into UNORM. Replacing it by a straight copy turns mid-grey 128 into 188 on screen. */
TEST(sceneup_decodes_the_native_ui_target_like_the_final_guest_draw)
{
    if (!start())
        return;
    enum { W = 64, H = 32, N = W * H };
    static uint32_t pixels[N], got[4 * N], zero[N];
    static float depth[N];
    for (int i = 0; i < N; i++) {
        pixels[i] = i % W < W / 2 ? 0xffbcbcbcu : 0xffe18940u;
        depth[i] = 0.5f;
    }
    img src = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(2 * W, 2 * H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(W, H, VK_FORMAT_R32_SFLOAT, 4), mv = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&src, pixels);
    fill(&dst, NULL);
    fill(&dep, depth);
    fill(&mv, zero);
    rl_post_device d = device();
    rl_upscale_inputs in = { .color = view_of(&src), .depth = view_of(&dep), .motion = view_of(&mv),
                             .motion_scale = { 1, 1 }, .pre_exposure = 1, .reset = true, .out = view_of(&dst),
                             .in = { 0, 0, W, H }, .out_rect = { 0, 0, 2 * W, 2 * H } };
    const uint32_t choices[] = { RL_UPSCALE_NEAREST, RL_UPSCALE_FSR1, RL_UPSCALE_FSR3 };
    int max_error = 0;
    for (int i = 0; i < 3; i++) {
        rl_upscaler *u = rl_upscaler_new(&d, choices[i], RL_UPSCALE_IMAGES);
        CHECK(u && rl_upscaler_choice(u) == choices[i]);
        CHECK(run_stage(u, &in));
        read_back(&dst, got);
        CHECK_EQ(got[H * 2 * W + W / 2] & 0xffffff, 0xbcbcbcu);
        begin();
        barrier_all();
        CHECK(rl_sceneup_finish(u, (uint64_t)(uintptr_t)T.cb, &in.out, NULL));
        barrier_all();
        submit();
        read_back(&dst, got);
        int sum[3] = { 0 }, n = 0, worst = 0;
        for (int y = 8; y < 2 * H - 8; y++)
            for (int x = 8; x < 2 * W - 8; x++) {
                if (abs(x - W) < 8)
                    continue;
                uint32_t expected = x < W ? 0x808080u : 0xc0400du;
                for (int k = 0; k < 3; k++) {
                    int v = (int)((got[y * 2 * W + x] >> (8 * k)) & 255);
                    int e = abs(v - (int)((expected >> (8 * k)) & 255));
                    sum[k] += v;
                    worst = e > worst ? e : worst;
                }
                n++;
            }
        printf("    %s: mean RGB %.2f %.2f %.2f, grey %06x, worst %d\n", rl_upscale_name(choices[i]),
               (double)sum[0] / n, (double)sum[1] / n, (double)sum[2] / n, got[H * 2 * W + W / 2] & 0xffffff, worst);
        max_error = worst > max_error ? worst : max_error;
        rl_upscaler_free(u);
    }
    CHECK(max_error <= 2);
    image_free(&src);
    image_free(&dst);
    image_free(&dep);
    image_free(&mv);
}

/** @brief For UI draws that must stay on the low-resolution scene, only pixels they changed may replace native
 * detail. A dark box and a bright box exercise both directions, with an offset crop and an odd native width. */
TEST(sceneup_composites_only_the_changed_ui_pixels)
{
    if (!start())
        return;
    enum { W = 12, H = 8, NW = 17, NH = 12 };
    uint32_t before[W * H], after[W * H], scene[NW * NH], got[NW * NH];
    for (int i = 0; i < W * H; i++) {
        before[i] = 0xff909090u;
        int x = i % W, y = i / W;
        after[i] = y < 2 || y >= 6 ? before[i] : x < 5 ? 0xff000000u : x >= 7 ? 0xffffffffu : before[i];
    }
    for (int i = 0; i < NW * NH; i++)
        scene[i] = 0xffbcbcbcu;
    img src = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(NW, NH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&src, before);
    fill(&dst, scene);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_NEAREST, RL_UPSCALE_IMAGES);
    CHECK(u);
    rl_upscale_image native = view_of(&dst);
    rl_upscale_image guest = view_of(&src);
    /* A previous scene command can be in flight when the first incompatible draw needs scratch. */
    begin();
    barrier_all();
    CHECK(rl_sceneup_finish(u, (uint64_t)(uintptr_t)T.cb, &native, NULL));
    barrier_all();
    submit();
    fill(&dst, scene);
    begin();
    barrier_all();
    CHECK(rl_sceneup_save_ui(u, (uint64_t)(uintptr_t)T.cb, &guest, (rl_upscale_rect){ 2, 1, 8, 6 }));
    barrier_all();
    submit();
    fill(&src, after);
    begin();
    barrier_all();
    CHECK(rl_sceneup_finish(u, (uint64_t)(uintptr_t)T.cb, &native, &guest));
    barrier_all();
    submit();
    read_back(&dst, got);
    printf("    UI diff: dark %02x native %02x light %02x\n", got[6 * NW + 2] & 255, got[6 * NW + 8] & 255,
           got[6 * NW + 14] & 255);
    CHECK_EQ(got[6 * NW + 2] & 255, 0);
    CHECK_EQ(got[6 * NW + 8] & 255, 128);
    CHECK_EQ(got[6 * NW + 14] & 255, 255);
    CHECK_EQ(got[2] & 255, 128);
    rl_upscaler_free(u);
    image_free(&src);
    image_free(&dst);
}

/** @brief Fine bright strands change position without changing depth or camera motion. Their contrast must
 * survive the temporal pass even though no depth discontinuity or disocclusion explains the change. */
TEST(upscale_fsr3_keeps_contrast_on_animated_strands_without_object_motion)
{
    if (!start())
        return;
    enum { W = 64, H = 32, NW = W * 2, NH = H * 2 };
    uint32_t src[W * H], zero[W * H] = { 0 }, got[NW * NH];
    float z[W * H];
    for (unsigned i = 0; i < W * H; i++)
        z[i] = 0.01f;
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(NW, NH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img depth = image(W, H, VK_FORMAT_R32_SFLOAT, 4), mv = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&dst, NULL);
    fill(&depth, z);
    fill(&mv, zero);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_FSR3, RL_UPSCALE_IMAGES);
    CHECK(u);
    for (unsigned k = 0; k < 24; k++) {
        for (unsigned i = 0; i < W * H; i++) {
            /* Include quieter blades, not just a bright silhouette. */
            uint32_t strand = i < W * H / 2 ? 0xffb0b0b0u : 0xff686868u;
            src[i] = (i + k) % 4 == 0 ? strand : 0xff606060u;
        }
        fill(&color, src);
        rl_upscale_inputs ui = { .color = view_of(&color), .depth = view_of(&depth), .depth_inverted = true,
                                 .motion = view_of(&mv), .motion_scale = { 1, 1 }, .camera_motion = true,
                                 .pre_exposure = 1, .reset = !k, .in = { 0, 0, W, H },
                                 .out = view_of(&dst), .out_rect = { 0, 0, NW, NH } };
        CHECK(run_stage(u, &ui));
    }
    read_back(&dst, got);
    for (unsigned band = 0; band < 2; band++) {
        unsigned row = (1 + 2 * band) * NH / 4;
        int contrast = 0, delta = band ? 8 : 80;
        for (unsigned x = 5; x < W - 2; x += 4) {
            unsigned i = NW * row + 2 * x;
            contrast += (int)(got[i] & 255) - (int)(got[i + 4] & 255);
        }
        printf("    strands: current minus background %.2f of %d\n", contrast / 15.0, delta);
        CHECK(contrast > 15 * delta / 2);
    }
    rl_upscaler_free(u);
    image_free(&color);
    image_free(&dst);
    image_free(&depth);
    image_free(&mv);
}

TEST(upscale_asr_matches_arm_balanced_after_sixteen_frames)
{
    const uint32_t choice = RL_UPSCALE_ASR;
    CHECK(rl_upscale_temporal(choice));
    if (!start())
        return;
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    CHECK_EQ(rl_upscaler_choice(u), T.asr_supported ? choice : RL_UPSCALE_FSR2);
    rl_upscaler_free(u);
    d.asr_supported = false;
    u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    CHECK_EQ(rl_upscaler_choice(u), RL_UPSCALE_FSR2);
    rl_upscaler_free(u);
    if (!T.asr_supported)
        return;
    enum { W = 64, H = 48 };
    uint32_t src[W * H], got[W * H];
    uint8_t ref[W * H * 4];
    for (int ramp = 0; ramp < 2; ramp++) {
        for (uint32_t i = 0; i < W * H; i++)
            src[i] = ramp ? 0xff000000u | (i % W) * 4 | (i / W) * 5 << 8 | (255 - (i % W) * 2) << 16 : 0xff2050c8u;
        char path[1024];
        const char *slash = strrchr(__FILE__, '/');
        snprintf(path, sizeof path, "%.*s/data/asr/%s.raw", (int)(slash ? slash - __FILE__ : 0), __FILE__,
                 ramp ? "ramp" : "flat");
        FILE *fp = fopen(path, "rb");
        CHECK(fp != NULL);
        if (!fp)
            return;
        size_t size = fread(ref, 1, sizeof ref, fp);
        fclose(fp);
        CHECK_EQ(size, sizeof ref);
        CHECK(temporal_run(choice, src, W, H, got));
        int worst = 0;
        double sum = 0;
        for (int i = 0; i < W * H; i++)
            for (int k = 0; k < 3; k++) {
                int diff = abs((int)((got[i] >> (8 * k)) & 255) - ref[4 * i + k]);
                worst = diff > worst ? diff : worst;
                sum += diff;
            }
        printf("    ASR %s vs Arm fragment SDK: max %d, mean %.4f\n", ramp ? "ramp" : "flat", worst, sum / (3 * W * H));
        CHECK(sum / (3 * W * H) < 0.5);
        CHECK(worst <= 16);
    }
}

TEST(upscale_fsr3_keeps_still_pictures_at_ratio_one)
{
    if (!start())
        return;
    int a, b;
    still_pictures(RL_UPSCALE_FSR3, "fsr3", &a, &b);
    CHECK_EQ(a, 0);
    CHECK(b <= 2);
}

/** @brief The test picture at display pixel position (x, y): detail finer than half the display size holds. */
static float detail(float x, float y)
{
    const float tau = 6.2831853f;
    return 0.5f + 0.4f * sinf(tau * x / 5.3f) * sinf(tau * y / 4.7f);
}

/** @brief The i-th point of the base b Halton sequence, in [0, 1). */
static float halton(uint32_t i, uint32_t b)
{
    float f = 1.0f, r = 0.0f;
    for (; i; i /= b) {
        f /= (float)b;
        r += f * (float)(i % b);
    }
    return r;
}

/**
 * @brief Temporal choice over 48 frames of detail() at W by H render pixels to twice that, the picture moving speed
 * display pixels a frame to the right. Each frame is drawn with the Halton jitter the way DLSS and FSR 2 take it (a
 * render pixel's center shows the picture at the center minus the jitter) and its motion vectors point to where a pixel
 * was the frame before, in render pixels; the stage gets the jitter times jsign and the motion vectors times msign. With
 * camera set the stage gets no motion vectors but the camera's move (upscale.h camera_motion), its reprojection
 * times msign. The mean channel difference from the picture drawn at display size, over the last frame.
 */
static double temporal_moving_as(uint32_t choice, uint32_t w, uint32_t h, float speed, float jsign, float msign,
                                 bool camera)
{
    uint32_t dw = 2 * w, dh = 2 * h;
    uint32_t *frame = malloc((size_t)w * h * 4), *got = malloc((size_t)dw * dh * 4);
    float *depth = malloc((size_t)w * h * 4);
    uint16_t *motion = malloc((size_t)w * h * 4);
    double err = 999.0;
    if (!frame || !got || !depth || !motion)
        goto out;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        depth[i] = 0.5f;
        motion[2 * i] = (uint16_t)(msign * speed > 0.0f ? 0xb800u : msign * speed < 0.0f ? 0x3800u : 0x0000u);
        motion[2 * i + 1] = 0;
    }
    img color = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(dw, dh, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(w, h, VK_FORMAT_R32_SFLOAT, 4), mv = image(w, h, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&dst, NULL);
    fill(&dep, depth);
    fill(&mv, motion);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    enum { FRAMES = 48 };
    bool ran = u != NULL;
    float shift = 0.0f;
    for (uint32_t k = 0; ran && k < FRAMES; k++) {
        float jx = halton(k + 1, 2) - 0.5f, jy = halton(k + 1, 3) - 0.5f;
        shift = speed * (float)k;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                float v = detail(2.0f * ((float)x + 0.5f - jx) - shift, 2.0f * ((float)y + 0.5f - jy));
                uint32_t c = (uint32_t)lrintf(v * 255.0f);
                frame[y * w + x] = c | c << 8 | c << 16 | 0xff000000u;
            }
        fill(&color, frame);
        rl_upscale_inputs ui = { .color = view_of(&color),
                                 .depth = view_of(&dep),
                                 .motion = view_of(&mv),
                                 .motion_scale = { 1.0f, 1.0f },
                                 .pre_exposure = 1.0f,
                                 .jitter = { jsign * jx, jsign * jy },
                                 .reset = k == 0,
                                 .in = { 0, 0, w, h },
                                 .out = view_of(&dst),
                                 .out_rect = { 0, 0, dw, dh } };
        if (camera) {
            ui.motion = (rl_upscale_image){ 0 };
            ui.camera_motion = true;
            ui.clip_y_up = true;
            ui.depth_minus_one = true;
            float cur[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, prev[16];
            memcpy(prev, cur, sizeof prev);
            prev[3] = -msign * speed / (float)w;
            if (!rl_upscale_reprojection(cur, prev, ui.reproject))
                ran = false;
        }
        ran = run_stage(u, &ui);
    }
    if (ran) {
        read_back(&dst, got);
        double sum = 0.0;
        uint32_t n = 0;
        for (uint32_t y = 4; y + 4 < dh; y++)
            for (uint32_t x = 4; x + 4 < dw; x++, n++)
                sum += fabs((double)(got[y * dw + x] & 0xff) -
                            255.0 * (double)detail((float)x + 0.5f - shift, (float)y + 0.5f));
        err = sum / n;
    }
    rl_upscaler_free(u);
    image_free(&color);
    image_free(&dst);
    image_free(&dep);
    image_free(&mv);
out:
    free(frame);
    free(got);
    free(depth);
    free(motion);
    return err;
}

static double temporal_moving(uint32_t choice, uint32_t w, uint32_t h, float speed, float jsign, float msign)
{
    return temporal_moving_as(choice, w, h, speed, jsign, msign, false);
}

/**
 * @brief Checks choice (printed as name) rebuilds a panning picture from the camera's motion it makes from depth as
 * well as from the same motion given as motion vectors, and worse with the camera turned.
 */
static void takes_camera_motion(uint32_t choice, const char *name)
{
    enum { W = 48, H = 32 };
    double given = temporal_moving(choice, W, H, 1.0f, 1.0f, 1.0f);
    double made = temporal_moving_as(choice, W, H, 1.0f, 1.0f, 1.0f, true);
    double turned = temporal_moving_as(choice, W, H, 1.0f, 1.0f, -1.0f, true);
    printf("    %s %ux%u -> %ux%u panning, mean difference: motion vectors %.2f, camera motion %.2f (camera turned %.2f)\n",
           name, W, H, 2 * W, 2 * H, given, made, turned);
    CHECK(made < 1.1 * given + 0.2);
    CHECK(made < 0.7 * turned);
}

TEST(upscale_images_metalfx_temporal_tracks_motion)
{
    if (!getenv("RELIFT_TEST_METALFX")) {
        t_skip("requires an opted-in MetalFX Mac");
        return;
    }
    metal_test_interop = true;
    bool ready = start();
    metal_test_interop = false;
    CHECK(ready);
    if (!ready)
        return;
    const uint32_t choice = RL_UPSCALE_METALFX_TEMPORAL;
    double correct = temporal_moving(choice, 240, 160, 1, 1, 1);
    CHECK_EQ(rl_upscale_effective(), choice);
    double reversed = temporal_moving(choice, 240, 160, 1, 1, -1);
    CHECK_EQ(rl_upscale_effective(), choice);
    printf("    MetalFX 2x mean channel error: motion %.2f, reversed %.2f\n", correct, reversed);
    CHECK(correct < reversed);
}

TEST(upscale_fsr2_makes_the_camera_motion_from_depth)
{
    if (start())
        takes_camera_motion(RL_UPSCALE_FSR2, "fsr2");
}

TEST(upscale_taa_makes_the_camera_motion_from_depth)
{
    if (start())
        takes_camera_motion(RL_UPSCALE_TAA, "taa");
}

TEST(upscale_expands_packed_vendor_colour_without_decoding_the_transfer)
{
    if (!start())
        return;
    rl_post_device d = device();
    rl_scenein *s = rl_scenein_new(&d);
    CHECK(s);
    img src = image(1, 1, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4);
    uint32_t rgb = (17u << 27) | (256u << 18) | (128u << 9) | 64u;
    fill(&src, &rgb);
    rl_upscale_inputs in = { .color = view_of(&src), .in = { 0, 0, 1, 1 }, .out_rect = { 0, 0, 2, 2 },
                             .color_transfer = RL_UPSCALE_TRANSFER_SQRT }, stage;
    begin();
    barrier_all();
    CHECK(rl_scenein_before(s, (uint64_t)(uintptr_t)T.cb, &in, &stage, true));
    barrier_all();
    submit();
    CHECK_EQ(stage.color.format, VK_FORMAT_R16G16B16A16_SFLOAT);
    CHECK(stage.color.image != (uint64_t)(uintptr_t)src.image && stage.color.image != stage.out.image);
    img converted = { .image = (VkImage)(uintptr_t)stage.color.image, .w = 1, .h = 1, .bpp = 8 };
    uint16_t rgba[4];
    read_back(&converted, rgba);
    CHECK_EQ(rgba[0], 0x3800); /* 0.5 */
    CHECK_EQ(rgba[1], 0x3c00); /* 1 */
    CHECK_EQ(rgba[2], 0x4000); /* 2 */
    CHECK_EQ(rgba[3], 0x3c00);
    rl_scenein_free(s);
    image_free(&src);
}

TEST(sceneup_srgb_roundtrip_stages_linear_colour_and_preserves_alpha)
{
    if (!start())
        return;
    rl_post_device d = device();
    rl_scenein *s = rl_scenein_new(&d);
    CHECK(s);
    img src = image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
    uint32_t enc = 0x807f0aff, got;
    fill(&src, &enc);
    fill(&dst, NULL);
    rl_upscale_inputs in = { .color = view_of(&src), .out = view_of(&dst), .in = { 0, 0, 1, 1 },
                             .out_rect = { 0, 0, 1, 1 }, .color_transfer = RL_UPSCALE_TRANSFER_SRGB }, stage;
    begin();
    barrier_all();
    CHECK(rl_scenein_before(s, (uint64_t)(uintptr_t)T.cb, &in, &stage, true));
    barrier_all();
    submit();
    CHECK_EQ(stage.color_transfer, RL_UPSCALE_TRANSFER_LINEAR);
    img converted = { .image = (VkImage)(uintptr_t)stage.color.image, .w = 1, .h = 1, .bpp = 8 };
    uint16_t rgba[4];
    read_back(&converted, rgba);
    CHECK_EQ(rgba[0], 0x3c00);
    CHECK(abs((int)rgba[1] - 0x1a37) <= 1);
    CHECK(abs((int)rgba[2] - 0x32cb) <= 1);
    CHECK_EQ(rgba[3], 0x3804);
    img output = { .image = (VkImage)(uintptr_t)stage.out.image, .w = 1, .h = 1, .bpp = 8 };
    fill(&output, rgba);
    begin();
    barrier_all();
    CHECK(rl_scenein_after(s, (uint64_t)(uintptr_t)T.cb, &in));
    barrier_all();
    submit();
    read_back(&dst, &got);
    CHECK_EQ(got, enc);
    rl_scenein_free(s);
    image_free(&src);
    image_free(&dst);
}

TEST(upscale_restores_the_replaced_pass_luma_stencil_after_decode)
{
    if (!start())
        return;
    enum { W = 8, H = 4 };
    uint32_t enc[W * H], got[W * H];
    for (unsigned i = 0; i < W * H; i++)
        enc[i] = 0xff606060u;
    enc[W + 3] = 0xff808080u;
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&color, enc);
    fill(&dst, NULL);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_BILINEAR, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    if (u) {
        rl_upscale_inputs ui = { .color = view_of(&color), .in = { 0, 0, W, H }, .out = view_of(&dst),
                                 .out_rect = { 0, 0, W, H }, .color_transfer = RL_UPSCALE_TRANSFER_SQRT,
                                 .scene_detail = 2.5f, .scene_tile = 4 };
        CHECK(run_stage(u, &ui));
        read_back(&dst, got);
        double dark = 96.0 * 96.0 / 255, light = 128.0 * 128.0 / 255, step = (light - dark) * 2.5 / 8;
        CHECK(abs((int)(got[W + 3] & 255) - (int)lrint(light + 3 * step)) <= 1);
        CHECK(abs((int)(got[W + 2] & 255) - (int)lrint(dark - step)) <= 1);
        CHECK(abs((int)(got[W + 4] & 255) - (int)lrint(dark)) <= 1);
        rl_upscaler_free(u);
    }
    image_free(&color);
    image_free(&dst);
}

TEST(upscale_decodes_a_square_root_colour_into_the_output)
{
    if (!start())
        return;
    enum { W = 32, H = 24 };
    static uint32_t enc[W * H], got[W * H];
    for (uint32_t i = 0; i < W * H; i++) {
        uint32_t v = (i * 7) % 256;
        enc[i] = 0xff000000u | v | (255 - v) << 8 | (v / 2) << 16;
    }
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&color, enc);
    fill(&dst, NULL);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_BILINEAR, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    if (u) {
        rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)color.view, .width = W, .height = H },
                                 .in = { 0, 0, W, H },
                                 .out = { .handle = (uint64_t)(uintptr_t)dst.view, .width = W, .height = H },
                                 .out_rect = { 0, 0, W, H },
                                 .color_transfer = RL_UPSCALE_TRANSFER_SQRT };
        CHECK(run_stage(u, &ui));
        read_back(&dst, got);
        int worst = 0;
        for (uint32_t i = 0; i < W * H; i++)
            for (int k = 0; k < 3; k++) {
                double e = (double)((enc[i] >> (8 * k)) & 0xff) / 255.0;
                int want = (int)lrint(e * e * 255.0), have = (int)((got[i] >> (8 * k)) & 0xff);
                worst = abs(want - have) > worst ? abs(want - have) : worst;
            }
        printf("    square root colour decoded: worst difference %d\n", worst);
        CHECK(worst <= 1);
        rl_upscaler_free(u);
    }
    image_free(&color);
    image_free(&dst);
}

/** @brief Checks choice (printed as name) rebuilds detail() closer with the jitter and motion as DLSS gives them. */
static void takes_dlss_conventions(uint32_t choice, const char *name)
{
    enum { W = 48, H = 32 };
    double still = temporal_moving(choice, W, H, 0.0f, 1.0f, 1.0f);
    double still_flip = temporal_moving(choice, W, H, 0.0f, -1.0f, 1.0f);
    double moving = temporal_moving(choice, W, H, 1.0f, 1.0f, 1.0f);
    double moving_flip = temporal_moving(choice, W, H, 1.0f, 1.0f, -1.0f);
    printf("    %s %ux%u -> %ux%u, mean difference: still %.2f (jitter turned %.2f), moving %.2f (motion turned "
           "%.2f)\n",
           name, W, H, 2 * W, 2 * H, still, still_flip, moving, moving_flip);
    CHECK(still < 0.7 * still_flip);
    CHECK(moving < 0.7 * moving_flip);
}

/** @brief An odd-size reset after a different render size must match a cold start, without sampling the padding. */
TEST(upscale_sgsr2_resets_on_a_padded_dynamic_render_rectangle)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    enum { W = 19, H = 15, DW = 31, DH = 23 };
    uint32_t pixels[W * H], first[DW * DH], second[DW * DH], reset[DW * DH], mv[W * H] = { 0 };
    float depth[W * H];
    scene(pixels, W, H);
    for (int i = 0; i < W * H; i++) {
        depth[i] = 0.5f;
        if (i % W >= 13 || i / W >= 9)
            pixels[i] = 0xffff00ffu;
    }
    img src = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(DW, DH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img z = image(W, H, VK_FORMAT_R32_SFLOAT, 4), motion = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&src, pixels);
    fill(&dst, NULL);
    fill(&z, depth);
    fill(&motion, mv);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_SGSR2, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    if (u) {
        rl_upscale_inputs in = { .color = view_of(&src), .out = view_of(&dst), .depth = view_of(&z),
                                 .depth_inverted = true, .motion = view_of(&motion), .motion_scale = { 1, 1 },
                                 .in = { 0, 0, 13, 9 }, .out_rect = { 0, 0, DW, DH }, .jitter = { 0.375f, -0.25f } };
        CHECK(run_stage(u, &in));
        CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_SGSR2);
        read_back(&dst, first);
        in.in.width = W;
        in.in.height = H;
        CHECK(run_stage(u, &in));
        read_back(&dst, second);
        CHECK(memcmp(first, second, sizeof first) != 0);
        for (int i = 0; i < W * H; i++)
            if (i % W >= 13 || i / W >= 9)
                pixels[i] = 0xff00ff00u;
        fill(&src, pixels);
        in.in.width = 13;
        in.in.height = 9;
        in.reset = true;
        CHECK(run_stage(u, &in));
        read_back(&dst, reset);
        CHECK(memcmp(first, reset, sizeof first) == 0);
        in.depth.handle = 0;
        CHECK(run_stage(u, &in));
        CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_SGSR);
        rl_upscaler_free(u);
    }
    image_free(&motion);
    image_free(&z);
    image_free(&dst);
    image_free(&src);
}

TEST(upscale_sgsr2_keeps_still_pictures_at_ratio_one)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    int flat, ramp;
    still_pictures(RL_UPSCALE_SGSR2, "sgsr2", &flat, &ramp);
    CHECK(flat <= 2);
    CHECK(ramp <= 3);
}

TEST(upscale_sgsr2_makes_the_camera_motion_from_depth)
{
    if (T_NEED_VK(rl_vkdev_probe()) && T_CHECK_SETUP(start()))
        takes_camera_motion(RL_UPSCALE_SGSR2, "sgsr2");
}

TEST(upscale_sgsr2_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    CHECK(!strcmp(rl_upscale_name(RL_UPSCALE_SGSR2), "sgsr2"));
    CHECK(rl_upscale_temporal(RL_UPSCALE_SGSR2));
    CHECK_EQ(rl_upscale_spatial(RL_UPSCALE_SGSR2), RL_UPSCALE_SGSR);
    takes_dlss_conventions(RL_UPSCALE_SGSR2, "sgsr2");
}

TEST(upscale_asr_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (start() && T.asr_supported)
        takes_dlss_conventions(RL_UPSCALE_ASR, "asr");
}

TEST(upscale_fsr2_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (start())
        takes_dlss_conventions(RL_UPSCALE_FSR2, "fsr2");
}

TEST(upscale_fsr3_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (start())
        takes_dlss_conventions(RL_UPSCALE_FSR3, "fsr3");
}

/**
 * @brief DLSS itself, where NVIDIA's library runs: it rebuilds detail() closer with the jitter and motion vectors as
 * relift gives them than with either sign turned, and as close from the camera's motion relift makes from depth as
 * from the same motion given as motion vectors.
 */
TEST(upscale_dlss_takes_the_jitter_motion_and_camera_as_relift_gives_them)
{
    if (!start())
        return;
    /* Keep the calibrated sign-test network fixed. Auto can change with the SDK and render ratio. */
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("picture.dlss_model", "k") == RL_SETTING_OK);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_DLSS, RL_UPSCALE_IMAGES);
    bool runs = u && rl_upscaler_choice(u) == RL_UPSCALE_DLSS;
    rl_upscaler_free(u);
    if (!runs) {
        printf("    (DLSS does not run here: its fallback is checked elsewhere)\n");
        rl_settings_reset();
        return;
    }
    enum { W = 192, H = 128 };
    double still = temporal_moving(RL_UPSCALE_DLSS, W, H, 0.0f, 1.0f, 1.0f);
    double still_flip = temporal_moving(RL_UPSCALE_DLSS, W, H, 0.0f, -1.0f, 1.0f);
    double still_none = temporal_moving(RL_UPSCALE_DLSS, W, H, 0.0f, 0.0f, 1.0f);
    double moving = temporal_moving(RL_UPSCALE_DLSS, W, H, 1.0f, 1.0f, 1.0f);
    double moving_flip = temporal_moving(RL_UPSCALE_DLSS, W, H, 1.0f, 1.0f, -1.0f);
    double made = temporal_moving_as(RL_UPSCALE_DLSS, W, H, 1.0f, 1.0f, 1.0f, true);
    double made_turned = temporal_moving_as(RL_UPSCALE_DLSS, W, H, 1.0f, 1.0f, -1.0f, true);
    rl_settings_reset();
    printf("    dlss %ux%u -> %ux%u, mean difference: still %.2f (jitter turned %.2f, left out %.2f), moving %.2f "
           "(motion turned %.2f), camera motion %.2f (turned %.2f)\n",
           W, H, 2 * W, 2 * H, still, still_flip, still_none, moving, moving_flip, made, made_turned);
    CHECK(still < 0.7 * still_flip);
    CHECK(moving < 0.7 * moving_flip);
    CHECK(made < 1.1 * moving + 0.2);
    CHECK(made < 0.7 * made_turned);
}

/** @brief Distance from (x, y) to the nearest of 4 spokes of length len from (cx, cy) at angle a (radians). */
static float spoke_distance(float x, float y, float cx, float cy, float len, float a)
{
    float best = 1e9f;
    for (int s = 0; s < 4; s++) {
        float ang = a + (float)s * 1.5707963f, dx = cosf(ang), dy = sinf(ang);
        float px = x - cx, py = y - cy, t = px * dx + py * dy;
        t = t < 0.0f ? 0.0f : t > len ? len : t;
        float ex = px - t * dx, ey = py - t * dy, d = sqrtf(ex * ex + ey * ey);
        best = d < best ? d : best;
    }
    return best;
}

/**
 * @brief Temporal choice over 48 frames at W by H render pixels to twice that: four bright spokes 1 render pixel wide
 * (nearer than the dark background) turn speed radians a frame around the picture's center while the motion vectors
 * stay zero, as the clockwork a game turns without motion vectors; Halton jitter as DLSS takes it. The mean value
 * above the background (25) of the display pixels more than 2 render pixels from every spoke now, inside the circle
 * the spokes sweep: what the spokes leave behind. -1 when the stage did not run.
 */
static double spokes_trail(uint32_t choice, uint32_t w, uint32_t h, float speed)
{
    enum { FRAMES = 48, BACK = 25, FRONT = 230 };
    uint32_t dw = 2 * w, dh = 2 * h;
    float cx = (float)w / 2.0f, cy = (float)h / 2.0f, len = (float)(w < h ? w : h) * 0.42f;
    uint32_t *frame = malloc((size_t)w * h * 4), *got = malloc((size_t)dw * dh * 4);
    float *depth = malloc((size_t)w * h * 4);
    uint32_t *zero = calloc((size_t)w * h, 4);
    double trail = -1.0;
    if (!frame || !got || !depth || !zero)
        goto out;
    img color = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(dw, dh, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(w, h, VK_FORMAT_R32_SFLOAT, 4), mv = image(w, h, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&dst, NULL);
    fill(&mv, zero);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    bool ran = u != NULL;
    float angle = 0.0f;
    for (uint32_t k = 0; ran && k < FRAMES; k++) {
        float jx = halton(k + 1, 2) - 0.5f, jy = halton(k + 1, 3) - 0.5f;
        angle = speed * (float)k;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                bool on = spoke_distance((float)x + 0.5f - jx, (float)y + 0.5f - jy, cx, cy, len, angle) < 0.5f;
                uint32_t c = on ? FRONT : BACK;
                frame[y * w + x] = c | c << 8 | c << 16 | 0xff000000u;
                depth[y * w + x] = on ? 0.02f : 0.01f;
            }
        fill(&color, frame);
        fill(&dep, depth);
        rl_upscale_inputs ui = { .color = { .handle = (uint64_t)(uintptr_t)color.view, .width = w, .height = h },
                                 .depth = { .handle = (uint64_t)(uintptr_t)dep.view, .width = w, .height = h },
                                 .depth_inverted = true,
                                 .motion = { .handle = (uint64_t)(uintptr_t)mv.view, .width = w, .height = h },
                                 .motion_scale = { 1.0f, 1.0f },
                                 .pre_exposure = 1.0f,
                                 .jitter = { jx, jy },
                                 .reset = k == 0,
                                 .in = { 0, 0, w, h },
                                 .out = { .handle = (uint64_t)(uintptr_t)dst.view, .width = dw, .height = dh },
                                 .out_rect = { 0, 0, dw, dh } };
        ran = run_stage(u, &ui);
    }
    if (ran) {
        read_back(&dst, got);
        double sum = 0.0;
        uint32_t n = 0;
        for (uint32_t y = 0; y < dh; y++)
            for (uint32_t x = 0; x < dw; x++) {
                float sx = ((float)x + 0.5f) / 2.0f, sy = ((float)y + 0.5f) / 2.0f;
                float r = sqrtf((sx - cx) * (sx - cx) + (sy - cy) * (sy - cy));
                if (r > len - 1.0f || r < 3.0f || spoke_distance(sx, sy, cx, cy, len, angle) < 2.0f)
                    continue;
                sum += (double)(got[y * dw + x] & 0xff) - BACK;
                n++;
            }
        trail = n ? sum / n : 0.0;
    }
    rl_upscaler_free(u);
    image_free(&color);
    image_free(&dst);
    image_free(&dep);
    image_free(&mv);
out:
    free(frame);
    free(got);
    free(depth);
    free(zero);
    return trail;
}

/**
 * @brief The trail each temporal choice leaves behind spokes turned without motion vectors: FSR 2 and TAA under 0.1
 * (FSR 2 with relift's moved-surface mask; stock FSR 2 leaves 0.45), FSR 3 as AMD ships it (its own history
 * rectification leaves 0.16; the mask there added sharpening specks in a game and barely changed its trail).
 */
TEST(upscale_temporal_choices_leave_no_trail_behind_spokes_turned_without_motion_vectors)
{
    if (!start())
        return;
    enum { W = 64, H = 64 };
    const struct {
        uint32_t choice;
        const char *name;
        double most;
    } cs[] = { { RL_UPSCALE_FSR2, "fsr2", 0.1 }, { RL_UPSCALE_FSR3, "fsr3", 0.25 }, { RL_UPSCALE_TAA, "taa", 0.1 } };
    for (size_t i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        double still = spokes_trail(cs[i].choice, W, H, 0.0f), turning = spokes_trail(cs[i].choice, W, H, 0.05f);
        printf("    %s spokes 1 render pixel wide, still: %.2f above the background away from them; turning 0.05 "
               "radians a frame with zero motion vectors: %.2f\n",
               cs[i].name, still, turning);
        CHECK(still >= 0.0 && still < 0.1);
        CHECK(turning >= 0.0 && turning < cs[i].most);
    }
}

/**
 * @brief The device depth (inverted) of the test scene at picture point (x, y): stripes 4 pixels wide at view depths
 * 10 and 7, and, when box_x is not negative, a box 8 pixels wide from box_x nearer at view depth 5.
 */
static float mask_scene(float x, float y, float box_x)
{
    if (box_x >= 0.0f && x >= box_x && x < box_x + 8.0f && y >= 12.0f && y < 20.0f)
        return 0.02f;
    return ((int)floorf(x / 4.0f) & 1) ? 0.0142857f : 0.01f;
}

/**
 * @brief Runs changemask.c over 12 frames of W by H with Halton jitter: the scene panned pan (0 or 1.5) render pixels a
 * frame to the right with motion vectors that say so, and its box (box_speed render pixels a frame from x 8, none when negative)
 * moved without them. Returns the pixels of the last frame's mask above 0.5, or -1 when it did not run.
 */
static int32_t mask_pixels(float pan, float box_speed)
{
    enum { W = 64, H = 32, FRAMES = 12 };
    rl_post_device d = device();
    rl_ffx_vk vk;
    if (!rl_ffx_vk_load(&vk, &d, "test"))
        return -1;
    rl_changemask *m = rl_changemask_new(&vk);
    if (!m)
        return -1;
    float depth[W * H];
    uint16_t motion[W * H * 2];
    uint16_t mv = pan == 0.0f ? 0x0000u : pan == 1.5f ? 0xbe00u : 0x7e00u;
    for (int i = 0; i < W * H; i++) {
        motion[2 * i] = mv;
        motion[2 * i + 1] = 0;
    }
    img dep = image(W, H, VK_FORMAT_R32_SFLOAT, 4), mo = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
    fill(&mo, motion);
    int32_t count = -1;
    rl_changemask_camera cam = { { 0.0f, 0.0f }, { 0.5774f, 0.3249f } };
    {
        float lo = 10000.0f, hi = 0.1f, q = hi / (lo - hi);
        cam.device_to_view[0] = -q;
        cam.device_to_view[1] = q * lo;
    }
    rlvk_handle view = 0, maskimg = 0;
    bool ran = true;
    for (uint32_t k = 0; ran && k < FRAMES; k++) {
        float jx = halton(k + 1, 2) - 0.5f, jy = halton(k + 1, 3) - 0.5f;
        float box = box_speed < 0.0f ? -1.0f : 8.0f + box_speed * (float)k;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++)
                depth[y * W + x] = mask_scene((float)x + 0.5f - jx - pan * (float)k, (float)y + 0.5f - jy,
                                              box);
        fill(&dep, depth);
        rl_upscale_inputs ui = { .depth = { .handle = (uint64_t)(uintptr_t)dep.view, .width = W, .height = H },
                                 .depth_inverted = true,
                                 .motion = { .handle = (uint64_t)(uintptr_t)mo.view, .width = W, .height = H },
                                 .motion_scale = { 1.0f, 1.0f },
                                 .jitter = { jx, jy },
                                 .in = { 0, 0, W, H },
                                 .out_rect = { 0, 0, 2 * W, 2 * H } };
        begin();
        barrier_all();
        ran = rl_changemask_record(m, (uint64_t)(uintptr_t)T.cb, &ui, &cam, k == 0, &view, &maskimg);
        barrier_all();
        submit();
        rl_changemask_retire(m);
    }
    if (ran) {
        img out = { .image = (VkImage)(uintptr_t)maskimg, .w = W, .h = H, .bpp = 2 };
        uint16_t got[W * H];
        read_back(&out, got);
        count = 0;
        for (int i = 0; i < W * H; i++)
            count += !(got[i] & 0x8000u) && got[i] > 0x3800u;
    }
    rl_changemask_free(m);
    image_free(&dep);
    image_free(&mo);
    return count;
}

TEST(upscale_moved_surface_mask_is_empty_where_motion_vectors_hold_and_marks_unmoved_motion)
{
    if (!start())
        return;
    int32_t still = mask_pixels(0.0f, -1.0f), pan = mask_pixels(1.5f, -1.0f), box_still = mask_pixels(0.0f, 0.0f);
    int32_t box_moved = mask_pixels(0.0f, 1.5f), box_moved_pan = mask_pixels(1.5f, 1.5f);
    printf("    mask pixels of 2048: still %d, camera pan with motion vectors %d, still box %d, box moved without "
           "motion vectors %d (and under a pan %d)\n",
           still, pan, box_still, box_moved, box_moved_pan);
    CHECK_EQ(still, 0);
    CHECK_EQ(pan, 0);
    CHECK_EQ(box_still, 0);
    CHECK(box_moved >= 16);
    CHECK(box_moved_pan >= 16);
}

TEST(upscale_dlss_where_it_cannot_run_runs_its_fallback)
{
    if (!start())
        return;
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_DLSS, RL_UPSCALE_IMAGES);
    bool runs = u && rl_upscaler_choice(u) == RL_UPSCALE_DLSS;
    CHECK(u != NULL);
    if (u && !runs) {
        const char *status = rl_upscale_fallback_notice(RL_UPSCALE_DLSS);
        CHECK(status && !strcmp(status, "DLSS unavailable; using FSR 2"));
        CHECK(rl_upscale_fallback_notice(RL_UPSCALE_AUTO) == NULL);
#if defined(RL_DEBUG_STUB)
        char messages[2048] = "";
        rl_log_tail(messages, sizeof messages, 2);
        CHECK(strstr(messages, "DLSS unavailable; using FSR 2") != NULL);
#endif
    }
    rl_upscaler_free(u);
    CHECK(rl_upscale_fallback_notice(RL_UPSCALE_DLSS) == NULL);
    if (runs) {
        printf("    (DLSS runs here: its conventions are checked instead)\n");
        return;
    }
    int a, b, c, e;
    still_pictures(RL_UPSCALE_DLSS, "dlss", &a, &b);
    still_pictures(RL_UPSCALE_FALLBACK_TEMPORAL, "fallback", &c, &e);
    CHECK_EQ(a, c);
    CHECK_EQ(b, e);
}

TEST(upscale_auto_runs_the_choice_for_its_device_class)
{
    if (!start())
        return;
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
    PFN_vkGetPhysicalDeviceProperties props =
        (PFN_vkGetPhysicalDeviceProperties)gipa((uintptr_t)T.inst, "vkGetPhysicalDeviceProperties");
    VkPhysicalDeviceProperties p;
    props(T.phys, &p);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_AUTO, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    if (u) {
        uint32_t c = rl_upscaler_choice(u);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && p.vendorID == 0x1002)
            CHECK(c == RL_UPSCALE_FSR3 || c == RL_UPSCALE_FSR2 || c == RL_UPSCALE_TAA);
        else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            CHECK(c == RL_UPSCALE_DLSS || c == RL_UPSCALE_FALLBACK_TEMPORAL || c == RL_UPSCALE_TAA);
        else
            CHECK_EQ(c, RL_UPSCALE_TAA);
    }
    rl_upscaler_free(u);
}

TEST(upscale_vendor_fallback_reports_the_recorded_choice)
{
    if (!start())
        return;
    int a, b;
    still_pictures(RL_UPSCALE_XESS, "XeSS fallback", &a, &b);
    CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_FSR2);
    CHECK_EQ(a, 0);
    still_pictures(RL_UPSCALE_FSR4, "FSR 4 fallback", &a, &b);
    CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_FSR2);
    CHECK_EQ(a, 0);
}

/** @brief SMAAResolvePS's point reprojection and velocity rejection on actual neighbourhood-blended frames.
 * A second instance reset every frame supplies the unaccumulated subsamples. */
TEST(upscale_smaa_t2x_resolves_exactly_two_jittered_samples)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    enum { W = 63, H = 39, N = W * H };
    static uint32_t src[N], prev[N], cur[N], got[N];
    static float depth[N], motion[N * 2];
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_SMAA_T2X, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    CHECK(rl_upscale_temporal(RL_UPSCALE_SMAA_T2X));
    CHECK_EQ(rl_upscale_native_aa(RL_POST_AA_SMAA_T2X), RL_UPSCALE_SMAA_T2X);
    CHECK_EQ(rl_upscale_spatial(RL_UPSCALE_SMAA_T2X), RL_UPSCALE_BILINEAR);
    rl_upscaler *single = rl_upscaler_new(&d, RL_UPSCALE_SMAA_T2X, RL_UPSCALE_IMAGES);
    CHECK(single != NULL);
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(W, H, VK_FORMAT_R32_SFLOAT, 4), mv = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8);
    fill(&dst, NULL);
    fill(&dep, depth);
    rl_upscale_inputs ui = { .color = view_of(&color), .out = view_of(&dst), .depth = view_of(&dep),
                             .motion = view_of(&mv), .motion_scale = { 1, 1 }, .pre_exposure = 1,
                             .in = { 0, 0, W, H }, .out_rect = { 0, 0, W, H } };
    fill(&color, src);
    fill(&mv, motion);
    CHECK(run_stage(u, &ui));
    CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_SMAA_T2X);
    int worst = 0, blended = 0, softened = 0;
    for (int frame = 0; frame < 6; frame++) {
        scene(src, W, H);
        int dx = frame < 3 ? -2 : 0;
        for (int i = 0; i < N; i++) {
            src[i] ^= (uint32_t)(frame * 41);
            motion[2 * i] = (float)dx;
        }
        fill(&color, src);
        fill(&mv, motion);
        ui.jitter[0] = ui.jitter[1] = frame % 2 ? -0.25f : 0.25f;
        ui.reset = true;
        CHECK(run_stage(single, &ui));
        read_back(&dst, cur);
        ui.reset = frame == 5;
        CHECK(run_stage(u, &ui));
        read_back(&dst, got);
            for (int i = 0; i < N; i++) {
            bool use = !ui.reset && frame != 0 && frame != 3 && i % W + dx >= 0;
            softened += (cur[i] & 0xffffff) != (src[i] & 0xffffff);
            for (int shift = 0; shift < 24; shift += 8) {
                int a = (cur[i] >> shift) & 255;
                int b = use ? (prev[i + dx] >> shift) & 255 : a;
                int diff = abs((int)((got[i] >> shift) & 255) - (a + b + 1) / 2);
                worst = diff > worst ? diff : worst;
                blended += use && abs(a - b) > 16;
            }
        }
        memcpy(prev, cur, sizeof prev);
    }
    printf("    SMAA T2x: %d softened pixels, %d mixed channels, resolve error %d\n", softened, blended, worst);
    CHECK(softened > 100 && blended > 100 && worst <= 1);
    ui.motion.handle = 0;
    ui.jitter[0] = ui.jitter[1] = 0;
    CHECK(run_stage(u, &ui));
    CHECK_EQ(rl_upscale_effective(), RL_UPSCALE_BILINEAR);
    read_back(&dst, got);
    CHECK(memcmp(got, src, sizeof got) == 0);
    rl_upscaler_free(single);
    rl_upscaler_free(u);
    image_free(&color);
    image_free(&dep);
    image_free(&mv);
    image_free(&dst);
}

TEST(upscale_smaa_t2x_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (T_NEED_VK(rl_vkdev_probe()) && T_CHECK_SETUP(start()))
        takes_dlss_conventions(RL_UPSCALE_SMAA_T2X, "smaa_t2x");
}

TEST(upscale_taa_keeps_still_pictures_at_ratio_one)
{
    if (!start())
        return;
    int a, b;
    still_pictures(RL_UPSCALE_TAA, "taa", &a, &b);
    CHECK_EQ(a, 0);
    CHECK(b <= 2);
}

static void hdr_history(bool border)
{
    if (!start())
        return;
    enum { W = 32, H = 16 };
    float source[W * H][4] = { 0 }, depth[W * H], got[4 * W * H][4];
    uint16_t motion[W * H][2] = { 0 };
    for (int i = 0; i < W * H; ++i) {
        depth[i] = 0.5f;
        motion[i][0] = border ? 0xb400 : 0x3400; /* A quarter render pixel, half a display pixel. */
    }
    img color = image(W, H, VK_FORMAT_R32G32B32A32_SFLOAT, 16);
    img dst = image(2 * W, 2 * H, VK_FORMAT_R32G32B32A32_SFLOAT, 16);
    img dep = image(W, H, VK_FORMAT_R32_SFLOAT, 4), mv = image(W, H, VK_FORMAT_R16G16_SFLOAT, 4);
    if (!border) {
        source[0][0] = NAN;
        source[1][1] = INFINITY;
        source[2][1] = -INFINITY;
    }
    fill(&dst, NULL);
    fill(&dep, depth);
    fill(&mv, motion);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_TAA, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    rl_upscale_inputs ui = { .color = view_of(&color),
                             .depth = view_of(&dep),
                             .motion = view_of(&mv),
                             .motion_scale = { 1.0f, 1.0f },
                             .pre_exposure = 1.0f,
                             .hdr = true,
                             .in = { 0, 0, W, H },
                             .out = view_of(&dst),
                             .out_rect = { 0, 0, 2 * W, 2 * H } };
    float peak = 0.0f;
    bool bounded = true;
    for (int f = 0; f < 32; ++f) {
        /* A single bright pixel against the left border, then a cut to black without
         * resetting history. Half-pixel motion samples the clamp at the screen edge. */
        bool lit = f % 16 < 8;
        if (border) {
            ui.jitter[0] = f % 2 ? -0.375f : 0.375f;
            ui.jitter[1] = f % 4 < 2 ? -0.25f : 0.25f;
            for (int k = 0; k < 3; ++k)
                source[W * (H / 2)][k] = lit ? 64.0f : 0.0f;
        } else {
            /* Move the edge left by a quarter texel per frame, including subpixel coverage. */
            for (int i = 3; i < W * H; ++i) {
                float v = (float)(i % W - W / 2 + 1) + 0.25f * (float)(f > 1 ? f - 1 : 0);
                source[i][2] = 64.0f * fminf(1.0f, fmaxf(v, 0.0f));
                source[i][0] = 0.5f * source[i][2];
            }
        }
        fill(&color, source);
        ui.reset = f == 0;
        CHECK(run_stage(u, &ui));
        read_back(&dst, got);
        for (int i = 0; i < 4 * W * H; ++i) {
            peak = fmaxf(peak, got[i][2]);
            for (int k = 0; k < 3; ++k) {
                float limit = k == 0 ? 32.0f : k == 1 ? 0.0f : 64.0f;
                if (border) {
                    /* At 2x the jittered 3x3 gather reaches at most five columns from
                     * the border, then RCAS adds one. A dark frame has no support. */
                    int x = i % (2 * W), y = i / (2 * W);
                    limit = lit && x < 6 && y >= H - 4 && y <= H + 5 ? 64.0f : 0.0f;
                }
                bounded &= got[i][k] >= 0.0f && got[i][k] <= limit;
            }
        }
    }
    printf("    HDR %s: blue peak %g (source 64)\n", border ? "border" : "pan", (double)peak);
    rl_upscaler_free(u);
    image_free(&color);
    image_free(&dst);
    image_free(&dep);
    image_free(&mv);
    CHECK(peak > (border ? 50.0f : 60.0f));
    CHECK(bounded);
}

TEST(upscale_taa_hdr_pan_keeps_a_bright_edge_bounded)
{
    hdr_history(false);
}

TEST(upscale_taa_hdr_border_pixel_cannot_grow_or_persist)
{
    hdr_history(true);
}

TEST(upscale_taa_sharpening_changes_a_soft_edge_and_keeps_a_flat_field)
{
    if (!start())
        return;
    enum { W = 64, H = 48 };
    static uint32_t edge[W * H], flat[W * H], plain[W * H], sharp[W * H], flat_sharp[W * H];
    for (uint32_t i = 0; i < W * H; i++) {
        float t = ((float)(i % W) - 28.0f) / 8.0f;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        uint32_t v = (uint32_t)lrintf(40.0f + 170.0f * t * t * (3.0f - 2.0f * t));
        edge[i] = 0xff000000u | v | v << 8 | v << 16;
        flat[i] = 0xff6080a0u;
    }
    CHECK(rl_settings_set("picture.taa_sharpness", "0") == RL_SETTING_OK);
    CHECK(temporal_run(RL_UPSCALE_TAA, edge, W, H, plain));
    CHECK(rl_settings_set("picture.taa_sharpness", "1") == RL_SETTING_OK);
    CHECK(temporal_run(RL_UPSCALE_TAA, edge, W, H, sharp));
    CHECK(temporal_run(RL_UPSCALE_TAA, flat, W, H, flat_sharp));
    CHECK(rl_settings_set("picture.taa_sharpness", "0.5") == RL_SETTING_OK);
    int edge_diff = 0, flat_diff = 0, plain_diff = 0;
    for (uint32_t i = 0; i < W * H; i++)
        for (int k = 0; k < 3; k++) {
            int a = (int)((plain[i] >> (8 * k)) & 0xff), b = (int)((sharp[i] >> (8 * k)) & 0xff);
            int f = (int)((flat_sharp[i] >> (8 * k)) & 0xff), e = (int)((edge[i] >> (8 * k)) & 0xff);
            edge_diff = abs(a - b) > edge_diff ? abs(a - b) : edge_diff;
            plain_diff = abs(a - e) > plain_diff ? abs(a - e) : plain_diff;
            int g = abs(f - (int)((flat[i] >> (8 * k)) & 0xff));
            flat_diff = g > flat_diff ? g : flat_diff;
        }
    printf("    taa 64x48 soft edge: sharpened differs by up to %d, plain by %d from the input; flat field by %d\n",
           edge_diff, plain_diff, flat_diff);
    CHECK(plain_diff <= 1);
    CHECK(edge_diff >= 4);
    CHECK(flat_diff <= 1);
}

TEST(upscale_taa_takes_the_jitter_and_motion_vectors_as_dlss_gives_them)
{
    if (start())
        takes_dlss_conventions(RL_UPSCALE_TAA, "taa");
}

/* ---------------------------------------------------------------- FidelityFX frame interpolation (ffxfi.h) */

TEST(ffxfi_makes_a_moving_square_halfway_between_two_frames)
{
    if (!start())
        return;
    rl_post_device dev = device();
    rl_ffxfi *fi = rl_ffxfi_new(&dev);
    if (!fi) {
        printf("    (FidelityFX frame interpolation does not run on this device)\n");
        return;
    }
    enum { W = 128, H = 64, SIDE = 16, STEP = 8, FRAMES_RUN = 6, Y0 = 24 };
    static uint32_t px[W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    const uint32_t bg = 0xff404040u, red = 0xff2020f0u;
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    fill(&out, NULL);
    int x0 = 0;
    bool ok = true;
    for (int frame = 0; frame < FRAMES_RUN && ok; frame++) {
        x0 = 16 + frame * STEP;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bool sq = x >= x0 && x < x0 + SIDE && y >= Y0 && y < Y0 + SIDE;
                px[y * W + x] = sq ? red : bg;
                mv[(y * W + x) * 2] = sq ? -(float)STEP : 0.0f;
                mv[(y * W + x) * 2 + 1] = 0.0f;
                depth[y * W + x] = sq ? 0.9f : 0.1f;
            }
        fill(&color, px);
        fill(&m, mv);
        fill(&d, depth);
        rl_ffxfi_prepare_in pin = { .depth = view_of(&d),
                                    .motion = view_of(&m),
                                    .render_w = W,
                                    .render_h = H,
                                    .display_w = W,
                                    .display_h = H,
                                    .motion_scale = { 1.0f, 1.0f },
                                    .depth_inverted = true };
        rl_ffxfi_frame_in fin = { .color = view_of(&color),
                                  .out = view_of(&out),
                                  .camera_near = 0.1f,
                                  .camera_far = 100.0f,
                                  .fov_y = 1.0f,
                                  .frame_ms = 33.3f,
                                  .reset = frame == 0 };
        begin();
        barrier_all();
        ok = rl_ffxfi_prepare(fi, (uint64_t)(uintptr_t)T.cb, &pin) &&
             rl_ffxfi_dispatch(fi, (uint64_t)(uintptr_t)T.cb, &fin);
        barrier_all();
        submit();
        rl_ffxfi_retire(fi);
    }
    CHECK(ok);
    read_back(&out, got);
    /* The last frame's square is at x0, the one before at x0 - STEP: half-way it covers x0 - STEP / 2. */
    int wrong = 0, lead = 0, trail = 0;
    for (int y = 4; y < H - 4; y++)
        for (int x = 4; x < W - 4; x++) {
            int mx = x0 - STEP / 2;
            bool want = x >= mx && x < mx + SIDE && y >= Y0 && y < Y0 + SIDE;
            int r = (int)(got[y * W + x] & 0xff), want_r = (int)((want ? red : bg) & 0xff);
            bool off = abs(r - want_r) > 40;
            wrong += off;
            if (y >= Y0 + 2 && y < Y0 + SIDE - 2 && x >= mx && x < x0)
                trail += off;
            if (y >= Y0 + 2 && y < Y0 + SIDE - 2 && x >= mx + SIDE && x < x0 + SIDE)
                lead += off;
        }
    printf("    ffxfi %dx%d: a %d px square moving %d px a frame, made half-way: %d pixels off, %d in the strip "
           "only the half-way square covers, %d in the strip only the new frame covers\n",
           W, H, SIDE, STEP, wrong, trail, lead);
    CHECK(wrong * 50 < W * H);
    CHECK_EQ(trail, 0);
    CHECK_EQ(lead, 0);
    rl_ffxfi_free(fi);
    image_free(&color);
    image_free(&out);
    image_free(&m);
    image_free(&d);
}

/**
 * @brief A non-repeating pattern of pure red, green and blue 4 px cells at (x, y). FidelityFX weighs the flow against
 * the game's motion by how alike (in direction) the colours each one lands on are, so only a pattern whose colours
 * differ a lot under the wrong motion shows the flow winning over zero game motion; greys always look alike.
 */
static uint32_t flow_pattern(int x, int y)
{
    uint32_t hsh = (uint32_t)(x >> 2) * 73856093u ^ (uint32_t)(y >> 2) * 19349663u;
    hsh ^= hsh >> 13;
    hsh *= 0x5bd1e995u;
    hsh ^= hsh >> 15;
    return 0xff000000u | 230u << (8 * (hsh % 3));
}

TEST(ffxfi_optical_flow_makes_a_pan_halfway_without_motion_vectors)
{
    if (!start())
        return;
    rl_post_device dev = device();
    rl_ffxfi *fi = rl_ffxfi_new(&dev);
    if (!fi) {
        printf("    (FidelityFX frame interpolation does not run on this device)\n");
        return;
    }
    enum { W = 256, H = 128, STEP = 8, FRAMES_RUN = 14 };
    static uint32_t px[W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    fill(&out, NULL);
    fill(&m, mv);
    for (int i = 0; i < W * H; i++)
        depth[i] = 0.5f;
    fill(&d, depth);
    int shift = 0;
    bool ok = true;
    for (int frame = 0; frame < FRAMES_RUN && ok; frame++) {
        shift = frame * STEP;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                px[y * W + x] = flow_pattern(x - shift, y);
        fill(&color, px);
        rl_ffxfi_prepare_in pin = { .depth = view_of(&d),
                                    .motion = view_of(&m),
                                    .render_w = W,
                                    .render_h = H,
                                    .display_w = W,
                                    .display_h = H,
                                    .motion_scale = { 1.0f, 1.0f },
                                    .depth_inverted = true };
        rl_ffxfi_frame_in fin = { .color = view_of(&color),
                                  .out = view_of(&out),
                                  .camera_near = 0.1f,
                                  .camera_far = 100.0f,
                                  .fov_y = 1.0f,
                                  .frame_ms = 33.3f,
                                  .reset = frame == 0 };
        begin();
        barrier_all();
        ok = rl_ffxfi_prepare(fi, (uint64_t)(uintptr_t)T.cb, &pin) &&
             rl_ffxfi_dispatch(fi, (uint64_t)(uintptr_t)T.cb, &fin);
        barrier_all();
        submit();
        rl_ffxfi_retire(fi);
    }
    CHECK(ok);
    read_back(&out, got);
    int off = 0, off_cur = 0, off_blend = 0, n = 0;
    for (int y = 32; y < H - 32; y++)
        for (int x = 40; x < W - 40; x++, n++) {
            int have = (int)(got[y * W + x] & 0xff);
            off += abs((int)(flow_pattern(x - shift + STEP / 2, y) & 0xff) - have) > 40;
            off_cur += abs((int)(flow_pattern(x - shift, y) & 0xff) - have) > 40;
            int pv = (int)(flow_pattern(x - shift + STEP, y) & 0xff), cv = (int)(flow_pattern(x - shift, y) & 0xff);
            off_blend += abs((pv + cv) / 2 - have) > 40;
        }

    bool flow = rl_ffxfi_has_optical_flow(fi);
    printf("    ffxfi %s %dx%d pan of %d px, no motion vectors: %d of %d inner pixels off the half-way pan, %d off "
           "the new frame, %d off the blend of both\n",
           flow ? "with optical flow" : "without optical flow (subgroups too narrow)", W, H, STEP, off, n, off_cur,
           off_blend);
    /* Without flow the game's (zero) motion holds: the two frames blended in place. */
    /* The flow's 8 px blocks straddle the pattern's 4 px cells: their edges stay soft, the cells land half-way. */
    if (flow)
        CHECK(off * 4 < n && off * 2 < off_blend);
    else
        CHECK(off_blend * 20 < n);
    rl_ffxfi_free(fi);
    image_free(&color);
    image_free(&out);
    image_free(&m);
    image_free(&d);
}

/**
 * @brief A low contrast cell pattern (the same hue, three brightness levels): the grass of a field. FidelityFX's bias
 * between game motion and flow is a colour similarity that stays near 1 for such frames whatever the motion.
 */
static uint32_t soft_pattern(int x, int y)
{
    uint32_t hsh = (uint32_t)(x >> 2) * 73856093u ^ (uint32_t)(y >> 2) * 19349663u;
    hsh ^= hsh >> 13;
    hsh *= 0x5bd1e995u;
    hsh ^= hsh >> 15;
    uint32_t v = 150u + 12u * (hsh % 3);
    return 0xff000000u | v << 16 | v << 8 | v;
}

static void check_flow_pan(int frames)
{
    if (!start())
        return;
    rl_post_device dev = device();
    rl_ffxfi *fi = rl_ffxfi_new(&dev);
    if (!fi || !rl_ffxfi_has_optical_flow(fi)) {
        printf("    (no optical flow on this device)\n");
        rl_ffxfi_free(fi);
        return;
    }
    enum { W = 256, H = 128, STEP = 8 };
    static uint32_t px[W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    fill(&out, NULL);
    fill(&m, mv);
    for (int i = 0; i < W * H; i++)
        depth[i] = 0.5f;
    fill(&d, depth);
    int shift = 0;
    bool ok = true;
    for (int frame = 0; frame < frames && ok; frame++) {
        shift = frame * STEP;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                px[y * W + x] = soft_pattern(x - shift, y);
        fill(&color, px);
        rl_ffxfi_prepare_in pin = { .depth = view_of(&d),
                                    .motion = view_of(&m),
                                    .render_w = W,
                                    .render_h = H,
                                    .display_w = W,
                                    .display_h = H,
                                    .motion_scale = { 1.0f, 1.0f },
                                    .depth_inverted = true };
        rl_ffxfi_frame_in fin = { .color = view_of(&color),
                                  .out = view_of(&out),
                                  .camera_near = 0.1f,
                                  .camera_far = 100.0f,
                                  .fov_y = 1.0f,
                                  .frame_ms = 33.3f,
                                  .optical_flow_only = true,
                                  .reset = frame == 0 };
        begin();
        barrier_all();
        ok = rl_ffxfi_prepare(fi, (uint64_t)(uintptr_t)T.cb, &pin) &&
             rl_ffxfi_dispatch(fi, (uint64_t)(uintptr_t)T.cb, &fin);
        barrier_all();
        submit();
        rl_ffxfi_retire(fi);
    }
    CHECK(ok);
    read_back(&out, got);
    long err_half = 0, err_blend = 0;
    int n = 0;
    for (int y = 32; y < H - 32; y++)
        for (int x = 40; x < W - 40; x++, n++) {
            int have = (int)(got[y * W + x] & 0xff);
            int pv = (int)(soft_pattern(x - shift + STEP, y) & 0xff), cv = (int)(soft_pattern(x - shift, y) & 0xff);
            err_half += abs((int)(soft_pattern(x - shift + STEP / 2, y) & 0xff) - have);
            err_blend += abs((pv + cv) / 2 - have);
        }
    printf("    ffxfi flow alone, low contrast pan of %d px: mean error %.2f from the half-way pan, %.2f from the blend\n",
           STEP, (double)err_half / n, (double)err_blend / n);
    /* The flow's colour must win over the zero game motion even where both candidates look alike. */
    CHECK(err_half * 2 < err_blend);
    rl_ffxfi_free(fi);
    image_free(&color);
    image_free(&out);
    image_free(&m);
    image_free(&d);
}

TEST(ffxfi_optical_flow_alone_pans_low_contrast_frames_halfway_not_blended)
{
    check_flow_pan(14);
}

TEST(ffxfi_first_pair_after_a_history_break_warps_instead_of_blending)
{
    check_flow_pan(2);
}

/** @brief A texture for the moving square of the gate tests: not the background's pattern, so only the right motion finds it. */
static uint32_t square_pattern(int x, int y)
{
    uint32_t hsh = (uint32_t)(x >> 1) * 2654435761u ^ (uint32_t)(y >> 1) * 40503u;
    hsh ^= hsh >> 11;
    hsh *= 0x27d4eb2du;
    hsh ^= hsh >> 15;
    uint32_t v = 40u + 40u * (hsh % 5);
    return 0xff000000u | (255u - v) << 16 | v << 8 | (v ^ 0x90u);
}

/** @brief Whether two pictures' pixels differ by more than 40 in any channel. */
static bool pixel_off(uint32_t a, uint32_t b)
{
    for (int s = 0; s < 24; s += 8)
        if (abs((int)((a >> s) & 0xff) - (int)((b >> s) & 0xff)) > 40)
            return true;
    return false;
}

typedef struct gate_result {
    bool made, flow;
    int bg_off, square_off;
    int bg_n, square_n;
} gate_result;

/**
 * @brief A background panning step px per frame to the right (camera vectors say so with cam = 1, -1 means
 * the opposite) and, with square, a 32 px square moving 6 px a frame down that the camera's vectors get wrong; the
 * numbers of pixels off the half-way picture. cam = 0 selects the flow-only reference.
 */
static gate_result gate_run(int step, int cam, bool square, bool gate)
{
    gate_result r = { 0 };
    if (!start())
        return r;
    rl_post_device dev = device();
    rl_ffxfi *fi = rl_ffxfi_new(&dev);
    r.flow = fi && rl_ffxfi_has_optical_flow(fi);
    if (!r.flow) {
        rl_ffxfi_free(fi);
        return r;
    }
    enum { W = 256, H = 128, SQ = 32, DOWN = 6, FRAMES_RUN = 14 };
    static uint32_t px[W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), out = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    for (int i = 0; i < W * H; i++) {
        mv[2 * i] = -(float)(cam * step);
        mv[2 * i + 1] = 0.0f;
        depth[i] = 0.5f;
    }
    fill(&out, NULL);
    fill(&m, mv);
    fill(&d, depth);
    int shift = 0, sy = 0;
    bool ok = true;
    for (int frame = 0; frame < FRAMES_RUN && ok; frame++) {
        shift = frame * step;
        sy = 12 + frame * DOWN;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bool in_sq = square && x >= 100 && x < 100 + SQ && y >= sy && y < sy + SQ;
                px[y * W + x] = in_sq ? square_pattern(x - 100, y - sy) : flow_pattern(x - shift, y);
            }
        fill(&color, px);
        rl_ffxfi_prepare_in pin = { .depth = view_of(&d),
                                    .motion = view_of(&m),
                                    .render_w = W,
                                    .render_h = H,
                                    .display_w = W,
                                    .display_h = H,
                                    .motion_scale = { 1.0f, 1.0f },
                                    .depth_inverted = true };
        rl_ffxfi_frame_in fin = { .color = view_of(&color),
                                  .out = view_of(&out),
                                  .camera_near = 0.1f,
                                  .camera_far = 100.0f,
                                  .fov_y = 1.0f,
                                  .frame_ms = 33.3f,
                                  .gate_camera = gate,
                                  .optical_flow_only = cam == 0,
                                  .reset = frame == 0 };
        begin();
        barrier_all();
        ok = rl_ffxfi_prepare(fi, (uint64_t)(uintptr_t)T.cb, &pin) &&
             rl_ffxfi_dispatch(fi, (uint64_t)(uintptr_t)T.cb, &fin);
        barrier_all();
        submit();
        rl_ffxfi_retire(fi);
    }
    r.made = ok;
    read_back(&out, got);
    int bg_bad = 0, sq_bad = 0;
    int half = sy - DOWN / 2;
    for (int y = 16; y < H - 16; y++)
        for (int x = 40; x < W - 40; x++) {
            bool near_sq = square && x >= 100 - 12 && x < 100 + SQ + 12 && y >= half - 12 && y < half + SQ + 12;
            bool in_sq = square && x >= 104 && x < 100 + SQ - 4 && y >= half + 4 && y < half + SQ - 4;
            if (in_sq) {
                r.square_n++;
                sq_bad += pixel_off(got[y * W + x], square_pattern(x - 100, y - half));
            } else if (!near_sq) {
                r.bg_n++;
                bg_bad += pixel_off(got[y * W + x], flow_pattern(x - shift + step / 2, y));
            }
        }
    r.bg_off = bg_bad;
    r.square_off = sq_bad;
    rl_ffxfi_free(fi);
    image_free(&color);
    image_free(&out);
    image_free(&m);
    image_free(&d);
    return r;
}

/** @brief The camera estimate points the wrong way: gated, the made frame is the flow's pan; ungated, it is not. */
TEST(ffxfi_gate_rejects_a_camera_estimate_that_lands_on_the_wrong_colours)
{
    gate_result on = gate_run(8, -1, false, true), off = gate_run(8, -1, false, false);
    if (!on.flow) {
        printf("    (no optical flow on this device)\n");
        return;
    }
    gate_result flow = gate_run(8, 0, false, false);
    CHECK(on.made && off.made && flow.made);
    printf("    wrong camera, pixels off the half-way pan: gated %d, ungated %d, flow %d of %d\n", on.bg_off,
           off.bg_off, flow.bg_off, on.bg_n);
    CHECK(off.bg_off > flow.bg_off);
    CHECK(abs(on.bg_off - flow.bg_off) <= 1);
}

/** @brief The right estimate is kept where it is right (the background) and the flow takes the square it gets wrong. */
static void check_gate_square(int step)
{
    gate_result on = gate_run(step, 1, true, true), off = gate_run(step, 1, true, false);
    if (!on.flow) {
        printf("    (no optical flow on this device)\n");
        return;
    }
    gate_result flow = gate_run(step, 0, true, false);
    CHECK(on.made && off.made && flow.made);
    printf("    pixels off (gated, ungated, flow): background %d, %d, %d of %d; square %d, %d, %d of %d\n",
           on.bg_off, off.bg_off, flow.bg_off, on.bg_n, on.square_off, off.square_off, flow.square_off, on.square_n);
    CHECK_EQ(on.bg_off, 0);
    CHECK_EQ(off.bg_off, 0);
    CHECK(off.square_off > flow.square_off);
    CHECK(on.square_off <= flow.square_off + 1);
}

TEST(ffxfi_gate_tracks_a_moving_square_over_a_still_background)
{
    check_gate_square(0);
}

TEST(ffxfi_gate_tracks_a_moving_square_during_a_pan)
{
    check_gate_square(8);
}

/* ---------------------------------------------------------------- frame generation (framegen.h) */

/** @brief Moves m from GENERAL to TRANSFER_SRC_OPTIMAL, where the presenter's slot images are when it makes frames. */
static void to_transfer_src(VkImage image)
{
    begin();
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    T.vkCmdPipelineBarrier(T.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                           NULL, 1, &ib);
    submit();
}

/** @brief Reads w x h RGBA8 of an image in TRANSFER_SRC_OPTIMAL. */
static void read_src(VkImage image, uint32_t w, uint32_t h, uint32_t *out)
{
    hbuf b = hbuf_new((size_t)w * h * 4);
    begin();
    barrier_all();
    VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    T.vkCmdCopyImageToBuffer(T.cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.buf, 1, &c);
    barrier_all();
    submit();
    memcpy(out, b.map, (size_t)w * h * 4);
    hbuf_free(&b);
}

/**
 * @brief Makes one frame at t = 1/2 between prev and cur (w x h RGBA8) from motion vectors mv (two floats a pixel,
 * pointing from cur to where the pixel was in prev, in pixels) and depth (1 near), as the upscaler's capture and the
 * presenter's make do; got receives the made frame. False when nothing was made.
 */
static bool fg_one(const uint32_t *prev, const uint32_t *cur, const float *mv, const float *depth, uint32_t w,
                   uint32_t h, bool reset, uint32_t *got)
{
    img a = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), b = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(w, h, VK_FORMAT_R32G32_SFLOAT, 8), d = image(w, h, VK_FORMAT_R32_SFLOAT, 4);
    fill(&a, prev);
    fill(&b, cur);
    fill(&m, mv);
    fill(&d, depth);
    rl_upscale_inputs in = {
        .color = { .handle = (uint64_t)(uintptr_t)b.view, .width = w, .height = h },
        .depth = { .handle = (uint64_t)(uintptr_t)d.view, .width = w, .height = h },
        .depth_inverted = true,
        .motion = { .handle = (uint64_t)(uintptr_t)m.view, .width = w, .height = h },
        .motion_scale = { 1.0f, 1.0f },
        .reset = reset,
        .in = { 0, 0, w, h },
        .out_rect = { 0, 0, w, h },
        .out = { .handle = 1, .width = w, .height = h },
    };
    rl_post_device dev = device();
    uint64_t before = rl_fg_latest();
    begin();
    barrier_all();
    rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
    barrier_all();
    submit();
    rl_fg_capture_retire_slot(0);
    uint64_t field = rl_fg_latest();
    to_transfer_src(a.image);
    to_transfer_src(b.image);
    rl_fg_frame fp = { (uint64_t)(uintptr_t)a.image, VK_FORMAT_R8G8B8A8_UNORM, w, h, 0 };
    rl_fg_frame fc = { (uint64_t)(uintptr_t)b.image, VK_FORMAT_R8G8B8A8_UNORM, w, h, 0 };
    uint64_t out[RL_FG_MADE_MAX] = { 0 };
    rl_post_device dev_fg = device();
    begin();
    bool made = field != before &&
                rl_fg_make(&dev_fg, (uint64_t)(uintptr_t)T.cb, field, &fp, &fc, 1, NULL, out);
    submit();
    if (made)
        read_src((VkImage)(uintptr_t)out[0], w, h, got);
    image_free(&a);
    image_free(&b);
    image_free(&m);
    image_free(&d);
    return made;
}

static void fg_fresh(const char *choice)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.frame_generation", choice) == RL_SETTING_OK);
}

/**
 * @brief Runs frames game frames of pattern p panned step px a frame through rl_fg_make with optical flow (no field),
 * as the presenter does, and reads the last made frame into got. False when a make failed.
 */
static bool fg_flow_run(uint32_t (*p)(int, int), int w, int h, int step, int frames, uint32_t *got)
{
    static uint32_t px[2][256 * 128];
    img fr[2] = { image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4) };
    static float mv[256 * 128 * 2], depth[256 * 128];
    /* A capture starts the stage on this device; frames after it carry no field (RL_FG_FLOW). */
    bool ok = fg_one(px[0], px[0], mv, depth, (uint32_t)w, (uint32_t)h, false, got);
    uint64_t out[RL_FG_MADE_MAX] = { 0 };
    rl_post_device dev = device();
    for (int k = 0; k < frames && ok; k++) {
        img *cur = &fr[k & 1], *prev = &fr[(k + 1) & 1];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                px[k & 1][y * w + x] = p(x - k * step, y);
        fill(cur, px[k & 1]);
        to_transfer_src(cur->image);
        if (k == 0)
            continue;
        rl_fg_frame fp = { (uint64_t)(uintptr_t)prev->image, VK_FORMAT_R8G8B8A8_UNORM, (uint32_t)w, (uint32_t)h, 0 };
        rl_fg_frame fc = { (uint64_t)(uintptr_t)cur->image, VK_FORMAT_R8G8B8A8_UNORM, (uint32_t)w, (uint32_t)h, 0 };
        begin();
        ok = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, RL_FG_FLOW, &fp, &fc, 1, NULL, out);
        submit();
    }
    if (ok)
        read_src((VkImage)(uintptr_t)out[0], (uint32_t)w, (uint32_t)h, got);
    image_free(&fr[0]);
    image_free(&fr[1]);
    return ok;
}

TEST(framegen_external_library_contract)
{
    if (!getenv("RELIFT_TEST_VENDOR_LOG") || !start())
        return;
    fg_fresh("2x");
    CHECK(rl_settings_set("video.frame_generation_method", "fsr4") == RL_SETTING_OK);
    char why[256];
    if (!rl_vendor_load(RL_VENDOR_FSR4FG, why, sizeof why)) {
        fprintf(stderr, "%s\n", why);
        CHECK(false);
        return;
    }
    rl_post_device dev = device();
    rl_vendor_status(RL_VENDOR_FSR4FG, dev.device, NULL);
    enum { W = 128, H = 64 };
    uint32_t pixels[W * H] = { 0 };
    img images[2];
    rl_fg_frame frames[2];
    for (int i = 0; i < 2; i++) {
        images[i] = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
        fill(&images[i], pixels);
        to_transfer_src(images[i].image);
        frames[i] = (rl_fg_frame){ (uint64_t)(uintptr_t)images[i].image, VK_FORMAT_R8G8B8A8_UNORM, W, H, 0 };
    }
    for (int i = 0; i < 2; i++) {
        uint64_t out[RL_FG_MADE_MAX] = { 0 };
        begin();
        bool made = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, RL_FG_FLOW, &frames[i], &frames[1 - i], 1, NULL, out);
        submit();
        CHECK(made == (i == 1));
        if (!made)
            rl_fg_note_skip(RL_FG_FAILED);
        else
            CHECK(out[0] && out[0] != frames[0].image && out[0] != frames[1].image);
    }
    rl_fg_reset();
    rl_vendor_status(RL_VENDOR_FSR4FG, 0, NULL);
    image_free(&images[0]);
    image_free(&images[1]);
}

TEST(framegen_dlss_library_gets_the_real_inputs)
{
    if (!getenv("RELIFT_TEST_VENDOR_LOG") || !getenv("RELIFT_TEST_FG_REAL") || !start())
        return;
    fg_fresh("2x");
    CHECK(rl_settings_set("video.frame_generation_method", "dlssg") == RL_SETTING_OK);
    char why[256];
    if (!rl_vendor_load(RL_VENDOR_DLSSGFG, why, sizeof why)) {
        fprintf(stderr, "%s\n", why);
        CHECK(false);
        return;
    }
    rl_post_device dev = device();
    rl_vendor_status(RL_VENDOR_DLSSGFG, dev.device, NULL);
    enum { W = 128, H = 64 };
    static uint32_t pixels[W * H];
    static float mv[W * H * 2], depth[W * H];
    for (int i = 0; i < W * H; i++) {
        mv[i * 2] = -2.0f;
        depth[i] = 0.9f;
    }
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    img scene = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img frames[3];
    fill(&m, mv);
    fill(&d, depth);
    fill(&scene, pixels);
    rl_fg_frame fr[3];
    for (int i = 0; i < 3; i++) {
        frames[i] = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
        fill(&frames[i], pixels);
        to_transfer_src(frames[i].image);
        fr[i] = (rl_fg_frame){ (uint64_t)(uintptr_t)frames[i].image, VK_FORMAT_R8G8B8A8_UNORM, W, H, 0 };
    }
    /* A reversed-depth perspective with focal lengths 1.5 and 2 and near plane 0.1, the camera still. */
    const float vp[16] = { 1.5f, 0, 0, 0, 0, 2.0f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0 };
    const float still[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    bool made[2] = { true, false };
    for (int k = 0; k < 2; k++) {
        rl_upscale_inputs in = {
            .color = { .handle = (uint64_t)(uintptr_t)scene.view, .width = W, .height = H },
            .depth = { .handle = (uint64_t)(uintptr_t)d.view, .width = W, .height = H },
            .depth_inverted = true,
            .motion = { .handle = (uint64_t)(uintptr_t)m.view, .width = W, .height = H },
            .motion_scale = { 1.0f, 1.0f },
            .in = { 0, 0, W, H },
            .out_rect = { 0, 0, W, H },
            .out = { .handle = (uint64_t)(uintptr_t)scene.view, .image = (uint64_t)(uintptr_t)scene.image,
                     .format = VK_FORMAT_R8G8B8A8_UNORM, .width = W, .height = H },
            .has_view_proj = true,
        };
        memcpy(in.view_proj, vp, sizeof vp);
        memcpy(in.reproject, still, sizeof still);
        begin();
        barrier_all();
        rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
        barrier_all();
        submit();
        rl_fg_capture_retire_slot(0);
        uint64_t field = rl_fg_latest(), out[RL_FG_MADE_MAX] = { 0 };
        begin();
        made[k] = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, field, &fr[k], &fr[k + 1], 1, NULL, out);
        submit();
        if (!made[k])
            rl_fg_note_skip(RL_FG_FAILED);
    }
    /* The first pair seeds the generator's history; the second is made with every input the generator reads. */
    CHECK(!made[0]);
    CHECK(made[1]);
    rl_fg_reset();
    rl_vendor_status(RL_VENDOR_DLSSGFG, 0, NULL);
    for (int i = 0; i < 3; i++)
        image_free(&frames[i]);
    image_free(&scene);
    image_free(&m);
    image_free(&d);
}

/* ---- What DLSS Frame Generation is handed (the fake library keeps each frame: RELIFT_TEST_FG_FRAMES). ---- */

/** @brief The presented size (the upscaler's output) and the game's render size, half of it. */
enum { HO_W = 128, HO_H = 64, HO_RW = 64, HO_RH = 32 };

/** @brief How a game frame's field is made: the upscaler's capture (camera and motion), its capture at a cut, the
 * scene before the UI only (a still camera the layer has no motion for), or a capture without the upscaler's output
 * (no frame before the UI kept). */
typedef enum ho_kind { HO_CAMERA, HO_CUT, HO_SCENE, HO_NO_HUDLESS } ho_kind;

/** @brief One run of game frames through capture and make, as the layer and the presenter do. */
typedef struct ho_run {
    VkFormat swapchain_format;
    uint32_t n;
    const ho_kind *kind;
    /** @brief Game frame k's previous frame is frame prev[k] (NULL: k - 1), to break the pair chain. */
    const int *prev;
    bool require_hud;
    bool made[8];
    rl_fg_vendor_frame got[8];
    uint32_t got_n;
    /** @brief The motion (output pixels) and depth handed with the last made pair, and its colour bytes. */
    float mv[HO_W * HO_H * 2], depth[HO_W * HO_H];
    uint32_t color[HO_W * HO_H], hudless[HO_W * HO_H];
} ho_run;

static float half_to_float(uint16_t h)
{
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, f;
    if (!e)
        return (h & 0x8000 ? -1.0f : 1.0f) * ldexpf((float)m, -24);
    f = e == 31 ? (s | 0x7f800000u | (m << 13)) : (s | ((e + 112) << 23) | (m << 13));
    float v;
    memcpy(&v, &f, 4);
    return v;
}

/** @brief Reads w x h (bpp bytes a texel) of an image the generator was handed, in layout (left there). */
static void read_handed(uint64_t image, VkImageLayout layout, uint32_t w, uint32_t h, uint32_t bpp, void *out)
{
    hbuf b = hbuf_new((size_t)w * h * bpp);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                .oldLayout = layout,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = (VkImage)(uintptr_t)image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    begin();
    T.vkCmdPipelineBarrier(T.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                           NULL, 1, &ib);
    VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    T.vkCmdCopyImageToBuffer(T.cb, (VkImage)(uintptr_t)image, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
    ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.newLayout = layout;
    T.vkCmdPipelineBarrier(T.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                           NULL, 1, &ib);
    submit();
    memcpy(out, b.map, (size_t)w * h * bpp);
    hbuf_free(&b);
}

/**
 * @brief Runs r->n game frames: frame k presented as colour RGBA(k + 1, 64, 128, 255) at HO_W x HO_H, the game's
 * scene colour (the upscaler's input) a different colour at render size, the game's motion -2 render pixels in x with
 * a jitter of 0.25 then 0.75 render pixels (motion jittered), depth 0.9 reversed. False when the fake was not loaded.
 */
static bool ho_play(ho_run *r)
{
    const char *dump = getenv("RELIFT_TEST_FG_FRAMES");
    if (!getenv("RELIFT_TEST_VENDOR_LOG") || !dump || !start())
        return false;
    remove(dump);
    fg_fresh("2x");
    char why[256];
    if (rl_settings_set("video.frame_generation_method", "dlssg") != RL_SETTING_OK ||
        !rl_vendor_load(RL_VENDOR_DLSSGFG, why, sizeof why)) {
        t_fail(__FILE__, __LINE__, "DLSS Frame Generation's fake library loads", 0, 0, 0);
        return false;
    }
    rl_post_device dev = device();
    rl_vendor_status(RL_VENDOR_DLSSGFG, dev.device, NULL);
    static float mv[HO_RW * HO_RH * 2], depth[HO_RW * HO_RH];
    static uint32_t px[HO_W * HO_H], scene_px[HO_RW * HO_RH], ui_px[HO_W * HO_H];
    for (int i = 0; i < HO_RW * HO_RH; i++) {
        mv[i * 2] = -2.0f;
        mv[i * 2 + 1] = 0.0f;
        depth[i] = 0.9f;
        scene_px[i] = 0xff00ff00u;
    }
    for (int i = 0; i < HO_W * HO_H; i++)
        ui_px[i] = 0xff0000ffu;
    img m = image(HO_RW, HO_RH, VK_FORMAT_R32G32_SFLOAT, 8), d = image(HO_RW, HO_RH, VK_FORMAT_R32_SFLOAT, 4);
    img scene = image(HO_RW, HO_RH, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img up = image(HO_W, HO_H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&m, mv);
    fill(&d, depth);
    fill(&scene, scene_px);
    fill(&up, ui_px);
    VkFormat slot_format = (VkFormat)rl_present_slot_format(r->swapchain_format);
    img fr[8];
    const float vp[16] = { 1.5f, 0, 0, 0, 0, 2.0f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0 };
    const float still[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    for (uint32_t k = 0; k < r->n; k++) {
        fr[k] = image(HO_W, HO_H, slot_format, 4);
        for (int i = 0; i < HO_W * HO_H; i++)
            px[i] = 0xff804000u | (k + 1);
        fill(&fr[k], px);
        to_transfer_src(fr[k].image);
    }
    for (uint32_t k = 0; k < r->n; k++) {
        ho_kind kind = r->kind[k];
        begin();
        barrier_all();
        if (kind == HO_SCENE) {
            rl_upscale_image o = view_of(&up);
            uint64_t token = rl_fg_scene_capture(&dev, (uint64_t)(uintptr_t)T.cb, &o, (rl_upscale_rect){ 0, 0, HO_W, HO_H });
            barrier_all();
            submit();
            if (!token || !rl_fg_scene_attach(token, 0, rl_fg_latest()))
                t_fail(__FILE__, __LINE__, "the scene before the UI is attached", 0, 0, 0);
        } else {
            rl_upscale_inputs in = {
                .color = { .handle = (uint64_t)(uintptr_t)scene.view, .width = HO_RW, .height = HO_RH },
                .depth = { .handle = (uint64_t)(uintptr_t)d.view, .width = HO_RW, .height = HO_RH },
                .depth_inverted = true,
                .motion = { .handle = (uint64_t)(uintptr_t)m.view, .width = HO_RW, .height = HO_RH },
                .motion_scale = { 1.0f, 1.0f },
                .motion_jittered = true,
                .jitter = { k & 1 ? 0.75f : 0.25f, 0.0f },
                .reset = kind == HO_CUT,
                .in = { 0, 0, HO_RW, HO_RH },
                .out_rect = { 0, 0, HO_W, HO_H },
                .has_view_proj = true,
            };
            /* Without the upscaler's output image, no frame before the UI is kept. */
            in.out = kind == HO_NO_HUDLESS ? (rl_upscale_image){ .handle = 1, .width = HO_W, .height = HO_H }
                                           : view_of(&up);
            memcpy(in.view_proj, vp, sizeof vp);
            memcpy(in.reproject, still, sizeof still);
            rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
            barrier_all();
            submit();
        }
        rl_fg_capture_retire_slot(0);
        if (!k)
            continue;
        uint32_t p = r->prev ? (uint32_t)r->prev[k] : k - 1;
        rl_fg_frame fp = { (uint64_t)(uintptr_t)fr[p].image, fr[p].format, HO_W, HO_H, 0 };
        rl_fg_frame fc = { (uint64_t)(uintptr_t)fr[k].image, fr[k].format, HO_W, HO_H,
                           kind == HO_NO_HUDLESS && r->require_hud ? rl_fg_latest() : 0 };
        uint64_t out[RL_FG_MADE_MAX] = { 0 };
        begin();
        r->made[k] = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, rl_fg_latest(), &fp, &fc, 1, NULL, out);
        submit();
        if (!r->made[k])
            rl_fg_note_skip(RL_FG_FAILED);
    }
    FILE *f = fopen(dump, "rb");
    r->got_n = f ? (uint32_t)fread(r->got, sizeof r->got[0], 8, f) : 0;
    if (f)
        fclose(f);
    if (r->got_n) {
        const rl_fg_vendor_frame *g = &r->got[r->got_n - 1];
        static uint16_t h[HO_W * HO_H * 2];
        read_handed(g->motion_uv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, HO_W, HO_H, 4, h);
        for (int i = 0; i < HO_W * HO_H * 2; i++)
            r->mv[i] = half_to_float(h[i]);
        read_handed(g->real_depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, HO_W, HO_H, 4, r->depth);
        read_handed(g->color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, HO_W, HO_H, 4, r->color);
        if (g->hudless)
            read_handed(g->hudless, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, HO_W, HO_H, 4, r->hudless);
    }
    rl_fg_reset();
    rl_vendor_status(RL_VENDOR_DLSSGFG, 0, NULL);
    for (uint32_t k = 0; k < r->n; k++)
        image_free(&fr[k]);
    image_free(&scene);
    image_free(&up);
    image_free(&m);
    image_free(&d);
    return true;
}

TEST(framegen_dlss_backbuffer_uses_rgba_slot_for_bgra_swapchain)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_CAMERA };
    r = (ho_run){ .swapchain_format = VK_FORMAT_B8G8R8A8_SRGB, .n = 3, .kind = kinds };
    if (!ho_play(&r))
        return;
    CHECK(r.made[2] && r.got_n == 2);
    const rl_fg_vendor_frame *g = &r.got[1];
    CHECK(g->width == HO_W && g->height == HO_H);
    CHECK(g->color_format == VK_FORMAT_R8G8B8A8_SRGB);
    /* The RGBA bytes of slot 2, with distinct red and blue, not the upscaler's scene colour input. */
    CHECK(r.color[0] == 0xff804003u && r.color[HO_W * HO_H - 1] == 0xff804003u);
}

TEST(framegen_dlss_motion_is_in_output_pixels_without_jitter)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_CAMERA };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 3, .kind = kinds };
    if (!ho_play(&r))
        return;
    CHECK(r.got_n == 2);
    const rl_fg_vendor_frame *g = &r.got[1];
    CHECK(g->mvec_scale_x == 1.0f && g->mvec_scale_y == 1.0f);
    CHECK((g->flags & RL_FG_VF_MOTION) && (g->flags & RL_FG_VF_DEPTH) && (g->flags & RL_FG_VF_DEPTH_INVERTED));
    /* -2 render pixels; the jitter went from 0.75 to 0.25 (unjitter +0.5): -2.5 render, -5 output pixels. */
    int bad = 0;
    for (int i = 0; i < HO_W * HO_H; i++)
        bad += fabsf(r.mv[i * 2] + 5.0f) > 0.01f || fabsf(r.mv[i * 2 + 1]) > 0.01f || fabsf(r.depth[i] - 0.9f) > 1e-6f;
    if (bad)
        fprintf(stderr, "motion[0] %g %g depth %g, %d texels off\n", r.mv[0], r.mv[1], r.depth[0], bad);
    CHECK(!bad);
}

TEST(framegen_dlss_makes_still_camera_pairs_with_zero_motion)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_SCENE, HO_SCENE, HO_CAMERA };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 5, .kind = kinds };
    if (!ho_play(&r))
        return;
    /* The first pair seeds; every later pair is made, scene-only or not, and none resets the generator. */
    CHECK(!r.made[1] && r.made[2] && r.made[3] && r.made[4]);
    CHECK(r.got_n == 4);
    for (uint32_t i = 0; i < r.got_n; i++)
        CHECK(r.got[i].reset == (i == 0));
    const rl_fg_vendor_frame *s = &r.got[2];
    CHECK((s->flags & RL_FG_VF_MOTION) && (s->flags & RL_FG_VF_DEPTH) && (s->flags & RL_FG_VF_CAMERA));
    CHECK(s->clip_to_prev[0] == 1.0f && s->clip_to_prev[5] == 1.0f && s->clip_to_prev[10] == 1.0f &&
          s->clip_to_prev[15] == 1.0f && s->clip_to_prev[3] == 0.0f);
}

TEST(framegen_dlss_scene_only_pair_hands_zero_motion_and_depth)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_SCENE };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 3, .kind = kinds };
    if (!ho_play(&r))
        return;
    CHECK(r.made[2] && r.got_n == 2);
    int bad = 0;
    for (int i = 0; i < HO_W * HO_H; i++)
        bad += r.mv[i * 2] != 0.0f || r.mv[i * 2 + 1] != 0.0f || fabsf(r.depth[i] - 0.9f) > 1e-6f;
    if (bad)
        fprintf(stderr, "motion[0] %g %g depth %g, %d texels off\n", r.mv[0], r.mv[1], r.depth[0], bad);
    CHECK(!bad);
}

TEST(framegen_dlss_resets_only_at_a_start_a_cut_or_a_broken_chain)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_CAMERA, HO_CUT, HO_CAMERA, HO_CAMERA, HO_CAMERA };
    /* Frame 6's pair starts at frame 4, not frame 5: the generator last saw frame 5. */
    static const int prev[] = { 0, 0, 1, 2, 3, 4, 4 };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 7, .kind = kinds, .prev = prev };
    if (!ho_play(&r))
        return;
    CHECK(!r.made[1] && r.made[2] && !r.made[3] && !r.made[4] && r.made[5] && !r.made[6]);
    CHECK(r.got_n == 5);
    uint32_t want[] = { 1, 0, 1, 0, 1 };
    for (uint32_t i = 0; i < r.got_n && i < 5; i++)
        CHECK(r.got[i].reset == want[i]);
}

TEST(framegen_dlss_hudless_is_the_upscaled_scene_before_the_ui)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_CAMERA, HO_CAMERA };
    r = (ho_run){ .swapchain_format = VK_FORMAT_B8G8R8A8_UNORM, .n = 3, .kind = kinds };
    if (!ho_play(&r))
        return;
    CHECK(r.made[2] && r.got_n == 2);
    const rl_fg_vendor_frame *g = &r.got[1];
    CHECK(g->color_format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK((g->flags & RL_FG_VF_HUDLESS) && g->hudless && g->hudless != g->color);
    /* The upscaler's output (the scene before the game's UI), not the presented frame. */
    CHECK(r.hudless[0] == 0xff0000ffu && r.hudless[HO_W * HO_H - 1] == 0xff0000ffu);
}

TEST(framegen_dlss_without_a_frame_before_its_ui_hands_no_hudless)
{
    static ho_run r;
    static const ho_kind kinds[] = { HO_NO_HUDLESS, HO_NO_HUDLESS, HO_NO_HUDLESS };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 3, .kind = kinds };
    if (!ho_play(&r))
        return;
    CHECK(r.made[2] && r.got_n == 2);
    /* The presented frame as the scene would let the UI be interpolated with it: none at all. */
    CHECK(!(r.got[1].flags & RL_FG_VF_HUDLESS) && !r.got[1].hudless);
}

TEST(framegen_dlss_refuses_a_pair_with_an_unavailable_required_hud)
{
    if (!getenv("RELIFT_TEST_VENDOR_LOG") || !getenv("RELIFT_TEST_FG_FRAMES"))
        return;
    static ho_run r;
    static const ho_kind kinds[] = { HO_CAMERA, HO_NO_HUDLESS, HO_NO_HUDLESS };
    r = (ho_run){ .swapchain_format = VK_FORMAT_R8G8B8A8_UNORM, .n = 3, .kind = kinds, .require_hud = true };
    CHECK(ho_play(&r));
    CHECK(!r.made[1] && !r.made[2]);
    CHECK_EQ(r.got_n, 0);
}

TEST(framegen_optical_flow_follows_a_pan_past_32_px)
{
    if (!start())
        return;
    fg_fresh("2x");
    enum { W = 256, H = 128, STEP = 40, FRAMES_RUN = 16 };
    static uint32_t got[W * H];
    bool made = fg_flow_run(flow_pattern, W, H, STEP, FRAMES_RUN, got);
    CHECK(made);
    int shift = (FRAMES_RUN - 1) * STEP, off = 0, off_cur = 0, n = 0;
    for (int y = 32; y < H - 32 && made; y++)
        for (int x = 64; x < W - 64; x++, n++) {
            int have = (int)(got[y * W + x] & 0xff);
            off += abs((int)(flow_pattern(x - shift + STEP / 2, y) & 0xff) - have) > 40;
            off_cur += abs((int)(flow_pattern(x - shift, y) & 0xff) - have) > 40;
        }
    rl_post_device dev = device();
    rl_ffxfi *probe = rl_ffxfi_new(&dev);
    bool flow = rl_ffxfi_has_optical_flow(probe);
    rl_ffxfi_free(probe);
    printf("    framegen %s, a pan of %d px a frame without motion vectors: %d of %d inner pixels off the half-way pan, "
           "%d off the new frame\n",
           flow ? "with optical flow" : "without optical flow", STEP, off, n, off_cur);
    /* A pan past the old 32 px block search: FidelityFX's pyramid flow follows it where its subgroups allow. */
    if (flow)
        CHECK(made && off * 4 < n && off * 2 < off_cur);
    rl_fg_reset();
}

TEST(framegen_with_fidelityfx_moves_a_square_halfway_from_the_games_motion)
{
    if (!start())
        return;
    fg_fresh("2x");
    enum { W = 128, H = 64, SIDE = 16, STEP = 8, FRAMES_RUN = 6, Y0 = 24 };
    static uint32_t px[2][W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    const uint32_t bg = 0xff404040u, red = 0xff2020f0u;
    img fr[2] = { image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4) };
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    rl_post_device dev = device();
    uint64_t out[RL_FG_MADE_MAX] = { 0 };
    bool ok = true;
    int x0 = 0;
    for (int k = 0; k < FRAMES_RUN && ok; k++) {
        x0 = 16 + k * STEP;
        img *cur = &fr[k & 1], *prev = &fr[(k + 1) & 1];
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bool sq = x >= x0 && x < x0 + SIDE && y >= Y0 && y < Y0 + SIDE;
                px[k & 1][y * W + x] = sq ? red : bg;
                mv[(y * W + x) * 2] = sq && k ? -(float)STEP : 0.0f;
                depth[y * W + x] = sq ? 0.9f : 0.1f;
            }
        fill(cur, px[k & 1]);
        fill(&m, mv);
        fill(&d, depth);
        /* The game's upscaler call: motion to where each pixel was, depth inverted (1 near), as DLSS takes them. */
        rl_upscale_inputs in = {
            .color = { .handle = (uint64_t)(uintptr_t)cur->view, .width = W, .height = H },
            .depth = { .handle = (uint64_t)(uintptr_t)d.view, .width = W, .height = H },
            .depth_inverted = true,
            .motion = { .handle = (uint64_t)(uintptr_t)m.view, .width = W, .height = H },
            .motion_scale = { 1.0f, 1.0f },
            .reset = k == 0,
            .in = { 0, 0, W, H },
            .out_rect = { 0, 0, W, H },
            .out = { .handle = 1, .width = W, .height = H },
        };
        begin();
        barrier_all();
        rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
        barrier_all();
        submit();
        uint64_t field = rl_fg_latest();
        to_transfer_src(cur->image);
        if (k == 0)
            continue;
        rl_fg_frame fp = { (uint64_t)(uintptr_t)prev->image, VK_FORMAT_R8G8B8A8_UNORM, W, H, 0 };
        rl_fg_frame fc = { (uint64_t)(uintptr_t)cur->image, VK_FORMAT_R8G8B8A8_UNORM, W, H, 0 };
        begin();
        ok = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, field, &fp, &fc, 1, NULL, out);
        submit();
    }
    CHECK(ok);
    int wrong = 0, strip = 0;
    if (ok) {
        read_src((VkImage)(uintptr_t)out[0], W, H, got);
        int mx = x0 - STEP / 2;
        for (int y = 4; y < H - 4; y++)
            for (int x = 4; x < W - 4; x++) {
                bool want = x >= mx && x < mx + SIDE && y >= Y0 && y < Y0 + SIDE;
                bool off = abs((int)(got[y * W + x] & 0xff) - (int)((want ? red : bg) & 0xff)) > 40;
                wrong += off;
                strip += off && y >= Y0 + 2 && y < Y0 + SIDE - 2 && ((x >= mx && x < x0) || (x >= mx + SIDE && x < x0 + SIDE));
            }
    }
    printf("    framegen with FidelityFX %dx%d: a square moving %d px a frame by the game's motion is made half-way, "
           "%d pixels off, %d in the strips only one of the two squares covers\n",
           W, H, STEP, wrong, strip);
    CHECK(wrong * 50 < W * H);
    CHECK_EQ(strip, 0);
    image_free(&fr[0]);
    image_free(&fr[1]);
    image_free(&m);
    image_free(&d);
    rl_fg_reset();
}

/**
 * @brief The HUD test's frames through rl_fg_capture and rl_fg_make with FidelityFX: a background panning SHIFT px a
 * frame with motion vectors for all of it, the upscaler's output without the HUD, the presented frames with a white bar
 * over the top rows. *hud_wrong counts bar pixels of the made frame that are not the bar, *bg_wrong background pixels
 * off the half-way pan.
 */
typedef enum hud_case { HUD_EXISTING, HUD_NEARER, HUD_UNAVAILABLE } hud_case;

static bool fg_hud_pass(int *hud_wrong, int *bg_wrong, bool separate, bool camera, bool linear, uint32_t *reference,
                        bool shadow, hud_case check)
{
    enum { W = 128, H = 64, SHIFT = 6, FRAMES_RUN = 6, BAR = 8 };
    static uint32_t bgpx[W * H], px[2][W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    img fr[2] = { image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4) };
    img up = image(W, H, linear ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    rl_post_device dev = device();
    uint64_t out[RL_FG_MADE_MAX] = { 0 }, hud_fields[2] = { 0 };
    bool ok = true;
    int shift = 0;
    for (int k = 0; k < FRAMES_RUN && ok; k++) {
        shift = k * SHIFT;
        img *cur = &fr[k & 1], *prev = &fr[(k + 1) & 1];
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bgpx[y * W + x] = flow_pattern(x - shift, y);
                if (linear) {
                    /* The scene is linear 0.5 in one channel; the final fullscreen pass encodes it. */
                    unsigned channel = (bgpx[y * W + x] & 255) ? 0 : (bgpx[y * W + x] & 65280) ? 1 : 2;
                    /* A shader and an sRGB blit can round the same value to adjacent bytes.
                     * Exercise both encodings on every driver, including those that produce 188. */
                    unsigned encoded = y & 1 ? 187u : 188u;
                    bgpx[y * W + x] = 0xff000000u | (encoded << (channel * 8));
                }
                if (!linear && y < BAR && separate && camera)
                    bgpx[y * W + x] |= 0x00404040u;
                /* Fine button glyphs over a moving scene. Include low-contrast antialiased edges
                 * and a changing status indicator, not just an opaque white rectangle. */
                uint32_t hud = (x + k) % 5 == 0 ? 0xff2451e8u : 0xffffffffu;
                if (!linear && separate && camera && x % 3 == 1)
                    hud = bgpx[y * W + x] ^ 0x00010101u;
                px[k & 1][y * W + x] = y < BAR ? hud : bgpx[y * W + x];
                if (reference) {
                    uint32_t c = bgpx[y * W + x];
                    /* 5% black shadow over linear 0.5, encoded to sRGB (0.475 -> 183). */
                    if (shadow && x >= 24 && x < 104 && y >= 16 && y < 48)
                        c = 0xff000000u | (183u << ((c & 255) ? 0 : (c & 65280) ? 8 : 16));
                    px[k & 1][y * W + x] = c;
                }
                if (linear)
                    bgpx[y * W + x] = 14u << ((bgpx[y * W + x] & 255) ? 6 : (bgpx[y * W + x] & 65280) ? 17 : 27);
                mv[(y * W + x) * 2] = k ? -(float)SHIFT : 0.0f;
                depth[y * W + x] = 0.5f;
            }
        fill(&up, bgpx);
        fill(cur, px[k & 1]);
        fill(&m, mv);
        fill(&d, depth);
        rl_upscale_inputs in = {
            .color = { .handle = (uint64_t)(uintptr_t)up.view, .width = W, .height = H },
            .depth = { .handle = (uint64_t)(uintptr_t)d.view, .width = W, .height = H },
            .depth_inverted = true,
            .motion = { .handle = (uint64_t)(uintptr_t)m.view, .width = W, .height = H },
            .motion_scale = { 1.0f, 1.0f },
            .reset = k == 0,
            .in = { 0, 0, W, H },
            .out_rect = { 0, 0, W, H },
            .out = view_of(&up),
        };
        begin();
        barrier_all();
        uint64_t token = 0;
        in.camera_motion = camera;
        if (separate) {
            token = rl_fg_scene_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in.out, in.out_rect);
            if (shadow && (check != HUD_UNAVAILABLE || k != 0)) {
                rl_upscale_image ui;
                if (!rl_fg_ui_target(token, (uint64_t)(uintptr_t)T.cb, &ui)) {
                    submit();
                    ok = false;
                    break;
                }
                submit();
                static uint16_t rgba[W * H * 4];
                for (int y = 16; y < 48; y++)
                    for (int x = 24; x < 104; x++)
                        rgba[(y * W + x) * 4 + 3] = check == HUD_NEARER && !(k & 1) ? 0x3800 : 0x2a66;
                img layer = { .image = (VkImage)(uintptr_t)ui.image, .w = W, .h = H, .bpp = 8 };
                fill(&layer, rgba);
                begin();
                barrier_all();
            }
            in.out.image = 0;
        }
        uint64_t prior = rl_fg_latest();
        /* A larger depth-tested scene supersedes the first camera field before the UI is attached. */
        if (separate && camera && shadow)
            rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
        if (!separate || camera)
            rl_fg_capture(&dev, (uint64_t)(uintptr_t)T.cb, &in);
        if (separate && !camera) {
            ok = rl_fg_scene_attach(token, 0, prior) && rl_fg_latest() == prior + 1 &&
                 !rl_fg_scene_attach(token, 0, prior);
        } else if (separate)
            ok = !rl_fg_scene_attach(token, rl_fg_latest() + 1, prior) &&
                 rl_fg_scene_attach(token, rl_fg_latest(), prior) && !rl_fg_scene_attach(token, rl_fg_latest(), prior);
        barrier_all();
        submit();
        if (!ok)
            break;
        uint64_t field = rl_fg_latest();
        hud_fields[k & 1] = check != HUD_EXISTING && (check != HUD_UNAVAILABLE || k) ? field : 0;
        to_transfer_src(cur->image);
        if (k == 0)
            continue;
        rl_fg_frame fp = { (uint64_t)(uintptr_t)prev->image, VK_FORMAT_R8G8B8A8_UNORM, W, H, hud_fields[(k + 1) & 1] };
        rl_fg_frame fc = { (uint64_t)(uintptr_t)cur->image, VK_FORMAT_R8G8B8A8_UNORM, W, H, hud_fields[k & 1] };
        begin();
        const float phases[3] = { 0.26f, 0.5f, 0.74f };
        ok = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, field, &fp, &fc, check == HUD_NEARER ? 3 : 1,
                        check == HUD_NEARER ? phases : NULL, out);
        submit();
        if (check == HUD_UNAVAILABLE)
            break;
    }
    *hud_wrong = *bg_wrong = 0;
    if (ok && check == HUD_NEARER) {
        static uint32_t next[W * H], midway[W * H];
        read_src((VkImage)(uintptr_t)out[0], W, H, got);
        read_src((VkImage)(uintptr_t)out[1], W, H, midway);
        read_src((VkImage)(uintptr_t)out[2], W, H, next);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                size_t i = y * W + x;
                if (x >= 24 && x < 104 && y >= 16 && y < 48) {
                    for (unsigned ch = 0; ch < 24; ch += 8) {
                        unsigned a = (got[i] >> ch) & 255, b = (next[i] >> ch) & 255;
                        *hud_wrong += b && !(a < b);
                    }
                } else {
                    *bg_wrong += got[i] != next[i];
                }
                *hud_wrong += midway[i] != next[i];
            }
    }
    if (ok && check == HUD_EXISTING) {
        read_src((VkImage)(uintptr_t)out[0], W, H, got);
        if (reference && !shadow)
            memcpy(reference, got, sizeof got);
        for (int y = 0; y < H; y++)
            for (int x = SHIFT; x < W - SHIFT; x++) {
                if (reference) {
                    /* Compare the entire region including both sides of the shadow boundary, all channels. */
                    bool covered = x >= 24 && x < 104 && y >= 16 && y < 48;
                    for (unsigned ch = 0; ch < 24; ch += 8) {
                        int v = (reference[y * W + x] >> ch) & 255;
                        float e = v / 255.0f;
                        if (covered && shadow)
                            e = e <= 0.04045f ? e * 0.95f : (e + 0.055f) * powf(0.95f, 1.0f / 2.4f) - 0.055f;
                        int error = abs((int)((got[y * W + x] >> ch) & 255) - (int)lroundf(e * 255));
                        if (covered)
                            *hud_wrong += error > 1;
                        else
                            *bg_wrong += error != 0;
                    }
                } else if (y < BAR)
                    *hud_wrong += got[y * W + x] != px[(FRAMES_RUN - 1) & 1][y * W + x];
                else if (y > BAR + 4)
                    *bg_wrong += abs((flow_pattern(x - shift + SHIFT / 2, y) & 0xff ? (linear ? 188 : 230) : 0) -
                                     (int)(got[y * W + x] & 0xff)) > 40;
            }
    }
    image_free(&fr[0]);
    image_free(&fr[1]);
    image_free(&up);
    image_free(&m);
    image_free(&d);
    rl_fg_reset();
    return ok;
}

TEST(framegen_translucent_shadow_preserves_interpolated_background)
{
    if (!start())
        return;
    static uint32_t reference[128 * 64];
    int hud, bg;
    fg_fresh("2x");
    CHECK(fg_hud_pass(&hud, &bg, true, true, true, reference, false, HUD_EXISTING));
    fg_fresh("2x");
    CHECK(fg_hud_pass(&hud, &bg, true, true, true, reference, true, HUD_EXISTING));
    CHECK_EQ(bg, 0);
    CHECK_EQ(hud, 0);
}

TEST(framegen_r158_composes_the_nearer_hud)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    int hud, bg;
    fg_fresh("2x");
    CHECK(fg_hud_pass(&hud, &bg, true, true, true, NULL, true, HUD_NEARER));
    CHECK_EQ(bg, 0);
    CHECK_EQ(hud, 0);
}

TEST(framegen_r158_refuses_a_pair_with_an_unavailable_hud)
{
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(start()))
        return;
    int hud, bg;
    fg_fresh("2x");
    CHECK(!fg_hud_pass(&hud, &bg, true, true, true, NULL, true, HUD_UNAVAILABLE));
}

static bool fg_hud_run_format(int *hud_wrong, int *bg_wrong, bool separate, bool camera, bool linear)
{
    return fg_hud_pass(hud_wrong, bg_wrong, separate, camera, linear, NULL, false, HUD_EXISTING);
}

static bool fg_hud_run(int *hud_wrong, int *bg_wrong, bool separate, bool camera)
{
    return fg_hud_run_format(hud_wrong, bg_wrong, separate, camera, false);
}

TEST(framegen_linear_scene_before_ui_matches_the_encoded_display)
{
    if (!start())
        return;
    fg_fresh("2x");
    int hud, bg;
    CHECK(fg_hud_run_format(&hud, &bg, true, true, true));
    CHECK_EQ(hud, 0);
    CHECK(bg * 20 < 128 * 50);
    fg_fresh("2x");
    CHECK(fg_hud_run_format(&hud, &bg, true, false, true));
    CHECK_EQ(hud, 0);
}

TEST(framegen_with_fidelityfx_keeps_a_hud_drawn_after_the_upscaler_still)
{
    if (!start())
        return;
    fg_fresh("2x");
    int hud = 0, bg = 0, hud_without = 0, bg_without = 0;
    setenv("RELIFT_FG_HUDLESS", "0", 1);
    bool ok_without = fg_hud_run(&hud_without, &bg_without, false, false);
    unsetenv("RELIFT_FG_HUDLESS");
    bool ok = fg_hud_run(&hud, &bg, false, false);
    printf("    framegen with FidelityFX, a still HUD bar over a pan whose motion vectors cover it: bar pixels moved %d "
           "with the upscaler's output as the frame without UI (%d without it), background pixels off the half-way "
           "pan %d (%d)\n",
           hud, hud_without, bg, bg_without);
    CHECK(ok && ok_without);
    CHECK_EQ(hud, 0);
    CHECK(hud_without > 0);
    CHECK(bg * 20 < 128 * 50);
}

TEST(framegen_preserves_a_late_ui_pass_without_an_upscaler)
{
    if (!start())
        return;
    fg_fresh("2x");
    int hud, bg;
    CHECK(fg_hud_run(&hud, &bg, true, true));
    CHECK_EQ(hud, 0);
    CHECK(bg * 20 < 128 * 50);
}

TEST(framegen_keeps_the_scene_when_camera_search_fails)
{
    if (!start())
        return;
    fg_fresh("2x");
    int hud, bg;
    CHECK(fg_hud_run(&hud, &bg, true, false));
    CHECK_EQ(hud, 0);
}

TEST(framegen_keeps_the_upscalers_scene_with_reconstructed_motion)
{
    if (!start())
        return;
    fg_fresh("2x");
    int hud, bg;
    CHECK(fg_hud_run(&hud, &bg, false, true));
    CHECK_EQ(hud, 0);
    CHECK(bg * 20 < 128 * 50);
}

TEST(framegen_keeps_game_motion_even_with_a_spatial_upscaler)
{
    if (!start())
        return;
    fg_fresh("2x");
    enum { W = 64, H = 48 };
    img src = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img m = image(W, H, VK_FORMAT_R32G32_SFLOAT, 8), d = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    fill(&src, NULL);
    fill(&dst, NULL);
    fill(&m, NULL);
    fill(&d, NULL);
    rl_upscale_inputs in = { .color = view_of(&src), .out = view_of(&dst), .motion = view_of(&m), .depth = view_of(&d),
                             .motion_scale = { 1, 1 }, .in = { 0, 0, W, H }, .out_rect = { 0, 0, W, H } };
    rl_post_device dev = device();
    rl_upscaler *u = rl_upscaler_new(&dev, RL_UPSCALE_NEAREST, RL_UPSCALE_IMAGES);
    uint64_t before = rl_fg_latest();
    CHECK(run_stage(u, &in));
    CHECK_EQ(rl_fg_latest(), before + 1);
    rl_upscaler_free(u);
    rl_fg_reset();
    image_free(&src);
    image_free(&dst);
    image_free(&m);
    image_free(&d);
}

TEST(framegen_with_fidelityfx_makes_at_most_one_frame_per_game_frame)
{
    CHECK_EQ(rl_fg_most(), 2u);
}

/** @brief Observe real allocations made through the frame generator's device, not the fixture's. */
static uint64_t fg_bytes;
static uint32_t fg_allocations;
static VkExtent3D fg_extent;
static VkFormat fg_format;

static VKAPI_ATTR VkResult VKAPI_CALL fg_image(VkDevice dev, const VkImageCreateInfo *ci,
                                              const VkAllocationCallbacks *cb, VkImage *out)
{
    fg_extent = ci->extent;
    fg_format = ci->format;
    return T.vkCreateImage(dev, ci, cb, out);
}

static VKAPI_ATTR VkResult VKAPI_CALL fg_allocate(VkDevice dev, const VkMemoryAllocateInfo *ai,
                                                 const VkAllocationCallbacks *cb, VkDeviceMemory *memory)
{
    VkResult result = T.vkAllocateMemory(dev, ai, cb, memory);
    if (result == VK_SUCCESS) {
        fg_bytes += ai->allocationSize;
        fg_allocations++;
        if (getenv("RELIFT_UPSCALE_BENCH"))
            printf("    FG allocation %u: %ux%u format %d (0 for buffer), %llu bytes\n", fg_allocations,
                   fg_extent.width, fg_extent.height, fg_format, (unsigned long long)ai->allocationSize);
        fg_extent = (VkExtent3D){ 0 };
        fg_format = VK_FORMAT_UNDEFINED;
    }
    return result;
}

static rlvk_proc RLVK_CALL fg_proc(rlvk_handle dev, const char *name)
{
    if (!strcmp(name, "vkAllocateMemory"))
        return (PFN_vkVoidFunction)fg_allocate;
    if (!strcmp(name, "vkCreateImage"))
        return (PFN_vkVoidFunction)fg_image;
    return T.gdpa(dev, name);
}

static void check_fg_memory(uint32_t w, uint32_t h)
{
    fg_fresh("off");
    uint32_t *px = calloc((size_t)w * h, sizeof *px);
    CHECK(px != NULL);
    img a = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4), b = image(w, h, VK_FORMAT_R8G8B8A8_UNORM, 4);
    fill(&a, px);
    fill(&b, px);
    free(px);
    to_transfer_src(a.image);
    to_transfer_src(b.image);
    rl_fg_frame prev = { (uint64_t)(uintptr_t)a.image, VK_FORMAT_R8G8B8A8_UNORM, w, h, 0 };
    rl_fg_frame cur = { (uint64_t)(uintptr_t)b.image, VK_FORMAT_R8G8B8A8_UNORM, w, h, 0 };
    rl_post_device dev = device();
    rlvk_gipa_fn proc = fg_proc;
    memcpy(&dev.get_device_proc_addr, &proc, sizeof proc);
    uint64_t out[RL_FG_MADE_MAX] = { 0 };
    fg_bytes = fg_allocations = 0;
    for (int on = 0; on < 2; on++) {
        if (on)
            fg_fresh("2x");
        begin();
        bool made = rl_fg_make(&dev, (uint64_t)(uintptr_t)T.cb, RL_FG_FLOW, &prev, &cur, 1, NULL, out);
        submit();
        printf("    FG %s %ux%u: %u allocations, %llu bytes\n", on ? "on" : "off", w, h, fg_allocations,
               (unsigned long long)fg_bytes);
        CHECK_EQ(fg_allocations != 0, on);
        CHECK_EQ(fg_bytes != 0, on);
        CHECK_EQ(made, on);
        rl_fg_reset();
    }
    image_free(&a);
    image_free(&b);
    rl_settings_reset();
}

TEST(framegen_off_allocates_nothing_even_for_a_queued_flow_pair)
{
    if (!start())
        return;
    check_fg_memory(256, 128);
    if (getenv("RELIFT_UPSCALE_BENCH")) {
        check_fg_memory(1280, 720);
        uint64_t small = fg_bytes;
        check_fg_memory(1920, 1080);
        CHECK(fg_bytes > small);
    }
}

TEST(framegen_makes_nothing_off_or_after_a_camera_cut)
{
    if (!start())
        return;
    enum { W = 16, H = 8 };
    static uint32_t prev[W * H], cur[W * H], got[W * H];
    static float mv[W * H * 2], depth[W * H];
    fg_fresh("off");
    CHECK(!fg_one(prev, cur, mv, depth, W, H, false, got));
    fg_fresh("auto");
    CHECK(!fg_one(prev, cur, mv, depth, W, H, true, got));
    CHECK(fg_one(prev, cur, mv, depth, W, H, false, got));
    rl_fg_reset();
    rl_settings_reset();
}

/**
 * @brief The camera motion field is made once a frame for every consumer: rl_motion_camera makes it (frame
 * generation off, a temporal scene upscaler on), the upscaler then reads it and adds no pass of its own, and with
 * frame generation on its capture at scene end stays the frame's one field.
 */
static bool motion_once(const char *fg, uint32_t *passes, uint64_t *fields)
{
    enum { W = 32, H = 16 };
    fg_fresh(fg);
    bool set = rl_settings_set("picture.upscaler", "fsr2") == RL_SETTING_OK;
    img color = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, 4), dst = image(2 * W, 2 * H, VK_FORMAT_R8G8B8A8_UNORM, 4);
    img dep = image(W, H, VK_FORMAT_R32_SFLOAT, 4);
    fill(&color, NULL);
    fill(&dst, NULL);
    fill(&dep, NULL);
    rl_post_device d = device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_FSR2, RL_UPSCALE_IMAGES);
    float cur[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, prev[16];
    memcpy(prev, cur, sizeof prev);
    prev[3] = 0.1f;
    rl_upscale_inputs in = { .color = view_of(&color), .depth = view_of(&dep), .out = view_of(&dst),
                             .pre_exposure = 1.0f, .camera_motion = true, .clip_y_up = true,
                             .in = { 0, 0, W, H }, .out_rect = { 0, 0, 2 * W, 2 * H } };
    bool ok = set && u && rl_upscale_reprojection(cur, prev, in.reproject);
    uint32_t p0 = rl_motion_passes();
    uint64_t f0 = rl_fg_latest();
    rl_upscale_inputs staged;
    begin();
    barrier_all();
    ok = ok && rl_motion_camera(&d, (uint64_t)(uintptr_t)T.cb, &in, &staged) && staged.motion.handle;
    /* As at a late UI boundary, the field was already handed to frame generation at scene end. */
    if (ok && rl_fg_wanted()) {
        rl_fg_capture(&d, (uint64_t)(uintptr_t)T.cb, &staged);
        staged.motion_captured = rl_fg_latest() != f0;
    }
    ok = ok && rl_upscaler_record(u, (uint64_t)(uintptr_t)T.cb, &staged);
    barrier_all();
    submit();
    rl_upscaler_retire(u);
    *passes = rl_motion_passes() - p0;
    *fields = rl_fg_latest() - f0;
    rl_upscaler_free(u);
    rl_fg_reset();
    image_free(&color);
    image_free(&dst);
    image_free(&dep);
    ok = rl_settings_set("picture.upscaler", "auto") == RL_SETTING_OK && ok;
    return ok;
}

TEST(motion_camera_is_one_pass_for_the_upscaler_and_frame_generation)
{
    if (!start())
        return;
    uint32_t passes = 0;
    uint64_t fields = 0;
    CHECK(motion_once("off", &passes, &fields));
    printf("    frame generation off: %u motion passes, %llu fields\n", passes, (unsigned long long)fields);
    CHECK_EQ(passes, 1u);
    CHECK_EQ(fields, 0ull);
    CHECK(motion_once("2x", &passes, &fields));
    printf("    frame generation 2x: %u motion passes, %llu fields\n", passes, (unsigned long long)fields);
    CHECK_EQ(passes, 1u);
    CHECK_EQ(fields, 1ull);
}

/**
 * @brief A game that draws its scene at a dynamic resolution and resolves it into a fixed-size picture: the depth
 * covering in is a smaller rectangle (depth_rect) of the depth image. The camera motion pass gives the upscaler a
 * depth at in's size, each pixel the depth under its center, from the same pass that makes the motion.
 */
TEST(motion_camera_resamples_a_dynamic_resolution_depth_to_the_picture)
{
    if (!start())
        return;
    enum { W = 32, H = 16, DW = 40, DH = 20, RX = 3, RY = 2, RW = 16, RH = 8 };
    fg_fresh("off");
    CHECK(rl_settings_set("picture.upscaler", "fsr2") == RL_SETTING_OK);
    static float depth[DW * DH], got[W * H], geom[DW * DH][4];
    static uint16_t motion[W * H][2];
    for (uint32_t y = 0; y < DH; y++)
        for (uint32_t x = 0; x < DW; x++)
            depth[y * DW + x] = x >= RX && x < RX + RW && y >= RY && y < RY + RH
                                    ? (float)((x - RX) + 1) / 64.0f + (float)(y - RY) / 1024.0f
                                    : 0.9f;
    img dep = image(DW, DH, VK_FORMAT_R32_SFLOAT, 4);
    img vectors = image(DW, DH, VK_FORMAT_R32G32B32A32_SFLOAT, 16);
    for (unsigned i = 0; i < DW * DH; ++i) {
        geom[i][0] = 0.125f;
        geom[i][1] = 0.125f;
        geom[i][2] = i % DW == RX + 1 ? 0.7f : depth[i];
        geom[i][3] = i % DW == RX ? 0.0f : 1.0f;
    }
    fill(&vectors, geom);
    fill(&dep, depth);
    rl_post_device d = device();
    rl_upscale_inputs in = { .depth = view_of(&dep), .camera_motion = true, .clip_y_up = true,
                             .depth_rect = { RX, RY, RW, RH }, .in = { 0, 0, W, H }, .geometry_motion = view_of(&vectors),
                             .out = { .handle = 1, .width = W, .height = H }, .out_rect = { 0, 0, W, H } };
    float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    CHECK(rl_upscale_reprojection(id, id, in.reproject));
    rl_upscale_inputs staged;
    begin();
    barrier_all();
    bool ok = rl_motion_camera(&d, (uint64_t)(uintptr_t)T.cb, &in, &staged);
    barrier_all();
    submit();
    CHECK(ok);
    CHECK(staged.depth.handle && staged.depth.handle != in.depth.handle);
    CHECK(staged.depth.width >= W && staged.depth.height >= H);
    if (ok && staged.depth.width == W && staged.depth.height == H) {
        img back = { .image = (VkImage)(uintptr_t)staged.depth.image, .w = W, .h = H, .bpp = 4,
                     .format = VK_FORMAT_R32_SFLOAT };
        read_back(&back, got);
        int off = 0;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                uint32_t sx = (uint32_t)(((float)x + 0.5f) * RW / W), sy = (uint32_t)(((float)y + 0.5f) * RH / H);
                off += got[y * W + x] != depth[(RY + sy) * DW + RX + sx];
            }
        printf("    depth %ux%u at %u,%u of %ux%u to %ux%u: %d pixels off\n", RW, RH, RX, RY, DW, DH, W, H, off);
        CHECK_EQ(off, 0);
        back.image = (VkImage)(uintptr_t)staged.motion.image;
        back.format = VK_FORMAT_R16G16_SFLOAT;
        read_back(&back, motion);
        for (unsigned i = 0; i < W * H; ++i) {
            /* 2 pixels right, one up. Invalid or occluded fragments keep the identity camera. */
            CHECK_EQ(motion[i][0], i % W < 4 ? 0u : 0x4000u);
            CHECK_EQ(motion[i][1], i % W < 4 ? 0u : 0xbc00u);
        }
    }
    image_free(&vectors);
    image_free(&dep);
    CHECK(rl_settings_set("picture.upscaler", "auto") == RL_SETTING_OK);
}

/** @brief The descriptor pools the stages allocate from and reset, as the device calls them are seen. */
static struct {
    VkDescriptorPool allocated[64];
    uint32_t nallocated;
    bool fail_sets, missing_image;
    VkDescriptorPool reset[64];
    uint32_t nreset;
} seen;

static VkResult VKAPI_PTR watch_allocate(VkDevice dev, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *sets)
{
    PFN_vkAllocateDescriptorSets real = (PFN_vkAllocateDescriptorSets)rl_vkacct_native(T.gdpa((uintptr_t)dev, "vkAllocateDescriptorSets"));
    if (seen.nallocated < 64)
        seen.allocated[seen.nallocated++] = ai->descriptorPool;
    VkResult result = real(dev, ai, sets);
    return seen.fail_sets ? VK_ERROR_OUT_OF_POOL_MEMORY : result;
}

static VkResult VKAPI_PTR watch_reset(VkDevice dev, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
    PFN_vkResetDescriptorPool real = (PFN_vkResetDescriptorPool)T.gdpa((uintptr_t)dev, "vkResetDescriptorPool");
    if (seen.nreset < 64)
        seen.reset[seen.nreset++] = pool;
    return real(dev, pool, flags);
}

static rlvk_proc RLVK_CALL watch_gdpa(rlvk_handle dev, const char *name)
{
    if (!strcmp(name, "vkAllocateDescriptorSets"))
        return (PFN_vkVoidFunction)watch_allocate;
    if (!strcmp(name, "vkResetDescriptorPool"))
        return (PFN_vkVoidFunction)watch_reset;
    return T.gdpa(dev, name);
}

static rl_post_device watched_device(void)
{
    rl_post_device d = device();
    rlvk_gipa_fn f = watch_gdpa;
    memcpy(&d.get_device_proc_addr, &f, sizeof f);
    return d;
}

static bool pool_in(const VkDescriptorPool *list, uint32_t n, VkDescriptorPool pool)
{
    for (uint32_t i = 0; i < n; i++)
        if (list[i] == pool)
            return true;
    return false;
}

/**
 * @brief Records one frame of choice (with the camera's motion made from depth when camera, which the scene stage
 * records) into batch slot, and keeps the batch's pools (the ones its records allocated from or used) in held[].
 */
static bool record_in_slot(rl_upscaler *u, uint32_t slot, bool camera, VkDescriptorPool *held, uint32_t *nheld)
{
    enum { W_ = 48, H_ = 32 };
    static uint32_t frame[W_ * H_];
    static float depth[W_ * H_];
    static uint16_t motion[W_ * H_ * 2];
    static bool made;
    static img color, dst, dep, mv;
    if (!made) {
        made = true;
        for (int i = 0; i < W_ * H_; i++) {
            frame[i] = 0xff808080u;
            depth[i] = 0.5f;
        }
        color = image(W_, H_, VK_FORMAT_R8G8B8A8_UNORM, 4);
        dst = image(2 * W_, 2 * H_, VK_FORMAT_R8G8B8A8_UNORM, 4);
        dep = image(W_, H_, VK_FORMAT_R32_SFLOAT, 4);
        mv = image(W_, H_, VK_FORMAT_R16G16_SFLOAT, 4);
        fill(&color, frame);
        fill(&dst, NULL);
        fill(&dep, depth);
        fill(&mv, motion);
    }
    rl_upscale_inputs ui = { .color = view_of(&color),
                             .depth = view_of(&dep),
                             .motion = view_of(&mv),
                             .motion_scale = { 1.0f, 1.0f },
                             .pre_exposure = 1.0f,
                             .reset = true,
                             .in = { 0, 0, W_, H_ },
                             .out = view_of(&dst),
                             .out_rect = { 0, 0, 2 * W_, 2 * H_ } };
    if (camera) {
        ui.motion = (rl_upscale_image){ 0 };
        ui.camera_motion = true;
        ui.clip_y_up = true;
        ui.depth_minus_one = true;
        float eye[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        if (!rl_upscale_reprojection(eye, eye, ui.reproject))
            return false;
    }
    if (seen.missing_image)
        ui.color.image = 0;
    uint32_t before = seen.nallocated;
    rl_upscaler_slot(u, slot);
    begin();
    barrier_all();
    bool ok = rl_upscaler_record(u, (uint64_t)(uintptr_t)T.cb, &ui);
    barrier_all();
    submit();
    for (uint32_t i = before; i < seen.nallocated && *nheld < 16; i++)
        if (!pool_in(held, *nheld, seen.allocated[i]))
            held[(*nheld)++] = seen.allocated[i];
    return ok;
}

/**
 * @brief Two batches in flight, each with a record of choice: the reap of one must reset none of the pools the other
 * still holds, and its own reap resets them (VUID-vkResetDescriptorPool-descriptorPool-00313).
 */
static void reap_leaves_the_other_batch_alone(uint32_t choice, bool camera)
{
    memset(&seen, 0, sizeof seen);
    rl_post_device d = watched_device();
    rl_upscaler *u = rl_upscaler_new(&d, choice, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    VkDescriptorPool first[16], second[16];
    uint32_t nfirst = 0, nsecond = 0;
    CHECK(record_in_slot(u, 3, camera, first, &nfirst));
    CHECK(record_in_slot(u, 7, camera, second, &nsecond));
    CHECK(nfirst > 0 && nsecond > 0);
    seen.nreset = 0;
    rl_upscaler_retire_slot(u, 7);
    for (uint32_t i = 0; i < nfirst; i++)
        CHECK(!pool_in(seen.reset, seen.nreset, first[i]));
    bool second_reset = false;
    for (uint32_t i = 0; i < nsecond; i++)
        second_reset = second_reset || pool_in(seen.reset, seen.nreset, second[i]);
    CHECK(second_reset);
    seen.nreset = 0;
    rl_upscaler_retire_slot(u, 3);
    bool first_reset = false;
    for (uint32_t i = 0; i < nfirst; i++)
        first_reset = first_reset || pool_in(seen.reset, seen.nreset, first[i]);
    CHECK(first_reset);
    rl_upscaler_free(u);
}

TEST(upscale_retries_a_failed_slot_allocation)
{
    if (!start())
        return;
    memset(&seen, 0, sizeof seen);
    rl_post_device d = watched_device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_NEAREST, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    VkDescriptorPool held[16];
    uint32_t count = 0;
    seen.fail_sets = true;
    bool recorded = record_in_slot(u, 3, false, held, &count);
    seen.fail_sets = false;
    uint32_t before = seen.nallocated;
    CHECK(!recorded);
    CHECK(record_in_slot(u, 3, false, held, &count));
    CHECK(seen.nallocated > before);
    rl_upscaler_free(u);
}

TEST(upscale_late_fallback_retires_with_the_recording_slot)
{
    if (!start())
        return;
    memset(&seen, 0, sizeof seen);
    rl_post_device d = watched_device();
    rl_vendor_status(RL_VENDOR_XESS, d.device, NULL);
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_XESS, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    VkDescriptorPool held[16];
    uint32_t count = 0;
    seen.missing_image = true;
    bool ok = record_in_slot(u, 3, false, held, &count);
    seen.missing_image = false;
    rl_vendor_status(RL_VENDOR_XESS, 0, NULL);
    CHECK(ok);
    seen.nreset = 0;
    rl_upscaler_retire_slot(u, 0);
    for (uint32_t i = 0; i < count; i++)
        CHECK(!pool_in(seen.reset, seen.nreset, held[i]));
    seen.nreset = 0;
    rl_upscaler_retire_slot(u, 3);
    CHECK(seen.nreset > 0 && pool_in(held, count, seen.reset[0]));
    rl_upscaler_free(u);
}

TEST(upscale_taa_pool_reset_waits_for_its_own_batch)
{
    if (start())
        reap_leaves_the_other_batch_alone(RL_UPSCALE_TAA, false);
}

TEST(upscale_fsr2_pool_reset_waits_for_its_own_batch)
{
    if (start())
        reap_leaves_the_other_batch_alone(RL_UPSCALE_FSR2, false);
}

TEST(upscale_fsr3_pool_reset_waits_for_its_own_batch)
{
    if (start())
        reap_leaves_the_other_batch_alone(RL_UPSCALE_FSR3, false);
}

TEST(upscale_scene_pass_pool_reset_waits_for_its_own_batch)
{
    if (start())
        reap_leaves_the_other_batch_alone(RL_UPSCALE_TAA, true);
}

TEST(upscale_retire_without_slots_still_resets_every_pool)
{
    if (!start())
        return;
    memset(&seen, 0, sizeof seen);
    rl_post_device d = watched_device();
    rl_upscaler *u = rl_upscaler_new(&d, RL_UPSCALE_TAA, RL_UPSCALE_IMAGES);
    CHECK(u != NULL);
    VkDescriptorPool first[16], second[16];
    uint32_t nfirst = 0, nsecond = 0;
    CHECK(record_in_slot(u, 0, true, first, &nfirst));
    CHECK(record_in_slot(u, 5, true, second, &nsecond));
    seen.nreset = 0;
    rl_upscaler_retire(u);
    bool first_reset = false, second_reset = false;
    for (uint32_t i = 0; i < nfirst; i++)
        first_reset = first_reset || pool_in(seen.reset, seen.nreset, first[i]);
    for (uint32_t i = 0; i < nsecond; i++)
        second_reset = second_reset || pool_in(seen.reset, seen.nreset, second[i]);
    CHECK(first_reset && second_reset);
    rl_upscaler_free(u);
}
#endif
