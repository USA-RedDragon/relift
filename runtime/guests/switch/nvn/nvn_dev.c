#define NVN_COMMIT_TRACK
#include "nvn_memory.h"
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
#include "place.h"
#include "nvn_priv.h"
#include "nvn_async.h"
#include "nvn_capture.h"
#include <stdatomic.h>
#include "nvn_watch.h"
#include "gpumem.h"
#include "vkdev.h"
#include "services.h"
#include <relift/prompts.h>
#include <relift/settings.h>
#include "vi.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

typedef struct nvn_clear_color {
    uint32_t format, rgba[4];
} nvn_clear_color;

typedef struct nvn_device {
    nvn_obj o;
    uint32_t origin_mode, depth_mode;
    /** @brief The builder's flags (nvnDeviceBuilderGetFlags). */
    uint32_t flags;
    /** @brief Whether the driver's fields are written into the guest's device object (see nvn_device_fields). */
    bool fields;
    nvn_clear_color clear_colors[30];
    uint32_t clear_depths[15];
    uint32_t num_clear_colors, num_clear_depths, num_clear_stencils;
    uint8_t clear_stencils[6];
} nvn_device;

typedef struct nvn_queue {
    nvn_obj o;
    uint64_t device;
    uint64_t submits;
} nvn_queue;

/** @brief NVN_MEMORY_POOL_FLAGS_VIRTUAL: a pool of GPU addresses that nvnMemoryPoolMapVirtual backs. */
#define NVN_POOL_VIRTUAL 0x200u

struct vimp {
    nvn_import im;
    uint64_t memory, size;
    uint32_t refs;
};

struct vrun {
    uint64_t voff, size, phys, memory;
    void *buf;
    uint64_t base;
    uint8_t where;
    struct vimp *own;
};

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
    bool mapped, direct_storage;
    struct nvn_pool *next_map;
    uint64_t phys;
    struct vrun *runs;
    uint32_t nruns, rcap;
    bool split;
    uint64_t abase;
    uint8_t awhere;
    /** @brief The pool's storage is a mirror (nvn_mirror.c), not an import. */
    bool mirrored;
    /** @brief A virtual pool whose addresses lie inside its physical pool's mirror: im holds the address and the shared buffer, and owns nothing. */
    bool alias;
    /** @brief Its pages are tracked for RELIFT_NVN_CAPTURE_STATS. */
    bool cap_tracked;
    /** @brief RELIFT_NVN_MIRROR_POOLS picked it: it is mirrored while the others are imported, and kept when finalized. */
    bool picked;
    /** @brief It was an import moved to a mirror at its GPU address (nvn_pool_migrate_due): kept when finalized. */
    bool migrated;
    bool span_kept;
} nvn_pool;

static nvn_pool *virtual_maps;

/** @brief NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED: the CPU writes it write-combined (a streaming pool). */
#define NVN_POOL_CPU_UNCACHED 0x2u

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
    if (!(nvn_capture_stats_on() || nvn_capture_on() || nvn_pool_use_cpu_on()) || p->mirrored || p->alias || !p->size)
        return;
    pthread_mutex_lock(&capst.mu);
    p->cap_tracked = nvn_track_add_marks(p->memory, p->size);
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
    nvn_mirror_take();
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
        /** @brief How the span reaches the host device (pool_backend), for the dispatch log. */
        const char *backend;
        /** @brief An imported pool's own span: the guest object (0 otherwise) and its NVN flags. */
        uint64_t owner;
        uint32_t flags;
        /** @brief Its move to a mirror (nvn_pool_stored): 0 not asked yet, 1 wanted, 2 decided (moved or kept). */
        uint8_t migrate;
    } *v;
    uint32_t n, cap;
    uint64_t max;
    /** @brief Counts the changes to the spans, for the pool table (nvn_pools.c). */
    uint64_t gen;
    /** @brief Counts the spans taken away: a span added only makes more addresses resolve. */
    uint64_t cuts;
} g_pools = { PTHREAD_RWLOCK_INITIALIZER, NULL, 0, 0, 0, 0, 0 };

/* Span writers serialize under g_pools.lock. A kept import still counts after guest finalize. */
static atomic_uint host_spans;

bool nvn_pool_has_host(void) { return atomic_load_explicit(&host_spans, memory_order_relaxed) != 0; }

size_t nvn_pool_name(uint64_t gpu, char *out, size_t n)
{
    size_t w = 0;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (gpu >= p->gpu && gpu - p->gpu < p->size)
            w += (size_t)snprintf(out + w, w < n ? n - w : 0, "%spool 0x%llx size 0x%llx %s +0x%llx", w ? " / " : "",
                                  (unsigned long long)p->memory, (unsigned long long)p->size,
                                  p->backend ? p->backend : "?", (unsigned long long)(gpu - p->gpu));
    }
    pthread_rwlock_unlock(&g_pools.lock);
    if (!w)
        w = (size_t)snprintf(out, n, "no pool");
    return w;
}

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

static uint32_t changed_span;
static enum { SPAN_INSERT, SPAN_ERASE, SPAN_REBIND } span_change;

static void pools_add(uint64_t gpu, uint64_t size, uint64_t memory, void *buf, uint64_t base, uint8_t where,
                      const char *backend)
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
    g_pools.v[i].backend = backend;
    if (where == RL_GPUMEM_HOST)
        atomic_fetch_add_explicit(&host_spans, 1, memory_order_relaxed);
    g_pools.v[i].owner = 0;
    g_pools.v[i].flags = 0;
    g_pools.v[i].migrate = 0;
    if (size > g_pools.max)
        g_pools.max = size;
    changed_span = i;
    span_change = SPAN_INSERT;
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
    /** @brief Order of keeping: the bound (kept_max) moves the oldest import first. */
    uint64_t seq;
} *g_kept;
static uint32_t g_kept_n, g_kept_cap;
static uint64_t g_kept_seq;
static pthread_mutex_t g_kept_lock = PTHREAD_MUTEX_INITIALIZER;

static void pools_remove(uint64_t gpu, uint64_t size, void *buf);

/**
 * @brief Frees the kept imports overlapping guest [memory, memory + size), but for one of exactly that range when
 * keep_exact is set; a placed one gives its range the bytes back when keep_bytes is set. kind -1 frees both kinds, 0
 * only imports, 1 only mirrors.
 */
static void kept_release(uint64_t memory, uint64_t size, bool keep_exact, bool keep_bytes, int kind)
{
    nvn_import gone[16];
    uint64_t gone_size[16], gone_addr[16];
    bool gone_mirror[16];
    uint32_t n = 0;
    do {
        n = 0;
        pthread_mutex_lock(&g_kept_lock);
        for (uint32_t i = 0; i < g_kept_n && n < 16;) {
            struct kept_import *k = &g_kept[i];
            bool overlap = k->memory < memory + size && memory < k->memory + k->size && (kind < 0 || k->mirror == (kind == 1));
            if (overlap && !(keep_exact && k->memory == memory && k->size == size)) {
                gone_size[n] = k->size;
                gone_addr[n] = k->memory;
                gone_mirror[n] = k->mirror;
                gone[n++] = k->im;
                *k = g_kept[--g_kept_n];
            } else {
                i++;
            }
        }
        pthread_mutex_unlock(&g_kept_lock);
        for (uint32_t i = 0; i < n; i++) {
            nvn_untile_note_page_change(gone_addr[i], gone_size[i], NVN_MOVE_KEPT_RELEASE);
            pools_remove(gone[i].gpu, gone_size[i], gone[i].buf);
            if (gone_mirror[i])
                nvn_mirror_free_late(&gone[i]);
            else if (gone[i].placed)
                nvn_vk_unimport_keep(&gone[i], keep_bytes);
            else
                /* the batch being recorded may read it (a texture refresh looked its span up): it goes after that */
                nvn_vk_unimport_late(&gone[i]);
        }
    } while (n == 16);
}

/**
 * @brief The guest discards pages (keep false): kept imports over them would hold the old pages, so they go. Or it
 * takes write access from pages keeping their bytes (keep true), as transfer memory does when it hands them to
 * another user: kept imports over them go, and a placed one gives the range its bytes back. An import keeps its pages
 * writable for the host driver (rl_vm.host_import_hook), so the guest's protection applies once its buffer is freed.
 */
static void kept_discard(uint64_t addr, uint64_t size, bool keep)
{
    if (keep)
        kept_release(addr, size, false, true, 0);
    else
        kept_release(addr, size, false, false, -1);
}

/** @brief A pool finalize's narrow span wait (nvn_async_wait_span) on this thread, and the batch it must see finish. */
static _Thread_local bool t_span_narrow;
static _Thread_local uint64_t t_span_vk;

/** @brief nvn_kept_max_force's bytes; -1 reads RELIFT_NVN_KEPT_MAX. */
static int64_t kept_max_forced = -1;

void nvn_kept_max_force(int64_t bytes) { kept_max_forced = bytes; }

/**
 * @brief The most bytes of kept host imports (RELIFT_NVN_KEPT_MAX, default 64 MiB) on a host that revalidates every
 * userptr import per submit (nvn_vk_import_revalidates), else 0 for no bound.
 */
static uint64_t kept_max(void)
{
    if (!nvn_vk_import_revalidates())
        return 0;
    if (kept_max_forced >= 0)
        return (uint64_t)kept_max_forced;
    const char *v = getenv("RELIFT_NVN_KEPT_MAX");
    return v && *v ? strtoull(v, NULL, 0) : 64ull << 20;
}

static void span_rebind(uint64_t gpu, uint64_t size, void *from, void *to, uint8_t where, const char *backend);

/**
 * @brief Keeps the kept imports' bytes under max (0: no bound) by moving the oldest into kept mirrors at the same
 * device address (nvn_mirror_make_at), never freeing a range the guest may still reach (mr4, mr5). An import whose
 * address no mirror can take is imported again at it and stays kept. The device is idle (kept_put waited).
 */
static void kept_bound(uint64_t max)
{
    if (!max)
        return;
    for (uint32_t tries = 0; tries < 64; tries++) {
        pthread_mutex_lock(&g_kept_lock);
        uint64_t bytes = 0;
        int32_t old_i = -1;
        for (uint32_t i = 0; i < g_kept_n; i++)
            if (!g_kept[i].mirror && !g_kept[i].im.placed) {
                bytes += g_kept[i].size;
                if (old_i < 0 || g_kept[i].seq < g_kept[old_i].seq)
                    old_i = (int32_t)i;
            }
        if (bytes <= max || old_i < 0) {
            pthread_mutex_unlock(&g_kept_lock);
            return;
        }
        struct kept_import k = g_kept[old_i];
        g_kept[old_i] = g_kept[--g_kept_n];
        pthread_mutex_unlock(&g_kept_lock);
        nvn_import old = k.im, gone = old, mirror;
        nvn_vk_replay_va_lock();
        nvn_vk_unimport_keep(&gone, true);
        bool moved = nvn_mirror_make_at(k.memory, k.size, &old, &mirror);
        if (moved && mirror.gpu != old.gpu) {
            nvn_mirror_free(&mirror);
            moved = false;
        }
        nvn_import again;
        bool ok = moved || (nvn_vk_import(k.memory, k.size, &old, &again) && again.gpu == old.gpu);
        nvn_vk_replay_va_unlock();
        if (!ok) {
            rl_log(RL_LOG_ERROR, "nvn",
                   "kept memory pool over 0x%llx (0x%llx bytes) lost its GPU address 0x%llx moving to device memory",
                   (unsigned long long)k.memory, (unsigned long long)k.size, (unsigned long long)old.gpu);
            pools_remove(old.gpu, k.size, old.buf);
            continue;
        }
        nvn_import now = moved ? mirror : again;
        span_rebind(old.gpu, k.size, old.buf, now.buf, moved ? RL_GPUMEM_MIRROR : RL_GPUMEM_HOST,
                    moved ? "mirror" : "import");
        pthread_mutex_lock(&g_kept_lock);
        if (g_kept_n < g_kept_cap)
            g_kept[g_kept_n++] = (struct kept_import){ k.memory, k.size, now, moved, k.seq };
        pthread_mutex_unlock(&g_kept_lock);
        if (!moved)
            return; /* this host gives a mirror no fixed address: the bound cannot hold here */
    }
}

static void kept_put(uint64_t memory, uint64_t size, const nvn_import *im, bool mirror)
{
    /* A finalize returns after the device is done with the pool, as it did when the import was freed: the game may
     * write the pages at once. After a narrow span wait only the batches that may reach the span need to be done:
     * kept_put frees nothing the device could still use. */
    nvn_why_set(NVN_WHY_IDLE, memory, memory + size, 0, "kept_put: a finalize returns the pool's pages");
    if (!t_span_narrow || !nvn_span_device_wait(t_span_vk))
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
    g_kept[g_kept_n++] = (struct kept_import){ memory, size, *im, mirror, ++g_kept_seq };
    __atomic_store_n(&NVN_VM_RELEASE_HOOK, kept_discard, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_kept_lock);
    kept_bound(kept_max());
}

/**
 * @brief Takes the kept import (a kept mirror with mirror set) of exactly guest [memory, memory + size) into out; frees
 */
static bool kept_take_span(uint64_t memory, uint64_t size, nvn_import *out, bool mirror, bool keep_span)
{
    kept_release(memory, size, true, true, -1);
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
        if (!keep_span)
            pools_remove(out->gpu, size, out->buf);
        nvn_watch_release(memory, size);
    }
    return found;
}

static bool kept_take_kind(uint64_t memory, uint64_t size, nvn_import *out, bool mirror)
{
    return kept_take_span(memory, size, out, mirror, false);
}

static bool kept_take(uint64_t memory, uint64_t size, nvn_import *out) { return kept_take_kind(memory, size, out, false); }

static int mirror_keep_on = -1;
static int8_t mirror_keep_ab = -1;

/**
 * @brief RELIFT_NVN_MIRROR_KEEP=1: a finalized pool's mirror is kept as an import is (kept_put). On Switch 2 a pool's
 * GPU address is its CPU address and its pages stay mapped after a finalize, so the game's GPU work may still write
 * through it; freed, the mirror's device range went to a new pool and such a write lost the device (mr4, mr5). Kept,
 * its buffer and so its device range stay reserved until a pool over another range overlaps it or the guest
 * discards its pages, and a pool made again over exactly its range takes it back. On by default for every mirrored
 * pool (mirror mode, a host that cannot import, or a pool RELIFT_NVN_MIRROR_POOLS picks): freeing is a use after free
 * of the device range, so RELIFT_NVN_MIRROR_KEEP=0 only reproduces that loss.
 */
static int mirror_keep(void)
{
    if (__builtin_expect(mirror_keep_on < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_MIRROR_KEEP");
        mirror_keep_on = v && !strcmp(v, "0") ? 0 : 1;
    }
    return nvn_flag("RELIFT_NVN_MIRROR_KEEP", &mirror_keep_on, &mirror_keep_ab);
}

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
            if (g_pools.v[i].where == RL_GPUMEM_HOST)
                atomic_fetch_sub_explicit(&host_spans, 1, memory_order_relaxed);
            memmove(&g_pools.v[i], &g_pools.v[i + 1], (g_pools.n - i - 1) * sizeof *g_pools.v);
            g_pools.n--;
            changed_span = i;
            span_change = SPAN_ERASE;
            __atomic_add_fetch(&g_pools.gen, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pools.cuts, 1, __ATOMIC_RELEASE);
            break;
        }
    pthread_rwlock_unlock(&g_pools.lock);
}

/*
 * Moving an imported pool to a mirror at run time, at its GPU address.
 *
 * On a discrete GPU an imported pool is host memory the device reaches over the bus: a program that stores into it,
 * and above all one that updates it atomically, pays the bus for each access. A pool such a program writes is moved,
 * once, to a mirror in device memory (nvn_mirror.c) at the same device address, so every address the game holds of it
 * stays valid: the import is freed and the mirror made with the import's opaque capture addresses (host address
 * replay, nvn_mirror_make_at) under the replay address lock, with no other allocation in between. The move is asked
 * for where a draw or dispatch binds the pool as storage its program stores to (nvn_pool_stored), decided by
 * nvn_pool_wants_mirror, and made on the replay thread between batches (nvn_pool_migrate_due): the batch that asked
 * runs on the import, every batch is then finished (its writes are in the guest's pages), and the new mirror's pages
 * all start dirty, so its first sync uploads the guest's bytes (the device's writes and every CPU write until then)
 * before any work recorded after it. From then on it is a mirror like one made at the pool's creation. When the
 * device does not give the address back, the import takes it back (the probe on NVIDIA gives it both ways); a pool
 * that gets neither stops the replay, as no address the game holds may move.
 *
 * Pools not moved: a pool whose guest bytes another span reaches (a virtual pool's import or alias over it, a kept
 * import, another pool over the same pages): two device buffers over the same bytes would not stay equal. Placed
 * pools, hosts without address replay, the memory report (rl_gpumem_on, which tracks imports itself), and
 * RELIFT_NVN_MIGRATE=0 (measuring only).
 */

/** @brief nvn.memory: how pools reach the host device (see nvn_pool_back). */
enum { MEMORY_AUTO = 0, MEMORY_IMPORT = 1, MEMORY_MIRROR = 2, MEMORY_PLACED = 3 };

/**
 * @brief Held over a pool's creation, finalize and virtual mapping on the guest's threads and over a move on the
 * replay thread, which only tries it (a busy lock leaves the move for a later batch boundary), so the replay never
 * waits for a guest thread that waits for the replay.
 */
static pthread_mutex_t g_migrate = PTHREAD_MUTEX_INITIALIZER;
/** @brief A span is wanted (migrate 1) and not moved yet. */
static uint32_t g_migrate_wanted;
static uint64_t g_migrated, g_migrate_kept;

/** @brief The nvn.memory setting, read through its cell: nvn_pool_stored and the pool paths ask per binding. */
static int nvn_memory_mode(void)
{
    static rl_setting_cache c;
    return (int)rl_setting_cached("nvn.memory", RL_SETTING_ENUM, &c);
}

static int migrate_cache = -1;
static int8_t migrate_ab = -1;

void nvn_pool_migrate_force(int on) { migrate_cache = on; }

/** @brief For tests: the mirror made for a move is taken as given another address (the import takes it back). */
static bool g_migrate_fail;

void nvn_pool_migrate_fail_force(bool on) { g_migrate_fail = on; }

/**
 * @brief Whether this run moves pools (RELIFT_NVN_MIGRATE, on unless 0; address replay, as replay says; imports in
 * use).
 */
static bool migrate_on_with(bool replay)
{
    if (!replay || nvn_flag_on("RELIFT_NVN_MIGRATE", &migrate_cache, &migrate_ab) <= 0)
        return false;
    int mode = nvn_memory_mode();
    return mode == MEMORY_AUTO || mode == MEMORY_IMPORT;
}

static bool migrate_on(void) { return migrate_on_with(nvn_vk_address_replay()); }

bool nvn_pool_wants_mirror(uint32_t flags, uint64_t size)
{
    (void)size;
    /* A CPU-uncached pool is one the console's CPU streams into write-combined, every frame: as a mirror each such
     * page is uploaded again (measured on Ocarina: moving 0x1042f80000, flags 0x22, about 230 CPU-written pages a
     * present, made the frame slower). */
    return !(flags & NVN_POOL_CPU_UNCACHED);
}

/** @brief Marks the imported pool span at gpu, made by nvn_pool_make for the guest object owner, as movable. */
static void span_own(uint64_t gpu, uint64_t size, void *buf, uint64_t owner, uint32_t flags)
{
    pthread_rwlock_wrlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++)
        if (g_pools.v[i].buf == buf && g_pools.v[i].gpu == gpu && g_pools.v[i].size == size) {
            g_pools.v[i].owner = owner;
            g_pools.v[i].flags = flags;
            break;
        }
    pthread_rwlock_unlock(&g_pools.lock);
}

static bool span_retake(const nvn_pool *p, uint64_t owner)
{
    bool found = false;
    pthread_rwlock_wrlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; ++i) {
        struct pool_span *span = &g_pools.v[i];
        if (span->buf == p->im.buf && span->gpu == p->im.gpu && span->size == p->size &&
            span->memory == p->memory && span->base == p->memory) {
            span->owner = owner;
            span->flags = p->flags;
            span->migrate = 0;
            found = true;
            break;
        }
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return found;
}

/** @brief Gives the span at gpu over buffer from the buffer to (NULL: none while it changes) and where it lives. */
static void span_rebind(uint64_t gpu, uint64_t size, void *from, void *to, uint8_t where, const char *backend)
{
    pthread_rwlock_wrlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++)
        if (g_pools.v[i].buf == from && g_pools.v[i].gpu == gpu && g_pools.v[i].size == size) {
            g_pools.v[i].buf = to;
            if (g_pools.v[i].where != where) {
                if (where == RL_GPUMEM_HOST)
                    atomic_fetch_add_explicit(&host_spans, 1, memory_order_relaxed);
                else if (g_pools.v[i].where == RL_GPUMEM_HOST)
                    atomic_fetch_sub_explicit(&host_spans, 1, memory_order_relaxed);
            }
            g_pools.v[i].where = where;
            g_pools.v[i].backend = backend;
            g_pools.v[i].migrate = 2;
            changed_span = i;
            span_change = SPAN_REBIND;
            __atomic_add_fetch(&g_pools.gen, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_pools.cuts, 1, __ATOMIC_RELEASE);
            break;
        }
    pthread_rwlock_unlock(&g_pools.lock);
}

/**
 * @brief The owned span holding gpu, under g_pools.lock read: the one whose migrate decision nvn_pool_stored makes.
 */
static struct pool_span *stored_span(uint64_t gpu)
{
    uint32_t a = 0, b = g_pools.n;
    while (a < b) {
        uint32_t m = a + (b - a) / 2;
        if (g_pools.v[m].gpu <= gpu)
            a = m + 1;
        else
            b = m;
    }
    for (uint32_t i = a; i-- > 0 && gpu - g_pools.v[i].gpu < g_pools.max;) {
        struct pool_span *p = &g_pools.v[i];
        if (gpu - p->gpu >= p->size || !p->owner)
            continue;
        return p;
    }
    return NULL;
}

/** @brief How many times nvn_pool_stored read the move setting (nvn_pool_stored_setting_reads). */
static uint64_t g_stored_reads;

uint64_t nvn_pool_stored_setting_reads(void) { return __atomic_load_n(&g_stored_reads, __ATOMIC_RELAXED); }

#ifdef RL_CHECKS
uint64_t nvn_test_store_gpu;
#endif

void nvn_pool_stored(uint64_t gpu)
{
    if (gpu && nvn_spec_guard((nvn_effect){ .kind = NVN_POOL_STORE, .gpu = gpu }))
        return;
    if (!gpu)
        return;
    /* A span decides once: after its decision (or with no owned span here) nothing is left to do, so the setting
     * behind migrate_on, a lookup by name, is read only for an undecided span. Measured on the Thor's FE plaza: ~2,500
     * calls per present (every storage buffer of every storing dispatch), 3.7 ms of the replay thread, 2.1 ms of it
     * in the lookup. */
    pthread_rwlock_rdlock(&g_pools.lock);
    struct pool_span *sp = stored_span(gpu);
    bool undecided = sp && !__atomic_load_n(&sp->migrate, __ATOMIC_RELAXED);
    pthread_rwlock_unlock(&g_pools.lock);
    if (!undecided)
        return;
    __atomic_add_fetch(&g_stored_reads, 1, __ATOMIC_RELAXED);
#ifdef RL_CHECKS
    if (gpu == nvn_test_store_gpu) {
        /* Exercise the real flush and due-flag consumption, without replacing
         * a live import on devices lacking address replay. */
        __atomic_store_n(&g_migrate_wanted, 1, __ATOMIC_RELEASE);
        return;
    }
#endif
    if (!migrate_on())
        return;
    /* Looked up again: the spans may have changed while the lock was let go. */
    pthread_rwlock_rdlock(&g_pools.lock);
    struct pool_span *p = stored_span(gpu);
    /* a byte store under the read lock: another thread's store of the same decision races harmlessly */
    if (p && !__atomic_load_n(&p->migrate, __ATOMIC_RELAXED)) {
        bool want = nvn_pool_wants_mirror(p->flags, p->size);
        __atomic_store_n(&p->migrate, want ? 1 : 2, __ATOMIC_RELAXED);
        if (want)
            __atomic_store_n(&g_migrate_wanted, 1, __ATOMIC_RELEASE);
    }
    pthread_rwlock_unlock(&g_pools.lock);
}

bool nvn_pool_migrations_due(void) { return __atomic_load_n(&g_migrate_wanted, __ATOMIC_ACQUIRE) != 0; }

void nvn_pool_migrate_counts(uint64_t *moved, uint64_t *kept)
{
    *moved = __atomic_load_n(&g_migrated, __ATOMIC_ACQUIRE);
    *kept = __atomic_load_n(&g_migrate_kept, __ATOMIC_ACQUIRE);
}

static rl_gpumem_where pool_where(const nvn_pool *p);
static const char *pool_backend(const nvn_pool *p);
static void capst_untrack(nvn_pool *p);
static void pu_set_backend(const nvn_pool *p);

/** @brief Whether only span i reaches guest [memory, memory + size) and no kept buffer does. g_pools.lock held. */
static bool span_alone(uint32_t i, uint64_t memory, uint64_t size)
{
    for (uint32_t k = 0; k < g_pools.n; k++)
        if (k != i && g_pools.v[k].memory < memory + size && memory < g_pools.v[k].memory + g_pools.v[k].size)
            return false;
    bool alone = true;
    pthread_mutex_lock(&g_kept_lock);
    for (uint32_t k = 0; k < g_kept_n && alone; k++)
        if (g_kept[k].memory < memory + size && memory < g_kept[k].memory + g_kept[k].size)
            alone = false;
    pthread_mutex_unlock(&g_kept_lock);
    return alone;
}

/** @brief A wanted span, copied out of the list for its move. */
typedef struct migrate_want {
    uint64_t owner, gpu, size, memory;
    void *buf;
    bool alone;
} migrate_want;

/** @brief Moves one wanted pool (g_migrate held, nothing recording, device idle); false if its address is lost. */
static bool migrate_one(const migrate_want *w)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_get(w->owner, NVN_POOL);
    if (!p || p->mirrored || p->alias || p->im.placed || (p->flags & NVN_POOL_VIRTUAL) || p->im.gpu != w->gpu ||
        p->im.buf != w->buf || p->memory != w->memory || p->size != w->size || !p->im.mem_opaque)
        return true;
    if (!w->alone) {
        __atomic_add_fetch(&g_migrate_kept, 1, __ATOMIC_RELAXED);
        rl_log(RL_LOG_INFO, "nvn",
               "memory pool over 0x%llx (0x%llx bytes) stays imported: another buffer reaches its bytes",
               (unsigned long long)w->memory, (unsigned long long)w->size);
        return true;
    }
    capst_untrack(p);
    span_rebind(w->gpu, w->size, w->buf, NULL, RL_GPUMEM_HOST, "moving");
    nvn_import old = p->im, gone = old, mirror;
    nvn_vk_replay_va_lock();
    nvn_vk_unimport_keep(&gone, true);
    bool moved = nvn_mirror_make_at(w->memory, w->size, &old, &mirror);
    if (moved && (mirror.gpu != old.gpu || g_migrate_fail)) {
        nvn_mirror_free(&mirror);
        moved = false;
    }
    bool ok = moved;
    if (moved) {
        p->im = mirror;
        p->mirrored = p->migrated = true;
    } else {
        ok = nvn_vk_import(w->memory, w->size, &old, &p->im) && p->im.gpu == old.gpu;
        if (!ok && p->im.buf)
            nvn_vk_unimport(&p->im);
    }
    nvn_vk_replay_va_unlock();
    if (moved)
        nvn_mirror_set_uncached(p->im.buf, (p->flags & NVN_POOL_CPU_UNCACHED) != 0);
    if (!ok) {
        rl_log(RL_LOG_ERROR, "nvn",
               "memory pool over 0x%llx (0x%llx bytes) lost its GPU address 0x%llx moving to device memory: the device "
               "gave neither a mirror nor its import the address again",
               (unsigned long long)w->memory, (unsigned long long)w->size, (unsigned long long)old.gpu);
        memset(&p->im, 0, sizeof p->im);
        return false;
    }
    span_rebind(w->gpu, w->size, NULL, p->im.buf, pool_where(p), pool_backend(p));
    pu_set_backend(p);
    if (moved)
        __atomic_add_fetch(&g_migrated, 1, __ATOMIC_RELAXED);
    else
        __atomic_add_fetch(&g_migrate_kept, 1, __ATOMIC_RELAXED);
    rl_log(RL_LOG_INFO, "nvn",
           "memory pool over 0x%llx (0x%llx bytes, flags 0x%x) %s at GPU 0x%llx (a program stores to it)",
           (unsigned long long)w->memory, (unsigned long long)w->size, (unsigned)p->flags,
           moved ? "moved to device memory" : "stays imported: the device gave a mirror another address",
           (unsigned long long)w->gpu);
    return true;
}

bool nvn_pool_migrate_due(void)
{
    if (!__atomic_exchange_n(&g_migrate_wanted, 0, __ATOMIC_ACQ_REL))
        return true;
    if (pthread_mutex_trylock(&g_migrate)) {
        /* a guest thread makes, maps or finalizes a pool: at a later boundary */
        __atomic_store_n(&g_migrate_wanted, 1, __ATOMIC_RELEASE);
        return true;
    }
    migrate_want w[16];
    uint32_t n = 0;
    bool more = false;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++) {
        struct pool_span *p = &g_pools.v[i];
        if (__atomic_load_n(&p->migrate, __ATOMIC_RELAXED) != 1)
            continue;
        if (n == 16) {
            more = true;
            break;
        }
        w[n++] = (migrate_want){ p->owner, p->gpu, p->size, p->memory, p->buf, span_alone(i, p->memory, p->size) };
        __atomic_store_n(&p->migrate, 2, __ATOMIC_RELAXED);
    }
    pthread_rwlock_unlock(&g_pools.lock);
    if (more)
        __atomic_store_n(&g_migrate_wanted, 1, __ATOMIC_RELEASE);
    bool ok = true;
    if (n) {
        /* every batch finished: the import's device writes are in the guest's pages before the mirror's upload */
        nvn_vk_wait_idle();
        for (uint32_t i = 0; i < n && ok; i++)
            ok = migrate_one(&w[i]);
    }
    pthread_mutex_unlock(&g_migrate);
    return ok;
}

/**
 * @brief The spans this thread's last GPU-to-guest lookups found, with the spans'
 * generation then. A span changes only with the generation (it moves after each change is made), so a hit is the
 * answer the locked search gives, as of a moment before any change still in progress.
 */
#define GG_CACHE 16u
static __thread struct {
    uint64_t gpu, size, memory, gen;
} gg_cache[GG_CACHE];
static __thread uint32_t gg_next;

static bool gg_cache_on(void) { return true; }

static uint64_t gpu_guest(uint64_t gpu);

uint64_t nvn_gpu_guest(uint64_t gpu)
{
    uint64_t g = gpu_guest(gpu);
    nvn_span_touch(g, 1);
    return g;
}

uint32_t nvn_pool_gpu_spans(uint64_t lo, uint64_t hi, uint64_t *glo, uint64_t *ghi, uint32_t max, uint64_t *last_vk)
{
    uint32_t n = 0;
    uint64_t vk = 0;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (!(p->memory < hi && lo < p->memory + p->size))
            continue;
        if (n == max) {
            n = UINT32_MAX;
            break;
        }
        /* the GPU addresses of the part of the span inside [lo, hi) */
        uint64_t a = p->memory > lo ? p->memory : lo, b = p->memory + p->size < hi ? p->memory + p->size : hi;
        glo[n] = p->gpu + (a - p->memory);
        ghi[n++] = p->gpu + (b - p->memory);
    }
    pthread_rwlock_unlock(&g_pools.lock);
    *last_vk = vk;
    return n;
}

static uint64_t gpu_guest(uint64_t gpu)
{
    nvn_stat_add(&nvn_lookups[2], 1);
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

static _Thread_local uint64_t mapped_reads;

uint64_t nvn_gpu_mapped_reads(void) { return mapped_reads; }

bool nvn_gpu_mapped(uint64_t gpu, uint64_t size)
{
    uint64_t gen = nvn_pool_generation() + 1;
    for (uint32_t k = 0; k < GG_CACHE; k++) {
        uint64_t off = gpu - gg_cache[k].gpu;
        if (gg_cache[k].gen == gen && off < gg_cache[k].size && size <= gg_cache[k].size - off)
            return true;
    }
    bool ok = false;
    mapped_reads++;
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

/** @brief Guest address, then position in the GPU-ordered list. Its read lock is held through the sort. */
static int span_order(const void *a, const void *b)
{
    uint32_t i = *(const uint32_t *)a, j = *(const uint32_t *)b;
    uint64_t x = g_pools.v[i].memory, y = g_pools.v[j].memory;
    if (x != y)
        return x < y ? -1 : 1;
    return i < j ? -1 : i > j;
}

static uint32_t slide_positions(uint32_t *at, uint64_t *memory, uint32_t n)
{
    uint32_t kept = 0;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = at[k];
        if (i == changed_span && span_change != SPAN_INSERT)
            continue;
        if (i >= changed_span && span_change == SPAN_INSERT)
            i++;
        else if (i > changed_span && span_change == SPAN_ERASE)
            i--;
        at[kept] = i;
        if (memory && kept != k)
            memory[kept] = memory[k];
        kept++;
    }
    return kept;
}

static void edit_span_index(void)
{
    idx.n = slide_positions(idx.at, idx.memory, idx.n);
    idx.nbig = slide_positions(idx.big, NULL, idx.nbig);
    uint32_t i = changed_span;
    if (span_change == SPAN_ERASE || !g_pools.v[i].buf)
        return;
    const struct pool_span *p = &g_pools.v[i];
    if (p->size > IDX_BIG) {
        uint32_t k = idx.nbig++;
        while (k && idx.big[k - 1] > i) {
            idx.big[k] = idx.big[k - 1];
            k--;
        }
        idx.big[k] = i;
        return;
    }
    uint32_t k = idx.n++;
    while (k && (idx.memory[k - 1] > p->memory || (idx.memory[k - 1] == p->memory && idx.at[k - 1] > i))) {
        idx.at[k] = idx.at[k - 1];
        idx.memory[k] = idx.memory[k - 1];
        k--;
    }
    idx.memory[k] = p->memory;
    idx.at[k] = i;
    if (p->size > idx.longest)
        idx.longest = p->size;
}

_Thread_local uint64_t nvn_span_rebuilds;

/** @brief Index the spans by guest address, ties by list position. */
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
    if (idx.gen && idx.gen == g_pools.gen) {
        edit_span_index();
        idx.gen++;
        return true;
    }
    nvn_span_rebuilds++;
    idx.n = 0;
    idx.nbig = 0;
    idx.longest = 0;
    /* Most tables are nearly sorted. Limit insertion shifts to one per span on average: GPU and
     * guest addresses can be entirely unrelated, and each registration invalidates this index. */
    uint32_t budget = g_pools.n;
    for (uint32_t i = 0; i < g_pools.n; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (!p->buf)
            continue;
        if (p->size > IDX_BIG) {
            idx.big[idx.nbig++] = i;
            continue;
        }
        uint32_t k = idx.n++;
        while (budget && k && idx.memory[k - 1] > p->memory) {
            budget--;
            idx.memory[k] = idx.memory[k - 1];
            idx.at[k] = idx.at[k - 1];
            k--;
        }
        idx.memory[k] = p->memory;
        idx.at[k] = i;
        if (p->size > idx.longest)
            idx.longest = p->size;
    }
    if (!budget && idx.n > 1) {
        qsort(idx.at, idx.n, sizeof *idx.at, span_order);
        for (uint32_t k = 0; k < idx.n; k++)
            idx.memory[k] = g_pools.v[idx.at[k]].memory;
    }
    idx.gen = g_pools.gen + 1;
    return true;
}

/**
 * @brief The span with a buffer that holds guest (all size bytes of it when whole), the first in list order when
 * spans overlap, as a scan of the list finds it: the candidates start at or below guest and within the longest span
 * of it, found by a binary search.
 */
/** @brief Guest span lookups, memo hits and index searches (including check-mode verification). */
uint64_t nvn_span_stat[3];

static const struct pool_span *guest_span_search(uint64_t guest, uint64_t size, bool whole);

/**
 * @brief The thread's last answers of guest_span by its inputs, valid for the span list they were found in (idx.gen):
 * a scene binds the same uniform ranges draw after draw. Whole ranges are memoized by default; RELIFT_NVN_TRIM
 * also keeps point lookups, and =check searches too and logs a difference.
 */
#define SPAN_MEMO 1024u
static _Thread_local struct {
    uint64_t gen, guest, size;
    bool whole;
    int32_t at;
    void *buf;
    uint64_t off;
} span_memo[SPAN_MEMO];

static uint32_t span_slot(uint64_t guest, uint64_t size, bool whole)
{
    return (uint32_t)((((guest >> 4) ^ size ^ whole) * 0x9E3779B97F4A7C15ull) >> 54);
}

static bool whole_memo(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_SPAN_MEMO", &on, &is_ab);
}

static const struct pool_span *guest_span(uint64_t guest, uint64_t size, bool whole)
{
    int trim = nvn_trim_mode();
    if ((!trim && (!whole || !whole_memo())) || !index_spans())
        return guest_span_search(guest, size, whole);
    uint32_t i = span_slot(guest, size, whole);
    if (span_memo[i].gen == idx.gen && span_memo[i].guest == guest && span_memo[i].size == size &&
        span_memo[i].whole == whole) {
        const struct pool_span *p = span_memo[i].at < 0 ? NULL : &g_pools.v[span_memo[i].at];
        nvn_stat_add(&nvn_span_stat[0], 1);
        nvn_stat_add(&nvn_span_stat[1], 1);
        if (trim == 2 && guest_span_search(guest, size, whole) != p)
            NVN_OWNER_LOG(RL_LOG_ERROR, "nvn", "RELIFT_NVN_TRIM=check: the span memo of 0x%llx+0x%llx differs from a search",
                   (unsigned long long)guest, (unsigned long long)size);
        return p;
    }
    const struct pool_span *p = guest_span_search(guest, size, whole);
    span_memo[i].gen = idx.gen;
    span_memo[i].guest = guest;
    span_memo[i].size = size;
    span_memo[i].whole = whole;
    span_memo[i].at = p ? (int32_t)(p - g_pools.v) : -1;
    if (whole && p) {
        span_memo[i].buf = p->buf;
        span_memo[i].off = guest - p->base;
    }
    return p;
}

static const struct pool_span *guest_span_search(uint64_t guest, uint64_t size, bool whole)
{
    nvn_stat_add(&nvn_span_stat[0], 1);
    nvn_stat_add(&nvn_span_stat[2], 1);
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

static _Thread_local uint64_t fast_hits;

uint64_t nvn_guest_buffer_fast_hits(void) { return fast_hits; }

bool nvn_guest_buffer(uint64_t guest, uint64_t size, void **buf, uint64_t *off)
{
    /* Publish/remove/rebind advance gen before releasing the write lock. A hit is the exact locked answer as
     * of the acquire, including the first winner of an overlap. Never follow a pointer into the movable span
     * array here. A miss rechecks the generation under the read lock; check mode always verifies the memo. */
    static int on = -1;
    static int8_t is_ab = -1;
    int trim = nvn_trim_mode();
    uint32_t i = span_slot(guest, size, true);
    static int enabled = -1;
    static int8_t ab = -1;
    if (trim != 2 && (trim || whole_memo()) && nvn_flag_on("RELIFT_NVN_BIND_ANSWER", &enabled, &ab) &&
        nvn_flag_on("RELIFT_NVN_BIND_SNAPSHOT", &on, &is_ab) &&
        span_memo[i].whole && span_memo[i].guest == guest && span_memo[i].size == size && span_memo[i].at >= 0 &&
        span_memo[i].gen == nvn_pool_generation() + 1) {
        *buf = span_memo[i].buf;
        *off = span_memo[i].off;
        fast_hits++;
        nvn_stat_add(&nvn_span_stat[0], 1);
        nvn_stat_add(&nvn_span_stat[1], 1);
    } else {
        pthread_rwlock_rdlock(&g_pools.lock);
        const struct pool_span *p = guest_span(guest, size, true);
        if (p) {
            *buf = p->buf;
            *off = guest - p->base;
        }
        pthread_rwlock_unlock(&g_pools.lock);
        if (!p)
            return false;
    }
    /* the memory check: a mirror range bound for GPU work carries every CPU write made before the last sync */
    if (!nvn_mirror_back(*buf, guest, size))
        return false;
    if (nvn_mirror_check_on())
        nvn_mirror_check_bind(*buf, guest, size);
    return true;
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
    bool virt;
} nvn_buffer;

typedef struct nvn_sync {
    nvn_obj o;
    /** @brief The sync was fenced; it is signaled once the host device finished batch seq (nvn_vk_submitted). */
    bool signaled;
    uint64_t seq;
    /** @brief Fences for this sync queued for the replay worker and not yet run: a wait on it must drain first. */
    _Atomic uint32_t queued;
    /** @brief Window acquires that have not reached the texture's display deadline yet. */
    _Atomic uint32_t acquiring;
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
uint64_t nvnh_nvnDeviceInitialize(rl_ctx *c, const uint8_t *mem)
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
static int check_settings(rl_ctx *c, const uint8_t *mem)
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
        nvn_copy(nvn_guest(mem), c->sp, key, len);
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

int nvn_device_fields(rl_ctx *c, const uint8_t *mem, uint64_t dev)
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
        nvn_st32(nvn_guest(mem), dev + g_layout->flags, d->flags);
    if (g_layout->gpu_device != RL_NVN_NONE)
        nvn_st64(nvn_guest(mem), dev + g_layout->gpu_device, gpu);
    for (uint32_t i = 0; i < g_layout->nfields; i++) {
        const struct rl_nvn_field *f = &g_layout->fields[i];
        if (f->info < 0) {
            nvn_copy(nvn_guest(mem), dev + f->off, f->bytes, f->len);
            continue;
        }
        uint32_t v = 0;
        if ((rc = nvn_gpu_info_u32(c, mem, f->info, &v)) != RL_OK)
            return rc;
        nvn_st32(nvn_guest(mem), dev + f->off, v);
    }
    d->fields = true;
    return RL_OK;
}

int nvn_builder_device_fields(rl_ctx *c, const uint8_t *mem, uint64_t builder)
{
    if (!g_layout)
        return rl_guest_fatal(c, "nvn", "the build read no NVN2 driver layout");
    return nvn_device_fields(c, mem, rl_ld64(mem, builder + g_layout->builder_device));
}

int nvn_builder_storage_class(rl_ctx *c, const uint8_t *mem, uint64_t builder, uint64_t *cls)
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
uint64_t nvnh_nvnTextureBuilderGetStorageClass(rl_ctx *c, const uint8_t *mem)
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

/** @brief A callback registration is keyed by the function and its user pointer on a device. */
typedef struct debug_callback {
    uint64_t device, fn, user;
    struct debug_callback *next;
} debug_callback;

static pthread_mutex_t debug_lock = PTHREAD_MUTEX_INITIALIZER;
static debug_callback *callbacks;

void nvn_debug_forget(uint64_t device)
{
    pthread_mutex_lock(&debug_lock);
    for (debug_callback **p = &callbacks; *p;) {
        debug_callback *d = *p;
        if (d->device == device) {
            *p = d->next;
            free(d);
        } else
            p = &d->next;
    }
    pthread_mutex_unlock(&debug_lock);
}

uint64_t nvnh_nvnDeviceInstallDebugCallback(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    uint64_t device = c->x[0], fn = c->x[1], user = c->x[2];
    bool enable = (uint8_t)c->x[3] != 0;
    pthread_mutex_lock(&debug_lock);
    debug_callback **p = &callbacks;
    while (*p && ((*p)->device != device || (*p)->fn != fn || (*p)->user != user))
        p = &(*p)->next;
    if (*p && !enable) {
        debug_callback *d = *p;
        *p = d->next;
        free(d);
    } else if (!*p && enable && fn) {
        *p = malloc(sizeof **p);
        if (*p)
            **p = (debug_callback){ device, fn, user, NULL };
    }
    pthread_mutex_unlock(&debug_lock);
    return nvn_ret(c);
}

int nvn_debug_error(rl_ctx *c, const uint8_t *mem, uint64_t device, unsigned id, const char *message)
{
    /* Never enter guest code on a Vulkan/worker thread or while holding the registration lock. */
    static _Thread_local bool reporting;
    if (reporting || !rl_thread_current() || rl_thread_current()->ctx != c)
        return RL_OK;
    pthread_mutex_lock(&debug_lock);
    size_t count = 0;
    for (debug_callback *d = callbacks; d; d = d->next)
        count += d->device == device;
    debug_callback *list = count ? malloc(count * sizeof *list) : NULL;
    size_t n = 0;
    for (debug_callback *d = callbacks; list && d; d = d->next)
        if (d->device == device)
            list[n++] = *d;
    pthread_mutex_unlock(&debug_lock);
    if (!list)
        return RL_OK;
    uint64_t sp = c->sp, saved[8];
    memcpy(saved, c->x, sizeof saved);
    size_t len = strlen(message) + 1;
    c->sp = (sp - len) & ~15ull;
    nvn_copy(nvn_guest(mem), c->sp, message, len);
    reporting = true;
    int rc = RL_OK;
    for (size_t i = 0; i < n && rc == RL_OK; i++) {
        /* API source, API_ERROR, message ID, HIGH severity, string, user. */
        uint64_t args[] = { 0, 0, id, 0, c->sp, list[i].user };
        rc = nvn_guest_call(c, mem, list[i].fn, args, 6, NULL);
    }
    reporting = false;
    free(list);
    c->sp = sp;
    if (rc == RL_OK)
        memcpy(c->x, saved, sizeof saved);
    return rc;
}

static pthread_mutex_t fast_clear_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t fast_clear_slot(void *table, uint32_t *count, uint32_t limit, const void *key, size_t size)
{
    uint8_t *rows = table;
    pthread_mutex_lock(&fast_clear_lock);
    uint32_t i = 0;
    while (i < *count && memcmp(rows + i * size, key, size))
        ++i;
    uint32_t result = UINT32_MAX;
    if (i < limit) {
        if (i == *count) {
            memcpy(rows + i * size, key, size);
            ++*count;
        }
        result = i + 1;
    }
    pthread_mutex_unlock(&fast_clear_lock);
    return result;
}

static bool normalize_fast_clear_color(nvn_clear_color *key, bool integer)
{
    static const uint64_t int_formats[] = { 0x4001b19b19b19b18ull, 0x01b1840000000000ull, 0x600000000ull };
    uint32_t f = key->format;
    if (!f || f >= nvn_format_count() || f / 64 >= sizeof int_formats / sizeof int_formats[0] ||
        ((int_formats[f / 64] >> (f % 64)) & 1u) != integer)
        return false;
    if (f <= 12)
        key->rgba[1] = key->rgba[0];
    if (f <= 24) {
        key->rgba[2] = key->rgba[0];
        key->rgba[3] = key->rgba[1];
    } else if ((f >= 109 && f <= 120) || f == 55 || f == 63 || f == 153 || f == 155) {
        key->rgba[3] = 0;
    }
    return f <= 48 || f == 55 || f == 56 || (f >= 61 && f <= 63) || (f >= 109 && f <= 120) ||
           (f >= 153 && f <= 156);
}

static uint64_t register_fast_clear_color(rl_ctx *c, const uint8_t *mem, bool integer, bool index)
{
    nvn_clear_color key = { .format = (uint32_t)c->x[2] };
    uint32_t slot = UINT32_MAX;
    uint64_t addr;
    nvn_device *dev = (nvn_device *)nvn_obj_acquire(c->x[0], NVN_DEVICE);
    if (dev && c->x[1] && nvn_guest_range(nvn_guest(mem), c->x[1], sizeof key.rgba, &addr) &&
        (nvn_vm_query(addr).perm & RL_VM_R) && (nvn_vm_query(addr + sizeof key.rgba - 1).perm & RL_VM_R)) {
        memcpy(key.rgba, NVN_VM_BASE + addr, sizeof key.rgba);
        if (normalize_fast_clear_color(&key, integer))
            slot = fast_clear_slot(dev->clear_colors, &dev->num_clear_colors,
                                   nvn_generation() == 1 ? 15 : 30, &key, sizeof key);
    }
    nvn_obj_release((nvn_obj *)dev);
    c->x[0] = index ? slot : slot != UINT32_MAX;
    return nvn_ret(c);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColor(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, false, false);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColorIndex(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, false, true);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColori(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, true, false);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColoriIndex(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, true, true);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColorui(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, true, false);
}

uint64_t nvnh_nvnDeviceRegisterFastClearColoruiIndex(rl_ctx *c, const uint8_t *mem)
{
    return register_fast_clear_color(c, mem, true, true);
}

static uint64_t register_fast_clear_depth(rl_ctx *c, bool index)
{
    uint32_t value = (uint32_t)c->v[0].d[0], slot = UINT32_MAX;
    bool nvn1 = nvn_generation() == 1;
    if (!nvn1 && value == 0x80000000u)
        value = 0;
    nvn_device *dev = (nvn_device *)nvn_obj_acquire(c->x[0], NVN_DEVICE);
    if (dev && (nvn1 || value == 0 || value == 0x3f800000u))
        slot = fast_clear_slot(dev->clear_depths, &dev->num_clear_depths, nvn1 ? 15 : 2, &value, sizeof value);
    nvn_obj_release((nvn_obj *)dev);
    c->x[0] = index ? slot : slot != UINT32_MAX;
    return nvn_ret(c);
}

uint64_t nvnh_nvnDeviceRegisterFastClearDepth(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return register_fast_clear_depth(c, false);
}

uint64_t nvnh_nvnDeviceRegisterFastClearDepthIndex(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return register_fast_clear_depth(c, true);
}

static uint32_t register_fast_clear_stencil(uint64_t device, uint8_t value, uint32_t limit)
{
    nvn_device *dev = (nvn_device *)nvn_obj_acquire(device, NVN_DEVICE);
    uint32_t slot = UINT32_MAX;
    if (dev && limit)
        slot = fast_clear_slot(dev->clear_stencils, &dev->num_clear_stencils, limit, &value, sizeof value);
    nvn_obj_release((nvn_obj *)dev);
    return slot;
}

uint64_t nvnh_nvnDeviceRegisterFastClearStencil(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = register_fast_clear_stencil(c->x[0], (uint8_t)c->x[1], 6) != UINT32_MAX;
    return nvn_ret(c);
}

uint64_t nvnh_nvnDeviceRegisterFastClearStencilIndex(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    uint32_t format = (uint32_t)c->x[2];
    uint32_t limit = format == 53 ? 5 : format == 54 || !format ? 6 : 0;
    c->x[0] = register_fast_clear_stencil(c->x[0], (uint8_t)c->x[1], limit);
    return nvn_ret(c);
}

/** @brief nvnDeviceFinalize(NVNdevice *). */
uint64_t nvnh_nvnDeviceFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_debug_forget(c->x[0]);
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_DEVICE));
    return nvn_ret(c);
}

/** @brief nvnDeviceGetInteger(const NVNdevice *, NVNdeviceInfo, int *). */
/**
 * @brief The driver's answer for NVNdeviceInfo info into *out, from the
 * build's layout (or the runtime's own table without one). Returns RL_OK or
 * a pending stop.
 */
static int device_integer(rl_ctx *c, const uint8_t *mem, uint32_t info, int32_t *out)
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
uint64_t nvnh_nvnDeviceGetInteger(rl_ctx *c, const uint8_t *mem)
{
    int32_t v = 0;
    uint64_t dst = c->x[2];
    int rc = device_integer(c, mem, (uint32_t)c->x[1], &v);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_st32(nvn_guest(mem), dst, (uint32_t)v);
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

void nvn_frame_presented(uint32_t interval)
{
    nvn_warm_activity(true);
    vi_guest_frame(interval);
#if defined(__ANDROID__)
    if (rl_place_hint_enabled()) {
        int64_t period = vi_vsync_period();
        if (period > 0)
            rl_place_frame((uint64_t)period * (interval ? interval : 1));
    }
#endif
}

bool nvn_unpaced(void) { return vi_unpaced(); }

int64_t nvn_vsync_after(int64_t t) { return vi_vsync_after(t); }

void nvn_vsync_wait(int64_t at)
{
    if (hos_fixed()) {
        int64_t left = at - (int64_t)hos_clock_ns();
        if (left > 0)
            hos_sleep_thread(left);
    } else {
        vi_wait_until(at);
    }
}

int64_t nvn_vsync_period(void) { return vi_vsync_period(); }

void nvn_trace(char kind, uint64_t a, uint64_t b, uint64_t c) { rl_trace(kind, a, b, c); }

bool nvn_trace_on(void) { return rl_trace_on(); }

/** @brief nvnDeviceSetWindowOriginMode(NVNdevice *, NVNwindowOriginMode). */
uint64_t nvnh_nvnDeviceSetWindowOriginMode(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceSetDepthMode(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceGetWindowOriginMode(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_device *d = (nvn_device *)nvn_obj_get(c->x[0], NVN_DEVICE);
    c->x[0] = d ? d->origin_mode : nvn_device_origin_mode();
    return nvn_ret(c);
}

/** @brief nvnDeviceGetDepthMode(const NVNdevice *): NVNdepthMode, as nvnDeviceGetWindowOriginMode answers for the origin. */
uint64_t nvnh_nvnDeviceGetDepthMode(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceGenerateDebugDomainId(rl_ctx *c, const uint8_t *mem)
{
    static uint32_t next;
    (void)mem;
    c->x[0] = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    return nvn_ret(c);
}

/** @brief nvnDeviceGetImageHandle(const NVNdevice *, int id): the id, as the driver encodes it (sdk 0x5d6830). */
uint64_t nvnh_nvnDeviceGetImageHandle(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnDeviceGetTextureHandle(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    if (nvn_generation() == 1)
        c->x[0] = (uint64_t)(int64_t)(int32_t)((uint32_t)c->x[1] | (uint32_t)c->x[2] << 20) | nvn_sampled_handle_mark();
    else
        c->x[0] = (uint64_t)(int64_t)(int32_t)c->x[1] | (uint64_t)(int64_t)(int32_t)c->x[2] << 20;
    return nvn_ret(c);
}

/** @brief nvnQueueInitialize(NVNqueue *, const NVNqueueBuilder *): NVNboolean. */
uint64_t nvnh_nvnQueueInitialize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t queue = c->x[0], builder = c->x[1], device = 0;
    int rc = nvn_driver_call(c, mem, "nvnQueueBuilderGetDevice", &builder, 1, &device);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_queue *q = (nvn_queue *)nvn_obj_new(queue, NVN_QUEUE, sizeof *q);
    if (q)
        q->device = device;
    q = (nvn_queue *)nvn_obj_publish((nvn_obj *)q);
    if (q)
        nvn_vk_zcull_queue_reset(queue);
    trace("nvnQueueInitialize(0x%llx, device 0x%llx)", (unsigned long long)queue, (unsigned long long)device);
    c->x[0] = q != NULL;
    return nvn_ret(c);
}

/** @brief nvnQueueFinalize(NVNqueue *). */
uint64_t nvnh_nvnQueueFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_vk_zcull_queue_reset(c->x[0]);
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_QUEUE));
    return nvn_ret(c);
}

/** @brief nvnQueueFlush(NVNqueue *): relift runs each submit when it is made. */
uint64_t nvnh_nvnQueueFlush(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    return nvn_ret(c);
}

/** @brief The settle of nvnSyncWait through arg's sequence number, run on the render thread. */
static void settle_run(void *arg)
{
    uint64_t seq = (uint64_t)(uintptr_t)arg;
    nvn_lock();
    /* the poster named its site on its own thread; this one is the render thread's */
    const char *site = nvn_wait_site;
    nvn_wait_site = "settle_run: nvnSyncWait on the render thread";
    nvn_bound_guest_sync = true;
    nvn_vk_settle_through(seq);
    nvn_bound_guest_sync = false;
    nvn_wait_site = site;
    nvn_unlock();
}

typedef struct queue_finish {
    uint64_t queue, point;
    bool check_replay;
} queue_finish;

static void finish_run(void *arg)
{
    queue_finish *f = arg;
    nvn_lock();
    f->point = f->check_replay ? nvn_vk_queue_watermark(f->queue) : 0;
    bool complete = false;
    if (!f->point) {
        nvn_bound_guest_sync = true;
        complete = nvn_vk_settle();
        nvn_bound_guest_sync = false;
    }
    nvn_unlock();
    if (complete)
        nvn_mirror_land_synced();
}

/** @brief nvnQueueFinish(NVNqueue *): returns once the host device finished every submit. */
uint64_t nvnh_nvnQueueFinish(rl_ctx *c, const uint8_t *mem)
{
    queue_finish f = { .queue = c->x[0], .check_replay = !nvn_async_on_worker() };
    if (!f.check_replay || !nvn_render_thread_on() || !nvn_async_post_wait("nvnQueueFinish", finish_run, &f)) {
        nvn_async_drain();
        finish_run(&f);
    }
    if (f.point) {
        int rc = nvn_vk_wait_queue_replay(c, mem, f.queue, f.point, "nvnQueueFinish");
        if (rc == RL_OK)
            rc = nvn_vk_finish_replayed(c, mem);
        if (rc != RL_OK)
            return (uint64_t)rc;
    }
    return nvn_ret(c);
}

/** @brief nvnQueueSubmitCommands(NVNqueue *, int count, const NVNcommandHandle *handles). */
uint64_t nvnh_nvnQueueSubmitCommands(rl_ctx *c, const uint8_t *mem)
{
    nvn_queue *q = (nvn_queue *)nvn_obj_get(c->x[0], NVN_QUEUE);
    int32_t n = (int32_t)c->x[1];
    uint64_t handles = c->x[2];
    if (!q)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnQueueSubmitCommands on 0x%llx, not a queue",
                                        (unsigned long long)c->x[0]);
    if (n < 0 || (n && !handles)) {
        int rc = nvn_debug_error(c, mem, q->device, 2, "QueueSubmitCommands: invalid count or null handle array");
        if (rc != RL_OK)
            return (uint64_t)rc;
        return nvn_ret(c);
    }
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
    const uint8_t *mem;
    uint64_t queue, sync;
    bool wait;
} async_sync;

static void async_sync_run(void *arg)
{
    async_sync *a = arg;
    int rc = nvn_vk_queue_sync(a->c, a->mem, a->queue, a->sync, a->wait);
    if (!a->wait)
        nvn_sync_queue_mark(a->sync, -1);
    if (rc == RL_PENDING && a->c->pend.kind == RL_PEND_EXIT_PROCESS)
        rl_process_exit(a->c->pend.code);
    else if (rc != RL_OK)
        rl_log(RL_LOG_ERROR, "nvn", "a queue sync run on the worker returned %d", rc);
    free(a->c);
    free(a);
}

static bool queue_sync_posted(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t sync, bool wait)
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
    if (a->c && nvn_async_post_at(wait ? "nvnQueueWaitSync" : "nvnQueueFenceSync", async_sync_run, a))
        return true;
    if (!wait)
        nvn_sync_queue_mark(sync, -1);
    free(a->c);
    free(a);
    return false;
}

/** @brief nvnQueueFenceSync(NVNqueue *, NVNsync *, NVNsyncCondition, int flags): signaled once the work submitted so far finished. */
uint64_t nvnh_nvnQueueFenceSync(rl_ctx *c, const uint8_t *mem)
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
uint64_t nvnh_nvnQueueWaitSync(rl_ctx *c, const uint8_t *mem)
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


/**
 * @brief RELIFT_NVN_MIRROR_POOLS: the pools pool_back mirrors into device memory while the others are imported as
 * nvn.memory says (auto or import; mirror and placed modes ignore it). A comma separated list of guest ranges
 * <addr>:<len> (hex with 0x, or decimal; up to 64): a pool whose bytes overlap one is mirrored. Or auto: the list in
 * the file RELIFT_NVN_POOL_USE_FILE names, which a run with RELIFT_NVN_POOL_USE=1 and that file writes (see
 * nvn_pool_use_report for the rule). A picked pool's mirror is kept when the pool is finalized, as with
 * RELIFT_NVN_MIRROR_KEEP, and taken back by a pool made again over exactly its bytes.
 */
#define SEL_MAX 64u
static struct {
    /** @brief -1 not read yet, 0 off, 1 a list (n ranges, maybe none). */
    int state;
    uint32_t n;
    uint64_t lo[SEL_MAX], len[SEL_MAX];
    pthread_mutex_t mu;
} sel = { .state = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

/** @brief Parses a list of <addr>:<len> into sel; false (sel left with the ranges before the bad one) when one is bad. */
static bool sel_parse(const char *v)
{
    sel.n = 0;
    while (v && *v) {
        char *end;
        uint64_t a = strtoull(v, &end, 0);
        if (end == v || *end != ':')
            return false;
        const char *l = end + 1;
        uint64_t n = strtoull(l, &end, 0);
        if (end == l || !n || (*end && *end != ',' && *end != '\n') || sel.n == SEL_MAX)
            return false;
        sel.lo[sel.n] = a;
        sel.len[sel.n++] = n;
        v = *end ? end + 1 : end;
        while (*v == '\n' || *v == ' ')
            v++;
    }
    return true;
}

/** @brief Reads the list from value (an environment string; NULL is off), as RELIFT_NVN_MIRROR_POOLS is read. */
static void sel_read(const char *value)
{
    sel.state = 0;
    sel.n = 0;
    if (!value || !*value)
        return;
    char buf[SEL_MAX * 40];
    const char *list = value;
    if (!strcmp(value, "auto")) {
        const char *path = getenv("RELIFT_NVN_POOL_USE_FILE");
        FILE *f = path && *path ? fopen(path, "r") : NULL;
        size_t got = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f)
            fclose(f);
        buf[got] = 0;
        list = buf;
        if (!f)
            rl_log(RL_LOG_WARN, "nvn", "RELIFT_NVN_MIRROR_POOLS=auto: no list in RELIFT_NVN_POOL_USE_FILE (%s); no pool "
                   "is mirrored", path && *path ? path : "unset");
    }
    sel.state = 1;
    if (!sel_parse(list))
        rl_log(RL_LOG_WARN, "nvn", "RELIFT_NVN_MIRROR_POOLS: '%s' is not a list of <addr>:<len>; %u ranges taken",
               list, sel.n);
    else
        rl_log(RL_LOG_INFO, "nvn", "RELIFT_NVN_MIRROR_POOLS: %u guest ranges are mirrored (%s)", sel.n,
               list == value ? "listed" : "auto");
}

bool nvn_mirror_pools_active(void)
{
    pthread_mutex_lock(&sel.mu);
    if (sel.state < 0)
        sel_read(getenv("RELIFT_NVN_MIRROR_POOLS"));
    bool on = sel.state > 0;
    pthread_mutex_unlock(&sel.mu);
    return on;
}

static bool pool_mirror_for_revalidation(int mode, bool now);

bool nvn_pools_may_mirror(bool host_import)
{
    int mode = nvn_memory_mode();
    return !host_import || mode == MEMORY_MIRROR || mode == MEMORY_PLACED || nvn_mirror_pools_active() ||
           migrate_on_with(nvn_vk_address_replay_now()) || pool_mirror_for_revalidation(mode, true);
}

bool nvn_mirror_pools_selects(uint64_t memory, uint64_t size)
{
    bool in = false;
    pthread_mutex_lock(&sel.mu);
    if (sel.state < 0)
        sel_read(getenv("RELIFT_NVN_MIRROR_POOLS"));
    for (uint32_t i = 0; i < sel.n && !in; i++)
        in = sel.lo[i] < memory + size && memory < sel.lo[i] + sel.len[i];
    pthread_mutex_unlock(&sel.mu);
    return in;
}

void nvn_mirror_pools_force(const char *value)
{
    pthread_mutex_lock(&sel.mu);
    if (value)
        sel_read(value);
    else
        sel.state = -1;
    pthread_mutex_unlock(&sel.mu);
}

/**
 * @brief RELIFT_NVN_POOL_USE=1: per pool (a pool's guest range with a device buffer), what the GPU and the CPU did
 * with it, for picking the pools to mirror. Every such pool is tracked (as RELIFT_NVN_CAPTURE_STATS tracks them) and
 * re-armed at each present, so a CPU write faults once per group of pages per present at most (per page with
 * RELIFT_NVN_TRACK_PAGE=1); a mirrored pool is re-armed at each of its syncs as well. Counts: reads, the draw and
 * dispatch buffer bindings in the pool (compute bases, storage, uniform, vertex and index buffers) and their bytes;
 * writes, the bindings a program may store through; CPU faults and pages opened (nvn_track_use_take). Programs that
 * reach every pool (the pool table, stores through built addresses) are counted once each, not by pool.
 */
typedef struct pu_pool {
    uint64_t lo, hi;
    const char *backend;
    bool gone;
    uint64_t reads, read_bytes, writes, faults, pages;
    /** @brief The run's sums, and the presents the pool lived through, for the auto list. */
    uint64_t t_reads, t_pages, t_presents;
} pu_pool;

static struct {
    int on;
    pthread_mutex_t mu;
    pu_pool *v;
    uint32_t n, cap;
    uint64_t table, anywhere;
} pu = { .on = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

bool nvn_pool_use_on(void)
{
    if (nvn_vk_range_worker())
        return false;
    if (__builtin_expect(pu.on < 0, 0)) {
        const char *e = getenv("RELIFT_NVN_POOL_USE");
        bool on = e && *e && strcmp(e, "0") != 0;
        /* =gpu: the GPU side only (bindings, wide programs, span checks), without the CPU write tracking, whose
         * faults made Scarlet's frames ~10x slower (176 ms median, drain-why s1) */
        pu.on = on ? (!strcmp(e, "gpu") ? 2 : 1) : 0;
        if (pu.on == 1 && !nvn_track_use_on())
            rl_log(RL_LOG_WARN, "nvn", "RELIFT_NVN_POOL_USE: write tracking is unavailable; CPU counts stay 0");
    }
    return pu.on > 0;
}

bool nvn_pool_use_cpu_on(void) { return nvn_pool_use_on() && pu.on == 1; }

void nvn_pool_use_force(int on)
{
    pu.on = on;
    if (on > 0)
        nvn_track_use_on();
    pthread_mutex_lock(&pu.mu);
    pu.n = 0;
    pu.table = pu.anywhere = 0;
    pthread_mutex_unlock(&pu.mu);
}

static const char *pool_backend(const nvn_pool *p);

/** @brief The CPU counts of entry e since the last take. pu.mu held. */
static void pu_take_cpu(pu_pool *e)
{
    uint64_t f, pg;
    nvn_track_use_take(e->lo, e->hi - e->lo, &f, &pg);
    e->faults += f;
    e->pages += pg;
    e->t_pages += pg;
}

/** @brief A moved pool's entry names its new backend. */
static void pu_set_backend(const nvn_pool *p)
{
    if (!nvn_pool_use_on())
        return;
    pthread_mutex_lock(&pu.mu);
    for (uint32_t i = 0; i < pu.n; i++)
        if (pu.v[i].lo == p->memory && pu.v[i].hi == p->memory + p->size && !pu.v[i].gone)
            pu.v[i].backend = pool_backend(p);
    pthread_mutex_unlock(&pu.mu);
}

static void pu_add(const nvn_pool *p)
{
    if (!nvn_pool_use_on() || !p->size || !p->im.buf)
        return;
    pthread_mutex_lock(&pu.mu);
    pu_pool *e = NULL;
    for (uint32_t i = 0; i < pu.n && !e; i++)
        if (pu.v[i].lo == p->memory && pu.v[i].hi == p->memory + p->size)
            e = &pu.v[i];
    if (!e && pu.n == pu.cap) {
        uint32_t cap = pu.cap ? 2 * pu.cap : 64;
        pu_pool *v = realloc(pu.v, cap * sizeof *v);
        if (v) {
            pu.v = v;
            pu.cap = cap;
        }
    }
    if (!e && pu.n < pu.cap) {
        e = &pu.v[pu.n++];
        memset(e, 0, sizeof *e);
        e->lo = p->memory;
        e->hi = p->memory + p->size;
    }
    if (e) {
        e->backend = pool_backend(p);
        e->gone = false;
        /* the pages the pool's tracking started with are not the CPU's writes */
        uint64_t f, pg;
        nvn_track_use_take(e->lo, e->hi - e->lo, &f, &pg);
    }
    pthread_mutex_unlock(&pu.mu);
}

static void pu_gone(const nvn_pool *p)
{
    if (!p || pu.on <= 0)
        return;
    pthread_mutex_lock(&pu.mu);
    for (uint32_t i = 0; i < pu.n; i++)
        if (!pu.v[i].gone && pu.v[i].lo == p->memory && pu.v[i].hi == p->memory + p->size) {
            pu_take_cpu(&pu.v[i]);
            pu.v[i].gone = true;
        }
    pthread_mutex_unlock(&pu.mu);
}

/** @brief The live entry holding guest byte guest, or NULL. pu.mu held. */
static pu_pool *pu_find(uint64_t guest)
{
    for (uint32_t i = 0; i < pu.n; i++)
        if (!pu.v[i].gone && guest >= pu.v[i].lo && guest < pu.v[i].hi)
            return &pu.v[i];
    return NULL;
}

void nvn_pool_use_read(uint64_t gpu, uint64_t size)
{
    if (nvn_vk_range_worker())
        return;
    if (pu.on <= 0 || !gpu)
        return;
    uint64_t guest = nvn_gpu_guest(gpu);
    nvn_span_touch(guest, size);
    pthread_mutex_lock(&pu.mu);
    pu_pool *e = pu_find(guest);
    if (e) {
        e->reads++;
        e->t_reads++;
        e->read_bytes += size < e->hi - guest ? size : e->hi - guest;
    }
    pthread_mutex_unlock(&pu.mu);
}

void nvn_pool_use_write(uint64_t gpu)
{
    if (nvn_vk_range_worker())
        return;
    if (pu.on <= 0 || !gpu)
        return;
    uint64_t guest = nvn_gpu_guest(gpu);
    pthread_mutex_lock(&pu.mu);
    pu_pool *e = pu_find(guest);
    if (e)
        e->writes++;
    pthread_mutex_unlock(&pu.mu);
}

void nvn_pool_use_wide(bool table, bool anywhere)
{
    if (nvn_vk_range_worker())
        return;
    nvn_span_wide(table, anywhere, false);
    if (pu.on <= 0)
        return;
    pthread_mutex_lock(&pu.mu);
    pu.table += table;
    pu.anywhere += anywhere;
    pthread_mutex_unlock(&pu.mu);
}

void nvn_pool_use_present(void)
{
    if (pu.on <= 0)
        return;
    pthread_mutex_lock(&pu.mu);
    for (uint32_t i = 0; i < pu.n; i++)
        if (!pu.v[i].gone) {
            pu.v[i].t_presents++;
            if (pu.on == 1 && strcmp(pu.v[i].backend, "mirror"))
                nvn_track_rearm(pu.v[i].lo, pu.v[i].hi - pu.v[i].lo);
        }
    pthread_mutex_unlock(&pu.mu);
}

static uint64_t auto_pages(void)
{
    const char *e = getenv("RELIFT_NVN_MIRROR_AUTO_PAGES");
    return e && *e ? strtoull(e, NULL, 0) : 16;
}

bool nvn_pool_use_auto(const nvn_pool_use *u)
{
    return u->t_reads && u->t_presents && u->t_pages <= auto_pages() * u->t_presents;
}

uint32_t nvn_pool_use_get(nvn_pool_use *out, uint32_t cap)
{
    pthread_mutex_lock(&pu.mu);
    uint32_t k = 0;
    for (uint32_t i = 0; i < pu.n; i++) {
        pu_pool *e = &pu.v[i];
        if (!e->gone)
            pu_take_cpu(e);
        if (k < cap)
            out[k] = (nvn_pool_use){ e->lo, e->hi - e->lo, e->backend, e->reads, e->read_bytes, e->writes, e->faults,
                                     e->pages, e->t_reads, e->t_pages, e->t_presents };
        k++;
        e->reads = e->read_bytes = e->writes = e->faults = e->pages = 0;
    }
    uint32_t keep = 0;
    for (uint32_t i = 0; i < pu.n; i++)
        if (!pu.v[i].gone || pu.v[i].t_reads)
            pu.v[keep++] = pu.v[i];
    pu.n = keep;
    pthread_mutex_unlock(&pu.mu);
    return k;
}

void nvn_pool_use_wide_get(uint64_t *table, uint64_t *anywhere)
{
    pthread_mutex_lock(&pu.mu);
    *table = pu.table;
    *anywhere = pu.anywhere;
    pu.table = pu.anywhere = 0;
    pthread_mutex_unlock(&pu.mu);
}

static int pu_cmp(const void *a, const void *b)
{
    const nvn_pool_use *x = a, *y = b;
    return x->reads != y->reads ? (x->reads < y->reads ? 1 : -1) : (x->guest > y->guest) - (x->guest < y->guest);
}

void nvn_pool_use_report(double frames)
{
    if (pu.on <= 0 || frames <= 0)
        return;
    pthread_mutex_lock(&pu.mu);
    uint32_t cap = pu.n + 16;
    pthread_mutex_unlock(&pu.mu);
    nvn_pool_use *u = malloc(cap * sizeof *u);
    if (!u)
        return;
    uint32_t n = nvn_pool_use_get(u, cap);
    if (n > cap)
        n = cap;
    uint64_t table, anywhere;
    nvn_pool_use_wide_get(&table, &anywhere);
    qsort(u, n, sizeof *u, pu_cmp);
    char line[3000];
    int len = 0;
    line[0] = 0;
    for (uint32_t i = 0, shown = 0; i < n && shown < 12 && len < (int)sizeof line - 200; i++) {
        if (!u[i].reads && !u[i].pages && !u[i].writes)
            continue;
        len += snprintf(line + len, sizeof line - (size_t)len,
                        "%s0x%llx+0x%llx %s: %.1f reads (%.1f KiB), %.1f writes, cpu %.1f faults %.1f pages",
                        shown ? "; " : "", (unsigned long long)u[i].guest, (unsigned long long)u[i].size, u[i].backend,
                        (double)u[i].reads / frames, (double)u[i].read_bytes / 1024 / frames,
                        (double)u[i].writes / frames, (double)u[i].faults / frames, (double)u[i].pages / frames);
        shown++;
    }
    rl_log(RL_LOG_INFO, "nvn",
           "pool use per present (%u pools, most GPU reads first): %s; pool table binds %.1f, stores anywhere %.1f", n,
           len ? line : "none", (double)table / frames, (double)anywhere / frames);
    char list[SEL_MAX * 40];
    int ll = 0;
    uint32_t na = 0;
    list[0] = 0;
    for (uint32_t i = 0; i < n && na < SEL_MAX; i++)
        if (nvn_pool_use_auto(&u[i]))
            ll += snprintf(list + ll, sizeof list - (size_t)ll, "%s0x%llx:0x%llx", na++ ? "," : "",
                           (unsigned long long)u[i].guest, (unsigned long long)u[i].size);
    rl_log(RL_LOG_INFO, "nvn",
           "pool use auto picks (GPU reads, at most %llu CPU pages written per present over the run): %s",
           (unsigned long long)auto_pages(), na ? list : "none");
    const char *path = getenv("RELIFT_NVN_POOL_USE_FILE");
    if (path && *path) {
        char tmp[4096];
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE *f = fopen(tmp, "w");
        if (f) {
            bool ok = fprintf(f, "%s\n", list) >= 0;
            ok = fclose(f) == 0 && ok;
            if (ok)
                rename(tmp, path);
        }
    }
    free(u);
}

/**
 * @brief Whether guest [memory, memory + size) is the game's own private pages, readable and writable, which a
 * placement may take the place of: heap, normal or module data memory, not shared memory (another view of the same
 * pages would not see the device's).
 */
static bool placeable(uint64_t memory, uint64_t size)
{
    for (uint64_t at = memory; at < memory + size;) {
        rl_vm_block b = nvn_vm_query(at);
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
static int g_pool_replay_force = -1;

void nvn_pool_replay_force(int on) { g_pool_replay_force = on; }

/**
 * @brief Whether pools are mirrored into device memory from the start because the host revalidates every live userptr
 * import on each submit (RADV: Scarlet keeps ~3600 pools live, 23 -> 198 ms per submit call). By default (nvn.memory
 * auto) on any such host; with nvn.memory import only when no capture replay lets a kept import move to a mirror.
 * A new pool's mirror takes its device address at creation, so the fixed-address invariant (mr4/mr5) holds: a pool
 * made again over its bytes takes the kept mirror at the address it had.
 */
/** @brief now: without bringing Vulkan up (nvn_pools_may_mirror runs inside bring-up). */
static bool pool_mirror_for_revalidation(int mode, bool now)
{
    if (mode != MEMORY_AUTO && mode != MEMORY_IMPORT)
        return false;
    if (!(now ? nvn_vk_import_revalidates_now() : nvn_vk_import_revalidates()))
        return false;
    bool replay = g_pool_replay_force >= 0 ? g_pool_replay_force > 0
                  : now                    ? nvn_vk_address_replay_now()
                                           : nvn_vk_address_replay();
    return mode == MEMORY_AUTO || !replay;
}

static bool pool_back(nvn_pool *p, uint64_t memory, uint64_t size)
{
    nvn_wwatch_note(memory, size, "a memory pool's device buffer (GPU writes land in guest memory)");
    int mode = nvn_memory_mode();
    if ((mode == MEMORY_AUTO || mode == MEMORY_IMPORT) && nvn_mirror_pools_active()) {
        /* A kept buffer of the other kind over these bytes would answer guest lookups before this pool's own. */
        bool pick = nvn_mirror_pools_selects(memory, size);
        kept_release(memory, size, false, true, pick ? 0 : 1);
        if (pick && kept_take_kind(memory, size, &p->im, true)) {
            p->mirrored = p->picked = true;
            return true;
        }
        if (pick && nvn_mirror_make(memory, size, &p->im)) {
            rl_log(RL_LOG_INFO, "nvn", "memory pool over 0x%llx (0x%llx bytes) is mirrored into device memory "
                   "(RELIFT_NVN_MIRROR_POOLS)", (unsigned long long)memory, (unsigned long long)size);
            p->mirrored = p->picked = true;
            return true;
        }
        if (pick)
            rl_log(RL_LOG_WARN, "nvn", "memory pool over 0x%llx (0x%llx bytes) cannot be mirrored; it is imported",
                   (unsigned long long)memory, (unsigned long long)size);
    }
    /* A host that revalidates every userptr import per submit and cannot make a mirror at a fixed address (no
     * capture replay) could never bound its kept imports by moving them: mirror its pools from the start. This
     * leaves nvn_mirror_pools_active alone, so the shader tables' device facts don't change. */
    if (pool_mirror_for_revalidation(mode, false)) {
        if (kept_take_kind(memory, size, &p->im, true)) {
            p->mirrored = true;
            return true;
        }
        if (nvn_mirror_make(memory, size, &p->im)) {
            static bool said;
            if (!said) {
                said = true;
                rl_log(RL_LOG_INFO, "nvn", "memory pools are mirrored into device memory (the host device "
                       "revalidates imported memory per submit; nvn.memory import keeps imports)");
            }
            p->mirrored = true;
            return true;
        }
    }
    bool in_place = mode != MEMORY_MIRROR;
    if (in_place && kept_take_span(memory, size, &p->im, false, true)) {
        p->span_kept = true;
        return true;
    }
    /* a pool moved to a mirror and finalized, made again over its bytes: its mirror, at the address it had */
    if ((mode == MEMORY_AUTO || mode == MEMORY_IMPORT) && kept_take_kind(memory, size, &p->im, true)) {
        p->mirrored = p->migrated = true;
        return true;
    }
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

static bool pool_make_locked(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags, bool direct);

static bool pool_make(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags, bool direct)
{
    bool leave = !nvn_core_left();
    if (leave)
        nvn_core_leave();
    pthread_mutex_lock(&g_migrate);
    bool ok = pool_make_locked(pool, memory, size, flags, direct);
    pthread_mutex_unlock(&g_migrate);
    if (leave)
        nvn_core_return();
    return ok;
}

bool nvn_pool_make(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags)
{
    return pool_make(pool, memory, size, flags, true);
}

static bool pool_make_locked(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags, bool direct)
{
    for (nvn_pool *v = virtual_maps; v; v = v->next_map) {
        if (v->o.addr == pool || v->phys == pool)
            return false;
        for (uint32_t i = 0; i < v->nruns; i++)
            if (v->runs[i].phys == pool)
                return false;
    }
    nvn_pool *p = (nvn_pool *)nvn_obj_new(pool, NVN_POOL, sizeof *p);
    if (p) {
        p->memory = memory;
        p->size = size;
        p->flags = flags;
        p->direct_storage = direct;
        bool virt = p->flags & NVN_POOL_VIRTUAL;
        if (!virt && pool_back(p, memory, size)) {
            bool retaken = p->span_kept && span_retake(p, pool);
            p->span_kept = false;
            if (!retaken)
                pools_add(p->im.gpu, size, memory, p->im.buf, memory, pool_where(p), pool_backend(p));
            if (p->mirrored)
                nvn_mirror_set_uncached(p->im.buf, (p->flags & NVN_POOL_CPU_UNCACHED) != 0);
            if (!retaken && !p->mirrored && !p->im.placed)
                span_own(p->im.gpu, size, p->im.buf, pool, flags);
            if (!p->mirrored && rl_gpumem_on())
                (void)nvn_track_add(memory, size);
            capst_track(p);
            pu_add(p);
        } else if (!virt) {
            rl_log(RL_LOG_WARN, "nvn", "memory pool 0x%llx (0x%llx bytes at 0x%llx) is not imported into the host device; "
                   "its GPU address is its guest address",
                   (unsigned long long)pool, (unsigned long long)size, (unsigned long long)memory);
            pools_add(memory, size, memory, NULL, memory, RL_GPUMEM_DEVICE, "none");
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
static void pool_ranges(const uint8_t *mem, uint64_t pool, uint64_t gpu)
{
    nvn_st64(nvn_guest(mem), pool + g_layout->pool_gpu, gpu);
    for (uint32_t i = 0; i < g_layout->npool_ranges; i++)
        nvn_st64(nvn_guest(mem), pool + g_layout->pool_ranges[i], gpu);
}

/**
 * @brief Writes into the guest's pool object at pool, made from builder, the
 * fields the driver's own texture code reads from a pool: what the driver's
 * own nvnMemoryPoolInitialize leaves constant, then the device, flags, GPU
 * addresses, mapping handles (the pool's own address, see
 * nvnh_NvRmGpuMappingModify), storage and size (nothing when the build read
 * no pool layout).
 */
static int pool_fields(rl_ctx *c, const uint8_t *mem, uint64_t pool, uint64_t builder)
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
        nvn_copy(nvn_guest(mem), pool + f[i].off, f[i].bytes, f[i].len);
    }
    nvn_st64(nvn_guest(mem), pool + l->pool_device, dev);
    nvn_st32(nvn_guest(mem), pool + l->pool_flags, p->flags);
    pool_ranges(mem, pool, pool_gpu(p));
    for (uint32_t i = 0; i < l->npool_mappings; i++)
        nvn_st64(nvn_guest(mem), pool + l->pool_mappings[i], pool);
    nvn_st64(nvn_guest(mem), pool + l->pool_memory, p->memory);
    nvn_st64(nvn_guest(mem), pool + l->pool_size, p->size);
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
uint64_t nvnh_NvRmMemHandleAllocNativeImage(rl_ctx *c, const uint8_t *mem)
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
    nvn_st32(nvn_guest(mem), out, NATIVE_HANDLE_BASE + slot);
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
uint64_t nvnh_nvnMemoryPoolBuilderSetNativeHandleNVX(rl_ctx *c, const uint8_t *mem)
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

/**
 * @brief The button prompts' writer (relift/prompts.h): a new family's picture into a texture archive the game keeps
 * in a pool, through the layer's own guest write, which moves the texture watches' stamps so the host images are
 * uploaded again.
 */
void nvn_prompts_write(void *user, const rl_prompts_seg *segs, size_t n)
{
    (void)user;
    for (size_t i = 0; i < n;) {
        nvn_rw_seg w[256];
        uint32_t k = 0;
        for (; k < 256 && i < n; k++, i++)
            w[k] = (nvn_rw_seg){ segs[i].addr, segs[i].len, segs[i].bytes };
        nvn_rw_count cnt = { 0 };
        for (uint32_t j = 0; j < k; j++)
            nvn_notify_write(w[j].addr, w[j].n, NVN_WRITE_TRACKED, NULL);
        nvn_track_write(w, k, &cnt);
        for (uint32_t j = 0; j < k; j++)
            nvn_mark_dirty(nvn_guest(rl_mem_base()), w[j].addr, w[j].n);
    }
}

static bool kept_exact_import_alone(uint64_t memory, uint64_t size)
{
    bool exact = false, other = false, found = false;
    nvn_import im = { 0 };
    pthread_mutex_lock(&g_kept_lock);
    for (uint32_t i = 0; i < g_kept_n && !other; i++) {
        const struct kept_import *k = &g_kept[i];
        if (!(k->memory < memory + size && memory < k->memory + k->size))
            continue;
        if (!exact && !k->mirror && k->memory == memory && k->size == size) {
            exact = true;
            im = k->im;
        } else {
            other = true;
        }
    }
    pthread_mutex_unlock(&g_kept_lock);
    if (!exact || other)
        return false;
    pthread_rwlock_rdlock(&g_pools.lock);
    for (uint32_t i = 0; i < g_pools.n && !other; i++) {
        const struct pool_span *p = &g_pools.v[i];
        if (p->memory < memory + size && memory < p->memory + p->size) {
            if (!found && p->buf == im.buf && p->gpu == im.gpu && p->size == size && p->memory == memory)
                found = true;
            else
                other = true;
        }
    }
    pthread_rwlock_unlock(&g_pools.lock);
    return found && !other;
}

static bool pool_back_keeps_span(uint64_t memory, uint64_t size)
{
    int mode = nvn_memory_mode();
    if (mode == MEMORY_MIRROR || pool_mirror_for_revalidation(mode, true))
        return false;
    if ((mode == MEMORY_AUTO || mode == MEMORY_IMPORT) && nvn_mirror_pools_active() &&
        nvn_mirror_pools_selects(memory, size))
        return false;
    return kept_exact_import_alone(memory, size);
}

bool nvn_pool_init_wait(uint64_t pool, uint64_t memory, uint64_t size)
{
    if (!nvn_async_narrow_drains() || nvn_obj_get(pool, NVN_POOL) ||
        (!nvn_pool_range_fresh(memory, size) && !pool_back_keeps_span(memory, size))) {
        if (nvn_why_on()) {
            nvn_why_proc("nvnMemoryPoolInitialize");
            if (nvn_async_narrow_drains() && nvn_obj_get(pool, NVN_POOL))
                nvn_why_set(NVN_WHY_REMADE, memory, memory + size, pool, "pool");
            else if (nvn_async_narrow_drains())
                nvn_why_set(NVN_WHY_RANGE, memory, memory + size, pool, "an existing pool or kept import covers it");
            nvn_why_object(memory, size);
        }
        nvn_span_check_begin("nvnMemoryPoolInitialize", memory, memory + size);
        nvn_span_wait sw;
        nvn_async_wait_span("nvnMemoryPoolInitialize", memory, memory + size, pool, &sw);
        if (!sw.narrow)
            nvn_async_drain();
        nvn_span_check_end();
        return true;
    }
    return false;
}

/** @brief nvnMemoryPoolInitialize(NVNmemoryPool *, const NVNmemoryPoolBuilder *): NVNboolean. */
uint64_t nvnh_nvnMemoryPoolInitialize(rl_ctx *c, const uint8_t *mem)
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
    nvn_pool_init_wait(pool, memory, size);
    bool ok = pool_make(pool, memory, size, (uint32_t)flags, false);
    if (ok && (rc = pool_fields(c, mem, pool, builder)) != RL_OK)
        return (uint64_t)rc;
    if (ok && memory && size) {   /* (a texture archive the button prompts change while the game runs?) */
        static atomic_bool writer;
        if (!atomic_exchange(&writer, true))
            rl_prompts_set_writer(nvn_prompts_write, NULL);
        rl_prompts_loaded(mem, memory, size);
    }
    trace("nvnMemoryPoolInitialize(0x%llx, memory 0x%llx, size 0x%llx, flags 0x%x)", (unsigned long long)pool,
          (unsigned long long)memory, (unsigned long long)size, (unsigned)flags);
    c->x[0] = ok;
    return nvn_ret(c);
}

static uint64_t vrun_gpu(const nvn_pool *p, const struct vrun *r) { return p->im.gpu + r->voff; }

static void vrun_span_add(const nvn_pool *p, const struct vrun *r)
{
    pools_add(vrun_gpu(p, r), r->size, r->memory, r->buf, r->base, r->where, "virtual-remap");
}

static void vrun_span_remove(const nvn_pool *p, const struct vrun *r) { pools_remove(vrun_gpu(p, r), r->size, r->buf); }

static void vimp_put(struct vimp *v)
{
    if (!v || --v->refs)
        return;
    kept_put(v->memory, v->size, &v->im, false);
    free(v);
}

static bool vruns_overlap(const nvn_pool *p, uint64_t voff, uint64_t size)
{
    for (uint32_t i = 0; i < p->nruns; i++)
        if (p->runs[i].voff < voff + size && voff < p->runs[i].voff + p->runs[i].size)
            return true;
    return false;
}

static bool vruns_insert(nvn_pool *p, const struct vrun *r)
{
    if (p->nruns == p->rcap) {
        uint32_t cap = p->rcap ? 2 * p->rcap : 8;
        struct vrun *v = realloc(p->runs, cap * sizeof *v);
        if (!v)
            return false;
        p->runs = v;
        p->rcap = cap;
    }
    uint32_t i = p->nruns;
    while (i && p->runs[i - 1].voff > r->voff) {
        p->runs[i] = p->runs[i - 1];
        i--;
    }
    p->runs[i] = *r;
    p->nruns++;
    if (p->split)
        vrun_span_add(p, r);
    return true;
}

static bool vruns_cut(nvn_pool *p, uint64_t voff, uint64_t size)
{
    uint64_t end = voff + size;
    for (uint32_t i = 0; i < p->nruns;) {
        struct vrun r = p->runs[i];
        uint64_t rend = r.voff + r.size;
        if (r.voff >= end || rend <= voff) {
            i++;
            continue;
        }
        if (p->split)
            vrun_span_remove(p, &r);
        memmove(&p->runs[i], &p->runs[i + 1], (p->nruns - i - 1) * sizeof *p->runs);
        p->nruns--;
        struct vrun piece[2];
        uint32_t k = 0;
        if (r.voff < voff) {
            piece[k] = r;
            piece[k++].size = voff - r.voff;
        }
        if (rend > end) {
            piece[k] = r;
            piece[k].voff = end;
            piece[k].size = rend - end;
            piece[k++].memory = r.memory + (end - r.voff);
        }
        if (r.own)
            r.own->refs += k;
        vimp_put(r.own);
        for (uint32_t j = 0; j < k; j++)
            if (!vruns_insert(p, &piece[j]))
                return false;
        i += k;
    }
    return true;
}

static void vruns_split(nvn_pool *p)
{
    if (p->split)
        return;
    pools_remove(p->im.gpu, p->size, p->im.buf);
    p->split = true;
    for (uint32_t i = 0; i < p->nruns; i++)
        vrun_span_add(p, &p->runs[i]);
}

static void vruns_release(nvn_pool *p)
{
    if (p->split) {
        for (uint32_t i = 0; i < p->nruns; i++)
            vrun_span_remove(p, &p->runs[i]);
        pools_add(p->im.gpu, p->size, p->memory, p->im.buf, p->abase, p->awhere,
                  p->alias ? "virtual-alias" : "virtual-import");
        p->split = false;
    }
    for (uint32_t i = 0; i < p->nruns; i++)
        vimp_put(p->runs[i].own);
    free(p->runs);
    p->runs = NULL;
    p->nruns = p->rcap = 0;
}

/** @brief nvnMemoryPoolFinalize(NVNmemoryPool *). */
static void detach_virtual(nvn_pool *p, const uint8_t *mem)
{
    nvn_pool **link = &virtual_maps;
    while (*link != p)
        link = &(*link)->next_map;
    *link = p->next_map;
    vruns_release(p);
    pools_remove(p->im.gpu, p->size, p->im.buf);
    if (!p->alias)
        nvn_vk_unimport_keep(&p->im, true);
    memset(&p->im, 0, sizeof p->im);
    p->memory = p->phys = 0;
    p->alias = p->mapped = p->direct_storage = false;
    if (mem && g_layout && g_layout->pool_fields && nvn_obj_get(p->o.addr, NVN_POOL) == &p->o)
        pool_ranges(mem, p->o.addr, 0);
    nvn_valid_touch();
    nvn_obj_release(&p->o);
}

static void pool_finalize(uint64_t addr, const uint8_t *mem)
{
    /* no move to a mirror (nvn_pool_migrate_due) runs on the pool while it goes */
    pthread_mutex_lock(&g_migrate);
    nvn_pool *p = (nvn_pool *)nvn_obj_get(addr, NVN_POOL);
    pool_log("final", addr, p);
    if (p) {
        nvn_xfb_stride_release(pool_gpu(p), p->size);
        if (!(p->flags & NVN_POOL_VIRTUAL))
            rl_prompts_unloaded(p->memory);
        for (nvn_pool *v = virtual_maps, *next; v; v = next) {
            next = v->next_map;
            if (v == p || v->phys == addr) {
                detach_virtual(v, v == p ? NULL : mem);
                continue;
            }
            for (uint32_t i = v->nruns; i; i--) {
                struct vrun r = v->runs[i - 1];
                if (r.phys == addr)
                    (void)vruns_cut(v, r.voff, r.size);
            }
            if (!v->nruns)
                detach_virtual(v, mem);
        }
    }
    if (p && !p->im.gpu && !(p->flags & NVN_POOL_VIRTUAL))
        pools_remove(p->memory, p->size, NULL);
    pu_gone(p);
    capst_untrack(p);
    if (p && p->im.gpu) {
        /* A kept import's span stays in the table: the device may still run commands the game recorded while the
         * pool lived, and the memory is still there. */
        if (p->alias) {
            pools_remove(p->im.gpu, p->size, p->im.buf);
            memset(&p->im, 0, sizeof p->im);
        } else if (p->mirrored && (mirror_keep() || p->picked || p->migrated)) {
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
    pthread_mutex_unlock(&g_migrate);
}

uint64_t nvnh_nvnMemoryPoolFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    /* Not queued: the release waits for the device to be idle (kept_put, nvn_mirror_free, unimports) so the game may
     * write the pages at once, and on the render thread that wait stalled replay 39-105 ms (Scarlet drain-fix d7).
     * Submits do not name the ranges they read, so the drain before it has no narrower rule. */
    nvn_why_proc("nvnMemoryPoolFinalize");
    nvn_why_set(NVN_WHY_IDLE, 0, 0, c->x[0], "a finalize returns the pool's pages after the device is done");
    const nvn_pool *sp = (const nvn_pool *)nvn_obj_get(c->x[0], NVN_POOL);
    if (sp && nvn_span_on())
        nvn_span_check_begin("nvnMemoryPoolFinalize", sp->memory, sp->memory + sp->size);
    nvn_span_wait sw = { 0 };
    if (sp)
        nvn_async_wait_span("nvnMemoryPoolFinalize", sp->memory, sp->memory + sp->size, c->x[0], &sw);
    if (!sw.narrow)
        nvn_async_drain();
    nvn_span_check_end();
    /* the device wait of the release (kept_put) is for the batches that may reach the span, not an idle device */
    t_span_vk = sw.narrow ? sw.vk : 0;
    t_span_narrow = sw.narrow;
    pool_finalize(c->x[0], mem);
    t_span_narrow = false;
    return nvn_ret(c);
}

static nvn_pool *pool_of(rl_ctx *c, uint64_t a) { return (nvn_pool *)nvn_obj_get(a ? a : c->x[0], NVN_POOL); }

/** @brief nvnMemoryPoolMap(const NVNmemoryPool *): the storage, which the game's CPU writes in place. */
uint64_t nvnh_nvnMemoryPoolMap(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? p->memory : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolFlushMappedRange(const NVNmemoryPool *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnMemoryPoolFlushMappedRange(rl_ctx *c, const uint8_t *mem)
{
    nvn_pool *p = pool_of(c, 0);
    if (p && p->memory)
        nvn_notify_write(p->memory + c->x[1], c->x[2], NVN_WRITE_CPU, NULL);
    nvn_capture_take_flush(mem);
    return nvn_ret(c);
}

/**
 * @brief Before a readback: the replay worker has run the frame the game's frame wait let it past when the game runs
 * ahead of it, else everything posted. 4.3 of the 45 invalidates a present waited 15.5 ms for the frame just handed
 * over.
 */
static void invalidate_wait(void)
{
    nvn_why_proc("nvnMemoryPoolInvalidateMappedRange");
    nvn_why_set(NVN_WHY_GPU_WRITE, 0, 0, 0, "a readback of the pool: queued work may write it");
    if (nvn_rt_ahead_on())
        nvn_async_drain_prev_present();
    else
        nvn_async_drain();
}

static void invalidate_backing(uint64_t memory, uint64_t length, uint64_t offset, uint64_t size)
{
    if (memory && offset < length && size)
        nvn_mirror_invalidate(memory + offset, size < length - offset ? size : length - offset);
}

/** @brief nvnMemoryPoolInvalidateMappedRange(const NVNmemoryPool *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnMemoryPoolInvalidateMappedRange(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    invalidate_wait();
    if (!nvn_mirror_land_at_invalidate())
        return nvn_ret(c);
    nvn_pool *p = (nvn_pool *)nvn_obj_acquire(c->x[0], NVN_POOL);
    if (p && !(p->flags & NVN_POOL_VIRTUAL))
        invalidate_backing(p->memory, p->size, c->x[1], c->x[2]);
    nvn_obj_release((nvn_obj *)p);
    return nvn_ret(c);
}

enum {
    DEVICE_CMD_STORAGE = 8,
    DEVICE_CMD_COMMAND_SIZE = 32,
    DEVICE_CMD_COMPUTE_SIZE = 40,
    DEVICE_CMD_SIZE = 48,
};

static bool device_cmd_access(const uint8_t *mem, uint64_t buf, uint32_t perm)
{
    uint64_t at;
    if (!nvn_guest_range(nvn_guest(mem), buf, DEVICE_CMD_SIZE, &at))
        return false;
    uint64_t end = at + DEVICE_CMD_SIZE;
    while (at < end) {
        rl_vm_block b = nvn_vm_query(at);
        if ((b.perm & perm) != perm || at < b.addr || at - b.addr >= b.size)
            return false;
        at = b.addr + b.size;
    }
    return true;
}

uint64_t nvnh_nvnDeviceCommandBufferSetDefaults(rl_ctx *c, const uint8_t *mem)
{
    const uint8_t zero[DEVICE_CMD_SIZE - DEVICE_CMD_STORAGE] = {0};
    if (device_cmd_access(mem, c->x[0], RL_VM_W))
        nvn_copy(nvn_guest(mem), c->x[0] + DEVICE_CMD_STORAGE, zero, sizeof zero);
    return nvn_ret(c);
}

static uint64_t device_cmd_set_word(rl_ctx *c, const uint8_t *mem, unsigned offset)
{
    if (device_cmd_access(mem, c->x[0], RL_VM_W))
        nvn_st64(nvn_guest(mem), c->x[0] + offset, c->x[1]);
    return nvn_ret(c);
}

uint64_t nvnh_nvnDeviceCommandBufferSetDevice(rl_ctx *c, const uint8_t *mem)
{
    return device_cmd_set_word(c, mem, 0);
}

uint64_t nvnh_nvnDeviceCommandBufferSetStorage(rl_ctx *c, const uint8_t *mem)
{
    if (device_cmd_access(mem, c->x[0], RL_VM_W)) {
        uint8_t storage[24];
        for (unsigned i = 0; i < 3; ++i)
            rl_st64(storage, 8 * i, c->x[i + 1]);
        nvn_copy(nvn_guest(mem), c->x[0] + DEVICE_CMD_STORAGE, storage, sizeof storage);
    }
    return nvn_ret(c);
}

uint64_t nvnh_nvnDeviceCommandBufferSetCommandMemorySize(rl_ctx *c, const uint8_t *mem)
{
    return device_cmd_set_word(c, mem, DEVICE_CMD_COMMAND_SIZE);
}

uint64_t nvnh_nvnDeviceCommandBufferSetComputeMemorySize(rl_ctx *c, const uint8_t *mem)
{
    return device_cmd_set_word(c, mem, DEVICE_CMD_COMPUTE_SIZE);
}

uint64_t nvnh_nvnDeviceCommandBufferGetHandle(rl_ctx *c, const uint8_t *mem)
{
    uint64_t buf = c->x[0];
    c->x[0] = 0;
    if (device_cmd_access(mem, buf, RL_VM_R)) {
        const uint8_t *storage = nvn_rd("device command buffer storage", mem, buf + DEVICE_CMD_STORAGE, 24);
        uint64_t pool = rl_ld64(storage, 0), offset = rl_ld64(storage, 8), size = rl_ld64(storage, 16);
        nvn_pool *p = (nvn_pool *)nvn_obj_acquire(pool, NVN_POOL);
        if (p && offset < p->size && size <= p->size - offset) {
            uint64_t gpu = pool_gpu(p);
            if (gpu && offset <= UINT64_MAX - gpu)
                c->x[0] = gpu + offset;
        }
        nvn_obj_release((nvn_obj *)p);
    }
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetBufferAddress(const NVNmemoryPool *): its GPU address. */
uint64_t nvnh_nvnMemoryPoolGetBufferAddress(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? pool_gpu(p) : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetFlags(const NVNmemoryPool *). */
uint64_t nvnh_nvnMemoryPoolGetFlags(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_pool *p = pool_of(c, 0);
    c->x[0] = p ? p->flags : 0;
    return nvn_ret(c);
}

/** @brief nvnMemoryPoolGetSize(const NVNmemoryPool *). */
uint64_t nvnh_nvnMemoryPoolGetSize(rl_ctx *c, const uint8_t *mem)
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
static uint64_t map_virtual_locked(rl_ctx *c, const uint8_t *mem);

/** @brief nvnMemoryPoolMapVirtual: no move to a mirror runs on the physical pools meanwhile. */
uint64_t nvnh_nvnMemoryPoolMapVirtual(rl_ctx *c, const uint8_t *mem)
{
    nvn_async_drain();
    nvn_lock();
    pthread_mutex_lock(&g_migrate);
    uint64_t r = map_virtual_locked(c, mem);
    pthread_mutex_unlock(&g_migrate);
    nvn_unlock();
    return r;
}

typedef struct map_request {
    uint64_t phys, poff, voff, size;
} map_request;

static uint64_t apply_maps(rl_ctx *c, const uint8_t *mem, nvn_pool *p, uint64_t pool, int32_t n, const map_request *requests)
{
    for (int32_t i = 0; i < n; i++) {
        uint64_t phys = requests[i].phys, poff = requests[i].poff, voff = requests[i].voff, size = requests[i].size;
        if (!size)
            continue;
        for (uint32_t j = 0; j < p->nruns; j++) {
            const struct vrun *old = &p->runs[j];
            uint64_t lo = old->voff > voff ? old->voff : voff;
            uint64_t hi = old->voff + old->size < voff + size ? old->voff + old->size : voff + size;
            if (lo < hi && !nvn_vk_unmap_images(c, mem, old->memory + (lo - old->voff), hi - lo))
                return RL_PENDING;
        }
        if (!phys) {
            if (vruns_overlap(p, voff, size)) {
                if (!vruns_cut(p, voff, size))
                    return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolMapVirtual(0x%llx): out of memory",
                                                    (unsigned long long)pool);
                if (p->nruns || i + 1 < n)
                    vruns_split(p);
                else
                    detach_virtual(p, mem);
            }
            continue;
        }
        nvn_pool *q = (nvn_pool *)nvn_obj_get(phys, NVN_POOL);
        uint64_t memory = q->memory + poff - voff;
        if (!p->mapped) {
            nvn_obj *alias = nvn_obj_acquire(pool, NVN_POOL);
            if (alias != &p->o) {
                nvn_obj_release(alias);
                return nvn_ret(c);
            }
            if (q->mirrored || q->im.placed) {
                p->im = (nvn_import){ .buf = q->im.buf, .memory = NULL, .gpu = q->im.gpu + (poff - voff) };
                p->alias = true;
            } else if (!q->im.gpu ||
                       (!kept_take(memory, p->size, &p->im) && !nvn_vk_import(memory, p->size, NULL, &p->im))) {
                nvn_obj_release(alias);
                return (uint64_t)rl_guest_fatal(c, "nvn",
                                                "nvnMemoryPoolMapVirtual(0x%llx): pool 0x%llx is not in the host "
                                                "device, or its bytes from 0x%llx cannot be imported again",
                                                (unsigned long long)pool, (unsigned long long)phys,
                                                (unsigned long long)(poff - voff));
            }
            p->abase = p->alias ? q->memory : memory;
            p->awhere = pool_where(q);
            pools_add(p->im.gpu, p->size, memory, p->im.buf, p->abase, p->awhere,
                      p->alias ? "virtual-alias" : "virtual-import");
            p->memory = memory;
            p->phys = phys;
            p->mapped = true;
            p->direct_storage = false;
            p->next_map = virtual_maps;
            virtual_maps = p;
        }
        bool linear = p->memory == memory && p->phys == phys;
        struct vrun run = { .voff = voff, .size = size, .phys = phys, .memory = q->memory + poff, .where = pool_where(q) };
        if (linear) {
            run.buf = p->im.buf;
            run.base = p->abase;
            run.where = p->awhere;
        } else if (q->mirrored || q->im.placed) {
            run.buf = q->im.buf;
            run.base = q->memory;
        } else {
            struct vimp *v = calloc(1, sizeof *v);
            if (!v)
                return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolMapVirtual(0x%llx): out of memory",
                                                (unsigned long long)pool);
            v->memory = run.memory;
            v->size = size;
            v->refs = 1;
            if (!q->im.gpu || (!kept_take(v->memory, size, &v->im) && !nvn_vk_import(v->memory, size, NULL, &v->im))) {
                free(v);
                return (uint64_t)rl_guest_fatal(c, "nvn",
                                                "nvnMemoryPoolMapVirtual(0x%llx): pool 0x%llx is not in the host "
                                                "device, or its bytes from 0x%llx cannot be imported again",
                                                (unsigned long long)pool, (unsigned long long)phys,
                                                (unsigned long long)poff);
            }
            run.buf = v->im.buf;
            run.base = v->memory;
            run.own = v;
        }
        if (!vruns_cut(p, voff, size) || (!linear && (vruns_split(p), false)) || !vruns_insert(p, &run))
            return (uint64_t)rl_guest_fatal(c, "nvn", "nvnMemoryPoolMapVirtual(0x%llx): out of memory",
                                            (unsigned long long)pool);
    }
    if (p->mapped && !p->nruns)
        detach_virtual(p, mem);
    nvn_valid_touch();
    if (g_layout->pool_fields)
        pool_ranges(mem, pool, p->im.gpu);
    trace("nvnMemoryPoolMapVirtual(0x%llx, %d requests): GPU 0x%llx over guest 0x%llx", (unsigned long long)pool, n,
          (unsigned long long)p->im.gpu, (unsigned long long)p->memory);
    c->x[0] = 1;
    return nvn_ret(c);
}
static uint64_t map_virtual_locked(rl_ctx *c, const uint8_t *mem)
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
    c->x[0] = 0;
    if (n < 0 || (n && !nvn_guest_access(nvn_guest(mem), req, (uint64_t)n * 0x28, RL_VM_R)))
        return nvn_ret(c);
    if (!n) {
        c->x[0] = 1;
        return nvn_ret(c);
    }
    map_request *requests = calloc((size_t)n, sizeof *requests);
    if (!requests)
        return nvn_ret(c);
    const uint64_t page = (uint64_t)page_size;
    bool mapped = p->mapped, hole = false, backing = false;
    for (int32_t i = 0; i < n; i++) {
        uint64_t r = req + 0x28 * (uint64_t)i;
        uint64_t phys = rl_ld64(mem, r), poff = rl_ld64(mem, r + 8), voff = rl_ld64(mem, r + 16);
        uint64_t size = rl_ld64(mem, r + 24);
        nvn_pool *q = phys ? (nvn_pool *)nvn_obj_get(phys, NVN_POOL) : NULL;
        if (((poff | voff | size) & (page - 1)) || voff > p->size || size > p->size - voff ||
            (phys && (!q || (q->flags & NVN_POOL_VIRTUAL) || poff > q->size || size > q->size - poff ||
                      poff > UINT64_MAX - q->memory || poff > UINT64_MAX - q->im.gpu ||
                      (size && !mapped && (poff < voff || p->size > q->size - (poff - voff)))))) {
            free(requests);
            return nvn_ret(c);
        }
        if (size && phys)
            mapped = backing = true;
        if (size && !phys)
            hole = true;
        if (!p->mapped && hole && backing) {
            free(requests);
            return nvn_ret(c);
        }
        if (!phys && size == p->size)
            mapped = false;
        requests[i] = (map_request){ phys, poff, voff, size };
    }
    uint64_t result = apply_maps(c, mem, p, pool, n, requests);
    free(requests);
    return result;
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
uint64_t nvnh_NvRmGpuMappingModify(rl_ctx *c, const uint8_t *mem)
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

static uint64_t virtual_address(uint64_t pool, uint64_t offset, uint64_t size, bool gpu)
{
    uint64_t result = 0;
    pthread_mutex_lock(&g_migrate);
    nvn_pool *p = (nvn_pool *)nvn_obj_get(pool, NVN_POOL);
    if (p && p->direct_storage && !gpu)
        result = p->memory + offset;
    if (p && p->mapped && offset < p->size && size <= p->size - offset) {
        uint64_t end = offset + (size ? size : 1), at = offset;
        for (uint32_t i = 0; i < p->nruns; i++) {
            const struct vrun *r = &p->runs[i];
            if (r->voff > at)
                break;
            if (at >= r->voff + r->size)
                continue;
            uint64_t memory = r->memory + (at - r->voff);
            if (at == offset)
                result = gpu ? p->im.gpu + offset : memory;
            else if (!gpu && memory != result + (at - offset))
                break;
            at = r->voff + r->size;
            if (at >= end)
                break;
        }
        if (at < end)
            result = 0;
    }
    pthread_mutex_unlock(&g_migrate);
    return result;
}

uint64_t nvn_tex_gpu(const nvn_tex_desc *d)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_get(d->pool, NVN_POOL);
    if (!p)
        return 0;
    if (p->flags & NVN_POOL_VIRTUAL)
        return virtual_address(d->pool, d->offset, d->size, true);
    uint64_t gpu = pool_gpu(p);
    return gpu && d->offset <= UINT64_MAX - gpu ? gpu + d->offset : 0;
}

uint64_t nvn_tex_storage(const nvn_tex_desc *d)
{
    nvn_pool *p = (nvn_pool *)nvn_obj_get(d->pool, NVN_POOL);
    if (p && p->size) {
        if (p->flags & NVN_POOL_VIRTUAL)
            return virtual_address(d->pool, d->offset, d->size, false);
        return p->memory + d->offset;
    }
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
uint64_t nvnh_nvnBufferInitialize(rl_ctx *c, const uint8_t *mem)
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
        nvn_pool *p = (nvn_pool *)nvn_obj_acquire(pool, NVN_POOL);
        b->virt = p && (p->flags & NVN_POOL_VIRTUAL);
        uint64_t memory = p ? p->memory : 0, gpu = p ? pool_gpu(p) : 0;
        nvn_obj_release((nvn_obj *)p);
        b->pool = pool;
        b->offset = offset;
        b->size = size;
        b->memory = memory ? memory + offset : 0;
        b->gpu = gpu ? gpu + offset : 0;
        if (memory)
            nvn_vk_arm_aliases(b->memory, size);
    }
    c->x[0] = nvn_obj_publish((nvn_obj *)b) != NULL;
    return nvn_ret(c);
}

/** @brief nvnBufferFinalize(NVNbuffer *). */
uint64_t nvnh_nvnBufferFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_BUFFER));
    return nvn_ret(c);
}

void nvn_label_backing(uint64_t addr, unsigned kind, void **buf, void **memory)
{
    if (kind == NVN_BUFFER) {
        nvn_buffer *b = (nvn_buffer *)nvn_obj_get(addr, NVN_BUFFER);
        if (!b)
            return;
        addr = b->pool;
    }
    nvn_pool *p = (nvn_pool *)nvn_obj_get(addr, NVN_POOL);
    if (p) {
        *buf = p->im.buf;
        if (kind == NVN_POOL)
            *memory = p->im.memory;
    }
}

static uint64_t buffer_address(const nvn_buffer *b, bool gpu)
{
    if (!b)
        return 0;
    if (!b->virt)
        return gpu ? b->gpu : b->memory;
    return virtual_address(b->pool, b->offset, b->size, gpu);
}

static nvn_buffer *buffer_of(rl_ctx *c) { return (nvn_buffer *)nvn_obj_get(c->x[0], NVN_BUFFER); }

/** @brief nvnBufferMap(const NVNbuffer *). */
uint64_t nvnh_nvnBufferMap(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = buffer_address(b, false);
    return nvn_ret(c);
}

/** @brief nvnBufferGetAddress(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetAddress(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = buffer_address(b, true);
    return nvn_ret(c);
}

/** @brief nvnBufferGetSize(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetSize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->size : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetMemoryPool(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetMemoryPool(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->pool : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferGetMemoryOffset(const NVNbuffer *). */
uint64_t nvnh_nvnBufferGetMemoryOffset(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_buffer *b = buffer_of(c);
    c->x[0] = b ? b->offset : 0;
    return nvn_ret(c);
}

/** @brief nvnBufferFlushMappedRange(const NVNbuffer *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnBufferFlushMappedRange(rl_ctx *c, const uint8_t *mem)
{
    nvn_buffer *b = buffer_of(c);
    uint64_t memory = buffer_address(b, false);
    if (memory)
        nvn_notify_write(memory + c->x[1], c->x[2], NVN_WRITE_CPU, NULL);
    nvn_capture_take_flush(mem);
    return nvn_ret(c);
}

/** @brief nvnBufferInvalidateMappedRange(const NVNbuffer *, ptrdiff_t, size_t). */
uint64_t nvnh_nvnBufferInvalidateMappedRange(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    invalidate_wait();
    if (!nvn_mirror_land_at_invalidate())
        return nvn_ret(c);
    nvn_buffer *b = (nvn_buffer *)nvn_obj_acquire(c->x[0], NVN_BUFFER);
    nvn_pool *p = b ? (nvn_pool *)nvn_obj_acquire(b->pool, NVN_POOL) : NULL;
    if (p && !(p->flags & NVN_POOL_VIRTUAL) && p->memory && b->offset < p->size) {
        uint64_t length = p->size - b->offset;
        invalidate_backing(p->memory + b->offset, b->size < length ? b->size : length, c->x[1], c->x[2]);
    }
    nvn_obj_release((nvn_obj *)p);
    nvn_obj_release((nvn_obj *)b);
    return nvn_ret(c);
}

enum { NVN_GL_SYNC_ERROR = 4 };

uint64_t nvnh_nvnSyncInitializeFromFencedGLSync(rl_ctx *c, const uint8_t *mem)
{
    uint64_t sync = c->x[0], error = c->x[3];
    uint8_t header[32] = {0};
    rl_st64(header, 0, c->x[1]);
    nvn_obj_free(nvn_obj_get(sync, NVN_SYNC));
    nvn_guest_view view = nvn_guest(mem);
    nvn_copy(view, sync, header, sizeof header);
    if (error)
        nvn_st32(view, error, NVN_GL_SYNC_ERROR);
    c->x[0] = 0;
    return nvn_ret(c);
}

uint64_t nvnh_nvnSyncCreateGLSync(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = NVN_GL_SYNC_ERROR;
    return nvn_ret(c);
}

uint64_t nvnh_nvnSyncInitialize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = nvn_obj_publish(nvn_obj_new(c->x[0], NVN_SYNC, sizeof(nvn_sync))) != NULL;
    return nvn_ret(c);
}

/** @brief nvnSyncFinalize(NVNsync *). */
uint64_t nvnh_nvnSyncFinalize(rl_ctx *c, const uint8_t *mem)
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
    return s && (atomic_load(&s->queued) || atomic_load(&s->acquiring));
}

static pthread_mutex_t acquire_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t acquire_cv = PTHREAD_COND_INITIALIZER;

#ifdef RL_CHECKS
static void (*test_acquire_wait)(void *);
static void *test_acquire_wait_arg;
void nvn_sync_watch_acquire_wait_for_test(void (*hook)(void *), void *arg)
{
    test_acquire_wait = hook;
    test_acquire_wait_arg = arg;
}
#endif

nvn_obj *nvn_sync_acquire_begin(uint64_t sync)
{
    nvn_sync *s = (nvn_sync *)nvn_obj_acquire(sync, NVN_SYNC);
    if (s)
        atomic_fetch_add(&s->acquiring, 1);
    return (nvn_obj *)s;
}

void nvn_sync_acquire_defer(nvn_obj *o)
{
    if (o)
        ((nvn_sync *)o)->signaled = false;
}

void nvn_sync_acquire_end(nvn_obj *o, bool signal)
{
    if (!o)
        return;
    nvn_sync *s = (nvn_sync *)o;
    pthread_mutex_lock(&acquire_mu);
    if (signal) {
        s->seq = 0;
        s->signaled = true;
    }
    atomic_fetch_sub(&s->acquiring, 1);
    pthread_cond_broadcast(&acquire_cv);
    pthread_mutex_unlock(&acquire_mu);
    nvn_obj_release(o);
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

static uint64_t sync_wait_body(rl_ctx *c, const uint8_t *mem);

bool nvn_sync_wait_direct(uint64_t seq, uint64_t submitted)
{
    return seq && seq <= submitted;
}

uint64_t nvnh_nvnSyncWait(rl_ctx *c, const uint8_t *mem)
{
    bool poll = c->x[1] == 0;
    uint64_t rc = sync_wait_body(c, mem);
    uint64_t k = c->x[0] < 4 ? c->x[0] : SYNC_FAILED;
    if (k == SYNC_ALREADY_SIGNALED || k == SYNC_CONDITION_SATISFIED)
        nvn_mirror_land_synced();
    atomic_fetch_add_explicit(&sync_answers[poll ? 0 : 1][k], 1, memory_order_relaxed);
    return rc;
}

static uint64_t sync_wait_body(rl_ctx *c, const uint8_t *mem)
{
    nvn_evlog("SyncWait", c->x[0]);
    /* An acquire can wait a full vsync. Do not turn a short CPU wait into a drain of the whole replay queue. */
    nvn_sync *s = (nvn_sync *)nvn_obj_get(c->x[0], NVN_SYNC);
    if (s && atomic_load(&s->acquiring)) {
        uint64_t ns = c->x[1];
        if (!ns) {
            c->x[0] = SYNC_TIMEOUT_EXPIRED;
            return nvn_ret(c);
        }
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += (long)(ns % 1000000000);
        until.tv_sec += (time_t)(ns / 1000000000) + until.tv_nsec / 1000000000;
        until.tv_nsec %= 1000000000;
        nvn_core_leave();
        pthread_mutex_lock(&acquire_mu);
#ifdef RL_CHECKS
        if (test_acquire_wait && atomic_load(&s->acquiring))
            test_acquire_wait(test_acquire_wait_arg);
#endif
        while (atomic_load(&s->acquiring)) {
            if (ns == UINT64_MAX)
                pthread_cond_wait(&acquire_cv, &acquire_mu);
            else if (pthread_cond_timedwait(&acquire_cv, &acquire_mu, &until))
                break;
        }
        bool ready = !atomic_load(&s->acquiring) && s->signaled;
        pthread_mutex_unlock(&acquire_mu);
        nvn_core_return();
        c->x[0] = ready ? SYNC_CONDITION_SATISFIED : SYNC_TIMEOUT_EXPIRED;
        return nvn_ret(c);
    }
    /* A sync a set released by a posted event pump signals is the worker's too, until the pump ran. */
    if (nvn_sync_has_queued(c->x[0]) || (nvn_event_pumps_pending() && !nvn_sync_is_signaled(c->x[0]))) {
        /* A poll of a fence the replay worker has not reached is a poll of work the GPU has not finished: not
         * signaled, as on the console; a wait with a time goes through the worker. */
        if (c->x[1] == 0) {
            c->x[0] = SYNC_TIMEOUT_EXPIRED;
            return nvn_ret(c);
        }
        nvn_why_proc("nvnSyncWait");
        nvn_why_set(NVN_WHY_IDLE, 0, 0, c->x[0], "fence wait: the sync is still queued");
        nvn_async_drain();
    }
    (void)mem;
    s = (nvn_sync *)nvn_obj_get(c->x[0], NVN_SYNC);
    uint64_t rc = SYNC_FAILED;
    if (s && !s->signaled) {
        rc = SYNC_TIMEOUT_EXPIRED;
    } else if (s && nvn_vk_seq_met(s->seq)) {
        rc = SYNC_ALREADY_SIGNALED;
    } else if (s) {
        uint64_t timeout = c->x[1];
        bool later = s->seq < nvn_vk_submitted();
        nvn_wait_site = timeout == 0 ? (later ? "nvnSyncWait timeout 0, later batches queued" : "nvnSyncWait timeout 0")
                        : timeout == UINT64_MAX ? (later ? "nvnSyncWait no timeout, later batches queued"
                                                         : "nvnSyncWait no timeout")
                                                : (later ? "nvnSyncWait timed, later batches queued" : "nvnSyncWait timed");
        if (nvn_render_thread_on() &&
            nvn_sync_wait_direct(s->seq, nvn_vk_submitted()) &&
            nvn_vk_sync_retire(s->seq)) {
            c->x[0] = SYNC_CONDITION_SATISFIED;
            return nvn_ret(c);
        }
        if (nvn_render_thread_on() && nvn_async_post_at("nvnSyncWait", settle_run, (void *)(uintptr_t)s->seq)) {
            c->x[0] = SYNC_CONDITION_SATISFIED;
            return nvn_ret(c);
        }
        if (nvn_vk_worker_lock_narrow() && nvn_vk_sync_retire(s->seq)) {
            c->x[0] = SYNC_CONDITION_SATISFIED;
            return nvn_ret(c);
        }
        nvn_lock();
        nvn_bound_guest_sync = true;
        nvn_vk_settle_through(s->seq);
        nvn_bound_guest_sync = false;
        nvn_unlock();
        rc = SYNC_CONDITION_SATISFIED;
    }
    c->x[0] = rc;
    return nvn_ret(c);
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_pools(void)
{
    uint64_t h = 0;
    pthread_rwlock_wrlock(&g_pools.lock);
    SNAP(g_pools.v);
    SNAP(g_pools.n);
    SNAP(g_pools.cap);
    SNAP(g_pools.max);
    SNAP(g_pools.gen);
    SNAP(g_pools.cuts);
    SNAP(g_migrate_wanted);
    SNAP(g_migrated);
    SNAP(g_migrate_kept);
    SNAP(g_stored_reads);
    SNAP_ARRAY(g_pools.v, g_pools.n);
    pthread_rwlock_unlock(&g_pools.lock);
    return h;
}
#endif
