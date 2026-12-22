#include "nvn_memory.h"
/**
 * @file nvn_memsites.c
 * @brief Device memory by the code that allocated it. vkAllocateMemory and vkFreeMemory of the layer's device are
 * wrapped (the layer's own table and the vkGetDeviceProcAddr relift's stages load theirs through), so every
 * allocation is kept with its size, memory type and the return address of its caller. RELIFT_NVN_MEM_SITES=1 logs,
 * every 5 s, the device-local and the other bytes alive in all and for the call sites holding the most, as
 * `rlx+0x<offset>` of the program file (name them with addr2line -f -e <program> <offset>). What nvidia-smi counts
 * beyond these is the driver's own (pipelines, descriptor pools, command buffers).
 */
#include "nvn_vk.h"
#include "vkacct.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SITES 512u
#define TOP 10u

typedef struct site {
    uintptr_t at;
    uint64_t local, other;
    uint32_t live, made;
} site;

typedef struct alloc {
    VkDeviceMemory m;
    uint64_t size;
    uint32_t site, heap;
    nvn_memory_purpose purpose;
    bool local;
} alloc;

static struct {
    pthread_mutex_t mu;
    PFN_vkAllocateMemory real_alloc;
    PFN_vkFreeMemory real_free;
    PFN_vkGetDeviceProcAddr real_gdpa;
    site sites[SITES];
    uint32_t nsites;
    alloc *live;
    uint32_t nlive, caplive;
    uint64_t local, other;
    uintptr_t base;
    int log;
} S = { .mu = PTHREAD_MUTEX_INITIALIZER };

static _Thread_local nvn_memory_purpose memory_purpose;
static _Thread_local uintptr_t memory_site;

static const char *const purpose_names[NVN_MEM_PURPOSES] = {
    "other", "texture", "astc", "bc3", "target", "mirror", "staging",
};

static uint32_t heap_of(uint32_t type)
{
    return type < g.memprops.memoryTypeCount ? g.memprops.memoryTypes[type].heapIndex : VK_MAX_MEMORY_HEAPS;
}

static uint32_t site_of(uintptr_t at)
{
    for (uint32_t i = 0; i < S.nsites; i++)
        if (S.sites[i].at == at)
            return i;
    if (S.nsites < SITES) {
        S.sites[S.nsites].at = at;
        return S.nsites++;
    }
    return SITES - 1;
}

static bool local_type(uint32_t type)
{
    return type < g.memprops.memoryTypeCount &&
           (g.memprops.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
           g.memprops.memoryHeaps[g.memprops.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

static void note(VkDeviceMemory m, uint64_t size, uint32_t type, uintptr_t at)
{
    pthread_mutex_lock(&S.mu);
    if (S.nlive == S.caplive) {
        uint32_t cap = S.caplive ? 2 * S.caplive : 4096;
        alloc *p = realloc(S.live, cap * sizeof *p);
        if (!p) {
            pthread_mutex_unlock(&S.mu);
            return;
        }
        S.live = p;
        S.caplive = cap;
    }
    uint32_t k = site_of(at);
    bool local = local_type(type);
    S.live[S.nlive++] = (alloc){ .m = m, .size = size, .site = k, .heap = heap_of(type),
                               .purpose = memory_purpose, .local = local };
    site *s = &S.sites[k];
    s->live++;
    s->made++;
    if (local) {
        s->local += size;
        S.local += size;
    } else {
        s->other += size;
        S.other += size;
    }
    pthread_mutex_unlock(&S.mu);
}

static void forget(VkDeviceMemory m)
{
    pthread_mutex_lock(&S.mu);
    for (uint32_t i = S.nlive; i-- > 0;)
        if (S.live[i].m == m) {
            alloc a = S.live[i];
            S.live[i] = S.live[--S.nlive];
            site *s = &S.sites[a.site];
            s->live--;
            if (a.local) {
                s->local -= a.size;
                S.local -= a.size;
            } else {
                s->other -= a.size;
                S.other -= a.size;
            }
            break;
        }
    pthread_mutex_unlock(&S.mu);
}

static void purpose_report(int level);

static void purpose_oom(nvn_memory_purpose purpose, const VkMemoryAllocateInfo *info)
{
    rl_log(RL_LOG_WARN, "nvn", "out of device memory: heap=%u purpose=%s requested=%llu",
           heap_of(info->memoryTypeIndex), purpose_names[purpose], (unsigned long long)info->allocationSize);
    purpose_report(RL_LOG_WARN);
}

static VkResult alloc_wrap(VkDevice d, const VkMemoryAllocateInfo *ai,
                                                 const VkAllocationCallbacks *cb, VkDeviceMemory *m)
{
    uintptr_t at = memory_site ? memory_site : (uintptr_t)__builtin_return_address(0);
    rl_vkacct_from(at); /* the core's object accounting below counts it at the same site */
    VkResult r = S.real_alloc(d, ai, cb, m);
    if (r == VK_SUCCESS)
        note(*m, ai->allocationSize, ai->memoryTypeIndex, at);
    else if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY && !memory_site)
        purpose_oom(NVN_MEM_OTHER, ai);
    return r;
}

static void free_wrap(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *cb)
{
    if (m)
        forget(m);
    S.real_free(d, m, cb);
}

static PFN_vkVoidFunction gdpa_wrap(VkDevice d, const char *name)
{
    if (!strcmp(name, "vkAllocateMemory"))
        return (PFN_vkVoidFunction)alloc_wrap;
    if (!strcmp(name, "vkFreeMemory"))
        return (PFN_vkVoidFunction)free_wrap;
    return S.real_gdpa(d, name);
}

void nvn_memsites_wrap(void)
{
    if (S.real_alloc)
        return;
    memcpy(&S.real_alloc, &g.fns.f[VKG_vkAllocateMemory], sizeof S.real_alloc);
    memcpy(&S.real_free, &g.fns.f[VKG_vkFreeMemory], sizeof S.real_free);
    memcpy(&S.real_gdpa, &g.fns.f[VKG_vkGetDeviceProcAddr], sizeof S.real_gdpa);
    if (!S.real_alloc || !S.real_free || !S.real_gdpa) {
        S.real_alloc = NULL;
        return;
    }
    PFN_vkAllocateMemory a = alloc_wrap;
    PFN_vkFreeMemory f = free_wrap;
    PFN_vkGetDeviceProcAddr p = gdpa_wrap;
    memcpy(&g.fns.f[VKG_vkAllocateMemory], &a, sizeof a);
    memcpy(&g.fns.f[VKG_vkFreeMemory], &f, sizeof f);
    memcpy(&g.fns.f[VKG_vkGetDeviceProcAddr], &p, sizeof p);
#ifdef _WIN32
    HMODULE m;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)&nvn_memsites_wrap, &m))
        S.base = (uintptr_t)m;
#else
    Dl_info di;
    if (dladdr((void *)&nvn_memsites_wrap, &di))
        S.base = (uintptr_t)di.dli_fbase;
#endif
}

void nvn_memsites_totals(uint64_t *local, uint64_t *other)
{
    pthread_mutex_lock(&S.mu);
    *local = S.local;
    *other = S.other;
    pthread_mutex_unlock(&S.mu);
}

void nvn_memsites_residency(nvn_memory_residency *out)
{
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&S.mu);
    for (uint32_t i = 0; i < S.nlive; ++i) {
        const alloc *entry = &S.live[i];
        if (entry->heap < VK_MAX_MEMORY_HEAPS)
            out->bytes[entry->heap][entry->purpose] += entry->size;
    }
    pthread_mutex_unlock(&S.mu);
}

void nvn_memsites_retag(VkDeviceMemory memory, nvn_memory_purpose purpose)
{
    pthread_mutex_lock(&S.mu);
    for (uint32_t i = S.nlive; i-- > 0;) {
        if (S.live[i].m == memory) {
            S.live[i].purpose = purpose;
            break;
        }
    }
    pthread_mutex_unlock(&S.mu);
}

VkResult nvn_memsites_allocate(nvn_memory_purpose purpose, const VkMemoryAllocateInfo *info, VkDeviceMemory *out)
{
    nvn_memory_purpose saved_purpose = memory_purpose;
    uintptr_t saved_site = memory_site;
    memory_purpose = purpose;
    memory_site = (uintptr_t)__builtin_return_address(0);
    VkResult rc = VK(vkAllocateMemory)(g.dev, info, NULL, out);
    memory_purpose = saved_purpose;
    memory_site = saved_site;
    if (rc == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        purpose_oom(purpose, info);
    return rc;
}

static void purpose_report(int level)
{
    nvn_memory_residency residency;
    nvn_memsites_residency(&residency);
    for (uint32_t heap = 0; heap < g.memprops.memoryHeapCount; ++heap) {
        const uint64_t *b = residency.bytes[heap];
        rl_log(level, "nvn", "GPU allocation bytes by purpose: heap %u staging=%llu mirror=%llu target=%llu texture=%llu astc=%llu bc3=%llu other=%llu",
               heap, (unsigned long long)b[NVN_MEM_STAGING], (unsigned long long)b[NVN_MEM_MIRROR],
               (unsigned long long)b[NVN_MEM_TARGET], (unsigned long long)b[NVN_MEM_TEXTURE],
               (unsigned long long)b[NVN_MEM_ASTC], (unsigned long long)b[NVN_MEM_BC3], (unsigned long long)b[NVN_MEM_OTHER]);
    }
}

void nvn_memsites_report(void)
{
    if (S.log == 0) {
        const char *e = getenv("RELIFT_NVN_MEM_SITES");
        S.log = e && *e && strcmp(e, "0") ? 1 : -1;
    }
    if (S.log < 0 || !S.real_alloc)
        return;
    purpose_report(RL_LOG_INFO);
    pthread_mutex_lock(&S.mu);
    site top[TOP];
    uint32_t n = 0;
    for (uint32_t i = 0; i < S.nsites; i++) {
        site s = S.sites[i];
        if (!s.local && !s.other)
            continue;
        uint32_t at = n < TOP ? n++ : TOP;
        while (at > 0 && s.local + s.other > top[at - 1].local + top[at - 1].other) {
            if (at < TOP)
                top[at] = top[at - 1];
            at--;
        }
        if (at < TOP)
            top[at] = s;
    }
    uint64_t local = S.local, other = S.other;
    uint32_t live = S.nlive;
    pthread_mutex_unlock(&S.mu);
    char line[2048];
    int used = snprintf(line, sizeof line, "device memory by site: %u allocations, %.1f MiB device-local, %.1f MiB other",
                        live, (double)local / 1048576.0, (double)other / 1048576.0);
    for (uint32_t i = 0; i < n && used < (int)sizeof line - 96; i++)
        used += snprintf(line + used, sizeof line - (size_t)used, "; rlx+0x%llx %.1f MiB (%u live, %u made)",
                         (unsigned long long)(top[i].at - S.base), (double)(top[i].local + top[i].other) / 1048576.0,
                         top[i].live, top[i].made);
    rl_log(RL_LOG_INFO, "nvn", "%s", line);
}
