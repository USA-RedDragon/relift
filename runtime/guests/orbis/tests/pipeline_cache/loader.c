/** @file loader.c
 * @brief Verify the full header written by lavapipe builds that report only five words.
 */
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <glob.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

static PFN_vkGetDeviceProcAddr device_proc;

static VkResult verified(VkDevice dev, VkPipelineCache cache, size_t *size, void *data)
{
    PFN_vkGetPipelineCacheData real = (PFN_vkGetPipelineCacheData)device_proc(dev, "vkGetPipelineCacheData");
    size_t capacity = data ? *size : 0;
    VkPipelineCacheHeaderVersionOne second;
    if (capacity == sizeof second)
        memset(data, 0xa5, capacity);
    VkResult result = real(dev, cache, size, data);
    if (result == VK_SUCCESS && capacity == sizeof second && *size == 20) {
        size_t n = sizeof second;
        memset(&second, 0x5a, n);
        if (real(dev, cache, &n, &second) != VK_SUCCESS || n != *size || memcmp(&second, data, capacity) ||
            second.headerSize != capacity || second.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
            abort();
        fprintf(stderr, "verified driver cache header: reported=%zu written=%zu\n", n, capacity);
        *size = capacity;
    }
    return result;
}

static void check_default(void)
{
    char pattern[4096];
    glob_t matches = { 0 };
    if (snprintf(pattern, sizeof pattern, "%s/relift/pipeline-cache/vk-*.bin", getenv("XDG_DATA_HOME")) >= (int)sizeof pattern ||
        glob(pattern, 0, NULL, &matches) || matches.gl_pathc != 1)
        abort();
    globfree(&matches);
    fputs("default cache verified\n", stderr);
}

static VkResult create(VkDevice dev, const VkPipelineCacheCreateInfo *info, const VkAllocationCallbacks *alloc,
                       VkPipelineCache *cache)
{
    fprintf(stderr, "INITIAL %zu\n", info->initialDataSize);
    if (getenv("CHECK_DEFAULT") && atexit(check_default))
        abort();
    if (getenv("NO_CACHE") || (info->initialDataSize && getenv("REJECT_INITIAL")))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    PFN_vkCreatePipelineCache real = (PFN_vkCreatePipelineCache)device_proc(dev, "vkCreatePipelineCache");
    return real(dev, info, alloc, cache);
}

static VkResult query(VkDevice dev, VkPipelineCache cache, size_t *size, void *data)
{
    static unsigned serial;
    const char *bytes = getenv("AUTHORED_BYTES");
    if (!bytes)
        return verified(dev, cache, size, data);
    size_t authored = strtoull(bytes, NULL, 10);
    if (!data) {
        *size = authored;
        fprintf(stderr, "QUERY %zu\n", authored);
        return VK_SUCCESS;
    }
    if (*size != authored || authored < 32 || authored > 268435456)
        abort();
    *size = sizeof(VkPipelineCacheHeaderVersionOne);
    if (verified(dev, cache, size, data) || *size != 32)
        abort();
    serial++;
    if (serial == 1 && getenv("RACE_READY")) {
        char signal;
        if (write(atoi(getenv("RACE_READY")), "r", 1) != 1 || read(atoi(getenv("RACE_GO")), &signal, 1) != 1)
            abort();
    }
    if (getenv("CHECK_WRITER")) {
        void (*observe)(unsigned) = dlsym(RTLD_DEFAULT, "observe_writer");
        if (!observe)
            abort();
        observe(serial);
    }
    int tag = getenv("RACE_TAG") ? atoi(getenv("RACE_TAG")) : (int)serial;
    memset((unsigned char *)data + 32, tag, authored - 32);
    *size = authored;
    fprintf(stderr, "SNAPSHOT %u\n", serial);
    return VK_SUCCESS;
}

static long long ns(clockid_t clock)
{
    struct timespec t;
    if (clock_gettime(clock, &t))
        abort();
    return 1000000000LL * t.tv_sec + t.tv_nsec;
}

static void report(const char *kind, VkPipelineCache cache, VkResult result, long long wall, long long process, long long thread)
{
    thread = ns(CLOCK_THREAD_CPUTIME_ID) - thread;
    process = ns(CLOCK_PROCESS_CPUTIME_ID) - process;
    wall = ns(CLOCK_MONOTONIC) - wall;
    fprintf(stderr, "CREATE %s %d %d %lld %lld %lld\n", kind, cache != VK_NULL_HANDLE, result, thread, process, wall);
}

static VkResult Compute(VkDevice dev, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *info,
                       const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    PFN_vkCreateComputePipelines real = (PFN_vkCreateComputePipelines)device_proc(dev, "vkCreateComputePipelines");
    long long wall = ns(CLOCK_MONOTONIC);
    long long process = ns(CLOCK_PROCESS_CPUTIME_ID);
    long long thread = ns(CLOCK_THREAD_CPUTIME_ID);
    VkResult result = real(dev, cache, count, info, alloc, out);
    report("Compute", cache, result, wall, process, thread);
    return result;
}

static VkResult Graphics(VkDevice dev, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo *info,
                       const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    PFN_vkCreateGraphicsPipelines real = (PFN_vkCreateGraphicsPipelines)device_proc(dev, "vkCreateGraphicsPipelines");
    long long wall = ns(CLOCK_MONOTONIC);
    long long process = ns(CLOCK_PROCESS_CPUTIME_ID);
    long long thread = ns(CLOCK_THREAD_CPUTIME_ID);
    VkResult result = real(dev, cache, count, info, alloc, out);
    report("Graphics", cache, result, wall, process, thread);
    return result;
}

static PFN_vkVoidFunction resolve(VkDevice dev, const char *name)
{
    if (!strcmp(name, "vkGetPipelineCacheData"))
        return (PFN_vkVoidFunction)query;
    if (!strcmp(name, "vkCreatePipelineCache"))
        return (PFN_vkVoidFunction)create;
    if (!strcmp(name, "vkCreateComputePipelines"))
        return (PFN_vkVoidFunction)Compute;
    if (!strcmp(name, "vkCreateGraphicsPipelines"))
        return (PFN_vkVoidFunction)Graphics;
    return device_proc(dev, name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    static PFN_vkGetInstanceProcAddr real;
    if (!real) {
        const char *lib = getenv("TEST_VULKAN_LIBRARY");
        void *handle = dlopen(lib && *lib ? lib : "libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!handle || !(real = (PFN_vkGetInstanceProcAddr)dlsym(handle, "vkGetInstanceProcAddr")))
            abort();
    }
    PFN_vkVoidFunction fn = real(instance, name);
    if (fn && !strcmp(name, "vkGetDeviceProcAddr")) {
        device_proc = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)resolve;
    }
    return fn;
}
