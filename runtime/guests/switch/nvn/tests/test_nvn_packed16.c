/**
 * @file test_nvn_packed16.c
 * @brief NVN's 16-bit packed color formats that have no Vulkan format of the same bit order (RGB5 and RGB5A1;
 * NVN names a packed format's channels from the low bits up) are sampled as the guest's channels: a texture whose
 * texels hold distinct values per channel reads back those values from a program's texelFetch, through the
 * component swizzle of the host view, and RGB5 reads alpha one whatever its top bit holds.
 */
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_test_draw.h"
#include "nvn_test_vm.h"
#include "nvn_vk.h"
#include "runner.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief fetchrow.comp, by `glslc --target-env=vulkan1.3 -O`: texel (x, 0) of a sampled 2D texture, one workgroup
 * a texel, to a buffer of vec4s:
 *
 * #version 450
 * #extension GL_EXT_samplerless_texture_functions : require
 * layout(local_size_x = 1) in;
 * layout(set = 0, binding = 0) uniform texture2D tex;
 * layout(set = 0, binding = 1) buffer Out { vec4 o[]; };
 * void main() { o[gl_WorkGroupID.x] = texelFetch(tex, ivec2(gl_WorkGroupID.x, 0), 0); }
 */
static const uint32_t fetchrow_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000022, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00000011, 0x00000018,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000008,
    0x00000006, 0x00000010, 0x00030047, 0x00000009, 0x00000002, 0x00050048, 0x00000009, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x0000000b, 0x00000021, 0x00000001, 0x00040047, 0x0000000b,
    0x00000022, 0x00000000, 0x00040047, 0x00000011, 0x0000000b, 0x0000001a, 0x00040047, 0x00000018,
    0x00000021, 0x00000000, 0x00040047, 0x00000018, 0x00000022, 0x00000000, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007,
    0x00000006, 0x00000004, 0x0003001d, 0x00000008, 0x00000007, 0x0003001e, 0x00000009, 0x00000008,
    0x00040020, 0x0000000a, 0x0000000c, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b, 0x0000000c,
    0x00040015, 0x0000000c, 0x00000020, 0x00000001, 0x0004002b, 0x0000000c, 0x0000000d, 0x00000000,
    0x00040015, 0x0000000e, 0x00000020, 0x00000000, 0x00040017, 0x0000000f, 0x0000000e, 0x00000003,
    0x00040020, 0x00000010, 0x00000001, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000001,
    0x0004002b, 0x0000000e, 0x00000012, 0x00000000, 0x00040020, 0x00000013, 0x00000001, 0x0000000e,
    0x00090019, 0x00000016, 0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000000, 0x00040020, 0x00000017, 0x00000000, 0x00000016, 0x0004003b, 0x00000017, 0x00000018,
    0x00000000, 0x00040017, 0x0000001d, 0x0000000c, 0x00000002, 0x00040020, 0x00000020, 0x0000000c,
    0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00050041, 0x00000013, 0x00000014, 0x00000011, 0x00000012, 0x0004003d, 0x0000000e, 0x00000015,
    0x00000014, 0x0004003d, 0x00000016, 0x00000019, 0x00000018, 0x0004007c, 0x0000000c, 0x0000001c,
    0x00000015, 0x00050050, 0x0000001d, 0x0000001e, 0x0000001c, 0x0000000d, 0x0007005f, 0x00000007,
    0x0000001f, 0x00000019, 0x0000001e, 0x00000002, 0x0000000d, 0x00060041, 0x00000020, 0x00000021,
    0x0000000b, 0x0000000d, 0x00000015, 0x0003003e, 0x00000021, 0x0000001f, 0x000100fd, 0x00010038,
};

/**
 * @brief fetchrow_u.comp, as fetchrow.comp but over a utexture2D, the texel's bits to a buffer of uvec4s (glslc as above):
 *
 * layout(set = 0, binding = 0) uniform utexture2D tex;
 * layout(set = 0, binding = 1) buffer Out { uvec4 o[]; };
 * void main() { o[gl_WorkGroupID.x] = texelFetch(tex, ivec2(gl_WorkGroupID.x, 0), 0); }
 */
static const uint32_t fetchrow_u_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000021, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00000010, 0x00000017,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000008,
    0x00000006, 0x00000010, 0x00030047, 0x00000009, 0x00000002, 0x00050048, 0x00000009, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x0000000b, 0x00000021, 0x00000001, 0x00040047, 0x0000000b,
    0x00000022, 0x00000000, 0x00040047, 0x00000010, 0x0000000b, 0x0000001a, 0x00040047, 0x00000017,
    0x00000021, 0x00000000, 0x00040047, 0x00000017, 0x00000022, 0x00000000, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00040017,
    0x00000007, 0x00000006, 0x00000004, 0x0003001d, 0x00000008, 0x00000007, 0x0003001e, 0x00000009,
    0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b,
    0x0000000c, 0x00040015, 0x0000000c, 0x00000020, 0x00000001, 0x0004002b, 0x0000000c, 0x0000000d,
    0x00000000, 0x00040017, 0x0000000e, 0x00000006, 0x00000003, 0x00040020, 0x0000000f, 0x00000001,
    0x0000000e, 0x0004003b, 0x0000000f, 0x00000010, 0x00000001, 0x0004002b, 0x00000006, 0x00000011,
    0x00000000, 0x00040020, 0x00000012, 0x00000001, 0x00000006, 0x00090019, 0x00000015, 0x00000006,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00040020, 0x00000016,
    0x00000000, 0x00000015, 0x0004003b, 0x00000016, 0x00000017, 0x00000000, 0x00040017, 0x0000001c,
    0x0000000c, 0x00000002, 0x00040020, 0x0000001f, 0x0000000c, 0x00000007, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000012, 0x00000013,
    0x00000010, 0x00000011, 0x0004003d, 0x00000006, 0x00000014, 0x00000013, 0x0004003d, 0x00000015,
    0x00000018, 0x00000017, 0x0004007c, 0x0000000c, 0x0000001b, 0x00000014, 0x00050050, 0x0000001c,
    0x0000001d, 0x0000001b, 0x0000000d, 0x0007005f, 0x00000007, 0x0000001e, 0x00000018, 0x0000001d,
    0x00002002, 0x0000000d, 0x00060041, 0x0000001f, 0x00000020, 0x0000000b, 0x0000000d, 0x00000014,
    0x0003003e, 0x00000020, 0x0000001e, 0x000100fd, 0x00010038,
};

/**
 * @brief fetchrow_i.comp, as fetchrow.comp but over a itexture2D, the texel's bits to a buffer of uvec4s (glslc as above):
 *
 * layout(set = 0, binding = 0) uniform itexture2D tex;
 * layout(set = 0, binding = 1) buffer Out { uvec4 o[]; };
 * void main() { o[gl_WorkGroupID.x] = uvec4(texelFetch(tex, ivec2(gl_WorkGroupID.x, 0), 0)); }
 */
static const uint32_t fetchrow_i_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000023, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00000010, 0x00000017,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x00000008,
    0x00000006, 0x00000010, 0x00030047, 0x00000009, 0x00000002, 0x00050048, 0x00000009, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x0000000b, 0x00000021, 0x00000001, 0x00040047, 0x0000000b,
    0x00000022, 0x00000000, 0x00040047, 0x00000010, 0x0000000b, 0x0000001a, 0x00040047, 0x00000017,
    0x00000021, 0x00000000, 0x00040047, 0x00000017, 0x00000022, 0x00000000, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00040017,
    0x00000007, 0x00000006, 0x00000004, 0x0003001d, 0x00000008, 0x00000007, 0x0003001e, 0x00000009,
    0x00000008, 0x00040020, 0x0000000a, 0x0000000c, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b,
    0x0000000c, 0x00040015, 0x0000000c, 0x00000020, 0x00000001, 0x0004002b, 0x0000000c, 0x0000000d,
    0x00000000, 0x00040017, 0x0000000e, 0x00000006, 0x00000003, 0x00040020, 0x0000000f, 0x00000001,
    0x0000000e, 0x0004003b, 0x0000000f, 0x00000010, 0x00000001, 0x0004002b, 0x00000006, 0x00000011,
    0x00000000, 0x00040020, 0x00000012, 0x00000001, 0x00000006, 0x00090019, 0x00000015, 0x0000000c,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00040020, 0x00000016,
    0x00000000, 0x00000015, 0x0004003b, 0x00000016, 0x00000017, 0x00000000, 0x00040017, 0x0000001c,
    0x0000000c, 0x00000002, 0x00040017, 0x0000001e, 0x0000000c, 0x00000004, 0x00040020, 0x00000021,
    0x0000000c, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x00050041, 0x00000012, 0x00000013, 0x00000010, 0x00000011, 0x0004003d, 0x00000006,
    0x00000014, 0x00000013, 0x0004003d, 0x00000015, 0x00000018, 0x00000017, 0x0004007c, 0x0000000c,
    0x0000001b, 0x00000014, 0x00050050, 0x0000001c, 0x0000001d, 0x0000001b, 0x0000000d, 0x0007005f,
    0x0000001e, 0x0000001f, 0x00000018, 0x0000001d, 0x00001002, 0x0000000d, 0x0004007c, 0x00000007,
    0x00000020, 0x0000001f, 0x00060041, 0x00000021, 0x00000022, 0x0000000b, 0x0000000d, 0x00000014,
    0x0003003e, 0x00000022, 0x00000020, 0x000100fd, 0x00010038,
};

/** @brief Fetches texels 0 to n - 1 of row 0 of view into out; false when the host could not. */
static bool fetch_row_with(const uint32_t *spv, size_t spv_bytes, VkImageView view, uint32_t n, void *out)
{
    VkDescriptorSetLayoutBinding lb[2] = { { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
                                           { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                           .pBindings = lb };
    VkDescriptorSetLayout sl;
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &sl) != VK_SUCCESS)
        return false;
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                       .pSetLayouts = &sl };
    VkPipelineLayout pl = NULL;
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spv_bytes, .pCode = spv };
    VkShaderModule sm = NULL;
    VkPipeline pipe = NULL;
    bool ok = VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl) == VK_SUCCESS &&
              VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) == VK_SUCCESS;
    if (ok) {
        VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                       .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
                                            .layout = pl };
        ok = VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe) == VK_SUCCESS;
    }
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkBuffer buf = NULL;
    VkDeviceMemory mem = NULL;
    float *map = NULL;
    ok = ok && VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf) == VK_SUCCESS;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)type };
    ok = ok && type >= 0 && VK(vkAllocateMemory)(g.dev, &mai, NULL, &mem) == VK_SUCCESS &&
         VK(vkBindBufferMemory)(g.dev, buf, mem, 0) == VK_SUCCESS &&
         VK(vkMapMemory)(g.dev, mem, 0, 256, 0, (void **)&map) == VK_SUCCESS;
    if (!ok)
        return false;
    for (uint32_t i = 0; i < 64; i++)
        map[i] = -1.0f;
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                       .poolSizeCount = 2, .pPoolSizes = ps };
    VkDescriptorPool dp = NULL;
    VkDescriptorSet set = NULL;
    ok = VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &dp) == VK_SUCCESS;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                        .descriptorSetCount = 1, .pSetLayouts = &sl };
    ok = ok && VK(vkAllocateDescriptorSets)(g.dev, &dai, &set) == VK_SUCCESS;
    VkDescriptorImageInfo ii = { .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo bi = { buf, 0, 256 };
    VkWriteDescriptorSet w[2] = { { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                    .pImageInfo = &ii },
                                  { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                    .pBufferInfo = &bi } };
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb = NULL;
    ok = ok && VK(vkAllocateCommandBuffers)(g.dev, &cai, &cb) == VK_SUCCESS;
    if (ok) {
        VK(vkUpdateDescriptorSets)(g.dev, 2, w, 0, NULL);
        VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VK(vkBeginCommandBuffer)(cb, &cbi);
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
        VK(vkCmdDispatch)(cb, n, 1, 1);
        VK(vkEndCommandBuffer)(cb);
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
        VK(vkResetFences)(g.dev, 1, &g.fence);
        ok = VK(vkQueueSubmit)(g.queue, 1, &si, g.fence) == VK_SUCCESS &&
             VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
        memcpy(out, map, n * 16);
        VK(vkFreeCommandBuffers)(g.dev, g.pool, 1, &cb);
    }
    VK(vkDestroyDescriptorPool)(g.dev, dp, NULL);
    VK(vkUnmapMemory)(g.dev, mem);
    VK(vkFreeMemory)(g.dev, mem, NULL);
    VK(vkDestroyBuffer)(g.dev, buf, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, sl, NULL);
    return ok;
}

enum read_kind { READ_FLOAT, READ_UINT, READ_SINT };

/**
 * @brief Uploads four packed texels of the guest format `format` (a 4x4 pitch-linear texture's first row) and checks
 * that a program fetching them reads the channels in expect, which are what the guest's bytes mean.
 */
static void fetch_texels(uint32_t format, uint64_t pool, uint64_t tex, const void *texels, uint32_t bpt,
                         bool exact, enum read_kind kind, const nvn_view *override, void *got, bool *done,
                         bool attachment_only)
{
    *done = false;
    VkImageAspectFlags aspect;
    VkFormat host = nvn_vk_format(format, &aspect);
    CHECK(host != VK_FORMAT_UNDEFINED);
    if (host == VK_FORMAT_UNDEFINED)
        return;
    nvn_probes probes;
    bool have_vk = T_NEED_NVN(&probes);
    if (!have_vk)
        return;
    bool attach = exact;
    if (format == 0x98) {
        VkFormatProperties fp;
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, host, &fp);
        attach &= (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0;
        if (attachment_only && !T_NEED_FEATURE("R5G5B5A1 color attachments", attach))
            return;
    }
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    static replay r;
    memset(&r, 0, sizeof r);
    memset(mem, 0, sizeof mem);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint64_t offset = 0x1000 + tex * 16;
    memset(mem + offset, 0x5a, 4 * 64);
    memcpy(mem + offset, texels, 4 * bpt);
    CHECK(nvn_pool_make(pool, 0, 0x10000, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = format, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 64, .pool = pool, .offset = offset, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_vk_can_image(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    /* Only a format in the guest's own bit order is a render target: an attachment view takes no swizzle. */
    CHECK_EQ(!!(v->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), attach);
    CHECK(nvn_vk_flush(&r));
    if (!attachment_only) {
        VkImageView view = nvn_vk_view(v, VK_IMAGE_VIEW_TYPE_2D, override);
        CHECK(view != NULL);
        const uint32_t *spv = kind == READ_UINT ? fetchrow_u_spv : kind == READ_SINT ? fetchrow_i_spv : fetchrow_spv;
        size_t size = kind == READ_UINT ? sizeof fetchrow_u_spv : kind == READ_SINT ? sizeof fetchrow_i_spv : sizeof fetchrow_spv;
        bool fetched = view && fetch_row_with(spv, size, view, 4, got);
        if (override && view)
            VK(vkDestroyImageView)(g.dev, view, NULL);
        CHECK(fetched);
    }
    if (format >= 0x95 && format <= 0x9c && (format != 0x98 || attachment_only)) {
        /* An attachment clear of logical red must land in the guest's red bits, not its blue bits. */
        const float red[4] = { 1, 0, 0, 1 };
        uint8_t val[16];
        memcpy(val, red, sizeof val);
        CHECK_EQ(nvn_vk_clear_image(&r, v, 0, 0, 1, (VkRect2D){ { 0, 0 }, { 4, 4 } }, val, "test"), RL_OK);
        CHECK(nvn_vk_store_plain(&r, v));
        static const uint32_t want[] = { 0xf800, 0x7c00, 0xfc00, 0xf801, 0x00ff0000, 0xffff0000, 0x00ff0000, 0xffff0000 };
        uint32_t mask = format == 0x96 ? 0x7fff : format == 0x99 || format == 0x9b ? 0xffffff : UINT32_MAX;
        for (uint32_t y = 0; y < 4; y++) {
            const uint8_t *row = mem + offset + y * d.stride;
            for (uint32_t x = 0; x < 4; x++) {
                uint32_t word = 0;
                memcpy(&word, row + x * bpt, bpt);
                CHECK_EQ(word & mask, want[format - 0x95]);
            }
            CHECK_EQ(row[4 * bpt], 0x5a);
        }
    }
    CHECK(nvn_vk_flush(&r));
    *done = true;
}

static void texels_read_as_the_guest_means(uint32_t format, uint64_t pool, uint64_t tex, const void *texels,
                                          uint32_t bpt, bool exact, const float expect[4][4])
{
    float got[4][4];
    bool done;
    fetch_texels(format, pool, tex, texels, bpt, exact, READ_FLOAT, NULL, got, &done, false);
    if (!done)
        return;
    for (uint32_t t = 0; t < 4; t++)
        for (uint32_t ch = 0; ch < 4; ch++) {
            if (fabsf(got[t][ch] - expect[t][ch]) > 2e-3f)
                t_note("format %u texel %u channel %u: read %f, the guest's value is %f\n", format, t, ch,
                        got[t][ch], expect[t][ch]);
            CHECK(fabsf(got[t][ch] - expect[t][ch]) <= 2e-3f);
        }
}

static void texels_read_as_the_guest_integers(uint32_t format, uint64_t pool, uint64_t tex, const void *texels,
                                             uint32_t bpt, enum read_kind kind, const int64_t expect[4][4])
{
    uint32_t got[4][4];
    bool done;
    fetch_texels(format, pool, tex, texels, bpt, bpt != 3 && bpt != 6 && bpt != 12, kind, NULL, got, &done, false);
    if (!done)
        return;
    for (uint32_t t = 0; t < 4; t++)
        for (uint32_t ch = 0; ch < 4; ch++)
            CHECK_EQ(kind == READ_SINT ? (int64_t)(int32_t)got[t][ch] : (int64_t)got[t][ch], expect[t][ch]);
}

/** @brief RGB5A1 (format 59): red in bits 0-4, green 5-9, blue 10-14, alpha 15. */
TEST(nvn_rgb5a1_texels_sample_as_the_guests_red_green_blue_and_alpha)
{
    CHECK_EQ(setenv("RELIFT_NVN_PACKED_RT", "0", 1), 0);
    const uint16_t words[4] = { 5 | 13 << 5 | 26 << 10 | 1 << 15, 31, 31 << 10 | 1 << 15, 31 << 5 };
    const float e[4][4] = { { 5 / 31.f, 13 / 31.f, 26 / 31.f, 1 },
                            { 1, 0, 0, 0 },
                            { 0, 0, 1, 1 },
                            { 0, 1, 0, 0 } };
    texels_read_as_the_guest_means(59, 0x1c0, 0x2c0, words, 2, false, e);
}

/** @brief RGB5 (format 58): the RGB5A1 bits without alpha: the top bit is unused and alpha reads one. */
TEST(nvn_rgb5_texels_sample_as_the_guests_red_green_blue_with_alpha_one)
{
    CHECK_EQ(setenv("RELIFT_NVN_PACKED_RT", "0", 1), 0);
    const uint16_t words[4] = { 5 | 13 << 5 | 26 << 10 | 1 << 15, 31, 31 << 10 | 1 << 15, 31 << 5 };
    const float e[4][4] = { { 5 / 31.f, 13 / 31.f, 26 / 31.f, 1 },
                            { 1, 0, 0, 1 },
                            { 0, 0, 1, 1 },
                            { 0, 1, 0, 1 } };
    texels_read_as_the_guest_means(58, 0x1d0, 0x2d0, words, 2, false, e);
}

/** @brief BGR565 (0x95): blue in bits 0-4, green 5-10, red 11-15, R5G6B5's order: nothing to swap, alpha one. */
TEST(nvn_bgr565_texels_sample_as_the_guests_red_green_blue_with_alpha_one)
{
    const uint16_t words[4] = { 5 | 41 << 5 | 26 << 11, 31, 63 << 5, 31 << 11 };
    const float e[4][4] = { { 26 / 31.f, 41 / 63.f, 5 / 31.f, 1 }, { 0, 0, 1, 1 }, { 0, 1, 0, 1 }, { 1, 0, 0, 1 } };
    texels_read_as_the_guest_means(0x95, 0x1e0, 0x2e0, words, 2, true, e);
}

/** @brief BGR5 (0x96): blue in bits 0-4, green 5-9, red 10-14, bit 15 unused (alpha one). */
TEST(nvn_bgr5_texels_sample_as_the_guests_red_green_blue_with_alpha_one)
{
    const uint16_t words[4] = { 5 | 13 << 5 | 26 << 10 | 1 << 15, 31, 31 << 10 | 1 << 15, 31 << 5 };
    const float e[4][4] = { { 26 / 31.f, 13 / 31.f, 5 / 31.f, 1 }, { 0, 0, 1, 1 }, { 1, 0, 0, 1 }, { 0, 1, 0, 1 } };
    texels_read_as_the_guest_means(0x96, 0x1f0, 0x2f0, words, 2, true, e);
}

/** @brief BGR5A1 (0x97): blue in bits 0-4, green 5-9, red 10-14, alpha bit 15. */
TEST(nvn_bgr5a1_texels_sample_as_the_guests_red_green_blue_and_alpha)
{
    const uint16_t words[4] = { 5 | 13 << 5 | 26 << 10 | 1 << 15, 31, 31 << 10 | 1 << 15, 31 << 5 };
    const float e[4][4] = { { 26 / 31.f, 13 / 31.f, 5 / 31.f, 1 }, { 0, 0, 1, 0 }, { 1, 0, 0, 1 }, { 0, 1, 0, 0 } };
    texels_read_as_the_guest_means(0x97, 0x200, 0x300, words, 2, true, e);
}

/** @brief A1BGR5 (0x98): alpha bit 0, blue 1-5, green 6-10, red 11-15 (R5G5B5A1's order). */
TEST(nvn_a1bgr5_texels_sample_as_the_guests_red_green_blue_and_alpha)
{
    const uint16_t words[4] = { 1 | 5 << 1 | 13 << 6 | 26 << 11, 1 << 1, 31 << 6 | 1, 31 << 11 };
    const float e[4][4] = { { 26 / 31.f, 13 / 31.f, 5 / 31.f, 1 }, { 0, 0, 1 / 31.f, 0 }, { 0, 1, 0, 1 }, { 1, 0, 0, 0 } };
    texels_read_as_the_guest_means(0x98, 0x210, 0x310, words, 2, true, e);
}

TEST(nvn_a1bgr5_attachment_clears_the_guests_red_and_alpha_bits)
{
    const uint16_t pixels[4] = { 0 };
    bool done;
    fetch_texels(0x98, 0x210, 0x310, pixels, 2, true, READ_FLOAT, NULL, NULL, &done, true);
    CHECK(done || t_stopped());
}

/** @brief BGRX8 (0x99): bytes blue, green, red, unused; the unused byte reads as alpha one. */
TEST(nvn_bgrx8_texels_sample_as_the_guests_red_green_blue_with_alpha_one)
{
    const uint8_t b[16] = { 10, 100, 200, 0, 255, 0, 0, 77, 0, 255, 0, 255, 0, 0, 255, 128 };
    const float e[4][4] = { { 200 / 255.f, 100 / 255.f, 10 / 255.f, 1 }, { 0, 0, 1, 1 }, { 0, 1, 0, 1 }, { 1, 0, 0, 1 } };
    texels_read_as_the_guest_means(0x99, 0x220, 0x320, b, 4, true, e);
}

/** @brief BGRA8 (0x9A): bytes blue, green, red, alpha. */
TEST(nvn_bgra8_texels_sample_as_the_guests_red_green_blue_and_alpha)
{
    const uint8_t b[16] = { 10, 100, 200, 51, 255, 0, 0, 77, 0, 255, 0, 255, 0, 0, 255, 128 };
    const float e[4][4] = { { 200 / 255.f, 100 / 255.f, 10 / 255.f, 51 / 255.f },
                            { 0, 0, 1, 77 / 255.f },
                            { 0, 1, 0, 1 },
                            { 1, 0, 0, 128 / 255.f } };
    texels_read_as_the_guest_means(0x9a, 0x230, 0x330, b, 4, true, e);
}

static float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }

/** @brief BGRX8_SRGB (0x9B) and BGRA8_SRGB (0x9C): the colors decode from sRGB, alpha stays linear (X reads one). */
TEST(nvn_bgrx8_and_bgra8_srgb_texels_sample_decoded_in_the_guests_channel_order)
{
    const uint8_t b[16] = { 10, 100, 200, 51, 255, 0, 0, 77, 0, 255, 0, 255, 0, 0, 255, 128 };
    float x[4][4], a[4][4];
    for (int t = 0; t < 4; t++) {
        for (int c = 0; c < 3; c++)
            x[t][c] = a[t][c] = srgb_to_linear(b[t * 4 + 2 - c] / 255.f);
        a[t][3] = b[t * 4 + 3] / 255.f;
        x[t][3] = 1;
    }
    texels_read_as_the_guest_means(0x9b, 0x240, 0x340, b, 4, true, x);
    texels_read_as_the_guest_means(0x9c, 0x250, 0x350, b, 4, true, a);
}

/** @brief Four texels of an RGBX format: junk in X (distinct per texel) must read as one. */
TEST(nvn_rgbx8_unorm_snorm_and_srgb_sample_with_alpha_one)
{
    const uint8_t u[16] = { 10, 100, 200, 0, 255, 0, 0, 77, 0, 255, 0, 255, 0, 0, 255, 128 };
    const int8_t sn[16] = { 64, -127, -64, -5, 127, 0, 0, 3, 0, 127, 0, -128, 0, 0, 127, 9 };
    float eu[4][4], es[4][4], ee[4][4];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 3; c++) {
            eu[t][c] = u[t * 4 + c] / 255.f;
            ee[t][c] = srgb_to_linear(u[t * 4 + c] / 255.f);
            es[t][c] = fmaxf(sn[t * 4 + c] / 127.f, -1.f);
        }
    for (int t = 0; t < 4; t++)
        eu[t][3] = es[t][3] = ee[t][3] = 1;
    texels_read_as_the_guest_means(0x6d, 0x260, 0x360, u, 4, true, eu);
    texels_read_as_the_guest_means(0x6e, 0x270, 0x370, sn, 4, true, es);
    texels_read_as_the_guest_means(0x37, 0x280, 0x380, u, 4, true, ee);
}

/** @brief RGBX16F, RGBX16 and RGBX16SN: three channels and an unused fourth read as alpha one. */
TEST(nvn_rgbx16_float_unorm_and_snorm_sample_with_alpha_one)
{
    const uint16_t h[16] = { 0x3800, 0xb400, 0x4000, 0x7c00, 0x3c00, 0, 0x4400, 0x1234, 0, 0x3555, 0xbc00, 0xffff, 0x2e66, 0x3a00, 0, 5 };
    const uint16_t un[16] = { 0x4000, 0x8000, 0xffff, 0x1111, 0, 0xffff, 0x2000, 0, 0xc000, 0, 0x1000, 0xffff, 1, 2, 3, 4 };
    const int16_t sn[16] = { 16384, -32767, -16384, 99, 32767, 0, -32768, 1, 0, 8192, -8192, -1, 1, -1, 0, 7 };
    const float f[12] = { 0.5f, -0.25f, 2.f, 1.f, 0.f, 4.f, 0.f, 0.333251953f, -1.f, 0.0999755859f, 0.75f, 0.f };
    float eh[4][4], eu[4][4], es[4][4];
    for (int t = 0; t < 4; t++) {
        for (int c = 0; c < 3; c++) {
            eh[t][c] = f[t * 3 + c];
            eu[t][c] = un[t * 4 + c] / 65535.f;
            es[t][c] = fmaxf(sn[t * 4 + c] / 32767.f, -1.f);
        }
        eh[t][3] = eu[t][3] = es[t][3] = 1;
    }
    texels_read_as_the_guest_means(0x71, 0x290, 0x390, h, 8, true, eh);
    texels_read_as_the_guest_means(0x72, 0x2a0, 0x3a0, un, 8, true, eu);
    texels_read_as_the_guest_means(0x73, 0x2b0, 0x3b0, sn, 8, true, es);
}

/** @brief RGBX32F: three float channels, the fourth word is junk. */
TEST(nvn_rgbx32f_samples_with_alpha_one)
{
    const float v[16] = { 1.5f, -2.f, 1e5f, 99.f, 0.f, 3.25f, -0.5f, -4.f, 7.f, 8.f, 9.f, 100.f, -1.f, 0.125f, 65536.f, 0.f };
    float e[4][4];
    for (int t = 0; t < 4; t++) {
        for (int c = 0; c < 3; c++)
            e[t][c] = v[t * 4 + c];
        e[t][3] = 1;
    }
    texels_read_as_the_guest_means(0x76, 0x2c0, 0x3c0, v, 16, true, e);
}

/** @brief The unsigned and signed integer RGBX formats: three channels, the fourth reads as integer one. */
TEST(nvn_rgbx_integer_formats_sample_with_alpha_one)
{
    const uint8_t u8[16] = { 10, 200, 255, 0, 1, 2, 3, 77, 0, 0, 0, 255, 128, 64, 32, 16 };
    const int8_t i8[16] = { -128, 127, -1, 5, 1, -2, 3, 77, 0, 0, 0, -7, 100, -100, 50, -50 };
    const uint16_t u16[16] = { 1000, 65535, 0, 9, 7, 8, 9, 10, 300, 400, 500, 600, 1, 2, 3, 4 };
    const int16_t i16[16] = { -32768, 32767, -1, 9, 7, -8, 9, 10, 300, -400, 500, -600, 1, 2, 3, 4 };
    const uint32_t u32[16] = { 4000000000u, 1, 0, 9, 7, 8, 9, 10, 300, 400, 500, 600, 1, 2, 3, 4 };
    const int32_t i32[16] = { -2000000000, 2000000000, -1, 9, 7, -8, 9, 10, 300, -400, 500, -600, 1, 2, 3, 4 };
    int64_t e[6][4][4];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 4; c++) {
            e[0][t][c] = c < 3 ? u8[t * 4 + c] : 1;
            e[1][t][c] = c < 3 ? i8[t * 4 + c] : 1;
            e[2][t][c] = c < 3 ? u16[t * 4 + c] : 1;
            e[3][t][c] = c < 3 ? i16[t * 4 + c] : 1;
            e[4][t][c] = c < 3 ? u32[t * 4 + c] : 1;
            e[5][t][c] = c < 3 ? i32[t * 4 + c] : 1;
        }
    texels_read_as_the_guest_integers(0x6f, 0x2d0, 0x3d0, u8, 4, READ_UINT, e[0]);
    texels_read_as_the_guest_integers(0x70, 0x2e0, 0x3e0, i8, 4, READ_SINT, e[1]);
    texels_read_as_the_guest_integers(0x74, 0x2f0, 0x3f0, u16, 8, READ_UINT, e[2]);
    texels_read_as_the_guest_integers(0x75, 0x300, 0x400, i16, 8, READ_SINT, e[3]);
    texels_read_as_the_guest_integers(0x77, 0x310, 0x410, u32, 16, READ_UINT, e[4]);
    texels_read_as_the_guest_integers(0x78, 0x320, 0x420, i32, 16, READ_SINT, e[5]);
}

/** @brief RGB8 (0x19-0x1C): three bytes a texel, no alpha. A host without 24-bit images holds four channels (alpha one). */
TEST(nvn_rgb8_texels_sample_as_red_green_blue_with_alpha_one)
{
    const uint8_t u[12] = { 10, 100, 200, 255, 0, 7, 0, 255, 33, 128, 64, 1 };
    const int8_t sn[12] = { 64, -127, -64, 127, 0, -128, 0, 127, 1, -1, 9, -9 };
    float eu[4][4], es[4][4];
    int64_t ei[4][4], es_i[4][4];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 4; c++) {
            eu[t][c] = c < 3 ? u[t * 3 + c] / 255.f : 1;
            es[t][c] = c < 3 ? fmaxf(sn[t * 3 + c] / 127.f, -1.f) : 1;
            ei[t][c] = c < 3 ? u[t * 3 + c] : 1;
            es_i[t][c] = c < 3 ? sn[t * 3 + c] : 1;
        }
    texels_read_as_the_guest_means(0x19, 0x360, 0x460, u, 3, false, eu);
    texels_read_as_the_guest_means(0x1a, 0x370, 0x470, sn, 3, false, es);
    texels_read_as_the_guest_integers(0x1b, 0x380, 0x480, u, 3, READ_UINT, ei);
    texels_read_as_the_guest_integers(0x1c, 0x390, 0x490, sn, 3, READ_SINT, es_i);
}

/** @brief RGB16 (0x1D-0x21): six bytes a texel. */
TEST(nvn_rgb16_texels_sample_as_red_green_blue_with_alpha_one)
{
    const uint16_t h[12] = { 0x3800, 0xb400, 0x4000, 0x3c00, 0, 0x4400, 0, 0x3555, 0xbc00, 0x2e66, 0x3a00, 0 };
    const uint16_t un[12] = { 0x4000, 0x8000, 0xffff, 0x1111, 0, 0xffff, 0x2000, 0, 0xc000, 1, 2, 3 };
    const int16_t sn[12] = { 16384, -32767, -16384, 32767, 0, -32768, 0, 8192, -8192, 1, -1, 0 };
    const float f[12] = { 0.5f, -0.25f, 2.f, 1.f, 0.f, 4.f, 0.f, 0.333251953f, -1.f, 0.0999755859f, 0.75f, 0.f };
    float eh[4][4], eu[4][4], es[4][4];
    int64_t ui[4][4], si[4][4];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 4; c++) {
            eh[t][c] = c < 3 ? f[t * 3 + c] : 1;
            eu[t][c] = c < 3 ? un[t * 3 + c] / 65535.f : 1;
            es[t][c] = c < 3 ? fmaxf(sn[t * 3 + c] / 32767.f, -1.f) : 1;
            ui[t][c] = c < 3 ? un[t * 3 + c] : 1;
            si[t][c] = c < 3 ? sn[t * 3 + c] : 1;
        }
    texels_read_as_the_guest_means(0x1d, 0x3a0, 0x4a0, h, 6, false, eh);
    texels_read_as_the_guest_means(0x1e, 0x3b0, 0x4b0, un, 6, false, eu);
    texels_read_as_the_guest_means(0x1f, 0x3c0, 0x4c0, sn, 6, false, es);
    texels_read_as_the_guest_integers(0x20, 0x3d0, 0x4d0, un, 6, READ_UINT, ui);
    texels_read_as_the_guest_integers(0x21, 0x3e0, 0x4e0, sn, 6, READ_SINT, si);
}

/** @brief RGB32 (0x22-0x24): twelve bytes a texel. */
TEST(nvn_rgb32_texels_sample_as_red_green_blue_with_alpha_one)
{
    const float v[12] = { 1.5f, -2.f, 1e5f, 0.f, 3.25f, -0.5f, 7.f, 8.f, 9.f, -1.f, 0.125f, 65536.f };
    const uint32_t u[12] = { 4000000000u, 1, 0, 7, 8, 9, 300, 400, 500, 1, 2, 3 };
    const int32_t s[12] = { -2000000000, 2000000000, -1, 7, -8, 9, 300, -400, 500, 1, 2, -3 };
    float ef[4][4];
    int64_t eu[4][4], es[4][4];
    for (int t = 0; t < 4; t++)
        for (int c = 0; c < 4; c++) {
            ef[t][c] = c < 3 ? v[t * 3 + c] : 1;
            eu[t][c] = c < 3 ? u[t * 3 + c] : 1;
            es[t][c] = c < 3 ? s[t * 3 + c] : 1;
        }
    texels_read_as_the_guest_means(0x22, 0x3f0, 0x4f0, v, 12, false, ef);
    texels_read_as_the_guest_integers(0x23, 0x400, 0x500, u, 12, READ_UINT, eu);
    texels_read_as_the_guest_integers(0x24, 0x410, 0x510, s, 12, READ_SINT, es);
}

/** @brief GLSL variant of fetchrow.comp: fetch at ivec2(gl_WorkGroupID.x % 3, gl_WorkGroupID.x / 3). */
static const uint32_t rgb3_grid_spv[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000029, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00000015, 0x0000001b,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00040047, 0x0000000b,
    0x0000000b, 0x0000001a, 0x00040047, 0x00000012, 0x00000006, 0x00000010, 0x00030047, 0x00000013,
    0x00000002, 0x00050048, 0x00000013, 0x00000000, 0x00000023, 0x00000000, 0x00040047, 0x00000015,
    0x00000021, 0x00000001, 0x00040047, 0x00000015, 0x00000022, 0x00000000, 0x00040047, 0x0000001b,
    0x00000021, 0x00000000, 0x00040047, 0x0000001b, 0x00000022, 0x00000000, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x00040017,
    0x00000009, 0x00000006, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b,
    0x0000000a, 0x0000000b, 0x00000001, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000, 0x00040020,
    0x0000000d, 0x00000001, 0x00000006, 0x00030016, 0x00000010, 0x00000020, 0x00040017, 0x00000011,
    0x00000010, 0x00000004, 0x0003001d, 0x00000012, 0x00000011, 0x0003001e, 0x00000013, 0x00000012,
    0x00040020, 0x00000014, 0x0000000c, 0x00000013, 0x0004003b, 0x00000014, 0x00000015, 0x0000000c,
    0x00040015, 0x00000016, 0x00000020, 0x00000001, 0x0004002b, 0x00000016, 0x00000017, 0x00000000,
    0x00090019, 0x00000019, 0x00000010, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000000, 0x00040020, 0x0000001a, 0x00000000, 0x00000019, 0x0004003b, 0x0000001a, 0x0000001b,
    0x00000000, 0x0004002b, 0x00000006, 0x0000001e, 0x00000003, 0x00040017, 0x00000024, 0x00000016,
    0x00000002, 0x00040020, 0x00000027, 0x0000000c, 0x00000011, 0x00050036, 0x00000002, 0x00000004,
    0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x0000000d, 0x0000000e, 0x0000000b,
    0x0000000c, 0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x0004003d, 0x00000019, 0x0000001c,
    0x0000001b, 0x00050089, 0x00000006, 0x0000001f, 0x0000000f, 0x0000001e, 0x0004007c, 0x00000016,
    0x00000020, 0x0000001f, 0x00050086, 0x00000006, 0x00000022, 0x0000000f, 0x0000001e, 0x0004007c,
    0x00000016, 0x00000023, 0x00000022, 0x00050050, 0x00000024, 0x00000025, 0x00000020, 0x00000023,
    0x0007005f, 0x00000011, 0x00000026, 0x0000001c, 0x00000025, 0x00000002, 0x00000017, 0x00060041,
    0x00000027, 0x00000028, 0x00000015, 0x00000017, 0x0000000f, 0x0003003e, 0x00000028, 0x00000026,
    0x000100fd, 0x00010038,
};

static void odd_rgb_rows(uint32_t format, uint32_t component_bytes)
{
    VkImageAspectFlags aspect;
    CHECK(nvn_vk_format(format, &aspect) != VK_FORMAT_UNDEFINED);
    uint32_t texel_bytes = 3 * component_bytes;
    nvn_probes probes;
    CHECK(nvn_vk_probes(&probes));
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    static replay r;
    nvn_gfx st = { 0 };
    memset(&r, 0, sizeof r);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint32_t pitch = 64, offset = 0x4000;
    uint64_t pool = 0x600 + format, tex = pool + 0x100;
    memset(mem, 0x5a, sizeof mem);
    float want[6][4];
    for (uint32_t y = 0; y < 2; y++) {
        for (uint32_t x = 0; x < 3; x++) {
            uint32_t i = y * 3 + x;
            for (uint32_t k = 0; k < 3; k++) {
                uint32_t u = (i * 37 + k * 29 + 7) & 255;
                float f = component_bytes == 4 ? ((int32_t)u - 120) * 0.125f : u / 255.f;
                uint32_t raw = component_bytes == 1 ? u : u * 257;
                if (component_bytes == 4)
                    memcpy(&raw, &f, sizeof raw);
                memcpy(mem + offset + y * pitch + x * texel_bytes + k * component_bytes, &raw, component_bytes);
                want[i][k] = f;
            }
            want[i][3] = 1;
        }
    }
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = format, .width = 3, .height = 2, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = pitch, .pool = pool, .offset = offset, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    CHECK_EQ(v->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT), 0);
    CHECK(nvn_vk_flush(&r));
    VkImageView view = nvn_vk_view(v, VK_IMAGE_VIEW_TYPE_2D, NULL);
    float got[6][4];
    CHECK(view && fetch_row_with(rgb3_grid_spv, sizeof rgb3_grid_spv, view, 6, got));
    for (uint32_t i = 0; i < 6; i++)
        for (uint32_t k = 0; k < 4; k++)
            CHECK(fabsf(got[i][k] - want[i][k]) <= 1e-5f);

    /* A transfer writes a different RGB and non-one host alpha. Guest writeback must discard only alpha. */
    CHECK(nvn_vk_begin(&r));
    const VkClearColorValue clear = { .float32 = { 1, 0, 0.2f, 0.75f } };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    CHECK(nvn_vk_store_plain(&r, v));
    uint32_t rgb[3] = { component_bytes == 1 ? 255 : 65535, 0, component_bytes == 1 ? 51 : 13107 };
    if (component_bytes == 4)
        memcpy(rgb, clear.float32, sizeof rgb);
    CHECK_EQ(mem[offset - 1], 0x5a);
    for (uint32_t y = 0; y < 2; y++) {
        const uint8_t *row = mem + offset + y * pitch;
        for (uint32_t x = 0; x < 3; x++)
            for (uint32_t k = 0; k < 3; k++)
                CHECK_EQ(memcmp(row + x * texel_bytes + k * component_bytes, &rgb[k], component_bytes), 0);
        for (uint32_t pad = 3 * texel_bytes; pad < pitch; pad++)
            CHECK_EQ(row[pad], 0x5a);
    }
    CHECK_EQ(mem[offset + 2 * pitch], 0x5a);
    d.target = NVN_TARGET_BUFFER;
    CHECK(!nvn_vk_can_image(&d));
}

TEST(nvn_rgb3_odd_rgb8_rows_have_exact_guest_writeback) { odd_rgb_rows(0x19, 1); }
TEST(nvn_rgb3_odd_rgb16_rows_have_exact_guest_writeback) { odd_rgb_rows(0x1e, 2); }
TEST(nvn_rgb3_odd_rgb32_rows_have_exact_guest_writeback) { odd_rgb_rows(0x22, 4); }

TEST(nvn_rgba4_samples_asymmetric_nibbles_and_composes_the_guest_view)
{
    CHECK_EQ(setenv("RELIFT_NVN_PACKED_RT", "0", 1), 0);
    const uint16_t words[4] = { 3 | 6 << 4 | 9 << 8 | 12 << 12, 15 | 7 << 8 | 1 << 12, 15 << 12, 15 << 4 };
    const float expect[4][4] = { { 3 / 15.f, 6 / 15.f, 9 / 15.f, 12 / 15.f }, { 1, 0, 7 / 15.f, 1 / 15.f },
                                 { 0, 0, 0, 1 }, { 0, 1, 0, 0 } };
    texels_read_as_the_guest_means(57, 0x1b0, 0x2b0, words, 2, false, expect);
    const nvn_view rrr1 = { .has_swizzle = true, .swizzle = { 2, 2, 2, 1 } };
    float got[4][4];
    bool done;
    fetch_texels(57, 0x1c0, 0x2c0, words, 2, false, READ_FLOAT, &rrr1, got, &done, false);
    CHECK(done);
    for (uint32_t i = 0; i < 4; i++) {
        CHECK_EQ(got[i][3], 1);
        for (uint32_t k = 0; k < 3; k++)
            CHECK(fabsf(got[i][k] - expect[i][0]) <= 1e-3f);
    }
}
static void rgb5_sample_view(uint32_t fmt, const float alpha[4])
{
    CHECK_EQ(setenv("RELIFT_NVN_PACKED_RT", "0", 1), 0);
    const uint16_t words[4] = { 5 | 13 << 5 | 26 << 10, 31 | 1 << 15, 31 << 10, 31 << 5 | 1 << 15 };
    const nvn_view view = { .has_swizzle = true, .swizzle = { 5, 4, 2, 0 } };
    const float r[4] = { 5 / 31.f, 1, 0, 0 }, b[4] = { 26 / 31.f, 0, 1, 0 };
    float got[4][4];
    bool done;
    fetch_texels(fmt, 0x1c0, 0x2c0, words, 2, false, READ_FLOAT, &view, got, &done, false);
    if (!done)
        return;
    for (unsigned i = 0; i < 4; ++i) {
        CHECK_EQ(got[i][0], alpha[i]);
        CHECK(fabsf(got[i][1] - b[i]) <= 1e-3f);
        CHECK(fabsf(got[i][2] - r[i]) <= 1e-3f);
        CHECK_EQ(got[i][3], 0);
    }
}

TEST(nvn_rgb5_view_swizzles_unused_alpha_as_one) { rgb5_sample_view(58, (const float[]){ 1, 1, 1, 1 }); }
TEST(nvn_rgb5a1_view_swizzles_packed_alpha) { rgb5_sample_view(59, (const float[]){ 0, 1, 0, 1 }); }

/** @brief GLSL, by `glslc --target-env=vulkan1.3 -O`: fullscreen triangle from gl_VertexIndex. */
static const uint32_t packed_draw_vert[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000028, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x0000001a, 0x00030047,
    0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048,
    0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b,
    0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x0000001a,
    0x0000000b, 0x0000002a, 0x00030047, 0x0000001d, 0x00000018, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009,
    0x00000001, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007,
    0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b,
    0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b,
    0x0000000e, 0x0000000f, 0x00000000, 0x00040017, 0x00000010, 0x00000006, 0x00000002, 0x0004002b,
    0x00000008, 0x00000011, 0x00000003, 0x0004001c, 0x00000012, 0x00000010, 0x00000011, 0x0004002b,
    0x00000006, 0x00000013, 0xbf800000, 0x0005002c, 0x00000010, 0x00000014, 0x00000013, 0x00000013,
    0x0004002b, 0x00000006, 0x00000015, 0x40400000, 0x0005002c, 0x00000010, 0x00000016, 0x00000015,
    0x00000013, 0x0005002c, 0x00000010, 0x00000017, 0x00000013, 0x00000015, 0x0006002c, 0x00000012,
    0x00000018, 0x00000014, 0x00000016, 0x00000017, 0x00040020, 0x00000019, 0x00000001, 0x0000000e,
    0x0004003b, 0x00000019, 0x0000001a, 0x00000001, 0x00040020, 0x0000001c, 0x00000007, 0x00000012,
    0x00040020, 0x0000001e, 0x00000007, 0x00000010, 0x0004002b, 0x00000006, 0x00000021, 0x00000000,
    0x0004002b, 0x00000006, 0x00000022, 0x3f800000, 0x00040020, 0x00000026, 0x00000003, 0x00000007,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0005003b,
    0x0000001c, 0x0000001d, 0x00000007, 0x00000018, 0x0004003d, 0x0000000e, 0x0000001b, 0x0000001a,
    0x00050041, 0x0000001e, 0x0000001f, 0x0000001d, 0x0000001b, 0x0004003d, 0x00000010, 0x00000020,
    0x0000001f, 0x00050051, 0x00000006, 0x00000023, 0x00000020, 0x00000000, 0x00050051, 0x00000006,
    0x00000024, 0x00000020, 0x00000001, 0x00070050, 0x00000007, 0x00000025, 0x00000023, 0x00000024,
    0x00000021, 0x00000022, 0x00050041, 0x00000026, 0x00000027, 0x0000000d, 0x0000000f, 0x0003003e,
    0x00000027, 0x00000025, 0x000100fd, 0x00010038,
};

/** @brief GLSL, by `glslc --target-env=vulkan1.3 -O`: write the vec4 fragment push constant. */
static const uint32_t packed_draw_frag[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000012, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000c, 0x00030010,
    0x00000004, 0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00030047, 0x0000000a,
    0x00000002, 0x00050048, 0x0000000a, 0x00000000, 0x00000023, 0x00000000, 0x00020013, 0x00000002,
    0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007,
    0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008,
    0x00000009, 0x00000003, 0x0003001e, 0x0000000a, 0x00000007, 0x00040020, 0x0000000b, 0x00000009,
    0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c, 0x00000009, 0x00040015, 0x0000000d, 0x00000020,
    0x00000001, 0x0004002b, 0x0000000d, 0x0000000e, 0x00000000, 0x00040020, 0x0000000f, 0x00000009,
    0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00050041, 0x0000000f, 0x00000010, 0x0000000c, 0x0000000e, 0x0004003d, 0x00000007, 0x00000011,
    0x00000010, 0x0003003e, 0x00000009, 0x00000011, 0x000100fd, 0x00010038,
};

/* A1B5G5R5 is not named in the generated Vulkan header. */
static const VkFormat exact_rgb5 = (VkFormat)1000470000;

static VkResult packed_attachment_support(bool rgba4, VkFormat format, bool *supported)
{
    *supported = false;
    VkFormatProperties props;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, format, &props);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    if ((props.optimalTilingFeatures & need) != need)
        return VK_SUCCESS;
    uint32_t count = 0;
    VkResult status = VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &count, NULL);
    if (status != VK_SUCCESS || !count)
        return status;
    VkExtensionProperties *exts = malloc(count * sizeof *exts);
    if (!exts)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    bool found = false;
    status = VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &count, exts);
    if (status == VK_SUCCESS)
        for (uint32_t i = 0; i < count; i++)
            if (strcmp(exts[i].extensionName, rgba4 ? "VK_EXT_4444_formats" : "VK_KHR_maintenance5") == 0)
                found = true;
    free(exts);
    if (status != VK_SUCCESS || !found)
        return status;
    struct {
        VkStructureType sType;
        void *pNext;
        VkBool32 feature[2];
    } feat = { .sType = rgba4 ? (VkStructureType)1000340000 : (VkStructureType)1000470000 };
    VkPhysicalDeviceFeatures2 f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feat };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &f);
    *supported = feat.feature[rgba4 ? 1 : 0];
    return VK_SUCCESS;
}

bool nvn_test_draw_color(replay *r, vimg *v, const float color[4], const VkViewport *viewport)
{
    VkShaderModule shaders[2] = { NULL, NULL };
    VkPipelineLayout layout = NULL;
    VkPipeline pipe = NULL;
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = sizeof packed_draw_vert, .pCode = packed_draw_vert };
    bool ok = VK(vkCreateShaderModule)(g.dev, &info, NULL, &shaders[0]) == VK_SUCCESS;
    info.codeSize = sizeof packed_draw_frag;
    info.pCode = packed_draw_frag;
    ok = ok && VK(vkCreateShaderModule)(g.dev, &info, NULL, &shaders[1]) == VK_SUCCESS;
    VkPushConstantRange push = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(float) };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    ok = ok && VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout) == VK_SUCCESS;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = shaders[0], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = shaders[1], .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = viewport ? *viewport : (VkViewport){ 0, 0, 4, 4, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { v->d.width, v->d.height } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &v->format };
    VkGraphicsPipelineCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = stages, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vps,
                                        .pRasterizationState = &rs, .pMultisampleState = &ms,
                                        .pColorBlendState = &bs, .layout = layout };
    ok = ok && VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &pi, NULL, &pipe) == VK_SUCCESS && nvn_vk_begin(r);
    if (ok) {
        VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                                  .imageView = v->view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                                  .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                                  .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        VkRenderingInfo render = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = sc, .layerCount = 1,
                                    .colorAttachmentCount = 1, .pColorAttachments = &attachment };
        nvn_vk_barrier(g.cb);
        if (viewport) {
            if (!nvn_vk_begin_rendering(r, &sc)) {
                ok = false;
                goto done;
            }
        } else {
            VK(vkCmdBeginRendering)(g.cb, &render);
        }
        VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VK(vkCmdPushConstants)(g.cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(float), color);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        if (viewport) {
            nvn_vk_pass_drew(NULL, NULL, 3);
            nvn_vk_end_rendering();
        } else {
            VK(vkCmdEndRendering)(g.cb);
            nvn_vk_barrier(g.cb);
            nvn_vk_written(v);
        }
        ok = nvn_vk_flush(r) && VK(vkQueueWaitIdle)(g.queue) == VK_SUCCESS;
    }
done:
    if (pipe)
        VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    if (layout)
        VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
    for (uint32_t i = 0; i < 2; i++)
        if (shaders[i])
            VK(vkDestroyShaderModule)(g.dev, shaders[i], NULL);
    return ok;
}

static void packed_attachment_round_trip(uint32_t format, bool restricted)
{
    CHECK_EQ(setenv("RELIFT_NVN_PACKED_RT", restricted ? "0" : "1", 1), 0);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    bool rgba4 = format == 57;
    VkFormat native = rgba4 ? VK_FORMAT_A4B4G4R4_UNORM_PACK16 : exact_rgb5;
    bool exact = false;
    if (!restricted)
        CHECK_EQ(packed_attachment_support(rgba4, native, &exact), VK_SUCCESS);
    t_note("packed format %u: %s attachment path\n", format, exact ? "exact" : "no");
    VkImageAspectFlags aspect;
    CHECK_EQ(nvn_vk_format(format, &aspect), exact ? native : rgba4 ? VK_FORMAT_R4G4B4A4_UNORM_PACK16
                                                                  : VK_FORMAT_A1R5G5B5_UNORM_PACK16);
    static rl_ctx c;
    static uint8_t mem[0x10000];
    nvn_test_guest_memory(mem, sizeof mem);
    static replay r;
    nvn_gfx st = { 0 };
    memset(&r, 0, sizeof r);
    memset(mem, 0, sizeof mem);
    r.c = &c;
    r.mem = mem;
    r.st = &st;
    uint64_t pool = 0x900 + format, tex = pool + 0x100;
    CHECK(nvn_pool_make(pool, 0, sizeof mem, 0x2a1));
    uint64_t offset = 0x4000 + (format - 57) * 1024;
    nvn_tex_desc d = { .target = 1, .format = format, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                      .stride = 32, .pool = pool, .offset = offset, .swizzle = { 2, 3, 4, 5 } };
    const float color[4] = { rgba4 ? 3 / 15.f : 5 / 31.f, rgba4 ? 6 / 15.f : 13 / 31.f,
                             rgba4 ? 9 / 15.f : 26 / 31.f, rgba4 ? 12 / 15.f : format == 59 ? 1.f : 0.f };
    uint16_t word = rgba4 ? 0xc963 : (5 | 13 << 5 | 26 << 10 | (format == 59 ? 1 << 15 : 0));
    if (!exact) {
        for (uint32_t x = 0; x < 4; x++)
            memcpy(mem + offset + 2 * x, &word, 2);
    }
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    CHECK_EQ(!!(v->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), exact);
    CHECK(nvn_vk_flush(&r));
    if (exact) {
        CHECK(nvn_test_draw_color(&r, v, color, NULL));
        CHECK(nvn_vk_store_plain(&r, v));
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++) {
                uint16_t got;
                memcpy(&got, mem + offset + y * d.stride + 2 * x, 2);
                CHECK_EQ(got & (format == 58 ? 0x7fff : 0xffff), word);
            }
    }
    VkImageView sampled = nvn_vk_view(v, VK_IMAGE_VIEW_TYPE_2D, NULL);
    float got[4][4];
    CHECK(sampled && fetch_row_with(fetchrow_spv, sizeof fetchrow_spv, sampled, 4, got));
    for (uint32_t x = 0; x < 4; x++)
        for (uint32_t k = 0; k < 4; k++)
            CHECK(fabsf(got[x][k] - (format == 58 && k == 3 ? 1 : color[k])) <= 1e-3f);
}

TEST(nvn_packed16_draw_rgba4_preserves_guest_bits) { packed_attachment_round_trip(57, false); }
TEST(nvn_packed16_draw_rgb5_preserves_guest_bits) { packed_attachment_round_trip(58, false); }
TEST(nvn_packed16_draw_rgb5a1_preserves_guest_bits) { packed_attachment_round_trip(59, false); }
TEST(nvn_packed16_draw_restricted_formats_only_sample)
{
    packed_attachment_round_trip(57, true);
    packed_attachment_round_trip(58, true);
    packed_attachment_round_trip(59, true);
}
