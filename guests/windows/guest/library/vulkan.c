/* An owned no-CRT DLL that drives the host's Vulkan device: it resolves
 * commands through an imported vkGetDeviceProcAddr (and one direct
 * import), builds a compute pipeline and records a dispatch into a command
 * buffer the host owns. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
static const unsigned fill[] =
#include "fill.h"
;
typedef unsigned long long word;
__declspec(dllimport) PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice, const char *);
__declspec(dllimport) void vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t);
#define FN(name) static PFN_##name name##_
FN(vkCreateShaderModule); FN(vkDestroyShaderModule); FN(vkCreateDescriptorSetLayout);
FN(vkDestroyDescriptorSetLayout); FN(vkCreatePipelineLayout); FN(vkDestroyPipelineLayout);
FN(vkCreateComputePipelines); FN(vkDestroyPipeline); FN(vkCreateDescriptorPool);
FN(vkDestroyDescriptorPool); FN(vkAllocateDescriptorSets); FN(vkUpdateDescriptorSets);
FN(vkCmdBindPipeline); FN(vkCmdBindDescriptorSets); FN(vkCmdPushConstants); FN(vkCmdPipelineBarrier);
static VkDevice dev;
static VkDescriptorSetLayout dsl;
static VkPipelineLayout layout;
static VkPipeline pipe;
static VkDescriptorPool pool;
static VkDescriptorSet set;
#define LOAD(name) if (!(name##_ = (PFN_##name)vkGetDeviceProcAddr(dev, #name))) return 1000
#define TRY(x) do { VkResult r_ = (x); if (r_) return 2000 - r_; } while (0)

__declspec(dllexport) word setup(word device)
{
    dev = (VkDevice)device;
    if (vkGetDeviceProcAddr(dev, "vkNotACommand") || vkGetDeviceProcAddr(dev, "vkCreateSwapchainKHR"))
        return 999;
    LOAD(vkCreateShaderModule); LOAD(vkDestroyShaderModule); LOAD(vkCreateDescriptorSetLayout);
    LOAD(vkDestroyDescriptorSetLayout); LOAD(vkCreatePipelineLayout); LOAD(vkDestroyPipelineLayout);
    LOAD(vkCreateComputePipelines); LOAD(vkDestroyPipeline); LOAD(vkCreateDescriptorPool);
    LOAD(vkDestroyDescriptorPool); LOAD(vkAllocateDescriptorSets); LOAD(vkUpdateDescriptorSets);
    LOAD(vkCmdBindPipeline); LOAD(vkCmdBindDescriptorSets); LOAD(vkCmdPushConstants); LOAD(vkCmdPipelineBarrier);
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof fill, fill};
    VkShaderModule shader;
    TRY(vkCreateShaderModule_(dev, &sm, 0, &shader));
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 1, &b};
    TRY(vkCreateDescriptorSetLayout_(dev, &dci, 0, &dsl));
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 12};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &dsl, 1, &pc};
    TRY(vkCreatePipelineLayout_(dev, &lci, 0, &layout));
    VkComputePipelineCreateInfo cci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0,
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", 0},
        layout, 0, -1};
    TRY(vkCreateComputePipelines_(dev, 0, 1, &cci, 0, &pipe));
    vkDestroyShaderModule_(dev, shader, 0);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 1, &ps};
    TRY(vkCreateDescriptorPool_(dev, &pci, 0, &pool));
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, pool, 1, &dsl};
    TRY(vkAllocateDescriptorSets_(dev, &ai, &set));
    return 0;
}

__declspec(dllexport) word record(word cb, word buffer, word n, word mul, word add)
{
    VkCommandBuffer cmd = (VkCommandBuffer)cb;
    VkDescriptorBufferInfo bi = {(VkBuffer)buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi, 0};
    vkUpdateDescriptorSets_(dev, 1, &w, 0, 0);
    vkCmdBindPipeline_(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets_(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, 0);
    unsigned push[3] = {(unsigned)mul, (unsigned)add, (unsigned)n};
    vkCmdPushConstants_(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    vkCmdDispatch(cmd, (unsigned)(n + 63) / 64, 1, 1);
    VkBufferMemoryBarrier bar = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_HOST_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, (VkBuffer)buffer, 0, VK_WHOLE_SIZE};
    vkCmdPipelineBarrier_(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, 0, 1, &bar, 0, 0);
    return 0;
}

__declspec(dllexport) word teardown(void)
{
    vkDestroyDescriptorPool_(dev, pool, 0);
    vkDestroyPipeline_(dev, pipe, 0);
    vkDestroyPipelineLayout_(dev, layout, 0);
    vkDestroyDescriptorSetLayout_(dev, dsl, 0);
    return 0;
}

__declspec(dllexport) word smash(word device)
{
    VkShaderModuleCreateInfo *bad = (VkShaderModuleCreateInfo *)0x7ffff000;
    VkShaderModule shader;
    return (word)vkCreateShaderModule_((VkDevice)device, bad, 0, &shader);
}
int _fltused;
int start(void *m, unsigned r, void *x) { return 1; }
