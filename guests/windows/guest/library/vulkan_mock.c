/* Counting loader. Never link Vulkan here: all calls must use these tables. */
#include "vkprobe.h"
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

static VkDebugReportCallbackCreateInfoEXT saved;
static vkprobe_instance *a;
static unsigned creates, destroys, dispatches, queues;
static VkResult create(VkInstance inst, const VkDebugReportCallbackCreateInfoEXT *ci,
                       const VkAllocationCallbacks *alloc, VkDebugReportCallbackEXT *out)
{
    assert((uintptr_t)inst == 10 && !alloc && !ci->pNext);
    assert(ci->sType == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT);
    assert(ci->flags == VK_DEBUG_REPORT_WARNING_BIT_EXT && ci->pfnCallback);
    saved = *ci;
    *out = (VkDebugReportCallbackEXT)(uintptr_t)++creates;
    return VK_SUCCESS;
}
static void destroy(VkInstance inst, VkDebugReportCallbackEXT cb, const VkAllocationCallbacks *alloc)
{
    assert((uintptr_t)inst == 10 && !alloc && (uintptr_t)cb == creates);
    ++destroys;
}
static void *report(void *arg)
{
    const VkDebugReportCallbackCreateInfoEXT *ci = arg;
    errno = ERANGE;
    assert(!ci->pfnCallback(VK_DEBUG_REPORT_WARNING_BIT_EXT, VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_EXT,
                            0x100000007ULL, 37, -8, "layer", "report", ci->pUserData));
    assert(errno == ERANGE);
    return NULL;
}
static void dispatch(VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z)
{
    assert((uintptr_t)cmd == 30 && x == 2 && y == 3 && z == 4);
    ++dispatches;
    assert(vkprobe_close(a) == VKPROBE_BUSY);
    report(&saved);
}
static PFN_vkVoidFunction gipa(VkInstance i, const char *name)
{
    if (i && !strcmp(name, "vkCreateDebugReportCallbackEXT")) return (PFN_vkVoidFunction)create;
    if (i && !strcmp(name, "vkDestroyDebugReportCallbackEXT")) return (PFN_vkVoidFunction)destroy;
    return NULL;
}
static void get_queue(VkDevice d, uint32_t family, uint32_t index, VkQueue *out)
{
    assert((uintptr_t)d == 20 && family == 2 && index == 3);
    ++queues;
    *out = (VkQueue)(uintptr_t)40;
}
static unsigned char mapped[128];
static unsigned flushed, invalidated;

static VkResult map_memory(VkDevice dev, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size,
                           VkMemoryMapFlags flags, void **p)
{
    assert((uintptr_t)dev == 20 && (uintptr_t)m == 40 && off == 64 && size == sizeof mapped && !flags);
    *p = mapped;
    return VK_SUCCESS;
}

static void unmap_memory(VkDevice dev, VkDeviceMemory m)
{
    assert((uintptr_t)dev == 20 && (uintptr_t)m == 40 && mapped[127] == 73);
}

static VkResult flush(VkDevice dev, uint32_t n, const VkMappedMemoryRange *r)
{
    assert((uintptr_t)dev == 20 && n == 1 && (uintptr_t)r->memory == 40 && r->offset == 64 && r->size == 64);
    flushed = mapped[0];
    return VK_SUCCESS;
}

static VkResult invalidate(VkDevice dev, uint32_t n, const VkMappedMemoryRange *r)
{
    assert((uintptr_t)dev == 20 && n == 1 && (uintptr_t)r->memory == 40 && r->offset == 64 && r->size == 64);
    mapped[0] = 87;
    ++invalidated;
    return VK_SUCCESS;
}

static PFN_vkVoidFunction gdpa(VkDevice d, const char *name)
{
    assert((uintptr_t)d == 20);
    if (!strcmp(name, "vkGetDeviceQueue")) return (PFN_vkVoidFunction)get_queue;
    if (!strcmp(name, "vkMapMemory")) return (PFN_vkVoidFunction)map_memory;
    if (!strcmp(name, "vkUnmapMemory")) return (PFN_vkVoidFunction)unmap_memory;
    if (!strcmp(name, "vkFlushMappedMemoryRanges")) return (PFN_vkVoidFunction)flush;
    if (!strcmp(name, "vkInvalidateMappedMemoryRanges")) return (PFN_vkVoidFunction)invalidate;
    return !strcmp(name, "vkCmdDispatch") ? (PFN_vkVoidFunction)dispatch : NULL;
}
int main(void)
{
    vkprobe_config cfg = {.size = sizeof cfg, .version = VKPROBE_ABI,
                          .vk_get_instance_proc_addr = (void (*)(void))gipa,
                          .vk_get_device_proc_addr = (void (*)(void))gdpa};
    assert(!vkprobe_open(&cfg, &a));
    uint64_t (*device_token)(vkprobe_instance *) = dlsym(RTLD_DEFAULT, "vkprobe_vk_device_token");
    assert(device_token && "guest device-token export is missing");
    assert(!device_token(NULL) && !device_token(a));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_INSTANCE, 10));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_DEVICE, 20));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_COMMAND_BUFFER, 30));
    uint64_t get = vkprobe_vk_proc(a, "vkGetInstanceProcAddr"), proc = vkprobe_vk_proc(a, "vkGetDeviceProcAddr"), r;
    uint64_t token = device_token(a);
    assert(token && token != 20 && token == device_token(a));
    const uint64_t *key = vkprobe_guest_ptr(a, token, sizeof *key);
    assert(key && *key == token);
    assert(vkprobe_guest_free(a, token) == VKPROBE_ARGUMENT);
    assert(!vkprobe_call_token_word(a, token, &r) && r == token);
    assert(!vkprobe_call_persistent_map(a, proc, token, 0, &r) && !r);
    assert(!vkprobe_call_persistent_map(a, proc, token, 3, &r) && r);
    unsigned char *retained = vkprobe_guest_ptr(a, r, sizeof mapped);
    assert(retained == mapped);
    assert(!vkprobe_guest_ptr(a, r, sizeof mapped + 1));
    assert(!vkprobe_call_persistent_map(a, proc, token, 1, &r));
    assert(flushed == 61 && "flush must see stores from the current activation");
    assert(invalidated == 1 && r == 87 && "invalidate must refresh the current activation");
    assert(retained[0] == 87);
    assert(!vkprobe_call_persistent_map(a, proc, token, 2, &r) && !r);
    assert(!vkprobe_call_listen(a, get, 10, &r) && r == 1 && creates == 1);
    assert(!vkprobe_call_emit(a, proc, token, 30, &r) && r == 1 && dispatches == 1 && queues == 1);
    pthread_t t;
    assert(!pthread_create(&t, NULL, report, &saved) && !pthread_join(t, NULL));
    assert(vkprobe_close(a) == VKPROBE_BUSY);
    VkDebugReportCallbackCreateInfoEXT stale = saved;
    assert(!vkprobe_call_unlisten(a, get, 10, &r) && r == 2 && destroys == 1);
    assert(!vkprobe_call_listen(a, get, 10, &r) && r == 1 && creates == 2);
    report(&stale);
    assert(!vkprobe_call_unlisten(a, get, 10, &r) && r == 2 && destroys == 2);
    assert(!vkprobe_close(a));
    assert(!device_token(a));
    report(&saved);
    puts("Vulkan mock: nested + foreign-thread debug callbacks, stale tokens rejected, close OK");
}
