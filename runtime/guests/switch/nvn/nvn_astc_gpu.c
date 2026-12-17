#include "nvn_memory.h"
/**
 * @file nvn_astc_gpu.c
 * @brief ASTC LDR decoding on the GPU (astc.comp), the same decoder as nvn_astc.c, bit for bit: a texture upload on a
 * host without ASTC copies the blocks (deswizzled, as nvn_tex_read lays them out) into a staging buffer and decodes
 * them into the level of the RGBA8 image with one dispatch, instead of decoding on the replay thread. The image is
 * written through a 32-bit unsigned view, so the bytes are the CPU decoder's. Each batch slot keeps the views and
 * descriptor sets its dispatches use until the batch has finished (nvn_astc_gpu_release).
 */
#include "nvn_astc_spv.h"
#include "nvn_vk.h"

#include <string.h>

#define SETS_PER_SLOT 4096u

typedef struct params {
    uint32_t base, bw, bh, srgb, w, h, nbx, nby;
} params;

static struct {
    bool tried, failed;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkDescriptorPool pool[NVN_SLOTS];
    VkImageView views[NVN_SLOTS][SETS_PER_SLOT];
    uint32_t nviews[NVN_SLOTS];
    uint32_t cur;
    uint64_t dispatches, blocks;
} A;

static bool ready(void)
{
    if (A.tried)
        return !A.failed;
    A.tried = true;
    A.failed = true;
    VkDescriptorSetLayoutBinding b[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 2,
                                            .pBindings = b };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(params) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &dli, NULL, &A.dsl) != VK_SUCCESS)
        return false;
    pli.pSetLayouts = &A.dsl;
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &A.pl) != VK_SUCCESS)
        return false;
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS_PER_SLOT },
                                   { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SETS_PER_SLOT } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = SETS_PER_SLOT,
                                       .poolSizeCount = 2,
                                       .pPoolSizes = ps };
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        if (VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &A.pool[i]) != VK_SUCCESS)
            return false;
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof nvn_astc_spv,
                                     .pCode = nvn_astc_spv };
    VkShaderModule sm = 0;
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = A.pl };
    VkResult vr = VK(vkCreateComputePipelines)(g.dev, 0, 1, &cpi, NULL, &A.pipe);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    A.failed = vr != VK_SUCCESS;
    return !A.failed;
}

bool nvn_astc_gpu_on(void) { return ready(); }

VkPipeline nvn_astc_gpu_pipeline(void) { return ready() ? A.pipe : NULL; }

bool nvn_astc_gpu_room(uint32_t dispatches) { return ready() && A.nviews[A.cur] + dispatches <= SETS_PER_SLOT; }

void nvn_astc_gpu_slot(uint32_t slot) { A.cur = slot % NVN_SLOTS; }

void nvn_astc_gpu_release(uint32_t slot)
{
    slot %= NVN_SLOTS;
    /* Each allocated set owns one view. Resetting an unused pool would drain the recorder for nothing. */
    if (!A.nviews[slot])
        return;
    for (uint32_t i = 0; i < A.nviews[slot]; i++)
        VK(vkDestroyImageView)(g.dev, A.views[slot][i], NULL);
    A.nviews[slot] = 0;
    VK(vkResetDescriptorPool)(g.dev, A.pool[slot], 0);
}

bool nvn_astc_gpu_decode(VkCommandBuffer cb, VkBuffer blocks, uint64_t offset, VkImage image, uint32_t level,
                         uint32_t layers, uint32_t bw, uint32_t bh, bool srgb, uint32_t w, uint32_t h)
{
    if (!ready() || offset % 16 || A.nviews[A.cur] == SETS_PER_SLOT)
        return false;
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                 .format = VK_FORMAT_R32_UINT,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, layers } };
    VkImageView view = 0;
    if (VK(vkCreateImageView)(g.dev, &vi, NULL, &view) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = A.pool[A.cur],
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &A.dsl };
    VkDescriptorSet set = 0;
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &set) != VK_SUCCESS) {
        VK(vkDestroyImageView)(g.dev, view, NULL);
        return false;
    }
    A.views[A.cur][A.nviews[A.cur]++] = view;
    uint32_t nbx = (w + bw - 1) / bw, nby = (h + bh - 1) / bh;
    VkDescriptorBufferInfo bi = { .buffer = blocks, .offset = 0, .range = VK_WHOLE_SIZE };
    VkDescriptorImageInfo ii = { .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet wr[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii },
    };
    VK(vkUpdateDescriptorSets)(g.dev, 2, wr, 0, NULL);
    params p = { (uint32_t)(offset / 4), bw, bh, srgb, w, h, nbx, nby };
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, A.pipe);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, A.pl, 0, 1, &set, 0, NULL);
    VK(vkCmdPushConstants)(cb, A.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(cb, (nbx + 7) / 8, (nby + 7) / 8, layers);
    /* the layer's bound-state cache does not know of this pipeline and set: the next draw or dispatch binds its own */
    nvn_dyn_reset();
    A.dispatches++;
    A.blocks += (uint64_t)nbx * nby * layers;
    return true;
}

void nvn_astc_gpu_counts(uint64_t *dispatches, uint64_t *blocks)
{
    *dispatches = A.dispatches;
    *blocks = A.blocks;
}
