/* Vulkan integration fixture: cached instance dispatch must isolate devices. */
#define _GNU_SOURCE
#include "vkdev.c"
#include <vulkan/vulkan.h>

#define HANDLE(p) ((rlvk_handle)(uintptr_t)(p))
#define OK(call) assert((call) == VK_SUCCESS)

enum { SHARED, MIDDLE, WAITER, REPLACEMENT, DEVICE_COUNT };
static VkDevice devices[DEVICE_COUNT];
static VkQueue queues[DEVICE_COUNT];
static VkFence fences[DEVICE_COUNT];
static bool destroyed[DEVICE_COUNT];
static VkPhysicalDevice physical;
static VkInstance instance;
static pthread_barrier_t wait_barrier;
static bool inject_middle_loss;
static bool inject_shared_submit_loss;
static __typeof__(&checked_WaitForFences) wait_fences;

static rlvk_result RLVK_CALL owned_submit(rlvk_handle queue, uint32_t count,
                                         const void *submits, rlvk_handle fence)
{
    (void)count;
    (void)submits;
    (void)fence;
    assert(queue == HANDLE(queues[SHARED]));
    return inject_shared_submit_loss ? VK_ERROR_DEVICE_LOST : VK_TIMEOUT;
}

static rlvk_result RLVK_CALL foreign_submit(rlvk_handle queue, uint32_t count,
                                           const void *submits, rlvk_handle fence)
{
    (void)count;
    (void)submits;
    (void)fence;
    assert(queue == HANDLE(queues[MIDDLE]));
    return VK_ERROR_DEVICE_LOST;
}

static rlvk_result RLVK_CALL queue_idle(rlvk_handle queue)
{
    if (inject_middle_loss && queue == HANDLE(queues[MIDDLE]))
        return VK_ERROR_DEVICE_LOST;
    return vkQueueWaitIdle((VkQueue)(uintptr_t)queue);
}

static rlvk_result RLVK_CALL device_idle(rlvk_handle device)
{
    if (inject_middle_loss && device == HANDLE(devices[MIDDLE]))
        return VK_ERROR_DEVICE_LOST;
    return vkDeviceWaitIdle((VkDevice)(uintptr_t)device);
}

static rlvk_result RLVK_CALL gated_wait(rlvk_handle device, uint32_t count,
                                       const rlvk_handle *fences_arg, uint32_t all,
                                       uint64_t timeout)
{
    assert(device == HANDLE(devices[WAITER]) && count == 1);
    pthread_barrier_wait(&wait_barrier);
    pthread_barrier_wait(&wait_barrier);
    VkFence fence = (VkFence)(uintptr_t)*fences_arg;
    return vkWaitForFences((VkDevice)(uintptr_t)device, count, &fence, all, timeout);
}

static rlvk_proc RLVK_CALL instance_proc(rlvk_handle handle, const char *name)
{
    assert(handle == HANDLE(instance));
    if (!strcmp(name, "vkQueueWaitIdle")) return (rlvk_proc)queue_idle;
    if (!strcmp(name, "vkDeviceWaitIdle")) return (rlvk_proc)device_idle;
    if (!strcmp(name, "vkWaitForFences")) return (rlvk_proc)gated_wait;
    if (!strcmp(name, "vkQueueSubmit2")) return (rlvk_proc)foreign_submit;
    return vkGetInstanceProcAddr(instance, name);
}

static rlvk_proc RLVK_CALL device_proc(rlvk_handle handle, const char *name)
{
    if (handle == HANDLE(devices[SHARED]) && !strcmp(name, "vkQueueSubmit2")) return (rlvk_proc)owned_submit;
    return vkGetDeviceProcAddr((VkDevice)(uintptr_t)handle, name);
}

static void create_device(unsigned slot, uint32_t family)
{
    float priority = 1;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo create = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
    };
    VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    OK(vkCreateDevice(physical, &create, NULL, &devices[slot]));
    vkGetDeviceQueue(devices[slot], family, 0, &queues[slot]);
    OK(vkCreateFence(devices[slot], &fence, NULL, &fences[slot]));
    OK(vkQueueSubmit(queues[slot], 0, NULL, fences[slot]));
}

static void destroy_device(unsigned slot)
{
    assert(!destroyed[slot]);
    OK(vkWaitForFences(devices[slot], 1, &fences[slot], VK_TRUE, 2000000000));
    OK(vkGetFenceStatus(devices[slot], fences[slot]));
    vkDestroyFence(devices[slot], fences[slot], NULL);
    vkDestroyDevice(devices[slot], NULL);
    destroyed[slot] = true;
}

static void *wait_on_third_device(void *unused)
{
    (void)unused;
    rlvk_handle fence = HANDLE(fences[WAITER]);
    OK(wait_fences(HANDLE(devices[WAITER]), 1, &fence, VK_TRUE, 2000000000));
    return NULL;
}

int main(void)
{
    VkInstanceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    OK(vkCreateInstance(&create, NULL, &instance));
    uint32_t count = 0;
    OK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    assert(count != 0);
    VkPhysicalDevice *available = calloc(count, sizeof(*available));
    assert(available != NULL);
    OK(vkEnumeratePhysicalDevices(instance, &count, available));
    physical = available[0];
    free(available);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    assert(families != NULL);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    free(families);
    assert(family < count);

    /* Cache instance entries before publishing the singleton and its queues. */
    driver_instance = instance_proc;
    driver_device = device_proc;
    shared_instance = HANDLE(instance);
    __typeof__(&checked_QueueWaitIdle) idle = (__typeof__(idle))checked_gipa(HANDLE(instance), "vkQueueWaitIdle");
    __typeof__(&checked_DeviceWaitIdle) wait_idle = (__typeof__(wait_idle))checked_gipa(HANDLE(instance), "vkDeviceWaitIdle");
    wait_fences = (__typeof__(wait_fences))checked_gipa(HANDLE(instance), "vkWaitForFences");
    __typeof__(&checked_QueueSubmit2) submit = (__typeof__(submit))checked_gipa(HANDLE(instance), "vkQueueSubmit2");
    for (unsigned slot = SHARED; slot <= WAITER; ++slot)
        create_device(slot, family);
    g_dev.device = HANDLE(devices[SHARED]);
    g_dev.queue = g_dev.guest_queue = HANDLE(queues[SHARED]);
    load_checked(g_dev.device);
    queues_ready = true;
    /* Explicitly own the shared queue before trying the protected submit. */
    assert(submit(HANDLE(queues[SHARED]), 0, NULL, 0) == VK_TIMEOUT);
    assert(submit(HANDLE(queues[MIDDLE]), 0, NULL, 0) == VK_ERROR_DEVICE_LOST);
    assert(!rl_vkdev_lost());

    inject_middle_loss = true;
    for (unsigned slot = SHARED; slot <= WAITER; ++slot) {
        VkResult expected = slot == MIDDLE ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
        assert(idle(HANDLE(queues[slot])) == expected);
        assert(wait_idle(HANDLE(devices[slot])) == expected);
        assert(!rl_vkdev_lost());
    }
    inject_middle_loss = false;

    pthread_t thread;
    assert(!pthread_barrier_init(&wait_barrier, NULL, 2));
    assert(!pthread_create(&thread, NULL, wait_on_third_device, NULL));
    pthread_barrier_wait(&wait_barrier);
    destroy_device(MIDDLE);
    create_device(REPLACEMENT, family);
    OK(idle(HANDLE(queues[REPLACEMENT])));
    OK(wait_idle(HANDLE(devices[REPLACEMENT])));
    pthread_barrier_wait(&wait_barrier);
    assert(!pthread_join(thread, NULL));
    assert(!pthread_barrier_destroy(&wait_barrier));
    assert(!rl_vkdev_lost());
    inject_shared_submit_loss = true;
    assert(submit(HANDLE(queues[SHARED]), 0, NULL, 0) == VK_ERROR_DEVICE_LOST);
    assert(rl_vkdev_lost());

    destroy_device(REPLACEMENT);
    destroy_device(WAITER);
    destroy_device(SHARED);
    for (unsigned slot = 0; slot < DEVICE_COUNT; ++slot)
        assert(destroyed[slot]);
    vkDestroyInstance(instance, NULL);
    puts("three Vulkan devices: middle loss isolated; replacement during foreign wait passed");
    return 0;
}
