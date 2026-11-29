/**
 * @file nvn_vkcalls.c
 * @brief Counts and times the host Vulkan calls that can enter the kernel driver (RELIFT_NVN_VK_CALLS=1).
 *
 * A host profile that shows the replay thread inside the driver's ioctl cannot say which call it was in, as the
 * driver has no frame pointers. The layer owns every call it makes through its function table g.fns, so with the
 * variable set the table's entries for the calls that submit, wait, allocate, map or bind are replaced once, when the
 * table is loaded, by wrappers that read the clock around the real call. With it unset the table is untouched and a
 * call costs what it did. The report line per present lists the calls by total time, for the replay thread (the one
 * that runs the guest's NVN commands) and for all threads.
 */
#include "nvn_vk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief What a thread did in one wrapped entry point. */
typedef struct vkcall_stat {
    uint64_t calls;
    uint64_t ns;
} vkcall_stat;

/** @brief The wrapped entry points' totals: [0] all threads, [1] the replay thread. */
static vkcall_stat stats[2][VKG_COUNT];
/** @brief The real functions behind the wrappers, by command; NULL where the command is not wrapped. */
static void (*real[VKG_COUNT])(void);
static bool installed;
/** @brief Set on the thread that replays NVN commands (see nvn_vkcalls_replay_thread). */
static _Thread_local bool on_replay;

static inline int64_t clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

/** @brief Adds one call of cmd that took ns. */
static inline void note(unsigned cmd, int64_t t0)
{
    uint64_t ns = (uint64_t)(clock_ns() - t0);
    __atomic_fetch_add(&stats[0][cmd].calls, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&stats[0][cmd].ns, ns, __ATOMIC_RELAXED);
    if (on_replay) {
        __atomic_fetch_add(&stats[1][cmd].calls, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&stats[1][cmd].ns, ns, __ATOMIC_RELAXED);
    }
}

/**
 * @brief Defines the wrapper of a command that returns a value: params is the parenthesized parameter list, args the
 * parenthesized names to pass on.
 */
#define WRAP_R(name, ret, params, args)                                                                                \
    static ret w_##name params                                                                                         \
    {                                                                                                                  \
        int64_t t0 = clock_ns();                                                                                       \
        ret res_ = ((PFN_##name)real[VKG_##name]) args;                                                                   \
        note(VKG_##name, t0);                                                                                          \
        return res_;                                                                                                   \
    }
/** @brief Defines the wrapper of a command that returns nothing. */
#define WRAP_V(name, params, args)                                                                                     \
    static void w_##name params                                                                                        \
    {                                                                                                                  \
        int64_t t0 = clock_ns();                                                                                       \
        ((PFN_##name)real[VKG_##name]) args;                                                                           \
        note(VKG_##name, t0);                                                                                          \
    }

#define A VkAllocationCallbacks
WRAP_R(vkQueueSubmit, VkResult, (VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f), (q, n, s, f))
WRAP_R(vkQueueSubmit2, VkResult, (VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f), (q, n, s, f))
WRAP_R(vkWaitForFences, VkResult, (VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t), (d, n, f, all, t))
WRAP_R(vkGetFenceStatus, VkResult, (VkDevice d, VkFence f), (d, f))
WRAP_R(vkWaitSemaphores, VkResult, (VkDevice d, const VkSemaphoreWaitInfo *i, uint64_t t), (d, i, t))
WRAP_R(vkGetSemaphoreCounterValue, VkResult, (VkDevice d, VkSemaphore s, uint64_t *v), (d, s, v))
WRAP_R(vkSignalSemaphore, VkResult, (VkDevice d, const VkSemaphoreSignalInfo *i), (d, i))
WRAP_R(vkQueueWaitIdle, VkResult, (VkQueue q), (q))
WRAP_R(vkDeviceWaitIdle, VkResult, (VkDevice d), (d))
WRAP_R(vkAllocateMemory, VkResult, (VkDevice d, const VkMemoryAllocateInfo *i, const A *a, VkDeviceMemory *m), (d, i, a, m))
WRAP_V(vkFreeMemory, (VkDevice d, VkDeviceMemory m, const A *a), (d, m, a))
WRAP_R(vkMapMemory, VkResult, (VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags f, void **p),
       (d, m, o, n, f, p))
WRAP_V(vkUnmapMemory, (VkDevice d, VkDeviceMemory m), (d, m))
WRAP_R(vkFlushMappedMemoryRanges, VkResult, (VkDevice d, uint32_t n, const VkMappedMemoryRange *r), (d, n, r))
WRAP_R(vkInvalidateMappedMemoryRanges, VkResult, (VkDevice d, uint32_t n, const VkMappedMemoryRange *r), (d, n, r))
WRAP_R(vkCreateBuffer, VkResult, (VkDevice d, const VkBufferCreateInfo *i, const A *a, VkBuffer *b), (d, i, a, b))
WRAP_V(vkDestroyBuffer, (VkDevice d, VkBuffer b, const A *a), (d, b, a))
WRAP_R(vkBindBufferMemory, VkResult, (VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o), (d, b, m, o))
WRAP_R(vkGetBufferDeviceAddress, VkDeviceAddress, (VkDevice d, const VkBufferDeviceAddressInfo *i), (d, i))
WRAP_R(vkCreateImage, VkResult, (VkDevice d, const VkImageCreateInfo *i, const A *a, VkImage *m), (d, i, a, m))
WRAP_V(vkDestroyImage, (VkDevice d, VkImage m, const A *a), (d, m, a))
WRAP_R(vkBindImageMemory, VkResult, (VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o), (d, i, m, o))
WRAP_R(vkCreateImageView, VkResult, (VkDevice d, const VkImageViewCreateInfo *i, const A *a, VkImageView *v), (d, i, a, v))
WRAP_R(vkAllocateDescriptorSets, VkResult, (VkDevice d, const VkDescriptorSetAllocateInfo *i, VkDescriptorSet *s), (d, i, s))
WRAP_V(vkUpdateDescriptorSets,
       (VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c), (d, nw, w, nc, c))
WRAP_R(vkResetCommandPool, VkResult, (VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f), (d, p, f))
WRAP_R(vkBeginCommandBuffer, VkResult, (VkCommandBuffer c, const VkCommandBufferBeginInfo *i), (c, i))
WRAP_R(vkEndCommandBuffer, VkResult, (VkCommandBuffer c), (c))
WRAP_R(vkResetFences, VkResult, (VkDevice d, uint32_t n, const VkFence *f), (d, n, f))
WRAP_R(vkCreateGraphicsPipelines, VkResult,
       (VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const A *a, VkPipeline *p),
       (d, c, n, i, a, p))
WRAP_R(vkCreateComputePipelines, VkResult,
       (VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *i, const A *a, VkPipeline *p),
       (d, c, n, i, a, p))
WRAP_R(vkGetMemoryHostPointerPropertiesEXT, VkResult,
       (VkDevice d, VkExternalMemoryHandleTypeFlagBits t, const void *h, VkMemoryHostPointerPropertiesEXT *p), (d, t, h, p))
WRAP_R(vkGetQueryPoolResults, VkResult,
       (VkDevice d, VkQueryPool p, uint32_t first, uint32_t n, size_t sz, void *data, VkDeviceSize stride, VkQueryResultFlags f),
       (d, p, first, n, sz, data, stride, f))
WRAP_V(vkResetQueryPool, (VkDevice d, VkQueryPool p, uint32_t first, uint32_t n), (d, p, first, n))
WRAP_R(vkQueuePresentKHR, VkResult, (VkQueue q, const VkPresentInfoKHR *i), (q, i))
WRAP_R(vkAcquireNextImageKHR, VkResult, (VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore sem, VkFence f, uint32_t *idx),
       (d, s, t, sem, f, idx))
#undef A

bool nvn_vkcalls_wanted(void)
{
    const char *e = getenv("RELIFT_NVN_VK_CALLS");
    return e && *e && *e != '0';
}

void nvn_vkcalls_replay_thread(void)
{
    on_replay = true;
}

void nvn_vkcalls_install(void)
{
    if (installed)
        return;
#define HOOK(name)                                                                                                     \
    do {                                                                                                               \
        void (*fn)(void) = g.fns.f[VKG_##name];                                                                        \
        if (fn) {                                                                                                      \
            real[VKG_##name] = fn;                                                                                     \
            void (*w)(void) = (void (*)(void))w_##name;                                                                \
            g.fns.f[VKG_##name] = w;                                                                                   \
        }                                                                                                              \
    } while (0)
    HOOK(vkQueueSubmit);
    HOOK(vkQueueSubmit2);
    HOOK(vkWaitForFences);
    HOOK(vkGetFenceStatus);
    HOOK(vkWaitSemaphores);
    HOOK(vkGetSemaphoreCounterValue);
    HOOK(vkSignalSemaphore);
    HOOK(vkQueueWaitIdle);
    HOOK(vkDeviceWaitIdle);
    HOOK(vkAllocateMemory);
    HOOK(vkFreeMemory);
    HOOK(vkMapMemory);
    HOOK(vkUnmapMemory);
    HOOK(vkFlushMappedMemoryRanges);
    HOOK(vkInvalidateMappedMemoryRanges);
    HOOK(vkCreateBuffer);
    HOOK(vkDestroyBuffer);
    HOOK(vkBindBufferMemory);
    HOOK(vkGetBufferDeviceAddress);
    HOOK(vkCreateImage);
    HOOK(vkDestroyImage);
    HOOK(vkBindImageMemory);
    HOOK(vkCreateImageView);
    HOOK(vkAllocateDescriptorSets);
    HOOK(vkUpdateDescriptorSets);
    HOOK(vkResetCommandPool);
    HOOK(vkBeginCommandBuffer);
    HOOK(vkEndCommandBuffer);
    HOOK(vkResetFences);
    HOOK(vkCreateGraphicsPipelines);
    HOOK(vkCreateComputePipelines);
    HOOK(vkGetMemoryHostPointerPropertiesEXT);
    HOOK(vkGetQueryPoolResults);
    HOOK(vkResetQueryPool);
    HOOK(vkQueuePresentKHR);
    HOOK(vkAcquireNextImageKHR);
#undef HOOK
    installed = true;
}

bool nvn_vkcalls_installed(void)
{
    return installed;
}

bool nvn_vkcalls_total(const char *name, bool replay_only, uint64_t *calls, double *ns)
{
    for (unsigned i = 0; i < VKG_COUNT; i++)
        if (real[i] && !strcmp(vkg_cmds[i].name, name)) {
            *calls = __atomic_load_n(&stats[replay_only][i].calls, __ATOMIC_RELAXED);
            *ns = (double)__atomic_load_n(&stats[replay_only][i].ns, __ATOMIC_RELAXED);
            return true;
        }
    return false;
}

void nvn_vkcalls_reset(void)
{
    memset(stats, 0, sizeof stats);
}

/** @brief Logs one line of the top calls by time of one thread set, since last (which it then updates). */
static void report_set(const char *who, vkcall_stat *last, const vkcall_stat *now, double frames)
{
    vkcall_stat d[VKG_COUNT];
    for (unsigned i = 0; i < VKG_COUNT; i++) {
        d[i].calls = now[i].calls - last[i].calls;
        d[i].ns = now[i].ns - last[i].ns;
        last[i] = now[i];
    }
    char line[1200];
    size_t l = 0;
    for (int shown = 0; shown < 15; shown++) {
        unsigned best = 0;
        for (unsigned i = 1; i < VKG_COUNT; i++)
            if (d[i].ns > d[best].ns)
                best = i;
        if (!d[best].calls)
            break;
        if (l + 80 >= sizeof line)
            break;
        l += (size_t)snprintf(line + l, sizeof line - l, "%s%s %.1f calls %.3f ms", l ? "; " : "", vkg_cmds[best].name,
                              (double)d[best].calls / frames, (double)d[best].ns / 1e6 / frames);
        d[best].calls = 0;
        d[best].ns = 0;
    }
    rl_log(RL_LOG_INFO, "nvn", "vk calls per present (%s): %s", who, l ? line : "none");
}

void nvn_vkcalls_report(double frames)
{
    if (!installed || frames <= 0)
        return;
    static vkcall_stat last[2][VKG_COUNT];
    vkcall_stat snap[2][VKG_COUNT];
    for (unsigned t = 0; t < 2; t++)
        for (unsigned i = 0; i < VKG_COUNT; i++) {
            snap[t][i].calls = __atomic_load_n(&stats[t][i].calls, __ATOMIC_RELAXED);
            snap[t][i].ns = __atomic_load_n(&stats[t][i].ns, __ATOMIC_RELAXED);
        }
    report_set("replay thread", last[1], snap[1], frames);
    report_set("all threads", last[0], snap[0], frames);
}
