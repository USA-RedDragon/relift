/**
 * @file nvn_dev.c
 * @brief NVN2 devices, queues, memory pools, buffers and syncs.
 *
 * A memory pool's storage is guest memory, imported into the host Vulkan
 * device as a buffer (VK_EXT_external_memory_host); the pool's GPU address
 * is that buffer's device address, so the translated programs dereference
 * the addresses the game computes from it, and the layer turns a GPU
 * address back into the guest address of the same byte (nvn_gpu_guest).
 * A host without the import (or nvn.memory set to mirror) gets a device
 * buffer kept equal to the guest bytes instead (nvn_mirror.c), with the same
 * addresses. Without either a pool's GPU address is its guest address.
 */
#include "nvn_priv.h"
#include "nvn_async.h"
#include "nvn_capture.h"
#include <stdatomic.h>
#include "nvn_watch.h"
#include "gpumem.h"
#include "vkdev.h"
#include "services.h"
#include <relift/settings.h>
#include "vi.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief nvnDeviceGetInteger answers by NVNdeviceInfo without a driver
 * layout: one SDK driver's constants, and the Switch's values where the
 * driver reads what its device initialization measured (scratch memory
 * factors, L2 size, texture limits). With a layout only those measured
 * values are taken from here.
 */
static const int32_t device_info[] = {
    231, 30, 14, 65536, 256, 8, 32, 4, 16, 32, 16, 4, 4, 4, 32, 32, 32, 256, 256, 4, 8, 512, 256, 2, 256, 4096,
    16384, 16, 1024, 1024, 64, 1024, 2147483647, 65535, 65535, 8, 1048576, 4096, 16, 4096, 1, 1, 1, 262144, 16,
    2048, 201, 201, 17, 0, 1, 8, 8, 4, 32, 128, 32, 128, 65536, 1, 4, 16384, 134217728, 2048, 16384, 16384, 1, 1, 1,
    1, 5, 1, 1, 1, 1, 1, 1, 16, 2048, 32, 4096, 65536, 65536, 256, 16384, 262144, 4096, 1, 4, 2, 0, 4096, 16384,
    4096, 128, 32, 65535, 1, 0, 256, 16, 65535, 65535, 256, 1, 16, 16, 16, 1, 1, 1, 256, 0, 16, 8, 16, 32, 31,
    536870912, 16777216, 16777216, 1073741824, 32, 1, 64, 0, 1, 2147483647, 32, 32, 4194303, 512, 256, 32, 16383,
    0, 8, 0, 0, 4, 256, 16, 0, 1, 31, 0, 64, 1, 58368, 24576, 0, 256, 262144, 0, 0, 0, 201, 14, 201, 17, 32768, 8,
    4, 256, 256, 4, 65536, 201, 5, 1,
};

typedef struct nvn_device {
    nvn_obj o;
    uint32_t origin_mode, depth_mode;
    /** @brief The builder's flags (nvnDeviceBuilderGetFlags). */
    uint32_t flags;
    /** @brief Whether the driver's fields are written into the guest's device object (see nvn_device_fields). */
    bool fields;
} nvn_device;

typedef struct nvn_queue {
    nvn_obj o;
    uint64_t device;
    uint64_t submits;
} nvn_queue;

/** @brief NVN_MEMORY_POOL_FLAGS_VIRTUAL: a pool of GPU addresses that nvnMemoryPoolMapVirtual backs. */
#define NVN_POOL_VIRTUAL 0x200u

typedef struct nvn_pool {
    nvn_obj o;
    uint64_t memory, size;
    uint32_t flags;
    nvn_import im;
    /**
     * @brief For a virtual pool, whether a physical pool (phys) is mapped
     * into it; memory then holds the guest address its first byte reaches,
     * and im its own buffer over that pool's memory.
     */
    bool mapped;
    uint64_t phys;
    /** @brief The pool's storage is a mirror (nvn_mirror.c), not an import. */
    bool mirrored;
    /** @brief A virtual pool whose addresses lie inside its physical pool's mirror: im holds the address and the shared buffer, and owns nothing. */
    bool alias;
    /** @brief Its pages are tracked for RELIFT_NVN_CAPTURE_STATS. */
    bool cap_tracked;
} nvn_pool;

/**
 * @brief RELIFT_NVN_CAPTURE_STATS=1: what a capture at each submit would copy. Every pool used in place has its pages
 * tracked (nvn_track_add, the mirrors' write tracking), and at each queue submit and CPU event signal the pages written
 * since the last one are taken and counted, as a capture taken there would copy them. The per-present line gives the
 * bytes, the runs, the takes, the time the takes cost and the pools that wrote the most. A diagnostic: tracking every
 * pool adds a write fault per 64 KiB group written per take.
 */
static struct {
    int on;
    pthread_mutex_t mu;
    struct {
        uint64_t lo, hi, bytes;
    } pool[4096];
    uint32_t npool;
    uint64_t bytes, runs, takes, ns, fresh, max_take;
} capst = { .on = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

bool nvn_capture_stats_on(void)
{
    if (capst.on < 0) {
        const char *e = getenv("RELIFT_NVN_CAPTURE_STATS");
        capst.on = e && *e && strcmp(e, "0") != 0;
    }
    return capst.on;
}

static void capst_track(nvn_pool *p)
{
    if (!(nvn_capture_stats_on() || nvn_capture_on()) || p->mirrored || p->alias || !p->size)
        return;
    pthread_mutex_lock(&capst.mu);
    p->cap_tracked = nvn_track_add(p->memory, p->size);
    if (p->cap_tracked && capst.npool < sizeof capst.pool / sizeof capst.pool[0])
        capst.pool[capst.npool++] = (__typeof__(capst.pool[0])){ p->memory, p->memory + p->size, 0 };
    pthread_mutex_unlock(&capst.mu);
}

static void capst_untrack(nvn_pool *p)
{
    if (!p || !p->cap_tracked)
        return;
    pthread_mutex_lock(&capst.mu);
    nvn_track_remove(p->memory, p->size);
    for (uint32_t i = 0; i < capst.npool; i++)
        if (capst.pool[i].lo == p->memory) {
            capst.pool[i] = capst.pool[--capst.npool];
            break;
        }
    p->cap_tracked = false;
    pthread_mutex_unlock(&capst.mu);
}

static uint64_t capst_take_bytes;

static void capst_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    (void)user;
    if (fresh) {
        capst.fresh += size;
        return;
    }
    capst_take_bytes += size;
    capst.runs++;
    for (uint32_t i = 0; i < capst.npool; i++)
        if (addr < capst.pool[i].hi && addr + size > capst.pool[i].lo) {
            capst.pool[i].bytes += size;
            break;
        }
}

void nvn_capture_stats_take(const uint8_t *mem)
{
    if (nvn_capture_on() && !nvn_mirror_any()) {
        nvn_capture_take(mem);
        return;
    }
    if (!nvn_capture_stats_on() || nvn_mirror_any())
        return;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_mutex_lock(&capst.mu);
    capst_take_bytes = 0;
    nvn_track_collect(capst_run, NULL);
    capst.bytes += capst_take_bytes;
    if (capst_take_bytes > capst.max_take)
        capst.max_take = capst_take_bytes;
    capst.takes++;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    capst.ns += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
    pthread_mutex_unlock(&capst.mu);
}

void nvn_capture_stats_report(double frames)
{
    if (!nvn_capture_stats_on() || frames <= 0)
        return;
    pthread_mutex_lock(&capst.mu);
    uint64_t faults, starts;
    static uint64_t faults0;
    nvn_watch_stats(&faults, &starts);
    char top[400];
    int len = 0;
    top[0] = 0;
    for (int k = 0; k < 4; k++) {
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < capst.npool; i++)
            if (capst.pool[i].bytes && (best == UINT32_MAX || capst.pool[i].bytes > capst.pool[best].bytes))
                best = i;
        if (best == UINT32_MAX)
            break;
        len += snprintf(top + len, sizeof top - (size_t)len, "%s0x%llx (%.1f MiB pool) %.1f KiB", k ? ", " : "",
                        (unsigned long long)capst.pool[best].lo,
                        (double)(capst.pool[best].hi - capst.pool[best].lo) / 1048576.0,
                        (double)capst.pool[best].bytes / 1024 / frames);
        capst.pool[best].bytes = 0;
    }
    for (uint32_t i = 0; i < capst.npool; i++)
        capst.pool[i].bytes = 0;
    rl_log(RL_LOG_INFO, "nvn",
           "capture per present: %.1f KiB in %.1f runs over %.1f takes (largest take %.1f KiB), %.2f ms taking, %.1f "
           "write faults; %u pools tracked; fresh %.1f KiB; most written: %s",
           (double)capst.bytes / 1024 / frames, (double)capst.runs / frames, (double)capst.takes / frames,
           (double)capst.max_take / 1024, (double)capst.ns / 1e6 / frames, (double)(faults - faults0) / frames,
           capst.npool, (double)capst.fresh / 1024 / frames, top);
    faults0 = faults;
    capst.bytes = capst.runs = capst.takes = capst.ns = capst.fresh = capst.max_take = 0;
    pthread_mutex_unlock(&capst.mu);
}

/**
 * @brief Pools by GPU address, for nvn_gpu_guest and nvn_gpu_mapped: imported and mirrored pools at their device
 * address, and a pool the host device holds no buffer for (buf NULL) at its guest address, its GPU address. Spans may
 * overlap: a host whose device addresses are the host pointers of imported
 * memory (llvmpipe) gives a virtual pool's import the addresses of the
 * physical pool's bytes it reaches, so the same address names the same byte
 * in both. max is the largest span size, which bounds the search back.
 */
static struct {
    pthread_rwlock_t lock;
    struct pool_span {
        uint64_t gpu, size, memory;
        void *buf;
        /** @brief The guest address of the buffer's first byte, which memory is at or past. */
        uint64_t base;
        /** @brief Where the bytes live for the GPU (rl_gpumem_where), for the memory report. */
        uint8_t where;
    } *v;
    uint32_t n, cap;
    uint64_t max;
    /** @brief Counts the changes to the spans, for the pool table (nvn_pools.c). */
    uint64_t gen;
    /** @brief Counts the spans taken away: a span added only makes more addresses resolve. */
    uint64_t cuts;
} g_pools = { PTHREAD_RWLOCK_INITIALIZER, NULL, 0, 0, 0, 0, 0 };

uint64_t nvn_pool_spans(nvn_span *out, uint32_t cap, uint32_t *n)
{
    pthread_rwlock_rdlock(&g_pools.lock);
    uint32_t k = 0;
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (!p->buf)
            continue;
        if (k < cap)
            out[k] = (nvn_span){ p->gpu, p->size, p->memory, p->buf, p->base };
        k++;
    }
    uint64_t gen = g_pools.gen;
    pthread_rwlock_unlock(&g_pools.lock);
    *n = k;
    return gen;
}

bool nvn_pool_find(uint64_t gpu, uint64_t *memory, uint64_t *size, uint32_t *where)
{
    bool found = false;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n && !found; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (gpu >= p->gpu && gpu - p->gpu < p->size) {
            *memory = p->memory;
            *size = p->size;
            *where = p->where;
            found = true;
        }
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return found;
}

bool nvn_pool_find_guest(uint64_t guest, uint64_t *memory, uint64_t *size, uint32_t *where)
{
    bool found = false;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n && !found; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (guest >= p->memory && guest - p->memory < p->size) {
            *memory = p->memory;
            *size = p->size;
            *where = p->where;
            found = true;
        }
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return found;
}

uint64_t nvn_pool_generation(void) { return __atomic_load_n(&g_pools.gen, __ATOMIC_ACQUIRE); }

uint64_t nvn_pool_cuts(void) { return __atomic_load_n(&g_pools.cuts, __ATOMIC_ACQUIRE); }

void nvn_pools_hold(void) { pthread_rwlock_rdlock(&g_pools.lock); }

void nvn_pools_release(void) { pthread_rwlock_unlock(&g_pools.lock); }

uint64_t nvn_pool_spans_held(nvn_span *out, uint32_t cap, uint32_t *n)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (!p->buf)
            continue;
        if (k < cap)
            out[k] = (nvn_span){ p->gpu, p->size, p->memory, p->buf, p->base };
        k++;
    }
    *n = k;
    return g_pools.gen;
}

static void pools_add(uint64_t gpu, uint64_t size, uint64_t memory, void *buf, uint64_t base, uint8_t where)
{
    pthread_rwlock_wrlock(&g_pools.lock);
    if (g_pools.n == g_pools.cap) {
        uint32_t cap = g_pools.cap ? 2 * g_pools.cap : 64;
        void *v = realloc(g_pools.v, cap * sizeof *g_pools.v);
        if (!v) {
            pthread_rwlock_unlock(&g_pools.lock);
            return;
        }
        g_pools.v = v;
        g_pools.cap = cap;
    }
    uint32_t i = g_pools.n++;
    while (i && g_pools.v[i - 1].gpu > gpu) {
        g_pools.v[i] = g_pools.v[i - 1];
        i--;
    }
    g_pools.v[i].gpu = gpu;
    g_pools.v[i].size = size;
    g_pools.v[i].memory = memory;
    g_pools.v[i].buf = buf;
    g_pools.v[i].base = base;
    g_pools.v[i].where = where;
    if (size > g_pools.max)
        g_pools.max = size;
    __atomic_add_fetch(&g_pools.gen, 1, __ATOMIC_RELEASE);
    pthread_rwlock_unlock(&g_pools.lock);
}

/**
 * @brief The imports of pools the guest finalized, kept alive. On Switch 2 a pool's GPU address is its CPU address, so a
 * pool made again over the same bytes has the address the old one had, and the guest still holds addresses of the old
 * pool (in buffers, constant banks and recorded commands). The guest's pages stay mapped after a finalize, so the host
 * import stays valid: a pool made again over exactly the same range takes it back, with its device address. A kept
 * import is freed when a new pool overlaps it with another range, or when the guest discards any of its pages.
 */
static struct kept_import {
    uint64_t memory, size;
    nvn_import im;
    /** @brief A mirror (RELIFT_NVN_MIRROR_KEEP), not an import: it stays a mirror, kept in step, while kept. */
    bool mirror;
} *g_kept;
static uint32_t g_kept_n, g_kept_cap;
static pthread_mutex_t g_kept_lock = PTHREAD_MUTEX_INITIALIZER;

static void pools_remove(uint64_t gpu, uint64_t size, void *buf);

/**
 * @brief Frees the kept imports overlapping guest [memory, memory + size), but for one of exactly that range when
 * keep_exact is set; a placed one gives its range the bytes back when keep_bytes is set.
 */
static void kept_release(uint64_t memory, uint64_t size, bool keep_exact, bool keep_bytes)
{
    nvn_import gone[16];
    uint64_t gone_size[16];
    bool gone_mirror[16];
    uint32_t n = 0;
    do {
        n = 0;
        pthread_mutex_lock(&g_kept_lock);
        for (uint32_t i = 0; i < g_kept_n && n < 16;) {
            struct kept_import *k = &g_kept[i];
            bool overlap = k->memory < memory + size && memory < k->memory + k->size;
            if (overlap && !(keep_exact && k->memory == memory && k->size == size)) {
                gone_size[n] = k->size;
                gone_mirror[n] = k->mirror;
                gone[n++] = k->im;
                *k = g_kept[--g_kept_n];
            } else {
                i++;
            }
        }
        pthread_mutex_unlock(&g_kept_lock);
        for (uint32_t i = 0; i < n; i++) {
            pools_remove(gone[i].gpu, gone_size[i], gone[i].buf);
            if (gone_mirror[i])
                nvn_mirror_free(&gone[i]);
            else
                nvn_vk_unimport_keep(&gone[i], keep_bytes);
        }
    } while (n == 16);
}

/** @brief The guest discards pages: kept imports over them would hold the old pages, so they go. */
static void kept_discard(uint64_t addr, uint64_t size) { kept_release(addr, size, false, false); }

static void kept_put(uint64_t memory, uint64_t size, const nvn_import *im, bool mirror)
{
    /* A finalize returns after the device is done with the pool, as it did when the import was freed: the game may
     * write the pages at once. */
    nvn_vk_wait_idle();
    pthread_mutex_lock(&g_kept_lock);
    if (g_kept_n == g_kept_cap) {
        uint32_t cap = g_kept_cap ? 2 * g_kept_cap : 64;
        struct kept_import *v = realloc(g_kept, cap * sizeof *v);
        if (!v) {
            pthread_mutex_unlock(&g_kept_lock);
            pools_remove(im->gpu, size, im->buf);
            nvn_import gone = *im;
            if (mirror)
                nvn_mirror_free(&gone);
            else
                nvn_vk_unimport(&gone);
            return;
        }
        g_kept = v;
        g_kept_cap = cap;
    }
    g_kept[g_kept_n++] = (struct kept_import){ memory, size, *im, mirror };
    __atomic_store_n(&hos.vm.discard_hook, kept_discard, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_kept_lock);
}

/**
 * @brief Takes the kept import (a kept mirror with mirror set) of exactly guest [memory, memory + size) into out; frees
 * kept ones that overlap otherwise.
 */
static bool kept_take_kind(uint64_t memory, uint64_t size, nvn_import *out, bool mirror)
{
    kept_release(memory, size, true, true);
    bool found = false;
    pthread_mutex_lock(&g_kept_lock);
    for (uint32_t i = 0; i < g_kept_n && !found; i++)
        if (g_kept[i].memory == memory && g_kept[i].size == size && g_kept[i].mirror == mirror) {
            *out = g_kept[i].im;
            g_kept[i] = g_kept[--g_kept_n];
            found = true;
        }
    pthread_mutex_unlock(&g_kept_lock);
    if (found) {
        pools_remove(out->gpu, size, out->buf);
        nvn_watch_release(memory, size);
    }
    return found;
}

static bool kept_take(uint64_t memory, uint64_t size, nvn_import *out) { return kept_take_kind(memory, size, out, false); }

static int mirror_keep_on = -1;
static int8_t mirror_keep_ab = -1;

/**
 * @brief RELIFT_NVN_MIRROR_KEEP=1: a finalized pool's mirror is kept as an import is (kept_put). On Switch 2 a pool's
 * GPU address is its CPU address and its pages stay mapped after a finalize, so the game's GPU work may still write
 * through it; freed, the mirror's device range went to a new pool and such a write lost the device (mr4, mr5). Kept,
 * its buffer and so its device range stay reserved until a pool over another range overlaps it or the guest
 * discards its pages, and a pool made again over exactly its range takes it back.
 */
static int mirror_keep(void) { return nvn_flag("RELIFT_NVN_MIRROR_KEEP", &mirror_keep_on, &mirror_keep_ab); }

void nvn_mirror_keep_force(int on) { mirror_keep_on = on; }

bool nvn_pool_range_fresh(uint64_t memory, uint64_t size)
{
    bool fresh = true;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n && fresh; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (p->memory < memory + size && memory < p->memory + p->size)
            fresh = false;
    }
    pthread_rwlock_unlock(&g_pools.lock);
    pthread_mutex_lock(&g_kept_lock);
    for (uint32_t i = 0; i < g_kept_n && fresh; i++)
        if (g_kept[i].memory < memory + size && memory < g_kept[i].memory + g_kept[i].size)
            fresh = false;
    pthread_mutex_unlock(&g_kept_lock);
    return fresh;
}

uint32_t nvn_pools_kept(void)
{
    pthread_mutex_lock(&g_kept_lock);
    uint32_t n = g_kept_n;
    pthread_mutex_unlock(&g_kept_lock);
    return n;
}

/** @brief The spans of the imports the layer freed, newest last: what a device fault at an address no pool holds names. */
#define FREED_MAX 256
static struct pool_span g_freed[FREED_MAX];
static uint32_t g_freed_n;

/** @brief Drops the span of size bytes that starts at gpu over the import whose buffer is buf (spans of two imports may start at one address). */
static void pools_remove(uint64_t gpu, uint64_t size, void *buf)
{
    pthread_rwlock_wrlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++)
        if (g_pools.v[i].buf == buf && g_pools.v[i].gpu == gpu && g_pools.v[i].size == size) {
            g_freed[g_freed_n++ % FREED_MAX] = g_pools.v[i];
            memmove(&g_pools.v[i], &g_pools.v[i + 1], (g_pools.n - i - 1) * sizeof *g_pools.v);
            g_pools.n--;
            __atomic_add_fetch(&g_pools.gen, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pools.cuts, 1, __ATOMIC_RELEASE);
            break;
        }
    pthread_rwlock_unlock(&g_pools.lock);
}

/**
 * @brief RELIFT_NVN_GPU_GUEST_CACHE=1: the spans this thread's last GPU-to-guest lookups found, with the spans'
 * generation then. A span changes only with the generation (it moves after each change is made), so a hit is the
 * answer the locked search gives, as of a moment before any change still in progress.
 */
#define GG_CACHE 4u
static __thread struct {
    uint64_t gpu, size, memory, gen;
} gg_cache[GG_CACHE];
static __thread uint32_t gg_next;

static bool gg_cache_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_GPU_GUEST_CACHE", &on, &is_ab);
}

uint64_t nvn_gpu_guest(uint64_t gpu)
{
    nvn_lookups[2]++;
    uint64_t out = gpu;
    uint64_t gen = 0;
    if (gg_cache_on()) {
        gen = __atomic_load_n(&g_pools.gen, __ATOMIC_ACQUIRE) + 1;
        for (uint32_t k = 0; k < GG_CACHE; k++)
            if (gg_cache[k].gen == gen && gpu - gg_cache[k].gpu < gg_cache[k].size)
                return gg_cache[k].memory + (gpu - gg_cache[k].gpu);
    }
    pthread_rwlock_rdlock(&g_pools.lock);
    uint32_t lo = 0, hi = g_pools.n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g_pools.v[mid].gpu <= gpu)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (uint32_t i = lo; i-- > 0 && gpu - g_pools.v[i].gpu < g_pools.max;)
        if (gpu - g_pools.v[i].gpu < g_pools.v[i].size) {
            out = g_pools.v[i].memory + (gpu - g_pools.v[i].gpu);
            if (gen && g_pools.gen + 1 == gen) {
                uint32_t k = gg_next++ % GG_CACHE;
                gg_cache[k].gpu = g_pools.v[i].gpu;
                gg_cache[k].size = g_pools.v[i].size;
                gg_cache[k].memory = g_pools.v[i].memory;
                gg_cache[k].gen = gen;
            }
            break;
        }
    pthread_rwlock_unlock(&g_pools.lock);
    return out;
}

size_t nvn_gpu_describe(uint64_t gpu, char *out, size_t n)
{
    size_t w = 0;
    pthread_rwlock_rdlock(&g_pools.lock);
    const struct pool_span *below = NULL, *above = NULL;
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (gpu >= p->gpu && gpu - p->gpu < p->size)
            w += (size_t)snprintf(out + w, w < n ? n - w : 0,
                                  "in pool span 0x%llx+0x%llx (guest 0x%llx, offset 0x%llx); ",
                                  (unsigned long long)p->gpu, (unsigned long long)p->size,
                                  (unsigned long long)p->memory, (unsigned long long)(gpu - p->gpu));
        else if (p->gpu + p->size <= gpu && (!below || p->gpu + p->size > below->gpu + below->size))
            below = p;
        else if (p->gpu > gpu && (!above || p->gpu < above->gpu))
            above = p;
    }
    uint32_t have = g_freed_n < FREED_MAX ? g_freed_n : FREED_MAX;
    for (uint32_t k = 0; k < have; k++) {
        const struct pool_span *f = &g_freed[(g_freed_n - 1 - k) % FREED_MAX];
        if (gpu >= f->gpu && gpu - f->gpu < f->size)
            w += (size_t)snprintf(out + w, w < n ? n - w : 0,
                                  "in FREED pool span 0x%llx+0x%llx (guest 0x%llx, offset 0x%llx, %u frees ago); ",
                                  (unsigned long long)f->gpu, (unsigned long long)f->size,
                                  (unsigned long long)f->memory, (unsigned long long)(gpu - f->gpu), k);
    }
    if (!w) {
        if (below)
            w += (size_t)snprintf(out + w, w < n ? n - w : 0, "0x%llx past the span 0x%llx+0x%llx below; ",
                                  (unsigned long long)(gpu - below->gpu - below->size),
                                  (unsigned long long)below->gpu, (unsigned long long)below->size);
        if (above)
            w += (size_t)snprintf(out + w, w < n ? n - w : 0, "0x%llx before the span 0x%llx+0x%llx above; ",
                                  (unsigned long long)(above->gpu - gpu), (unsigned long long)above->gpu,
                                  (unsigned long long)above->size);
        if (!w)
            w += (size_t)snprintf(out, n, "no pool span; ");
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return w;
}

bool nvn_gpu_mapped(uint64_t gpu, uint64_t size)
{
    bool ok = false;
    pthread_rwlock_rdlock(&g_pools.lock);
    /* The spans are sorted by GPU address and none is longer than max: only those starting in (gpu - max, gpu] can
     * hold gpu, found from the last one starting at or below it. */
    uint32_t a = 0, b = g_pools.n;
    while (a < b) {
        uint32_t m = a + (b - a) / 2;
        if (g_pools.v[m].gpu <= gpu)
            a = m + 1;
        else
            b = m;
    }
    for (uint32_t i = a; i-- > 0 && !ok && gpu - g_pools.v[i].gpu < g_pools.max;)
        ok = gpu - g_pools.v[i].gpu < g_pools.v[i].size && size <= g_pools.v[i].size - (gpu - g_pools.v[i].gpu);
    pthread_rwlock_unlock(&g_pools.lock);
    return ok;
}

/**
 * @brief The span of the last guest buffer lookup on this thread and the spans' generation then: lookups come in runs
 * on one pool, so the span is checked first and the list is scanned only on a miss. g_pools.lock held for reading.
 */
/**
 * @brief This thread's index of the spans with a buffer, sorted by guest address, for the generation in idx_gen (plus
 * one), and the longest of them: a lookup searches it instead of scanning every span. g_pools.lock held for reading.
 */
static __thread struct {
    uint64_t gen, longest;
    uint32_t n, cap;
    uint64_t *memory;
    uint32_t *at;
    /** @brief The spans longer than IDX_BIG, in list order, searched apart so the sorted index's reach stays short. */
    uint32_t *big, nbig;
} idx;

#define IDX_BIG (16ull << 20)

/** @brief Sorts idx by guest address (an insertion sort over the mostly sorted spans, ties by list position). */
static bool index_spans(void)
{
    if (idx.gen == g_pools.gen + 1)
        return true;
    if (idx.cap < g_pools.n) {
        uint32_t cap = g_pools.n + 64;
        uint64_t *m = realloc(idx.memory, sizeof *m * cap);
        if (m)
            idx.memory = m;
        uint32_t *t = m ? realloc(idx.at, sizeof *t * cap) : NULL;
        if (t)
            idx.at = t;
        uint32_t *b = t ? realloc(idx.big, sizeof *b * cap) : NULL;
        if (!b)
            return false;
        idx.big = b;
        idx.cap = cap;
    }
    idx.n = 0;
    idx.nbig = 0;
    idx.longest = 0;
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (!p->buf)
            continue;
        if (p->size > IDX_BIG) {
            idx.big[idx.nbig++] = i;
            continue;
        }
        uint32_t k = idx.n++;
        while (k && idx.memory[k - 1] > p->memory) {
            idx.memory[k] = idx.memory[k - 1];
            idx.at[k] = idx.at[k - 1];
            k--;
        }
        idx.memory[k] = p->memory;
        idx.at[k] = i;
        if (p->size > idx.longest)
            idx.longest = p->size;
    }
    idx.gen = g_pools.gen + 1;
    return true;
}

/**
 * @brief The span with a buffer that holds guest (all size bytes of it when whole), the first in list order when
 * spans overlap, as a scan of the list finds it: the candidates start at or below guest and within the longest span
 * of it, found by a binary search.
 */
/** @brief Guest span lookups, last-span hits (none: the index has no cache), and index searches. */
uint64_t nvn_span_stat[3];

static const struct pool_span *guest_span(uint64_t guest, uint64_t size, bool whole)
{
    nvn_span_stat[0]++;
    nvn_span_stat[2]++;
    if (!index_spans()) {
        for (uint32_t i = 0; i < g_pools.n; i++) {
            const struct pool_span *p = &g_pools.v[i];
            if (p->buf && guest >= p->memory && (whole ? guest - p->memory + size <= p->size : guest - p->memory < p->size))
                return p;
        }
        return NULL;
    }
    uint32_t a = 0, b = idx.n;
    while (a < b) {
        uint32_t m = a + (b - a) / 2;
        if (idx.memory[m] <= guest)
            a = m + 1;
        else
            b = m;
    }
    uint32_t best = UINT32_MAX;
    for (uint32_t k = a; k-- > 0 && guest - idx.memory[k] < idx.longest;) {
        const struct pool_span *p = &g_pools.v[idx.at[k]];
        if (idx.at[k] < best && (whole ? guest - p->memory + size <= p->size : guest - p->memory < p->size))
            best = idx.at[k];
    }
    for (uint32_t k = 0; k < idx.nbig && idx.big[k] < best; k++) {
        const struct pool_span *p = &g_pools.v[idx.big[k]];
        if (guest >= p->memory && (whole ? guest - p->memory + size <= p->size : guest - p->memory < p->size))
            best = idx.big[k];
    }
    return best == UINT32_MAX ? NULL : &g_pools.v[best];
}

bool nvn_guest_buffer(uint64_t guest, uint64_t size, void **buf, uint64_t *off)
{
    pthread_rwlock_rdlock(&g_pools.lock);
    const struct pool_span *p = guest_span(guest, size, true);
    if (p) {
        *buf = p->buf;
        *off = guest - p->base;
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return p != NULL;
}

bool nvn_guest_buffer_rest(uint64_t guest, void **buf, uint64_t *off, uint64_t *before, uint64_t *rest)
{
    pthread_rwlock_rdlock(&g_pools.lock);
    const struct pool_span *p = guest_span(guest, 0, false);
    if (p) {
        *buf = p->buf;
        *off = guest - p->base;
        *before = guest - p->memory;
        *rest = p->size - (guest - p->memory);
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return p != NULL;
}

/** @brief The GPU address of a pool's first byte. */
static uint64_t pool_gpu(const nvn_pool *p)
{
    if (p->flags & NVN_POOL_VIRTUAL)
        return p->im.gpu;
    return p->im.gpu ? p->im.gpu : p->memory;
}

typedef struct nvn_buffer {
    nvn_obj o;
    uint64_t pool, offset, size;
    uint64_t memory, gpu;
} nvn_buffer;

typedef struct nvn_sync {
    nvn_obj o;
    /** @brief The sync was fenced; it is signaled once the host device finished batch seq (nvn_vk_submitted). */
    bool signaled;
    uint64_t seq;
    /** @brief Fences for this sync queued for the replay worker and not yet run: a wait on it must drain first. */
    _Atomic uint32_t queued;
} nvn_sync;

static void trace(const char *fmt, ...) RL_PRINTF(1, 2);
static void trace(const char *fmt, ...)
{
    if (!rl_cfg()->trace_os)
        return;
    va_list ap;
    va_start(ap, fmt);
    rl_vlog(RL_LOG_INFO, "nvn", fmt, ap);
    va_end(ap);
}

/** @brief nvnDeviceInitialize(NVNdevice *, const NVNdeviceBuilder *): NVNboolean. */
uint64_t nvnh_nvnDeviceInitialize(rl_ctx *c, uint8_t *mem)
{
    uint64_t dev = c->x[0], builder = c->x[1], flags = 0;
    int rc = nvn_driver_call(c, mem, "nvnDeviceBuilderGetFlags", &builder, 1, &flags);
    if (rc != RL_OK)
        return (uint64_t)rc;
    if ((rc = nvn_gpu_open(c, mem)) != RL_OK)
        return (uint64_t)rc;
    nvn_device *d = (nvn_device *)nvn_obj_new(dev, NVN_DEVICE, sizeof *d);
    if (d)
        d->flags = (uint32_t)flags;
    d = (nvn_device *)nvn_obj_publish((nvn_obj *)d);
    trace("nvnDeviceInitialize(0x%llx, flags 0x%x)", (unsigned long long)dev, (unsigned)flags);
    c->x[0] = d != NULL;
    return nvn_ret(c);
}

static const struct rl_nvn_layout *g_layout;

void rl_nvn_set_layout(const struct rl_nvn_layout *l) { g_layout = l; }

/**
 * @brief Stops when any setting the driver's device start reads is set: the
 * driver reads them through the hook its settings word holds, so this asks
 * the same hook for each one (once per process).
 */
static int check_settings(rl_ctx *c, uint8_t *mem)
{
    static bool done;
    if (done || !g_layout->settings_hook)
        return RL_OK;
    uint64_t hook = rl_ld64(mem, g_layout->settings_hook);
    if (!hook)
        return rl_guest_fatal(c, "nvn", "the NVN2 driver's settings hook (word 0x%llx) is not installed",
                              (unsigned long long)g_layout->settings_hook);
    for (uint32_t i = 0; i < g_layout->nsettings; i++) {
        const char *key = g_layout->settings[i];
        size_t len = strlen(key) + 1;
        uint64_t sp = c->sp, found = 0;
        c->sp = (sp - len) & ~15ull;
        memcpy(mem + c->sp, key, len);
        uint64_t arg = c->sp;
        int rc = nvn_guest_call(c, mem, hook, &arg, 1, &found);
        c->sp = sp;
        if (rc != RL_OK)
            return rc;
        if (found)
            return rl_guest_fatal(c, "nvn", "the NVN2 driver setting \"%s\" is set; the device fields read from the "
                                  "driver assume it is not", key);
    }
    done = true;
    return RL_OK;
}

int nvn_device_fields(rl_ctx *c, uint8_t *mem, uint64_t dev)
{
    if (!g_layout)
        return rl_guest_fatal(c, "nvn", "the build read no NVN2 driver layout");
    nvn_device *d = (nvn_device *)nvn_obj_get(dev, NVN_DEVICE);
    if (!d)
        return rl_guest_fatal(c, "nvn", "device 0x%llx is not initialized", (unsigned long long)dev);
    if (d->fields)
        return RL_OK;
    int rc = check_settings(c, mem);
    if (rc != RL_OK)
        return rc;
    uint64_t gpu = nvn_gpu_device();
    if (!gpu)
        return rl_guest_fatal(c, "nvn", "the GPU is not open");
    if (g_layout->flags != RL_NVN_NONE)
        rl_st32(mem, dev + g_layout->flags, d->flags);
    if (g_layout->gpu_device != RL_NVN_NONE)
        rl_st64(mem, dev + g_layout->gpu_device, gpu);
    for (uint32_t i = 0; i < g_layout->nfields; i++) {
        const struct rl_nvn_field *f = &g_layout->fields[i];
        if (f->info < 0) {
            memcpy(mem + dev + f->off, f->bytes, f->len);
            continue;
        }
        uint32_t v = 0;
        if ((rc = nvn_gpu_info_u32(c, mem, f->info, &v)) != RL_OK)
            return rc;
        rl_st32(mem, dev + f->off, v);
    }
    d->fields = true;
    return RL_OK;
}

int nvn_builder_device_fields(rl_ctx *c, uint8_t *mem, uint64_t builder)
{
    if (!g_layout)
        return rl_guest_fatal(c, "nvn", "the build read no NVN2 driver layout");
    return nvn_device_fields(c, mem, rl_ld64(mem, builder + g_layout->builder_device));
}

int nvn_builder_storage_class(rl_ctx *c, uint8_t *mem, uint64_t builder, uint64_t *cls)
{
    *cls = 0;
    if (!g_layout)
        return RL_OK;
    int rc = nvn_builder_device_fields(c, mem, builder);
    if (rc != RL_OK)
        return rc;
    return nvn_guest_call(c, mem, g_layout->storage_class, &builder, 1, cls);
}

/** @brief nvnTextureBuilderGetStorageClass(const NVNtextureBuilder *): the driver's own function, on the fields it reads. */
uint64_t nvnh_nvnTextureBuilderGetStorageClass(rl_ctx *c, uint8_t *mem)
{
    if (!g_layout)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnTextureBuilderGetStorageClass: the build read no %s driver layout%s%s",
                                        nvn_version_name(), nvn_layout_error() ? ": " : "",
                                        nvn_layout_error() ? nvn_layout_error() : "");
    uint64_t builder = c->x[0], cls = 0;
    int rc = nvn_builder_device_fields(c, mem, builder);
    if (rc != RL_OK || (rc = nvn_guest_call(c, mem, g_layout->storage_class, &builder, 1, &cls)) != RL_OK)
        return (uint64_t)rc;
    trace("nvnTextureBuilderGetStorageClass(0x%llx) = 0x%llx", (unsigned long long)builder, (unsigned long long)cls);
    c->x[0] = cls;
    return nvn_ret(c);
}

/** @brief nvnDeviceFinalize(NVNdevice *). */
uint64_t nvnh_nvnDeviceFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_DEVICE));
    return nvn_ret(c);
}

/** @brief nvnDeviceGetInteger(const NVNdevice *, NVNdeviceInfo, int *). */
/**
 * @brief The driver's answer for NVNdeviceInfo info into *out, from the
 * build's layout (or the runtime's own table without one). Returns RL_OK or
 * a pending stop.
 */
static int device_integer(rl_ctx *c, uint8_t *mem, uint32_t info, int32_t *out)
{
    uint32_t own = sizeof device_info / sizeof device_info[0];
    const struct rl_nvn_layout *l = g_layout;
    if (l && l->nints) {
        if (info >= l->nints)
            return rl_guest_fatal(c, "nvn", "nvnDeviceGetInteger: the driver knows no NVNdeviceInfo %u", info);
        if (l->int_device[info] == 0) {
            *out = l->ints[info];
            return RL_OK;
        }
        if (l->int_device[info] == 2) {
            uint32_t v = 0;
            int rc = nvn_gpu_info_u32(c, mem, l->ints[info], &v);
            *out = (int32_t)v;
            return rc;
        }
        if (nvn_version_measured(info, out))
            return RL_OK;
        if (info >= own || nvn_generation() == 1)
            return rl_guest_fatal(c, "nvn",
                                  "nvnDeviceGetInteger: the driver reads NVNdeviceInfo %u from device state the "
                                  "runtime has no value for",
                                  info);
    } else if (info >= own) {
        return rl_guest_fatal(c, "nvn", "nvnDeviceGetInteger: unknown NVNdeviceInfo %u", info);
    }
    *out = device_info[info];
    return RL_OK;
}

/** @brief nvnDeviceGetInteger(const NVNdevice *, NVNdeviceInfo, int *). */
uint64_t nvnh_nvnDeviceGetInteger(rl_ctx *c, uint8_t *mem)
{
    int32_t v = 0;
    uint64_t dst = c->x[2];
    int rc = device_integer(c, mem, (uint32_t)c->x[1], &v);
    if (rc != RL_OK)
        return (uint64_t)rc;
    rl_st32(mem, dst, (uint32_t)v);
    return nvn_ret(c);
}

static uint32_t g_origin_mode, g_depth_mode;

uint32_t nvn_device_depth_mode(void) { return __atomic_load_n(&g_depth_mode, __ATOMIC_RELAXED); }
uint32_t nvn_device_origin_mode(void) { return __atomic_load_n(&g_origin_mode, __ATOMIC_RELAXED); }

void nvn_window_viewport(uint32_t origin, uint32_t height, const float v[4], float out[4])
{
    out[0] = v[0];
    out[1] = origin == NVN_ORIGIN_UPPER_LEFT ? v[1] + v[3] : (float)height - v[1];
    out[2] = v[2];
    out[3] = -v[3];
}

int64_t nvn_window_top(uint32_t origin, uint32_t height, int64_t y, int64_t h)
{
    return origin == NVN_ORIGIN_UPPER_LEFT ? y : (int64_t)height - y - h;
}

void nvn_frame_presented(void) { vi_guest_frame(); }

int64_t nvn_vsync_after(int64_t t) { return vi_vsync_after(t); }

void nvn_trace(char kind, uint64_t a, uint64_t b, uint64_t c) { rl_trace(kind, a, b, c); }

bool nvn_trace_on(void) { return rl_trace_on(); }

/** @brief nvnDeviceSetWindowOriginMode(NVNdevice *, NVNwindowOriginMode). */
uint64_t nvnh_nvnDeviceSetWindowOriginMode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_device *d = (nvn_device *)nvn_obj_get(c->x[0], NVN_DEVICE);
    if (d)
        d->origin_mode = (uint32_t)c->x[1];
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "window origin mode %u", (uint32_t)c->x[1]);
    __atomic_store_n(&g_origin_mode, (uint32_t)c->x[1], __ATOMIC_RELAXED);
    return nvn_ret(c);
}

/** @brief nvnDeviceSetDepthMode(NVNdevice *, NVNdepthMode). */
uint64_t nvnh_nvnDeviceSetDepthMode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_device *d = (nvn_device *)nvn_obj_get(c->x[0], NVN_DEVICE);
    if (d)
        d->depth_mode = (uint32_t)c->x[1];
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "depth mode %u", (uint32_t)c->x[1]);
    __atomic_store_n(&g_depth_mode, (uint32_t)c->x[1], __ATOMIC_RELAXED);
    return nvn_ret(c);
}

/**
 * @brief nvnDeviceGetWindowOriginMode(const NVNdevice *): NVNwindowOriginMode. The driver returns the word its
 * nvnDeviceSetWindowOriginMode stored in the device object (a one-load getter in every NVN1 and NVN2 driver read);
 * the layer keeps that mode in its own record of the device, and the driver's initial 0 is the default the layer
 * starts from. A device the layer does not know gives the last mode set on any device.
 */
uint64_t nvnh_nvnDeviceGetWindowOriginMode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_device *d = (nvn_device *)nvn_obj_get(c->x[0], NVN_DEVICE);
    c->x[0] = d ? d->origin_mode : nvn_device_origin_mode();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetDepthMode(const NVNdevice *): NVNdepthMode, as nvnDeviceGetWindowOriginMode answers for the origin. */
uint64_t nvnh_nvnDeviceGetDepthMode(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_device *d = (nvn_device *)nvn_obj_get(c->x[0], NVN_DEVICE);
    c->x[0] = d ? d->depth_mode : nvn_device_depth_mode();
    return nvn_ret(c);
}

/**
 * @brief nvnDeviceGenerateDebugDomainId(const NVNdevice *): the next id of a counter the driver keeps in its own
 * data (a fetch-and-add of 1 that returns the old value, from the 0 of its zeroed data), shared by every device.
 */
uint64_t nvnh_nvnDeviceGenerateDebugDomainId(rl_ctx *c, uint8_t *mem)
{
    static uint32_t next;
    (void)mem;
    c->x[0] = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    return nvn_ret(c);
}

/** @brief nvnDeviceGetImageHandle(const NVNdevice *, int id): the id, as the driver encodes it (sdk 0x5d6830). */
uint64_t nvnh_nvnDeviceGetImageHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1];
    return nvn_ret(c);
}

/**
 * @brief nvnDeviceGetTextureHandle(const NVNdevice *, int texture, int
 * sampler): texture | sampler << 20, as the driver encodes it; NVN1 ORs the
 * two as 32-bit words, sign-extends and adds its mark (16.2.0 0x44d970,
 * nvn_sampled_handle_mark).
 */
uint64_t nvnh_nvnDeviceGetTextureHandle(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (nvn_generation() == 1)
        c->x[0] = (uint64_t)(int64_t)(int32_t)((uint32_t)c->x[1] | (uint32_t)c->x[2] << 20) | nvn_sampled_handle_mark();
    else
        c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | (uint64_t)(int64_t)(int32_t)c->x[2] << 20;
    return nvn_ret(c);
}

/** @brief nvnQueueInitialize(NVNqueue *, const NVNqueueBuilder *): NVNboolean. */
uint64_t nvnh_nvnQueueInitialize(rl_ctx *c, uint8_t *mem)
{
    uint64_t queue = c->x[0], builder = c->x[1], device = 0;
    int rc = nvn_driver_call(c, mem, "nvnQueueBuilderGetDevice", &builder, 1, &device);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_queue *q = (nvn_queue *)nvn_obj_new(queue, NVN_QUEUE, sizeof *q);
    if (q)
        q->device = device;
    q = (nvn_queue *)nvn_obj_publish((nvn_obj *)q);
    trace("nvnQueueInitialize(0x%llx, device 0x%llx)", (unsigned long long)queue, (unsigned long long)device);
    c->x[0] = q != NULL;
    return nvn_ret(c);
}

/** @brief nvnQueueFinalize(NVNqueue *). */
uint64_t nvnh_nvnQueueFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_QUEUE));
    return nvn_ret(c);
}

/** @brief nvnQueueFlush(NVNqueue *): relift runs each submit when it is made. */
uint64_t nvnh_nvnQueueFlush(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

/** @brief nvnQueueFinish(NVNqueue *): returns once the host device finished every submit. */
uint64_t nvnh_nvnQueueFinish(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_lock();
    nvn_vk_settle();
    nvn_unlock();
    return nvn_ret(c);
}

/** @brief nvnQueueSubmitCommands(NVNqueue *, int count, const NVNcommandHandle *handles). */
uint64_t nvnh_nvnQueueSubmitCommands(rl_ctx *c, uint8_t *mem)
{
    nvn_queue *q = (nvn_queue *)nvn_obj_get(c->x[0], NVN_QUEUE);
    int32_t n = (int32_t)c->x[1];
    uint64_t handles = c->x[2];
    if (!q)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnQueueSubmitCommands on 0x%llx, not a queue",
                                        (unsigned long long)c->x[0]);
    nvn_capture_stats_take(mem);
    for (int32_t i = 0; i < n; i++) {
        int rc = nvn_cmd_submit(c, mem, q->o.addr, rl_ld64(mem, handles + 8u * (uint64_t)i));
        if (rc != RL_OK)
            return (uint64_t)rc;
    }
    if (q->submits++ == 0)
        rl_log(RL_LOG_INFO, "nvn", "first submit: queue 0x%llx, %d command sets", (unsigned long long)q->o.addr, n);
    return nvn_ret(c);
}

/** @brief A queue's fence or wait sync queued for the replay worker, behind the sets submitted before it. */
typedef struct async_sync {
    rl_ctx *c;
    uint8_t *mem;
    uint64_t queue, sync;
    bool wait;
} async_sync;

static void async_sync_run(void *arg)
{
    async_sync *a = arg;
    int rc = nvn_vk_queue_sync(a->c, a->mem, a->queue, a->sync, a->wait);
    if (!a->wait)
        nvn_sync_queue_mark(a->sync, -1);
    if (rc != RL_OK)
        rl_log(RL_LOG_ERROR, "nvn", "a queue sync run on the worker returned %d", rc);
    free(a->c);
    free(a);
}

static bool queue_sync_posted(rl_ctx *c, uint8_t *mem, uint64_t queue, uint64_t sync, bool wait)
{
    async_sync *a = malloc(sizeof *a);
    if (!a)
        return false;
    a->c = nvn_async_snapshot(c);
    a->mem = mem;
    a->queue = queue;
    a->sync = sync;
    a->wait = wait;
    if (!wait)
        nvn_sync_queue_mark(sync, 1);
    if (a->c && nvn_async_post(async_sync_run, a))
        return true;
    if (!wait)
        nvn_sync_queue_mark(sync, -1);
    free(a->c);
    free(a);
    return false;
}

/** @brief nvnQueueFenceSync(NVNqueue *, NVNsync *, NVNsyncCondition, int flags): signaled once the work submitted so far finished. */
uint64_t nvnh_nvnQueueFenceSync(rl_ctx *c, uint8_t *mem)
{
    nvn_evlog("QueueFenceSync", c->x[1]);
    nvn_sync *s = (nvn_sync *)nvn_obj_get(c->x[1], NVN_SYNC);
    if (!s)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnQueueFenceSync with 0x%llx, not a sync",
                                        (unsigned long long)c->x[1]);
    nvn_trace_order("queue", "nvnQueueFenceSync", c->x[0], 0, 0, &c->x[1], 3, 0, true);
    if (nvn_async_enabled() && queue_sync_posted(c, mem, c->x[0], c->x[1], false))
        return nvn_ret(c);
    nvn_async_drain();
    int rc = nvn_vk_queue_sync(c, mem, c->x[0], c->x[1], false);
    if (rc != RL_OK)
        return (uint64_t)rc;
    return nvn_ret(c);
}

/**
 * @brief nvnQueueWaitSync(NVNqueue *, const NVNsync *): NVNboolean. The queue's later work waits until the sync is
 * signaled (by another queue's fence): the replay holds the queue's later submits behind it.
 */
uint64_t nvnh_nvnQueueWaitSync(rl_ctx *c, uint8_t *mem)
{
    nvn_evlog("QueueWaitSync", c->x[1]);
    nvn_trace_order("queue", "nvnQueueWaitSync", c->x[0], 0, 0, &c->x[1], 1, 0, true);
    if (nvn_async_enabled() && queue_sync_posted(c, mem, c->x[0], c->x[1], true)) {
        c->x[0] = 1;
        return nvn_ret(c);
    }
    nvn_async_drain();
    int rc = nvn_vk_queue_sync(c, mem, c->x[0], c->x[1], true);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = 1;
    return nvn_ret(c);
}

/** @brief nvn.memory: how pools reach the host device (see nvn_pool_back). */
enum { MEMORY_AUTO = 0, MEMORY_IMPORT = 1, MEMORY_MIRROR = 2, MEMORY_PLACED = 3 };

/**
 * @brief Whether guest [memory, memory + size) is the game's own private pages, readable and writable, which a
 * placement may take the place of: heap, normal or module data memory, not shared memory (another view of the same
 * pages would not see the device's).
 */
static bool placeable(uint64_t memory, uint64_t size)
{
    for (uint64_t at = memory; at < memory + size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, at);
        uint32_t state = (uint32_t)b.tag;
        if (!b.size || b.addr + b.size <= at || b.perm != RL_VM_RW || (b.tag >> 32) ||
            (state != MS_HEAP && state != MS_NORMAL && state != MS_CODE_MUTABLE))
            return false;
        at = b.addr + b.size;
    }
    return true;
}

/**
 * @brief Gives pool p a device buffer over its guest bytes: an import where the host has one, else a placement (the
 * device's memory mapped at the pool's guest address), else a mirror, or what nvn.memory says. False when none works,
 * which leaves the pool's GPU address its guest address.
 */
static bool pool_back(nvn_pool *p, uint64_t memory, uint64_t size)
{
    nvn_wwatch_note(memory, size, "a memory pool's device buffer (GPU writes land in guest memory)");
    int mode = rl_setting_enum("nvn.memory");
    bool in_place = mode != MEMORY_MIRROR;
    if (in_place && kept_take(memory, size, &p->im))
        return true;
    if ((mode == MEMORY_AUTO || mode == MEMORY_IMPORT) && nvn_vk_import(memory, size, NULL, &p->im))
        return true;
    if (in_place && nvn_vk_can_place()) {
        if (placeable(memory, size) && nvn_vk_place(memory, size, &p->im))
            return true;
        rl_log(RL_LOG_INFO, "nvn", "memory pool over 0x%llx (0x%llx bytes) cannot be placed; it is mirrored",
               (unsigned long long)memory, (unsigned long long)size);
    }
    if (mode != MEMORY_IMPORT && mirror_keep() && kept_take_kind(memory, size, &p->im, true)) {
        p->mirrored = true;
        return true;
    }
    if (mode != MEMORY_IMPORT && nvn_mirror_make(memory, size, &p->im)) {
        static bool said;
        if (!said) {
            said = true;
            rl_log(RL_LOG_INFO, "nvn", "memory pools are mirrored into device memory (%s)",
                   mode == MEMORY_MIRROR ? "nvn.memory is mirror" : "the host device cannot import guest memory");
        }
        p->mirrored = true;
        return true;
    }
    return false;
}

bool nvn_pool_log_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_POOL_LOG");
        on = e && *e && strcmp(e, "0") != 0;
    }
    return on;
}

/** @brief Where pool p's bytes live for the GPU: a mirror, a placement, or host memory imported as it is. */
static rl_gpumem_where pool_where(const nvn_pool *p)
{
    if (p->mirrored)
        return RL_GPUMEM_MIRROR;
    return p->im.placed ? RL_GPUMEM_PLACED : RL_GPUMEM_HOST;
}

/** @brief How pool p reaches the host device, for the pool log. */
static const char *pool_backend(const nvn_pool *p)
{
    if (p->flags & NVN_POOL_VIRTUAL)
        return p->mapped ? (p->alias ? "virtual-alias" : "virtual-import") : "virtual";
    if (p->im.placed)
        return "placed";
    if (p->mirrored)
        return "mirror";
    if (p->alias)
        return "alias";
    return p->im.gpu ? "import" : "none";
}

static int pool_line(char *buf, size_t n, const char *what, uint64_t pool, const nvn_pool *p)
{
    uint64_t gpu = pool_gpu(p);
    return snprintf(buf, n, "pool %s 0x%llx: memory 0x%llx size 0x%llx flags 0x%x backend %s gpu-align 0x%llx gpu 0x%llx",
                    what, (unsigned long long)pool, (unsigned long long)p->memory, (unsigned long long)p->size,
                    (unsigned)p->flags, pool_backend(p), (unsigned long long)(gpu ? gpu & -gpu : 0),
                    (unsigned long long)gpu);
}

int nvn_pool_log_line(char *buf, size_t n, const char *what, uint64_t pool)
{
    const nvn_pool *p = (const nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    return p ? pool_line(buf, n, what, pool, p) : -1;
}

/** @brief One pool log line (nvn_pool_log_on) for pool p, the guest's object at pool. */
static void pool_log(const char *what, uint64_t pool, const nvn_pool *p)
{
    if (!nvn_pool_log_on() || !p)
        return;
    char line[256];
    pool_line(line, sizeof line, what, pool, p);
    rl_log(RL_LOG_INFO, "nvn-pool", "%s", line);
}

bool nvn_pool_make(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_new(pool, NVN_POOL, sizeof *p);
    if (p) {
        p->memory = memory;
        p->size = size;
        p->flags = flags;
        bool virt = p->flags & NVN_POOL_VIRTUAL;
        if (!virt && pool_back(p, memory, size)) {
            pools_add(p->im.gpu, size, memory, p->im.buf, memory, pool_where(p));
            if (!p->mirrored && rl_gpumem_on())
                (void)nvn_track_add(memory, size);
            capst_track(p);
        } else if (!virt) {
            rl_log(RL_LOG_WARN, "nvn", "memory pool 0x%llx (0x%llx bytes at 0x%llx) is not imported into the host device; "
                   "its GPU address is its guest address",
                   (unsigned long long)pool, (unsigned long long)size, (unsigned long long)memory);
            pools_add(memory, size, memory, NULL, memory, RL_GPUMEM_DEVICE);
        }
        pool_log("init", pool, p);
    }
    return nvn_obj_publish((nvn_obj *)p) != NULL;
}

/**
 * @brief Writes gpu into every field where the driver keeps a GPU address of
 * the guest's pool object at pool: the layer maps a pool once, so each kind of
 * mapping the console makes of it is that one range.
 */
static void pool_ranges(uint8_t *mem, uint64_t pool, uint64_t gpu)
{
    rl_st64(mem, pool + g_layout->pool_gpu, gpu);
    for (uint32_t i = 0; i < g_layout->npool_ranges; i++)
        rl_st64(mem, pool + g_layout->pool_ranges[i], gpu);
}

/**
 * @brief Writes into the guest's pool object at pool, made from builder, the
 * fields the driver's own texture code reads from a pool: what the driver's
 * own nvnMemoryPoolInitialize leaves constant, then the device, flags, GPU
 * addresses, mapping handles (the pool's own address, see
 * nvnh_NvRmGpuMappingModify), storage and size (nothing when the build read
 * no pool layout).
 */
static int pool_fields(rl_ctx *c, uint8_t *mem, uint64_t pool, uint64_t builder)
{
    const struct rl_nvn_layout *l = g_layout;
    nvn_pool *p = (nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    if (!l || !l->pool_fields || !p)
        return RL_OK;
    uint64_t dev = 0;
    int rc = nvn_driver_call(c, mem, "nvnMemoryPoolBuilderGetDevice", &builder, 1, &dev);
    if (rc != RL_OK)
        return rc;
    bool virt = p->flags & NVN_POOL_VIRTUAL;
    const struct rl_nvn_field *f = virt ? l->pool_virtual : l->pool_fields;
    uint32_t n = virt ? l->npool_virtual : l->npool_fields;
    for (uint32_t i = 0; i < n; i++) {
        if (f[i].info >= 0)
            return rl_guest_fatal(c, "nvn", "the driver's pool field 0x%x comes from the GPU information", f[i].off);
        memcpy(mem + pool + f[i].off, f[i].bytes, f[i].len);
    }
    rl_st64(mem, pool + l->pool_device, dev);
    rl_st32(mem, pool + l->pool_flags, p->flags);
    pool_ranges(mem, pool, pool_gpu(p));
    for (uint32_t i = 0; i < l->npool_mappings; i++)
        rl_st64(mem, pool + l->pool_mappings[i], pool);
    rl_st64(mem, pool + l->pool_memory, p->memory);
    rl_st64(mem, pool + l->pool_size, p->size);
    return RL_OK;
}

#define NATIVE_IMAGES 64u

/** @brief The first handle NvRmMemHandleAllocNativeImage hands out; the SDK's own NvRm handles count from 1. */
#define NATIVE_HANDLE_BASE 0x40000000u

static struct {
    bool used;
    uint32_t image;
} g_native_image[NATIVE_IMAGES];

/**
 * @brief NvRmMemHandleAllocNativeImage(NvRmDevice *, uint32_t native image, uint64_t, uint32_t *handle): NvError.
 * The SDK's own makes an NvRm object that remembers the native image in guest memory the layer cannot read back by
 * its handle, so the layer hands out its own handles and remembers which native image each names.
 */
uint64_t nvnh_NvRmMemHandleAllocNativeImage(rl_ctx *c, uint8_t *mem)
{
    uint32_t image = (uint32_t)c->x[1];
    uint64_t out = c->x[3];
    uint32_t slot = NATIVE_IMAGES;
    for (uint32_t i = 0; i < NATIVE_IMAGES && slot == NATIVE_IMAGES; i++)
        if (!g_native_image[i].used)
            slot = i;
    if (slot == NATIVE_IMAGES || !out)
        return (uint64_t)rl_guest_fatal(c, "nvn", "NvRmMemHandleAllocNativeImage: %s",
                                        out ? "more than 64 native images are open" : "no place for the handle");
    g_native_image[slot].used = true;
    g_native_image[slot].image = image;
    rl_st32(mem, out, NATIVE_HANDLE_BASE + slot);
    trace("NvRmMemHandleAllocNativeImage(native image %u) = handle 0x%x", image, NATIVE_HANDLE_BASE + slot);
    c->x[0] = 0;
    return nvn_ret(c);
}

#define NATIVE_BUILDERS 32u

static struct {
    uint64_t builder;
    uint32_t handle;
} g_native_builder[NATIVE_BUILDERS];

/**
 * @brief nvnMemoryPoolBuilderSetNativeHandleNVX(NVNmemoryPoolBuilder *, uint32_t): the graphics device handle of a
 * native image (nn::gs), whose memory the pool is then made of by nvnMemoryPoolInitialize. Kept beside the builder
 * rather than in it, as no getter of the driver reads it back.
 */
uint64_t nvnh_nvnMemoryPoolBuilderSetNativeHandleNVX(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t builder = c->x[0];
    uint32_t handle = (uint32_t)c->x[1], slot = NATIVE_BUILDERS;
    for (uint32_t i = 0; i < NATIVE_BUILDERS; i++) {
        if (g_native_builder[i].builder == builder) {
            slot = i;
            break;
        }
        if (slot == NATIVE_BUILDERS && !g_native_builder[i].builder)
            slot = i;
    }
    if (slot == NATIVE_BUILDERS)
        return (uint64_t)rl_guest_fatal(c, "nvn", "more than %u native image pool builders are open", NATIVE_BUILDERS);
    g_native_builder[slot].builder = builder;
    g_native_builder[slot].handle = handle;
    trace("nvnMemoryPoolBuilderSetNativeHandleNVX(0x%llx, %u)", (unsigned long long)builder, handle);
    return nvn_ret(c);
}

/** @brief The native handle set on builder, taken out of the table; false when none. */
static bool native_handle_take(uint64_t builder, uint32_t *handle)
{
    for (uint32_t i = 0; i < NATIVE_BUILDERS; i++)
        if (g_native_builder[i].builder == builder) {
            *handle = g_native_builder[i].handle;
            g_native_builder[i].builder = 0;
            return true;
        }
    return false;
}

/** @brief nvnMemoryPoolInitialize(NVNmemoryPool *, const NVNmemoryPoolBuilder *): NVNboolean. */
uint64_t nvnh_nvnMemoryPoolInitialize(rl_ctx *c, uint8_t *mem)
{
    uint64_t pool = c->x[0], builder = c->x[1], memory = 0, size = 0, flags = 0;
    int rc = nvn_driver_call(c, mem, "nvnMemoryPoolBuilderGetMemory", &builder, 1, &memory);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnMemoryPoolBuilderGetSize", &builder, 1, &size);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnMemoryPoolBuilderGetFlags", &builder, 1, &flags);
    if (rc != RL_OK)
        return (uint64_t)rc;
    uint32_t native;
    if (native_handle_take(builder, &native)) {
        uint32_t slot = native - NATIVE_HANDLE_BASE;
        if (native < NATIVE_HANDLE_BASE || slot >= NATIVE_IMAGES || !g_native_image[slot].used ||
            !rl_gsv_native_image_region(g_native_image[slot].image, &memory, &size))
            return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolInitialize from native handle 0x%x, which names no native image bound to memory",
                                            native);
    }
    /* Queued replay can see a pool only through commands recorded before it; a pool over bytes no pool or kept import
     * has covered, at an address with no pool object, is invisible to them, so only the other cases wait for the worker. */
    if (!nvn_async_narrow_drains() || nvn_obj_get(pool, NVN_POOL) || !nvn_pool_range_fresh(memory, size))
        nvn_async_drain();
    bool ok = nvn_pool_make(pool, memory, size, (uint32_t)flags);
    if (ok && (rc = pool_fields(c, mem, pool, builder)) != RL_OK)
        return (uint64_t)rc;
    trace("nvnMemoryPoolInitialize(0x%llx, memory 0x%llx, size 0x%llx, flags 0x%x)", (unsigned long long)pool,
          (unsigned long long)memory, (unsigned long long)size, (unsigned)flags);
    c->x[0] = ok;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolFinalize(NVNmemoryPool *). */
uint64_t nvnh_nvnMemoryPoolFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = (nvn_pool *)nvn_obj_get(c->x[0], NVN_POOL);
    pool_log("final", c->x[0], p);
    if (p && !p->im.gpu && !(p->flags & NVN_POOL_VIRTUAL))
        pools_remove(p->memory, p->size, NULL);
    capst_untrack(p);
    if (p && p->im.gpu) {
        /* A kept import's span stays in the table: the device may still run commands the game recorded while the
         * pool lived, and the memory is still there. */
        if (p->alias) {
            pools_remove(p->im.gpu, p->size, p->im.buf);
            memset(&p->im, 0, sizeof p->im);
        } else if (p->mirrored && mirror_keep()) {
            kept_put(p->memory, p->size, &p->im, true);
            memset(&p->im, 0, sizeof p->im);
        } else if (p->mirrored) {
            pools_remove(p->im.gpu, p->size, p->im.buf);
            nvn_mirror_free(&p->im);
        } else if (p->im.placed) {
            /* A placement is not kept past its pool: the pages go back to the guest with their bytes, as a mirror
             * frees its copy. Kept, a finalized placement stalled a scene load on the Thor (Turnip): the game
             * waited forever on work after it finalized such a pool, with no host mapping change to the range
             * after the finalize (measured; the mechanism inside the driver is not known). */
            pools_remove(p->im.gpu, p->size, p->im.buf);
            nvn_vk_unimport_keep(&p->im, true);
        } else {
            kept_put(p->memory, p->size, &p->im, false);
            memset(&p->im, 0, sizeof p->im);
        }
    }
    nvn_obj_free(p ? &p->o : NULL);
    return nvn_ret(c);
}

static nvn_pool *pool_of(rl_ctx *c, uint64_t a) { return (nvn_pool *)nvn_obj_get(a ? a : c->x[0], NVN_POOL); }

/** @brief nvnMemoryPoolMap(const NVNmemoryPool *): the storage, which the game's CPU writes in place. */
uint64_t nvnh_nvnMemoryPoolMap(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? p->memory : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolFlushMappedRange(const NVNmemoryPool *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnMemoryPoolFlushMappedRange(rl_ctx *c, uint8_t *mem)
{
    nvn_capture_take_flush(mem);
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolInvalidateMappedRange(const NVNmemoryPool *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnMemoryPoolInvalidateMappedRange(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetBufferAddress(const NVNmemoryPool *): its GPU address. */
uint64_t nvnh_nvnMemoryPoolGetBufferAddress(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? pool_gpu(p) : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetFlags(const NVNmemoryPool *). */
uint64_t nvnh_nvnMemoryPoolGetFlags(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? p->flags : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetSize(const NVNmemoryPool *). */
uint64_t nvnh_nvnMemoryPoolGetSize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? p->size : 0;
    return nvn_ret(c);
}

/**
 * @brief nvnMemoryPoolMapVirtual(NVNmemoryPool *, int, const NVNmappingRequest *):
 * NVNboolean. As the driver: the pool must be virtual, and each request's
 * offsets and size must be multiples of the page size, the device's answer
 * for the info the build found the driver's mapping reads (false otherwise); a
 * request without a physical pool unmaps. The virtual pool's GPU addresses
 * reach the physical pages mapped into it: a second host import of the
 * physical pool's guest bytes, from the mapped distance, with the device
 * address the host gives it. As on the console, that range is the virtual
 * pool's own on hosts that address each allocation apart; a host whose
 * device addresses are the host pointers (llvmpipe) gives it the physical
 * pool's addresses of the same bytes instead, which reach the same bytes. A physical pool that is a mirror needs no
 * second buffer: the virtual pool's addresses are the mirror's from the mapped distance. One import is one linear
 * map, so every request must map at the same distance into the same pool,
 * and anything else stops. The storage class (the page kind) only chooses
 * how the console's GPU compresses the pages, which the host does not model.
 */
uint64_t nvnh_nvnMemoryPoolMapVirtual(rl_ctx *c, uint8_t *mem)
{
    uint64_t pool = c->x[0], req = c->x[2];
    int32_t n = (int32_t)c->x[1];
    nvn_pool *p = (nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    if (!p || !(p->flags & NVN_POOL_VIRTUAL)) {
        c->x[0] = 0;
        return nvn_ret(c);
    }
    if (!g_layout || !g_layout->nints)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolMapVirtual: the build read no %s driver layout",
                                        nvn_version_name());
    if (g_layout->pool_page_info == RL_NVN_NONE)
        return (uint64_t)rl_guest_fatal(c, "nvn",
                                        "nvnMemoryPoolMapVirtual: the build found no page size the %s driver checks "
                                        "mappings against",
                                        nvn_version_name());
    int32_t page_size = 0;
    int rc = device_integer(c, mem, g_layout->pool_page_info, &page_size);
    if (rc != RL_OK)
        return (uint64_t)rc;
    if (page_size <= 0 || (page_size & (page_size - 1)))
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolMapVirtual: the driver's page size %d is no power of two",
                                        page_size);
    const uint64_t page = (uint64_t)page_size;
    for (int32_t i = 0; i < n; i++) {
        uint64_t r = req + 0x28 * (uint64_t)i;
        uint64_t phys = rl_ld64(mem, r), poff = rl_ld64(mem, r + 8), voff = rl_ld64(mem, r + 16);
        uint64_t size = rl_ld64(mem, r + 24);
        if ((poff | voff | size) & (page - 1)) {
            c->x[0] = 0;
            return nvn_ret(c);
        }
        if (!phys)
            continue;
        nvn_pool *q = (nvn_pool *)nvn_obj_get(phys, NVN_POOL);
        if (!q || (q->flags & NVN_POOL_VIRTUAL) || poff > q->size || size > q->size - poff || voff > p->size ||
            size > p->size - voff)
            return (uint64_t)rl_guest_fatal(c, "nvn",
                                            "nvnMemoryPoolMapVirtual(0x%llx): request %d maps 0x%llx bytes of pool 0x%llx "
                                            "at 0x%llx to 0x%llx, outside the pools",
                                            (unsigned long long)pool, i, (unsigned long long)size,
                                            (unsigned long long)phys, (unsigned long long)poff,
                                            (unsigned long long)voff);
        if (poff < voff || p->size > q->size - (poff - voff))
            return (uint64_t)rl_guest_fatal(c, "nvn",
                                            "nvnMemoryPoolMapVirtual(0x%llx): request %d maps the virtual pool past the "
                                            "ends of pool 0x%llx (not implemented)",
                                            (unsigned long long)pool, i, (unsigned long long)phys);
        uint64_t memory = q->memory + poff - voff;
        if (p->mapped && (p->memory != memory || p->phys != phys))
            return (uint64_t)rl_guest_fatal(c, "nvn",
                                            "nvnMemoryPoolMapVirtual(0x%llx): request %d maps pages from another place "
                                            "than earlier ones (only one linear range per virtual pool is implemented)",
                                            (unsigned long long)pool, i);
        if (!p->mapped) {
            if (q->mirrored || q->im.placed) {
                p->im = (nvn_import){ .buf = q->im.buf, .memory = NULL, .gpu = q->im.gpu + (poff - voff) };
                p->alias = true;
            } else if (!q->im.gpu ||
                       (!kept_take(memory, p->size, &p->im) && !nvn_vk_import(memory, p->size, NULL, &p->im))) {
                return (uint64_t)rl_guest_fatal(c, "nvn",
                                                "nvnMemoryPoolMapVirtual(0x%llx): pool 0x%llx is not in the host "
                                                "device, or its bytes from 0x%llx cannot be imported again",
                                                (unsigned long long)pool, (unsigned long long)phys,
                                                (unsigned long long)(poff - voff));
            }
            pools_add(p->im.gpu, p->size, memory, p->im.buf, p->alias ? q->memory : memory, pool_where(q));
        }
        p->memory = memory;
        p->phys = phys;
        p->mapped = true;
    }
    if (g_layout->pool_fields)
        pool_ranges(mem, pool, p->im.gpu);
    trace("nvnMemoryPoolMapVirtual(0x%llx, %d requests): GPU 0x%llx over guest 0x%llx", (unsigned long long)pool, n,
          (unsigned long long)p->im.gpu, (unsigned long long)p->memory);
    c->x[0] = 1;
    return nvn_ret(c);
}

/**
 * @brief NvRmGpuMappingModify(NvRmGpuMapping *, uint64_t offset, uint64_t
 * size, const params *): NvError. The layer owns every pool's GPU mapping and
 * leaves the pool's own address where the driver keeps its mapping handles,
 * so the only handles the driver's kept code passes are pools. The driver's
 * own nvnTextureInitialize calls it to give a compressible pool's pages
 * under a texture the texture's page kind (the u32 at params); kinds only
 * choose how the console's GPU compresses the pages, which the host does
 * not model, so it checks the range (within the pool rounded up to the 64
 * KiB big page the driver aligns to) and succeeds. A NULL params is the SDK's
 * own NvError 4 (bad parameter); a handle that is no pool stops.
 */
uint64_t nvnh_NvRmGpuMappingModify(rl_ctx *c, uint8_t *mem)
{
    uint64_t h = c->x[0], off = c->x[1], size = c->x[2], params = c->x[3];
    nvn_pool *p = (nvn_pool *)nvn_obj_get(h, NVN_POOL);
    if (!p)
        return (uint64_t)rl_guest_fatal(c, "nvn", "NvRmGpuMappingModify on 0x%llx, which is no memory pool mapping of the NVN2 layer",
                                        (unsigned long long)h);
    if (!params) {
        c->x[0] = 4;
        return nvn_ret(c);
    }
    uint64_t end = (p->size + 0xffffu) & ~(uint64_t)0xffff;
    if (off >= p->size || size > end - off)
        return (uint64_t)rl_guest_fatal(c, "nvn",
                                        "NvRmGpuMappingModify(pool 0x%llx): 0x%llx bytes at 0x%llx, outside its 0x%llx bytes",
                                        (unsigned long long)h, (unsigned long long)size, (unsigned long long)off,
                                        (unsigned long long)p->size);
    trace("NvRmGpuMappingModify(pool 0x%llx, 0x%llx bytes at 0x%llx, kind 0x%x)", (unsigned long long)h,
          (unsigned long long)size, (unsigned long long)off, (unsigned)rl_ld32(mem, params));
    c->x[0] = 0;
    return nvn_ret(c);
}

uint64_t nvn_pool_gpu(uint64_t pool)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    return p ? pool_gpu(p) : 0;
}

bool nvn_pool_covers(uint64_t memory, uint64_t size)
{
    bool in = false;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n && !in; i++)
        in = g_pools.v[i].memory <= memory && memory + size <= g_pools.v[i].memory + g_pools.v[i].size;
    pthread_rwlock_unlock(&g_pools.lock);
    return in;
}

uint64_t nvn_tex_storage(const nvn_tex_desc *d)
{
    uint64_t size = 0, memory = nvn_pool_memory(d->pool, &size);
    if (size)
        return memory + d->offset;
    return d->storage && nvn_pool_covers(d->storage, d->size ? d->size : 1) ? d->storage : 0;
}

uint64_t nvn_pool_memory(uint64_t pool, uint64_t *size)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    if (size)
        *size = p ? p->size : 0;
    return p ? p->memory : 0;
}

/** @brief nvnBufferInitialize(NVNbuffer *, const NVNbufferBuilder *): NVNboolean. */
uint64_t nvnh_nvnBufferInitialize(rl_ctx *c, uint8_t *mem)
{
    uint64_t buf = c->x[0], builder = c->x[1], pool = 0, offset = 0, size = 0;
    int rc = nvn_driver_call(c, mem, "nvnBufferBuilderGetMemoryPool", &builder, 1, &pool);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnBufferBuilderGetMemoryOffset", &builder, 1, &offset);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnBufferBuilderGetSize", &builder, 1, &size);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_buffer *b = (nvn_buffer *)nvn_obj_new(buf, NVN_BUFFER, sizeof *b);
    if (b) {
        b->pool = pool;
        b->offset = offset;
        b->size = size;
        b->memory = nvn_pool_memory(pool, NULL) + offset;
        b->gpu = nvn_pool_gpu(pool) + offset;
        /* a buffer the CPU fills over memory the GPU drew before: a read of it writes back the images under it, so
         * they are armed as for a texture made there (nvn_vk_arm_aliases) */
        if (nvn_pool_memory(pool, NULL))
            nvn_vk_arm_aliases(b->memory, size);
    }
    c->x[0] = nvn_obj_publish((nvn_obj *)b) != NULL;
    return nvn_ret(c);
}

/** @brief nvnBufferFinalize(NVNbuffer *). */
uint64_t nvnh_nvnBufferFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_BUFFER));
    return nvn_ret(c);
}

static nvn_buffer *buffer_of(rl_ctx *c) { return (nvn_buffer *)nvn_obj_get(c->x[0], NVN_BUFFER); }

/** @brief nvnBufferMap(const NVNbuffer *). */
uint64_t nvnh_nvnBufferMap(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->memory : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetAddress(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetAddress(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->gpu : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetSize(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetSize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->size : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetMemoryPool(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetMemoryPool(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->pool : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetMemoryOffset(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetMemoryOffset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->offset : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferFlushMappedRange(const NVNbuffer *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnBufferFlushMappedRange(rl_ctx *c, uint8_t *mem)
{
    nvn_capture_take_flush(mem);
    return nvn_ret(c);
}

/** @brief nvnBufferInvalidateMappedRange(const NVNbuffer *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnBufferInvalidateMappedRange(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

/** @brief nvnSyncInitialize(NVNsync *, NVNdevice *): NVNboolean. */
uint64_t nvnh_nvnSyncInitialize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = nvn_obj_publish(nvn_obj_new(c->x[0], NVN_SYNC, sizeof(nvn_sync))) != NULL;
    return nvn_ret(c);
}

/** @brief nvnSyncFinalize(NVNsync *). */
uint64_t nvnh_nvnSyncFinalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_SYNC));
    return nvn_ret(c);
}

void nvn_sync_signal(uint64_t sync)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    if (s) {
        s->seq = nvn_vk_submitted();
        s->signaled = true;
    }
}

void nvn_sync_signal_at(uint64_t sync, uint64_t seq)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    if (s) {
        s->seq = seq;
        s->signaled = true;
    }
}

void nvn_sync_queue_mark(uint64_t sync, int delta)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    if (s) {
        if (delta > 0)
            atomic_fetch_add(&s->queued, 1);
        else
            atomic_fetch_sub(&s->queued, 1);
    }
}

bool nvn_sync_has_queued(uint64_t sync)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    return s && atomic_load(&s->queued) != 0;
}

void nvn_sync_fenced(uint64_t sync)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    if (s)
        s->signaled = false;
}

bool nvn_sync_is_signaled(uint64_t sync)
{
    nvn_sync *s = sync ? (nvn_sync *)nvn_obj_get(sync, NVN_SYNC) : NULL;
    return !s || s->signaled;
}

/** @brief NVNsyncWaitResult values. */
enum { SYNC_ALREADY_SIGNALED = 0, SYNC_CONDITION_SATISFIED = 1, SYNC_TIMEOUT_EXPIRED = 2, SYNC_FAILED = 3 };

/**
 * @brief nvnSyncWait(const NVNsync *, uint64_t timeout_ns): NVNsyncWaitResult. A fenced sync whose work the host
 * device is still running is waited for (the batch in flight is the only one, so the wait is short and the timeout
 * does not cut it).
 */
/** @brief nvnSyncWait answers since the last report: [poll or timed][the answer: already signaled, satisfied, timed out, failed]. */
static _Atomic uint64_t sync_answers[2][4];

void nvn_sync_wait_report(double frames)
{
    uint64_t a[2][4];
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 4; k++)
            a[t][k] = atomic_exchange(&sync_answers[t][k], 0);
    rl_log(RL_LOG_INFO, "nvn",
           "nvnSyncWait per present: polls %.1f already signaled, %.1f not yet; timed waits %.1f already signaled, %.1f "
           "satisfied, %.1f timed out",
           (double)a[0][0] / frames, (double)a[0][2] / frames, (double)a[1][0] / frames, (double)a[1][1] / frames,
           (double)a[1][2] / frames);
}

static uint64_t sync_wait_body(rl_ctx *c, uint8_t *mem);

uint64_t nvnh_nvnSyncWait(rl_ctx *c, uint8_t *mem)
{
    bool poll = c->x[1] == 0;
    uint64_t rc = sync_wait_body(c, mem);
    uint64_t k = c->x[0] < 4 ? c->x[0] : 3;
    atomic_fetch_add_explicit(&sync_answers[poll ? 0 : 1][k], 1, memory_order_relaxed);
    return rc;
}

static uint64_t sync_wait_body(rl_ctx *c, uint8_t *mem)
{
    nvn_evlog("SyncWait", c->x[0]);
    /* A sync a set released by a posted event pump signals is the worker's too, until the pump ran. */
    if (nvn_sync_has_queued(c->x[0]) || (nvn_event_pumps_pending() && !nvn_sync_is_signaled(c->x[0]))) {
        /* A poll of a fence the replay worker has not reached is a poll of work the GPU has not finished: not
         * signaled, as on the console; a wait with a time goes through the worker. */
        if (c->x[1] == 0) {
            c->x[0] = SYNC_TIMEOUT_EXPIRED;
            return nvn_ret(c);
        }
        nvn_async_drain();
    }
    (void)mem;
    nvn_sync *s = (nvn_sync *)nvn_obj_get(c->x[0], NVN_SYNC);
    uint64_t rc = SYNC_FAILED;
    if (s && !s->signaled) {
        rc = SYNC_TIMEOUT_EXPIRED;
    } else if (s && s->seq <= nvn_vk_finished()) {
        rc = SYNC_ALREADY_SIGNALED;
    } else if (s) {
        uint64_t timeout = c->x[1];
        bool later = s->seq < nvn_vk_submitted();
        nvn_wait_site = timeout == 0 ? (later ? "nvnSyncWait timeout 0, later batches queued" : "nvnSyncWait timeout 0")
                        : timeout == UINT64_MAX ? (later ? "nvnSyncWait no timeout, later batches queued"
                                                         : "nvnSyncWait no timeout")
                                                : (later ? "nvnSyncWait timed, later batches queued" : "nvnSyncWait timed");
        if (nvn_vk_worker_lock_narrow() && nvn_vk_sync_retire(s->seq)) {
            c->x[0] = SYNC_CONDITION_SATISFIED;
            return nvn_ret(c);
        }
        nvn_lock();
        nvn_vk_settle_through(s->seq);
        nvn_unlock();
        rc = SYNC_CONDITION_SATISFIED;
    }
    c->x[0] = rc;
    return nvn_ret(c);
}
