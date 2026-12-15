/**
 * @file test_nvn_astc_gpu.c
 * @brief The GPU ASTC decoder (nvn_astc_gpu.c, astc.comp) gives the CPU decoder's bytes (nvn_astc_block), which test_astc
 * checks against the reference encoder's 8 bit decoder: for every block footprint, UNORM and sRGB, over random 128-bit
 * blocks (legal and illegal encodings, void-extent and HDR blocks among them), and over an image whose size is not a
 * multiple of the footprint, two layers and the level below; and a guest ASTC texture made and uploaded the way a game's
 * is holds the CPU decoder's texels on a host without ASTC.
 */
#include "hos.h"
#include "relift/settings.h"
#include "bcdec.h"
#include "nvn/nvn_astc.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t footprints[14][2] = { { 4, 4 },  { 5, 4 },  { 5, 5 },   { 6, 5 },   { 6, 6 },   { 8, 5 },   { 8, 6 },
                                           { 8, 8 },  { 10, 5 }, { 10, 6 },  { 10, 8 },  { 10, 10 }, { 12, 10 }, { 12, 12 } };

static uint64_t rng = 0x9e3779b97f4a7c15ull;

static uint32_t next(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

/** @brief A random block: mostly random bits, one in eight a void-extent block, one in sixteen an HDR mode's endpoints. */
static void random_block(uint8_t b[16])
{
    for (int i = 0; i < 16; i++)
        b[i] = (uint8_t)next();
    uint32_t pick = next() & 15;
    if (pick < 2) {
        b[0] = 0xfc;
        b[1] = (uint8_t)((b[1] & ~0x03u) | 0x01 | (pick ? 0x02 : 0));
        if (next() & 1)
            memset(b + 1, 0xff, 7), b[1] = 0xfd;
    } else if (pick == 2) {
        b[1] = (uint8_t)((b[1] & 0xe1u) | 0x0e << 1);
    }
}

static bool host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf, VkDeviceMemory *mem, uint8_t **map)
{
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, *buf, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)type };
    return type >= 0 && VK(vkAllocateMemory)(g.dev, &mai, NULL, mem) == VK_SUCCESS &&
           VK(vkBindBufferMemory)(g.dev, *buf, *mem, 0) == VK_SUCCESS &&
           VK(vkMapMemory)(g.dev, *mem, 0, size, 0, (void **)map) == VK_SUCCESS;
}

/** @brief An RGBA8 image of w x h with levels and layers, in GENERAL layout (cb open), with its memory. */
static bool rgba_image(VkCommandBuffer cb, bool srgb, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers,
                       VkImage *img, VkDeviceMemory *mem)
{
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = { w, h, 1 },
                             .mipLevels = levels,
                             .arrayLayers = layers,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, img) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, *img, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, mem) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, *img, *mem, 0) != VK_SUCCESS)
        return false;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = *img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers } };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL,
                             0, NULL, 1, &ib);
    return true;
}

/** @brief One-shot command buffer of its own (not the layer's batches), recorded, submitted and waited for by run(). */
static VkCommandPool pool;
static VkCommandBuffer begin_cb(void)
{
    if (!pool) {
        VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                        .queueFamilyIndex = g.family };
        if (VK(vkCreateCommandPool)(g.dev, &pci, NULL, &pool) != VK_SUCCESS)
            return NULL;
    }
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb = NULL;
    if (VK(vkAllocateCommandBuffers)(g.dev, &ai, &cb) != VK_SUCCESS)
        return NULL;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VK(vkBeginCommandBuffer)(cb, &bi);
    return cb;
}

static bool run(VkCommandBuffer cb)
{
    VK(vkEndCommandBuffer)(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    bool ok = VK(vkQueueSubmit)(g.queue, 1, &si, 0) == VK_SUCCESS && VK(vkQueueWaitIdle)(g.queue) == VK_SUCCESS;
    VK(vkFreeCommandBuffers)(g.dev, pool, 1, &cb);
    return ok;
}

/**
 * @brief Decodes n blocks of footprint bw x bh laid out ROW blocks to a row (an image ROW*bw x n/ROW*bh, under every
 * device's largest image) on the GPU and on the CPU, and counts the texels that differ. *mism gets the first differing
 * block's index, or UINT32_MAX.
 */
enum { ROW = 64 };
static uint32_t compare(uint32_t bw, uint32_t bh, bool srgb, const uint8_t *blocks, uint32_t n, uint32_t *mism)
{
    *mism = UINT32_MAX;
    uint32_t w = ROW * bw, h = (n / ROW) * bh;
    VkBuffer src = 0, dst = 0;
    VkDeviceMemory sm = 0, dm = 0;
    uint8_t *smap = NULL, *dmap = NULL;
    VkImage img = 0;
    VkDeviceMemory im = 0;
    uint32_t bad = UINT32_MAX;
    if (!host_buffer(16ull * n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &smap) ||
        !host_buffer(4ull * w * h, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &dm, &dmap))
        goto out;
    memcpy(smap, blocks, 16ull * n);
    VkCommandBuffer cb = begin_cb();
    if (!cb || !rgba_image(cb, srgb, w, h, 1, 1, &img, &im))
        goto out;
    nvn_astc_gpu_slot(0);
    if (!nvn_astc_gpu_decode(cb, src, 0, img, 0, 1, bw, bh, srgb, w, h))
        goto out;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                             NULL, 0, NULL);
    VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, img, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &bc);
    if (!run(cb))
        goto out;
    nvn_astc_gpu_release(0);
    bad = 0;
    uint8_t texels[12 * 12 * 4];
    for (uint32_t i = 0; i < n; i++) {
        nvn_astc_block(bw, bh, srgb, blocks + 16 * i, texels);
        uint32_t bx = i % ROW, by = i / ROW;
        for (uint32_t t = 0; t < bh; t++)
            for (uint32_t s = 0; s < bw; s++)
                if (memcmp(dmap + 4 * ((by * bh + t) * w + bx * bw + s), texels + 4 * (t * bw + s), 4)) {
                    if (*mism == UINT32_MAX)
                        *mism = i;
                    bad++;
                }
    }
out:
    if (img)
        VK(vkDestroyImage)(g.dev, img, NULL);
    if (im)
        VK(vkFreeMemory)(g.dev, im, NULL);
    if (src)
        VK(vkDestroyBuffer)(g.dev, src, NULL);
    if (sm)
        VK(vkFreeMemory)(g.dev, sm, NULL);
    if (dst)
        VK(vkDestroyBuffer)(g.dev, dst, NULL);
    if (dm)
        VK(vkFreeMemory)(g.dev, dm, NULL);
    return bad;
}

TEST(nvn_astc_gpu_decodes_every_footprint_as_the_cpu_decoder_does)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_astc_gpu_on());
    if (!nvn_astc_gpu_on())
        return;
    enum { N = 36864 };
    static uint8_t blocks[16 * N];
    uint64_t total = 0;
    uint32_t failed = 0;
    for (uint32_t f = 0; f < 14; f++)
        for (uint32_t srgb = 0; srgb < 2; srgb++) {
            for (uint32_t i = 0; i < N; i++)
                random_block(blocks + 16 * i);
            uint32_t first = 0, bad = compare(footprints[f][0], footprints[f][1], srgb, blocks, N, &first);
            if (bad)
                printf("    %ux%u %s: %u texels differ, first in block %u\n", footprints[f][0], footprints[f][1],
                       srgb ? "sRGB" : "UNORM", bad, first);
            failed += bad != 0;
            total += N;
        }
    printf("    %llu random blocks over 14 footprints, UNORM and sRGB: %u of 28 footprint-encodings differ\n",
           (unsigned long long)total, failed);
    CHECK_EQ(failed, 0u);
}

TEST(nvn_astc_gpu_decodes_a_partial_image_with_layers_and_levels_as_the_cpu_decoder_does)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !nvn_astc_gpu_on())
        return;
    const uint32_t bw = 6, bh = 5, w = 37, h = 23, layers = 2;
    uint32_t lw[2] = { w, w >> 1 }, lh[2] = { h, h >> 1 };
    uint32_t nb[2], at[2], total = 0;
    for (int l = 0; l < 2; l++) {
        nb[l] = ((lw[l] + bw - 1) / bw) * ((lh[l] + bh - 1) / bh);
        at[l] = total;
        total += nb[l] * layers;
    }
    VkBuffer src = 0, dst = 0;
    VkDeviceMemory sm = 0, dm = 0;
    uint8_t *smap = NULL, *dmap = NULL;
    CHECK(host_buffer(16ull * total, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &smap));
    CHECK(host_buffer(4ull * w * h * layers * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &dm, &dmap));
    if (!smap || !dmap)
        return;
    for (uint32_t i = 0; i < total; i++)
        random_block(smap + 16 * i);
    VkImage img = 0;
    VkDeviceMemory im = 0;
    VkCommandBuffer cb = begin_cb();
    CHECK(cb && rgba_image(cb, false, w, h, 2, layers, &img, &im));
    nvn_astc_gpu_slot(0);
    for (uint32_t l = 0; l < 2; l++)
        CHECK(nvn_astc_gpu_decode(cb, src, 16ull * at[l], img, l, layers, bw, bh, false, lw[l], lh[l]));
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
                             NULL, 0, NULL);
    VkBufferImageCopy bc[2];
    uint64_t out_at[2] = { 0, 4ull * w * h * layers };
    for (uint32_t l = 0; l < 2; l++)
        bc[l] = (VkBufferImageCopy){ .bufferOffset = out_at[l],
                                     .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers },
                                     .imageExtent = { lw[l], lh[l], 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, img, VK_IMAGE_LAYOUT_GENERAL, dst, 2, bc);
    CHECK(run(cb));
    nvn_astc_gpu_release(0);
    static uint8_t want[37 * 23 * 4];
    uint32_t bad = 0;
    for (uint32_t l = 0; l < 2; l++)
        for (uint32_t k = 0; k < layers; k++) {
            nvn_astc_image(bw, bh, false, lw[l], lh[l], smap + 16ull * (at[l] + nb[l] * k), want);
            bad += memcmp(dmap + out_at[l] + 4ull * lw[l] * lh[l] * k, want, 4ull * lw[l] * lh[l]) != 0;
        }
    printf("    37x23 image of 6x5 blocks, 2 layers, 2 levels: %u of 4 level-layers differ from the CPU decoder\n", bad);
    CHECK_EQ(bad, 0u);
    VK(vkDestroyImage)(g.dev, img, NULL);
    VK(vkFreeMemory)(g.dev, im, NULL);
    VK(vkDestroyBuffer)(g.dev, src, NULL);
    VK(vkFreeMemory)(g.dev, sm, NULL);
    VK(vkDestroyBuffer)(g.dev, dst, NULL);
    VK(vkFreeMemory)(g.dev, dm, NULL);
}

static PFN_vkResetDescriptorPool reset_pool;
static unsigned resets;

static VkResult count_reset(VkDevice device, VkDescriptorPool descriptors, VkDescriptorPoolResetFlags flags)
{
    resets++;
    return reset_pool(device, descriptors, flags);
}

TEST(nvn_astc_gpu_reports_no_room_past_a_batchs_decodes_and_room_again_after_release)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !nvn_astc_gpu_on())
        return;
    nvn_astc_gpu_slot(1);
    nvn_astc_gpu_release(1);
    CHECK(nvn_astc_gpu_room(4096));
    CHECK(!nvn_astc_gpu_room(4097));
    /* fill most of the slot's room with real decodes into one image, then ask past what is left */
    VkBuffer src = 0;
    VkDeviceMemory sm = 0;
    uint8_t *smap = NULL;
    CHECK(host_buffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &smap));
    if (!smap)
        return;
    random_block(smap);
    VkImage img = 0;
    VkDeviceMemory im = 0;
    VkCommandBuffer cb = begin_cb();
    CHECK(cb && rgba_image(cb, false, 4, 4, 1, 1, &img, &im));
    nvn_astc_gpu_slot(1);
    uint32_t made = 0;
    while (made < 4090 && nvn_astc_gpu_decode(cb, src, 0, img, 0, 1, 4, 4, false, 4, 4))
        made++;
    CHECK_EQ(made, 4090u);
    CHECK(nvn_astc_gpu_room(6));
    CHECK(!nvn_astc_gpu_room(7));
    CHECK(run(cb));
    reset_pool = (PFN_vkResetDescriptorPool)g.fns.f[VKG_vkResetDescriptorPool];
    g.fns.f[VKG_vkResetDescriptorPool] = (void (*)(void))count_reset;
    resets = 0;
    nvn_astc_gpu_release(1);
    unsigned used = resets;
    nvn_astc_gpu_release(1);
    g.fns.f[VKG_vkResetDescriptorPool] = (void (*)(void))reset_pool;
    CHECK_EQ(used, 1u);
    CHECK_EQ(resets, 1u);
    CHECK(nvn_astc_gpu_room(4096));
    nvn_astc_gpu_slot(0);
    VK(vkDestroyImage)(g.dev, img, NULL);
    VK(vkFreeMemory)(g.dev, im, NULL);
    VK(vkDestroyBuffer)(g.dev, src, NULL);
    VK(vkFreeMemory)(g.dev, sm, NULL);
}

/** @brief A replay over 1 MiB of guest memory, with a pool over all of it. */
typedef struct rig {
    rl_ctx c;
    uint8_t mem[0x100000];
    nvn_gfx st;
    replay r;
} rig;

TEST(nvn_a_guest_astc_texture_uploaded_on_a_host_without_astc_holds_the_cpu_decoders_texels)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = sizeof k.mem;
    }
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    const uint64_t gpool = 0x1110, tex = 0x1210;
    CHECK(nvn_pool_make(gpool, 0, sizeof k.mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 123, .width = 200, .height = 120, .depth = 1, .levels = 4, .pool = gpool,
                       .offset = 0x10000 };
    CHECK(nvn_tex_layout(&d));
    uint32_t bpb = 0, bw = 0, bh = 0;
    CHECK(nvn_tex_format(d.format, &bpb, &bw, &bh));
    CHECK(d.offset + d.size <= sizeof k.mem);
    for (uint64_t i = 0; i < d.size; i += 16)
        random_block(k.mem + d.offset + i);
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&k.r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    if (!v->decoded) {
        printf("    the host samples ASTC itself: nothing is decoded, skipped\n");
        CHECK(nvn_vk_flush(&k.r));
        return;
    }
    CHECK(v->astc_store);
    uint64_t at[4], total = 0;
    for (uint32_t l = 0; l < 4; l++) {
        at[l] = total;
        total += 4ull * (d.width >> l) * (d.height >> l);
    }
    staging out;
    CHECK(nvn_vk_readback_new(&out, total));
    CHECK(nvn_vk_begin(&k.r));
    nvn_vk_barrier(g.cb);
    for (uint32_t l = 0; l < 4; l++) {
        VkBufferImageCopy bc = { .bufferOffset = at[l], .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 },
                                 .imageExtent = { d.width >> l, d.height >> l, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &bc);
    }
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&k.r));
    VK(vkQueueWaitIdle)(g.queue);
    static uint8_t guest_blocks[16 * 50 * 30], want[200 * 120 * 4];
    uint32_t bad = 0;
    for (uint32_t l = 0; l < 4; l++) {
        uint32_t w = d.width >> l, h = d.height >> l;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, 1 };
        CHECK(nvn_tex_read(&d, k.mem + d.offset, l, 0, &rg, guest_blocks));
        nvn_astc_image(bw, bh, false, w, h, guest_blocks, want);
        bad += memcmp(out.map + at[l], want, 4ull * w * h) != 0;
    }
    printf("    200x120 %ux%u ASTC texture, 4 levels, made and uploaded as a game's: %u of 4 levels differ from the CPU "
           "decoder\n", bw, bh, bad);
    CHECK_EQ(bad, 0u);
}

/**
 * On a host that samples ASTC itself, a guest ASTC texture is made in the host's ASTC format with nothing decoded, and
 * its image holds the guest's blocks bit for bit at every level.
 */
TEST(nvn_a_guest_astc_texture_on_a_host_with_astc_keeps_the_guests_blocks)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = sizeof k.mem;
    }
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    const uint64_t gpool = 0x1110, tex = 0x1214;
    CHECK(nvn_pool_make(gpool, 0, sizeof k.mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 123, .width = 200, .height = 120, .depth = 1, .levels = 4, .pool = gpool,
                       .offset = 0x10000 };
    CHECK(nvn_tex_layout(&d));
    uint32_t bpb = 0, bw = 0, bh = 0;
    CHECK(nvn_tex_format(d.format, &bpb, &bw, &bh));
    for (uint64_t i = 0; i < d.size; i += 16)
        random_block(k.mem + d.offset + i);
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&k.r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    if (v->decoded) {
        printf("    the host does not sample ASTC: decoded, skipped\n");
        CHECK(nvn_vk_flush(&k.r));
        return;
    }
    uint64_t at[4], total = 0, lsize[4];
    for (uint32_t l = 0; l < 4; l++) {
        uint32_t w = d.width >> l, h = d.height >> l;
        lsize[l] = 16ull * ((w + bw - 1) / bw) * ((h + bh - 1) / bh);
        at[l] = total;
        total += lsize[l];
    }
    staging out;
    CHECK(nvn_vk_readback_new(&out, total));
    CHECK(nvn_vk_begin(&k.r));
    nvn_vk_barrier(g.cb);
    for (uint32_t l = 0; l < 4; l++) {
        VkBufferImageCopy bc = { .bufferOffset = at[l], .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 },
                                 .imageExtent = { d.width >> l, d.height >> l, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &bc);
    }
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&k.r));
    VK(vkQueueWaitIdle)(g.queue);
    static uint8_t guest_blocks[16 * 50 * 30];
    uint32_t bad = 0;
    for (uint32_t l = 0; l < 4; l++) {
        nvn_region rg = { 0, 0, 0, (int32_t)(d.width >> l), (int32_t)(d.height >> l), 1 };
        CHECK(nvn_tex_read(&d, k.mem + d.offset, l, 0, &rg, guest_blocks));
        bad += memcmp(out.map + at[l], guest_blocks, lsize[l]) != 0;
    }
    printf("    200x120 %ux%u ASTC texture, 4 levels, kept as ASTC (VkFormat %d): %u of 4 levels differ from the guest's "
           "blocks\n", bw, bh, (int)v->format, bad);
    CHECK_EQ(bad, 0u);
    nvn_vk_staging_free(&out);
}

/** @brief How many of image v's levels (of texture d over k's memory) differ from the CPU decoder's texels. */
static uint32_t levels_differing(rig *k, vimg *v, const nvn_tex_desc *d)
{
    uint32_t bpb = 0, bw = 0, bh = 0;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh))
        return UINT32_MAX;
    uint64_t at[4], total = 0;
    for (uint32_t l = 0; l < 4; l++) {
        at[l] = total;
        total += 4ull * (d->width >> l) * (d->height >> l);
    }
    staging out;
    if (!nvn_vk_readback_new(&out, total) || !nvn_vk_begin(&k->r))
        return UINT32_MAX;
    nvn_vk_barrier(g.cb);
    for (uint32_t l = 0; l < 4; l++) {
        VkBufferImageCopy bc = { .bufferOffset = at[l], .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 },
                                 .imageExtent = { d->width >> l, d->height >> l, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &bc);
    }
    nvn_vk_barrier(g.cb);
    if (!nvn_vk_flush(&k->r))
        return UINT32_MAX;
    VK(vkQueueWaitIdle)(g.queue);
    static uint8_t guest_blocks[16 * 50 * 30], want[200 * 120 * 4];
    uint32_t bad = 0;
    for (uint32_t l = 0; l < 4; l++) {
        uint32_t w = d->width >> l, h = d->height >> l;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, 1 };
        if (!nvn_tex_read(d, k->mem + d->offset, l, 0, &rg, guest_blocks))
            return UINT32_MAX;
        nvn_astc_image(bw, bh, false, w, h, guest_blocks, want);
        bad += memcmp(out.map + at[l], want, 4ull * w * h) != 0;
    }
    nvn_vk_staging_free(&out);
    return bad;
}

/**
 * A decoded ASTC image lives where its use puts it, with the CPU decoder's texels in every place: the registered sync
 * makes it in system memory, a draw's lookup moves it to device memory, a demotion leaves one in use alone and moves one
 * idle long enough back to system memory, and a lookup brings it back again.
 */
TEST(nvn_decoded_astc_moves_between_memories_by_use_with_the_cpu_decoders_texels)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = sizeof k.mem;
    }
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    const uint64_t gpool = 0x1110, tex = 0x1310;
    CHECK(nvn_pool_make(gpool, 0, sizeof k.mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 123, .width = 200, .height = 120, .depth = 1, .levels = 4, .pool = gpool,
                       .offset = 0x40000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(d.offset + d.size <= sizeof k.mem);
    for (uint64_t i = 0; i < d.size; i += 16)
        random_block(k.mem + d.offset + i);
    CHECK(nvn_texture_record(tex, &d, NULL));
    k.c.x[1] = 11;
    k.c.x[2] = tex;
    k.c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&k.c, k.mem);
    CHECK_EQ(nvn_texset_sync_registered(&k.r), RL_OK);
    CHECK(nvn_vk_flush(&k.r));
    vimg *v = (vimg *)nvn_texset_slot_image(11);
    CHECK(v != NULL);
    if (!v)
        return;
    if (!v->decoded) {
        printf("    the host samples ASTC itself: nothing is decoded, skipped\n");
        return;
    }
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, v->image, &req);
    bool outside = nvn_vk_mem_type_outside(req.memoryTypeBits) >= 0;
    CHECK_EQ(v->sysmem, outside);
    CHECK_EQ(v->hot_present, 0u);
    CHECK_EQ(levels_differing(&k, v, &d), 0u);
    CHECK(nvn_vk_image(&k.r, tex) == v);
    CHECK(!v->sysmem);
    CHECK_EQ(v->hot_present, g.presents);
    CHECK_EQ(levels_differing(&k, v, &d), 0u);
    uint64_t was_images, was_bytes, images, bytes;
    nvn_vk_demoted_stats(&was_images, &was_bytes);
    CHECK_EQ(nvn_vk_demote_idle(&k.r, 300, UINT64_MAX), 0u);
    CHECK(!v->sysmem);
    CHECK(!nvn_vk_demotable(v, g.presents + 299, 300));
    CHECK(nvn_vk_demotable(v, g.presents + 300, 300));
    g.presents += 300;
    /* the registered sync's own lookups do not keep it in device memory */
    CHECK_EQ(nvn_texset_sync_registered(&k.r), RL_OK);
    VkImage old = v->image;
    CHECK_EQ(nvn_vk_demote_idle(&k.r, 300, UINT64_MAX), outside ? 1u : 0u);
    CHECK_EQ(v->sysmem, outside);
    CHECK(outside ? v->image != old : v->image == old);
    CHECK(nvn_texset_slot_image(11) == v);
    nvn_vk_demoted_stats(&images, &bytes);
    CHECK_EQ(images - was_images, outside ? 1u : 0u);
    CHECK_EQ(levels_differing(&k, v, &d), 0u);
    CHECK(nvn_vk_image(&k.r, tex) == v);
    CHECK(!v->sysmem);
    CHECK_EQ(levels_differing(&k, v, &d), 0u);
    printf("    decoded ASTC 200x120, 4 levels: system memory %s; texels equal the CPU decoder's after the sync, the move "
           "to the device, the demotion and the move back\n",
           outside ? "exists" : "absent (nothing moves)");
}

/**
 * A texture the game makes again with the same blocks (same format, size, levels and layout) as one already decoded
 * takes that image by a GPU copy instead of a decode: the texels are the CPU decoder's, and one with other blocks is
 * decoded as before.
 */
TEST(nvn_a_guest_astc_texture_made_again_with_the_same_blocks_is_copied_not_decoded)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = sizeof k.mem;
    }
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    const uint64_t gpool = 0x1110, ta = 0x1410, tb = 0x1420, tc = 0x1430;
    CHECK(nvn_pool_make(gpool, 0, sizeof k.mem, 0x2a1));
    nvn_tex_desc a = { .target = 1, .format = 123, .width = 200, .height = 120, .depth = 1, .levels = 4, .pool = gpool,
                       .offset = 0x10000 };
    CHECK(nvn_tex_layout(&a));
    nvn_tex_desc b = a, c = a;
    b.offset = 0x40000;
    c.offset = 0x70000;
    CHECK(nvn_tex_layout(&b));
    CHECK(nvn_tex_layout(&c));
    CHECK(c.offset + c.size <= sizeof k.mem);
    for (uint64_t i = 0; i < a.size; i += 16) {
        random_block(k.mem + a.offset + i);
        memcpy(k.mem + b.offset + i, k.mem + a.offset + i, 16);
        random_block(k.mem + c.offset + i);
    }
    CHECK(nvn_texture_record(ta, &a, NULL));
    CHECK(nvn_texture_record(tb, &b, NULL));
    CHECK(nvn_texture_record(tc, &c, NULL));
    uint64_t r0, rb0, r1, rb1, r2;
    nvn_vk_astc_reused(&r0, &rb0);
    vimg *va = nvn_vk_image(&k.r, ta);
    CHECK(va != NULL);
    if (!va || !va->decoded) {
        printf("    the host samples ASTC itself: nothing is decoded, skipped\n");
        return;
    }
    nvn_vk_astc_reused(&r1, &rb1);
    CHECK_EQ(r1 - r0, 0u);
    vimg *vb = nvn_vk_image(&k.r, tb);
    CHECK(vb != NULL && vb != va);
    nvn_vk_astc_reused(&r1, &rb1);
    CHECK_EQ(r1 - r0, 1u);
    CHECK_EQ(rb1 - rb0, (uint64_t)va->memory_size);
    if (vb)
        CHECK_EQ(levels_differing(&k, vb, &b), 0u);
    vimg *vc = nvn_vk_image(&k.r, tc);
    CHECK(vc != NULL);
    nvn_vk_astc_reused(&r2, &rb1);
    CHECK_EQ(r2 - r0, 1u);
    if (vc)
        CHECK_EQ(levels_differing(&k, vc, &c), 0u);
    printf("    two 200x120 ASTC textures with the same blocks: the second copied (%llu reused), a third with other "
           "blocks decoded\n", (unsigned long long)(r2 - r0));
}

/** @brief A BC3 image of w x h, one level and layer, in GENERAL layout (cb open), with its memory. */
static bool bc3_image(VkCommandBuffer cb, bool srgb, uint32_t w, uint32_t h, VkImage *img, VkDeviceMemory *mem)
{
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK,
                             .extent = { w, h, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, img) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, *img, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, mem) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, *img, *mem, 0) != VK_SUCCESS)
        return false;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = *img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    return true;
}

/**
 * ASTC kept as BC3: 4x4 blocks decoded into the scratch, encoded and copied into a BC3 image. Flat blocks (void
 * extent) come back within RGB565's rounding (4) with their alpha exact, and every texel of the other blocks lies in
 * the block's own colour box, to within the endpoints' rounding.
 */
TEST(nvn_astc_kept_as_bc3_holds_the_decoders_colours_within_the_blocks_box)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_astc_bc_on());
    if (!nvn_astc_bc_on())
        return;
    enum { NX = 64, NY = 32, N = NX * NY };
    static uint8_t blocks[16 * N];
    for (uint32_t i = 0; i < N; i++) {
        if (i < N / 2) {
            uint8_t *b = blocks + 16 * i;
            memset(b, 0xff, 8);
            b[0] = 0xfc;
            b[1] = 0xfd;
            for (int k = 8; k < 16; k++)
                b[k] = (uint8_t)next();
        } else {
            random_block(blocks + 16 * i);
        }
    }
    const uint32_t w = NX * 4, h = NY * 4;
    VkBuffer src = 0, dst = 0;
    VkDeviceMemory sm = 0, dm = 0;
    uint8_t *smap = NULL, *dmap = NULL;
    VkImage img = 0;
    VkDeviceMemory im = 0;
    CHECK(host_buffer(16ull * N, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &smap));
    CHECK(host_buffer(16ull * N, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &dm, &dmap));
    memcpy(smap, blocks, sizeof blocks);
    VkCommandBuffer cb = begin_cb();
    CHECK(cb && bc3_image(cb, false, w, h, &img, &im));
    nvn_astc_gpu_slot(0);
    CHECK(nvn_astc_bc_level(cb, src, 0, img, 0, 0, 4, 4, false, w, h));
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL,
                             0, NULL);
    VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    VK(vkCmdCopyImageToBuffer)(cb, img, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &bc);
    CHECK(run(cb));
    nvn_astc_gpu_release(0);
    uint32_t flat_bad = 0, box_bad = 0;
    for (uint32_t i = 0; i < N; i++) {
        uint8_t want[64], got[64];
        nvn_astc_block(4, 4, false, blocks + 16 * i, want);
        bcdec_bc3(dmap + 16 * i, got, 16);
        int lo[4] = { 255, 255, 255, 255 }, hi[4] = { 0, 0, 0, 0 };
        for (int t = 0; t < 16; t++)
            for (int c = 0; c < 4; c++) {
                lo[c] = want[4 * t + c] < lo[c] ? want[4 * t + c] : lo[c];
                hi[c] = want[4 * t + c] > hi[c] ? want[4 * t + c] : hi[c];
            }
        for (int t = 0; t < 16; t++)
            for (int c = 0; c < 4; c++) {
                int v = got[4 * t + c];
                if (i < N / 2)
                    flat_bad += abs(v - want[4 * t + c]) > (c == 3 ? 0 : 4);
                else
                    box_bad += v < lo[c] - (c == 3 ? 0 : 8) || v > hi[c] + (c == 3 ? 0 : 8);
            }
    }
    printf("    %u flat and %u random 4x4 ASTC blocks as BC3: %u flat texel channels off, %u outside the box\n", N / 2,
           N / 2, flat_bad, box_bad);
    CHECK_EQ(flat_bad, 0u);
    CHECK_EQ(box_bad, 0u);
    VK(vkDestroyImage)(g.dev, img, NULL);
    VK(vkFreeMemory)(g.dev, im, NULL);
    VK(vkDestroyBuffer)(g.dev, src, NULL);
    VK(vkFreeMemory)(g.dev, sm, NULL);
    VK(vkDestroyBuffer)(g.dev, dst, NULL);
    VK(vkFreeMemory)(g.dev, dm, NULL);
}

/**
 * With gpu.compress_textures on, a large guest ASTC texture is held as BC3 at a quarter of the RGBA8 memory, filled by
 * the encoder, and a small one stays RGBA8; with it off the large one is RGBA8 as before.
 */
TEST(nvn_gpu_compress_textures_keeps_a_large_astc_texture_as_bc3_and_leaves_a_small_one)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = sizeof k.mem;
    }
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    const uint64_t gpool = 0x1110, big = 0x1510, small = 0x1520, off = 0x1530;
    CHECK(nvn_pool_make(gpool, 0, sizeof k.mem, 0x2a1));
    nvn_tex_desc b = { .target = 1, .format = 125, .width = 512, .height = 512, .depth = 1, .levels = 2, .pool = gpool,
                       .offset = 0x10000 };
    CHECK(nvn_tex_layout(&b));
    nvn_tex_desc s = b, o = b;
    s.width = s.height = 64;
    s.offset = 0x70000;
    o.offset = 0x80000;
    CHECK(nvn_tex_layout(&s));
    CHECK(nvn_tex_layout(&o));
    CHECK(o.offset + o.size <= sizeof k.mem);
    for (uint64_t i = 0; i < b.size; i += 16)
        random_block(k.mem + b.offset + i);
    for (uint64_t i = 0; i < s.size; i += 16)
        random_block(k.mem + s.offset + i);
    for (uint64_t i = 0; i < o.size; i += 16)
        random_block(k.mem + o.offset + i);
    CHECK(nvn_texture_record(big, &b, NULL));
    CHECK(nvn_texture_record(small, &s, NULL));
    CHECK(nvn_texture_record(off, &o, NULL));
    CHECK(rl_settings_set("gpu.compress_textures", "true") == RL_SETTING_OK);
    vimg *vb = nvn_vk_image(&k.r, big);
    vimg *vs = nvn_vk_image(&k.r, small);
    CHECK(rl_settings_set("gpu.compress_textures", "false") == RL_SETTING_OK);
    vimg *vo = nvn_vk_image(&k.r, off);
    CHECK(vb && vs && vo);
    if (!vb || !vs || !vo)
        return;
    if (!vb->decoded) {
        printf("    the host samples ASTC itself: nothing is decoded, skipped\n");
        return;
    }
    if (!nvn_astc_bc_on()) {
        printf("    the host samples no BC3: skipped\n");
        return;
    }
    printf("    512x512 6x6 ASTC: %llu bytes as BC3 against %llu as RGBA8 (setting off), 64x64 stays %llu\n",
           (unsigned long long)vb->memory_size, (unsigned long long)vo->memory_size,
           (unsigned long long)vs->memory_size);
    CHECK(vb->format == VK_FORMAT_BC3_UNORM_BLOCK);
    CHECK(vs->format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(vo->format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(vb->memory_size * 3 < vo->memory_size);
    CHECK(nvn_vk_flush(&k.r));
}

/**
 * A decode binds its own compute pipeline and set: the layer's bound-state cache must not still name what was bound
 * before, or the game's next dispatch with that pipeline skips its bind and runs with the decoder's.
 */
TEST(nvn_astc_gpu_decode_leaves_the_bound_state_cache_clear)
{
    static rig k;
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !nvn_astc_gpu_on())
        return;
    memset(&k, 0, sizeof k);
    k.r.c = &k.c;
    k.r.mem = k.mem;
    k.r.st = &k.st;
    VkBuffer src = 0;
    VkDeviceMemory sm = 0;
    uint8_t *smap = NULL;
    CHECK(host_buffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &smap));
    if (!smap)
        return;
    random_block(smap);
    CHECK(nvn_vk_begin(&k.r));
    VkImage img = 0;
    VkDeviceMemory im = 0;
    CHECK(rgba_image(g.cb, false, 4, 4, 1, 1, &img, &im));
    VkPipeline p = nvn_astc_gpu_pipeline();
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, p);
    CHECK(nvn_cmd_held_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE) == p);
    CHECK(nvn_astc_gpu_decode(g.cb, src, 0, img, 0, 1, 4, 4, false, 4, 4));
    CHECK(nvn_cmd_held_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE) == NULL);
    CHECK(nvn_vk_flush(&k.r));
    VK(vkQueueWaitIdle)(g.queue);
    VK(vkDestroyImage)(g.dev, img, NULL);
    VK(vkFreeMemory)(g.dev, im, NULL);
    VK(vkDestroyBuffer)(g.dev, src, NULL);
    VK(vkFreeMemory)(g.dev, sm, NULL);
}
