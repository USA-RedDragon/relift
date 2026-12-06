/**
 * @file test_nvn_astc_gpu.c
 * @brief The GPU ASTC decoder (nvn_astc_gpu.c, astc.comp) gives the CPU decoder's bytes (nvn_astc_block), which test_astc
 * checks against the reference encoder's 8 bit decoder: for every block footprint, UNORM and sRGB, over random 128-bit
 * blocks (legal and illegal encodings, void-extent and HDR blocks among them), and over an image whose size is not a
 * multiple of the footprint, two layers and the level below.
 */
#include "nvn/nvn_astc.h"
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
