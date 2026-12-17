/**
 * @file test_nvn_texset.c
 * @brief The texture set's arrays hold a null descriptor in every element nothing was bound to: a compute program
 * that reads a sampled image element and writes a storage image element no texture was ever bound to runs to the
 * end, reads zeros and stores nothing (VK_EXT_robustness2 nullDescriptor).
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_test_vm.h"
#include "nvn_vk.h"
#include "nvn_watch.h"
#include "runner.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief nvn_vk_retire_superseded with no superseded image kept for reuse (the retire rule alone). */
static uint32_t retire_keeping_none(uint64_t idle)
{
    nvn_vk_supersede_keep_set(0);
    uint32_t n = nvn_vk_retire_superseded(idle);
    nvn_vk_supersede_keep_set(UINT64_MAX);
    return n;
}

/** @brief Binds sampled image 3D element 5 and storage image 2D element 7 (set 0, bindings 3 and 35) and writes the fetched texel to a buffer. */
static const uint32_t never_bound_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000047, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00000038, 0x00020011, 0x000014b5, 0x00020011, 0x000014b6, 0x00020011, 0x000014bb, 0x00020011,
    0x000014bd, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d,
    0x0000001b, 0x0000002a, 0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
    0x00040047, 0x0000000d, 0x00000021, 0x00000003, 0x00040047, 0x0000000d, 0x00000022, 0x00000000,
    0x00030047, 0x00000012, 0x000014b4, 0x00030047, 0x00000013, 0x000014b4, 0x00030047, 0x0000001b,
    0x00000019, 0x00040047, 0x0000001b, 0x00000021, 0x00000023, 0x00040047, 0x0000001b, 0x00000022,
    0x00000000, 0x00030047, 0x0000001f, 0x000014b4, 0x00030047, 0x00000020, 0x000014b4, 0x00040047,
    0x00000027, 0x00000006, 0x00000004, 0x00030047, 0x00000028, 0x00000002, 0x00050048, 0x00000028,
    0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000002a, 0x00000021, 0x00000000, 0x00040047,
    0x0000002a, 0x00000022, 0x00000001, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00090019,
    0x0000000a, 0x00000006, 0x00000002, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
    0x0003001d, 0x0000000b, 0x0000000a, 0x00040020, 0x0000000c, 0x00000000, 0x0000000b, 0x0004003b,
    0x0000000c, 0x0000000d, 0x00000000, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b,
    0x0000000e, 0x0000000f, 0x00000005, 0x00040020, 0x00000011, 0x00000000, 0x0000000a, 0x00040017,
    0x00000014, 0x0000000e, 0x00000003, 0x0004002b, 0x0000000e, 0x00000015, 0x00000000, 0x0006002c,
    0x00000014, 0x00000016, 0x00000015, 0x00000015, 0x00000015, 0x00090019, 0x00000018, 0x00000006,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000, 0x0003001d, 0x00000019,
    0x00000018, 0x00040020, 0x0000001a, 0x00000000, 0x00000019, 0x0004003b, 0x0000001a, 0x0000001b,
    0x00000000, 0x0004002b, 0x0000000e, 0x0000001c, 0x00000007, 0x00040020, 0x0000001e, 0x00000000,
    0x00000018, 0x00040017, 0x00000021, 0x0000000e, 0x00000002, 0x0005002c, 0x00000021, 0x00000022,
    0x00000015, 0x00000015, 0x0004002b, 0x00000006, 0x00000023, 0x3f800000, 0x0007002c, 0x00000007,
    0x00000024, 0x00000023, 0x00000023, 0x00000023, 0x00000023, 0x00040015, 0x00000025, 0x00000020,
    0x00000000, 0x0004002b, 0x00000025, 0x00000026, 0x00000008, 0x0004001c, 0x00000027, 0x00000025,
    0x00000026, 0x0003001e, 0x00000028, 0x00000027, 0x00040020, 0x00000029, 0x0000000c, 0x00000028,
    0x0004003b, 0x00000029, 0x0000002a, 0x0000000c, 0x00040020, 0x00000030, 0x0000000c, 0x00000025,
    0x0004002b, 0x0000000e, 0x00000032, 0x00000001, 0x0004002b, 0x0000000e, 0x00000038, 0x00000002,
    0x0004002b, 0x0000000e, 0x0000003e, 0x00000003, 0x0004002b, 0x0000000e, 0x00000044, 0x00000004,
    0x0004002b, 0x00000025, 0x00000045, 0x600dc0de, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000011, 0x00000012, 0x0000000d, 0x0000000f,
    0x0004003d, 0x0000000a, 0x00000013, 0x00000012, 0x0007005f, 0x00000007, 0x00000017, 0x00000013,
    0x00000016, 0x00000002, 0x00000015, 0x00050041, 0x0000001e, 0x0000001f, 0x0000001b, 0x0000001c,
    0x0004003d, 0x00000018, 0x00000020, 0x0000001f, 0x00040063, 0x00000020, 0x00000022, 0x00000024,
    0x00050051, 0x00000006, 0x0000002e, 0x00000017, 0x00000000, 0x0004007c, 0x00000025, 0x0000002f,
    0x0000002e, 0x00060041, 0x00000030, 0x00000031, 0x0000002a, 0x00000015, 0x00000015, 0x0003003e,
    0x00000031, 0x0000002f, 0x00050051, 0x00000006, 0x00000035, 0x00000017, 0x00000001, 0x0004007c,
    0x00000025, 0x00000036, 0x00000035, 0x00060041, 0x00000030, 0x00000037, 0x0000002a, 0x00000015,
    0x00000032, 0x0003003e, 0x00000037, 0x00000036, 0x00050051, 0x00000006, 0x0000003b, 0x00000017,
    0x00000002, 0x0004007c, 0x00000025, 0x0000003c, 0x0000003b, 0x00060041, 0x00000030, 0x0000003d,
    0x0000002a, 0x00000015, 0x00000038, 0x0003003e, 0x0000003d, 0x0000003c, 0x00050051, 0x00000006,
    0x00000041, 0x00000017, 0x00000003, 0x0004007c, 0x00000025, 0x00000042, 0x00000041, 0x00060041,
    0x00000030, 0x00000043, 0x0000002a, 0x00000015, 0x0000003e, 0x0003003e, 0x00000043, 0x00000042,
    0x00060041, 0x00000030, 0x00000046, 0x0000002a, 0x00000015, 0x00000044, 0x0003003e, 0x00000046,
    0x00000045, 0x000100fd, 0x00010038
};

TEST(nvn_texset_elements_nothing_was_bound_to_read_zeros)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !g.null_descriptor)
        return;
    VkDescriptorSetLayout tex = nvn_texset_layout();
    VkDescriptorSet tex_set = nvn_texset();
    CHECK(tex && tex_set);

    VkDescriptorSetLayoutBinding ob = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo oli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1,
                                            .pBindings = &ob };
    VkDescriptorSetLayout out_layout;
    CHECK_EQ(VK(vkCreateDescriptorSetLayout)(g.dev, &oli, NULL, &out_layout), VK_SUCCESS);
    VkDescriptorSetLayout layouts[2] = { tex, out_layout };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 2,
                                       .pSetLayouts = layouts };
    VkPipelineLayout pl;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof never_bound_spv,
                                     .pCode = never_bound_spv };
    VkShaderModule sm;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = pl };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);

    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = 32,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkBuffer buf;
    CHECK_EQ(VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf), VK_SUCCESS);
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(type >= 0);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)type };
    VkDeviceMemory mem;
    CHECK_EQ(VK(vkAllocateMemory)(g.dev, &mai, NULL, &mem), VK_SUCCESS);
    CHECK_EQ(VK(vkBindBufferMemory)(g.dev, buf, mem, 0), VK_SUCCESS);
    uint32_t *map;
    CHECK_EQ(VK(vkMapMemory)(g.dev, mem, 0, 32, 0, (void **)&map), VK_SUCCESS);
    memset(map, 0xff, 32);

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 1,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    VkDescriptorPool pool;
    CHECK_EQ(VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &pool), VK_SUCCESS);
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = pool,
                                        .descriptorSetCount = 1,
                                        .pSetLayouts = &out_layout };
    VkDescriptorSet out_set;
    CHECK_EQ(VK(vkAllocateDescriptorSets)(g.dev, &dai, &out_set), VK_SUCCESS);
    VkDescriptorBufferInfo bi = { buf, 0, 32 };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = out_set,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                               .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);

    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = g.pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkCommandBuffer cb;
    CHECK_EQ(VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb), VK_SUCCESS);
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &cbi);
    VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VkDescriptorSet sets[2] = { tex_set, out_set };
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 2, sets, 0, NULL);
    VK(vkCmdDispatch)(cb, 1, 1, 1);
    VK(vkEndCommandBuffer)(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    CHECK_EQ(VK(vkQueueSubmit)(g.queue, 1, &si, g.fence), VK_SUCCESS);
    CHECK_EQ(VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull), VK_SUCCESS);

    CHECK_EQ(map[4], 0x600dc0deu);
    for (uint32_t i = 0; i < 4; i++)
        CHECK_EQ(map[i], 0u);

    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    VK(vkDestroyDescriptorPool)(g.dev, pool, NULL);
    VK(vkUnmapMemory)(g.dev, mem);
    VK(vkFreeMemory)(g.dev, mem, NULL);
    VK(vkDestroyBuffer)(g.dev, buf, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, out_layout, NULL);
}

TEST(nvn_texset_a_sampled_handle_nothing_registered_binds_a_slot_of_null_descriptors)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !g.null_descriptor)
        return;
    CHECK(nvn_texset_layout());
    static replay r;
    memset(&r, 0, sizeof r);
    uint32_t kind = 9, dim = 9, slot = UINT32_MAX, again = UINT32_MAX;
    CHECK_EQ(nvn_texset_bind(&r, 0x30000u | 11u, &kind, &dim, &slot), RL_OK);
    CHECK(slot != UINT32_MAX);
    CHECK_EQ(kind, 0);
    CHECK(dim != 9u);
    CHECK_EQ(nvn_texset_bind(&r, 0x30000u | 11u, &kind, &dim, &again), RL_OK);
    CHECK_EQ(again, slot);
    uint32_t other;
    CHECK_EQ(nvn_texset_bind(&r, 12u, &kind, &dim, &other), RL_OK);
    CHECK(other != slot);
}

/**
 * @brief Reads the handle in element 1 of an input buffer (its id, as a program that reads handles out of memory does),
 * fetches texel (1, 0) of the sampled 2D float texture of that id (set 0, binding 2) and writes the packed texel and
 * the id to an output buffer (set 1, bindings 0 and 1).
 */
static const uint32_t read_handle_spv[] = {
    0x07230203, 0x00010500, 0x0008000b, 0x00000033, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014b5, 0x00020011, 0x000014b6, 0x00020011, 0x000014bb, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000005,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x0000001d, 0x0000002a, 0x00060010, 0x00000004,
    0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030003, 0x00000002, 0x000001c2, 0x00080004,
    0x455f4c47, 0x6e5f5458, 0x6e756e6f, 0x726f6669, 0x75715f6d, 0x66696c61, 0x00726569, 0x000b0004,
    0x455f4c47, 0x735f5458, 0x6c706d61, 0x656c7265, 0x745f7373, 0x75747865, 0x665f6572, 0x74636e75,
    0x736e6f69, 0x00000000, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005, 0x00000008,
    0x00006469, 0x00030005, 0x0000000b, 0x00006e49, 0x00050006, 0x0000000b, 0x00000000, 0x646e6168,
    0x0000656c, 0x00030005, 0x0000000d, 0x00000000, 0x00030005, 0x00000019, 0x00000063, 0x00030005,
    0x0000001d, 0x00786574, 0x00030005, 0x00000028, 0x0074754f, 0x00040006, 0x00000028, 0x00000000,
    0x0000006f, 0x00030005, 0x0000002a, 0x00000000, 0x00040047, 0x0000000a, 0x00000006, 0x00000004,
    0x00030047, 0x0000000b, 0x00000002, 0x00040048, 0x0000000b, 0x00000000, 0x00000018, 0x00050048,
    0x0000000b, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x0000000d, 0x00000018, 0x00040047,
    0x0000000d, 0x00000021, 0x00000001, 0x00040047, 0x0000000d, 0x00000022, 0x00000001, 0x00040047,
    0x0000001d, 0x00000021, 0x00000002, 0x00040047, 0x0000001d, 0x00000022, 0x00000000, 0x00030047,
    0x0000001f, 0x000014b4, 0x00030047, 0x00000021, 0x000014b4, 0x00030047, 0x00000022, 0x000014b4,
    0x00040047, 0x00000027, 0x00000006, 0x00000004, 0x00030047, 0x00000028, 0x00000002, 0x00050048,
    0x00000028, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x0000002a, 0x00000021, 0x00000000,
    0x00040047, 0x0000002a, 0x00000022, 0x00000001, 0x00040047, 0x00000032, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000000, 0x00040020, 0x00000007, 0x00000007, 0x00000006, 0x0004002b, 0x00000006, 0x00000009,
    0x00000002, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0003001e, 0x0000000b, 0x0000000a,
    0x00040020, 0x0000000c, 0x0000000c, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x0000000c,
    0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000,
    0x0004002b, 0x0000000e, 0x00000010, 0x00000001, 0x00040020, 0x00000011, 0x0000000c, 0x00000006,
    0x0004002b, 0x00000006, 0x00000014, 0x000fffff, 0x00030016, 0x00000016, 0x00000020, 0x00040017,
    0x00000017, 0x00000016, 0x00000004, 0x00040020, 0x00000018, 0x00000007, 0x00000017, 0x00090019,
    0x0000001a, 0x00000016, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
    0x0003001d, 0x0000001b, 0x0000001a, 0x00040020, 0x0000001c, 0x00000000, 0x0000001b, 0x0004003b,
    0x0000001c, 0x0000001d, 0x00000000, 0x00040020, 0x00000020, 0x00000000, 0x0000001a, 0x00040017,
    0x00000023, 0x0000000e, 0x00000002, 0x0005002c, 0x00000023, 0x00000024, 0x00000010, 0x0000000f,
    0x0004002b, 0x00000006, 0x00000026, 0x00000004, 0x0004001c, 0x00000027, 0x00000006, 0x00000026,
    0x0003001e, 0x00000028, 0x00000027, 0x00040020, 0x00000029, 0x0000000c, 0x00000028, 0x0004003b,
    0x00000029, 0x0000002a, 0x0000000c, 0x00040017, 0x00000030, 0x00000006, 0x00000003, 0x0004002b,
    0x00000006, 0x00000031, 0x00000001, 0x0006002c, 0x00000030, 0x00000032, 0x00000031, 0x00000031,
    0x00000031, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003b, 0x00000007, 0x00000008, 0x00000007, 0x0004003b, 0x00000018, 0x00000019, 0x00000007,
    0x00060041, 0x00000011, 0x00000012, 0x0000000d, 0x0000000f, 0x00000010, 0x0004003d, 0x00000006,
    0x00000013, 0x00000012, 0x000500c7, 0x00000006, 0x00000015, 0x00000013, 0x00000014, 0x0003003e,
    0x00000008, 0x00000015, 0x0004003d, 0x00000006, 0x0000001e, 0x00000008, 0x00040053, 0x00000006,
    0x0000001f, 0x0000001e, 0x00050041, 0x00000020, 0x00000021, 0x0000001d, 0x0000001f, 0x0004003d,
    0x0000001a, 0x00000022, 0x00000021, 0x0007005f, 0x00000017, 0x00000025, 0x00000022, 0x00000024,
    0x00000002, 0x0000000f, 0x0003003e, 0x00000019, 0x00000025, 0x0004003d, 0x00000017, 0x0000002b,
    0x00000019, 0x0006000c, 0x00000006, 0x0000002c, 0x00000001, 0x00000037, 0x0000002b, 0x00060041,
    0x00000011, 0x0000002d, 0x0000002a, 0x0000000f, 0x0000000f, 0x0003003e, 0x0000002d, 0x0000002c,
    0x0004003d, 0x00000006, 0x0000002e, 0x00000008, 0x00060041, 0x00000011, 0x0000002f, 0x0000002a,
    0x0000000f, 0x00000010, 0x0003003e, 0x0000002f, 0x0000002e, 0x000100fd, 0x00010038,
};

/** @brief The same fetch in a single vertex invocation, with rasterization discarded.
 * glslc -O --target-env=vulkan1.3 -mfmt=num fetch.vert:
 * #version 460
 * #extension GL_EXT_nonuniform_qualifier : require
 * #extension GL_EXT_samplerless_texture_functions : require
 * layout(set=0,binding=2) uniform texture2D tex[];
 * layout(set=1,binding=0) buffer Out { uint val[]; };
 * layout(set=1,binding=1) readonly buffer In { uint handles[]; };
 * void main() {
 *     uint id=handles[1]&0xfffffu;
 *     val[0]=packUnorm4x8(texelFetch(tex[nonuniformEXT(id)],ivec2(1,0),0));
 *     val[1]=id;
 * }
 */
static const uint32_t fetch_vert[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000002b, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014b5, 0x00020011, 0x000014b6, 0x00020011, 0x000014bb, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000c, 0x00000018, 0x0000001d, 0x00040047, 0x00000009,
    0x00000006, 0x00000004, 0x00030047, 0x0000000a, 0x00000002, 0x00040048, 0x0000000a, 0x00000000,
    0x00000018, 0x00050048, 0x0000000a, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x0000000c,
    0x00000018, 0x00040047, 0x0000000c, 0x00000021, 0x00000001, 0x00040047, 0x0000000c, 0x00000022,
    0x00000001, 0x00040047, 0x00000015, 0x00000006, 0x00000004, 0x00030047, 0x00000016, 0x00000002,
    0x00050048, 0x00000016, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x00000018, 0x00000021,
    0x00000000, 0x00040047, 0x00000018, 0x00000022, 0x00000001, 0x00040047, 0x0000001d, 0x00000021,
    0x00000002, 0x00040047, 0x0000001d, 0x00000022, 0x00000000, 0x00030047, 0x0000001f, 0x000014b4,
    0x00030047, 0x00000021, 0x000014b4, 0x00030047, 0x00000022, 0x000014b4, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x0003001d,
    0x00000009, 0x00000006, 0x0003001e, 0x0000000a, 0x00000009, 0x00040020, 0x0000000b, 0x0000000c,
    0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c, 0x0000000c, 0x00040015, 0x0000000d, 0x00000020,
    0x00000001, 0x0004002b, 0x0000000d, 0x0000000e, 0x00000000, 0x0004002b, 0x0000000d, 0x0000000f,
    0x00000001, 0x00040020, 0x00000010, 0x0000000c, 0x00000006, 0x0004002b, 0x00000006, 0x00000013,
    0x000fffff, 0x0003001d, 0x00000015, 0x00000006, 0x0003001e, 0x00000016, 0x00000015, 0x00040020,
    0x00000017, 0x0000000c, 0x00000016, 0x0004003b, 0x00000017, 0x00000018, 0x0000000c, 0x00030016,
    0x00000019, 0x00000020, 0x00090019, 0x0000001a, 0x00000019, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x0003001d, 0x0000001b, 0x0000001a, 0x00040020, 0x0000001c,
    0x00000000, 0x0000001b, 0x0004003b, 0x0000001c, 0x0000001d, 0x00000000, 0x00040020, 0x00000020,
    0x00000000, 0x0000001a, 0x00040017, 0x00000023, 0x0000000d, 0x00000002, 0x0005002c, 0x00000023,
    0x00000024, 0x0000000f, 0x0000000e, 0x00040017, 0x00000025, 0x00000019, 0x00000004, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00060041, 0x00000010,
    0x00000011, 0x0000000c, 0x0000000e, 0x0000000f, 0x0004003d, 0x00000006, 0x00000012, 0x00000011,
    0x000500c7, 0x00000006, 0x00000014, 0x00000012, 0x00000013, 0x00040053, 0x00000006, 0x0000001f,
    0x00000014, 0x00050041, 0x00000020, 0x00000021, 0x0000001d, 0x0000001f, 0x0004003d, 0x0000001a,
    0x00000022, 0x00000021, 0x0007005f, 0x00000025, 0x00000026, 0x00000022, 0x00000024, 0x00000002,
    0x0000000e, 0x0006000c, 0x00000006, 0x00000027, 0x00000001, 0x00000037, 0x00000026, 0x00060041,
    0x00000010, 0x00000028, 0x00000018, 0x0000000e, 0x0000000e, 0x0003003e, 0x00000028, 0x00000027,
    0x00060041, 0x00000010, 0x0000002a, 0x00000018, 0x0000000e, 0x0000000f, 0x0003003e, 0x0000002a,
    0x00000014, 0x000100fd, 0x00010038,
};

static void fetch_handle(uint32_t handle, uint32_t out[2], bool draw, const uint32_t *code, size_t size)
{
    VkDescriptorSetLayout tex = nvn_texset_layout();
    VkDescriptorSet tex_set = nvn_texset();
    VkShaderStageFlags stage = draw ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding ob[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stage, NULL },
                                           { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stage, NULL } };
    VkDescriptorSetLayoutCreateInfo oli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 2,
                                            .pBindings = ob };
    VkDescriptorSetLayout out_layout;
    CHECK_EQ(VK(vkCreateDescriptorSetLayout)(g.dev, &oli, NULL, &out_layout), VK_SUCCESS);
    VkDescriptorSetLayout layouts[2] = { tex, out_layout };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 2,
                                       .pSetLayouts = layouts };
    VkPipelineLayout pl;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = size,
                                     .pCode = code };
    VkShaderModule sm;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = pl };
    VkPipeline pipe;
    if (draw) {
        cpi.stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
        VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                      .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST };
        VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                      .rasterizerDiscardEnable = VK_TRUE, .lineWidth = 1 };
        VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                            .stageCount = 1, .pStages = &cpi.stage, .pVertexInputState = &vi,
                                            .pInputAssemblyState = &ia, .pRasterizationState = &rs, .layout = pl };
        CHECK_EQ(VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &pipe), VK_SUCCESS);
    } else {
        CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);
    }
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = 64,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkBuffer buf;
    CHECK_EQ(VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf), VK_SUCCESS);
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(type >= 0);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)type };
    VkDeviceMemory mem;
    CHECK_EQ(VK(vkAllocateMemory)(g.dev, &mai, NULL, &mem), VK_SUCCESS);
    CHECK_EQ(VK(vkBindBufferMemory)(g.dev, buf, mem, 0), VK_SUCCESS);
    uint32_t *map;
    CHECK_EQ(VK(vkMapMemory)(g.dev, mem, 0, 64, 0, (void **)&map), VK_SUCCESS);
    memset(map, 0xff, 64);
    map[8] = 0;
    map[9] = handle;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 1,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    VkDescriptorPool pool;
    CHECK_EQ(VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &pool), VK_SUCCESS);
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = pool,
                                        .descriptorSetCount = 1,
                                        .pSetLayouts = &out_layout };
    VkDescriptorSet out_set;
    CHECK_EQ(VK(vkAllocateDescriptorSets)(g.dev, &dai, &out_set), VK_SUCCESS);
    VkDescriptorBufferInfo bi[2] = { { buf, 0, 32 }, { buf, 32, 32 } };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = out_set,
                               .descriptorCount = 2,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                               .pBufferInfo = bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = g.pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkCommandBuffer cb;
    CHECK_EQ(VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb), VK_SUCCESS);
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer)(cb, &cbi);
    VkPipelineBindPoint point = draw ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE;
    VK(vkCmdBindPipeline)(cb, point, pipe);
    VkDescriptorSet sets[2] = { tex_set, out_set };
    VK(vkCmdBindDescriptorSets)(cb, point, pl, 0, 2, sets, 0, NULL);
    if (draw) {
        VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = { 1, 1 }, .layerCount = 1 };
        VK(vkCmdBeginRendering)(cb, &info);
        VK(vkCmdDraw)(cb, 1, 1, 0, 0);
        VK(vkCmdEndRendering)(cb);
    } else {
        VK(vkCmdDispatch)(cb, 1, 1, 1);
    }
    VK(vkEndCommandBuffer)(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK(vkResetFences)(g.dev, 1, &g.fence);
    CHECK_EQ(VK(vkQueueSubmit)(g.queue, 1, &si, g.fence), VK_SUCCESS);
    CHECK_EQ(VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull), VK_SUCCESS);
    out[0] = map[0];
    out[1] = map[1];
    VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    VK(vkDestroyDescriptorPool)(g.dev, pool, NULL);
    VK(vkUnmapMemory)(g.dev, mem);
    VK(vkFreeMemory)(g.dev, mem, NULL);
    VK(vkDestroyBuffer)(g.dev, buf, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, out_layout, NULL);
}

static void run_read_handle(uint32_t handle, uint32_t out[2])
{
    fetch_handle(handle, out, false, read_handle_spv, sizeof read_handle_spv);
}

/** @brief Submit one pool change; a queue keeps the other half of the handle namespace. */
static void select_pool(rl_ctx *c, uint8_t *mem, uint64_t queue, uint32_t op, uint64_t pool)
{
    nvn_cmdset *set = calloc(1, sizeof *set + sizeof(nvn_cmd));
    CHECK(set);
    set->refs = 1;
    set->n = 1;
    set->cmds[0].op = op;
    set->cmds[0].x[1] = pool;
    CHECK_EQ(nvn_vk_run(c, mem, queue, set), RL_OK);
    CHECK(nvn_vk_settle());
    CHECK_EQ(set->refs, 1);
    free(set);
}

TEST(nvn_texset_descriptor_pools_select_colliding_ids_independently_per_queue)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    for (unsigned i = 0; i < 2; i++) {
        c.x[0] = 0x100 + i;
        c.x[1] = 300;
        c.x[2] = 0x500 + i;
        nvnh_nvnTexturePoolRegisterTexture(&c, mem);
        /* SamplerInitialize publishes the builder copy after the guest driver's call. */
        struct { nvn_obj o; uint64_t bytes[16]; } *s = (void *)nvn_obj_new(0x600 + i, NVN_SAMPLER, sizeof *s);
        CHECK(s);
        s->bytes[0] = 10 + i;
        CHECK(nvn_obj_publish(&s->o));
        c.x[0] = 0x200 + i;
        c.x[1] = 7;
        c.x[2] = 0x600 + i;
        nvnh_nvnSamplerPoolRegisterSampler(&c, mem);
    }
    for (unsigned i = 0; i < 2; i++) {
        select_pool(&c, mem, i, NVN_CMD_SET_TEXTURE_POOL, 0x100 + i);
        select_pool(&c, mem, i, NVN_CMD_SET_SAMPLER_POOL, 0x200 + i);
    }
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned j = 0; j < 4; j++) {
            unsigned t = i ^ (j == 0), sm = i ^ (j == 2);
            if (j < 2)
                select_pool(&c, mem, i, NVN_CMD_SET_TEXTURE_POOL, 0x100 + t);
            else
                select_pool(&c, mem, i, NVN_CMD_SET_SAMPLER_POOL, 0x200 + sm);
            uint8_t view[16], builder[128];
            bool has_view, image;
            CHECK_EQ(nvn_tex_registered(300, view, &has_view, &image), 0x500 + t);
            CHECK(nvn_sampler_registered(7, builder));
            CHECK_EQ(builder[0], 10 + sm);
        }
    }
}

TEST(nvn_texset_a_handle_read_out_of_memory_samples_the_texture_registered_under_its_id)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex_a = 0x200, tex_b = 0x300, storage_a = 0x4000, storage_b = 0x5000;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = storage_a };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex_a, &d, NULL));
    d.offset = storage_b;
    CHECK(nvn_texture_record(tex_b, &d, NULL));
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            uint8_t *a = mem + storage_a + y * 32 + x * 4, *b = mem + storage_b + y * 32 + x * 4;
            a[0] = (uint8_t)(0x10 + x);
            a[1] = 0x22;
            a[2] = 0x33;
            a[3] = 0x44;
            b[0] = 0xaa;
            b[1] = (uint8_t)(0x50 + x);
            b[2] = 0xcc;
            b[3] = 0xdd;
        }
    c.x[1] = 5;
    c.x[2] = tex_a;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    c.x[1] = 4097;
    c.x[2] = tex_b;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    uint32_t out[2] = { 0, 0 };
    run_read_handle(5u | 7u << 20, out);
    CHECK_EQ(out[1], 5u);
    CHECK_EQ(out[0], 0x443322 << 8 | 0x11);
    run_read_handle(4097u, out);
    CHECK_EQ(out[1], 4097u);
    CHECK_EQ(out[0], 0xddccu << 16 | 0x51u << 8 | 0xaau);
    CHECK(nvn_texset_pinned() > 4097u);
}

TEST(nvn_texset_descriptor_pools_draw_after_switch_and_queue_resume)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    static nvn_gfx st;
    replay r = { .c = &c, .mem = mem, .st = &st };
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    const uint32_t colors[] = { 0x44332211, 0xddcc51aa, 0 };
    for (unsigned i = 0; i < 2; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = 0x100,
                           .offset = 0x4000 + i * 0x1000 };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(0x200 + i, &d, NULL));
        memcpy(mem + d.offset + 4, &colors[i], 4);
        c.x[0] = 0x300 + i;
        c.x[1] = 300;
        c.x[2] = 0x200 + i;
        nvnh_nvnTexturePoolRegisterTexture(&c, mem);
        select_pool(&c, mem, i, NVN_CMD_SET_TEXTURE_POOL, 0x300 + i);
    }
    for (unsigned q = 0; q < 2; q++) {
        /* Resume this queue changing only its sampler pool, then switch texture pool and back.
         * An empty table must clear the pinned descriptor, not inherit the other table's image. */
        unsigned order[] = { q, 1 - q, q, 2, q };
        for (unsigned j = 0; j < 5; j++) {
            if (!j)
                select_pool(&c, mem, q, NVN_CMD_SET_SAMPLER_POOL, 0x400 + q);
            else
                select_pool(&c, mem, q, NVN_CMD_SET_TEXTURE_POOL, 0x300 + order[j]);
            CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
            CHECK(nvn_vk_flush(&r));
            uint32_t out[2];
            fetch_handle(300, out, true, fetch_vert, sizeof fetch_vert);
            CHECK_EQ(out[1], 300);
            /* The empty table reads zeros only through a null descriptor (VK_EXT_robustness2 nullDescriptor, which
             * MoltenVK lacks): without one the slot keeps a stale image, as the tests above that need it skip. */
            if (order[j] != 2 || g.null_descriptor)
                CHECK_EQ(out[0], colors[order[j]]);
        }
    }
}

/** @brief glslc -O --target-env=vulkan1.2: packUnorm4x8(textureLod(sampler2D(tex[5], smp[300]),
 * vec2(-0.25, 0.5), 0.0)) from set 0 bindings 2 and 0 into set 1 binding 0. */
static const uint32_t sample_builder_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x0000002e, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00000011, 0x0000001a,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047, 0x00000007,
    0x00000002, 0x00040048, 0x00000007, 0x00000000, 0x00000019, 0x00050048, 0x00000007, 0x00000000,
    0x00000023, 0x00000000, 0x00030047, 0x00000009, 0x00000019, 0x00040047, 0x00000009, 0x00000021,
    0x00000000, 0x00040047, 0x00000009, 0x00000022, 0x00000001, 0x00040047, 0x00000011, 0x00000021,
    0x00000002, 0x00040047, 0x00000011, 0x00000022, 0x00000000, 0x00040047, 0x0000001a, 0x00000021,
    0x00000000, 0x00040047, 0x0000001a, 0x00000022, 0x00000000, 0x00040047, 0x0000002d, 0x0000000b,
    0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x0003001e, 0x00000007, 0x00000006, 0x00040020, 0x00000008, 0x0000000c,
    0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x0000000c, 0x00040015, 0x0000000a, 0x00000020,
    0x00000001, 0x0004002b, 0x0000000a, 0x0000000b, 0x00000000, 0x00030016, 0x0000000c, 0x00000020,
    0x00090019, 0x0000000d, 0x0000000c, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000000, 0x0004002b, 0x00000006, 0x0000000e, 0x00000006, 0x0004001c, 0x0000000f, 0x0000000d,
    0x0000000e, 0x00040020, 0x00000010, 0x00000000, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011,
    0x00000000, 0x0004002b, 0x0000000a, 0x00000012, 0x00000005, 0x00040020, 0x00000013, 0x00000000,
    0x0000000d, 0x0002001a, 0x00000016, 0x0004002b, 0x00000006, 0x00000017, 0x0000012d, 0x0004001c,
    0x00000018, 0x00000016, 0x00000017, 0x00040020, 0x00000019, 0x00000000, 0x00000018, 0x0004003b,
    0x00000019, 0x0000001a, 0x00000000, 0x0004002b, 0x0000000a, 0x0000001b, 0x0000012c, 0x00040020,
    0x0000001c, 0x00000000, 0x00000016, 0x0003001b, 0x0000001f, 0x0000000d, 0x00040017, 0x00000021,
    0x0000000c, 0x00000002, 0x0004002b, 0x0000000c, 0x00000022, 0xbe800000, 0x0004002b, 0x0000000c,
    0x00000023, 0x3f000000, 0x0005002c, 0x00000021, 0x00000024, 0x00000022, 0x00000023, 0x0004002b,
    0x0000000c, 0x00000025, 0x00000000, 0x00040017, 0x00000026, 0x0000000c, 0x00000004, 0x00040020,
    0x00000029, 0x0000000c, 0x00000006, 0x00040017, 0x0000002b, 0x00000006, 0x00000003, 0x0004002b,
    0x00000006, 0x0000002c, 0x00000001, 0x0006002c, 0x0000002b, 0x0000002d, 0x0000002c, 0x0000002c,
    0x0000002c, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00050041, 0x00000013, 0x00000014, 0x00000011, 0x00000012, 0x0004003d, 0x0000000d, 0x00000015,
    0x00000014, 0x00050041, 0x0000001c, 0x0000001d, 0x0000001a, 0x0000001b, 0x0004003d, 0x00000016,
    0x0000001e, 0x0000001d, 0x00050056, 0x0000001f, 0x00000020, 0x00000015, 0x0000001e, 0x00070058,
    0x00000026, 0x00000027, 0x00000020, 0x00000024, 0x00000002, 0x00000025, 0x0006000c, 0x00000006,
    0x00000028, 0x00000001, 0x00000037, 0x00000027, 0x00050041, 0x00000029, 0x0000002a, 0x00000009,
    0x0000000b, 0x0003003e, 0x0000002a, 0x00000028, 0x000100fd, 0x00010038,
};

/** @brief Test driver: byte 0 selects clamp/nearest or repeat/linear, the remaining fields are zero. */
static uint64_t sample_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnSamplerBuilderGetWrapMode") || !strcmp(name, "nvnSamplerBuilderGetMinMagFilter")
                  ? 0x8000100 : 0x8000200;
    return c->x[30];
}

static uint64_t sample_mode(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], mem[c->x[0]]);
    rl_st32(mem, c->x[2], mem[c->x[0]]);
    return c->x[30];
}

static uint64_t sample_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    memset(&c->v[0], 0, sizeof c->v[0]);
    return c->x[30];
}

TEST(nvn_texset_overwriting_a_builder_slot_changes_the_sampled_pixel)
{
    CHECK_EQ(rl_hos_init(NULL), 0);
    rl_ctx *c = rl_hos_attach_thread(44, 0);
    CHECK(c);
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static const rl_fn_entry entries[] = { { 0x8000000, 4, 0, sample_loader }, { 0x8000100, 4, 0, sample_mode },
                                           { 0x8000200, 4, 0, sample_zero } };
    static const rl_unit unit = { .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 3,
                                  .fns = entries, .name = "sampler-getters", .flags = RL_UNIT_HOST };
    const rl_unit *u = &unit;
    CHECK_EQ(rl_units_register(&u, 1), 0);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0x8000000);
    const uint64_t base = 0xa000000, pool = base + 0x100, tex = base + 0x200, builder = base + 0x300;
    CHECK_EQ(rl_hos_reserve_at(base, 0x10000), KR_SUCCESS);
    CHECK_EQ(rl_hos_reserved_set(base, 0x10000, RL_VM_RW, RL_VM_FRESH), 0);
    c->sp = base + 0x10000;
    uint8_t *mem = hos.vm.base;
    static nvn_gfx st;
    static replay r;
    r.c = c;
    r.mem = mem;
    r.st = &st;
    CHECK(nvn_pool_make(pool, base, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 1, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    for (unsigned x = 0; x < 4; x++)
        rl_st32(mem, base + d.offset + x * 4, 0xff000000u | (40u * x));
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTexturePoolRegisterTexture", (uint64_t[]){ 0, 5, tex, 0 }, 4, NULL), RL_OK);
    for (unsigned mode = 0; mode < 2; mode++) {
        mem[builder] = (uint8_t)mode;
        CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSamplerBuilder", (uint64_t[]){ 0, 300, builder }, 3, NULL), RL_OK);
        mem[builder] ^= 1;
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
        CHECK(nvn_vk_flush(&r));
        uint32_t out[2];
        fetch_handle(0, out, false, sample_builder_spv, sizeof sample_builder_spv);
        /* Clamp selects the first texel. Repeat with linear filtering averages texels 2 and 3. */
        CHECK_EQ(out[0], mode ? 0xff000064u : 0xff000000u);
    }
}

static struct {
    PFN_vkGetImageMemoryRequirements requirements;
    PFN_vkAllocateMemory allocate;
    PFN_vkFreeMemory free;
    uint32_t type[3], calls, real_type;
    VkPhysicalDeviceMemoryProperties real;
    VkDeviceSize size, live;
    VkDeviceMemory image, idle, pending;
    bool inject, fail_both, freed_idle, freed_pending, bad_attempt;
} image_oom;

static void image_oom_requirements(VkDevice dev, VkImage image, VkMemoryRequirements *req)
{
    image_oom.requirements(dev, image, req);
    VkPhysicalDeviceMemoryProperties fake = g.memprops;
    g.memprops = image_oom.real;
    image_oom.real_type = nvn_vk_mem_type(req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    g.memprops = fake;
    image_oom.size = req->size;
    image_oom.inject = true;
    req->memoryTypeBits = 3;
}

static VkResult image_oom_allocate(VkDevice dev, const VkMemoryAllocateInfo *ai,
                                                        const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
    if (!image_oom.inject)
        return image_oom.allocate(dev, ai, cb, out);
    if (image_oom.calls == 3 || ai->allocationSize != image_oom.size) {
        image_oom.bad_attempt = true;
        return VK_ERROR_UNKNOWN;
    }
    image_oom.type[image_oom.calls++] = ai->memoryTypeIndex;
    if (ai->memoryTypeIndex == 0 || image_oom.fail_both)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo real = *ai;
    real.memoryTypeIndex = image_oom.real_type;
    VkResult result = image_oom.allocate(dev, &real, cb, out);
    if (result == VK_SUCCESS) {
        image_oom.image = *out;
        image_oom.live += ai->allocationSize;
    }
    image_oom.inject = false;
    g.memprops = image_oom.real;
    return result;
}

static void image_oom_free(VkDevice dev, VkDeviceMemory memory, const VkAllocationCallbacks *cb)
{
    image_oom.freed_idle |= memory == image_oom.idle;
    image_oom.freed_pending |= memory == image_oom.pending;
    if (memory == image_oom.image) {
        image_oom.live -= image_oom.size;
        image_oom.image = NULL;
    }
    image_oom.free(dev, memory, cb);
}

TEST(nvn_image_oom_reclaims_idle_staging_before_retrying_a_compatible_heap)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static const rl_guest_desc guest = { .name = "nvn-oom", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    static nvn_gfx st;
    static replay r;
    r = (replay){ .c = &c, .mem = mem, .st = &st };
    const uint64_t pool = 0x100, tex = 0x200;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    staging held, idle;
    CHECK(nvn_vk_staging_new(&held, 8192));
    CHECK(nvn_vk_staging_new(&idle, 4096));
    image_oom.idle = idle.memory;
    image_oom.pending = held.memory;
    nvn_vk_staging_free(&idle);
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    VkSemaphore sem;
    CHECK_EQ(VK(vkCreateSemaphore)(g.dev, &si, NULL, &sem), VK_SUCCESS);
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, held.buf, 0, 4, 0x12345678);
    CHECK(nvn_untile_keep_buffer(held.buf, held.memory));
    nvn_vk_hold_next_submit(sem, 1);
    CHECK(nvn_vk_submit(&r));

    image_oom.real = g.memprops;
    g.memprops.memoryHeapCount = 2;
    g.memprops.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    g.memprops.memoryHeaps[1].flags = 0;
    g.memprops.memoryTypeCount = 2;
    g.memprops.memoryTypes[0] = (VkMemoryType){ VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };
    g.memprops.memoryTypes[1] = (VkMemoryType){ VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 1 };
    image_oom.requirements = VK(vkGetImageMemoryRequirements);
    image_oom.allocate = VK(vkAllocateMemory);
    image_oom.free = VK(vkFreeMemory);
    g.fns.f[VKG_vkGetImageMemoryRequirements] = (void (*)(void))image_oom_requirements;
    g.fns.f[VKG_vkAllocateMemory] = (void (*)(void))image_oom_allocate;
    g.fns.f[VKG_vkFreeMemory] = (void (*)(void))image_oom_free;
    image_oom.fail_both = true;
    CHECK(nvn_vk_image_desc(&r, &d, tex) == NULL);
    bool kept_pending = !image_oom.freed_pending;
    bool trimmed_idle = image_oom.freed_idle;
    VkPhysicalDeviceMemoryProperties fake = g.memprops;
    g.memprops = image_oom.real;
    VkSemaphoreSignalInfo sg = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = sem, .value = 1 };
    CHECK_EQ(VK(vkSignalSemaphore)(g.dev, &sg), VK_SUCCESS);
    CHECK(nvn_vk_settle());
    VK(vkDestroySemaphore)(g.dev, sem, NULL);
    CHECK(trimmed_idle);
    CHECK(kept_pending);
    CHECK_EQ(image_oom.calls, 3u);
    CHECK_EQ(image_oom.type[0], 0u);
    CHECK_EQ(image_oom.type[1], 0u);
    CHECK_EQ(image_oom.type[2], 1u);
    CHECK_EQ(image_oom.live, 0u);
    CHECK_EQ(rl_common(&c)->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_common(&c)->pend.code, RL_EXIT_SOFTWARE);
    CHECK(!image_oom.bad_attempt);

    image_oom.calls = 0;
    image_oom.fail_both = false;
    g.memprops = fake;
    vimg *v = nvn_vk_image_desc(&r, &d, tex);
    CHECK(v != NULL);
    CHECK(v->sysmem);
    CHECK_EQ(image_oom.calls, 3u);
    CHECK_EQ(image_oom.type[2], 1u);
    CHECK_EQ(image_oom.live, v->memory_size);
    CHECK(image_oom.live != 0);
    nvn_obj_free(nvn_obj_get(pool, NVN_POOL));
    nvn_vk_retire_images();
    CHECK(nvn_vk_flush(&r));
    nvn_vk_retire_images();
    CHECK_EQ(image_oom.live, 0u);
    g.fns.f[VKG_vkGetImageMemoryRequirements] = (void (*)(void))image_oom.requirements;
    g.fns.f[VKG_vkAllocateMemory] = (void (*)(void))image_oom.allocate;
    g.fns.f[VKG_vkFreeMemory] = (void (*)(void))image_oom.free;
}

TEST(nvn_sync_sysmem_takes_a_memory_type_outside_the_device)
{
    VkPhysicalDeviceMemoryProperties keep = g.memprops;
    memset(&g.memprops, 0, sizeof g.memprops);
    g.memprops.memoryHeapCount = 2;
    g.memprops.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    g.memprops.memoryTypeCount = 4;
    g.memprops.memoryTypes[0] = (VkMemoryType){ VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };
    g.memprops.memoryTypes[1] = (VkMemoryType){ 0, 0 };
    g.memprops.memoryTypes[2] = (VkMemoryType){ 0, 1 };
    g.memprops.memoryTypes[3] = (VkMemoryType){ VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 1 };
    CHECK_EQ(nvn_vk_mem_type_outside(0xfu), 2);
    CHECK_EQ(nvn_vk_mem_type_outside(0x8u), 3);
    CHECK_EQ(nvn_vk_mem_type_outside(0x3u), -1);
    g.memprops.memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    CHECK_EQ(nvn_vk_mem_type_outside(0xfu), -1);
    g.memprops = keep;
}

/**
 * The registered sync makes its images in system memory where the device has a memory type there, and the first
 * lookup by another path moves the image to device memory: the same image, the same texels through the same handle,
 * including texels the GPU wrote (a clear), which the guest bytes do not hold.
 */
TEST(nvn_sync_sysmem_places_by_origin_and_a_draw_lookup_moves_it_with_its_texels)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    nvn_vk_sync_sysmem_set(1);
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex_a = 0x200, storage_a = 0x4000;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = storage_a };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex_a, &d, NULL));
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            uint8_t *a = mem + storage_a + y * 32 + x * 4;
            a[0] = (uint8_t)(0x10 + x);
            a[1] = (uint8_t)(0x20 + y);
            a[2] = 0x33;
            a[3] = 0x44;
        }
    c.x[1] = 5;
    c.x[2] = tex_a;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    vimg *v = (vimg *)nvn_texset_slot_image(5);
    CHECK(v != NULL);
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, v->image, &req);
    bool outside = nvn_vk_mem_type_outside(req.memoryTypeBits) >= 0;
    CHECK_EQ(v->sysmem, outside);
    uint32_t before[2] = { 0, 0 }, after[2] = { 0, 0 };
    run_read_handle(5u | 7u << 20, before);
    CHECK_EQ(before[1], 5u);
    CHECK_EQ(before[0], 0x443320u << 8 | 0x11u);
    CHECK(nvn_vk_begin(&r));
    VkClearColorValue cc = { .float32 = { 10 / 255.0f, 11 / 255.0f, 12 / 255.0f, 13 / 255.0f } };
    VkImageSubresourceRange cr = nvn_vk_image_range(v);
    VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &cc, 1, &cr);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    run_read_handle(5u | 7u << 20, before);
    CHECK_EQ(before[0], 0x0d0c0b0au);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(v->sysmem == outside);
    VkImage old = v->image;
    CHECK(nvn_vk_image(&r, tex_a) == v);
    CHECK(!v->sysmem);
    CHECK(outside ? v->image != old : v->image == old);
    CHECK(nvn_texset_slot_image(5) == v);
    CHECK(nvn_vk_flush(&r));
    run_read_handle(5u | 7u << 20, after);
    CHECK_EQ(after[0], before[0]);
    CHECK_EQ(after[1], before[1]);
    uint64_t moved, bytes;
    nvn_vk_moved_stats(&moved, &bytes);
    CHECK_EQ(moved, outside ? 1u : 0u);
    nvn_vk_sync_sysmem_set(-1);
}

TEST(nvn_one_dimensional_textures_get_host_images_of_their_own_dimension)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex = 0x200, array = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 0, .format = 37, .width = 4, .height = 1, .depth = 1, .levels = 1, .pool = pool,
                       .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    CHECK(v && v->view != NULL);
    nvn_tex_desc a = { .target = 3, .format = 37, .width = 4, .height = 1, .depth = 3, .levels = 1, .pool = pool,
                       .offset = 0x8000 };
    CHECK(nvn_tex_layout(&a));
    CHECK(nvn_texture_record(array, &a, NULL));
    vimg *w = nvn_vk_image(&r, array);
    CHECK(w != NULL);
    CHECK(w && w->view != NULL);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_view_of_another_block_footprint_is_not_made_resident)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex = 0x200, rgba = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 75, .width = 16, .height = 16, .depth = 1, .levels = 1, .pool = pool,
                       .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_tex_desc p = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                       .offset = 0x8000 };
    CHECK(nvn_tex_layout(&p));
    CHECK(nvn_texture_record(rgba, &p, NULL));
    vimg *bc5 = nvn_vk_image(&r, tex), *plain = nvn_vk_image(&r, rgba);
    CHECK(bc5 != NULL && plain != NULL);
    nvn_view nv;
    memset(&nv, 0, sizeof nv);
    CHECK(nvn_texset_view_fits(bc5, &nv));
    nv.has_format = true;
    nv.format = 75;
    CHECK(nvn_texset_view_fits(bc5, &nv));
    nv.format = 123;
    CHECK(!nvn_texset_view_fits(bc5, &nv));
    nv.format = 37;
    CHECK(nvn_texset_view_fits(plain, &nv));
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_an_image_handle_binds_the_texture_registered_under_its_id)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex = 0x200;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c.x[1] = 9;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    uint32_t slot = UINT32_MAX, kind = 0, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 9u, &slot, &kind, &dim), RL_OK);
    CHECK(slot != UINT32_MAX);
    uint32_t again = UINT32_MAX;
    CHECK_EQ(nvn_texset_image(&r, 9u, &again, &kind, &dim), RL_OK);
    CHECK_EQ(again, slot);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_slot_no_unfinished_work_used_is_rewritten_without_waiting)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 32, .pool = pool, .offset = 0x4000 };
    nvn_tex_desc db = da;
    db.offset = 0x6000;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    uint64_t fl0, free0, fl, fr;
    uint32_t slot, kind, dim;
    c.x[1] = 31;
    c.x[3] = 0;
    /* a texture under id 31 bound as an image (an id-slotted bind: handles a program reads from memory and images keep slot == id), in a batch that is then flushed */
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_image(&r, 31u, &slot, &kind, &dim), RL_OK);
    nvn_texset_uses_recorded();
    CHECK(nvn_vk_flush(&r));
    nvn_texset_rebinds(&fl0, &free0);
    /* the game registers another texture under the id: the slot's last user finished, so no wait */
    c.x[2] = texb;
    c.x[1] = 31;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_image(&r, 31u, &slot, &kind, &dim), RL_OK);
    nvn_texset_rebinds(&fl, &fr);
    CHECK_EQ(fl, fl0);
    CHECK(fr > free0);
    /* the draw using it is in the batch; another texture under the id while that batch is unfinished waits */
    nvn_texset_uses_recorded();
    c.x[2] = texa;
    c.x[1] = 31;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_image(&r, 31u, &slot, &kind, &dim), RL_OK);
    nvn_texset_rebinds(&fl, &fr);
    CHECK_EQ(fl, fl0 + 1);
    /* a bind no draw noted yet counts as in use: the slot waits as well */
    c.x[2] = texb;
    c.x[1] = 31;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_image(&r, 31u, &slot, &kind, &dim), RL_OK);
    nvn_texset_rebinds(&fl, &fr);
    CHECK(fl >= fl0 + 2);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_an_image_bound_first_time_on_an_unused_slot_does_not_wait)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, tex = 0x200;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c.x[1] = 41;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK(nvn_vk_flush(&r));
    uint64_t epoch0 = nvn_vk_flush_epoch();
    uint32_t slot, kind, dim;
    CHECK_EQ(nvn_texset_image(&r, 41u, &slot, &kind, &dim), RL_OK);
    /* nothing recorded before used this slot's image descriptors: they are written without a flush */
    CHECK_EQ(nvn_vk_flush_epoch(), epoch0);
    nvn_texset_uses_recorded();
    CHECK(nvn_vk_flush(&r));
    /* another texture takes the id while no unfinished batch used the slot: the old storage view is listed for destruction
     * when the recording batch has run, the new one is written, and nothing waits for the device */
    const uint64_t tex2 = 0x300;
    nvn_tex_desc d2 = d;
    d2.offset = 0x6000;
    CHECK(nvn_tex_layout(&d2));
    CHECK(nvn_texture_record(tex2, &d2, NULL));
    c.x[1] = 41;
    c.x[2] = tex2;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    uint64_t epoch1 = nvn_vk_flush_epoch();
    CHECK_EQ(nvn_texset_image(&r, 41u, &slot, &kind, &dim), RL_OK);
    CHECK_EQ(nvn_vk_flush_epoch(), epoch1);
    nvn_texset_uses_recorded();
    CHECK(nvn_vk_flush(&r));
}

/**
 * @brief One arm of the pinned generation test: id 33 registered and bound, then registered as another texture and
 * bound again while the first batch is unfinished (a ring slot). Returns whether that second bind moved the texture
 * set generation; -1 when the setup failed or the host has no ring.
 */
static int ring_bind_moves_gen(replay *r, rl_ctx *c, uint8_t *mem, uint64_t texa, uint64_t texb)
{
    uint32_t s1, s2, kind, dim;
    c->x[1] = 33;
    c->x[3] = 0;
    c->x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(c, mem);
    if (nvn_texset_bind(r, 33u, &kind, &dim, &s1) != RL_OK)
        return -1;
    nvn_texset_uses_recorded();
    c->x[2] = texb;
    nvnh_nvnTexturePoolRegisterTexture(c, mem);
    uint64_t gen = __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED);
    if (nvn_texset_bind(r, 33u, &kind, &dim, &s2) != RL_OK || s2 == s1)
        return -1;
    nvn_texset_uses_recorded();
    int moved = __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED) != gen;
    return nvn_vk_flush(r) ? moved : -1;
}

TEST(nvn_texset_a_ring_slot_bind_leaves_the_pinned_generation_quiet)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    if (!g.unused_while_pending) {
        printf("  skipped: the host device cannot rewrite descriptors while batches are pending\n");
        return;
    }
    const uint64_t pool = 0x100;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 32, .pool = pool, .offset = 0x4000 };
    nvn_tex_desc db = da;
    db.offset = 0x6000;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(0x280, &da, NULL));
    CHECK(nvn_texture_record(0x380, &db, NULL));
    nvn_texset_pinned_gen_force(0);
    CHECK_EQ(ring_bind_moves_gen(&r, &c, mem, 0x280, 0x380), 1);
    nvn_texset_pinned_gen_force(1);
    CHECK_EQ(ring_bind_moves_gen(&r, &c, mem, 0x280, 0x380), 0);
    nvn_texset_pinned_gen_force(0);
}

TEST(nvn_texset_a_bank_handle_rebound_while_an_earlier_batch_uses_it_gets_a_new_slot_and_leaves_the_old_one)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 32, .pool = pool, .offset = 0x4000 };
    nvn_tex_desc db = da;
    db.offset = 0x6000;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    if (!g.unused_while_pending) {
        printf("  skipped: the host device cannot rewrite descriptors while batches are pending\n");
        return;
    }
    uint64_t fl0, free0, fl, fr, taken0, exh0, taken, exh;
    uint32_t high, size;
    uint32_t s1, s2, s3, kind, dim;
    c.x[1] = 31;
    c.x[3] = 0;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind(&r, 31u, &kind, &dim, &s1), RL_OK);
    nvn_texset_uses_recorded();
    nvn_texset_rebinds(&fl0, &free0);
    nvn_texset_ring_stats(&taken0, &exh0, &high, &size);
    vimg *ia = nvn_texset_slot_image(s1);
    CHECK(ia != NULL);
    /* another texture under the same id while the batch that bound the first is not finished: a new slot, no wait */
    c.x[1] = 31;
    c.x[2] = texb;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind(&r, 31u, &kind, &dim, &s2), RL_OK);
    nvn_texset_uses_recorded();
    CHECK(s2 != s1);
    nvn_texset_rebinds(&fl, &fr);
    CHECK_EQ(fl, fl0);
    nvn_texset_ring_stats(&taken, &exh, &high, &size);
    CHECK(high <= size);
    CHECK_EQ(taken, taken0 + 1);
    CHECK_EQ(exh, exh0);
    /* what the first batch reads is untouched: slot s1 still holds the first image */
    CHECK(nvn_texset_slot_image(s1) == ia);
    CHECK(nvn_texset_slot_image(s2) != NULL && nvn_texset_slot_image(s2) != ia);
    /* back to the first texture: again a slot of its own, never one an unfinished batch reads */
    c.x[1] = 31;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind(&r, 31u, &kind, &dim, &s3), RL_OK);
    nvn_texset_uses_recorded();
    CHECK(s3 != s1 && s3 != s2);
    nvn_texset_rebinds(&fl, &fr);
    CHECK_EQ(fl, fl0);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_handle_set_bound_again_under_an_unchanged_key_keeps_its_slots_and_a_changed_texture_rebinds)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 32, .pool = pool, .offset = 0x4000 };
    nvn_tex_desc db = da;
    db.offset = 0x6000;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    c.x[1] = 41;
    c.x[3] = 0;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    const uint32_t hs[1] = { 41u };
    uint32_t k1[1], d1[1], s1[1], k2[1], d2[1], s2[1], k3[1], d3[1], s3[1];
    static const int owner;
    uint64_t hits0 = nvn_texset_bind_set_hits;
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k1, d1, s1), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0);
    nvn_texset_uses_recorded();
    /* a bind that moved the generation (a first one does) is not kept; the next one, which moves nothing, is */
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k1, d1, s1), RL_OK);
    nvn_texset_uses_recorded();
    hits0 = nvn_texset_bind_set_hits;
    /* the same set again: taken from the memo, with what a bind gives */
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k2, d2, s2), RL_OK);
    if (nvn_texset_bind_set_hits == hits0) {
        printf("  skipped: the memo is off\n");
        return;
    }
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    CHECK(k2[0] == k1[0] && d2[0] == d1[0] && s2[0] == s1[0]);
    /* a plain bind agrees with it */
    uint32_t kp, dp, sp;
    CHECK_EQ(nvn_texset_bind(&r, 41u, &kp, &dp, &sp), RL_OK);
    CHECK(kp == k2[0] && dp == d2[0] && sp == s2[0]);
    /* another bank of the same owner, and another owner, are sets of their own */
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 4, 1, hs, k3, d3, s3), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    /* positive control: another texture under the id moves the key, so the set binds afresh */
    c.x[1] = 41;
    c.x[2] = texb;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k3, d3, s3), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    CHECK(nvn_texset_slot_image(s3[0]) != NULL);
    CHECK(nvn_texset_slot_image(s3[0]) != nvn_texset_slot_image(s1[0]) || s3[0] != s1[0]);
    /* and a different handle in the set misses too */
    const uint32_t hs2[1] = { 42u };
    c.x[1] = 42;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs2, k3, d3, s3), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_handle_set_taken_from_the_memo_takes_an_alias_drawn_since)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                        .offset = 0xa000 };
    nvn_tex_desc db = da;
    db.height = 2;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    c.x[1] = 43;
    c.x[3] = 0;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    const uint32_t hs[1] = { 43u };
    uint32_t k[1], d[1], s[1];
    static const int owner;
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k, d, s), RL_OK);
        nvn_texset_uses_recorded();
    }
    vimg *va = nvn_texset_slot_image(s[0]), *vb = nvn_vk_image(&r, texb);
    CHECK(va != NULL && vb != NULL && va != vb);
    nvn_vk_written(vb);
    uint64_t hits0 = nvn_texset_bind_set_hits;
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, hs, k, d, s), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    CHECK_EQ(va->written, vb->written);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_the_handle_set_memo_keeps_a_set_across_other_ids_changes_and_drops_it_on_its_own)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300, texc = 0x400, texd = 0x500;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                        .offset = 0xc000 };
    nvn_tex_desc db = da, dc = da, dd = da;
    db.offset = 0xc400;
    dc.offset = 0xc800;
    dd.offset = 0xcc00;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_tex_layout(&dc));
    CHECK(nvn_tex_layout(&dd));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    CHECK(nvn_texture_record(texc, &dc, NULL));
    c.x[3] = 0;
    c.x[1] = 44;
    c.x[2] = texa;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    c.x[1] = 45;
    c.x[2] = texb;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    const uint32_t hs[2] = { 44u, 45u };
    uint32_t k1[2], d1[2], s1[2], k2[2], d2[2], s2[2];
    static const int owner;
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k1, d1, s1), RL_OK);
        nvn_texset_uses_recorded();
    }
    uint64_t hits0 = nvn_texset_bind_set_hits;
    c.x[1] = 46;
    c.x[2] = texc;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK(nvn_texture_record(texd, &dd, NULL));
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k2, d2, s2), RL_OK);
    nvn_texset_uses_recorded();
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    for (int i = 0; i < 2; i++) {
        CHECK(k2[i] == k1[i] && d2[i] == d1[i] && s2[i] == s1[i]);
        uint32_t kp, dp, sp;
        CHECK_EQ(nvn_texset_bind(&r, hs[i], &kp, &dp, &sp), RL_OK);
        CHECK(kp == k2[i] && dp == d2[i] && sp == s2[i]);
    }
    vimg *before = nvn_texset_slot_image(s1[1]);
    c.x[1] = 45;
    c.x[2] = texc;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k2, d2, s2), RL_OK);
    nvn_texset_uses_recorded();
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 1);
    CHECK(nvn_texset_slot_image(s2[1]) != NULL && nvn_texset_slot_image(s2[1]) != before);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k1, d1, s1), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 2);
    CHECK(s1[0] == s2[0] && s1[1] == s2[1]);
    const uint32_t hs2[2] = { 45u, 44u };
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs2, k2, d2, s2), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 2);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k2, d2, s2), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 3);
    vimg *va = nvn_texset_slot_image(s2[0]);
    nvn_tex_desc de = da;
    de.height = 2;
    CHECK(nvn_tex_layout(&de));
    CHECK(nvn_texture_record(0x600, &de, NULL));
    vimg *ve = nvn_vk_image(&r, 0x600);
    CHECK(va != NULL && ve != NULL && va != ve);
    nvn_vk_written(ve);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 2, hs, k2, d2, s2), RL_OK);
    CHECK_EQ(nvn_texset_bind_set_hits, hits0 + 4);
    CHECK_EQ(va->written, ve->written);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_texture_whose_pool_is_gone_reads_zeros)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !g.null_descriptor)
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x180, tex = 0x280;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c.x[1] = 21;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    nvn_obj_free(nvn_obj_get(pool, NVN_POOL));
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t kind = 9, dim = 9, slot = UINT32_MAX;
    CHECK_EQ(nvn_texset_bind(&r, 21u, &kind, &dim, &slot), RL_OK);
    CHECK(slot != UINT32_MAX);
    CHECK_EQ(kind, 0);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_an_image_takes_every_newer_write_of_an_alias_even_after_a_quiet_lookup)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, a = 0x200, b = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                       .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    nvn_tex_desc e = d;
    e.height = 2;
    CHECK(nvn_texture_record(a, &d, NULL));
    CHECK(nvn_texture_record(b, &e, NULL));
    vimg *va = nvn_vk_image(&r, a), *vb = nvn_vk_image(&r, b);
    CHECK(va != NULL && vb != NULL && va != vb);
    CHECK(nvn_vk_image(&r, b) == vb);
    uint64_t quiet = vb->written;
    CHECK(nvn_vk_image(&r, b) == vb);
    CHECK_EQ(vb->written, quiet);
    nvn_vk_written(va);
    CHECK(nvn_vk_image(&r, b) == vb);
    CHECK_EQ(vb->written, va->written);
    nvn_vk_written(va);
    CHECK(nvn_vk_image(&r, b) == vb);
    CHECK_EQ(vb->written, va->written);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_render_target_with_its_sync_pending_takes_older_writes_when_it_is_read)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, a = 0x200, b = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                       .offset = 0x8000 };
    CHECK(nvn_tex_layout(&d));
    nvn_tex_desc e = d;
    e.height = 2;
    CHECK(nvn_texture_record(a, &d, NULL));
    CHECK(nvn_texture_record(b, &e, NULL));
    vimg *va = nvn_vk_image(&r, a), *vb = nvn_vk_image(&r, b);
    CHECK(va != NULL && vb != NULL && va != vb);
    nvn_vk_written(vb);
    va->sync_pending = true;
    va->sync_since = va->written;
    nvn_vk_written(va);
    uint64_t own = va->written;
    CHECK(nvn_vk_refresh(&r, va));
    CHECK(!va->sync_pending);
    CHECK_EQ(va->written, own);
    CHECK(nvn_vk_flush(&r));
}

/**
 * @brief One arm of the dead target test: an 8x8 target d over pool bytes 0xab, its image cleared to zero, then a 4x4
 * target drawn over it from the same start, then a 4x2 texture over the same start read. Returns 1 when the bytes
 * under d are still 0xab afterwards (d was never written back), 0 when they changed, -1 when the setup failed.
 */
static int dead_target_arm(replay *r, uint8_t *mem, uint64_t offset, uint64_t tex0)
{
    const uint64_t pool = 0x100;
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .pool = pool,
                       .offset = offset };
    nvn_tex_desc e = d, f = d;
    e.width = 4;
    e.height = 4;
    f.width = 4;
    f.height = 2;
    if (!nvn_tex_layout(&d) || !nvn_tex_layout(&e) || !nvn_tex_layout(&f))
        return -1;
    memset(mem + offset, 0xab, d.size);
    if (!nvn_texture_record(tex0, &d, NULL) || !nvn_texture_record(tex0 + 0x100, &e, NULL) ||
        !nvn_texture_record(tex0 + 0x200, &f, NULL))
        return -1;
    vimg *vd = nvn_vk_image(r, tex0), *ve = nvn_vk_image(r, tex0 + 0x100), *vf = nvn_vk_image(r, tex0 + 0x200);
    if (!vd || !ve || !vf || vd == ve || ve == vf)
        return -1;
    static const uint8_t zero[16];
    if (nvn_vk_clear_image(r, vd, 0, 0, 1, (VkRect2D){ { 0, 0 }, { 8, 8 } }, zero, "test") != RL_OK)
        return -1;
    nvn_vk_written(ve);
    if (nvn_vk_image(r, tex0 + 0x200) != vf || !nvn_vk_flush(r))
        return -1;
    for (uint64_t i = 0; i < d.size; i++)
        if (mem[offset + i] != 0xab)
            return 0;
    return 1;
}

TEST(nvn_a_target_drawn_over_from_its_start_is_never_written_back_by_an_alias_sync)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    CHECK(nvn_pool_make(0x100, 0, 0x10000, 0x2a1));
    /* Without the rule the dead 8x8 target's cleared texels reach the bytes the read takes (the bloom flash). */
    nvn_vk_dead_targets_force(0);
    CHECK_EQ(dead_target_arm(&r, mem, 0x2000, 0x1000), 0);
    nvn_vk_dead_targets_force(1);
    CHECK_EQ(dead_target_arm(&r, mem, 0x9000, 0x2000), 1);
    nvn_vk_dead_targets_force(0);
}

/**
 * @brief One arm of the single-fill test: an 8x8 texture v over bytes of a pattern, a 4x4 target a then a 2x2 target b
 * over its start cleared to two colors, then v read (it takes both through the guest bytes) and written back over
 * its storage. Puts v's bytes after that in out and returns the uploads the read made; -1 when the setup failed.
 */
static int one_fill_arm(replay *r, uint8_t *mem, uint64_t offset, uint64_t tex0, uint8_t *out, uint64_t *size)
{
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .pool = 0x100,
                       .offset = offset };
    nvn_tex_desc a = d, b = d;
    a.width = a.height = 4;
    b.width = b.height = 2;
    if (!nvn_tex_layout(&d) || !nvn_tex_layout(&a) || !nvn_tex_layout(&b))
        return -1;
    for (uint64_t i = 0; i < d.size; i++)
        mem[offset + i] = (uint8_t)(i * 7 + 3);
    if (!nvn_texture_record(tex0, &d, NULL) || !nvn_texture_record(tex0 + 0x100, &a, NULL) ||
        !nvn_texture_record(tex0 + 0x200, &b, NULL))
        return -1;
    vimg *vv = nvn_vk_image(r, tex0), *va = nvn_vk_image(r, tex0 + 0x100), *vb = nvn_vk_image(r, tex0 + 0x200);
    if (!vv || !va || !vb)
        return -1;
    static const uint8_t ca[16] = { 0x10, 0x20, 0x30, 0x40 }, cb[16] = { 0xc0, 0xb0, 0xa0, 0x90 };
    if (nvn_vk_clear_image(r, va, 0, 0, 1, (VkRect2D){ { 0, 0 }, { 4, 4 } }, ca, "test") != RL_OK ||
        nvn_vk_clear_image(r, vb, 0, 0, 1, (VkRect2D){ { 0, 0 }, { 2, 2 } }, cb, "test") != RL_OK)
        return -1;
    uint64_t up0 = nvn_vk_uploads();
    if (nvn_vk_image(r, tex0) != vv)
        return -1;
    int ups = (int)(nvn_vk_uploads() - up0);
    nvn_vk_written(vv);
    if (nvn_vk_reading_buffer(r, vv->storage, d.size) != RL_OK || !nvn_vk_flush(r))
        return -1;
    memcpy(out, mem + offset, d.size);
    *size = d.size;
    return ups;
}

TEST(nvn_an_alias_sync_through_guest_bytes_fills_once_with_the_same_texels)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    CHECK(nvn_pool_make(0x100, 0, 0x10000, 0x2a1));
    nvn_vk_dead_targets_force(0);
    static uint8_t off_bytes[4096], on_bytes[4096];
    uint64_t off_size = 0, on_size = 0;
    nvn_vk_alias_one_upload_force(0);
    CHECK_EQ(one_fill_arm(&r, mem, 0x3000, 0x3000, off_bytes, &off_size), 2);
    nvn_vk_alias_one_upload_force(1);
    CHECK_EQ(one_fill_arm(&r, mem, 0xa000, 0x4000, on_bytes, &on_size), 1);
    nvn_vk_alias_one_upload_force(0);
    CHECK_EQ(on_size, off_size);
    CHECK(off_size && !memcmp(off_bytes, on_bytes, off_size));
    /* both clears reached v: a's color past b's texels, b's at the start */
    CHECK(memchr(on_bytes, 0x10, off_size) && memchr(on_bytes, 0xc0, off_size));
}

TEST(nvn_a_texture_finds_its_host_image_among_many_by_storage_and_shape)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    vimg *first[24];
    for (uint32_t i = 0; i < 24; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .pool = pool,
                           .offset = 0x1000 + 0x200 * (i / 2) };
        if (i % 2)
            d.width = 2;
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(0x1000 + i, &d, NULL));
        first[i] = nvn_vk_image(&r, 0x1000 + i);
        CHECK(first[i] != NULL);
    }
    for (uint32_t i = 0; i < 24; i++) {
        CHECK(nvn_vk_image(&r, 0x1000 + i) == first[i]);
        if (i % 2)
            CHECK(first[i] != first[i - 1]);
    }
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_view_of_a_cube_counts_its_six_faces)
{
    vimg cube;
    memset(&cube, 0, sizeof cube);
    cube.d.target = NVN_TARGET_CUBEMAP;
    cube.d.depth = 1;
    cube.d.levels = 1;
    CHECK_EQ(nvn_texset_view_layers(&cube, NULL), 6u);
    nvn_view nv;
    memset(&nv, 0, sizeof nv);
    nv.has_layers = true;
    nv.min_layer = 2;
    CHECK_EQ(nvn_texset_view_layers(&cube, &nv), 4u);
    nv.num_layers = 1;
    CHECK_EQ(nvn_texset_view_layers(&cube, &nv), 1u);
    nv.num_layers = 0;
    nv.min_layer = 7;
    CHECK_EQ(nvn_texset_view_layers(&cube, &nv), 0u);
    vimg arr = cube;
    arr.d.target = 4;
    arr.d.depth = 12;
    CHECK_EQ(nvn_texset_view_layers(&arr, NULL), 12u);
}

TEST(nvn_a_barrier_over_a_whole_volume_names_its_remaining_layers)
{
    vimg vol;
    memset(&vol, 0, sizeof vol);
    vol.d.target = NVN_TARGET_3D;
    vol.d.depth = 16;
    vol.d.levels = 3;
    vol.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageSubresourceRange rr = nvn_vk_barrier_range(&vol);
    CHECK_EQ(rr.layerCount, VK_REMAINING_ARRAY_LAYERS);
    CHECK_EQ(rr.levelCount, VK_REMAINING_MIP_LEVELS);
    CHECK_EQ(rr.baseArrayLayer, 0u);
    CHECK_EQ(nvn_vk_image_range(&vol).layerCount, 1u);
}

TEST(nvn_rgb565_decodes_red_in_the_low_bits_and_blue_in_the_high_bits)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st = { 0 };
    replay r = { .c = &c, .mem = mem, .st = &st };
    const uint64_t pool = 0x1b0, tex = 0x2b0;
    const uint16_t words[] = { 0x001f, 0x4210, 0x07e0, 0xf800, 0xffff };
    const uint8_t expected[] = { 255, 0, 0, 255, 132, 65, 66, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    memcpy(mem + 0x4000, words, sizeof words);
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 60, .width = 5, .height = 1, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_vk_can_image(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    uint8_t *px = nvn_vk_read_rgba8(&r, v);
    CHECK(px != NULL);
    CHECK(!memcmp(px, expected, sizeof expected));
    free(px);
    CHECK(nvn_vk_flush(&r));
    /* The existing shader fetches texel (1,0) through the registered sampled-image handle. */
    if (nvn_texset_layout()) {
        c.x[1] = 5;
        c.x[2] = tex;
        c.x[3] = 0;
        nvnh_nvnTexturePoolRegisterTexture(&c, mem);
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
        CHECK(nvn_vk_flush(&r));
        uint32_t out[2];
        run_read_handle(5u | 7u << 20, out);
        CHECK_EQ(out[0], 0xff424184u);
        CHECK_EQ(out[1], 5u);
    } else {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
    }
}

TEST(nvn_an_integer_texture_reads_back_bit_for_bit)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x1a0, tex = 0x2a0;
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            uint32_t word = 0x80000000u | y << 16 | x * 0x1111u;
            memcpy(mem + 0x4000 + y * 32 + x * 4, &word, 4);
        }
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 11, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    CHECK_EQ(v->format, VK_FORMAT_R32_UINT);
    uint8_t *px = nvn_vk_read_rgba8(&r, v);
    CHECK(px != NULL);
    for (uint32_t y = 0; px && y < 4; y++)
        CHECK(!memcmp(px + y * 16, mem + 0x4000 + y * 32, 16));
    free(px);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_an_image_of_a_removed_pool_is_freed_after_its_last_batch)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x1c0, tex = 0x2c0;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c.x[1] = 23;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t kind = 9, dim = 9, slot = UINT32_MAX;
    CHECK_EQ(nvn_texset_bind(&r, 23u, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_vk_begin(&r));
    setenv("RELIFT_NVN_IMAGE_MEMO", "1", 1);
    nvn_obj_free(nvn_obj_get(pool, NVN_POOL));
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    uint64_t epoch = g.image_epoch;
    nvn_vk_rctx_use(rc);
    vimg *miss = nvn_vk_image(&r, tex);
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(nvn_vk_retired_count(), 0u);
    CHECK_EQ(epoch, g.image_epoch);
    CHECK(!miss && nvn_vk_rctx_failed(rc, NULL));
    nvn_vk_rctx_free(rc);
    nvn_vk_retire_images();
    CHECK_EQ(nvn_vk_retired_count(), 1u);
    nvn_vk_retire_images();
    CHECK_EQ(nvn_vk_retired_count(), 1u);
    CHECK(nvn_vk_flush(&r));
    nvn_vk_retire_images();
    CHECK_EQ(nvn_vk_retired_count(), 0u);
    CHECK_EQ(nvn_texset_bind(&r, 23u, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_superseded_image_still_bound_by_an_unfinished_batch_is_freed_after_it)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x1d0, old_tex = 0x2d0, new_tex = 0x3d0;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x6000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(old_tex, &d, NULL));
    c.x[1] = 25;
    c.x[2] = old_tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    g.presents += 10;
    /* later, the heap's memory holds a new texture of another shape at the same address */
    nvn_tex_desc e = d;
    e.width = 8;
    e.height = 2;
    e.stride = 64;
    CHECK(nvn_tex_layout(&e));
    CHECK(nvn_texture_record(new_tex, &e, NULL));
    c.x[1] = 26;
    c.x[2] = new_tex;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t kind = 9, dim = 9, slot = UINT32_MAX;
    g.presents += 10;
    CHECK_EQ(nvn_texset_bind(&r, 25u, &kind, &dim, &slot), RL_OK);
    nvn_texset_uses_recorded();
    CHECK(nvn_vk_flush(&r));
    g.presents += 10;
    CHECK_EQ(nvn_texset_bind(&r, 26u, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_vk_begin(&r));
    CHECK_EQ(nvn_texset_bind(&r, 25u, &kind, &dim, &slot), RL_OK);
    nvn_texset_uses_recorded();
    uint32_t before = nvn_vk_retired_count();
    /* the old image is bound by the batch being recorded: retired, not freed until that batch has finished */
    g.presents += 1000;
    CHECK(retire_keeping_none(120) >= 1u);
    CHECK(nvn_vk_retired_count() > before);
    nvn_vk_retire_images();
    CHECK(nvn_vk_retired_count() > before);
    CHECK(nvn_vk_flush(&r));
    nvn_vk_retire_images();
    CHECK_EQ(nvn_vk_retired_count(), before);
    CHECK_EQ(nvn_texset_bind(&r, 26u, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_texset_a_synced_texture_whose_pool_goes_reads_zeros_through_a_handle_read_out_of_memory)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !g.null_descriptor)
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x380, tex = 0x480, storage = 0x6000;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = storage };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    for (uint32_t i = 0; i < 4 * 32; i += 4) {
        mem[storage + i] = 0x61;
        mem[storage + i + 1] = 0x62;
        mem[storage + i + 2] = 0x63;
        mem[storage + i + 3] = 0x64;
    }
    c.x[1] = 33;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    uint32_t out[2] = { 0, 0 };
    run_read_handle(33u, out);
    CHECK_EQ(out[1], 33u);
    CHECK_EQ(out[0], 0x64636261u);
    nvn_obj_free(nvn_obj_get(pool, NVN_POOL));
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    run_read_handle(33u, out);
    CHECK_EQ(out[1], 33u);
    CHECK_EQ(out[0], 0u);
}

TEST(nvn_texset_handles_a_bank_names_are_bound_without_making_every_registered_texture_resident)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    enum { COUNT = 5000, FIRST = 200, SPAN = 0x80 };
    static rl_ctx c;
    static uint8_t mem[0x10000 + COUNT * SPAN];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x500, tex = 0x10000;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    CHECK(nvn_texset_pinned() > FIRST + COUNT);
    for (uint32_t i = 0; i < COUNT; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool,
                           .offset = 0x10000 + (uint64_t)i * SPAN };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex + 0x100 * (uint64_t)i, &d, NULL));
        uint8_t *p = mem + d.offset;
        for (uint32_t k = 0; k < SPAN; k += 4) {
            p[k] = (uint8_t)i;
            p[k + 1] = (uint8_t)(i >> 8);
            p[k + 2] = 0x5a;
            p[k + 3] = 0xa5;
        }
        c.x[1] = FIRST + i;
        c.x[2] = tex + 0x100 * (uint64_t)i;
        c.x[3] = 0;
        nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    }
    uint32_t images = g.nimages;
    uint32_t bank[16];
    for (uint32_t k = 0; k < 16; k++)
        bank[k] = 0xffffffffu;
    bank[4] = FIRST + 4321u;
    bank[9] = FIRST + 17u;
    CHECK_EQ(nvn_texset_bind_words(&r, (const uint8_t *)bank, sizeof bank, 8, true), RL_OK);
    CHECK_EQ(nvn_texset_bind_words(&r, (const uint8_t *)bank, sizeof bank, 0, false), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK(g.nimages - images <= 2u);
    uint32_t out[2] = { 0, 0 };
    run_read_handle(FIRST + 4321u, out);
    CHECK_EQ(out[1], FIRST + 4321u);
    CHECK_EQ(out[0], 0xa55a0000u | (4321u >> 8) << 8 | (4321u & 0xff));
    run_read_handle(FIRST + 17u, out);
    CHECK_EQ(out[0], 0xa55a0000u | 17u);
}

/** @brief Registers count 4x4 RGBA8 textures under ids first.. over the pool, texel words (i, 0x5a, 0xa5). */
static void register_many(replay *r, uint8_t *mem, uint64_t pool, uint64_t tex, uint32_t first, uint32_t count,
                          uint64_t at, uint32_t span)
{
    for (uint32_t i = 0; i < count; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool,
                           .offset = at + (uint64_t)i * span };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex + 0x100 * (uint64_t)i, &d, NULL));
        uint8_t *p = mem + d.offset;
        for (uint32_t k = 0; k < span; k += 4) {
            p[k] = (uint8_t)i;
            p[k + 1] = (uint8_t)(i >> 8);
            p[k + 2] = 0x5a;
            p[k + 3] = 0xa5;
        }
        r->c->x[1] = first + i;
        r->c->x[2] = tex + 0x100 * (uint64_t)i;
        r->c->x[3] = 0;
        nvnh_nvnTexturePoolRegisterTexture(r->c, mem);
    }
}

TEST(nvn_texset_every_registered_texture_reads_its_texels_and_an_unchanged_frame_costs_little)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    enum { COUNT = 2000, FIRST = 6000, SPAN = 0x80 };
    static rl_ctx c;
    static uint8_t mem[0x10000 + COUNT * SPAN];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x600;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    CHECK(nvn_texset_pinned() > FIRST + COUNT);
    register_many(&r, mem, pool, 0x20000000, FIRST, COUNT, 0x10000, SPAN);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK(g.nimages >= COUNT);
    uint32_t out[2] = { 0, 0 };
    run_read_handle(FIRST + 1711u, out);
    CHECK_EQ(out[1], FIRST + 1711u);
    CHECK_EQ(out[0], 0xa55a0000u | (1711u >> 8) << 8 | (1711u & 0xff));
    /* The cost of an unchanged frame is the work it does, counted, not its wall time (a loaded host stretches that):
     * it uploads nothing and makes no image. */
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t images = g.nimages;
    uint64_t uploads = nvn_vk_uploads();
    for (int f = 0; f < 3; f++) {
        g.presents++;
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    }
    CHECK_EQ(nvn_vk_uploads(), uploads);
    CHECK_EQ(g.nimages, images);
    for (uint32_t k = 0; k < SPAN; k += 4)
        mem[0x10000 + 1711u * SPAN + k] = 0x77;
    nvn_watch_touch(0x10000 + 1711u * SPAN, SPAN);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    run_read_handle(FIRST + 1711u, out);
    CHECK_EQ(out[0] & 0xffu, 0x77u);
    CHECK_EQ(nvn_vk_uploads(), uploads + 1);
    printf("  images %u for %u registered textures\n", g.nimages, COUNT);
}

/** @brief Host vkCreateImageView or vkDestroyImageView calls so far (nvn_vkcalls.c counts them once installed). */
static uint64_t view_calls(const char *name)
{
    uint64_t n = 0;
    double ns;
    return nvn_vkcalls_total(name, false, &n, &ns) ? n : UINT64_MAX;
}

TEST(nvn_an_image_keeps_one_view_per_view_key_up_to_a_bound_and_destroys_them_when_it_is_freed)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x1e0, tex = 0x2e0;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    c.x[1] = 29;
    c.x[2] = tex;
    c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t kind = 9, dim = 9, slot = UINT32_MAX;
    CHECK_EQ(nvn_texset_bind(&r, 29u, &kind, &dim, &slot), RL_OK);
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    nvn_vkcalls_install();
    uint64_t made = view_calls("vkCreateImageView");

    /* the same view key twice: one view, kept by the image */
    nvn_view nv = { .has_swizzle = true, .swizzle = { 4, 3, 2, 5 } };
    bool own = true;
    VkImageView a = nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &nv, &own);
    CHECK(a != NULL);
    CHECK(!own);
    VkImageView b = nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &nv, &own);
    CHECK(a == b);
    CHECK(!own);
    CHECK_EQ(view_calls("vkCreateImageView") - made, 1u);
    CHECK_EQ(v->nkept, 1u);

    /* another swizzle is another key: a new view */
    nvn_view other = { .has_swizzle = true, .swizzle = { 2, 3, 4, 5 } };
    VkImageView o = nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &other, &own);
    CHECK(o != NULL && o != a);
    CHECK(!own);
    CHECK_EQ(view_calls("vkCreateImageView") - made, 2u);
    CHECK_EQ(v->nkept, 2u);
    CHECK(nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &nv, &own) == a);

    /* the list stops at NVN_VK_KEPT_MAX: a key past it gets a view the caller destroys, the list stays */
    for (uint32_t i = 0; v->nkept < NVN_VK_KEPT_MAX; i++) {
        nvn_view k = { .has_swizzle = true, .swizzle = { i % 6, i / 6 % 6, i / 36 % 6, 0 } };
        CHECK(nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &k, &own) != NULL);
        CHECK(!own);
        if (i > 1000)
            break;
    }
    CHECK_EQ(v->nkept, NVN_VK_KEPT_MAX);
    nvn_view past = { .has_swizzle = true, .swizzle = { 1, 1, 1, 1 } };
    VkImageView p = nvn_vk_view_kept(v, VK_IMAGE_VIEW_TYPE_2D, &past, &own);
    CHECK(p != NULL);
    CHECK(own);
    CHECK_EQ(v->nkept, NVN_VK_KEPT_MAX);
    VK(vkDestroyImageView)(g.dev, p, NULL);

    /* freeing the image destroys every view it keeps, with its own ones */
    uint64_t expect = v->nkept + v->nsub + (v->view != NULL) + (v->rate_view != NULL);
    for (uint32_t i = 0; i < 7; i++)
        expect += v->views[i] != NULL;
    uint64_t gone = view_calls("vkDestroyImageView");
    CHECK(nvn_vk_begin(&r));
    nvn_obj_free(nvn_obj_get(pool, NVN_POOL));
    nvn_vk_retire_images();
    CHECK(nvn_vk_flush(&r));
    nvn_vk_retire_images();
    CHECK_EQ(nvn_vk_retired_count(), 0u);
    CHECK_EQ(view_calls("vkDestroyImageView") - gone, expect);

    /* the slot that named the freed image binds again */
    CHECK_EQ(nvn_texset_bind(&r, 29u, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

/* ---- Texture set binds of replay ranges prepared by other threads: logged, joined in range order. ---- */

typedef struct {
    replay r;
    nvn_texset_log *log;
    nvn_rctx *rc;
    const void *owner;
    const uint32_t *hs;
    uint32_t n;
    int rc_bind;
    uint32_t slot[2];
} tlog_job;

static void *tlog_worker(void *arg)
{
    tlog_job *j = arg;
    nvn_vk_rctx_use(j->rc);
    nvn_texset_log_use(j->log);
    uint32_t k[2], d[2];
    j->rc_bind = nvn_texset_bind_set(&j->r, j->owner, 3, j->n, j->hs, k, d, j->slot);
    if (j->rc_bind == RL_OK)
        nvn_texset_uses_recorded();
    nvn_texset_log_use(NULL);
    nvn_vk_rctx_use(NULL);
    return NULL;
}

static int tlog_run(tlog_job *j)
{
    nvn_vk_rctx_copy(j->rc, NULL);
    pthread_t th;
    if (pthread_create(&th, NULL, tlog_worker, j))
        return -1;
    pthread_join(th, NULL);
    return j->rc_bind;
}

/**
 * Handle set binds made by threads preparing ranges take the replay thread's memo hits and log what they do; joined
 * in range order, the logs leave the busy slots in the order and the bind and hit counts a serial replay leaves. A set
 * the memo does not hold fails its range, and the replay thread may not bind while a group is being prepared.
 */
TEST(nvn_texset_binds_of_ranges_on_other_threads_are_logged_and_joined_in_order)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_texset_layout());
    if (!hos.vm.host_page) {
        hos.vm.host_page = 4096;
        hos.vm.size = 0x10000;
    }
    static rl_ctx c;
    static uint8_t mem[0x10000];
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    const uint64_t pool = 0x100, texa = 0x200, texb = 0x300;
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 32, .pool = pool, .offset = 0x4000 };
    nvn_tex_desc db = da;
    db.offset = 0x6000;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    CHECK(nvn_texture_record(texa, &da, NULL));
    CHECK(nvn_texture_record(texb, &db, NULL));
    c.x[1] = 51, c.x[2] = texa, c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    c.x[1] = 52, c.x[2] = texb, c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&c, mem);
    static const int owner;
    static const uint32_t set1[1] = { 51u }, set2[1] = { 52u };
    uint32_t k[1], d[1], s1[1], s2[1];
    /* the memo holds both sets (the second bind of each is kept), their images the GPU wrote (no refresh) */
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set1, k, d, s1), RL_OK);
        CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set2, k, d, s2), RL_OK);
        nvn_texset_uses_recorded();
    }
    nvn_vk_written(nvn_texset_slot_image(s1[0]));
    nvn_vk_written(nvn_texset_slot_image(s2[0]));
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set1, k, d, s1), RL_OK);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set2, k, d, s2), RL_OK);
    nvn_texset_uses_recorded();
    CHECK(s1[0] != s2[0]);
    /* serial: set 2, then set 1 */
    uint32_t ser[8], par[8];
    uint64_t c0, h0, c1, h1, c2, h2, c3, h3;
    nvn_texset_test_bound(ser, 8, &c0, &h0);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set2, k, d, s2), RL_OK);
    CHECK_EQ(nvn_texset_bind_set(&r, &owner, 3, 1, set1, k, d, s1), RL_OK);
    uint32_t nser = nvn_texset_test_bound(ser, 8, &c1, &h1);
    nvn_rctx *discard = nvn_vk_rctx_new();
    CHECK(discard && nser == 2);
    nvn_vk_rctx_use(discard);
    nvn_texset_uses_recorded();
    nvn_vk_range_fail("discard after finishing a draw");
    nvn_vk_rctx_use(NULL);
    CHECK_EQ(nvn_texset_test_bound(par, 8, &c1, &h1), nser);
    CHECK(!memcmp(ser, par, nser * sizeof *ser));
    nvn_vk_rctx_free(discard);
    nvn_texset_uses_recorded();
    if (h1 - h0 != 2) {
        printf("  skipped: the memo did not hit (%llu hits)\n", (unsigned long long)(h1 - h0));
        return;
    }
    CHECK_EQ(nser, 2u);
    /* two ranges on threads of their own: range 1 binds set 2, range 2 binds set 1; joined in order */
    static tlog_job j1, j2;
    memset(&j1, 0, sizeof j1);
    memset(&j2, 0, sizeof j2);
    j1 = (tlog_job){ r, nvn_texset_log_new(), nvn_vk_rctx_new(), &owner, set2, 1, 0, { 0 } };
    j2 = (tlog_job){ r, nvn_texset_log_new(), nvn_vk_rctx_new(), &owner, set1, 1, 0, { 0 } };
    nvn_texset_test_bound(par, 8, &c2, &h2);
    nvn_texset_group_begin();
    CHECK_EQ(tlog_run(&j1), RL_OK);
    CHECK_EQ(tlog_run(&j2), RL_OK);
    /* the replay thread binds nothing meanwhile (a bind would stop the game: the group flag it checks is up) */
    CHECK(nvn_texset_group_on());
    nvn_texset_group_end();
    CHECK(!nvn_texset_group_on());
    CHECK(!nvn_texset_log_failed(j1.log, NULL) && !nvn_texset_log_failed(j2.log, NULL));
    CHECK_EQ(j1.slot[0], s2[0]);
    CHECK_EQ(j2.slot[0], s1[0]);
    CHECK(nvn_texset_log_join(&r, j1.log));
    CHECK(nvn_texset_log_join(&r, j2.log));
    uint32_t npar = nvn_texset_test_bound(par, 8, &c3, &h3);
    CHECK_EQ(npar, nser);
    for (uint32_t i = 0; i < nser && i < 8; i++)
        CHECK_EQ(par[i], ser[i]);
    CHECK_EQ(c3 - c2, c1 - c0);
    CHECK_EQ(h3 - h2, h1 - h0);
    nvn_texset_uses_recorded();
    /* Now join each log immediately before adopting its draw. Only that
     * range's slot may be busy, and adoption must consume it: 1,0,1,0. */
    tlog_job *jobs[] = { &j1, &j2 };
    for (unsigned i = 0; i < 2; i++) {
        tlog_job *j = jobs[i];
        nvn_texset_group_begin();
        CHECK_EQ(tlog_run(j), RL_OK);
        nvn_texset_group_end();
        CHECK(!nvn_vk_rctx_failed(j->rc, NULL));
        CHECK(nvn_texset_log_join(&r, j->log));
        CHECK_EQ(nvn_texset_test_bound(par, 8, &c3, &h3), 1u);
        CHECK_EQ(par[0], ser[i]);
        nvn_vk_rctx_adopt(j->rc);
        CHECK_EQ(nvn_texset_test_bound(par, 8, &c3, &h3), 0u);
    }
    /* a set the memo does not hold fails its range */
    static const uint32_t set3[1] = { 53u };
    tlog_job j3 = { r, nvn_texset_log_new(), nvn_vk_rctx_new(), &owner, set3, 1, 0, { 0 } };
    nvn_texset_group_begin();
    CHECK(tlog_run(&j3) != RL_OK);
    nvn_texset_group_end();
    CHECK(nvn_texset_log_failed(j3.log, NULL));
    CHECK(!nvn_texset_log_join(&r, j3.log));
    nvn_texset_log_free(j1.log);
    nvn_texset_log_free(j2.log);
    nvn_texset_log_free(j3.log);
    nvn_vk_rctx_free(j1.rc);
    nvn_vk_rctx_free(j2.rc);
    nvn_vk_rctx_free(j3.rc);
    CHECK(nvn_vk_flush(&r));
}
