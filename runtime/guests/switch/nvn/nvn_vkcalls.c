#include "nvn_memory.h"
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
#include "nvn_attr.h"
#include "crash.h"
#include "vkacct.h"

#include <pthread.h>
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

/** @brief Set on the thread whose frame time is attributed (nvn_attr_thread). */
static _Thread_local bool t_attr;

/** @brief Adds one call of cmd that took ns. */
static inline void note(unsigned cmd, int64_t t0)
{
    int64_t t1 = clock_ns();
    uint64_t ns = (uint64_t)(t1 - t0);
    if (NVN_ATTR_ON() && t_attr)
        nvn_attr_span(cmd, t0, t1);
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
        rl_vkacct_from((uintptr_t)__builtin_return_address(0));                                                       \
        ret res_ = ((PFN_##name)real[VKG_##name]) args;                                                                   \
        rl_vkacct_from(0); /* not every wrapped call is one the accounting counts */                                  \
        note(VKG_##name, t0);                                                                                          \
        return res_;                                                                                                   \
    }
/** @brief Defines the wrapper of a command that returns nothing. */
#define WRAP_V(name, params, args)                                                                                     \
    static void w_##name params                                                                                        \
    {                                                                                                                  \
        int64_t t0 = clock_ns();                                                                                       \
        rl_vkacct_from((uintptr_t)__builtin_return_address(0));                                                       \
        ((PFN_##name)real[VKG_##name]) args;                                                                           \
        rl_vkacct_from(0);                                                                                             \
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
/** @brief Allocations and frees by calling site (return address), for the report: which code allocates per frame. */
typedef struct vkcall_site {
    const void *at;
    uint64_t calls, bytes;
} vkcall_site;
#define SITES 32
static vkcall_site alloc_sites[SITES], free_sites[SITES];

/** @brief Counts one call from at (bytes for allocations) in table t; a full table drops new sites. */
static void site_note(vkcall_site *t, const void *at, uint64_t bytes)
{
    for (unsigned k = 0; k < SITES; k++) {
        const void *cur = __atomic_load_n(&t[k].at, __ATOMIC_ACQUIRE);
        if (!cur) {
            const void *none = NULL;
            if (!__atomic_compare_exchange_n(&t[k].at, &none, at, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
                none != at)
                continue;
            cur = at;
        }
        if (cur == at) {
            __atomic_fetch_add(&t[k].calls, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&t[k].bytes, bytes, __ATOMIC_RELAXED);
            return;
        }
    }
}

typedef struct resident_allocation {
    VkDeviceMemory handle;
    uint64_t bytes;
    unsigned site, type;
    struct resident_allocation *next;
} resident_allocation;

static pthread_mutex_t resident_lock = PTHREAD_MUTEX_INITIALIZER;
static resident_allocation *resident[1024];

static resident_allocation **resident_bucket(VkDeviceMemory handle)
{
    return &resident[((uint64_t)(uintptr_t)handle * UINT64_C(0x9e3779b97f4a7c15)) >> 54];
}

static void resident_add(VkDeviceMemory handle, const void *at, const VkMemoryAllocateInfo *info)
{
    unsigned slot = 0;
    while (slot < SITES && __atomic_load_n(&alloc_sites[slot].at, __ATOMIC_ACQUIRE) != at)
        slot++;
    if (slot == SITES || info->memoryTypeIndex >= VK_MAX_MEMORY_TYPES)
        return;
    resident_allocation *item = malloc(sizeof *item);
    if (!item)
        return;
    resident_allocation **bucket = resident_bucket(handle);
    pthread_mutex_lock(&resident_lock);
    *item = (resident_allocation){ handle, info->allocationSize, slot, info->memoryTypeIndex, *bucket };
    *bucket = item;
    pthread_mutex_unlock(&resident_lock);
}

static void resident_drop(VkDeviceMemory handle)
{
    resident_allocation **link = resident_bucket(handle);
    pthread_mutex_lock(&resident_lock);
    while (*link && (*link)->handle != handle)
        link = &(*link)->next;
    resident_allocation *item = *link;
    if (item)
        *link = item->next;
    pthread_mutex_unlock(&resident_lock);
    free(item);
}

void nvn_vkcalls_resident(char *line, size_t capacity)
{
    if (!capacity)
        return;
    line[0] = 0;
    uint64_t bytes[SITES][VK_MAX_MEMORY_TYPES] = { 0 };
    pthread_mutex_lock(&resident_lock);
    for (unsigned b = 0; b < sizeof resident / sizeof *resident; b++)
        for (resident_allocation *item = resident[b]; item; item = item->next)
            bytes[item->site][item->type] += item->bytes;
    pthread_mutex_unlock(&resident_lock);
    size_t used = 0;
    for (unsigned s = 0; s < SITES; s++) {
        for (unsigned t = 0; t < VK_MAX_MEMORY_TYPES; t++) {
            if (bytes[s][t] < (8u << 20))
                continue;
            const void *at = __atomic_load_n(&alloc_sites[s].at, __ATOMIC_ACQUIRE);
            const char *fn = NULL;
            uintptr_t off = 0;
            uintptr_t rel = rl_crash_os_module_offset(at, &fn, &off);
            int n = snprintf(line + used, capacity - used, "%s%s (0x%llx) type %u %.0f MiB", used ? "; " : "",
                             fn ? fn : "?", (unsigned long long)rel, t, (double)bytes[s][t] / (1u << 20));
            if (n < 0 || (size_t)n >= capacity - used)
                return;
            used += (size_t)n;
        }
    }
}

static VkResult w_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i, const A *a, VkDeviceMemory *m)
{
    const void *at = __builtin_return_address(0);
    site_note(alloc_sites, at, i ? i->allocationSize : 0);
    int64_t t0 = clock_ns();
    VkResult res_ = ((PFN_vkAllocateMemory)real[VKG_vkAllocateMemory])(d, i, a, m);
    note(VKG_vkAllocateMemory, t0);
    if (res_ == VK_SUCCESS && i && m && *m)
        resident_add(*m, at, i);
    return res_;
}

static void w_vkFreeMemory(VkDevice d, VkDeviceMemory m, const A *a)
{
    if (m)
        resident_drop(m);
    site_note(free_sites, __builtin_return_address(0), 0);
    int64_t t0 = clock_ns();
    ((PFN_vkFreeMemory)real[VKG_vkFreeMemory])(d, m, a);
    note(VKG_vkFreeMemory, t0);
}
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
WRAP_V(vkDestroyImageView, (VkDevice d, VkImageView v, const A *a), (d, v, a))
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
WRAP_R(vkFreeDescriptorSets, VkResult, (VkDevice d, VkDescriptorPool p, uint32_t n, const VkDescriptorSet *s), (d, p, n, s))
WRAP_R(vkResetDescriptorPool, VkResult, (VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f), (d, p, f))
/* The command buffer calls, wrapped only for the frame attribution (they are many: each costs two clock reads). */
WRAP_V(vkCmdPipelineBarrier,
       (VkCommandBuffer c, VkPipelineStageFlags s, VkPipelineStageFlags t, VkDependencyFlags dep, uint32_t nm,
        const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i),
       (c, s, t, dep, nm, m, nb, b, ni, i))
WRAP_V(vkCmdPipelineBarrier2, (VkCommandBuffer c, const VkDependencyInfo *i), (c, i))
WRAP_V(vkCmdBindPipeline, (VkCommandBuffer c, VkPipelineBindPoint at, VkPipeline p), (c, at, p))
WRAP_V(vkCmdBindDescriptorSets,
       (VkCommandBuffer c, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s,
        uint32_t nd, const uint32_t *d),
       (c, at, l, first, n, s, nd, d))
WRAP_V(vkCmdPushDescriptorSetKHR,
       (VkCommandBuffer c, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w),
       (c, at, l, set, n, w))
WRAP_V(vkCmdBindVertexBuffers,
       (VkCommandBuffer c, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o), (c, first, n, b, o))
WRAP_V(vkCmdBindIndexBuffer, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t), (c, b, o, t))
WRAP_V(vkCmdPushConstants,
       (VkCommandBuffer c, VkPipelineLayout l, VkShaderStageFlags s, uint32_t off, uint32_t n, const void *v),
       (c, l, s, off, n, v))
WRAP_V(vkCmdDraw, (VkCommandBuffer c, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi), (c, v, i, fv, fi))
WRAP_V(vkCmdDrawIndexed, (VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t fi, int32_t vo, uint32_t fin),
       (c, n, i, fi, vo, fin))
WRAP_V(vkCmdDrawIndirect, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s), (c, b, o, n, s))
WRAP_V(vkCmdDrawIndexedIndirect, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s), (c, b, o, n, s))
WRAP_V(vkCmdDispatch, (VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z), (c, x, y, z))
WRAP_V(vkCmdDispatchIndirect, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o), (c, b, o))
WRAP_V(vkCmdBeginRendering, (VkCommandBuffer c, const VkRenderingInfo *i), (c, i))
WRAP_V(vkCmdEndRendering, (VkCommandBuffer c), (c))
WRAP_V(vkCmdCopyBuffer, (VkCommandBuffer c, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r), (c, s, d, n, r))
WRAP_V(vkCmdCopyBufferToImage,
       (VkCommandBuffer c, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r), (c, s, d, l, n, r))
WRAP_V(vkCmdCopyImageToBuffer,
       (VkCommandBuffer c, VkImage s, VkImageLayout l, VkBuffer d, uint32_t n, const VkBufferImageCopy *r), (c, s, l, d, n, r))
WRAP_V(vkCmdCopyImage,
       (VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r),
       (c, s, sl, d, dl, n, r))
WRAP_V(vkCmdBlitImage,
       (VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r,
        VkFilter f),
       (c, s, sl, d, dl, n, r, f))
WRAP_V(vkCmdUpdateBuffer, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, const void *d), (c, b, o, n, d))
WRAP_V(vkCmdFillBuffer, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t d), (c, b, o, n, d))
WRAP_V(vkCmdClearColorImage,
       (VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r),
       (c, i, l, v, n, r))
WRAP_V(vkCmdClearAttachments,
       (VkCommandBuffer c, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r), (c, na, a, nr, r))
WRAP_V(vkCmdSetViewport, (VkCommandBuffer c, uint32_t first, uint32_t n, const VkViewport *v), (c, first, n, v))
WRAP_V(vkCmdSetScissor, (VkCommandBuffer c, uint32_t first, uint32_t n, const VkRect2D *r), (c, first, n, r))
WRAP_V(vkCmdResetQueryPool, (VkCommandBuffer c, VkQueryPool p, uint32_t first, uint32_t n), (c, p, first, n))
WRAP_V(vkCmdWriteTimestamp, (VkCommandBuffer c, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q), (c, s, p, q))
WRAP_V(vkCmdBeginQuery, (VkCommandBuffer c, VkQueryPool p, uint32_t q, VkQueryControlFlags f), (c, p, q, f))
WRAP_V(vkCmdEndQuery, (VkCommandBuffer c, VkQueryPool p, uint32_t q), (c, p, q))
#undef A

bool nvn_vkcalls_wanted(void)
{
    const char *e = getenv("RELIFT_NVN_VK_CALLS");
    return (e && *e && *e != '0') || nvn_attr_setup();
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
    HOOK(vkDestroyImageView);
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
    HOOK(vkFreeDescriptorSets);
    HOOK(vkResetDescriptorPool);
    if (nvn_attr_setup()) {
        HOOK(vkCmdPipelineBarrier);
        HOOK(vkCmdPipelineBarrier2);
        HOOK(vkCmdBindPipeline);
        HOOK(vkCmdBindDescriptorSets);
        HOOK(vkCmdPushDescriptorSetKHR);
        HOOK(vkCmdBindVertexBuffers);
        HOOK(vkCmdBindIndexBuffer);
        HOOK(vkCmdPushConstants);
        HOOK(vkCmdDraw);
        HOOK(vkCmdDrawIndexed);
        HOOK(vkCmdDrawIndirect);
        HOOK(vkCmdDrawIndexedIndirect);
        HOOK(vkCmdDispatch);
        HOOK(vkCmdDispatchIndirect);
        HOOK(vkCmdBeginRendering);
        HOOK(vkCmdEndRendering);
        HOOK(vkCmdCopyBuffer);
        HOOK(vkCmdCopyBufferToImage);
        HOOK(vkCmdCopyImageToBuffer);
        HOOK(vkCmdCopyImage);
        HOOK(vkCmdBlitImage);
        HOOK(vkCmdUpdateBuffer);
        HOOK(vkCmdFillBuffer);
        HOOK(vkCmdClearColorImage);
        HOOK(vkCmdClearAttachments);
        HOOK(vkCmdSetViewport);
        HOOK(vkCmdSetScissor);
        HOOK(vkCmdResetQueryPool);
        HOOK(vkCmdWriteTimestamp);
        HOOK(vkCmdBeginQuery);
        HOOK(vkCmdEndQuery);
    }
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

/**
 * @brief Logs the busiest calling sites of name in t since the last report, per present: the function that called
 * (from the host OS's symbols) and its offset, so addr2line can name the line.
 */
static void sites_report(const char *name, vkcall_site *t, double frames)
{
    static uint64_t last_calls[2][SITES];
    unsigned which = t == alloc_sites ? 0 : 1;
    char line[1600];
    size_t o = 0;
    for (unsigned k = 0; k < SITES && o < sizeof line - 160; k++) {
        const void *at = __atomic_load_n(&t[k].at, __ATOMIC_ACQUIRE);
        if (!at)
            break;
        uint64_t c = __atomic_load_n(&t[k].calls, __ATOMIC_RELAXED);
        uint64_t n = c - last_calls[which][k];
        last_calls[which][k] = c;
        if (!n)
            continue;
        const char *fn = NULL;
        uintptr_t off = 0;
        uintptr_t rel = rl_crash_os_module_offset(at, &fn, &off);
        fn = fn ? fn : "?";
        o += (size_t)snprintf(line + o, sizeof line - o, "%s%s+0x%llx (0x%llx) %.1f", o ? "; " : "", fn,
                              (unsigned long long)off, (unsigned long long)rel, (double)n / frames);
    }
    if (o)
        rl_log(RL_LOG_INFO, "nvn", "%s per present by site: %s", name, line);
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
    sites_report("vkAllocateMemory", alloc_sites, frames);
    sites_report("vkFreeMemory", free_sites, frames);
    char memory[2000];
    nvn_vkcalls_resident(memory, sizeof memory);
    if (memory[0])
        rl_log(RL_LOG_INFO, "nvn", "device memory alive by site and type: %s", memory);
    nvn_attr_report();
}

/* ---- Frame time attribution of the render thread (nvn_attr.h) ---- */

/** @brief Phases with a name: at most this many distinct ones. */
#define ATTR_PHASES 256
/** @brief Parts: the Vulkan commands, then idle, lock, then the phases. */
#define P_IDLE VKG_COUNT
#define P_LOCK (VKG_COUNT + 1)
#define P_PH0 (VKG_COUNT + 2)
#define ATTR_PARTS (P_PH0 + ATTR_PHASES)
/** @brief Arms: 0 and 1 of an A/B, 2 without one. */
#define ARMS 3

int nvn_attr_active = -1;
static const char *ph_name[ATTR_PHASES];
static unsigned ph_used;
/** @brief Phases that are GPU waits ('gpu wait in <phase>', attr_wait_part): on the frame's GPU part, not busy. */
static bool ph_gpu[ATTR_PHASES];
/** @brief Per phase: the part its GPU waits go to (0: not made yet, ~0u: the wait's own Vulkan entry). */
static unsigned ph_wait[ATTR_PHASES];
static pthread_mutex_t attr_mu = PTHREAD_MUTEX_INITIALIZER;
/** @brief Per arm: totals since the start (or the last nvn_attr_force), and the totals at the last report. */
static struct {
    nvn_attr_totals t;
    uint64_t ns[ATTR_PARTS], n[ATTR_PARTS];
} tot[ARMS], tot_last[ARMS];
static FILE *attr_csv;
static char attr_csv_path[512];
static const char *spin_phase;
static int64_t spin_ns;
/** @brief The clock read's own cost in ns (measured at setup): what the wrappers add per call. */
static double clock_cost_ns;
/** @brief Bumped by nvn_attr_force: the attributed thread drops the frame it has in progress. */
static unsigned attr_gen;

/** @brief The attributed thread's frame so far: ns and entries per part since its last present, the clock mark, the
 * phase stack (part numbers, innermost last), its last present and thread CPU then, and the attr_gen it counts for. */
typedef struct attr_thread {
    uint64_t ns[ATTR_PARTS], n[ATTR_PARTS];
    int64_t mark, last_present, cpu0;
    uint64_t ic0[2];
    unsigned stack[32];
    unsigned depth, gen;
    /** @brief Per stack level: whether the level's code has made a mark (nvn_attr_mark) since it began. */
    uint64_t marked;
    uint64_t item_ns[ATTR_PARTS], item_n[ATTR_PARTS];
    unsigned dirty[ATTR_PARTS], ndirty;
    bool in_item, waited;
    int64_t item_t0, item_cpu0;
    uint64_t item_seq, item_pool, item_start, presents;
    uint32_t item_cmds, item_place;
    const char *item_entry;
} attr_thread;

static FILE *items_f;
static int64_t items_min_ns = 500000;

static _Thread_local attr_thread *A_t;

static inline void acc(unsigned p, uint64_t ns, uint64_t cnt)
{
    A_t->ns[p] += ns;
    A_t->n[p] += cnt;
    if (A_t->in_item) {
        if (!A_t->item_ns[p] && !A_t->item_n[p])
            A_t->dirty[A_t->ndirty++] = p;
        A_t->item_ns[p] += ns;
        A_t->item_n[p] += cnt;
    }
}

static unsigned ph_between = ~0u;

static int64_t thread_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

/** @brief The part of phase name (a string literal: compared by address, then by text), made on first use. */
static unsigned ph_part(const char *name)
{
    /* A per-thread direct-mapped memo by address, so a phase or mark costs the same however many names exist (the
     * scan below grows with every name, and its time lands in the part before the mark). */
    static _Thread_local const char *memo_k[256];
    static _Thread_local unsigned memo_v[256];
    unsigned h = (unsigned)(((uintptr_t)name >> 3) ^ ((uintptr_t)name >> 11)) & 255u;
    if (memo_k[h] == name)
        return memo_v[h];
    unsigned n = __atomic_load_n(&ph_used, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < n; i++)
        if (ph_name[i] == name) {
            memo_k[h] = name;
            memo_v[h] = P_PH0 + i;
            return P_PH0 + i;
        }
    pthread_mutex_lock(&attr_mu);
    unsigned i = 0;
    for (; i < ph_used; i++)
        if (!strcmp(ph_name[i], name))
            break;
    if (i == ph_used && ph_used < ATTR_PHASES) {
        ph_name[ph_used] = name;
        __atomic_store_n(&ph_used, ph_used + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&attr_mu);
    return i < ATTR_PHASES ? P_PH0 + i : P_PH0 + ATTR_PHASES - 1;
}

static const char *part_name(unsigned p)
{
    if (p < VKG_COUNT)
        return vkg_cmds[p].name ? vkg_cmds[p].name : "vk?";
    if (p == P_IDLE)
        return "wait: no job posted (game)";
    if (p == P_LOCK)
        return "wait: nvn lock held by a game thread";
    return p - P_PH0 < ph_used ? ph_name[p - P_PH0] : "?";
}

/** @brief 0 game, 1 GPU, 2 display, 3 busy: what a part is on the critical path. */
static int part_kind(unsigned p)
{
    if (p == P_IDLE || p == P_LOCK)
        return 0;
    if (p >= P_PH0 && p - P_PH0 < ATTR_PHASES && ph_gpu[p - P_PH0])
        return 1;
    if (p == VKG_vkWaitForFences || p == VKG_vkWaitSemaphores || p == VKG_vkQueueWaitIdle || p == VKG_vkDeviceWaitIdle)
        return 1;
    if (p == VKG_vkQueuePresentKHR || p == VKG_vkAcquireNextImageKHR)
        return 2;
    return 3;
}

bool nvn_attr_setup(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return false;
#else
    if (nvn_attr_active >= 0)
        return nvn_attr_active > 0;
    const char *e = getenv("RELIFT_NVN_FRAME_ATTR");
    int on = e && *e && strcmp(e, "0");
    if (on) {
        ph_between = ph_part("between jobs");
        const char *c = getenv("RELIFT_NVN_ATTR_CSV");
        if (c && *c) {
            snprintf(attr_csv_path, sizeof attr_csv_path, "%s", c);
            attr_csv = fopen(c, "w");
        }
        if (attr_csv)
            fprintf(attr_csv, "present,arm,frame_ns,game_ns,gpu_ns,display_ns,busy_ns,cpu_ns,civ_ns,civ_n,ads_ns,ads_n,"
                              "uds_ns,uds_n,bar_ns,bar_n,wrapped_n,idle_ns,lock_ns,draw_n,insns,cycles\n");
        const char *it = getenv("RELIFT_NVN_ATTR_ITEMS");
        if (it && *it && strlen(it) < 512) {
            char ip[512];
            snprintf(ip, sizeof ip, "%s", it);
            char *c2 = strrchr(ip, ':');
            if (c2 && c2[1] && !c2[1 + strspn(c2 + 1, "0123456789")]) {
                uint64_t us = strtoull(c2 + 1, NULL, 10);
                items_min_ns = us > INT64_MAX / 1000 ? INT64_MAX : (int64_t)us * 1000;
                *c2 = 0;
            }
            items_f = fopen(ip, "w");
            if (items_f)
                fprintf(items_f, "# present place seq entry cmds pool start waited_begin waited_end ms cpu_ms | part ms n ...\n");
        }
        const char *s = getenv("RELIFT_NVN_ATTR_SPIN");
        const char *colon = s ? strchr(s, ':') : NULL;
        if (colon && colon > s) {
            static char name[64];
            size_t len = (size_t)(colon - s) < sizeof name - 1 ? (size_t)(colon - s) : sizeof name - 1;
            memcpy(name, s, len);
            name[len] = 0;
            spin_phase = name;
            spin_ns = (int64_t)atoll(colon + 1) * 1000;
        }
        int64_t t0 = clock_ns();
        for (int i = 0; i < 100000; i++)
            (void)clock_ns();
        clock_cost_ns = (double)(clock_ns() - t0) / 100000.0;
        rl_log(RL_LOG_INFO, "nvn",
               "frame attribution on: render thread time per present split into game / GPU / display / busy; a clock "
               "read costs %.1f ns%s%s",
               clock_cost_ns, spin_phase ? ", spin in phase " : "", spin_phase ? spin_phase : "");
    }
    __atomic_store_n(&nvn_attr_active, on, __ATOMIC_RELEASE);
    return on;
#endif
}

void nvn_attr_force(int on)
{
    if (on)
        ph_between = ph_part("between jobs");
    pthread_mutex_lock(&attr_mu);
    memset(tot, 0, sizeof tot);
    memset(tot_last, 0, sizeof tot_last);
    pthread_mutex_unlock(&attr_mu);
    __atomic_add_fetch(&attr_gen, 1, __ATOMIC_RELEASE);
    nvn_attr_active = on ? 1 : 0;
}

void nvn_attr_spin_set(const char *phase, int64_t ns)
{
    spin_phase = phase;
    spin_ns = ns;
}

void nvn_attr_thread(void)
{
    if (nvn_attr_active <= 0)
        return;
    if (!A_t)
        A_t = calloc(1, sizeof *A_t);
    if (!A_t)
        return;
    memset(A_t, 0, sizeof *A_t);
    A_t->mark = clock_ns();
    A_t->cpu0 = thread_cpu_ns();
    A_t->gen = __atomic_load_n(&attr_gen, __ATOMIC_ACQUIRE);
    t_attr = true;
}

/** @brief Charges the time from the mark to now to the innermost phase (or 'between jobs'). */
static inline void charge(int64_t now)
{
    unsigned p = A_t->depth ? A_t->stack[(A_t->depth > 32 ? 32 : A_t->depth) - 1] : ph_between;
    if (now > A_t->mark) {
        acc(p, (uint64_t)(now - A_t->mark), 0);
        A_t->mark = now;
    }
}

/**
 * @brief The part a GPU wait (part_kind 1) made inside phase q goes to: for a submit phase ('submit: ...' or the
 * set's own 'replay: submit'), its own
 * 'gpu wait in <phase>' part (on the frame's GPU part), so a submit's slot wait shows per kind of submit; for any
 * other phase, the wait's Vulkan entry.
 */
static unsigned attr_wait_part(unsigned p, unsigned q)
{
    if (q < P_PH0 || q - P_PH0 >= ATTR_PHASES)
        return p;
    unsigned i = q - P_PH0;
    if (!ph_wait[i]) {
        const char *name = ph_name[i];
        ph_wait[i] = ~0u;
        if (name && (!strncmp(name, "submit:", 7) || !strcmp(name, "replay: submit"))) {
            char buf[96];
            snprintf(buf, sizeof buf, "gpu wait in %s", name);
            char *s = strdup(buf);
            unsigned w = s ? ph_part(s) : 0;
            if (w >= P_PH0 && w - P_PH0 < ATTR_PHASES) {
                ph_gpu[w - P_PH0] = true;
                ph_wait[i] = w;
            }
        }
    }
    return ph_wait[i] == ~0u ? p : ph_wait[i];
}

void nvn_attr_span(unsigned part, int64_t t0, int64_t t1)
{
    if (!t_attr || !A_t)
        return;
    unsigned p = part == NVN_ATTR_IDLE ? P_IDLE : part == NVN_ATTR_LOCK ? P_LOCK : part;
    if (p >= ATTR_PARTS)
        return;
    if (p < VKG_COUNT && part_kind(p) == 1 && A_t->depth && A_t->depth <= 32)
        p = attr_wait_part(p, A_t->stack[A_t->depth - 1]);
    if (t0 < A_t->mark)
        t0 = A_t->mark;
    if (p < VKG_COUNT && A_t->depth && A_t->depth <= 64 && (A_t->marked >> (A_t->depth - 1) & 1)) {
        /* In code split by marks: the time since the last mark leads up to this call, so it is the call's own
         * segment ('to vkX'), not the phase's. */
        static const char *to[VKG_COUNT];
        if (!to[p]) {
            char buf[96];
            snprintf(buf, sizeof buf, "to %s", vkg_cmds[p].name ? vkg_cmds[p].name : "vk?");
            to[p] = strdup(buf);
        }
        if (to[p] && t0 > A_t->mark) {
            unsigned q = ph_part(to[p]);
            acc(q, (uint64_t)(t0 - A_t->mark), 1);
            A_t->mark = t0;
        }
    }
    charge(t0);
    acc(p, t1 > t0 ? (uint64_t)(t1 - t0) : 0, 1);
    if (t1 > t0)
        A_t->mark = t1;
}

void nvn_attr_span_ending_now(unsigned part, int64_t ns)
{
    if (!t_attr)
        return;
    int64_t now = clock_ns();
    nvn_attr_span(part, now - (ns > 0 ? ns : 0), now);
}

void nvn_attr_begin(const char *phase)
{
    if (!t_attr || !A_t)
        return;
    unsigned p = ph_part(phase);
    charge(clock_ns());
    if (A_t->depth < sizeof A_t->stack / sizeof *A_t->stack)
        A_t->stack[A_t->depth] = p;
    if (A_t->depth < 64)
        A_t->marked &= ~(1ull << A_t->depth);
    A_t->depth++;
    acc(p, 0, 1);
    if (__builtin_expect(spin_ns > 0, 0) && spin_phase && !strcmp(spin_phase, phase)) {
        int64_t until = clock_ns() + spin_ns;
        while (clock_ns() < until)
            ;
        charge(clock_ns()); /* the spin is the phase's own time, not the next mark's segment */
    }
}

void nvn_attr_mark(const char *segment)
{
    if (nvn_vk_range_worker())
        return;
    if (!t_attr || !A_t)
        return;
    unsigned p = ph_part(segment);
    if (A_t->depth && A_t->depth <= 64)
        A_t->marked |= 1ull << (A_t->depth - 1);
    int64_t now = clock_ns();
    acc(p, now > A_t->mark ? (uint64_t)(now - A_t->mark) : 0, 1);
    if (now > A_t->mark)
        A_t->mark = now;
}

/** @brief Sampled pump pieces (nvn_attr_sample): ns and samples per part since the last report, all arms together. */
static uint64_t samp_ns[ATTR_PARTS], samp_n[ATTR_PARTS], samp_presents[ARMS];

void nvn_attr_sample(const char *piece, int64_t ns)
{
    if (!t_attr || !A_t)
        return;
    unsigned p = ph_part(piece);
    samp_ns[p] += (uint64_t)(ns > 0 ? ns : 0);
    samp_n[p]++;
}

#if defined(__linux__) && !defined(__ANDROID__)
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

/** @brief The calling thread's user-mode instructions and cycles so far (zeros without counters). */
static void thread_insns_cycles(uint64_t out[2])
{
    out[0] = out[1] = 0;
#if defined(__linux__) && !defined(__ANDROID__)
    static _Thread_local int fd[2] = { -2, -2 };
    for (int i = 0; i < 2; i++) {
        if (fd[i] == -2) {
            struct perf_event_attr a = { .type = PERF_TYPE_HARDWARE, .size = sizeof a,
                                         .config = i ? PERF_COUNT_HW_CPU_CYCLES : PERF_COUNT_HW_INSTRUCTIONS,
                                         .exclude_kernel = 1, .exclude_hv = 1 };
            fd[i] = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        }
        if (fd[i] >= 0 && read(fd[i], &out[i], sizeof out[i]) != (ssize_t)sizeof out[i])
            out[i] = 0;
    }
#endif
}

void nvn_attr_end(void)
{
    if (!t_attr || !A_t || !A_t->depth)
        return;
    charge(clock_ns());
    A_t->depth--;
}

void nvn_attr_present(int arm)
{
    if (!t_attr || !A_t)
        return;
    int64_t now = clock_ns();
    charge(now);
    int64_t cpu = thread_cpu_ns();
    uint64_t ic[2];
    thread_insns_cycles(ic);
    unsigned gen = __atomic_load_n(&attr_gen, __ATOMIC_ACQUIRE);
    if (A_t->gen != gen) {
        A_t->gen = gen;
        A_t->last_present = 0;
    }
    if (A_t->last_present) {
        uint64_t k[4] = { 0, 0, 0, 0 }, frame = 0, wrapped = 0;
        for (unsigned p = 0; p < ATTR_PARTS; p++) {
            k[part_kind(p)] += A_t->ns[p];
            frame += A_t->ns[p];
            if (p < VKG_COUNT)
                wrapped += A_t->n[p];
        }
        int a = arm == 0 || arm == 1 ? arm : 2;
        pthread_mutex_lock(&attr_mu);
        tot[a].t.presents++;
        tot[a].t.frame_ns += frame;
        tot[a].t.game_ns += k[0];
        tot[a].t.gpu_ns += k[1];
        tot[a].t.display_ns += k[2];
        tot[a].t.busy_ns += k[3];
        tot[a].t.cpu_ns += (uint64_t)(cpu - A_t->cpu0);
        for (unsigned p = 0; p < ATTR_PARTS; p++) {
            tot[a].ns[p] += A_t->ns[p];
            tot[a].n[p] += A_t->n[p];
        }
        uint64_t present = tot[0].t.presents + tot[1].t.presents + tot[2].t.presents;
        pthread_mutex_unlock(&attr_mu);
        if (attr_csv)
            fprintf(attr_csv, "%llu,%d,%llu,%llu,%llu,%llu,%llu,%lld,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                    (unsigned long long)present, arm, (unsigned long long)frame, (unsigned long long)k[0],
                    (unsigned long long)k[1], (unsigned long long)k[2], (unsigned long long)k[3],
                    (long long)(cpu - A_t->cpu0), (unsigned long long)A_t->ns[VKG_vkCreateImageView],
                    (unsigned long long)A_t->n[VKG_vkCreateImageView],
                    (unsigned long long)A_t->ns[VKG_vkAllocateDescriptorSets],
                    (unsigned long long)A_t->n[VKG_vkAllocateDescriptorSets],
                    (unsigned long long)A_t->ns[VKG_vkUpdateDescriptorSets],
                    (unsigned long long)A_t->n[VKG_vkUpdateDescriptorSets],
                    (unsigned long long)(A_t->ns[VKG_vkCmdPipelineBarrier] + A_t->ns[VKG_vkCmdPipelineBarrier2]),
                    (unsigned long long)(A_t->n[VKG_vkCmdPipelineBarrier] + A_t->n[VKG_vkCmdPipelineBarrier2]),
                    (unsigned long long)wrapped, (unsigned long long)A_t->ns[P_IDLE], (unsigned long long)A_t->ns[P_LOCK],
                    (unsigned long long)A_t->n[ph_part("replay: draw")], (unsigned long long)(ic[0] - A_t->ic0[0]),
                    (unsigned long long)(ic[1] - A_t->ic0[1]));
    }
    memset(A_t->ns, 0, sizeof A_t->ns);
    memset(A_t->n, 0, sizeof A_t->n);
    A_t->presents++;
    A_t->item_place = 0;
    A_t->last_present = now;
    A_t->cpu0 = cpu;
    A_t->ic0[0] = ic[0];
    A_t->ic0[1] = ic[1];
}

void nvn_attr_item_begin(uint64_t seq, const char *entry, uint32_t cmds, uint64_t pool, uint64_t start, bool waited)
{
    if (!t_attr || !A_t)
        return;
    if (!items_f)
        return;
    charge(clock_ns());
    for (unsigned i = 0; i < A_t->ndirty; i++)
        A_t->item_ns[A_t->dirty[i]] = A_t->item_n[A_t->dirty[i]] = 0;
    A_t->ndirty = 0;
    A_t->in_item = true;
    A_t->item_seq = seq;
    A_t->item_entry = entry ? entry : "job";
    A_t->item_cmds = cmds;
    A_t->item_pool = pool;
    A_t->item_start = start;
    A_t->waited = waited;
    A_t->item_place++;
    A_t->item_t0 = A_t->mark;
    A_t->item_cpu0 = items_f ? thread_cpu_ns() : 0;
}

void nvn_attr_items_set(FILE *f, int64_t min_ns)
{
    items_f = f;
    items_min_ns = min_ns;
}

void nvn_attr_item_end(bool waited)
{
    if (!t_attr || !A_t || !A_t->in_item)
        return;
    int64_t now = clock_ns();
    charge(now);
    A_t->in_item = false;
    int64_t ns = now - A_t->item_t0;
    if (!items_f || ns < items_min_ns)
        return;
    int64_t cpu = thread_cpu_ns() - A_t->item_cpu0;
    fprintf(items_f, "%llu %u %llu %s %u 0x%llx 0x%llx %d %d %.4f %.4f |", (unsigned long long)A_t->presents,
            A_t->item_place, (unsigned long long)A_t->item_seq, A_t->item_entry, A_t->item_cmds,
            (unsigned long long)A_t->item_pool, (unsigned long long)A_t->item_start, A_t->waited, waited,
            (double)ns / 1e6, (double)cpu / 1e6);
    for (unsigned i = 0; i < A_t->ndirty; i++) {
        unsigned p = A_t->dirty[i];
        fprintf(items_f, " \"%s\" %.4f %llu", part_name(p), (double)A_t->item_ns[p] / 1e6,
                (unsigned long long)A_t->item_n[p]);
    }
    fputc('\n', items_f);
}

void nvn_attr_totals_get(int arm, nvn_attr_totals *out)
{
    int a = arm == 0 || arm == 1 ? arm : 2;
    pthread_mutex_lock(&attr_mu);
    *out = tot[a].t;
    pthread_mutex_unlock(&attr_mu);
}

bool nvn_attr_part_get(int arm, const char *name, uint64_t *ns, uint64_t *n)
{
    int a = arm == 0 || arm == 1 ? arm : 2;
    for (unsigned p = 0; p < P_PH0 + ph_used; p++) {
        if (strcmp(part_name(p), name))
            continue;
        pthread_mutex_lock(&attr_mu);
        *ns = tot[a].ns[p];
        *n = tot[a].n[p];
        pthread_mutex_unlock(&attr_mu);
        return true;
    }
    return false;
}

void nvn_attr_report(void)
{
    if (nvn_attr_active <= 0)
        return;
    pthread_mutex_lock(&attr_mu);
    for (int a = 0; a < ARMS; a++) {
        double np = (double)(tot[a].t.presents - tot_last[a].t.presents);
        if (np <= 0)
            continue;
        uint64_t d[ATTR_PARTS], dn[ATTR_PARTS], wrapped = 0;
        for (unsigned p = 0; p < ATTR_PARTS; p++) {
            d[p] = tot[a].ns[p] - tot_last[a].ns[p];
            dn[p] = tot[a].n[p] - tot_last[a].n[p];
            if (p < VKG_COUNT)
                wrapped += dn[p];
        }
#define DT(f) ((double)(tot[a].t.f - tot_last[a].t.f) / 1e6 / np)
        rl_log(RL_LOG_INFO, "nvn",
               "frame attribution arm %d, %.0f presents: frame %.3f ms = game %.3f + gpu %.3f + display %.3f + render busy "
               "%.3f; render thread cpu %.3f; wrapped calls %.0f (clock reads add about %.3f ms)",
               a == 2 ? -1 : a, np, DT(frame_ns), DT(game_ns), DT(gpu_ns), DT(display_ns), DT(busy_ns), DT(cpu_ns),
               (double)wrapped / np, (double)wrapped / np * 2 * clock_cost_ns / 1e6);
#undef DT
        char line[1800];
        size_t l = 0;
        for (int shown = 0; shown < 20 && l + 120 < sizeof line; shown++) {
            unsigned best = ATTR_PARTS;
            for (unsigned p = 0; p < ATTR_PARTS; p++)
                if (part_kind(p) == 3 && d[p] && (best == ATTR_PARTS || d[p] > d[best]))
                    best = p;
            if (best == ATTR_PARTS)
                break;
            l += (size_t)snprintf(line + l, sizeof line - l, "%s%s %.3f ms (%.1f)", l ? "; " : "", part_name(best),
                                  (double)d[best] / 1e6 / np, (double)dn[best] / np);
            d[best] = 0;
        }
        rl_log(RL_LOG_INFO, "nvn", "frame attribution arm %d render busy by part: %s", a == 2 ? -1 : a, l ? line : "none");
        l = 0;
        for (int shown = 0; shown < 8 && l + 120 < sizeof line; shown++) {
            unsigned best = ATTR_PARTS;
            for (unsigned p = 0; p < ATTR_PARTS; p++)
                if (part_kind(p) == 1 && d[p] && (best == ATTR_PARTS || d[p] > d[best]))
                    best = p;
            if (best == ATTR_PARTS)
                break;
            l += (size_t)snprintf(line + l, sizeof line - l, "%s%s %.3f ms (%.1f)", l ? "; " : "", part_name(best),
                                  (double)d[best] / 1e6 / np, (double)dn[best] / np);
            d[best] = 0;
        }
        rl_log(RL_LOG_INFO, "nvn", "frame attribution arm %d gpu wait by part: %s", a == 2 ? -1 : a, l ? line : "none");
        tot_last[a] = tot[a];
    }
    {
        double np = 0;
        for (int a = 0; a < ARMS; a++)
            np += (double)(tot[a].t.presents - samp_presents[a]), samp_presents[a] = tot[a].t.presents;
        char line[1200];
        size_t l = 0;
        /* One command in 256 times one of 7 pieces in turn: each sample stands for 1792 runs of its piece; one clock read
         * of the two around it is the piece's own overhead and is taken off. */
        const double scale = 256.0 * 7.0;
        for (unsigned p = P_PH0; p < ATTR_PARTS && np > 0 && l + 120 < sizeof line; p++)
            if (samp_n[p]) {
                double ns = (double)samp_ns[p] - clock_cost_ns * (double)samp_n[p];
                l += (size_t)snprintf(line + l, sizeof line - l, "%s%s %.3f ms (%.0f ns x %.0f)", l ? "; " : "",
                                      part_name(p), ns * scale / 1e6 / np, ns / (double)samp_n[p],
                                      (double)samp_n[p] * scale / np);
            }
        if (l)
            rl_log(RL_LOG_INFO, "nvn",
                   "frame attribution pump sampled, per present (estimate, not in the split; one clock read taken off): %s",
                   line);
        memset(samp_ns, 0, sizeof samp_ns);
        memset(samp_n, 0, sizeof samp_n);
    }
    if (*attr_csv_path) {
        char path[600];
        snprintf(path, sizeof path, "%s.totals", attr_csv_path);
        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "arm,kind,part,ns,n,presents\n");
            static const char *const kinds[4] = { "game", "gpu", "display", "busy" };
            for (int a = 0; a < ARMS; a++)
                for (unsigned p = 0; p < ATTR_PARTS; p++)
                    if (tot[a].ns[p] || tot[a].n[p])
                        fprintf(f, "%d,%s,\"%s\",%llu,%llu,%llu\n", a == 2 ? -1 : a, kinds[part_kind(p)], part_name(p),
                                (unsigned long long)tot[a].ns[p], (unsigned long long)tot[a].n[p],
                                (unsigned long long)tot[a].t.presents);
            fclose(f);
        }
    }
    pthread_mutex_unlock(&attr_mu);
    if (attr_csv)
        fflush(attr_csv);
    if (items_f)
        fflush(items_f);
}
