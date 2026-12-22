#include "nvn_memory.h"
/**
 * @file nvn_astc_bc.c
 * @brief ASTC kept as BC3 on a host without ASTC (the gpu.compress_textures setting): a level of blocks is decoded by
 * the GPU decoder (astc.comp) into one shared RGBA8 scratch image, encoded to BC3 by bc3.comp into a shared buffer and
 * copied into the BC3 image, so a texture takes 8 bits a texel instead of the decoded 32. The encoding is lossy; the
 * scratch (2048 x 2048, 16 MiB) and the buffer (4 MiB) are made at first use and kept. The commands of one level run
 * one after another with full barriers between them, so one scratch serves every level of every texture in a batch.
 */
#include "nvn_bc3_spv.h"
#include "nvn_vk.h"

#define BC_DIM 2048u

typedef struct bc_params {
    uint32_t nbx, nby, w, h;
} bc_params;

static struct {
    bool tried, failed, fresh;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkImage scratch;
    VkDeviceMemory scratch_mem;
    VkImageView scratch_view;
    VkBuffer out;
    VkDeviceMemory out_mem;
} B;

static bool format_ok(VkFormat f)
{
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, f, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (fp.optimalTilingFeatures & need) == need;
}

bool nvn_astc_bc_supported(void)
{
    return format_ok(VK_FORMAT_BC3_UNORM_BLOCK) && format_ok(VK_FORMAT_BC3_SRGB_BLOCK);
}

static bool make_scratch(void)
{
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = { BC_DIM, BC_DIM, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_STORAGE_BIT };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &B.scratch) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, B.scratch, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &B.scratch_mem) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, B.scratch, B.scratch_mem, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = B.scratch,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                 .format = VK_FORMAT_R32_UINT,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &vi, NULL, &B.scratch_view) != VK_SUCCESS)
        return false;
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = (uint64_t)(BC_DIM / 4) * (BC_DIM / 4) * 16,
                              .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bi, NULL, &B.out) != VK_SUCCESS)
        return false;
    VK(vkGetBufferMemoryRequirements)(g.dev, B.out, &req);
    t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)t;
    return t >= 0 && VK(vkAllocateMemory)(g.dev, &mai, NULL, &B.out_mem) == VK_SUCCESS &&
           VK(vkBindBufferMemory)(g.dev, B.out, B.out_mem, 0) == VK_SUCCESS;
}

static bool ready(void)
{
    if (B.tried)
        return !B.failed;
    B.tried = true;
    B.failed = true;
    if (!nvn_astc_gpu_on() || !nvn_astc_bc_supported() || !make_scratch())
        return false;
    VkDescriptorSetLayoutBinding b[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 2,
                                            .pBindings = b };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(bc_params) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &dli, NULL, &B.dsl) != VK_SUCCESS)
        return false;
    pli.pSetLayouts = &B.dsl;
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &B.pl) != VK_SUCCESS)
        return false;
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 1,
                                       .poolSizeCount = 2,
                                       .pPoolSizes = ps };
    if (VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &B.pool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = B.pool,
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &B.dsl };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &B.set) != VK_SUCCESS)
        return false;
    VkDescriptorImageInfo ii = { .imageView = B.scratch_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo bu = { .buffer = B.out, .offset = 0, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet wr[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = B.set, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = B.set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bu },
    };
    VK(vkUpdateDescriptorSets)(g.dev, 2, wr, 0, NULL);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof nvn_bc3_spv,
                                     .pCode = nvn_bc3_spv };
    VkShaderModule sm = 0;
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = B.pl };
    VkResult vr = VK(vkCreateComputePipelines)(g.dev, 0, 1, &cpi, NULL, &B.pipe);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    B.failed = vr != VK_SUCCESS;
    B.fresh = !B.failed;
    return !B.failed;
}

bool nvn_astc_bc_on(void) { return ready(); }

bool nvn_astc_bc_level(VkCommandBuffer cb, VkBuffer blocks, uint64_t offset, VkImage image, uint32_t level,
                       uint32_t layer, uint32_t bw, uint32_t bh, bool srgb, uint32_t w, uint32_t h)
{
    if (!ready() || !w || !h || w > BC_DIM || h > BC_DIM || !nvn_astc_gpu_room(1))
        return false;
    if (B.fresh) {
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = B.scratch,
                                    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        B.fresh = false;
    }
    nvn_vk_barrier(cb);
    if (!nvn_astc_gpu_decode(cb, blocks, offset, B.scratch, 0, 1, bw, bh, srgb, w, h))
        return false;
    nvn_vk_barrier(cb);
    uint32_t nbx = (w + 3) / 4, nby = (h + 3) / 4;
    bc_params p = { nbx, nby, w, h };
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, B.pipe);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, B.pl, 0, 1, &B.set, 0, NULL);
    VK(vkCmdPushConstants)(cb, B.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(cb, (nbx + 7) / 8, (nby + 7) / 8, 1);
    nvn_dyn_reset();
    nvn_vk_barrier(cb);
    VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1 },
                             .imageExtent = { w, h, 1 } };
    VK(vkCmdCopyBufferToImage)(cb, B.out, image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    nvn_vk_barrier(cb);
    return true;
}
