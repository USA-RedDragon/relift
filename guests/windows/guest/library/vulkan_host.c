/* Host side of stage 2b: owns instance, device, buffer and command buffer;
 * the lifted DLL records into them; the host submits and compares against
 * the same SPIR-V recorded natively. Any validation message fails. */
#include "vkprobe.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
static const uint32_t fill[] =
#include "fill.h"
;
#define CHECK(x) do { VkResult r_ = (x); if (r_) { printf("%s = %d\n", #x, r_); exit(1); } } while (0)
enum { N = 1000 };
static int messages;
/* Validate both levels of the extension at the host boundary. Strip it
 * before passing the ordinary storage binding to a core-only device. */
static VKAPI_ATTR VkResult VKAPI_CALL layout_probe(VkDevice d, const VkDescriptorSetLayoutCreateInfo *info,
                                                  const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *out)
{
    const VkMutableDescriptorTypeCreateInfoEXT *ext = info->pNext;
    assert(ext && ext->sType == VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT);
    assert(ext->mutableDescriptorTypeListCount == 1 && ext->pMutableDescriptorTypeLists);
    const VkMutableDescriptorTypeListEXT *list = ext->pMutableDescriptorTypeLists;
    assert(list->descriptorTypeCount == 2 && list->pDescriptorTypes[0] == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    assert(list->pDescriptorTypes[1] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    VkDescriptorSetLayoutCreateInfo base = *info;
    base.pNext = NULL;
    return vkCreateDescriptorSetLayout(d, &base, alloc, out);
}
static int launches;
static VKAPI_ATTR void VKAPI_CALL launch_probe(VkCommandBuffer cb, const VkCuLaunchInfoNVX *info)
{
    assert(cb && info->function == (VkCuFunctionNVX)(uintptr_t)123);
    assert(!info->paramCount && !info->pParams && info->extraCount == 1);
    const void *const *p = info->pExtras;
    assert((uintptr_t)p[0] == 1 && (uintptr_t)p[2] == 2 && !p[4]);
    assert(*(const size_t *)p[3] == 4 && *(const uint32_t *)p[1] == 0xabcde);
    launches++;
}
static int modules;
static VKAPI_ATTR VkResult VKAPI_CALL module_probe(VkDevice d, const VkCuModuleCreateInfoNVX *info,
                                                  const VkAllocationCallbacks *alloc, VkCuModuleNVX *out)
{
    const VkCuModuleTexturingModeCreateInfoNVX *mode = info->pNext;
    assert(d && !alloc && mode && mode->sType == VK_STRUCTURE_TYPE_CU_MODULE_TEXTURING_MODE_CREATE_INFO_NVX);
    assert(!mode->pNext && mode->use64bitTexturing == VK_TRUE);
    assert(info->dataSize == 4 && *(const uint32_t *)info->pData == 0xabcde);
    *out = (VkCuModuleNVX)(uintptr_t)456;
    ++modules;
    return VK_SUCCESS;
}
static const uint32_t *stage_view;

static VKAPI_ATTR VkResult VKAPI_CALL stage_map(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                               VkDeviceSize size, VkMemoryMapFlags flags, void **out)
{
    VkResult rc = vkMapMemory(device, memory, offset, size, flags, out);
    if (rc == VK_SUCCESS)
        stage_view = *out;
    return rc;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL probe_proc(VkDevice d, const char *name)
{
    if (!strcmp(name, "vkMapMemory"))
        return (PFN_vkVoidFunction)stage_map;
    if (!strcmp(name, "vkCreateCuModuleNVX"))
        return (PFN_vkVoidFunction)module_probe;
    if (!strcmp(name, "vkCmdCuLaunchKernelNVX"))
        return (PFN_vkVoidFunction)launch_probe;
    if (!strcmp(name, "vkCreateDescriptorSetLayout"))
        return (PFN_vkVoidFunction)layout_probe;
    return vkGetDeviceProcAddr(d, name);
}
static VKAPI_ATTR VkBool32 VKAPI_CALL report(VkDebugUtilsMessageSeverityFlagBitsEXT s, VkDebugUtilsMessageTypeFlagsEXT t,
                                             const VkDebugUtilsMessengerCallbackDataEXT *d, void *u)
{
    if (s >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        printf("validation: %s\n", d->pMessage);
        ++messages;
    }
    return VK_FALSE;
}
static VkDevice dev;
static VkQueue queue;
static VkCommandPool cpool;
static uint32_t *map;
static VkBuffer buf;
static void lifted(VkCommandBuffer cb, void *user);
static void run(void (*rec)(VkCommandBuffer, void *), void *user)
{
    for (unsigned i = 0; i < N; ++i)
        map[i] = i & 1;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(dev, &ai, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cb, &bi));
    rec(cb, user);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK(vkCreateFence(dev, &fci, NULL, &fence));
    if (user && rec == lifted) {
        assert(!vkprobe_vk_bind(user, VK_OBJECT_TYPE_FENCE, (uint64_t)fence));
        /* A host may retire a later completed slot before this one. */
        VkFence others[15];
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (unsigned i = 0; i < 15; ++i) {
            CHECK(vkCreateFence(dev, &fci, NULL, &others[i]));
            assert(!vkprobe_vk_bind(user, VK_OBJECT_TYPE_FENCE, (uint64_t)others[i]));
        }
        assert(vkprobe_vk_bind(user, VK_OBJECT_TYPE_FENCE, (uint64_t)fence) == VKPROBE_BUSY);
        for (unsigned i = 0; i < 15; ++i) {
            assert(!vkprobe_vk_retire(user, (uint64_t)others[i]));
            assert(vkprobe_vk_retire(user, (uint64_t)others[i]) == VKPROBE_ARGUMENT);
            vkDestroyFence(dev, others[i], NULL);
        }
        assert(vkprobe_vk_retire(user, (uint64_t)fence) == VKPROBE_BUSY);
        assert(vkprobe_close(user) == VKPROBE_BUSY);
    }
    CHECK(vkQueueSubmit(queue, 1, &si, fence));
    CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
    if (user && rec == lifted)
        assert(!vkprobe_vk_retire(user, (uint64_t)fence));
    vkDestroyFence(dev, fence, NULL);
    vkFreeCommandBuffers(dev, cpool, 1, &cb);
}
static void lifted(VkCommandBuffer cb, void *user)
{
    vkprobe_instance *a = user;
    uint64_t r;
    assert(vkprobe_call_record(a, (uint64_t)(uintptr_t)cb, (uint64_t)buf, N, 3, 7, &r) == VKPROBE_ARGUMENT);
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)(uintptr_t)cb));
    int before = modules;
    assert(!vkprobe_call_record(a, (uint64_t)(uintptr_t)cb, (uint64_t)buf, N, 3, 7, &r) && !r);
    assert(modules == before + 1);
}
static VkPipeline npipe;
static VkPipelineLayout nlayout;
static VkDescriptorSet nset;
static VkDescriptorSetLayout dsl;
static VkDescriptorPool pool;
static vkprobe_instance *probe;
static void copy_to_host(VkCommandBuffer cb, void *user)
{
    uint64_t r;
    assert(!vkprobe_vk_bind(probe, VK_OBJECT_TYPE_COMMAND_BUFFER, (uint64_t)(uintptr_t)cb));
    assert(!vkprobe_call_copy(probe, (uint64_t)(uintptr_t)cb, (uint64_t)buf, N, (uint64_t)(uintptr_t)user, &r) && !r);
}
static void native(VkCommandBuffer cb, void *user)
{
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, npipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, nlayout, 0, 1, &nset, 0, 0);
    unsigned push[3] = {3, 7, N};
    vkCmdPushConstants(cb, nlayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    vkCmdDispatch(cb, (N + 63) / 64, 1, 1);
    VkBufferMemoryBarrier bar = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
                                 VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buf, 0, VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, 0, 1, &bar, 0, 0);
}
static void native_pipeline(void)
{
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof fill, fill};
    VkShaderModule shader;
    CHECK(vkCreateShaderModule(dev, &sm, 0, &shader));
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 1, &b};
    CHECK(vkCreateDescriptorSetLayout(dev, &dci, 0, &dsl));
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 12};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &dsl, 1, &pc};
    CHECK(vkCreatePipelineLayout(dev, &lci, 0, &nlayout));
    VkComputePipelineCreateInfo cci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0,
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", 0}, nlayout, 0, -1};
    CHECK(vkCreateComputePipelines(dev, 0, 1, &cci, 0, &npipe));
    vkDestroyShaderModule(dev, shader, 0);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 1, &ps};
    CHECK(vkCreateDescriptorPool(dev, &pci, 0, &pool));
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, pool, 1, &dsl};
    CHECK(vkAllocateDescriptorSets(dev, &ai, &nset));
    VkDescriptorBufferInfo bi = {buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, nset, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi, 0};
    vkUpdateDescriptorSets(dev, 1, &w, 0, 0);
}
int main(void)
{
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "vkprobe", 1, 0, 0, VK_API_VERSION_1_1};
    const char *ext[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app, 0, 0, 1, ext};
    VkInstance inst;
    CHECK(vkCreateInstance(&ici, 0, &inst));
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, 0, 0,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, report, 0};
    PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
    VkDebugUtilsMessengerEXT messenger;
    CHECK(mk(inst, &mci, 0, &messenger));
    uint32_t n = 8;
    VkPhysicalDevice pds[8];
    CHECK(vkEnumeratePhysicalDevices(inst, &n, pds) < 0);
    const char *want = getenv("RELIFT_VK_DEVICE");
    VkPhysicalDevice pd = 0;
    for (uint32_t i = 0; i < n && !pd; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        if (!want || strstr(p.deviceName, want))
            pd = pds[i];
    }
    assert(pd);
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qci};
    CHECK(vkCreateDevice(pd, &dci, 0, &dev));
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 0, 0};
    CHECK(vkCreateCommandPool(dev, &cpci, 0, &cpool));
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 4 * N, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateBuffer(dev, &bci, 0, &buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, buf, &req);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t type = 0;
    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (!((req.memoryTypeBits >> type) & 1) || (mp.memoryTypes[type].propertyFlags & host) != host)
        ++type;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, req.size, type};
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(dev, &mai, 0, &memory));
    CHECK(vkBindBufferMemory(dev, buf, memory, 0));
    CHECK(vkMapMemory(dev, memory, 0, VK_WHOLE_SIZE, 0, (void **)&map));

    vkprobe_config cfg = {.size = sizeof cfg, .version = VKPROBE_ABI, .vk_get_instance_proc_addr = (void (*)(void))vkGetInstanceProcAddr,
                          .vk_get_device_proc_addr = (void (*)(void))probe_proc};
    vkprobe_instance *a;
    vkprobe_config bare = {.size = sizeof bare, .version = VKPROBE_ABI};
    assert(vkprobe_open(&bare, &a) == VKPROBE_IMPORT);
    assert(!vkprobe_open(&cfg, &a));
    uint64_t r;
    assert(vkprobe_call_setup(a, (uint64_t)(uintptr_t)dev, &r) == VKPROBE_ARGUMENT);
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_INSTANCE, (uint64_t)(uintptr_t)inst));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_DEVICE, (uint64_t)(uintptr_t)dev));
    assert(vkprobe_vk_bind(a, VK_OBJECT_TYPE_DEVICE, 1) == VKPROBE_BUSY);
    uint64_t token = vkprobe_vk_device_token(a);
    assert(token && token != (uintptr_t)dev);
    assert(!vkprobe_call_setup(a, token, &r));
    if (r) {
        printf("setup = %lu\n", (unsigned long)r);
        return 1;
    }
    uint64_t gdpa = vkprobe_vk_proc(a, "vkGetDeviceProcAddr");
    assert(gdpa && !vkprobe_vk_proc(a, "vkNotACommand"));
    const char *nvx[] = {"vkCreateCuModuleNVX", "vkCreateCuFunctionNVX", "vkDestroyCuModuleNVX",
                         "vkDestroyCuFunctionNVX", "vkCmdCuLaunchKernelNVX", "vkGetImageViewHandleNVX",
                         "vkGetImageViewAddressNVX"};
    for (size_t i = 0; i < sizeof nvx / sizeof nvx[0]; ++i)
        assert(vkprobe_vk_proc(a, nvx[i]));
    assert(!vkprobe_call_via(a, gdpa, token, &r) && r == 1);
    native_pipeline();
    uint32_t want_[N], got[N];
    run(native, NULL);
    memcpy(want_, map, sizeof want_);
    run(lifted, a);
    memcpy(got, map, sizeof got);
    for (unsigned i = 0; i < N; ++i)
        assert(want_[i] == i * 3 + 7 + (i & 1));
    assert(!memcmp(want_, got, sizeof got));
    assert(launches == 1);
    probe = a;
    assert(!vkprobe_call_staging(a, type, N, &r));
    if (r) {
        printf("staging = %lu\n", (unsigned long)r);
        return 1;
    }
    run(copy_to_host, (void *)1);
    for (unsigned i = 0; i < N; ++i)
        assert(map[i] == i * 5 + 1);
    for (unsigned i = 0; i < N; ++i)
        map[i] = 2 * i;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cb, &cbi));
    copy_to_host(cb, NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb};
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));
    assert(stage_view);
    for (unsigned i = 0; i < N; ++i)
        assert(stage_view[i] == 2 * i);
    assert(!vkprobe_call_sum(a, N, &r) && r == (uint64_t)N * (N - 1));
    assert(!vkprobe_call_own(a, vkprobe_vk_proc(a, "vkGetInstanceProcAddr"), &r));
    if (r != 100) {
        printf("own = %lu\n", (unsigned long)r);
        return 1;
    }
    assert(vkprobe_call_smash(a, (uint64_t)(uintptr_t)dev, &r) == VKPROBE_MEMORY);
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_PHYSICAL_DEVICE, (uint64_t)(uintptr_t)pd));
    assert(!vkprobe_call_refused(a, vkprobe_vk_proc(a, "vkGetInstanceProcAddr"), (uint64_t)(uintptr_t)inst,
                                 (uint64_t)(uintptr_t)pd, &r) && (int32_t)r == VK_ERROR_FORMAT_NOT_SUPPORTED);
    assert(!vkprobe_call_teardown(a, &r));
    assert(!vkprobe_close(a));
    CHECK(vkDeviceWaitIdle(dev));
    vkDestroyCommandPool(dev, cpool, NULL);
    vkDestroyDescriptorPool(dev, pool, NULL);
    vkDestroyPipeline(dev, npipe, NULL);
    vkDestroyPipelineLayout(dev, nlayout, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    vkUnmapMemory(dev, memory);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, memory, NULL);
    vkDestroyDevice(dev, NULL);
    PFN_vkDestroyDebugUtilsMessengerEXT drop = (PFN_vkDestroyDebugUtilsMessengerEXT)
        vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT");
    drop(inst, messenger, NULL);
    vkDestroyInstance(inst, NULL);
    printf("vulkan: lifted DLL recorded a compute dispatch into the host's command buffer; %u words match native; mapped staging both ways; %d validation messages\n", N, messages);
    return messages != 0;
}