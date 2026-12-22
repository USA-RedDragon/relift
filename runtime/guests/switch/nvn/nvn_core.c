#include "nvn_memory.h"
#include "nvn_entry.h"
/**
 * @file nvn_core.c
 * @brief The NVN layer's loader hook, proc slots, nvnBootstrapLoader and
 * nvnDeviceGetProcAddress. The hook serves Switch and Switch 2 programs
 * alike: it answers nvnBootstrapLoader only, so a program that draws through
 * Vulkan never reaches it.
 *
 * Slot i of the thunk page (4 bytes each) is the guest address of one proc
 * name. The implemented procs take the first slots in name order; a name the
 * layer does not implement takes the next free slot the first time the game
 * asks for it, and that slot's function stops the game with the name.
 */
#include "nvn_priv.h"

#include <relift/hwprofile.h>
#include "nvn_watch.h"
#include "nvn_async.h"

#include <pthread.h>
#include <stdlib.h>

/**
 * @brief Command buffer procs relift has no function for are recorded under
 * their slot's op (NVN_CMD_COUNT + slot); running such a command reports it.
 */
#define RECORDED_PREFIX "nvnCommandBuffer"

typedef struct nvn_impl {
    const char *name;
    rl_fn fn;
    nvn_stats_kind kind;
    /** @brief The same proc behind a drain of the replay worker (nvn_async.h), for the procs that may see what replay changes. */
    rl_fn drained;
} nvn_impl;

/** @brief Drains the replay worker, then runs the proc: every proc not on the async whitelist is made this way. */
#define NVN_DRAIN_WRAP(name) \
    uint64_t nvn_drain_##name(rl_ctx *c, const uint8_t *mem) \
    { \
        static int slot_##name = -1; \
        nvn_watch_guest_sync(); \
        nvn_drain_count(#name, &slot_##name, 0, false); \
        if (nvn_why_on()) \
            nvn_why_wrap(#name); \
        if (nvn_async_pending()) { \
            if (nvn_why_on() && strstr(#name, "Finish")) \
                nvn_why_set(NVN_WHY_IDLE, 0, 0, 0, "the call waits for all queued work"); \
            static bool first_##name = true; \
            int64_t t0 = rl_clock_ns(); \
            nvn_async_drain(); \
            nvn_drain_count(#name, &slot_##name, rl_clock_ns() - t0, true); \
            if (nvn_set_log_on() && rl_clock_ns() - t0 > 500000) \
                rl_log(RL_LOG_INFO, "nvn", "drain by %s waited %.3f ms", #name, (double)(rl_clock_ns() - t0) / 1e6); \
            if (first_##name) { \
                first_##name = false; \
                rl_log(RL_LOG_INFO, "nvn", "replay worker: first drain by %s waited %.3f ms", #name, \
                       (double)(rl_clock_ns() - t0) / 1e6); \
            } \
        } \
        if (!nvn_why_on()) \
            return nvnh_##name(c, mem); \
        uint64_t r_##name = nvnh_##name(c, mem); \
        nvn_why_wrap(NULL); \
        return r_##name; \
    }
#define NVN_DRAIN_WRAP_RECORDED(op, name) NVN_DRAIN_WRAP(name)
NVN_PROCS(NVN_DRAIN_WRAP)
NVN_RECORDED(NVN_DRAIN_WRAP_RECORDED)
#undef NVN_DRAIN_WRAP_RECORDED

/**
 * @brief How a proc meets the replay worker (RELIFT_NVN_ASYNC_REPLAY), decided once from what it reads and writes.
 *  - FREE: touches only the object's own guest-side state (an address, a size, a label, a handle computed from ids, the
 *    window's own fields, a command buffer being recorded): runs on the game's thread without waiting. An event's
 *    value is read as replay has left it: the game polls it (sleeping between looks) until the replay that signals it
 *    has run, as on the console, instead of waiting for every queued item (27.8 ms a present on the presenting
 *    thread with the render thread).
 *    A texture registration is free too: it waits or queues by itself (register_texture in nvn_tex.c).
 *    Object lifetimes are free too, each with its own exact rule: a program's or sampler's finalize is queued
 *    behind the replay that may still look the object up by address (nvn_async_defer), so the game waits for
 *    nothing; their initialize waits only when an object still lives at that address (made again, or its queued
 *    free not yet run). A program's SetShaders waits only once a bind of it was recorded (no queued item names a
 *    program nothing bound). A pool's finalize drains in its handler (it returns the pages after a device idle). A texture's finalize changes nothing replay reads while registration snapshots are on.
 *    A flush of a mapped range is free too: it only tells the driver the CPU wrote the range (here: a capture take,
 *    made on the game's thread by design), and as a drain each of the ~80 a frame held the game behind the worker.
 *  - QUEUED: becomes an item of the worker, behind the items before it (submit, present, fence and wait syncs, the
 *    window acquire's wait, freeing a finalized command handle), or answers without the worker (nvnSyncWait).
 *  - DRAIN: reads what the GPU or replay wrote (counters, sync status, texels, queue finish), changes what a
 *    queued replay reads (pools, programs, textures, depth mode), or frees memory the GPU may still use: waits for
 *    the worker to be idle first. A proc with no entry is DRAIN.
 */
typedef enum { NVN_ASYNC_DRAIN = 0, NVN_ASYNC_FREE, NVN_ASYNC_QUEUED } nvn_async_class;

typedef struct nvn_async_entry {
    const char *name;
    nvn_async_class cls;
} nvn_async_entry;

#define AF(n) { #n, NVN_ASYNC_FREE }
#define AQ(n) { #n, NVN_ASYNC_QUEUED }
#define AD(n) { #n, NVN_ASYNC_DRAIN }
static const nvn_async_entry async_table[] = {
    AD(nvnBootstrapLoader),
    AF(nvnBufferFinalize), AF(nvnBufferGetAddress), AF(nvnBufferGetMemoryOffset), AF(nvnBufferGetMemoryPool),
    AF(nvnBufferGetSize), AF(nvnBufferInitialize), AF(nvnBufferFlushMappedRange), AF(nvnBufferInvalidateMappedRange),
    AF(nvnBufferMap), AF(nvnBufferSetDebugLabel),
    AD(nvnDeviceApplyDeferredFinalizes), AD(nvnDeviceFinalize), AQ(nvnDeviceFinalizeCommandHandle),
    AD(nvnDeviceCommandBufferGetHandle), AD(nvnDeviceCommandBufferSetDefaults), AD(nvnDeviceCommandBufferSetDevice),
    AD(nvnDeviceCommandBufferSetStorage), AD(nvnDeviceCommandBufferSetCommandMemorySize),
    AD(nvnDeviceCommandBufferSetComputeMemorySize),
    AF(nvnDeviceGenerateDebugDomainId), AF(nvnDeviceGetCommandHandleMemorySize),
    AF(nvnDeviceGetCurrentTimestampInNanoseconds), AF(nvnDeviceGetDepthMode), AF(nvnDeviceGetImageHandle),
    AF(nvnDeviceGetInteger), AF(nvnDeviceGetProcAddress), AF(nvnDeviceGetSeparateSamplerHandle),
    AF(nvnDeviceGetSeparateTextureHandle), AF(nvnDeviceGetTexelFetchHandle), AF(nvnDeviceGetTextureHandle),
    AF(nvnDeviceGetTimestampInNanoseconds), AF(nvnDeviceGetUniformBufferHandle), AF(nvnDeviceGetWindowOriginMode),
    AD(nvnDeviceInitialize), AF(nvnDeviceInstallDebugCallback), AF(nvnDeviceIsExternalDebuggerAttached),
    AD(nvnDeviceRegisterFastClearColor), AD(nvnDeviceRegisterFastClearColorIndex),
    AD(nvnDeviceRegisterFastClearColori), AD(nvnDeviceRegisterFastClearColoriIndex),
    AD(nvnDeviceRegisterFastClearColorui), AD(nvnDeviceRegisterFastClearColoruiIndex),
    AD(nvnDeviceRegisterFastClearDepth), AD(nvnDeviceRegisterFastClearDepthIndex),
    AD(nvnDeviceRegisterFastClearStencil), AD(nvnDeviceRegisterFastClearStencilIndex),
    AF(nvnDeviceSetAutomaticCheckpointsByDebugGroup), AF(nvnDeviceSetAutomaticCheckpointsEnable),
    AF(nvnDeviceSetAutomaticCheckpointsMask), AF(nvnDeviceSetAutomaticCheckpointsSamplingInterval),
    AF(nvnDeviceSetCheckpointCallStacksEnable), AF(nvnDeviceSetCheckpointMaxCallStacksDepth), AF(nvnDeviceSetDebugLabel),
    AD(nvnDeviceSetDepthMode), AD(nvnDeviceSetIntermediateShaderCache), AD(nvnDeviceSetWindowOriginMode),
    AD(nvnDlssNetworkBuilderGetOptimalSettings), AD(nvnDlssNetworkBuilderGetStorageSize),
    AD(nvnDlssNetworkBuilderGetTextureIDs), AD(nvnDlssNetworkBuilderSetTextureIDs), AD(nvnDlssNetworkFinalize),
    AD(nvnDlssNetworkInitialize), AD(nvnDlssNetworkResize),
    AD(nvnEventFinalize), AF(nvnEventGetMemoryOffset), AF(nvnEventGetMemoryPool), AF(nvnEventGetValue),
    AD(nvnEventInitialize), AQ(nvnEventSignal),
    AD(nvnMemoryPoolBuilderSetNativeHandleNVX), AF(nvnMemoryPoolFinalize) /* drains itself */, AF(nvnMemoryPoolFlushMappedRange),
    AF(nvnMemoryPoolGetBufferAddress), AF(nvnMemoryPoolGetFlags), AF(nvnMemoryPoolGetSize), AF(nvnMemoryPoolInitialize),
    AF(nvnMemoryPoolInvalidateMappedRange), AF(nvnMemoryPoolMap), AD(nvnMemoryPoolMapVirtual),
    AF(nvnMemoryPoolSetDebugLabel),
    AF(nvnMultisampleStateGetSampleLocations), AF(nvnMultisampleStateSetSampleLocations),
    AF(nvnProgramFinalize), AF(nvnProgramInitialize), AD(nvnProgramInitializeFromBuilder), AF(nvnProgramSetDebugLabel),
    AF(nvnProgramGetDeviceComputeMemorySize), AF(nvnProgramGetScratchBytesPerWarp), AF(nvnProgramGetSubtileSize),
    AF(nvnProgramSetSampleShading), AF(nvnProgramSetShaders), AF(nvnProgramSetShadersExt),
    AQ(nvnQueueAcquireTexture), AQ(nvnQueueFenceSync), AD(nvnQueueFinalize), AD(nvnQueueFinish), AF(nvnQueueFlush),
    AF(nvnQueueGetError), AF(nvnQueueGetTotalCommandMemoryUsed), AF(nvnQueueGetTotalComputeMemoryUsed),
    AF(nvnQueueGetTotalControlMemoryUsed), AD(nvnQueueInitialize), AQ(nvnQueuePresentTexture),
    AF(nvnQueueResetMemoryUsageCounts), AF(nvnQueueSetDebugLabel), AQ(nvnQueueSubmitCommands), AQ(nvnQueueWaitSync),
    AF(nvnSamplerFinalize), AF(nvnSamplerInitialize), AD(nvnSamplerPoolFinalize), AF(nvnSamplerPoolGetMemoryOffset),
    AF(nvnSamplerPoolGetMemoryPool), AF(nvnSamplerPoolGetSize), AD(nvnSamplerPoolInitialize),
    AF(nvnSamplerPoolRegisterSampler), AD(nvnSamplerPoolRegisterSamplerBuilder), AF(nvnSamplerPoolSetDebugLabel),
    AF(nvnSamplerSetDebugLabel),
    AD(nvnSyncCreateGLSync), AD(nvnSyncFinalize), AD(nvnSyncInitialize), AD(nvnSyncInitializeFromFencedGLSync),
    AF(nvnSyncSetDebugLabel), AQ(nvnSyncWait),
    AF(nvnTextureBuilderGetStorageAlignment), AF(nvnTextureBuilderGetStorageClass), AF(nvnTextureBuilderGetStorageSize),
    AF(nvnTextureBuilderGetViewOffset), AF(nvnTextureGetViewOffset),
    AF(nvnTextureBuilderGetZCullStorageSize), AF(nvnTextureCompare), AF(nvnTextureFinalize), AD(nvnTextureFlushTexels),
    AF(nvnTextureGetDepth), AF(nvnTextureGetDepthStencilMode), AF(nvnTextureGetFlags), AF(nvnTextureGetFormat),
    AF(nvnTextureGetHeight), AF(nvnTextureGetLevels), AF(nvnTextureGetMemoryOffset), AF(nvnTextureGetMemoryPool),
    AF(nvnTextureGetSamples), AF(nvnTextureGetSparseTileLayout), AF(nvnTextureGetStorageClass),
    AF(nvnTextureGetStorageSize), AF(nvnTextureGetStride),
    AF(nvnTextureGetSwizzle), AF(nvnTextureGetTarget), AF(nvnTextureGetTextureAddress), AF(nvnTextureGetWidth),
    AF(nvnTextureGetZCullStorageSize),
    AF(nvnTextureInitialize), AD(nvnTextureInvalidateTexels), AD(nvnTexturePoolFinalize),
    AF(nvnTexturePoolGetMemoryOffset), AF(nvnTexturePoolGetMemoryPool), AF(nvnTexturePoolGetSize),
    AD(nvnTexturePoolInitialize), AF(nvnTexturePoolRegisterImage), AF(nvnTexturePoolRegisterTexture),
    AF(nvnTexturePoolSetDebugLabel), AD(nvnTextureReadTexels), AD(nvnTextureReadTexelsStrided), AF(nvnTextureSetDebugLabel),
    AD(nvnTextureWriteTexels), AD(nvnTextureWriteTexelsStrided),
    AQ(nvnWindowAcquireTexture), AD(nvnWindowFinalize), AF(nvnWindowGetCrop), AF(nvnWindowGetNativeWindow),
    AF(nvnWindowGetNumActiveTextures), AF(nvnWindowGetNumTextures), AF(nvnWindowGetPresentInterval),
    AD(nvnWindowInitialize), AF(nvnWindowSetCrop), AF(nvnWindowSetDebugLabel), AF(nvnWindowSetNumActiveTextures),
    AF(nvnWindowSetPresentInterval),
};
#undef AF
#undef AQ
#undef AD

/** @brief The class of a proc: the command buffer's procs record into the buffer on the game's thread (FREE), the others come from the table, an unknown name is DRAIN. */
static nvn_async_class async_class_of(const char *name)
{
    if (!strncmp(name, "nvnCommandBuffer", 16))
        return NVN_ASYNC_FREE;
    /* RELIFT_NVN_EVENT_GET_FREE=1: nvnEventGetValue reads the event's word as it stands, without waiting for the
     * worker. The worker writes the word when it replays the signal, after the work before it is done on the device,
     * so the game sees the device's progress as on the console, and a game polling for it polls instead of waiting
     * for every queued submit. */
    /* RELIFT_NVN_FLUSH_FREE=1: the flushes of CPU writes (capture and stride invalidation) run without
     * waiting for the worker. Only safe where the game never writes, between a submit and the device's use, the bytes
     * that submit reads; a test until a capture at the flush keeps that exact. */
    if (!strcmp(name, "nvnMemoryPoolFlushMappedRange") || !strcmp(name, "nvnBufferFlushMappedRange")) {
        const char *e = getenv("RELIFT_NVN_FLUSH_FREE");
        if (e && *e && strcmp(e, "0"))
            return NVN_ASYNC_FREE;
    }
    if (!strcmp(name, "nvnEventGetValue")) {
        const char *e = getenv("RELIFT_NVN_EVENT_GET_FREE");
        if (e && *e && strcmp(e, "0"))
            return NVN_ASYNC_FREE;
    }
    for (size_t i = 0; i < sizeof async_table / sizeof async_table[0]; i++)
        if (!strcmp(async_table[i].name, name))
            return async_table[i].cls;
    return NVN_ASYNC_DRAIN;
}

/** @brief Whether a proc runs without draining the worker. */
static bool async_whitelisted(const char *name) { return async_class_of(name) != NVN_ASYNC_DRAIN; }


#define NVN_ENTRY(name) { #name, nvn_entry_##name, NVN_STATS_IMPL, nvn_drained_##name },
#define NVN_ENTRY_RECORDED(op, name) NVN_ENTRY(name)
#define NVN_ENTRY_ZERO(name) { #name, nvn_entry_zero, NVN_STATS_ZERO, nvn_entry_zero },
static const nvn_impl impls[] = { NVN_PROCS(NVN_ENTRY) NVN_RECORDED(NVN_ENTRY_RECORDED) NVN_ZERO_PROCS(NVN_ENTRY_ZERO) };
#undef NVN_ENTRY_ZERO
#undef NVN_ENTRY_RECORDED
#undef NVN_ENTRY
#define N_IMPLS (sizeof impls / sizeof impls[0])

/** @brief The first proc (other than the command buffer's) of the generated lists with no entry in the class table; NULL when every one has. */
const char *nvn_async_unclassified(void)
{
    for (uint32_t i = 0; i < N_IMPLS; i++) {
        const char *n = impls[i].name;
        if (!strncmp(n, "nvnCommandBuffer", 16))
            continue;
        bool found = false;
        for (size_t k = 0; k < sizeof async_table / sizeof async_table[0] && !found; k++)
            found = !strcmp(async_table[k].name, n);
        if (!found)
            return n;
    }
    return NULL;
}

#define PAR_STACK (4 * HOS_PAGE)

typedef struct nvn_registry {
    bool up;
    uint64_t base;
    uint64_t stack_top, stack_base;
    uint32_t stack_count;
    uint64_t driver_loader;
    /** @brief The SDK's NvRmGpu entry points (0 when the program has none) and the device the layer opened. */
    uint64_t gpu_lib_open, gpu_device_open, gpu_choose_kind, gpu_get_info, gpu_lib, gpu_device;
    /** @brief The sdk's NvOsLibraryLoad and NvOsLibraryGetSymbol (0 when the program has none). */
    uint64_t lib_load, lib_symbol;
    /** @brief The page of the DLSS driver callback object: its thunks, vtable and object (nvn_dlss_callbacks). */
    uint64_t cb_page;
    rl_fn_entry cb_entries[NVN_DLSS_CALLBACKS];
    rl_unit cb_unit;
    uint64_t driver_addrs[NVN_DRIVER_PROC_COUNT];
    pthread_mutex_t lock;
    uint32_t used;
    const nvn_impl *sorted[N_IMPLS];
    char *names[RL_NVN_SLOTS];
    bool recorded[RL_NVN_SLOTS];
    rl_fn_entry entries[RL_NVN_SLOTS];
    rl_unit unit;
    rl_fn slots[RL_NVN_SLOTS];
} nvn_registry;

static nvn_registry initial = {.lock = PTHREAD_MUTEX_INITIALIZER};
static nvn_registry *published = &initial;
static _Thread_local nvn_registry *pending;

static nvn_registry *registry(void)
{
    return pending ? pending : __atomic_load_n(&published, __ATOMIC_ACQUIRE);
}
#define nvn (*registry())

static void publish_bank(void *data)
{
    nvn_registry *bank = data;
    nvn_async_set_stack(bank->stack_top);
    memcpy(nvn_slot_fns, bank->slots, sizeof bank->slots);
    __atomic_store_n(&published, bank, __ATOMIC_RELEASE);
    pending = NULL;
}

static void discard_bank(void *data)
{
    nvn_registry *bank = data;
    pending = NULL;
    if (bank->stack_count)
        nvn_vm_set(bank->stack_base, (uint64_t)bank->stack_count * PAR_STACK, RL_VM_NONE, 0, RL_VM_DISCARD);
    pthread_mutex_destroy(&bank->lock);
    free(bank);
}

uint64_t nvn_miss(rl_ctx *c, const uint8_t *mem, uint32_t slot)
{
    if (slot < RL_NVN_SLOTS && nvn.recorded[slot])
        return nvn_cmd_record(c, mem, NVN_CMD_COUNT + slot);
    const char *name = slot < RL_NVN_SLOTS && nvn.names[slot] ? nvn.names[slot] : "(unnamed)";
    const char *impure = nvn_driver_index(name) >= 0 ? nvn_impure(name) : NULL;
    if (impure)
        return (uint64_t)rl_guest_fatal(c, "nvn",
                                        "%s is not implemented, and the %s driver's own code for it is not pure: it "
                                        "%s (called from 0x%llx)",
                                        name, nvn_version_name(), impure, (unsigned long long)c->x[30]);
    return (uint64_t)rl_guest_fatal(c, "nvn", "%s is not implemented for %s (called from 0x%llx)", name,
                                    nvn_version_name(), (unsigned long long)c->x[30]);
}

static int by_name(const void *a, const void *b)
{
    return strcmp((*(const nvn_impl *const *)a)->name, (*(const nvn_impl *const *)b)->name);
}

static int find_impl(const nvn_registry *bank, const char *name)
{
    uint32_t lo = 0, hi = N_IMPLS;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(bank->sorted[mid]->name, name);
        if (!c)
            return (int)mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -1;
}

/** @brief The slot of name, taking a free one for a name relift does not implement; 0 when none is left. */
static uint64_t slot_of(const char *name)
{
    int k = find_impl(registry(), name);
    if (k >= 0)
        return nvn.base + 4u * (uint64_t)k;
    uint64_t addr = 0;
    pthread_mutex_lock(&nvn.lock);
    for (uint32_t i = N_IMPLS; i < nvn.used; i++)
        if (!strcmp(nvn.names[i], name)) {
            addr = nvn.base + 4u * (uint64_t)i;
            break;
        }
    if (!addr && nvn.used < RL_NVN_SLOTS) {
        char *copy = strdup(name);
        if (copy) {
            nvn.names[nvn.used] = copy;
            nvn.recorded[nvn.used] = !strncmp(name, RECORDED_PREFIX, sizeof RECORDED_PREFIX - 1);
            addr = nvn.base + 4u * (uint64_t)nvn.used++;
        }
    }
    pthread_mutex_unlock(&nvn.lock);
    if (!addr)
        rl_log(RL_LOG_ERROR, "nvn", "no slot left for %s", name);
    return addr;
}

static uint64_t lookup_proc(const nvn_registry *bank, const char *name)
{
    if (!bank->up || !name)
        return 0;
    int k = find_impl(bank, name);
    if (k >= 0)
        nvn_stats_lookup(bank->sorted[k]->name, bank->sorted[k]->kind, (uint32_t)k);
    return k >= 0 ? bank->base + 4u * (uint64_t)k : 0;
}

uint64_t rl_nvn_proc(const char *name)
{
    const nvn_registry *bank = __atomic_load_n(&published, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return lookup_proc(bank, name);
}

const char *rl_nvn_proc_name(uint64_t addr)
{
    nvn_registry *bank = __atomic_load_n(&published, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    if (!bank->up || addr < bank->base)
        return NULL;
    uint64_t offset = addr - bank->base;
    if (offset % 4 || offset / 4 >= RL_NVN_SLOTS)
        return NULL;
    uint32_t slot = (uint32_t)(offset / 4);
    if (slot < N_IMPLS)
        return bank->sorted[slot]->name;
    pthread_mutex_lock(&bank->lock);
    const char *name = slot < bank->used ? bank->names[slot] : NULL;
    pthread_mutex_unlock(&bank->lock);
    return name;
}

int nvn_guest_call(rl_ctx *c, const uint8_t *mem, uint64_t fn, const uint64_t *args, unsigned n, uint64_t *ret)
{
    uint64_t lr = c->x[30], pc = c->pc;
    for (unsigned i = 0; i < n && i < 8; i++)
        c->x[i] = args[i];
    c->x[30] = nvn.base;
    int rc = nvn_call_guest(c, mem, fn);
    if (rc != RL_OK)
        return rc;
    c->x[30] = lr;
    c->pc = pc;
    if (ret)
        *ret = c->x[0];
    return RL_OK;
}

/** @brief The driver's own function for proc k of nvn_driver.c (0 when it has none), asking its loader once. */
static int driver_addr(rl_ctx *c, const uint8_t *mem, int k, const char *name, uint64_t *addr)
{
    uint64_t a = __atomic_load_n(&nvn.driver_addrs[k], __ATOMIC_ACQUIRE);
    if (a || !nvn.driver_loader) {
        *addr = a;
        return RL_OK;
    }
    size_t len = strlen(name) + 1;
    uint64_t sp = c->sp;
    c->sp = (sp - len) & ~15ull;
    nvn_copy(nvn_guest(mem), c->sp, name, len);
    uint64_t arg = c->sp;
    int rc = nvn_guest_call(c, mem, nvn.driver_loader, &arg, 1, &a);
    c->sp = sp;
    if (rc != RL_OK)
        return rc;
    __atomic_store_n(&nvn.driver_addrs[k], a, __ATOMIC_RELEASE);
    *addr = a;
    return RL_OK;
}

int nvn_driver_lookup(rl_ctx *c, const uint8_t *mem, const char *name, uint64_t *addr)
{
    *addr = 0;
    if (!nvn.driver_loader)
        return RL_OK;
    size_t len = strlen(name) + 1;
    uint64_t sp = c->sp;
    c->sp = (sp - len) & ~15ull;
    nvn_copy(nvn_guest(mem), c->sp, name, len);
    uint64_t arg = c->sp;
    int rc = nvn_guest_call(c, mem, nvn.driver_loader, &arg, 1, addr);
    c->sp = sp;
    return rc;
}

/**
 * @brief The guest address the game gets for name: the driver's own function for a kept proc, else a slot. A name
 * relift does not implement and the game's driver does not know (its loader, nvnBootstrapLoaderInternal, answers 0)
 * is 0: that loader is the console's own code, so its answer is the console's. Games ask for names no NVN driver
 * has (CUDA interop, the movie decoder's NvRm syncs). A name the driver knows but relift does not serve gets a slot that stops when called.
 */
static int proc_addr(rl_ctx *c, const uint8_t *mem, const char *name, uint64_t *addr)
{
    *addr = 0;
    if (!name)
        return RL_OK;
    int k = nvn_driver_index(name);
    if (k >= 0 && !nvn_impure(name) && !(nvn_generation() == 1 && nvn_driver_reads_texture(name))) {
        int rc = driver_addr(c, mem, k, name, addr);
        if (rc == RL_OK && *addr)
            nvn_stats_lookup(name, NVN_STATS_DRIVER, UINT32_MAX);
        if (rc != RL_OK || *addr)
            return rc;
    }
    if (k < 0 && find_impl(registry(), name) < 0 && nvn.driver_loader) {
        int rc = nvn_driver_lookup(c, mem, name, addr);
        if (rc != RL_OK || !*addr) {
            if (rc == RL_OK)
                rl_log(RL_LOG_INFO, "nvn", "%s is not a proc of the game's driver: its address is NULL, as the "
                       "console's loader answers", name);
            return rc;
        }
        *addr = 0;
    }
    *addr = slot_of(name);
    if (*addr && nvn_stats_on()) {
        uint32_t slot = (uint32_t)((*addr - nvn.base) / 4u);
        nvn_stats_kind kind = slot < N_IMPLS ? nvn.sorted[slot]->kind
                              : nvn.recorded[slot] ? NVN_STATS_RECORDED
                                                   : NVN_STATS_MISSING;
        nvn_stats_lookup(slot < N_IMPLS ? nvn.sorted[slot]->name : nvn.names[slot], kind, slot);
    }
    return RL_OK;
}

/**
 * @brief What nvn_driver_index and nvn_impure answer for one name, kept by the name's address: callers pass string
 * literals, so a replayed getter finds its proc without string compares. Entries are made once and never change.
 */
typedef struct proc_memo {
    const char *name;
    const void *driver;
    int k;
    const char *impure;
} proc_memo;

/** @brief Open-addressed table of proc_memo, filled by compare-and-swap; a full table leaves names unremembered. */
static proc_memo *proc_memos[512];

static void proc_lookup(const char *name, int *k, const char **impure)
{
    const void *drv = nvn_driver_record();
    uint32_t h = (uint32_t)(((uintptr_t)name >> 3) * 0x9E3779B1u) % 512u;
    for (uint32_t i = 0; i < 16; i++) {
        proc_memo **slot = &proc_memos[(h + i) % 512u];
        proc_memo *m = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        if (m && m->name == name && m->driver == drv) {
            *k = m->k;
            *impure = m->impure;
            return;
        }
        if (m)
            continue;
        *k = nvn_driver_index(name);
        *impure = nvn_impure(name);
        proc_memo *fresh = malloc(sizeof *fresh);
        if (!fresh)
            return;
        *fresh = (proc_memo){ name, drv, *k, *impure };
        proc_memo *none = NULL;
        if (!__atomic_compare_exchange_n(slot, &none, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            free(fresh);
        return;
    }
    *k = nvn_driver_index(name);
    *impure = nvn_impure(name);
}

bool nvn_driver_call_ready(const char *name)
{
    int k;
    const char *impure;
    proc_lookup(name, &k, &impure);
    return !impure && (k < 0 || __atomic_load_n(&nvn.driver_addrs[k], __ATOMIC_ACQUIRE) != 0 || !nvn.driver_loader);
}

int nvn_driver_call(rl_ctx *c, const uint8_t *mem, const char *name, const uint64_t *args, unsigned n, uint64_t *ret)
{
    int k;
    const char *impure;
    proc_lookup(name, &k, &impure);
    if (impure)
        return rl_guest_fatal(c, "nvn", "the %s driver's own %s is not pure: it %s", nvn_version_name(), name, impure);
    uint64_t a = 0;
    int rc = k >= 0 ? driver_addr(c, mem, k, name, &a) : RL_OK;
    if (rc != RL_OK)
        return rc;
    if (!a)
        return rl_guest_fatal(c, "nvn", "the driver has no %s", name);
    return nvn_guest_call(c, mem, a, args, n, ret);
}

int nvn_gpu_open(rl_ctx *c, const uint8_t *mem)
{
    pthread_mutex_lock(&nvn.lock);
    bool done = nvn.gpu_device != 0;
    pthread_mutex_unlock(&nvn.lock);
    if (done)
        return RL_OK;
    if (!nvn.gpu_lib_open || !nvn.gpu_device_open)
        return rl_guest_fatal(c, "nvn", "the program has no NvRmGpuLibOpen or NvRmGpuDeviceOpen");
    uint64_t zero = 0, lib = 0;
    int rc = nvn_guest_call(c, mem, nvn.gpu_lib_open, &zero, 1, &lib);
    if (rc != RL_OK)
        return rc;
    if (!lib)
        return rl_guest_fatal(c, "nvn", "NvRmGpuLibOpen failed");
    uint64_t sp = c->sp;
    c->sp = (sp - 32) & ~15ull;
    uint64_t attr = c->sp, out = c->sp + 16;
    nvn_fill(nvn_guest(mem), c->sp, 0, 32);
    uint64_t args[4] = { lib, 0xffffffffull, attr, out }, err = 0;
    rc = nvn_guest_call(c, mem, nvn.gpu_device_open, args, 4, &err);
    uint64_t dev = rl_ld64(mem, out);
    c->sp = sp;
    if (rc != RL_OK)
        return rc;
    if ((uint32_t)err || !dev)
        return rl_guest_fatal(c, "nvn", "NvRmGpuDeviceOpen failed: NvError 0x%x", (unsigned)err);
    pthread_mutex_lock(&nvn.lock);
    nvn.gpu_lib = lib;
    nvn.gpu_device = dev;
    pthread_mutex_unlock(&nvn.lock);
    rl_log(RL_LOG_INFO, "nvn", "NvRmGpuDevice 0x%llx open (library 0x%llx)", (unsigned long long)dev,
           (unsigned long long)lib);
    return RL_OK;
}

int nvn_gpu_info_u32(rl_ctx *c, const uint8_t *mem, int64_t off, uint32_t *out)
{
    int rc = nvn_gpu_open(c, mem);
    if (rc != RL_OK)
        return rc;
    if (!nvn.gpu_get_info)
        return rl_guest_fatal(c, "nvn", "the program has no NvRmGpuDeviceGetInfo");
    uint64_t dev = nvn_gpu_device(), info = 0;
    rc = nvn_guest_call(c, mem, nvn.gpu_get_info, &dev, 1, &info);
    if (rc != RL_OK)
        return rc;
    if (!info)
        return rl_guest_fatal(c, "nvn", "NvRmGpuDeviceGetInfo returned no information");
    *out = rl_ld32(mem, info + (uint64_t)off);
    return RL_OK;
}

uint64_t nvn_gpu_device(void)
{
    pthread_mutex_lock(&nvn.lock);
    uint64_t d = nvn.gpu_device;
    pthread_mutex_unlock(&nvn.lock);
    return d;
}

int nvn_proc_call(rl_ctx *c, const uint8_t *mem, const char *name, const uint64_t *args, unsigned n, uint64_t *ret)
{
    uint64_t a = 0;
    int rc = proc_addr(c, mem, name, &a);
    if (rc != RL_OK)
        return rc;
    return nvn_guest_call(c, mem, a, args, n, ret);
}

int nvn_os_library_symbol(rl_ctx *c, const uint8_t *mem, const char *lib, const char *sym, uint64_t *addr)
{
    *addr = 0;
    if (!nvn.lib_load || !nvn.lib_symbol)
        return rl_guest_fatal(c, "nvn", "the program has no NvOsLibraryLoad or NvOsLibraryGetSymbol");
    size_t nl = strlen(lib) + 1, ns = strlen(sym) + 1;
    uint64_t sp = c->sp, base = (sp - 16 - ((nl + ns + 15) & ~15ull)) & ~15ull, err = 0;
    uint64_t lib_at = base + 16, sym_at = lib_at + nl;
    nvn_fill(nvn_guest(mem), base, 0, 16);
    nvn_copy(nvn_guest(mem), lib_at, lib, nl);
    nvn_copy(nvn_guest(mem), sym_at, sym, ns);
    c->sp = base;
    uint64_t a[2] = { lib_at, base };
    int rc = nvn_guest_call(c, mem, nvn.lib_load, a, 2, &err);
    uint64_t handle = rl_ld64(mem, base);
    if (rc == RL_OK && !(uint32_t)err && handle) {
        uint64_t b[2] = { handle, sym_at };
        rc = nvn_guest_call(c, mem, nvn.lib_symbol, b, 2, addr);
    }
    c->sp = sp;
    return rc;
}

uint64_t nvn_dlss_callbacks(const uint8_t *mem)
{
    if (!nvn.cb_page)
        return 0;
    uint64_t vt = nvn.cb_page + NVN_DLSS_CB_VTABLE, obj = nvn.cb_page + NVN_DLSS_CB_OBJECT;
    for (uint32_t i = 0; i < NVN_DLSS_CALLBACKS; i++)
        nvn_st64(nvn_guest(mem), vt + 8u * i, nvn.cb_page + 4u * i);
    nvn_st64(nvn_guest(mem), obj, vt);
    return obj;
}

/** @brief nvnBootstrapLoader(const char *name): the address of any proc, as nvnDeviceGetProcAddress gives it. */
uint64_t nvnh_nvnBootstrapLoader(rl_ctx *c, const uint8_t *mem)
{
    const char *name = nvn_str(mem, c->x[0], NVN_NAME_MAX);
    uint64_t a;
    int rc = proc_addr(c, mem, name, &a);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = a;
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "nvnBootstrapLoader(%s) = 0x%llx", name ? name : "(null)", (unsigned long long)c->x[0]);
    return nvn_ret(c);
}

/** @brief nvnDeviceGetProcAddress(const NVNdevice *device, const char *name): the same for every device. */
uint64_t nvnh_nvnDeviceGetProcAddress(rl_ctx *c, const uint8_t *mem)
{
    uint64_t a;
    int rc = proc_addr(c, mem, nvn_str(mem, c->x[1], NVN_NAME_MAX), &a);
    if (rc != RL_OK)
        return (uint64_t)rc;
    c->x[0] = a;
    return nvn_ret(c);
}

uint32_t nvn_par_stacks(void) { return nvn.stack_count; }

void nvn_par_stack_block(uint64_t *lo, uint64_t *hi)
{
    *lo = nvn.stack_base;
    *hi = nvn.stack_base + (uint64_t)nvn.stack_count * PAR_STACK;
}

bool nvn_par_ctx_init(rl_ctx *out, const rl_ctx *from, uint32_t i)
{
    if (i >= nvn.stack_count)
        return false;
    *out = *from;
    out->sp = nvn.stack_base + (uint64_t)(i + 1) * PAR_STACK - 64;
    return true;
}

static int stage_bank(rl_startup *tx, uint64_t *code_free)
{
    nvn_registry *bank = calloc(1, sizeof *bank);
    if (!bank || pthread_mutex_init(&bank->lock, NULL) != 0) {
        free(bank);
        return -1;
    }
    if (rl_startup_defer(tx, publish_bank, discard_bank, bank) != 0) {
        discard_bank(bank);
        return -1;
    }
    pending = bank;
    nvn_start_driver(NVN_CFG_NATIVE_ORIGIN);
    uint64_t bytes = (4u * RL_NVN_SLOTS + HOS_PAGE - 1) & ~(HOS_PAGE - 1);
    if (!NVN_VM_NATIVE_EXEC && rl_hos_reserve_at(*code_free, bytes) != KR_SUCCESS) {
        rl_log(RL_LOG_ERROR, "nvn", "no guest address space for the NVN layer");
        return -1;
    }
    if (NVN_VM_NATIVE_EXEC) {
        nvn.base = rl_switch_native_bank(code_free, nvn.entries, RL_NVN_SLOTS);
        if (!nvn.base)
            return -1;
    } else {
        nvn.base = *code_free;
        *code_free += bytes;
    }
    for (uint32_t i = 0; i < N_IMPLS; i++)
        nvn.sorted[i] = &impls[i];
    qsort(nvn.sorted, N_IMPLS, sizeof nvn.sorted[0], by_name);
    bool count = nvn_stats_on();
    bool async = nvn_async_enabled() || nvn_drain_stats_on() || nvn_render_thread_configured();
    for (uint32_t i = 0; i < RL_NVN_SLOTS; i++) {
        nvn.slots[i] = i < N_IMPLS ? (async && !async_whitelisted(nvn.sorted[i]->name) ? nvn.sorted[i]->drained : nvn.sorted[i]->fn)
                                  : nvn_misses[i];
        nvn.entries[i] = (rl_fn_entry){ nvn.base + 4u * (uint64_t)i, 4, RL_FN_OVERRIDE, count ? nvn_counts[i] : nvn.slots[i] };
    }
    nvn.used = N_IMPLS;
    nvn.unit = (rl_unit){
        .abi_version = RL_ABI_VERSION,
        .ctx_size = sizeof(rl_ctx),
        .fn_count = RL_NVN_SLOTS,
        .fns = nvn.entries,
        .name = "nvn",
        .flags = RL_UNIT_HOST,
    };
    const rl_unit *u = &nvn.unit;
    if (rl_startup_units(tx, &u, 1) != 0)
        return -1;
    if (rl_hos_reserve_at(*code_free, HOS_PAGE) != KR_SUCCESS) {
        rl_log(RL_LOG_ERROR, "nvn", "no guest address space for the DLSS driver callbacks");
        return -1;
    }
    nvn.cb_page = *code_free;
    *code_free += HOS_PAGE;
    /* The vtable and the object past the thunks are guest data the library reads. */
    if (rl_hos_reserved_set(nvn.cb_page, HOS_PAGE, RL_VM_RW, RL_VM_FRESH) != 0) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot map the DLSS driver callback page");
        return -1;
    }
    for (uint32_t i = 0; i < NVN_DLSS_CALLBACKS; i++)
        nvn.cb_entries[i] = (rl_fn_entry){ nvn.cb_page + 4u * i, 4, RL_FN_OVERRIDE, nvn_dlss_callback(i) };
    nvn.cb_unit = (rl_unit){
        .abi_version = RL_ABI_VERSION,
        .ctx_size = sizeof(rl_ctx),
        .fn_count = NVN_DLSS_CALLBACKS,
        .fns = nvn.cb_entries,
        .name = "nvn-dlss-callbacks",
        .flags = RL_UNIT_HOST,
    };
    if (nvn_async_enabled() || nvn_render_thread_configured()) {
        uint64_t sbytes = 4 * HOS_PAGE;
        if (rl_hos_reserve_at(*code_free, sbytes) != KR_SUCCESS ||
            rl_hos_reserved_set(*code_free, sbytes, RL_VM_RW, RL_VM_FRESH) != 0) {
            rl_log(RL_LOG_ERROR, "nvn", "no guest address space for the replay worker's stack");
            return -1;
        }
        bank->stack_top = *code_free + sbytes - 64;
        *code_free += sbytes;
    }
    /* The guest stacks of the threads that prepare replay ranges (getter misses run guest code on them): one per host
     * thread, the most workers the host can run, reserved whether or not the replay starts any, so the code region the
     * game sees is the same with any number of workers; in the code region, which the game's allocators never hand
     * out. */
    rl_hw hw;
    uint32_t nstacks = rl_hwprofile_get(&hw) && hw.threads ? hw.threads : 1;
    uint64_t sbytes = (uint64_t)nstacks * PAR_STACK;
    /* At the code region's top, not at code_free: what the loader places after the hooks (native banks, the modules'
     * replaced exports) stays where it was. */
    uint64_t at;
    if (rl_hos_reserve_code_top(*code_free, sbytes, &at) != KR_SUCCESS)
        return -1;
    bank->stack_base = at;
    bank->stack_count = nstacks;
    if (rl_hos_reserved_set(at, sbytes, RL_VM_RW, RL_VM_FRESH) != 0) {
        rl_log(RL_LOG_ERROR, "nvn", "no guest address space for the replay workers' stacks");
        return -1;
    }
    const rl_unit *cu = &nvn.cb_unit;
    if (rl_startup_units(tx, &cu, 1) != 0)
        return -1;
    nvn.up = true;
    rl_log(RL_LOG_INFO, "nvn", "NVN layer up for %s: %u procs implemented, thunks at 0x%llx", nvn_version_name(),
           (unsigned)N_IMPLS, (unsigned long long)nvn.base);
    return 0;
}

static int hook_start(void *user, uint64_t *code_free)
{
    (void)user;
    rl_startup *tx = rl_startup_current();
    if (tx)
        return stage_bank(tx, code_free);
    tx = rl_startup_begin();
    if (!tx || stage_bank(tx, code_free) != 0) {
        rl_startup_abort(tx);
        return -1;
    }
    return rl_startup_commit(tx);
}

static uint64_t hook_import(void *user, const char *symbol)
{
    (void)user;
    return lookup_proc(registry(), symbol);
}

static rl_fn hook_replace(void *user, const char *symbol)
{
    (void)user;
    if (!nvn.up)
        return NULL;
    if (!strcmp(symbol, "nvnBootstrapLoader"))
        return nvn_entry_nvnBootstrapLoader;
    if (!strcmp(symbol, "NvRmGpuMappingModify"))
        return nvn_entry_NvRmGpuMappingModify;
    return !strcmp(symbol, "NvRmMemHandleAllocNativeImage") ? nvn_entry_NvRmMemHandleAllocNativeImage : NULL;
}

static void hook_defined(void *user, const char *symbol, uint64_t addr)
{
    (void)user;
    if (!strcmp(symbol, "nvnBootstrapLoaderInternal"))
        nvn.driver_loader = addr;
    else if (!strcmp(symbol, "NvRmGpuLibOpen"))
        nvn.gpu_lib_open = addr;
    else if (!strcmp(symbol, "NvRmGpuDeviceOpen"))
        nvn.gpu_device_open = addr;
    else if (!strcmp(symbol, "NvRmGpuDeviceChooseKind"))
        nvn.gpu_choose_kind = addr;
    else if (!strcmp(symbol, "NvRmGpuDeviceGetInfo"))
        nvn.gpu_get_info = addr;
    else if (!strcmp(symbol, "NvOsLibraryLoad"))
        nvn.lib_load = addr;
    else if (!strcmp(symbol, "NvOsLibraryGetSymbol"))
        nvn.lib_symbol = addr;
}

static int hook_wants(void *user, const char *symbol)
{
    (void)user;
    return !strcmp(symbol, "nvnBootstrapLoader");
}

static const rl_switch_hook g_hook = {
    .name = "nvn",
    .start = hook_start,
    .import = hook_import,
    .replace = hook_replace,
    .defined = hook_defined,
    .wants = hook_wants,
    .consoles = 1u << RL_CONSOLE_SWITCH | 1u << RL_CONSOLE_SWITCH2,
};

const rl_switch_hook *rl_nvn_switch_hook(void) { return &g_hook; }

__attribute__((constructor)) static void register_hook(void) { (void)rl_switch_register_auto_hook(&g_hook); }

const char *nvn_slot_name(uint32_t slot)
{
    if (slot >= RL_NVN_SLOTS)
        return NULL;
    pthread_mutex_lock(&nvn.lock);
    const char *n = slot < nvn.used ? nvn.names[slot] : NULL;
    pthread_mutex_unlock(&nvn.lock);
    return n;
}