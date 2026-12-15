#include "../launch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "add.h"

#define VK(call) do { VkResult result = (call); if (result) { fprintf(stderr, "%s: %d\n", #call, result); return 1; } } while (0)

int main(void)
{
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance instance;
    VK(vkCreateInstance(&ici, NULL, &instance));
    VkPhysicalDevice phys[16];
    uint32_t n = 16;
    VK(vkEnumeratePhysicalDevices(instance, &n, phys));
    VkPhysicalDeviceProperties props;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < n; ++i) {
        vkGetPhysicalDeviceProperties(phys[i], &props);
        if (props.vendorID == 0x1002) {
            gpu = phys[i];
            break;
        }
    }
    if (!gpu) {
        fprintf(stderr, "AMD test device not found\n");
        return 2;
    }
    VkQueueFamilyProperties family[32];
    n = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, family);
    uint32_t q = 0;
    while (q < n && !(family[q].queueFlags & VK_QUEUE_COMPUTE_BIT))
        ++q;
    assert(q < n);
    float priority = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = q,
                                  .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    VkDevice dev;
    VK(vkCreateDevice(gpu, &di, NULL, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, q, 0, &queue);
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 1024,
                             .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer buf;
    VK(vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements req;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetBufferMemoryRequirements(dev, buf, &req);
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    uint32_t type = 0, flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (type < mp.memoryTypeCount && (!(req.memoryTypeBits & (1u << type)) || (mp.memoryTypes[type].propertyFlags & flags) != flags))
        ++type;
    assert(type < mp.memoryTypeCount);
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type};
    VkDeviceMemory memory;
    VK(vkAllocateMemory(dev, &mi, NULL, &memory));
    VK(vkBindBufferMemory(dev, buf, memory, 0));
    void *mapped;
    VK(vkMapMemory(dev, memory, 0, req.size, 0, &mapped));
    uint32_t *out = (uint32_t *)mapped + 128;
    for (unsigned i = 0; i < 17; ++i)
        out[i] = i * 3;
    VkDescriptorSetLayoutBinding bindings[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings};
    VkDescriptorSetLayout set_layout;
    VK(vkCreateDescriptorSetLayout(dev, &li, NULL, &set_layout));
    VkDescriptorPoolSize sizes[] = {{bindings[0].descriptorType, 1}, {bindings[1].descriptorType, 1}};
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes};
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(dev, &pi, NULL, &pool));
    VkDescriptorSetAllocateInfo si = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout};
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(dev, &si, &set));
    for (unsigned i = 0; i < 2; ++i) {
        VkDescriptorBufferInfo b = {buf, i * 512, 512};
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
                                      .descriptorCount = 1, .descriptorType = bindings[i].descriptorType, .pBufferInfo = &b};
        vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);
    }
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout};
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(dev, &pli, NULL, &layout));
    VkShaderModuleCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof add_spv, .pCode = add_spv};
    VkShaderModule shader;
    VK(vkCreateShaderModule(dev, &sci, NULL, &shader));
    rl_cu_kernel kernel = {.name = "add", .block = {8, 1, 1}, .arg_bytes = 4, .local_bytes = 256};
    VkSpecializationMapEntry entries[] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    VkSpecializationInfo spec = {3, entries, sizeof kernel.block, kernel.block};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .module = shader, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .pName = "main", .pSpecializationInfo = &spec}};
    VkPipeline pipeline;
    VK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipeline));
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = q};
    VkCommandPool cp;
    VK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(vkBeginCommandBuffer(cmd, &begin));
    uint32_t inc = 17;
    size_t bytes = sizeof inc;
    const void *extras[] = {(void *)1, &inc, (void *)2, &bytes, NULL};
    VkCuLaunchInfoNVX launch = {.sType = VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX, .gridDimX = 2, .gridDimY = 1, .gridDimZ = 1,
        .blockDimX = 8, .blockDimY = 1, .blockDimZ = 1, .extraCount = 1, .pExtras = extras};
    VK(rl_cu_record(cmd, &kernel, &launch, mapped, 512, pipeline, layout, 1, &set));
    inc = 9;
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(queue));
    for (unsigned i = 0; i < 17; ++i)
        assert(out[i] == i * 3 + (i < 16 ? 17 : 0));
    printf("%s: two 8-wide workgroups, 16 increments and guard OK\n", props.deviceName);
    vkDestroyCommandPool(dev, cp, NULL);
    vkDestroyPipeline(dev, pipeline, NULL);
    vkDestroyShaderModule(dev, shader, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyDescriptorPool(dev, pool, NULL);
    vkDestroyDescriptorSetLayout(dev, set_layout, NULL);
    vkUnmapMemory(dev, memory);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, memory, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
}
