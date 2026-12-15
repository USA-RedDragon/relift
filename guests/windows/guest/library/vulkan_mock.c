/* Counting loader. Never link Vulkan here: all calls must use these tables. */
#include "vkprobe.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

static VkDebugReportCallbackCreateInfoEXT saved;
static vkprobe_instance *a;
static unsigned creates, destroys, dispatches;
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
static PFN_vkVoidFunction gdpa(VkDevice d, const char *name)
{
    assert((uintptr_t)d == 20);
    return !strcmp(name, "vkCmdDispatch") ? (PFN_vkVoidFunction)dispatch : NULL;
}
int main(void)
{
    vkprobe_config cfg = {.size = sizeof cfg, .version = VKPROBE_ABI,
                          .vk_get_instance_proc_addr = (void (*)(void))gipa,
                          .vk_get_device_proc_addr = (void (*)(void))gdpa};
    assert(!vkprobe_open(&cfg, &a));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_INSTANCE, 10));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_DEVICE, 20));
    assert(!vkprobe_vk_bind(a, VK_OBJECT_TYPE_COMMAND_BUFFER, 30));
    uint64_t get = vkprobe_vk_proc(a, "vkGetInstanceProcAddr"), proc = vkprobe_vk_proc(a, "vkGetDeviceProcAddr"), r;
    assert(!vkprobe_call_listen(a, get, 10, &r) && r == 1 && creates == 1);
    assert(!vkprobe_call_emit(a, proc, 20, 30, &r) && r == 1 && dispatches == 1);
    pthread_t t;
    assert(!pthread_create(&t, NULL, report, &saved) && !pthread_join(t, NULL));
    assert(vkprobe_close(a) == VKPROBE_BUSY);
    VkDebugReportCallbackCreateInfoEXT stale = saved;
    assert(!vkprobe_call_unlisten(a, get, 10, &r) && r == 2 && destroys == 1);
    assert(!vkprobe_call_listen(a, get, 10, &r) && r == 1 && creates == 2);
    report(&stale);
    assert(!vkprobe_call_unlisten(a, get, 10, &r) && r == 2 && destroys == 2);
    assert(!vkprobe_close(a));
    report(&saved);
    puts("Vulkan mock: nested + foreign-thread debug callbacks, stale tokens rejected, close OK");
}
