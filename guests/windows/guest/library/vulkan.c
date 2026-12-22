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
#ifdef DYNAMIC
/* The loader found at run time, as XeSS finds it. */
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *LoadLibraryW(const unsigned short *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) int FreeLibrary(void *);
static PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
static PFN_vkCmdDispatch vkCmdDispatch;
#else
__declspec(dllimport) PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice, const char *);
__declspec(dllimport) void vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t);
#endif
#define FN(name) static PFN_##name name##_
FN(vkCreateShaderModule); FN(vkDestroyShaderModule); FN(vkCreateDescriptorSetLayout);
FN(vkDestroyDescriptorSetLayout); FN(vkCreatePipelineLayout); FN(vkDestroyPipelineLayout);
FN(vkCreateComputePipelines); FN(vkDestroyPipeline); FN(vkCreateDescriptorPool);
FN(vkDestroyDescriptorPool); FN(vkAllocateDescriptorSets); FN(vkUpdateDescriptorSets);
FN(vkCmdBindPipeline); FN(vkCmdBindDescriptorSets); FN(vkCmdPushConstants); FN(vkCmdPipelineBarrier);
FN(vkCreateBuffer); FN(vkDestroyBuffer); FN(vkGetBufferMemoryRequirements); FN(vkAllocateMemory); FN(vkFreeMemory);
FN(vkBindBufferMemory); FN(vkMapMemory); FN(vkUnmapMemory); FN(vkCmdCopyBuffer);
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
#ifdef DYNAMIC
    if (LoadLibraryA("nope.dll"))
        return 998;
    void *loader = LoadLibraryW(u"vulkan-1.dll");
    if (!loader || GetProcAddress(loader, "vkNotACommand"))
        return 997;
    vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)GetProcAddress(loader, "vkGetDeviceProcAddr");
    if (!vkGetDeviceProcAddr || !(vkCmdDispatch = (PFN_vkCmdDispatch)vkGetDeviceProcAddr(dev, "vkCmdDispatch")))
        return 996;
    FreeLibrary(LoadLibraryW(u"VULKAN-1.DLL"));
#endif
    if (vkGetDeviceProcAddr(dev, "vkNotACommand") || vkGetDeviceProcAddr(dev, "vkCreateSwapchainKHR"))
        return 999;
    LOAD(vkCreateShaderModule); LOAD(vkDestroyShaderModule); LOAD(vkCreateDescriptorSetLayout);
    LOAD(vkDestroyDescriptorSetLayout); LOAD(vkCreatePipelineLayout); LOAD(vkDestroyPipelineLayout);
    LOAD(vkCreateComputePipelines); LOAD(vkDestroyPipeline); LOAD(vkCreateDescriptorPool);
    LOAD(vkDestroyDescriptorPool); LOAD(vkAllocateDescriptorSets); LOAD(vkUpdateDescriptorSets);
    LOAD(vkCmdBindPipeline); LOAD(vkCmdBindDescriptorSets); LOAD(vkCmdPushConstants); LOAD(vkCmdPipelineBarrier);
    LOAD(vkCreateBuffer); LOAD(vkDestroyBuffer); LOAD(vkGetBufferMemoryRequirements); LOAD(vkAllocateMemory);
    LOAD(vkFreeMemory); LOAD(vkBindBufferMemory); LOAD(vkMapMemory); LOAD(vkUnmapMemory); LOAD(vkCmdCopyBuffer);
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof fill, fill};
    VkShaderModule shader;
    TRY(vkCreateShaderModule_(dev, &sm, 0, &shader));
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0};
    VkDescriptorType types[] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    VkMutableDescriptorTypeListEXT list = {2, types};
    VkMutableDescriptorTypeCreateInfoEXT ext = {VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT, 0, 1, &list};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &ext, 0, 1, &b};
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
    PFN_vkCmdCuLaunchKernelNVX launch = (PFN_vkCmdCuLaunchKernelNVX)vkGetDeviceProcAddr(dev, "vkCmdCuLaunchKernelNVX");
    if (!launch)
        return 777;
    uint32_t arg = 0xabcde;
    size_t bytes = sizeof arg;
    const void *extras[] = {(void *)1, &arg, (void *)2, &bytes, 0};
    VkCuLaunchInfoNVX info = {VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX, 0, (VkCuFunctionNVX)123,
                              1, 1, 1, 1, 1, 1, 0, 0, 0, 1, extras};
    launch(cmd, &info);
    PFN_vkCreateCuModuleNVX create = (PFN_vkCreateCuModuleNVX)vkGetDeviceProcAddr(dev, "vkCreateCuModuleNVX");
    VkCuModuleTexturingModeCreateInfoNVX mode = {VK_STRUCTURE_TYPE_CU_MODULE_TEXTURING_MODE_CREATE_INFO_NVX, 0, VK_TRUE};
    VkCuModuleCreateInfoNVX module = {VK_STRUCTURE_TYPE_CU_MODULE_CREATE_INFO_NVX, &mode, sizeof arg, &arg};
    VkCuModuleNVX result = 0;
    if (!create || create(dev, &module, 0, &result) || (word)result != 456)
        return 778;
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

static VkBuffer stage;
static VkDeviceMemory stage_mem;
static unsigned *mapped;

/* A host-visible staging buffer the DLL keeps mapped. */
__declspec(dllexport) word staging(word type, word words)
{
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 4 * words,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    TRY(vkCreateBuffer_(dev, &bci, 0, &stage));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements_(dev, stage, &req);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, req.size, (unsigned)type};
    TRY(vkAllocateMemory_(dev, &mai, 0, &stage_mem));
    TRY(vkBindBufferMemory_(dev, stage, stage_mem, 0));
    TRY(vkMapMemory_(dev, stage_mem, 0, VK_WHOLE_SIZE, 0, (void **)&mapped));
    for (word i = 0; i < words; ++i)
        mapped[i] = (unsigned)(i * 5 + 1);
    return 0;
}

/* Copies staging to the host's buffer, or the host's buffer to staging. */
__declspec(dllexport) word copy(word cb, word buffer, word words, word to_host)
{
    VkBufferCopy region = {0, 0, 4 * words};
    if (to_host)
        vkCmdCopyBuffer_((VkCommandBuffer)cb, stage, (VkBuffer)buffer, 1, &region);
    else
        vkCmdCopyBuffer_((VkCommandBuffer)cb, (VkBuffer)buffer, stage, 1, &region);
    VkMemoryBarrier bar = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier_((VkCommandBuffer)cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &bar, 0, 0, 0, 0);
    return 0;
}

__declspec(dllexport) word sum(word words)
{
    word total = 0;
    for (word i = 0; i < words; ++i) {
        if (mapped[i] != 2 * i)
            return ~(word)0;
        total += mapped[i];
    }
    return total;
}

__declspec(dllexport) word teardown(void)
{
    if (stage_mem) {
        vkUnmapMemory_(dev, stage_mem);
        vkFreeMemory_(dev, stage_mem, 0);
        vkDestroyBuffer_(dev, stage, 0);
    }
    vkDestroyDescriptorPool_(dev, pool, 0);
    vkDestroyPipeline_(dev, pipe, 0);
    vkDestroyPipelineLayout_(dev, layout, 0);
    vkDestroyDescriptorSetLayout_(dev, dsl, 0);
    return 0;
}

/* An SDK struct hands the DLL a vkGetDeviceProcAddr as a plain pointer. */
__declspec(dllexport) word via(word gdpa, word device)
{
    PFN_vkGetDeviceProcAddr get = (PFN_vkGetDeviceProcAddr)gdpa;
    return get((VkDevice)device, "vkCmdDispatch") != 0;
}

/* A valid query the driver answers with an error: storage on a 3D
 * three-channel sRGB image, resolved through the instance. */
__declspec(dllexport) word refused(word gipa, word instance, word physical)
{
    PFN_vkGetPhysicalDeviceImageFormatProperties get = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        ((PFN_vkGetInstanceProcAddr)gipa)((VkInstance)instance, "vkGetPhysicalDeviceImageFormatProperties");
    VkImageFormatProperties p;
    return get ? (word)(long long)get((VkPhysicalDevice)physical, VK_FORMAT_R8G8B8_SRGB, VK_IMAGE_TYPE_3D,
                                      VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_STORAGE_BIT, 0, &p)
               : 1;
}

/* A DLL that makes its own instance and device, as XeSS does to query. */
__declspec(dllexport) word own(word gipa_addr)
{
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)gipa_addr;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(0, "vkCreateInstance");
    if (!create)
        return 1;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "own", 1, 0, 0, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app};
    VkInstance inst = 0;
    if (create(&ici, 0, &inst) || !inst)
        return 2;
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkCreateDevice mkdev = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    if (!enumerate || !props || !mkdev || !gdpa || !destroy)
        return 3;
    unsigned n = 1;
    VkPhysicalDevice pd = 0;
    VkResult r = enumerate(inst, &n, &pd);
    if ((r && r != VK_INCOMPLETE) || !n || !pd)
        return 4;
    static VkPhysicalDeviceProperties p;
    props(pd, &p);
    if (!p.apiVersion)
        return 5;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qci};
    VkDevice d = 0;
    if (mkdev(pd, &dci, 0, &d) || !d)
        return 6;
    PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)gdpa(d, "vkDestroyDevice");
    PFN_vkDeviceWaitIdle idle = (PFN_vkDeviceWaitIdle)gdpa(d, "vkDeviceWaitIdle");
    if (!dd || !idle || idle(d))
        return 7;
    dd(d, 0);
    destroy(inst, 0);
    return 100;
}

__declspec(dllexport) word smash(word device)
{
    VkShaderModuleCreateInfo *bad = (VkShaderModuleCreateInfo *)0x7ffff000;
    VkShaderModule shader;
    return (word)vkCreateShaderModule_((VkDevice)device, bad, 0, &shader);
}
static volatile unsigned char *persistent;
__declspec(dllexport) word persistent_map(word get, word device, word op)
{
    PFN_vkGetDeviceProcAddr resolve = (PFN_vkGetDeviceProcAddr)get;
    VkDevice d = (VkDevice)device;
    VkDeviceMemory m = (VkDeviceMemory)40;
    if (op == 0) {
        PFN_vkMapMemory map = (PFN_vkMapMemory)resolve(d, "vkMapMemory");
        return map(d, m, 64, 128, 0, (void **)&persistent);
    }
    if (op == 1) {
        PFN_vkFlushMappedMemoryRanges flush = (PFN_vkFlushMappedMemoryRanges)resolve(d, "vkFlushMappedMemoryRanges");
        PFN_vkInvalidateMappedMemoryRanges invalidate = (PFN_vkInvalidateMappedMemoryRanges)resolve(d, "vkInvalidateMappedMemoryRanges");
        VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, m, 64, 64};
        persistent[0] = 61;
        TRY(flush(d, 1, &range));
        TRY(invalidate(d, 1, &range));
        return persistent[0];
    }
    if (op == 3)
        return (word)persistent;
    PFN_vkUnmapMemory unmap = (PFN_vkUnmapMemory)resolve(d, "vkUnmapMemory");
    persistent[127] = 73;
    unmap(d, m);
    persistent = 0;
    return 0;
}

static VkDebugReportCallbackEXT listener;
static volatile unsigned reports;
static VkBool32 VKAPI_CALL message(VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT type,
    uint64_t object, size_t location, int32_t code, const char *layer, const char *text, void *user)
{
    if (flags == VK_DEBUG_REPORT_WARNING_BIT_EXT && type == VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_EXT &&
        object == 0x100000007ULL && location == 37 && code == -8 && layer[2] == 'y' && layer[5] == 0 &&
        text[5] == 't' && text[6] == 0 && user == (void *)&reports)
        ++reports;
    return VK_FALSE;
}
__declspec(dllexport) word listen(word get, word instance)
{
    VkInstance inst = (VkInstance)instance;
    PFN_vkCreateDebugReportCallbackEXT create = (PFN_vkCreateDebugReportCallbackEXT)
        ((PFN_vkGetInstanceProcAddr)get)(inst, "vkCreateDebugReportCallbackEXT");
    VkDebugReportCallbackCreateInfoEXT ci = {VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT,
        0, VK_DEBUG_REPORT_WARNING_BIT_EXT, message, (void *)&reports};
    return create && create(inst, &ci, 0, &listener) == VK_SUCCESS;
}
__declspec(dllexport) word token_word(word token)
{
    return *(const word *)token;
}
__declspec(dllexport) word emit(word get, word device, word cmd)
{
    PFN_vkGetDeviceProcAddr resolve = (PFN_vkGetDeviceProcAddr)get;
    PFN_vkCmdDispatch run = (PFN_vkCmdDispatch)resolve((VkDevice)device, "vkCmdDispatch");
    PFN_vkGetDeviceQueue get_queue = (PFN_vkGetDeviceQueue)resolve((VkDevice)device, "vkGetDeviceQueue");
    if (!run || !get_queue || resolve((VkDevice)device, "vkCmdDraw") || resolve((VkDevice)device, "vkCreateSwapchainKHR"))
        return 999;
    VkQueue queue = VK_NULL_HANDLE;
    get_queue((VkDevice)device, 2, 3, &queue);
    if (!queue)
        return 999;
    run((VkCommandBuffer)cmd, 2, 3, 4);
    return reports;
}
__declspec(dllexport) word unlisten(word get, word instance)
{
    VkInstance inst = (VkInstance)instance;
    PFN_vkDestroyDebugReportCallbackEXT destroy = (PFN_vkDestroyDebugReportCallbackEXT)
        ((PFN_vkGetInstanceProcAddr)get)(inst, "vkDestroyDebugReportCallbackEXT");
    destroy(inst, listener, 0);
    return reports;
}
int _fltused;
int start(void *m, unsigned r, void *x) { return 1; }