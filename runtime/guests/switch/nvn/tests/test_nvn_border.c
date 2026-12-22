/** @file test_nvn_border.c
 * @brief Custom sampler borders through the guest getters and a real sampling dispatch.
 */
#include "hos.h"
#include "nvn_vk.h"
#include "runner.h"
#include <relift/settings.h>

#include <string.h>

/* glslc -O --target-env=vulkan1.2
#version 460
layout(local_size_x=1) in;
layout(set=0,binding=0) uniform sampler smp[4399];
layout(set=0,binding=2) uniform texture2D tex[8];
layout(set=0,binding=22) uniform utexture2D iu[8];
layout(set=1,binding=0) writeonly buffer Out { uint a,b,c,d; } o;
void main(){
 o.a=packUnorm4x8(textureLod(sampler2D(tex[5],smp[300]),vec2(0,0.5),0.0));
 o.b=textureLod(usampler2D(iu[6],smp[4398]),vec2(-1,0.5),0.0).r;
 o.c=uint(textureLod(sampler2DShadow(tex[7],smp[301]),vec3(-1,0.5,0.25),0.0));
 o.d=uint(textureLod(sampler2DShadow(tex[7],smp[301]),vec3(-1,0.5,0.75),0.0));
}
 */
static const uint32_t border_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x0000005f, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0009000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00000011, 0x0000001a,
    0x0000002e, 0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047,
    0x00000007, 0x00000002, 0x00040048, 0x00000007, 0x00000000, 0x00000019, 0x00050048, 0x00000007,
    0x00000000, 0x00000023, 0x00000000, 0x00040048, 0x00000007, 0x00000001, 0x00000019, 0x00050048,
    0x00000007, 0x00000001, 0x00000023, 0x00000004, 0x00040048, 0x00000007, 0x00000002, 0x00000019,
    0x00050048, 0x00000007, 0x00000002, 0x00000023, 0x00000008, 0x00040048, 0x00000007, 0x00000003,
    0x00000019, 0x00050048, 0x00000007, 0x00000003, 0x00000023, 0x0000000c, 0x00030047, 0x00000009,
    0x00000019, 0x00040047, 0x00000009, 0x00000021, 0x00000000, 0x00040047, 0x00000009, 0x00000022,
    0x00000001, 0x00040047, 0x00000011, 0x00000021, 0x00000002, 0x00040047, 0x00000011, 0x00000022,
    0x00000000, 0x00040047, 0x0000001a, 0x00000021, 0x00000000, 0x00040047, 0x0000001a, 0x00000022,
    0x00000000, 0x00040047, 0x0000002e, 0x00000021, 0x00000016, 0x00040047, 0x0000002e, 0x00000022,
    0x00000000, 0x00040047, 0x0000005e, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000000, 0x0006001e, 0x00000007,
    0x00000006, 0x00000006, 0x00000006, 0x00000006, 0x00040020, 0x00000008, 0x0000000c, 0x00000007,
    0x0004003b, 0x00000008, 0x00000009, 0x0000000c, 0x00040015, 0x0000000a, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000a, 0x0000000b, 0x00000000, 0x00030016, 0x0000000c, 0x00000020, 0x00090019,
    0x0000000d, 0x0000000c, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
    0x0004002b, 0x00000006, 0x0000000e, 0x00000008, 0x0004001c, 0x0000000f, 0x0000000d, 0x0000000e,
    0x00040020, 0x00000010, 0x00000000, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000000,
    0x0004002b, 0x0000000a, 0x00000012, 0x00000005, 0x00040020, 0x00000013, 0x00000000, 0x0000000d,
    0x0002001a, 0x00000016, 0x0004002b, 0x00000006, 0x00000017, 0x0000112f, 0x0004001c, 0x00000018,
    0x00000016, 0x00000017, 0x00040020, 0x00000019, 0x00000000, 0x00000018, 0x0004003b, 0x00000019,
    0x0000001a, 0x00000000, 0x0004002b, 0x0000000a, 0x0000001b, 0x0000012c, 0x00040020, 0x0000001c,
    0x00000000, 0x00000016, 0x0003001b, 0x0000001f, 0x0000000d, 0x00040017, 0x00000021, 0x0000000c,
    0x00000002, 0x0004002b, 0x0000000c, 0x00000022, 0x00000000, 0x0004002b, 0x0000000c, 0x00000023,
    0x3f000000, 0x0005002c, 0x00000021, 0x00000024, 0x00000022, 0x00000023, 0x00040017, 0x00000025,
    0x0000000c, 0x00000004, 0x00040020, 0x00000028, 0x0000000c, 0x00000006, 0x0004002b, 0x0000000a,
    0x0000002a, 0x00000001, 0x00090019, 0x0000002b, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x0004001c, 0x0000002c, 0x0000002b, 0x0000000e, 0x00040020,
    0x0000002d, 0x00000000, 0x0000002c, 0x0004003b, 0x0000002d, 0x0000002e, 0x00000000, 0x0004002b,
    0x0000000a, 0x0000002f, 0x00000006, 0x00040020, 0x00000030, 0x00000000, 0x0000002b, 0x0004002b,
    0x0000000a, 0x00000033, 0x0000112e, 0x0003001b, 0x00000036, 0x0000002b, 0x0004002b, 0x0000000c,
    0x00000038, 0xbf800000, 0x0005002c, 0x00000021, 0x00000039, 0x00000038, 0x00000023, 0x00040017,
    0x0000003a, 0x00000006, 0x00000004, 0x0004002b, 0x0000000a, 0x0000003f, 0x00000002, 0x0004002b,
    0x0000000a, 0x00000040, 0x00000007, 0x0004002b, 0x0000000a, 0x00000043, 0x0000012d, 0x00090019,
    0x00000046, 0x0000000c, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
    0x0003001b, 0x00000047, 0x00000046, 0x00040017, 0x00000049, 0x0000000c, 0x00000003, 0x0004002b,
    0x0000000c, 0x0000004a, 0x3e800000, 0x0006002c, 0x00000049, 0x0000004b, 0x00000038, 0x00000023,
    0x0000004a, 0x0004002b, 0x0000000a, 0x00000050, 0x00000003, 0x0004002b, 0x0000000c, 0x00000056,
    0x3f400000, 0x0006002c, 0x00000049, 0x00000057, 0x00000038, 0x00000023, 0x00000056, 0x00040017,
    0x0000005c, 0x00000006, 0x00000003, 0x0004002b, 0x00000006, 0x0000005d, 0x00000001, 0x0006002c,
    0x0000005c, 0x0000005e, 0x0000005d, 0x0000005d, 0x0000005d, 0x00050036, 0x00000002, 0x00000004,
    0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000013, 0x00000014, 0x00000011,
    0x00000012, 0x0004003d, 0x0000000d, 0x00000015, 0x00000014, 0x00050041, 0x0000001c, 0x0000001d,
    0x0000001a, 0x0000001b, 0x0004003d, 0x00000016, 0x0000001e, 0x0000001d, 0x00050056, 0x0000001f,
    0x00000020, 0x00000015, 0x0000001e, 0x00070058, 0x00000025, 0x00000026, 0x00000020, 0x00000024,
    0x00000002, 0x00000022, 0x0006000c, 0x00000006, 0x00000027, 0x00000001, 0x00000037, 0x00000026,
    0x00050041, 0x00000028, 0x00000029, 0x00000009, 0x0000000b, 0x0003003e, 0x00000029, 0x00000027,
    0x00050041, 0x00000030, 0x00000031, 0x0000002e, 0x0000002f, 0x0004003d, 0x0000002b, 0x00000032,
    0x00000031, 0x00050041, 0x0000001c, 0x00000034, 0x0000001a, 0x00000033, 0x0004003d, 0x00000016,
    0x00000035, 0x00000034, 0x00050056, 0x00000036, 0x00000037, 0x00000032, 0x00000035, 0x00070058,
    0x0000003a, 0x0000003b, 0x00000037, 0x00000039, 0x00002002, 0x00000022, 0x00050051, 0x00000006,
    0x0000003d, 0x0000003b, 0x00000000, 0x00050041, 0x00000028, 0x0000003e, 0x00000009, 0x0000002a,
    0x0003003e, 0x0000003e, 0x0000003d, 0x00050041, 0x00000013, 0x00000041, 0x00000011, 0x00000040,
    0x0004003d, 0x0000000d, 0x00000042, 0x00000041, 0x00050041, 0x0000001c, 0x00000044, 0x0000001a,
    0x00000043, 0x0004003d, 0x00000016, 0x00000045, 0x00000044, 0x00050056, 0x00000047, 0x00000048,
    0x00000042, 0x00000045, 0x0008005a, 0x0000000c, 0x0000004d, 0x00000048, 0x0000004b, 0x0000004a,
    0x00000002, 0x00000022, 0x0004006d, 0x00000006, 0x0000004e, 0x0000004d, 0x00050041, 0x00000028,
    0x0000004f, 0x00000009, 0x0000003f, 0x0003003e, 0x0000004f, 0x0000004e, 0x0004003d, 0x0000000d,
    0x00000052, 0x00000041, 0x0004003d, 0x00000016, 0x00000054, 0x00000044, 0x00050056, 0x00000047,
    0x00000055, 0x00000052, 0x00000054, 0x0008005a, 0x0000000c, 0x00000059, 0x00000055, 0x00000057,
    0x00000056, 0x00000002, 0x00000022, 0x0004006d, 0x00000006, 0x0000005a, 0x00000059, 0x00050041,
    0x00000028, 0x0000005b, 0x00000009, 0x00000050, 0x0003003e, 0x0000005b, 0x0000005a, 0x000100fd,
    0x00010038,
};

static const uint32_t gradient_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x00000031, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00000011, 0x0000001a,
    0x00060010, 0x00000004, 0x00000011, 0x00000001, 0x00000001, 0x00000001, 0x00030047, 0x00000007,
    0x00000002, 0x00040048, 0x00000007, 0x00000000, 0x00000019, 0x00050048, 0x00000007, 0x00000000,
    0x00000023, 0x00000000, 0x00030047, 0x00000009, 0x00000019, 0x00040047, 0x00000009, 0x00000021,
    0x00000000, 0x00040047, 0x00000009, 0x00000022, 0x00000001, 0x00040047, 0x00000011, 0x00000021,
    0x00000002, 0x00040047, 0x00000011, 0x00000022, 0x00000000, 0x00040047, 0x0000001a, 0x00000021,
    0x00000000, 0x00040047, 0x0000001a, 0x00000022, 0x00000000, 0x00040047, 0x00000030, 0x0000000b,
    0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x0003001e, 0x00000007, 0x00000006, 0x00040020, 0x00000008, 0x0000000c,
    0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x0000000c, 0x00040015, 0x0000000a, 0x00000020,
    0x00000001, 0x0004002b, 0x0000000a, 0x0000000b, 0x00000000, 0x00030016, 0x0000000c, 0x00000020,
    0x00090019, 0x0000000d, 0x0000000c, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000000, 0x0004002b, 0x00000006, 0x0000000e, 0x00000008, 0x0004001c, 0x0000000f, 0x0000000d,
    0x0000000e, 0x00040020, 0x00000010, 0x00000000, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011,
    0x00000000, 0x0004002b, 0x0000000a, 0x00000012, 0x00000005, 0x00040020, 0x00000013, 0x00000000,
    0x0000000d, 0x0002001a, 0x00000016, 0x0004002b, 0x00000006, 0x00000017, 0x00000130, 0x0004001c,
    0x00000018, 0x00000016, 0x00000017, 0x00040020, 0x00000019, 0x00000000, 0x00000018, 0x0004003b,
    0x00000019, 0x0000001a, 0x00000000, 0x0004002b, 0x0000000a, 0x0000001b, 0x0000012f, 0x00040020,
    0x0000001c, 0x00000000, 0x00000016, 0x0003001b, 0x0000001f, 0x0000000d, 0x00040017, 0x00000021,
    0x0000000c, 0x00000002, 0x0004002b, 0x0000000c, 0x00000022, 0x3e000000, 0x0004002b, 0x0000000c,
    0x00000023, 0x3f000000, 0x0005002c, 0x00000021, 0x00000024, 0x00000022, 0x00000023, 0x0004002b,
    0x0000000c, 0x00000025, 0x3f800000, 0x0004002b, 0x0000000c, 0x00000026, 0x00000000, 0x0005002c,
    0x00000021, 0x00000027, 0x00000025, 0x00000026, 0x0005002c, 0x00000021, 0x00000028, 0x00000026,
    0x00000025, 0x00040017, 0x00000029, 0x0000000c, 0x00000004, 0x00040020, 0x0000002c, 0x0000000c,
    0x00000006, 0x00040017, 0x0000002e, 0x00000006, 0x00000003, 0x0004002b, 0x00000006, 0x0000002f,
    0x00000001, 0x0006002c, 0x0000002e, 0x00000030, 0x0000002f, 0x0000002f, 0x0000002f, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000013,
    0x00000014, 0x00000011, 0x00000012, 0x0004003d, 0x0000000d, 0x00000015, 0x00000014, 0x00050041,
    0x0000001c, 0x0000001d, 0x0000001a, 0x0000001b, 0x0004003d, 0x00000016, 0x0000001e, 0x0000001d,
    0x00050056, 0x0000001f, 0x00000020, 0x00000015, 0x0000001e, 0x00080058, 0x00000029, 0x0000002a,
    0x00000020, 0x00000024, 0x00000004, 0x00000027, 0x00000028, 0x0006000c, 0x00000006, 0x0000002b,
    0x00000001, 0x00000037, 0x0000002a, 0x00050041, 0x0000002c, 0x0000002d, 0x00000009, 0x0000000b,
    0x0003003e, 0x0000002d, 0x0000002b, 0x000100fd, 0x00010038,
};

static void sample_border(replay *r, uint32_t expected, uint32_t *gradient, uint32_t sampler)
{
    uint32_t gradient_code[sizeof gradient_spv / sizeof gradient_spv[0]];
    if (gradient) {
        memcpy(gradient_code, gradient_spv, sizeof gradient_code);
        for (size_t i = 5; i < sizeof gradient_code / sizeof gradient_code[0]; i += gradient_code[i] >> 16) {
            if (gradient_code[i] == 0x0004002bu && gradient_code[i + 2] == 0x17)
                gradient_code[i + 3] = sampler + 1;
            if (gradient_code[i] == 0x0004002bu && gradient_code[i + 2] == 0x1b)
                gradient_code[i + 3] = sampler;
        }
    }
    VkDescriptorSetLayout tex = nvn_texset_layout();
    VkDescriptorSet tex_set = nvn_texset();
    VkDescriptorSetLayoutBinding ob = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo oli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1, .pBindings = &ob };
    VkDescriptorSetLayout out_layout;
    CHECK_EQ(VK(vkCreateDescriptorSetLayout)(g.dev, &oli, NULL, &out_layout), VK_SUCCESS);
    VkDescriptorSetLayout layouts[2] = { tex, out_layout };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 2,
                                       .pSetLayouts = layouts };
    VkPipelineLayout pl;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = gradient ? sizeof gradient_spv : sizeof border_spv,
                                     .pCode = gradient ? gradient_code : border_spv };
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
    staging result;
    CHECK(nvn_vk_staging_new(&result, 16));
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
    VkDescriptorBufferInfo bi = { result.buf, 0, 16 };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = out_set,
                               .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                               .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    CHECK(nvn_vk_begin(r));
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VkDescriptorSet sets[2] = { tex_set, out_set };
    VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 2, sets, 0, NULL);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    CHECK(nvn_vk_flush(r));
    uint32_t out[4];
    memcpy(out, result.map, sizeof out);
    if (gradient) {
        *gradient = out[0];
    } else {
        CHECK_EQ(out[0], expected);
        CHECK_EQ(out[1], 0xf1234567u);
        CHECK_EQ(out[2], 1);
        CHECK_EQ(out[3], 0);
    }
    nvn_vk_staging_free(&result);
    VK(vkDestroyDescriptorPool)(g.dev, pool, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, out_layout, NULL);
}

/* A fixture builder stores the filter and compare enable followed by four raw border words. */
static uint64_t sample_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnSamplerBuilderGetWrapMode") ? 0x8000100
              : !strcmp(name, "nvnSamplerBuilderGetMinMagFilter") ? 0x8000300
              : !strcmp(name, "nvnSamplerBuilderGetCompare") ? 0x8000400
              : strstr(name, "GetLodClamp") ? 0x8000600
              : strstr(name, "GetMaxAnisotropy") ? 0x8000700
              : strstr(name, "GetBorderColor") ? 0x8000500 : 0x8000200;
    return c->x[30];
}

static uint64_t sample_get(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], 5);
    rl_st32(mem, c->x[2], 7);
    rl_st32(mem, c->x[3], 7);
    return c->x[30];
}

static uint64_t sample_filter(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], mem[c->x[0]]);
    rl_st32(mem, c->x[2], mem[c->x[0]] & 1u);
    return c->x[30];
}

static uint64_t sample_compare(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], mem[c->x[0] + 1]);
    rl_st32(mem, c->x[2], 2);
    return c->x[30];
}

static uint64_t sample_color(rl_ctx *c, uint8_t *mem)
{
    memcpy(mem + c->x[1], mem + c->x[0] + 4, 16);
    return c->x[30];
}

static uint64_t sample_other(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    memset(&c->v[0], 0, sizeof c->v[0]);
    return c->x[30];
}

static uint64_t sample_lod(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], 0);
    rl_st32(mem, c->x[2], 0x41000000u); /* 8.0f */
    return c->x[30];
}

static uint64_t sample_aniso(rl_ctx *c, uint8_t *mem)
{
    memset(&c->v[0], 0, sizeof c->v[0]);
    memcpy(&c->v[0], mem + c->x[0] + 20, sizeof(float));
    return c->x[30];
}

TEST(nvn_custom_border_filters_each_tap_and_compares_before_filtering)
{
    CHECK_EQ(rl_hos_init(NULL), 0);
    rl_ctx *c = rl_hos_attach_thread(44, 0);
    CHECK(c);
    nvn_probes probes;
    /* This shader statically indexes the optional second descriptor bank. */
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("integer sampler bank", g.integer_sampler_bank))
        return;
    CHECK(nvn_texset_layout());
    static const rl_fn_entry entries[] = { { 0x8000000, 4, 0, sample_loader }, { 0x8000100, 4, 0, sample_get },
                                           { 0x8000200, 4, 0, sample_other }, { 0x8000300, 4, 0, sample_filter },
                                           { 0x8000400, 4, 0, sample_compare }, { 0x8000500, 4, 0, sample_color },
                                           { 0x8000600, 4, 0, sample_lod }, { 0x8000700, 4, 0, sample_aniso } };
    static const rl_unit unit = { .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 8,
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
    const uint32_t formats[] = { 37, 11, 52 };
    for (unsigned i = 0; i < 3; i++) {
        d.format = formats[i];
        d.offset = 0x4000 + i * 0x1000;
        d.levels = i ? 1 : 3;
        d.flags = i ? 1u << 4 : 0;
        d.stride = i ? 32 : 0;
        CHECK(nvn_tex_layout(&d));
        if (!i)
            memset(mem + base + d.offset + d.level_offset[1], 255, d.size - d.level_offset[1]);
        CHECK(nvn_texture_record(tex + i * 16, &d, NULL));
        CHECK_EQ(nvn_proc_call(c, mem, "nvnTexturePoolRegisterTexture", (uint64_t[]){ 0, 5 + i, tex + i * 16, 0 }, 4, NULL), RL_OK);
    }
    /* The builder route, when present, must agree with an object from identical bytes. */
    bool direct = rl_nvn_proc("nvnSamplerPoolRegisterSamplerBuilder") != 0;
    for (unsigned pass = 0; pass < (direct ? 3u : 2u); pass++) {
        for (unsigned i = 0; i < 3; i++) {
            mem[builder] = i == 0;
            mem[builder + 1] = i == 1;
            rl_st32(mem, builder + 4, i == 2 ? 0xf1234567u : i == 0 && pass == 1 ? 0x3e800000u : 0x3f000000u);
            if (pass && direct) {
                CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSamplerBuilder", (uint64_t[]){ 0, 300 + i, builder }, 3, NULL), RL_OK);
            } else {
                uint64_t obj = base + 0x800 + 128 * i;
                CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ obj, builder }, 2, NULL), RL_OK);
                CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSampler", (uint64_t[]){ 0, 300 + i, obj }, 3, NULL), RL_OK);
            }
        }
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
        /* Half of the footprint comes from the zero first texel; the other half is border. */
        sample_border(&r, pass == 1 ? 32 : 64, NULL, 0);
    }

    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video.anisotropy", "4"), RL_SETTING_OK);
    VkPhysicalDeviceProperties props;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &props);
    VkPhysicalDeviceFeatures features;
    VK(vkGetPhysicalDeviceFeatures)(g.phys, &features);
    const float cap = features.samplerAnisotropy ? props.limits.maxSamplerAnisotropy : 1.0f;
    static const struct {
        uint8_t filter, compare;
        float guest, desired;
    } cases[] = { { 5, 0, 1, 4 }, { 3, 0, 8, 8 }, { 5, 0, 32, 32 }, { 0, 0, 1, 1 },
                  { 5, 1, 1, 1 }, { 1, 0, 1, 1 } };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        mem[builder] = cases[i].filter;
        mem[builder + 1] = cases[i].compare;
        memset(mem + builder + 4, 0, 16);
        memcpy(mem + builder + 20, &cases[i].guest, sizeof(float));
        uint64_t obj = base + 0xb00 + 128u * i;
        CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ obj, builder }, 2, NULL), RL_OK);
        CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSampler", (uint64_t[]){ 0, 303 + i, obj }, 3, NULL), RL_OK);
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
        nvn_sampler_info info;
        CHECK(nvn_texset_sampler_info(303 + i, &info));
        float desired = cases[i].desired < cap ? cases[i].desired : cap;
        CHECK_EQ(info.ci.anisotropyEnable, desired > 1.0f);
        CHECK(info.ci.maxAnisotropy == desired);
    }
    static const struct { const char *setting; float guest, wanted; } gradient_cases[] = {
        {"0", 1, 1}, {"0", 4, 4}, {"4", 1, 4}, {"16", 1, 16}, {"0", 1, 1},
    };
    uint32_t measured[sizeof gradient_cases / sizeof gradient_cases[0]];
    for (unsigned i = 0; i < sizeof gradient_cases / sizeof gradient_cases[0]; i++) {
        CHECK_EQ(rl_settings_set("video.anisotropy", gradient_cases[i].setting), RL_SETTING_OK);
        mem[builder] = 5;
        mem[builder + 1] = 0;
        memcpy(mem + builder + 4, (float[]){1, 1, 1, 1}, 16);
        memcpy(mem + builder + 20, &gradient_cases[i].guest, sizeof(float));
        uint64_t obj = base + 0xe00 + 128u * i;
        uint32_t id = 320 + i;
        CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){obj, builder}, 2, NULL), RL_OK);
        CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSampler", (uint64_t[]){0, id, obj}, 3, NULL), RL_OK);
        CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
        nvn_sampler_info info;
        CHECK(nvn_texset_sampler_info(id, &info));
        float wanted = gradient_cases[i].wanted < cap ? gradient_cases[i].wanted : cap;
        CHECK_EQ(info.ci.anisotropyEnable, wanted > 1.0f);
        CHECK(info.ci.maxAnisotropy == wanted);
        sample_border(&r, 0, &measured[i], id);
        t_note("anisotropy fixture %u: factor %.1f, red %u\n", i, info.ci.maxAnisotropy, measured[i] & 255);
    }
    CHECK_EQ(measured[0] & 255, 255);
    CHECK_EQ(measured[4], measured[0]);
    CHECK_EQ(measured[1], measured[2]);
    if (g.device_on_cpu && cap >= 4) {
        CHECK((measured[2] & 255) < 128);
        CHECK((measured[3] & 255) < 128);
    }
}
