/**
 * @file nvn_priv.h
 * @brief Shared parts of the NVN2 layer: the procs it implements and the
 * helpers they read their arguments with.
 */
#ifndef RELIFT_SWITCH_NVN_PRIV_H
#define RELIFT_SWITCH_NVN_PRIV_H

#include "nvn_vm.h"
#include "nvn.h"
#include "nvn_stats.h"
#include <relift/prompts.h>

/** @brief Writes a changed button family into loaded texture pools. */
rl_prompts_write_fn nvn_prompts_write;

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef uint64_t nvn_proc_fn(rl_ctx *c, const uint8_t *mem);

#ifdef NVN_SPEC_CHECK
/* Test-only. Hash object representations (also pointed-to arrays, not just
 * their addresses). Exclude synchronization primitives: acquiring a lock
 * need not restore the representation of an unlocked mutex. */
static inline uint64_t nvn_spec_hash(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n) {
        uint64_t word = 0;
        size_t chunk = n < sizeof word ? n : sizeof word;
        memcpy(&word, b, chunk);
        h = (h ^ word) * UINT64_C(1099511628211);
        b += chunk;
        n -= chunk;
    }
    return h;
}
#define SNAP(x) h = nvn_spec_hash(h, &(x), sizeof(x))
#define SNAP_ARRAY(x, n) do { if (x) h = nvn_spec_hash(h, x, sizeof *(x) * (size_t)(n)); } while (0)
uint64_t nvn_spec_pools(void);
uint64_t nvn_spec_descriptors(void);
uint64_t nvn_spec_texsets(void);
uint64_t nvn_spec_registry(void);
uint64_t nvn_spec_stats(void);
uint64_t nvn_spec_counters(void);
uint64_t nvn_spec_recording(void);
uint64_t nvn_spec_programs(void);
uint64_t nvn_spec_motion(void);
uint64_t nvn_spec_mirror(void);
uint64_t nvn_spec_draw(void);
#define NVN_TEST_JOINS(n) ((n) * 0u)
#else
#define NVN_TEST_JOINS(n) (n)
#endif

/** @brief A range owns its effects until the owner adopts its recording context.
 * Only store values here, never borrowed command, stack, or guest pointers. A
 * counter must have static duration. NVN_REJECT reasons are string literals. */
typedef struct nvn_effect {
    enum { NVN_REJECT, NVN_POOL_BIND, NVN_POOL_STORE, NVN_TEXTURES_RECORDED, NVN_STAT_CMD, NVN_STAT_CALL,
           NVN_PROGRAM_RAN, NVN_COUNT, NVN_STAT_NOTE, NVN_IMAGE_WRITE, NVN_IMAGE_RECT } kind;
    union {
        const char *why;
        const char *program; /* process-lifetime module key */
        uint64_t gpu;
        struct { uint64_t generation; uint32_t slot; } binding;
        struct { uint32_t op, event; } stat;
        struct { uint64_t *counter, delta; } count;
        struct { void *image; uint32_t level, layer, layers; int32_t x, y; uint32_t width, height; } image_write;
    };
} nvn_effect;

/** @brief True means stop here: the worker journaled the operation or refused the range. */
bool nvn_vk_range_worker(void);
bool nvn_spec_guard(nvn_effect effect);
void nvn_stats_prepare(nvn_effect *e);
#define NVN_OWNER(what) nvn_spec_guard((nvn_effect){ .kind = NVN_REJECT, .why = (what) })

/* Core logging can initialize configuration, append to the debug ring and
 * call a host callback. Let serial replay emit the diagnostic instead. */
#define NVN_OWNER_LOG(...) do { if (!NVN_OWNER("log diagnostic")) rl_log(__VA_ARGS__); } while (0)

static inline uint64_t nvn_stat_add(uint64_t *counter, uint64_t delta)
{
    if (nvn_spec_guard((nvn_effect){ .kind = NVN_COUNT, .count = { counter, delta } }))
        return UINT64_MAX; /* never emit a first-occurrence diagnostic speculatively */
    return __atomic_fetch_add(counter, delta, __ATOMIC_RELAXED);
}

/** @brief The procs the layer implements, one X(name) each; nvnh_<name> is the host function. */
#define NVN_PROCS(X)                                                                                                   \
    X(nvnDeviceInstallDebugCallback)                                                                                   \
    X(nvnDeviceSetDebugLabel)                                                                                          \
    X(nvnBufferSetDebugLabel)                                                                                          \
    X(nvnMemoryPoolSetDebugLabel)                                                                                      \
    X(nvnQueueSetDebugLabel)                                                                                           \
    X(nvnSamplerPoolSetDebugLabel)                                                                                     \
    X(nvnSamplerSetDebugLabel)                                                                                         \
    X(nvnSyncSetDebugLabel)                                                                                            \
    X(nvnTexturePoolSetDebugLabel)                                                                                     \
    X(nvnTextureSetDebugLabel)                                                                                         \
    X(nvnWindowSetDebugLabel)                                                                                          \
    X(nvnCommandBufferSetDebugLabel)                                                                                   \
    X(nvnCommandBufferInsertDebugMarker)                                                                               \
    X(nvnCommandBufferPushDebugGroup)                                                                                  \
    X(nvnCommandBufferPopDebugGroup)                                                                                   \
    X(nvnCommandBufferInsertDebugMarkerDynamic)                                                                        \
    X(nvnCommandBufferInsertDebugMarkerStatic)                                                                         \
    X(nvnCommandBufferPushDebugGroupDynamic)                                                                           \
    X(nvnCommandBufferPushDebugGroupStatic)                                                                            \
    X(nvnCommandBufferPopDebugGroupId)                                                                                 \
    X(nvnCommandBufferPushDebugGroupCompute)                                                                           \
    X(nvnCommandBufferPushDebugGroupGraphics)                                                                          \
    X(nvnCommandBufferPopDebugGroupCompute)                                                                            \
    X(nvnCommandBufferPopDebugGroupGraphics)                                                                           \
    X(nvnCommandBufferInsertDebugMarkerGraphics) \
    X(nvnCommandBufferInsertDebugMarkerCompute) \
    X(nvnBootstrapLoader)                                                                                              \
    X(nvnDeviceGetProcAddress)                                                                                         \
    NVN_DEVICE_PROCS(X)                                                                                                \
    NVN_CMDBUF_PROCS(X)                                                                                                \
    NVN_TEXTURE_PROCS(X)                                                                                               \
    NVN_DLSS_PROCS(X)                                                                                                  \
    X(nvnWindowInitialize)                                                                                             \
    X(nvnWindowFinalize)                                                                                               \
    X(nvnWindowAcquireTexture)                                                                                         \
    X(nvnQueueAcquireTexture)                                                                                          \
    X(nvnWindowSetPresentInterval)                                                                                     \
    X(nvnWindowGetPresentInterval)                                                                                     \
    X(nvnWindowGetNativeWindow)                                                                                        \
    X(nvnWindowSetCrop)                                                                                                \
    X(nvnWindowGetCrop)                                                                                                \
    X(nvnTextureWriteTexels)                                                                                           \
    X(nvnTextureWriteTexelsStrided)                                                                                    \
    X(nvnTextureReadTexels)                                                                                            \
    X(nvnTextureReadTexelsStrided)                                                                                      \
    X(nvnTextureFlushTexels)                                                                                           \
    X(nvnTextureInvalidateTexels)                                                                                      \
    X(nvnQueuePresentTexture)                                                                                          \
    X(nvnProgramInitialize)                                                                                            \
    X(nvnProgramFinalize)                                                                                              \
    X(nvnProgramInitializeFromBuilder)                                                                                 \
    X(nvnProgramGetDeviceComputeMemorySize)                                                                            \
    X(nvnProgramGetScratchBytesPerWarp)                                                                                 \
    X(nvnProgramGetSubtileSize)                                                                                         \
    X(nvnProgramSetShaders)                                                                                            \
    X(nvnProgramSetShadersExt)                                                                                         \
    X(nvnProgramSetDebugLabel)                                                                                         \
    X(nvnProgramSetSampleShading)                                                                                      \
    X(nvnMultisampleStateGetSampleLocations)                                                                           \
    X(nvnMultisampleStateSetSampleLocations)                                                                           \
    X(nvnDeviceGetSeparateTextureHandle)                                                                               \
    X(nvnDeviceGetSeparateSamplerHandle)                                                                               \
    X(nvnDeviceGetTexelFetchHandle)                                                                                    \
    X(nvnDeviceGetUniformBufferHandle)                                                                                 \
    X(nvnDeviceGetCommandHandleMemorySize)                                                                             \
    X(nvnDeviceFinalizeCommandHandle)                                                                                  \
    X(nvnDeviceGetCurrentTimestampInNanoseconds)                                                                       \
    X(nvnDeviceGetTimestampInNanoseconds)                                                                              \
    X(nvnEventInitialize)                                                                                              \
    X(nvnEventFinalize)                                                                                                \
    X(nvnEventGetValue)                                                                                                \
    X(nvnEventSignal)                                                                                                  \
    X(nvnEventGetMemoryPool)                                                                                           \
    X(nvnEventGetMemoryOffset)                                                                                         \
    X(nvnTextureGetTextureAddress)                                                                                     \
    X(nvnWindowGetNumTextures)                                                                                         \
    X(nvnWindowGetNumActiveTextures)                                                                                   \
    X(nvnWindowSetNumActiveTextures)                                                                                   \
    X(nvnDeviceRegisterFastClearColor)                                                                                 \
    X(nvnDeviceRegisterFastClearColorIndex)                                                                            \
    X(nvnDeviceRegisterFastClearColori)                                                                                \
    X(nvnDeviceRegisterFastClearColoriIndex)                                                                           \
    X(nvnDeviceRegisterFastClearColorui)                                                                               \
    X(nvnDeviceRegisterFastClearColoruiIndex)                                                                          \
    X(nvnDeviceRegisterFastClearDepth)                                                                                 \
    X(nvnDeviceRegisterFastClearDepthIndex)                                                                            \
    X(nvnDeviceRegisterFastClearStencil)                                                                               \
    X(nvnDeviceRegisterFastClearStencilIndex)                                                                          \
    X(nvnCommandBufferSetStencilCullCriteria)                                                                          \
    X(nvnCommandBufferOverrideSubtileSize)                                                                             \
    X(nvnCommandBufferDiscardColor)                                                                                    \
    X(nvnCommandBufferDiscardDepthStencil)

/** @brief Procs that do nothing relift needs and return 0 (nvn_zero). */
#define NVN_ZERO_PROCS(X)                                                                                              \
    X(nvnQueueGetError)                                                                                                \
    X(nvnQueueGetTotalCommandMemoryUsed)                                                                               \
    X(nvnQueueGetTotalComputeMemoryUsed)                                                                               \
    X(nvnQueueGetTotalControlMemoryUsed)                                                                               \
    X(nvnQueueResetMemoryUsageCounts)                                                                                  \
    X(nvnDeviceIsExternalDebuggerAttached)                                                                             \
    X(nvnDeviceSetIntermediateShaderCache)                                                                             \
    X(nvnDeviceSetAutomaticCheckpointsByDebugGroup)                                                                    \
    X(nvnDeviceSetAutomaticCheckpointsEnable)                                                                          \
    X(nvnDeviceSetAutomaticCheckpointsMask)                                                                            \
    X(nvnDeviceSetAutomaticCheckpointsSamplingInterval)                                                                \
    X(nvnDeviceSetCheckpointCallStacksEnable)                                                                          \
    X(nvnDeviceSetCheckpointMaxCallStacksDepth)                                                                        \
    X(nvnDeviceApplyDeferredFinalizes)

/** @brief Remove callbacks before the guest reuses a device address. */
void nvn_debug_forget(uint64_t device);
/** @brief Report an API error synchronously on the calling guest thread. */
int nvn_debug_error(rl_ctx *c, const uint8_t *mem, uint64_t device, unsigned id, const char *message);

/** @brief Returns 0 from a proc of NVN_ZERO_PROCS. */
uint64_t nvn_zero(rl_ctx *c, const uint8_t *mem);

/** @brief Drops the table's hold of the command set of handle (its memory goes with the last run replaying it); any other value does nothing. */
void nvn_cmdset_free(uint64_t handle);
/** @brief The command sets held: how many, their commands and their bytes (the diagnostic snapshot). */
void nvn_cmdsets_held(uint32_t *sets, uint64_t *cmds, uint64_t *bytes);

/** @brief Marks the sync at guest address sync signaled; 0 does nothing. */
void nvn_sync_signal(uint64_t sync);
/** @brief Signals sync as done once the host device finished batch seq. */
void nvn_sync_signal_at(uint64_t sync, uint64_t seq);
/** @brief sync was fenced behind work not replayed yet: it is unsignaled until that work finishes. */
void nvn_sync_fenced(uint64_t sync);
/** @brief Counts a fence of the sync queued for (+1) or run by (-1) the replay worker. */
void nvn_sync_queue_mark(uint64_t sync, int delta);
/** @brief Begin or end the CPU-visible wait for an acquired texture. */
/** @brief Whether a fence of the sync waits in the replay worker's queue. */
bool nvn_sync_has_queued(uint64_t sync);
/** @brief Whether sync is signaled (true for an address that names no sync, which nothing can wait on). */
bool nvn_sync_is_signaled(uint64_t sync);
/**
 * @brief nvnQueueFenceSync and nvnQueueWaitSync on the replay: a fence behind runs of the queue still waiting is
 * queued as a run of its own and signals once they finished; a wait on a sync not yet signaled holds the queue's
 * later submits until it is. Returns RL_OK or a stop.
 */
int nvn_vk_queue_sync(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t sync, bool wait);
void nvn_vk_zcull_queue_reset(uint64_t queue);
/** @brief Batches submitted to the host device so far, and the count of them known finished (nvn_vk.c). */
uint64_t nvn_vk_submitted(void);
uint64_t nvn_vk_finished(void);
/** @brief Tests only: submits one empty batch on the host device and returns its sequence number (0 with no device). */
uint64_t nvn_vk_test_submit_batch(void);
void nvn_vk_test_fail_submit(uint32_t n);
enum { NVN_MOVE_KEPT_RELEASE = -1 };
void nvn_untile_note_page_change(uint64_t guest, uint64_t size, int content);
const char *nvn_vk_lost_text(void);
/**
 * @brief Whether nvnSyncWait may wait for the device alone: the sync's sequence number seq
 * names batches already handed to the device (at most submitted). Then the wait is for the device through those
 * batches, not for the render thread to run the jobs posted before it (a later frame's submits), which cannot change
 * what the sync waits for and which the console's wait does not wait for. A sync a queued job is still to fence never
 * gets here: nvnSyncWait first drains the render thread's queue for it.
 */
bool nvn_sync_wait_direct(uint64_t seq, uint64_t submitted);
/**
 * @brief Checks that a submit runs while the caller goes on: a long batch that ends by writing a buffer is submitted
 * with nvn_vk_submit, which must return before the device finished it, and after nvn_vk_settle the CPU must read
 * what the batch wrote. 0 when both hold, the failing step's number otherwise, -1 with no device.
 */
int nvn_vk_async_check(void);
/** @brief Whether a chunked submit (RELIFT_NVN_CHUNK_MS) is due: the batch recorded for at least limit_ns (above 0) with no render pass and no compute set open, and the device has no submitted work left to run (device_busy false). */
bool nvn_vk_chunk_due(int64_t age_ns, bool pass_open, bool compute_open, int64_t limit_ns, bool device_busy);
/** @brief Checks that two chunks of one command set, each submitted as its own batch, run in order: the second reads what the first wrote, and each takes one timeline value. 0 when they do, -1 with no device. */
int nvn_vk_chunk_check(void);
bool nvn_vk_mesh_native(void);
void nvn_vk_test_driver(uint32_t driver, uint32_t version, const char *info);
bool nvn_vk_tile_chunk(bool turnip_kgsl, uint32_t colors, bool depth, uint32_t draws);
/** @brief Checks that a chunk is not handed over while a submitted batch is held unrun, and is once it ran, with the done words made from a pooled buffer that held other bytes; 0 when so, -1 with no device. */
int nvn_vk_chunk_idle_check(void);
/** @brief RELIFT_NVN_LOCK_POLL: a fence wait inside a pump lets go of the lock, another thread takes it meanwhile, and the bytes match the locked path; 0 when it holds. */
int nvn_vk_lock_poll_check(void);
int nvn_vk_lock_poll_try(void);
void nvn_vk_lock_poll_force(int on);
void nvn_vk_lock_poll_counts(uint64_t *drops, uint64_t *deferred);
/**
 * @brief Checks that a read of guest bytes the open batch writes (a noted write range) submits that batch and waits
 * for it, and that a read beside the range leaves it open. 0 when both hold.
 */
int nvn_vk_open_write_check(void);
/**
 * @brief Checks RELIFT_NVN_READ_PAST_READBACK: behind a batch that may write anywhere and deferred its mirror readback,
 * a read of guest bytes at other (in no mirror) waits through that batch only and leaves the recording batch open and
 * the readback deferred (with the setting off, it flushes both), and a read at mirror (a mirror page) lands the
 * readback. 0 when all hold.
 */
int nvn_vk_read_past_readback_check(uint64_t mirror, uint64_t other);
/**
 * @brief Tests RELIFT_NVN_SPEC_KEY, RELIFT_NVN_SPEC_CODE and RELIFT_NVN_POOL_TEX_DEVICE on 256 guest bytes in imported
 * memory pool pool at at, behind a writer batch held on the device. mode 0: a buffer texture read through the upload
 * arena without waiting, its bytes unchanged at the check; 1: the writer fills the bytes, which the check copies to the
 * arena; 2: the texture is copied from the pool on the device with RELIFT_NVN_POOL_TEX_DEVICE, no wait; 4: the same
 * without it, waiting at the read; 3: a program key that differs at the check stops the submit; 5: a guest CPU write
 * after the read to the texture's second page, the writer filling bytes of its first only (the read's bytes kept
 * there); 6: the same with a writer that fills both, which stops the submit. 0 when all held.
 */
int nvn_vk_spec_check(const uint8_t *mem, uint64_t pool, uint64_t at, int mode);
/** @brief Checks that a buffer kept for the open batch (nvn_untile_keep_buffer) serves the batch's copy and leaves the batch open. 0 when it does. */
int nvn_vk_keep_check(void);
/**
 * @brief Checks the batch slots, with each long batch held on the GPU by a host-set event (no timing): while one is
 * unfinished, the next ones are recorded without waiting for it until the ring is full; a settle
 * waits for all of them; a wait on writers (nvn_lock's) does not wait for a batch that writes no guest
 * memory and does wait for one that may write anywhere; a batch that writes a known range is not waited for by
 * nvn_lock nor by a read beside the range, and is by a read that overlaps it; a batch that writes more ranges than
 * the first arrays hold is still known by them. 0 when all hold, the failing step's number otherwise, -1 with no device.
 */
int nvn_vk_ring_check(void);
/**
 * @brief Checks that batch slots grow on demand: while a batch is held on the GPU by a host-set event, five more are
 * submitted without waiting for it, each into a slot made for it (no timing: the held batch cannot end first). 0 when that holds, else the failing step's number, -1 with no device.
 */
int nvn_vk_grow_check(void);
/**
 * @brief Checks the GPU-written done word of a batch: while its fence has not signaled, the word says done only once
 * the batch's last write is visible to the CPU, and once the fence signaled it says done. 0 when that holds, else the
 * failing step's number, -1 with no device.
 */
int nvn_vk_done_word_check(void);
/**
 * @brief Both timeline signalers (tl in nvn_vk.c): the start probe found that this device's timeline signals do not
 * wait for the GPU; with the host signaling, a batch's value is not reached while its fence is unsignaled and is
 * reached after, and a submit returns while an older batch runs; the move to GPU signals waits for the last host
 * signal and keeps the values in order. 0 when all hold, the failing step's number otherwise, -1 with no device.
 */
int nvn_vk_timeline_check(void);
/** @brief Whether this Vulkan driver on this kernel needs fence retirement despite a successful submit probe. */
bool nvn_vk_timeline_needs_fences(uint32_t driver, uint32_t version, bool kgsl);
bool nvn_vk_mesh_needs_fallback(uint32_t driver, uint32_t version, const char *info);
/** @brief Waits for every batch nvn_vk_submit left running, oldest first; false on a device failure. */
bool nvn_vk_settle(void);
/** @brief Waits for the batches in flight up to the one with sequence number seq; later batches keep running. Needs the lock. */
bool nvn_vk_settle_through(uint64_t seq);
/** @brief Test hook: RELIFT_NVN_SUBMIT_LAZY forced on (1), off (0) or back to the environment (-1). */
void nvn_vk_submit_lazy_force(int on);
/** @brief Test hook: RELIFT_NVN_LAND_THREAD forced on (1), off (0) or back to the environment (-1). */
void nvn_vk_land_force(int on);
/** @brief Whether a guest sync on batch seq is met: finished, and its bitmap chain (if any) landed. */
bool nvn_vk_seq_met(uint64_t seq);
/** @brief nvnEventGetValue's read of an event word: queued signals of it (and the landings before them) are made first. */
void nvn_vk_land_event_read(const uint32_t *word);
/** @brief Reserve an event word at replay, forwarding an older report into an ADD. */
bool nvn_vk_event_reserve(uint64_t addr, uint32_t *value, bool *add);
/** @brief Test seam for reservation and defer together. True when queued behind a handed landing. */
bool nvn_vk_land_defer(const uint32_t *word, uint32_t value, bool add);
/** @brief Before the replay reads an event word: the landings and queued signals before a queued signal of it are made. */
bool nvn_vk_land_word(const uint32_t *word);
/** @brief Test hook: 1, the landing thread takes landings but lands none; 0, it lands them. */
void nvn_vk_land_hold(int on);
/** @brief Counts since the last per-present line: a rule's waits (NVN_LANDRULE_*), landings handed (NVN_LANDRULE_RULES), signals queued (NVN_LANDRULE_RULES + 1). */
uint64_t nvn_vk_land_count(int what);
/** @brief RELIFT_NVN_SYNC_THROUGH=1 (default off): nvnSyncWait waits only through its own batch, not for every batch in flight. */
bool nvn_vk_sync_through(void);
/** @brief RELIFT_NVN_WORKER_LOCK=narrow (default off): see nvn_vk_sync_retire. */
bool nvn_vk_worker_lock_narrow(void);
/**
 * @brief Waits, without the NVN lock, until the device finished the batch with sequence number seq and the batch was
 * retired (its pool mirror readbacks and write-backs applied to guest memory), so the caller may read what it wrote.
 * The retirement is done by this thread when the lock is free, else by the replay at its next command boundary
 * (nvn_vk_retire_poll). False when the batch cannot be waited for this way (not submitted yet, no timeline): the
 * caller then settles under the lock.
 */
bool nvn_vk_sync_retire(uint64_t seq);
/** @brief With the lock held: retires the batches a lock-free SyncWait waits for when the device finished them. */
void nvn_vk_retire_poll(void);
/** @brief Waits for the batches in flight when any may write guest memory (what nvn_lock does); false on a failure. */
bool nvn_vk_settle_writers(void);
/**
 * @brief The source line of the flush, settle or read that is waiting for batches on this thread (gpu.profile names
 * what the game's thread waited for by it). The calls below set it.
 */
extern _Thread_local const char *nvn_wait_site;
/**
 * @brief RELIFT_NVN_BOUND=1, a measurement only (the picture may break; never a default): no CPU read of guest
 * memory, texture-slot rebind, conditional render, nvn_lock settle or mirror landing waits for the device; the bytes
 * read may be stale. What still waits (a full batch-slot ring, a full pool or arena, the guest's own syncs) is counted
 * by site and logged every 5 s (nvn_vk_bound_tick), so a run shows the frame when replay never waits on its own work.
 */
bool nvn_vk_bound_on(void);
/** @brief Counts a device wait that RELIFT_NVN_BOUND skipped at site. */
void nvn_vk_bound_skip(const char *site);
/** @brief With RELIFT_NVN_BOUND, whether RELIFT_NVN_BOUND_KEEP names site, so its wait is kept. */
bool nvn_vk_bound_keeps(const char *site);
/** @brief Device waits skipped by RELIFT_NVN_BOUND since start, all sites. */
uint64_t nvn_vk_bound_skipped(void);
/** @brief Set while this thread runs a sync the guest asked for (nvnQueueFinish, nvnSyncWait). */
extern _Thread_local bool nvn_bound_guest_sync;
#define NVN_SITE_STR2(x) #x
#define NVN_SITE_STR(x) NVN_SITE_STR2(x)
#define NVN_SITE (__FILE_NAME__ ":" NVN_SITE_STR(__LINE__))
#define nvn_vk_settle() (nvn_wait_site = NVN_SITE, nvn_vk_settle())
#define nvn_vk_settle_writers() (nvn_wait_site = NVN_SITE, nvn_vk_settle_writers())
/**
 * @brief Checks timestamp reports: two reports at guest address addr and addr + 16 with a long GPU batch between
 * them must be unwritten when recorded, written without any wait once the batch finishes (the check spins on the
 * memory), with value 0 and times in order, apart by at least 0.1 ms and within the check's own span; with
 * calibrated timestamps each time must also be where a second calibrated pair, read after the batch, puts the
 * report's GPU timestamp, within 15 microseconds. 0 when all hold, the failing step's number otherwise.
 */
int nvn_counters_async_check(const uint8_t *mem, uint64_t addr);
/**
 * @brief Checks the reports' values against the waiting path's: three draws with known query results, every counter
 * reset, all fifteen types reported after the first draw, type 3 reset again after the second and all reported after
 * the third; each value must be the sum the waiting path reads back at the same place (per type: samples passed,
 * the statistic Vulkan names alike, primitives generated from the geometry or the input primitives, 0 for the
 * timestamps, tessellation evaluation primitives and transform feedback). 0 when all match, else 1 + the index of
 * the first wrong report.
 */
int nvn_counters_order_check(const uint8_t *mem, uint64_t addr);
/**
 * @brief Checks the conditional render's wait at guest addr (96 bytes): a report recorded before the check in the
 * same batch is waited for and read, a pair nothing recorded writes is read without a wait in either mode, and a
 * report into the pair's second value is waited for. 0 when all hold.
 */
int nvn_counters_cond_check(const uint8_t *mem, uint64_t addr);
/**
 * @brief Checks that a submit the device refuses (a lost device) leaves nothing due at the failed batch's report and
 * that a conditional render over it stops, never reads it, at guest addr (32 bytes). 0 when all hold.
 */
int nvn_counters_lost_check(rl_ctx *c, const uint8_t *mem, uint64_t addr);
/**
 * @brief Checks the device-decided conditional render at guest addr (32 bytes): the predicate of 64-bit sums against
 * a 64-bit counter, carries included, and a samples-passed report's condition decided with no wait, as the waiting
 * path decides it. 0 when all hold, -1 when the host device has no conditional rendering or counter queries.
 */
int nvn_counters_cond_gpu_exact_check(const uint8_t *mem, uint64_t addr);
/**
 * @brief Tests nvn_counters_cond_mem on the 32 guest bytes at at, in an imported pool: the predicate against the
 * comparison of the two counters for pairs equal and not, both senses, and against a value the device wrote there
 * earlier in the same batch. 0 when all hold, -1 without conditional rendering.
 */
int nvn_counters_cond_mem_check(const uint8_t *mem, uint64_t at);
/** @brief Whether the host device gives calibrated timestamps (nvn_vk_calibrate). */
bool nvn_vk_calibrated(void);
/**
 * @brief Shows the crop rectangle crop (x, y, width, height, as
 * nvnWindowSetCrop takes it) of texture (an NVNtexture the game rendered) as
 * the next frame, after the work queue submitted. Returns RL_OK or
 * RL_PENDING.
 */
int nvn_present(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t texture, const int32_t crop[4], uint32_t interval);
struct nvn_sched_run;
int nvn_vk_present_barrier(rl_ctx *c, uint64_t queue, struct nvn_sched_run **out);
int nvn_vk_present_ready(rl_ctx *c, const uint8_t *mem, const struct nvn_sched_run *barrier, bool *ready);
int nvn_vk_present_frame(rl_ctx *c, const uint8_t *mem, uint64_t texture, const int32_t crop[4], uint32_t interval,
                         struct nvn_sched_run *barrier, int status);
bool nvn_window_parked_present_pending(void);
uint64_t nvn_vk_present_barriers(void);
void nvn_window_pump_presents(void);
uint64_t nvn_vk_replay_exit_epoch(void);
#ifdef RL_CHECKS
bool nvn_window_make_for_test(uint64_t window, uint64_t texture);
#endif
/** @brief RELIFT_NVN_PRESENT_LOG=1: notes window present n of texture idx, the last acquired index (nvn_vk.c). */
void nvn_vk_present_note(uint64_t n, uint32_t idx, int32_t acquired, uint64_t texture);
/**
 * @brief The part of a width x height texture that crop (x, y, width,
 * height) shows, into out (x, y, width, height): the whole texture when
 * crop's width or height is 0, else crop clipped to the texture. False when
 * nothing of the texture is left.
 */
bool nvn_crop_rect(const int32_t crop[4], uint32_t width, uint32_t height, uint32_t out[4]);

/** @brief The state flag word precedes sixteen packed x/y pairs on both NVN generations. */
#define NVN_SAMPLE_LOCATIONS_OFFSET 4u

/** @brief Texture, sampler and descriptor pool procs (nvn_tex.c). */
#define NVN_TEXTURE_PROCS(X)                                                                                           \
    X(nvnTextureBuilderGetViewOffset)                                                                                  \
    X(nvnTextureGetViewOffset)                                                                                         \
    X(nvnTextureBuilderGetStorageSize)                                                                                 \
    X(nvnTextureBuilderGetStorageClass)                                                                                \
    X(nvnTextureBuilderGetStorageAlignment)                                                                            \
    X(nvnTextureBuilderGetZCullStorageSize)                                                                            \
    X(nvnTextureInitialize)                                                                                            \
    X(nvnTextureFinalize)                                                                                              \
    X(nvnTextureGetWidth)                                                                                              \
    X(nvnTextureGetHeight)                                                                                             \
    X(nvnTextureGetDepth)                                                                                              \
    X(nvnTextureGetFormat)                                                                                             \
    X(nvnTextureGetTarget)                                                                                             \
    X(nvnTextureGetFlags)                                                                                              \
    X(nvnTextureGetStorageSize)                                                                                        \
    X(nvnTextureGetZCullStorageSize)                                                                                   \
    X(nvnTextureGetSparseTileLayout)                                                                                   \
    X(nvnTextureGetSwizzle)                                                                                            \
    X(nvnTextureGetDepthStencilMode)                                                                                   \
    X(nvnTextureGetStorageClass)                                                                                       \
    X(nvnTextureCompare)                                                                                               \
    X(nvnTextureGetLevels)                                                                                             \
    X(nvnTextureGetMemoryPool)                                                                                         \
    X(nvnTextureGetMemoryOffset)                                                                                       \
    X(nvnTextureGetSamples)                                                                                            \
    X(nvnTextureGetStride)                                                                                             \
    X(nvnSamplerInitialize)                                                                                            \
    X(nvnSamplerFinalize)                                                                                              \
    X(nvnTexturePoolInitialize)                                                                                        \
    X(nvnTexturePoolFinalize)                                                                                          \
    X(nvnSamplerPoolInitialize)                                                                                        \
    X(nvnSamplerPoolFinalize)                                                                                          \
    X(nvnTexturePoolGetSize)                                                                                           \
    X(nvnSamplerPoolGetSize)                                                                                           \
    X(nvnTexturePoolGetMemoryPool)                                                                                     \
    X(nvnTexturePoolGetMemoryOffset)                                                                                   \
    X(nvnSamplerPoolGetMemoryPool)                                                                                     \
    X(nvnSamplerPoolGetMemoryOffset)                                                                                   \
    X(nvnTexturePoolRegisterTexture)                                                                                   \
    X(nvnTexturePoolRegisterImage)                                                                                     \
    X(nvnSamplerPoolRegisterSampler)                                                                                   \
    X(nvnSamplerPoolRegisterSamplerBuilder)

/** @brief Most mip levels relift records offsets for. */
#define NVN_TEX_MAX_LEVELS 16u

/** @brief A texture as relift lays it out. */
typedef struct nvn_tex_desc {
    uint32_t target, format, width, height, depth, levels, samples, flags;
    /** @brief NVNtextureSwizzle of each channel (the builder's), as the texture is sampled without a view. */
    uint32_t swizzle[4];
    /** @brief NVNdepthStencilMode of the builder, as nvnTextureGetDepthStencilMode answers it. */
    uint32_t ds_mode;
    uint64_t stride, pool, offset;
    /**
     * @brief The guest address of the storage's first byte when the texture was initialized (0 when its pool was
     * unknown then). A texture keeps its address on the console, not its pool object: a texture whose pool object
     * was finalized still reads the bytes there while a pool's import covers them (see nvn_tex_storage).
     */
    uint64_t storage;
    /** @brief Bytes of storage, its alignment and the bytes from one layer to the next. */
    uint64_t size, align, layer_stride;
    /** @brief Block height and depth of level 0 in GOBs; 0 for linear storage. */
    uint32_t block_h, block_d;
    /** @brief Offset of each level inside a layer. */
    uint64_t level_offset[NVN_TEX_MAX_LEVELS];
} nvn_tex_desc;

/**
 * @brief The block height and depth, in GOBs, that level level of the block-linear texture d is laid out with (the
 * level's own, as nvn_tex_copy uses: smaller than level 0's once the level is too small for it).
 */
void nvn_tex_level_blocks(const nvn_tex_desc *d, uint32_t level, uint32_t *gbh, uint32_t *gbd);

/** @brief NVNcopyRegion: a box of texels. */
typedef struct nvn_region {
    int32_t x, y, z, width, height, depth;
} nvn_region;

/** @brief Bytes per block and block size of an NVNformat; false for a format relift does not know. */
bool nvn_tex_format(uint32_t format, uint32_t *bpb, uint32_t *bw, uint32_t *bh);

/** @brief NVNcopyFlags: linear filtering of a scaled copy, and mirroring of the source along x, y and z. */
#define NVN_COPY_LINEAR_FILTER 0x1u
#define NVN_COPY_MIRROR_X 0x4u
#define NVN_COPY_MIRROR_Y 0x8u
#define NVN_COPY_MIRROR_Z 0x10u

/** @brief How a texture to texture copy runs on the host. */
typedef struct nvn_copy_plan {
    /** @brief True for a texel copy (same size, same block layout, no mirror), false for a blit. */
    bool texel_copy;
    /** @brief True for linear filtering of the blit. */
    bool linear;
    /** @brief The blit's source and destination corners (x, y), the source's swapped where it is mirrored. */
    int32_t src[2][2], dst[2][2];
} nvn_copy_plan;

/**
 * @brief Plans nvnCommandBufferCopyTextureToTexture of 2D regions sr to dr with flags, between formats of block size
 * sw by sh and dw by dh and bytes per block sb and db; color says the textures are color. As the driver does, the
 * mirror flags turn the source region around (its origin moves to the far edge and its size changes sign) only for
 * formats of one texel blocks, and a depth of one makes the z mirror a no-op. False, with why, for flags or formats
 * it cannot copy: unknown flag bits, or a scaled or mirrored copy of block-compressed formats.
 */
bool nvn_copy_plan_of(const nvn_region *sr, const nvn_region *dr, uint32_t flags, uint32_t sb, uint32_t sw, uint32_t sh,
                      uint32_t db, uint32_t dw, uint32_t dh, bool same_aspect, bool color, nvn_copy_plan *out,
                      const char **why);

#define NVN_FORMAT_DEPTH32F 52u

bool nvn_copy_reinterprets(uint32_t sf, uint32_t df);

/** @brief The buffer side of a copy between a buffer and a texture region. */
typedef struct nvn_copy_pitch {
    /** @brief Bytes from one row of blocks to the next, and from one layer or slice to the next. */
    uint64_t row_bytes, image_bytes;
    /** @brief The same as Vulkan counts them: texels per row, rows of texels per image. */
    uint32_t row_texels, image_rows;
    /** @brief Bytes the copy reads or writes, from the first block to the last. */
    uint64_t span;
} nvn_copy_pitch;

/**
 * @brief The buffer layout of a copy of region rg of a texture of NVNformat
 * format with the command buffer's copy strides, as the driver computes it:
 * a stride of 0 packs rows (blocks per row times bytes per block) or images
 * (row bytes times block rows). False when the format is unknown, the region
 * is empty, or a stride is not a whole number of blocks or rows (no Vulkan
 * copy can express it).
 */
bool nvn_copy_pitch_of(uint32_t format, const nvn_region *rg, uint32_t row_stride, uint32_t image_stride,
                       nvn_copy_pitch *out);
/** @brief Fills d's size, alignment, block and level fields from its target, format, size, levels, samples and flags; false for an unknown format. */
bool nvn_tex_layout(nvn_tex_desc *d);
/** @brief nvn_tex_layout with blocks block_h GOBs tall at level 0 (0: the driver's usual choice); 3D textures keep theirs. */
bool nvn_tex_layout_block(nvn_tex_desc *d, uint32_t block_h);
/** @brief nvn_tex_layout with the block height of a packaged texture's layout byte 0 (log2 block height in its low nibble). */
bool nvn_tex_layout_packaged(nvn_tex_desc *d, uint8_t byte0);
/**
 * @brief Whether a texture of d can be rendered to at level and layer: a
 * layer of an array or cube texture, or a depth slice of that level of a 3D
 * texture.
 */
bool nvn_vk_rt_inside(const nvn_tex_desc *d, uint32_t level, uint32_t layer);

/**
 * @brief Copies region r of level and layer of a texture laid out as d with
 * its storage at storage, to (to_storage) or from packed texels (rows of r's
 * width, tightly packed). False when r lies outside the level.
 */
/** @brief nvn_tex_copy from storage into packed, which only reads storage. */
bool nvn_tex_read(const nvn_tex_desc *d, const uint8_t *storage, uint32_t level, uint32_t layer, const nvn_region *r,
                  uint8_t *packed);
bool nvn_tex_copy(const nvn_tex_desc *d, uint8_t *storage, uint32_t level, uint32_t layer, const nvn_region *r,
                  uint8_t *packed, bool to_storage);
bool nvn_tex_guest_transfer(const nvn_tex_desc *d, const uint8_t *mem, uint64_t addr, uint32_t level, uint32_t layer,
                            const nvn_region *r, uint64_t data, bool write, uint64_t row_pitch, uint64_t slice_pitch);
/** Guest storage: order each written span, leaving allocation dirty marking to the caller. */
bool nvn_tex_guest_copy(const nvn_tex_desc *d, const uint8_t *mem, uint64_t addr, uint32_t level, uint32_t layer,
                        const nvn_region *r, uint8_t *packed, bool to_storage);
/**
 * @brief Splits count DEPTH24_STENCIL8 texels into the planes of a Vulkan copy of each aspect. A texel is the
 * console's Z24S8 word (NVN Programming Guide 9.2): unsigned normalized depth in bits 31:8, stencil in bits 7:0. The
 * depth plane has a 32-bit word a texel, the 24-bit value in bits 23:0 (D24S8) or its float (float_depth, a D32 float
 * host image); the stencil plane a byte a texel.
 */
void nvn_z24s8_split(const uint8_t *texels, uint64_t count, bool float_depth, uint8_t *depth, uint8_t *stencil);
/**
 * @brief The inverse of nvn_z24s8_split. Bits 31:24 of a D24S8 depth word are ignored (Vulkan leaves them
 * unspecified); a float depth is clamped to [0, 1] (NaN to 0) and rounded to the nearest 24-bit step.
 */
void nvn_z24s8_join(const uint8_t *depth, const uint8_t *stencil, uint64_t count, bool float_depth, uint8_t *texels);
/** @brief Copies the layout of the texture at guest address tex into out; false when there is none. No pointer into the object escapes. */
bool nvn_texture_desc(uint64_t tex, nvn_tex_desc *out);
/** @brief Bytes of an NVN1 texture builder the layer keeps with the texture it initializes (the driver's builder reads up to +108). */
#define NVN_TEXTURE_BUILDER_BYTES 128u
/**
 * @brief Records a texture of layout d at guest address tex, as nvnTextureInitialize does once it has the layout, with
 * the NVN_TEXTURE_BUILDER_BYTES bytes of the builder it came from (NULL for none); false when it cannot.
 */
bool nvn_texture_record(uint64_t tex, const nvn_tex_desc *d, const uint8_t *builder);
/**
 * @brief The NVNstorageClass the driver's own function answers for the texture builder at builder (0 when the build
 * read no driver layout), as nvnTextureBuilderGetStorageClass does. Returns RL_OK or a pending stop.
 */
int nvn_builder_storage_class(rl_ctx *c, const uint8_t *mem, uint64_t builder, uint64_t *cls);
/**
 * @brief Bytes of an NVNtextureView the layer keeps: the 0x28 the NVN headers declare. Drivers differ in how much of
 * it they use: SDK 16.2's NVN1 driver and NVN2 read 16 bytes, SDK 11.4.3's NVN1 driver reads 0x24 (a flags byte at
 * 0, levels as bytes at 1 and 2, layers as halfwords at 4 and 6, the format at 8, the swizzle as four words at 0xc,
 * the depth/stencil mode at 0x1c, the target at 0x20; its getters at sdk 0x475930 to 0x4759e0).
 */
#define NVN_VIEW_BYTES 0x28u
/** @brief A kept view: NVN_VIEW_BYTES bytes, then whether there is one. */
#define NVN_VIEW_KEPT (NVN_VIEW_BYTES + 1u)

/**
 * @brief Texture id's registration: the texture's guest address (0 when the id is free), whether it was
 * registered as an image, and a copy of its view's bytes (has_view false for none).
 */
uint64_t nvn_tex_registered(uint32_t id, uint8_t view[NVN_VIEW_BYTES], bool *has_view, bool *image);
/** @brief Select the replay queue's descriptor namespaces, invalidating cached handle resolutions on change. */
void nvn_texset_select_pools(uint64_t texture_pool, uint64_t sampler_pool);
/** @brief Copy a sampler builder into the pool and slot in x0 and x1. */
uint64_t nvn_register_sampler(rl_ctx *c, const uint8_t builder[128], uint64_t address);
/** @brief Test hook: fail growth of the sampler descriptor array. */
void nvn_sampler_grow_fail_force(bool on);
/** @brief Copies the builder bytes of the sampler registered as id (128 bytes) into out; false when none. */
bool nvn_sampler_registered(uint32_t id, uint8_t out[128]);
uint64_t nvn_registration_reads(void);
/**
 * @brief Takes up to max distinct texture or sampler ids dirtied by registration or pool selection.
 */
uint32_t nvn_tex_pending(bool sampler, uint32_t *ids, uint32_t max);
/**
 * @brief A registered id samples the texture as it was described when it was
 * registered, as the console's pool entry holds a copy of the descriptor; a later finalize or initialize of the
 * NVNtexture changes nothing the id reads until it is registered again.
 */
int nvn_tex_snapshot_on(void);
/** @brief A test's choice. */
void nvn_tex_snapshot_force(int on);
/** @brief The description of texture id as it was registered; false when not registered or not known then. */
bool nvn_tex_registered_desc(uint32_t id, nvn_tex_desc *out);
/** @brief Whether texture id was registered since the replay last took the pending ids (a scan: check modes only). */
bool nvn_tex_is_pending(uint32_t id);

/** @brief What the device probes measured (nvn_probe.c, run by the Vulkan layer before it writes device.json). */
typedef struct nvn_probes {
    /** @brief Every single-precision NaN of add, multiply, fused multiply-add, NMin and NMax is 0x7fffffff. */
    bool canonical_nan32;
    /** @brief Half-precision add, multiply, fused multiply-add and conversions are exact binary16, NaNs aside. */
    bool exact_f16;
    /** @brief GLSL Fma (no VK_KHR_shader_fma) is a fused multiply-add on every probe row (nvn_probe_gfma_check). */
    bool glsl_fma32;
    /**
     * @brief VK_KHR_cooperative_matrix half 16x8x16 and 16x8x8 multiply-adds, built from and read into each lane's
     * components in the translator's register order, give the SM86 HMMA.F16 results.
     */
    bool hmma_coop;
    /**
     * @brief What single-precision add and multiply do with denormals under the execution modes the translator emits
     * with no denormal mode: 1 flush as SM86 `.FTZ` does (inputs read as zero, results rounded to 24 bits and then
     * flushed), 2 keep them as IEEE 754 does, 0 neither (or SignedZeroInfNanPreserve is missing).
     */
    uint32_t denorm32;
    /** @brief Whether addition follows the flushing model (inputs read as zero, results rounded to 24 bits and flushed) exactly. */
    bool denorm_add_flush;
    /**
     * @brief The smallest correction of a multiplication result that makes it follow that model: bit 0 the sign of
     * a zero result, bit 1 a result of the smallest normal number that the model flushes (see den_fix); 255 when
     * no combination does.
     */
    uint32_t denorm_mul_fix;
    /** @brief The DenormPreserve execution mode, on top of those, keeps denormals as IEEE 754 does. */
    bool denorm_preserve_mode32;
    /** @brief The DenormFlushToZero execution mode, on top of those, follows the flushing model exactly. */
    bool denorm_flush_mode32;
    /** @brief The host device counts draws: it has occlusion and pipeline statistics queries (MoltenVK has not). */
    bool counter_queries;
    bool conditional_rendering, timelines;
    /** @brief The device was made with VK_EXT_transform_feedback's transformFeedback (device.json reports it). */
    bool transform_feedback;
} nvn_probes;
/** @brief Brings the host device up and gives its probe results; false without a host Vulkan device. */
bool nvn_vk_probes(nvn_probes *out);
int nvn_vk_probe_status(nvn_probes *out);
/** @brief The name device.json gives VkShaderStageFlagBits bit (VK_SHADER_STAGE_MESH_BIT_EXT for 7), NULL past the mesh stage. */
const char *nvn_vk_stage_flag_name(uint32_t bit);
/** @brief Rows of the single-precision NaN probe (three input words and five output words each). */
/** @brief Rows of the fused multiply-add probe (probe.comp GFMA32): a, b, c per row in three words, results from word 3 * rows. */
uint32_t nvn_probe_gfma_rows(void);
void nvn_probe_gfma_input(uint32_t *w);
/** @brief Whether every result is the single-rounded a * b + c (fmaf), with enough rows that differ from a rounded product plus c to tell fused from unfused. */
bool nvn_probe_gfma_check(const uint32_t *w);
uint32_t nvn_probe_nan_rows(void);
/** @brief Writes the NaN probe's inputs to w[0 .. 3 * rows). */
void nvn_probe_nan_input(uint32_t *w);
/** @brief Whether the NaN probe's outputs (after its inputs in w) are all the guest's canonical NaN where NaN. */
bool nvn_probe_nan_check(const uint32_t *w);
/** @brief Rows of the denormal probe (two input words and two output words each). */
uint32_t nvn_probe_denorm_rows(void);
/** @brief Writes the denormal probe's inputs to w[0 .. 2 * rows). */
void nvn_probe_denorm_input(uint32_t *w);
/** @brief Writes rows random inputs of the denormal probe to w (see nvn_probe.c). */
void nvn_probe_denorm_random(uint32_t *w, uint32_t rows, uint32_t seed);
/** @brief What the denormal probe found: the models each operation matches on every row (bit 0 flush before, 1 IEEE, 2 flush after), and the multiplication correction. */
typedef struct nvn_denorm_class {
    uint32_t add_models, mul_models, mul_fix;
    /** @brief Bit f is set when correction f of the multiplication gives the flushing model on every row. */
    uint32_t mul_fix_ok;
} nvn_denorm_class;
/** @brief Runs the denormal probe on the host device over rows random rows of seed and says what it found (see nvn_probe_denorm_check); false without a device. */
bool nvn_vk_denorm_stress(uint32_t rows, uint32_t seed, nvn_denorm_class *out);
/**
 * @brief Checks nvn_untile_move against nvn_tex_copy on the host device over a set of layouts (block-linear 2D with
 * levels, 3D, arrays, 4, 8 and 16-byte texels, pitch-linear), with guest bytes from seed: 0 when every texel moved
 * exactly both ways and storage outside every imported pool is left to the CPU path (nvn_untile_can false), the
 * failing case's number (from 1, 100 for the fallback) otherwise, -1 with no device.
 */
int nvn_untile_check(uint32_t seed);
/** @brief Explicit reports bypass the time gate; periodic reports are developer diagnostics. */
bool nvn_vk_report_due(uint64_t elapsed, bool forced, int64_t stats_every, bool profiling);
/** @brief Replay milliseconds per 1000 commands without the device waits; waits longer than the replay count as all of it. */
double nvn_vk_replay_per_1000(uint64_t replay_ns, uint64_t wait_ns, uint64_t cmds);
/** @brief With RELIFT_NVN_OP_TIMES=1: logs each command op's count and replay time per present, then starts over. */
void nvn_vk_op_times_report(double frames);
/**
 * @brief Whether a report not yet written by its completion writes its value at guest; *type is its counter type and
 * *slots the query slots between it and the reset of its counter before it in the same batch (-1: no such reset).
 */
int nvn_counters_pending_report(uint64_t guest, uint32_t *type, int32_t *slots);
/**
 * @brief The value word at guest as the reports not yet written by their completions leave it: 1 with *value when the
 * last of them in stream order writes a value known now (an immediate, a timestamp or invalid counter's 0, or a counter
 * reset in the same batch with no draw counted since), -1 when one writes a value only the device knows (or covers the
 * word in part), 0 when none writes it.
 */
int nvn_counters_known(uint64_t guest, uint64_t *value);
/**
 * @brief Checks that more reports than one batch's event list holds go out with submits, not waits, and that every
 * report lands with value 0 and times in stream order. 0 when they do.
 */
int nvn_counters_many_check(const uint8_t *mem, uint64_t addr);
/** @brief Logs why conditional render waited per present (nvn_draw_render_enabled), then starts over. */
void nvn_draw_cond_report(double frames);
/** @brief Logs the programs that store through global addresses, by binds per present, then starts over. */
void nvn_draw_store_report(double frames);
/** @brief RELIFT_NVN_TEXREP=1: texture handle sets bound per present and how many repeat (a measurement). */
void nvn_draw_texrep_report(double frames);
/** @brief Logs whether program code read behind write-anywhere batches lies within their stores' reach, then starts over. */
void nvn_draw_reach_report(double frames);
/** @brief Mesh passes whose guest stores were bounded by their storage slots, not made write-anywhere, since the start. */
uint64_t nvn_draw_mesh_ranged(void);
/** @brief Kinds of nvn_draw_mesh_ind_counts. */
#define NVN_MESH_IND_KINDS 11
/**
 * @brief Indirect mesh draws since the start: [0] drawn on the device, then those the CPU drew record by record
 * after waiting for the device, by why: [1] RELIFT_NVN_MESH_GPU_INDIRECT=0, [2] the host lacks the commands,
 * buffer device addresses or multiDrawIndirect, [3] a count without drawIndirectCount, [4] too many records or an
 * odd stride, [5] records or count not in one pool, [6] trace, [7] compute back end, [8] a table without the
 * first-task array, [9] no device buffer, [10] a state the draw stops on (the CPU path stops if a record draws).
 */
void nvn_draw_mesh_ind_counts(uint64_t out[NVN_MESH_IND_KINDS]);
/** @brief Logs nvn_draw_mesh_ind_counts per present since the last report, when there were any. */
void nvn_draw_mesh_ind_report(double frames);
/** @brief Whether conditional render takes the values of pending reports known now without waiting (RELIFT_NVN_COND_KNOWN, default on). */
bool nvn_draw_cond_known_on(void);
/** @brief Depth images whose texels moved on the GPU through their color twin since the start, uploads and write-backs. */
void nvn_untile_depth_moves(uint64_t *uploads, uint64_t *write_backs);
/** @brief How many packed-upload slabs were made, and how many uploads were cut from slabs, since start. */
void nvn_untile_arena_stats(uint64_t *made, uint64_t *cut);

/** @brief Checks the outputs (after the rows inputs in w) of the denormal probe; the result is 1 when both operations follow the flushing model, 2 the IEEE one, else 0. */
uint32_t nvn_probe_denorm_check(const uint32_t *w, uint32_t rows, nvn_denorm_class *out);
/** @brief Half-precision probe sizes: arithmetic rows (two lanes each), conversions to half, words in all. */
uint32_t nvn_probe_f16_rows(void);
uint32_t nvn_probe_f16_convs(void);
uint32_t nvn_probe_f16_words(void);
/** @brief Writes the half-precision probe's inputs to w (nvn_probe_f16_words words). */
void nvn_probe_f16_input(uint32_t *w);
/** @brief The half-precision probe's results in w that are not exact binary16 (0 for an exact device). */
uint32_t nvn_probe_f16_check(const uint32_t *w);
/** @brief One fused step of the SM86 HMMA model: eight half products added to the half acc (see gpus/sm86 mma.rs). */
uint32_t nvn_hmma_step(uint32_t acc, const uint16_t a[8], const uint16_t b[8]);
/**
 * @brief HMMA.16816.F16 (k16) or HMMA.1688.F16 over a warp: lane l's A registers at a[4l..], B at b[2l..], C at
 * c[2l..], D written to d[2l..] (the HMMA.1688 A takes a[4l], a[4l + 1] and B b[2l]).
 */
void nvn_hmma_warp(bool k16, const uint32_t *a, const uint32_t *b, const uint32_t *c, uint32_t *d);
/** @brief HMMA probe sizes: tiles of each shape, words in all (inputs, then two output words a lane). */
uint32_t nvn_probe_hmma_tiles(void);
uint32_t nvn_probe_hmma_words(void);
/** @brief Writes the HMMA probe's inputs to w (nvn_probe_hmma_words words). */
void nvn_probe_hmma_input(uint32_t *w);
/** @brief The HMMA probe's output words in w that differ from nvn_hmma_warp (0 for a device that matches). */
uint32_t nvn_probe_hmma_check(const uint32_t *w);
/** @brief The value of half-precision bits h. */
double nvn_half_value(uint16_t h);
/** @brief x rounded to half precision, to nearest even, with subnormals and infinities. */
uint16_t nvn_half_of(double x);

/** @brief Makes folder dir and the folders above it. */
void nvn_mkdirs(const char *dir);
/**
 * @brief On an NVN1 (Switch) driver, writes dir/arch.txt saying "sm53" when it is missing: the programs the runtime
 * keeps in dir/programs are Maxwell (SPH version 3, then bundles), and a translator opened over a folder without it
 * reads them as SM86 (relift-gpu-table's Programs::arch) and refuses every one at its SPH word. Nothing on NVN2.
 */
void nvn_shader_mark_arch(const char *dir);
const char *nvn_shader_dir(void);
const char *nvn_shader_legacy_dir(void);
const char *nvn_shader_table_dir(void);
const char *nvn_shader_base_dir(void);
/**
 * @brief Whether the tables in dir are a trace-mode table (relift shaders --trace: its table.stamp holds " trace "
 * after the translator stamp). The on-device translation never replaces one (nvn_xlate_start).
 */
bool nvn_tables_traced(const char *dir);
/**
 * @brief Why the translator refused program key, from failed.txt beside the tables (nvn_shader_table_dir) into why;
 * false when it is not listed there.
 */
bool nvn_shader_refusal(const char *key, char *why, size_t why_n);
/**
 * @brief Reads the tables again from nvn_shader_table_dir: after the tables were made on the device, a lookup that
 * ran before (and found the old folder's tables) must not keep them.
 */
void nvn_shader_tables_reopen(void);
/** @brief The translator stamp the build expects (rl_nvn_set_table_stamp), or NULL. */
const char *nvn_shader_expected_stamp(void);
void nvn_shader_set_device(const char *json);
char *nvn_shader_device(void);
void nvn_xlate_start(void);
void nvn_xlate_presented(void);
/** @brief Waits for a translation nvn_xlate_start began, showing the compile screen while it runs. */
void nvn_xlate_wait(void);
/** @brief The folder of the tables made on this device, when the runtime uses them; else NULL. */
const char *nvn_xlate_table_dir(void);
/**
 * @brief Translates program key, which the table lacks, on this device with the linked translator (the one the table
 * was made by, for the device and math mode the table was made for), from the bytes the run kept at
 * nvnProgramSetShaders (or <shader folder>/programs/<key>.bin), and adds it to the run's tables and to
 * <shader folder>/added[-native]/<key>/ for later runs. The caller waits for this key on the translation worker.
 * True when the program is now in the added tables, translated or refused (the refusal
 * then names itself through nvn_shader_refusal); false, with why, when it cannot be translated here.
 */
bool nvn_xlate_missing(const char *key, char *why, size_t why_n);
#ifdef RL_NVN_XLATE
/** @brief Queues a missing program once its bytes and optional control have been copied from the guest. */
void nvn_xlate_prefetch(const char *key);
/** @brief Waits for an already queued translation, including publication of all its helper modules. */
void nvn_xlate_fence(const char *key);
#endif
/** @brief Reads the added tables of <shader folder>/added made for this table's translator and device, once. */
void nvn_xlate_added_load(void);
/** @brief Forgets the added tables and the counts (tests). */
void nvn_xlate_added_reset(void);
/** @brief Programs translated and refused at run time in this run, and the longest wait (ns). */
void nvn_xlate_added_stats(uint32_t *translated, uint32_t *refused, uint64_t *longest_ns);
/** @brief Lists the one-program tables in dir (table.rlspv, table.rlspi, failed.txt); the count, or -1. */
int nvn_shader_added_read(const char *dir);
/** @brief Forgets the added tables (tests). */
void nvn_shader_added_reset(void);
/** @brief Whether the added tables hold key (translated or refused). */
bool nvn_shader_added_has(const char *key);
/** @brief Keeps the bytes of program key, missing from the table, for nvn_xlate_missing. */
void nvn_shader_pending_note(const char *key, const uint8_t *bytes, size_t n);
/** @brief The kept bytes (and control section, or NULL) of program key, malloc'd; false without them. */
bool nvn_shader_pending(const char *key, uint8_t **bytes, size_t *n, uint8_t **ctl, size_t *ctl_n);
/** @brief Bytes of the program at guest address code: its header if it has one and its code through the first BRA to itself; 0 when none ends within 4 MiB. */
uint64_t nvn_shader_extent(const uint8_t *mem, uint64_t code);
/** @brief The key (SHA-256 hex) of the program at code and its length; false when it has no end. */
bool nvn_shader_key(const uint8_t *mem, uint64_t code, char key[65], uint64_t *len);
/** @brief The key and stage from a single walk of the program. */
bool nvn_shader_key_stage(const uint8_t *mem, uint64_t code, char key[65], uint64_t *len, int *stage);
/**
 * @brief Moves with every change a texture bind reads besides its handle words: registrations, objects made or freed,
 * host images freed, texture set slots and samplers written (RELIFT_NVN_WORDS_MEMO).
 */
extern uint64_t nvn_texset_gen;
void nvn_texset_touch(void);
/**
 * @brief Moves the rare part of nvn_texset_gen: what a texture bind reads besides its handle words, its id's registration
 * (nvn_tex_reg_serial), its slot (per-slot serials) and texture objects made: sampler registrations and samplers
 * written, objects freed, host images freed, and objects made that are not textures.
 */
void nvn_texset_touch_rare(void);
/** @brief The rare generation with the pools' (as nvn_valid_key keys them): equal keys mean nothing rare changed. */
uint64_t nvn_texset_rare_key(void);
/** @brief Moves with every texture object made or remade (read only by binds that take the live object, not a snapshot). */
extern uint64_t nvn_texset_texobj_gen;
/** @brief nvn_valid_touch_by(2) for an object made over or where a validity-touching object may be: texture says it and
 * what it replaced (if anything) are textures. */
void nvn_valid_touch_object(bool texture);
/** @brief Moves after every change of texture id's registration (object, view, kind or snapshot), never otherwise. */
uint32_t nvn_tex_reg_serial(uint32_t id);
uint64_t nvn_vk_guest_call_count(const char *name);
uint64_t nvn_flag_slow_calls(void);
extern int nvn_ab_arm;
int nvn_flag_slow(const char *name, int *cache, int8_t *is_ab, bool default_on);

static inline int nvn_flag_read(const char *name, int *cache, int8_t *is_ab, bool default_on)
{
    int c = __atomic_load_n(cache, __ATOMIC_RELAXED);
    int8_t a = __atomic_load_n(is_ab, __ATOMIC_ACQUIRE);
    if (__builtin_expect(c >= 0 && a >= 0, 1))
        return a ? __atomic_load_n(&nvn_ab_arm, __ATOMIC_RELAXED) : c;
    return nvn_flag_slow(name, cache, is_ab, default_on);
}

/**
 * @brief A replay setting's value: name from the environment (0 off, "check" 2, anything else 1), read once into
 * *cache; or, when RELIFT_NVN_AB names it, the A/B arm of the present being replayed. *is_ab starts at -1.
 */
static inline int nvn_flag(const char *name, int *cache, int8_t *is_ab)
{
    return nvn_flag_read(name, cache, is_ab, false);
}
/** @brief nvn_flag for what is on unless the variable is 0 (a measurement of the path without it). */
static inline int nvn_flag_on(const char *name, int *cache, int8_t *is_ab)
{
    return nvn_flag_read(name, cache, is_ab, true);
}
/** @brief Whether nvn_vk_getter keeps answers by their inputs (on unless RELIFT_NVN_GETTER_MEMO=0). */
int nvn_vk_getter_memo_enabled(void);
/**
 * @brief The replay pump's store-only gate (RELIFT_NVN_STORE_FAST, nvn_vk.c sched_exec_body). A command whose handler
 * only stores state (bool op_store_only) takes the fast path (NVN_GATE_FAST): no present yield, no chunk check, no
 * split-any check; the gate then owes a chunk check, which the next full command takes before anything else
 * (NVN_GATE_OWED_CHECK), at the same place in the recording since store-only commands record nothing. At most
 * NVN_STORE_FAST_RUN_MAX fast commands run in a row, so a present waiting to park waits at most that many commands.
 */
typedef struct nvn_pump_gate {
    bool owed;
    uint32_t run;
} nvn_pump_gate;
enum { NVN_GATE_FAST = 1u, NVN_GATE_OWED_CHECK = 2u, NVN_STORE_FAST_RUN_MAX = 64 };
unsigned nvn_pump_gate_before(nvn_pump_gate *g, bool store_only, bool fast_allowed);
/** @brief Whether op's replay handler only stores the command's values into the replay state. */
bool nvn_op_store_only(uint32_t op);
/** @brief The list nvn_op_store_only's table is made from: op by op, the handlers that only store. For tests. */
bool nvn_op_store_only_listed(uint32_t op);
/** @brief Whether something observes commands one by one now (attribution, counts, traces, stats, labels, kind and op
 * times), so store packets must not batch. Run-constant switches are cached until nvn_vk_packet_observers_changed. */
bool nvn_vk_packet_observed(void);
/** @brief A run-constant observer (stats, labels) turned on or off: the cached answer is read again. */
void nvn_vk_packet_observers_changed(void);
/** @brief Scheduler pumps made through the direct loop (RELIFT_NVN_SCHED_DIRECT) since the start. */
uint64_t nvn_vk_sched_direct_pumps(void);
/** @brief Deferred binds that found their snapshot entry at the cursor, by a search, and slots stored by the direct
 * loop (RELIFT_NVN_DEFER_FAST), since the start (nvn_draw.c). */
void nvn_draw_defer_counts(uint64_t *cursor_hits, uint64_t *searched, uint64_t *direct_slots);
/** @brief Things the running A/B's setting did (nvn_vk.c). */
extern uint64_t nvn_ab_engaged;
/** @brief Ends present n's A/B sample and flips the arm every N presents (RELIFT_NVN_AB). */
void nvn_ab_present(uint64_t n);
/**
 * @brief Moves with what decides a texture id's validity (registrations, objects made or freed, host images freed),
 * and moves nvn_texset_gen too.
 */
extern uint64_t nvn_valid_gen;
void nvn_valid_touch(void);
/** @brief nvn_valid_touch counted by cause for the kind line: 0 texture registered, 1 sampler registered, 2 object made,
 * 3 object freed, 4 host image freed. */
void nvn_valid_touch_by(uint32_t cause);
extern uint64_t nvn_valid_causes[8];
/** @brief RELIFT_NVN_STAGE_MEMO: draws reuse a stage's program key and module while its bytes are unchanged. */
bool nvn_stage_memo_on(void);
/** @brief Whether a stage reuses modules across intervening program changes. */
bool nvn_module_memo_stage(int stage);
/**
 * @brief A draw or dispatch takes each stage's program key from the one nvnProgramSetShaders
 * computed for its code address (nvn_set_key_get), without reading the code or waiting for a batch that may write
 * it, as the console's driver keys a program once at SetShaders. A guest CPU write to the code's pages after
 * SetShaders drops the entry, so the next draw keys from the bytes. Code a GPU batch writes after SetShaders keeps
 * its SetShaders key (the rule; the console would run the new bytes).
 */
bool nvn_set_key_on(void);
/** @brief Keeps the key of the program at code (SetShaders) and watches its pages for guest CPU writes. */
void nvn_set_key_note(const uint8_t *mem, uint64_t code);
/** @brief The SetShaders key and length of the program at code; false when none or the CPU wrote its pages since. */
bool nvn_set_key_get(uint64_t code, char key[65], uint64_t *len);
/**
 * @brief The NVNshaderStage (nvn_shader_stage) of the program at code that SetShaders found with its key
 * (nvn_set_key_note), read again from the bytes after a guest CPU write to the code's pages, as the key is; -1 when
 * SetShaders keyed no program there. A bind takes it without walking the code (an NVN1 walk per stage bit and
 * program at every BindProgram took half the replay thread time in one measured workload).
 */
int nvn_set_key_stage(uint64_t code);
/** @brief Walks of NVN1 code made so far (the control-flow walk that finds a program's end), for tests. */
uint64_t nvn_v1_walks(void);
/** @brief Forgets every SetShaders key, for tests. */
void nvn_set_key_reset(void);
/** @brief Counts one program key at a draw: 0 from SetShaders, 1 read from guest code, 2 a wait for code. */
void nvn_set_key_count(int what);
/** @brief The program keys counted so far by kind (nvn_set_key_count), for tests. */
uint64_t nvn_set_key_counted(int what);
/** @brief Records the program at code in the shader folder unless the table has it; its key goes to key. False when it has no end. */
bool nvn_shader_note(const uint8_t *mem, uint64_t code, char key[65]);
void nvn_shader_variant(char key[65], const char signature[65]);
typedef struct nvn_mesh_state {
    uint8_t task[2];
    uint8_t mesh[10 + 128 + 128];
} nvn_mesh_state;
nvn_mesh_state nvn_mesh_signature(char key[65], const uint8_t *task, const uint8_t *mesh, const uint8_t *sph,
                                  const uint8_t *primitive);
void nvn_mesh_key(const nvn_mesh_state *state, char key[65]);
const nvn_mesh_state *nvn_program_mesh(uint64_t prog);
bool nvn_shader_register(const uint8_t *mem, uint64_t code, char key[65], uint64_t control, const char signature[65]);
/**
 * @brief With RELIFT_NVN_RECORD: writes the first bytes (up to 0x800, as far as they are mapped) of the GLSLC control
 * section a program was set with to <shader folder>/programs/<key>.ctl beside the program, once per key. NVN1 keeps
 * what the program's bytes do not say (its transform feedback layout) there.
 */
void nvn_shader_note_control(const uint8_t *mem, const char key[65], uint64_t control);
/** @brief Notes where the constant bank 1 of the NVN1 program whose code is at code sits, for the key of one with a BRX. */
void nvn_shader_bank_note(uint64_t code, uint64_t bank, uint64_t size);
/**
 * @brief For an NVN1 program at guest address code (nvn_prog.c): where its
 * bytes after the code header start and how many there are (the SPH if it
 * has one and the code through the last bundle control reaches). False when
 * code holds no NVN1 code header or control leaves the code.
 */
bool nvn_v1_program(const uint8_t *mem, uint64_t code, uint64_t *start, uint64_t *len);
/** @brief Whether b is an NVN1 (version 3) SPH; its NVNshaderStage to *stage when stage is not NULL. */
bool nvn_v1_sph(const uint8_t *b, int *stage);
/** @brief The NVNshaderStage of the program at code (vertex 0, fragment 1, geometry 2, tessellation control 3 and evaluation 4, compute 5). */
int nvn_shader_stage(const uint8_t *mem, uint64_t code);
/** @brief The byte of a GLSLC control section that names the program's stage (NVNshaderStage). */
#define NVN_GLSLC_STAGE_BYTE 0x56u
/**
 * @brief The NVNshaderStage of the program at code whose GLSLC control section is at control (0 for none): the
 * section's stage byte when it names the task or mesh stage (6 or 7), else the SPH's (nvn_shader_stage). NVIDIA types
 * a task program, and a mesh program without one, as a vertex program in the SPH, and a mesh program after a task
 * program as a tessellation evaluation one: only the section tells them apart.
 */
int nvn_program_stage(const uint8_t *mem, uint64_t code, uint64_t control);
/**
 * @brief Tells the launch warm-up of a program the game gave a stage: a compute
 * program's pipeline can only be made with the workgroup size its control
 * section holds. Before the warm-up has run the program is kept for it; after,
 * its pipeline is made at once (on a worker thread).
 */
void nvn_warm_program(const uint8_t *mem, uint64_t code, uint64_t control, const char key[65]);
/** @brief The workgroup size a compute program's control section at control holds, at its layout's offset. */
void nvn_warm_workgroup(const uint8_t *mem, uint64_t control, uint32_t wg[3]);
/**
 * @brief Makes what the launch warm-up makes of the table program with key (hex), by the same path, and tells whether
 * the driver took it. On false, why holds the reason (the module refused, or the pipeline's VkResult). A compute
 * program is made only when the game has given a workgroup size, as in the warm-up, so a table-only run skips it.
 */
bool nvn_warm_check(const char *key, char *why, size_t why_n);
/**
 * @brief Makes what the launch warm-up makes of record i of the previous launches' records (nvn_pipe_recorded_at;
 * nvn_pipe_recorded_take sets them), by the same path, and tells whether it was made. On false, why holds the reason
 * the warm-up would report for it.
 */
bool nvn_warm_check_recorded(uint32_t i, char *why, size_t why_n);
bool nvn_warm_check_recorded_key(uint32_t i, char *why, size_t why_n, char failed_key[65]);
/**
 * @brief How many more compile-check children may start (relift_compile_check): with avail bytes of memory available
 * (already less what the running children will still grow by), at least reserve bytes kept free, and a child's
 * measured footprint (0 before one is measured, when only a first child may run), up to wanted children in all.
 */
uint32_t nvn_check_children_fit(uint64_t avail, uint64_t reserve, uint64_t footprint, uint32_t running, uint32_t wanted);
/**
 * @brief The warning for count memory mappings of the limit vm.max_map_count allows, written to buf (n bytes), when
 * count is at three quarters of limit or more; false (buf untouched) otherwise or when limit is 0. forced is the
 * RELIFT_WARM_THREADS count, 0 when unset.
 */
bool nvn_warm_maps_note(uint64_t count, uint64_t limit, uint32_t forced, char *buf, size_t n);
/**
 * @brief How many more compiles of a footprint may start now: avail is MemAvailable, in_use how much of the running
 * compiles' growth is already counted in it (the process's growth since the gate was idle), est a compile's measured
 * footprint (0 before one is measured, when only a first compile may run), running the compiles in flight and wanted
 * the most at once. The running compiles will still grow to est each, so avail less that remainder, less reserve, must
 * hold est for one more.
 */
uint32_t nvn_warm_gate_fit(uint64_t avail, uint64_t reserve, uint64_t est, uint64_t in_use, uint32_t running, uint32_t wanted);
/** @brief The memory gate of the warm-up's compiles: the samples it reads, so a test can give its own. */
typedef struct nvn_gate_src {
    /** @brief Bytes the system can still give (MemAvailable); 0 when unknown, which lifts the cap. */
    uint64_t (*avail)(void);
    /** @brief This process's peak resident bytes so far (VmHWM) and its current ones (VmRSS). */
    uint64_t (*peak)(void);
    uint64_t (*rss)(void);
    /** @brief Starts a new peak window (VmHWM from now); NULL where the system has none. */
    void (*reset_peak)(void);
} nvn_gate_src;
/** @brief Sets up the compile gate: at most wanted compiles at once, reserve bytes kept free; src NULL for the system's. */
void nvn_gate_init(const nvn_gate_src *src, uint32_t wanted, uint64_t reserve);
uint32_t nvn_warm_workers(uint32_t cpus, uint64_t ram, uint32_t big, bool measured);
uint64_t nvn_warm_reserve_mb(uint64_t total_mb);
void nvn_gate_enter_warm(void);
/**
 * @brief Sets how long a compile may run before it stops holding back the warm-up's other compiles while the game
 * presents (0: the default, RELIFT_WARM_SLOW_S or 30 s).
 */
void nvn_gate_set_slow_ms(uint32_t ms);
/**
 * @brief The programs that crashed the GPU driver's shader compiler (nvn_guard.c). Each compile of one program is
 * noted in a journal in the pipeline cache folder of the device (nvn_guard_begin, nvn_guard_end); a crash on a
 * thread with a noted compile marks it there. The next launch on that device (nvn_guard_open_at, or the first
 * nvn_guard_bad) lists the marked programs in driver-crashes.txt with the driver and translator stamp, and refuses
 * them while both are unchanged (nvn_guard_bad, through nvn_module_get), so the draw that needs one stops with a
 * report naming it instead of crashing again.
 */
void nvn_guard_open_at(const char *dir, const char *driver, const char *stamp);
/** @brief Notes that the calling thread compiles the program key; returns what nvn_guard_end takes (0: not noted). */
uint32_t nvn_guard_begin(const char key[65]);
void nvn_guard_end(uint32_t noted);
/** @brief True when program key crashed the driver's compiler on this device, with why. */
bool nvn_guard_bad(const char key[65], char *why, size_t why_n);
/** @brief The pipeline cache folder of the device (where the guard keeps its files); false before the device is up. */
bool nvn_pipe_cache_dir(char *out, size_t n);
/** @brief The device's name, PCI vendor and driver version; false before the device is up. */
bool nvn_pipe_device(char name[256], uint32_t *vendor, uint32_t *driver_version);
/** @brief The translator stamp of the loaded shader tables (table.stamp); false without one. */
bool nvn_shader_table_stamp(char *out, size_t n);
void nvn_warm_activity(bool presenting);
uint32_t nvn_shader_prefix(void);
void nvn_gate_enter(void);
/**
 * @brief Counts a compile out and raises the footprint to the largest per-compile size seen so far: the process's peak
 * since the last compile left less what it holds now (the memory the compile gave back), the whole of it taken as one
 * compile's (conservative when several ran); then starts a new peak window. Memory the rest of the process took and
 * still holds is not counted.
 */
void nvn_gate_leave(void);
/**
 * @brief Gives back the calling thread's place at the gate while it waits for another thread's make (a library a draw
 * is compiling): that thread may need the place to compile, and would wait for it forever. Returns what
 * nvn_gate_resume takes back: 0 when the thread had no place. Call with no lock the gate's waiters could need.
 */
uint32_t nvn_gate_pause(void);
/**
 * @brief Runs a warm-up worker that holds a place at the gate and waits for an entry another thread is making, while
 * that thread needs a place to finish it: 0 when both finish within limit_ms, else 10 + the step they stalled at
 * (12: the maker never got a place). Leaves its two threads stalled on failure: a test only.
 */
int nvn_pipe_claim_check(uint32_t limit_ms);
/**
 * @brief Test hook: a thread preparing a replay range neither claims a pipeline no one made nor waits for one being
 * made (it gets none and its range fails), and leaves nothing claimed or failed, so the replay thread makes it. 0 when
 * so, else the step that failed.
 */
int nvn_pipe_range_claim_check(void);
int nvn_pipe_range_record_check(void);
/** @brief Takes back the place nvn_gate_pause gave up, waiting at the gate like nvn_gate_enter; 0 does nothing. */
void nvn_gate_resume(uint32_t depth);
/** @brief How long, in ms, a compile that is alone at the gate waits for memory before it runs anyway (default 2000). */
void nvn_gate_set_lone_wait(uint32_t ms);
/** @brief How many compiles ran anyway after that wait. */
uint32_t nvn_gate_lone_runs(void);
/** @brief The footprint the gate has measured so far, in bytes (0 until a compile ran alone). */
uint64_t nvn_gate_footprint(void);
/** @brief The most compiles the gate has seen in flight at once. */
uint32_t nvn_gate_high_water(void);
/** @brief What the launch warm-up makes, from RELIFT_PIPELINE_WARM and the counts of recorded pipelines and table programs. */
typedef struct nvn_warm_plan {
    /** @brief Items the compile screen counts and the first submit may wait for: the recorded pipelines, and the table when they lead. */
    uint32_t total;
    /** @brief The table programs made after them in the background, uncounted, behind every draw-time compile. */
    uint32_t extra;
    /** @brief Whether the table leads (counted in total), not follows. */
    bool table_counted;
    /** @brief Whether the first submit waits for the counted items before replay. */
    bool hold;
} nvn_warm_plan;
/**
 * @brief The launch warm-up's plan: mode is RELIFT_PIPELINE_WARM or NULL. "off" makes nothing; "all" counts the table
 * after the recorded pipelines; "all-background" does too without holding the first submit. The default
 * ("registered", or unset) counts the recorded pipelines and holds for them, then makes the rest of the table as
 * extras; "recorded" is that without the extras; a launch without a record has only the table to go by and counts it.
 */
nvn_warm_plan nvn_warm_plan_for(const char *mode, uint32_t nrecorded, uint32_t nshader, uint32_t prefix);
/** @brief Drops the calling thread's priority below the game's threads (on Linux ten nice levels below its own, at most
 * 19, so a process started niced keeps it below its guest threads), so a draw's own compile goes first. */
void nvn_warm_yield_to_draws(void);
/** @brief Launch items claimed in order, or completed out of order by the game's registration queue. */
typedef struct nvn_warm_cursor {
    uint32_t next, total, recorded;
    bool *credited;
} nvn_warm_cursor;
/** @brief Credits a registered program at launch index i once, unless the sequential pass already took it. */
bool nvn_warm_credit(nvn_warm_cursor *cursor, uint32_t i);
/** @brief Next launch index not already credited to a registered program, then the background indices. */
uint32_t nvn_warm_next(nvn_warm_cursor *cursor);
/** @brief NVNdepthMode and NVNwindowOriginMode of the last device initialized (nvn_dev.c). */
uint32_t nvn_device_depth_mode(void);
uint32_t nvn_device_origin_mode(void);
/**
 * @brief Counts one guest frame for a texture the game presented through
 * NVN2 and, when unpaced, advances the input script by the present interval.
 */
void nvn_frame_presented(uint32_t interval);
/** @brief True when NVN should bypass present pacing. */
bool nvn_unpaced(void);
/** @brief NVNwindowOriginMode: lower left (the default) or upper left. */
#define NVN_ORIGIN_LOWER_LEFT 0u
#define NVN_ORIGIN_UPPER_LEFT 1u
/**
 * @brief The host viewport (x, y, width, height in out) of NVN viewport v
 * on a render area height rows tall.
 *
 * The driver programs the viewport scale and offset as x + w/2 +- w/2 and
 * y + h/2 + s h/2 with s = -1 in upper-left origin mode and +1 in
 * lower-left mode, where the hardware counts rows from the bottom; either
 * way clip-space +y lands on the image's first row in memory. Vulkan maps
 * +y to the last row, so the host viewport has a negative height.
 */
void nvn_window_viewport(uint32_t origin, uint32_t height, const float v[4], float out[4]);
/** @brief The first memory row of a window rectangle at y, h rows tall, on a render area height rows tall. */
int64_t nvn_window_top(uint32_t origin, uint32_t height, int64_t y, int64_t h);
/** @brief The number of programs in the build's shader table (0 without one). */
uint32_t nvn_shader_count(void);
bool nvn_shader_trained_count(uint32_t *count);
/** @brief Writes the key (hex) at warm-up position i; false past the end. */
bool nvn_shader_key_at(uint32_t i, char key[65]);
/** @brief Finds a registered program’s warm-up position in the table opened by nvn_shader_count. */
bool nvn_shader_index(const char *key, uint32_t *index);
/** @brief The SHA-256 (hex) of the shader table's index, which names its contents; false without a table. */
bool nvn_shader_table_hash(char hex[65]);
/**
 * @brief Whether the shader tables were made by the translator the build expects (see rl_nvn_set_table_stamp). The
 * first call logs the table's stamp; a mismatch, or a table with no stamp, is false with the report in why, unless
 * RELIFT_NVN_TABLE_STAMP=allow, which logs a warning instead. True when the build expects no stamp. Then the tables'
 * device (table.device) must offer nothing this run's device.json lacks (nvn_fit_compare), else false with the
 * missing features in why, unless RELIFT_NVN_TABLE_DEVICE=allow. Descriptor layouts must always agree.
 */
bool nvn_shader_stamp_check(char *why, size_t why_n);
/** @brief How a table's device (its table.device) and this run's device (its device.json) compare (nvn_fit.c). */
typedef struct nvn_fit {
    /** @brief Incompatible features and layouts, as a list, and how many. */
    char missing[1024];
    unsigned missing_count;
    /** @brief A descriptor layout disagreement cannot be overridden like a driver feature. */
    bool layout_mismatch;
    /** @brief The other differences, which do not stop a run, and how many. */
    char other[1024];
    unsigned other_count;
    /** @brief Each device's name and driver, as "<name> (<driver>)". */
    char table_device[200], this_device[200];
} nvn_fit;
/**
 * @brief Compares the device description a table was made for (table_json) with this run's (device_json), both the
 * JSON nvn_vk.c writes to device.json, into out; returns out->missing_count, the features, extensions, subgroup
 * stages or operations and limits the table's device had that this one lacks (see nvn_fit.c).
 */
unsigned nvn_fit_compare(const char *table_json, const char *device_json, nvn_fit *out);
/** @brief The run reads the native-math shader tables (gpu.math is native). */
bool nvn_shader_math_native(void);
/** @brief The file name stem of the tables the run reads: "table" or "table-native". */
const char *nvn_shader_table_base(void);
/** @brief Picks the tables again at their next use, from the gpu.math setting then (for tests: a run picks once). */
void nvn_shader_tables_repick(void);
/** @brief The translation of the program with key (malloc'd SPIR-V words), or NULL. */
uint32_t *nvn_shader_spirv(const char *key, size_t *words);
/** @brief An interface record of a translation (relift build's "RLSPI006" table). */
typedef struct nvn_iface_rec {
    /** @brief NVN_IFACE_*. */
    uint32_t kind;
    /** @brief The constant bank and byte offset of the bound texture handle. */
    uint32_t bank, offset;
    /** @brief The specialization constant id (kinds and dims). */
    uint32_t spec;
} nvn_iface_rec;
/** @brief Record kinds: a bound handle's numeric kind constant, its dimension constant, guest memory reads, a bound handle. */
#define NVN_IFACE_TEXTURE_KIND 0u
#define NVN_IFACE_TEXTURE_DIM 1u
#define NVN_IFACE_GLOBAL_MEMORY 2u
#define NVN_IFACE_TEXTURE 3u
/** @brief Record kinds of a task or mesh program's pipeline (see nvn_mesh_info). */
#define NVN_IFACE_MESH 4u
#define NVN_IFACE_MESH_LIMITS 5u
#define NVN_IFACE_MESH_RECORD 6u
/**
 * @brief What relift build's translation of a task or mesh program says of its pipeline: the stage (6 or 7), whether
 * the native back end (VK_EXT_mesh_shader) draws it, else the compute back end does, whether that draw is indexed,
 * the guest workgroups its compute workgroups run, the output limits and topology (1 points, 2 lines, 3 triangles),
 * the stage buffer, mesh record and index words, and the task and mesh workgroup sizes. first_tasks: a native
 * program whose first task is c[0]'s plus, when the push constants' first-task address is not 0, the u32 there
 * at 4 * DrawIndex (the translator's Interface::first_task_array), which an indirect draw on the device needs.
 */
typedef struct nvn_mesh_info {
    bool present, native, indexed, first_tasks;
    uint32_t stage, slots, topology, max_vertices, max_primitives, payload_words, record_words, index_words;
    uint32_t task_lanes, mesh_lanes;
} nvn_mesh_info;
/** @brief The pipeline the n records say a task or mesh program has; false when they say none. */
bool nvn_mesh_info_of(const nvn_iface_rec *recs, uint32_t n, nvn_mesh_info *out);
/**
 * @brief The shader table key of the compute back end's helper program of kind ("scan" or "vertex") for the mesh
 * program with key (relift build writes the helpers under keys made from the mesh program's).
 */
void nvn_shader_helper_key(const char *kind, const char *key, char helper_key[65]);
/**
 * @brief The key (hex) of geometry program key translated for input primitive name ("points", "lines", "lines
 * adjacency" or "triangles adjacency"): the SHA-256 of "relift gs input <name>" and the key, as the table's
 * gs_input_key makes it.
 */
void nvn_shader_gs_key(const char *name, const char *key, char gs_key[65]);
/**
 * @brief Record kind: the program stores or does atomic read-modify-writes through 64-bit global addresses; bank 1 when
 * each such write also marks its page in the written-page bitmap (nvn_mirror_written_pages_address); the offset holds
 * the paths whose writes mark no page (NVN_UNMARKED_*).
 */
#define NVN_IFACE_GLOBAL_STORE 7u
/** @brief NVN_IFACE_GLOBAL_STORE paths without marks: stores and atomics through a buffer device address. */
#define NVN_UNMARKED_ADDRESS 1u
/** @brief Stores and atomics through a storage buffer slot the stage's slot search found. */
#define NVN_UNMARKED_SLOT 2u
/** @brief Stores and atomics through the memory pool table's descriptor. */
#define NVN_UNMARKED_POOL 4u
/** @brief Stores and atomics through the guest memory segments (a host without buffer device addresses). */
#define NVN_UNMARKED_SEGMENT 8u
/**
 * @brief Record kind: the program stores or does atomic read-modify-writes through its storage slot or compute base
 * descriptors; bank 1 when each such write also marks its pages in the written-page bitmap.
 */
#define NVN_IFACE_BOUND_STORE 18u
/**
 * @brief Record kind: the program's stores and atomics through the address that is the 64-bit c[0] word at the byte in
 * bank's low 16 bits plus the 64-bit word of the bank in its bits 16..23 at byte offset write only the bytes from
 * that address plus the low 16 bits of spec to it plus the high 16 bits (both signed, inclusive). The
 * NVN_IFACE_GLOBAL_STORE record's spec is 1 when these records hold every such store of the program.
 */
#define NVN_IFACE_STORE_RANGE 19u
/**
 * @brief Record kind: the program's stores and atomics through the address that is the 64-bit c[0] word at a byte plus
 * a 32-bit offset affine in the workgroup and thread ids. Each entry is five records in a row, each with the c[0] byte
 * in bank's low 16 bits and the part (0..4) in its bits 16..23, offset and spec two signed 32-bit words: part 0 the
 * least and greatest constant k of the offset, part 1 the lowest and highest byte (inclusive) past the base plus
 * sum(stride * id) a write reaches, parts 2..4 the strides of ctaid x, y, z then tid x, y, z in pairs. The offset is
 * sum(stride * id) + k modulo 2^32, so an entry holds only for a dispatch whose ids keep it in [0, 2^32)
 * (nvn_store_ranges). The NVN_IFACE_GLOBAL_STORE record's spec is 1 when these and the NVN_IFACE_STORE_RANGE records
 * hold every such store of the program.
 */
#define NVN_IFACE_STORE_AFFINE 24u
/**
 * @brief Record kind: a compute program's loads through the address that is the 64-bit c[0] word at the byte in bank
 * plus a constant read only the bytes from that address plus offset to it plus spec (both signed 32-bit, inclusive).
 * The NVN_IFACE_GLOBAL_MEMORY record's bank is 1 when these and the NVN_IFACE_LOAD_AFFINE records hold every load
 * through a built address the program makes (nvn_load_ranges).
 */
#define NVN_IFACE_LOAD_RANGE 25u
/** @brief Record kind: a compute program's loads through a c[0] base plus an offset affine in the ids, five records
 * per entry laid out as NVN_IFACE_STORE_AFFINE's. */
#define NVN_IFACE_LOAD_AFFINE 26u
#define NVN_IFACE_BOUND_IMAGE 27u
/**
 * @brief Record kind: every load, store and atomic of a compute program through the descriptor of its base at the c[0]
 * byte in bank reaches only the bytes from the base plus offset to the base plus spec (both signed 32-bit, inclusive).
 */
#define NVN_IFACE_BASE_RANGE 20u
/** @brief Record kind: the program reads or writes a texture or image whose handle comes from a register. */
#define NVN_IFACE_BINDLESS 8u
/** @brief Record kind: the program reads a texture handle from a register, which can name any registered texture. */
#define NVN_IFACE_REGISTER_HANDLES 10u
/** @brief Interface record: the program reaches storage buffer slot bank (the record's second word) of its stage through the slot array. */
#define NVN_IFACE_STORAGE_SLOT 11u
/**
 * @brief Record kind: handles in registers are loaded from constant bank `bank` at byte `offset`, or with `spec` 1 from
 * any word from there to the bank's end (see nvn_texset_bind_words).
 */
#define NVN_IFACE_HANDLE_SOURCE 9u
/**
 * @brief Record kind: a handle in a register is loaded from the word of storage buffer slot `bank` of the program's
 * stage at the offset the next `offset` NVN_IFACE_HANDLE_OP records compute (gpus/nv tex::HandleLoad).
 */
#define NVN_IFACE_HANDLE_LOAD 40u
/** @brief Record kind: one op of an NVN_IFACE_HANDLE_LOAD offset: code in `bank`, operands in `offset` and `spec`. */
#define NVN_IFACE_HANDLE_OP 41u
/** @brief Record kind: some handle in a register comes from a source no record names. */
#define NVN_IFACE_HANDLE_UNTRACED 42u
/** @brief NVN_IFACE_HANDLE_OP codes (gpus/nv's HOP_*). */
enum { NVN_HOP_IMM, NVN_HOP_CBUF, NVN_HOP_LOP3, NVN_HOP_ADD, NVN_HOP_NEG, NVN_HOP_SHL, NVN_HOP_MUL, NVN_HOP_UNION, NVN_HOP_ANY };
/** @brief Record kind: the program reads or writes the storage image array at binding `bank` of the texture set. */
#define NVN_IFACE_IMAGE_BINDING 12u
/**
 * @brief Record kind: the translation is in trace mode (relift shaders --trace) and writes a trace buffer of `bank`
 * words at set NVN_TRACE_SET binding NVN_TRACE_BINDING (the translator's TRACE_BINDING in GUEST_MEMORY_SET).
 */
#define NVN_IFACE_TRACE 13u
/**
 * @brief Record kind: a CUDA kernel declares `bank` bytes of static shared memory (its cubin's .nv.shared section; a
 * launch adds its dynamic shared bytes), and its constant shared accesses reach `offset` bytes past them (0 when they
 * fit).
 */
#define NVN_IFACE_SHARED_DECLARED 14u
/** @brief Record kind: the program is the CUDA kernel whose symbol name has the FNV-1a hash `bank` (nvn_kernel_name_hash). */
#define NVN_IFACE_KERNEL_NAME 23u
#define NVN_IFACE_KERNEL_BYTES 28u

/** @brief The 32-bit FNV-1a hash of a CUDA kernel's symbol name, as NVN_IFACE_KERNEL_NAME records hold it. */
static inline uint32_t nvn_kernel_name_hash(const char *name)
{
    uint32_t h = 0x811c9dc5u;
    for (; *name; name++)
        h = (h ^ (uint8_t)*name) * 0x01000193u;
    return h;
}

bool nvn_shader_find_kernel(const char *name, char key[65]);
bool nvn_shader_resolve_kernel(const char *name, char key[65], char *why, size_t why_n);
bool nvn_xlate_missing_kernel(const char *name, char key[65], char *why, size_t why_n);
/** @brief The descriptor set and binding of a trace-mode translation's trace buffer. */
#define NVN_TRACE_SET 3u
#define NVN_TRACE_BINDING 7u
/**
 * @brief Record kind: the program captures transform feedback buffer `bank` with `offset` bytes per vertex, from
 * vertex stream `spec` (the table's RECORD_XFB; 13 and 14 are other records).
 */
#define NVN_IFACE_XFB 15u
/** @brief Record kind: the program captures through memory, `bank` bytes a record, `offset` records an input primitive. */
#define NVN_IFACE_XFB_MEMORY 16u
/**
 * @brief Record kind: the program is a geometry program run as a compute shader (the table's RECORD_GS_COMPUTE):
 * `bank` words in a row of its rasterized output, `offset` vertices an invocation may emit, and in `spec` the output
 * topology (1 point list, 6 line strip, 7 triangle strip) in the low byte and the invocations an input primitive
 * runs over it.
 */
#define NVN_IFACE_GS_COMPUTE 21u
/** @brief Record kind: every store and atomic of the compute program sets its written-word mask bits (the table's RECORD_WORD_MASK). */
#define NVN_IFACE_WORD_MASK 22u
/** @brief Record kind: memory capture buffer `bank`'s words from `offset` take the four select bytes of `spec`. */
#define NVN_IFACE_XFB_SELECT 17u
/**
 * @brief Record kind: the fragment program holds a Maxwell ordered pixel lock (the table's RECORD_INTERLOCK). Without
 * PixelInterlockOrderedEXT in its translation, each draw of it is split into one render pass per primitive, in order.
 */
#define NVN_IFACE_INTERLOCK 29u
/**
 * @brief The storage image arrays the programs of the shader table use, as bits (binding - 32) / 8 * 6 + (binding - 32)
 * % 8 of *used; false when the table records none (a table without such records, or no table), and then every array
 * counts as used.
 */
bool nvn_shader_image_arrays(uint64_t *used);
/**
 * @brief Copies up to max interface records of the translation with key to out (out may be NULL) and returns how
 * many it has, which may be more than max (0 without an entry).
 */
uint32_t nvn_shader_iface(const char *key, nvn_iface_rec *out, uint32_t max);
/** @brief Shader stages a program holds. */
#define NVN_PROGRAM_STAGES 8u
/** @brief Guest memory imported as a host Vulkan buffer (nvn_vk.c); handles kept opaque here. */
typedef struct nvn_import {
    void *buf, *memory;
    /** @brief The buffer's device address: the GPU address the game sees for the memory. */
    uint64_t gpu;
    /** @brief The buffer's and the memory's opaque capture addresses (0 without address replay): what takes the address back. */
    uint64_t buf_opaque, mem_opaque;
    /**
     * @brief The memory is driver memory mapped over the guest range [place_guest, place_guest + place_size) in place of
     * the guest's own pages (nvn_vk_place), not guest pages imported.
     */
    bool placed;
    /** @brief An import whose range is in the placements' list for watch stamps (RELIFT_NVN_IMPORT_STAMPS). */
    bool stamped;
    /**
     * @brief The device writes guest pages through it in place (an import or a placement, not a mirror): counted
     * while it lives, as memory a store through a built address can reach without a page mark (nvn_vk_mark_store).
     */
    bool direct;
    uint64_t place_guest, place_size;
    /** @brief The guest range of a host-pointer import, whose watched pages stay writable (nvn_watch_import); 0 for none. */
    uint64_t imp_guest, imp_size;
    /** @brief Whether the import's pages were given to nvn_watch_import (a host that revalidates imports). */
    bool imp_watched;
} nvn_import;
/**
 * @brief Imports size guest bytes at guest as a buffer whose device address is
 * the GPU address (host Vulkan up first). Each import of the same bytes gets
 * addresses of its own over the same pages, except that again, the import
 * of the same bytes that was freed, has its address taken back when the host
 * can (a console's driver gives a pool that is created again the address it
 * had); NULL asks for no address in particular.
 */
bool nvn_vk_import(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out);
/**
 * @brief Releases an import whose span is already out of the pool table while work recorded before may still read it
 * (a kept import the guest discards or a pool over it replaces): its buffer and memory go once every batch up to the one
 * being recorded at the release has finished (nvn_vk_late_drain), not before. A placement goes at once, as before.
 */
/** @brief Live host-pointer imports and their bytes, kept or not. */
void nvn_vk_imports_live(uint64_t *count, uint64_t *bytes);
/** @brief Whether the host driver revalidates every userptr import per submit (RADV/amdgpu); see nvn_vk.c. */
bool nvn_vk_import_revalidates(void);
/** @brief Test hook: -1 asks the driver, 0 or 1 forces nvn_vk_import_revalidates. */
void nvn_import_revalidates_force(int on);
/** @brief Tests: whether new host-pointer imports are watched by write marks (1), not (0), or as the host needs (-1). */
void nvn_import_watch_force(int on);
/** @brief nvn_vk_import_revalidates without bringing Vulkan up (false before bring-up); safe inside bring-up. */
bool nvn_vk_import_revalidates_now(void);
/** @brief For tests: pool_back's view of capture replay (1 or 0; -1 asks the device). */
void nvn_pool_replay_force(int on);
void nvn_vk_unimport_late(nvn_import *im);
/** @brief Frees the late imports whose batches have finished; the replay calls it as each batch begins. */
void nvn_vk_late_drain(void);
/** @brief Late imports not freed yet, and how many were freed so far (tests). */
uint32_t nvn_vk_late_count(void);
uint64_t nvn_vk_late_freed(void);
/**
 * @brief The lock over allocations with capture-replay device addresses (imports, nvn_mirror_make_at): held from
 * freeing an import to taking its address again, no other allocation takes the address. Recursive.
 */
void nvn_vk_replay_va_lock(void);
void nvn_vk_replay_va_unlock(void);
/**
 * @brief Gives guest [guest, guest + size) a device buffer by placed mapping (VK_EXT_map_memory_placed): driver memory
 * that takes the range's bytes is mapped at the range's own host address, so the game's CPU and the device share its
 * pages as they do an import's. The range must be the game's own readable and writable pages (the caller checks); false
 * when the device has no placed mapping or the range is not aligned to its placement.
 */
bool nvn_vk_place(uint64_t guest, uint64_t size, nvn_import *out);
/** @brief Whether the device maps memory in place (VK_EXT_map_memory_placed with unmap reserve). */
bool nvn_vk_can_place(void);
/** @brief Tests: register consecutive host pages, stamp a GPU write to the last, then unregister them. */
void nvn_vk_placement_check(uint64_t guest, uint64_t page, uint32_t count);
/** @brief Waits until every batch is on the queue and the device is idle. */
void nvn_vk_wait_idle(void);
/**
 * @brief Calls each with every page number set in the written-page bitmap (a GPU page number modulo the bitmap's
 * size) and clears it; for placed pools, whose GPU writes no readback brings to the CPU.
 * Returns false if the bitmap cannot be read, without consuming marks or calling each.
 */
bool nvn_mirror_marks_take(void (*each)(uint64_t gpu_page, void *user), void *user);
extern uint64_t nvn_dbg_lo, nvn_dbg_hi;
void nvn_dbg_hit(const char *what, uint64_t at, uint64_t size);
/**
 * @brief Frees an import or a placement. A placement's range gets ordinary guest pages back: with its bytes when keep is
 * set, as zero pages otherwise (the guest discards them).
 */
void nvn_vk_unimport_keep(nvn_import *im, bool keep);
/** @brief Whether the host gives an import the device address of an earlier one (host Vulkan up first). */
bool nvn_vk_address_replay(void);
/** @brief nvn_vk_address_replay as known now, without bringing host Vulkan up (for bring-up's own device.json). */
bool nvn_vk_address_replay_now(void);
/** @brief Frees an import (waits for the device). */
void nvn_vk_unimport(nvn_import *im);
/** @brief Imports of finalized pools kept for a pool made again over the same bytes (nvn_dev.c). */
uint32_t nvn_pools_kept(void);
/**
 * @brief Makes a device buffer of size bytes whose device address is the GPU address, kept equal to the size guest
 * bytes at guest (nvn_mirror.c), for a host that cannot import guest pages. False when the device refuses.
 */
bool nvn_mirror_make(uint64_t guest, uint64_t size, nvn_import *out);
bool nvn_mirror_back(const void *buffer, uint64_t guest, uint64_t size);
bool nvn_mirror_sparse_anywhere(void);
bool nvn_mirror_resident(const void *buffer, uint64_t guest, uint64_t size);
/**
 * @brief nvn_mirror_make at the device address of again, a freed import of the same bytes: the mirror's buffer and
 * memory are made with again's opaque capture addresses (host address replay), and out keeps its own for a later take
 * back. False when the host has no address replay, again has no memory capture address (a buffer's may be 0), or
 * the device refuses; out->gpu may still differ from again->gpu (the replay is not promised across memory kinds),
 * which the caller checks.
 * Callers hold nvn_vk_replay_va_lock from freeing again through this.
 */
bool nvn_mirror_make_at(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out);
/**
 * @brief The pool span holding GPU address gpu: its guest base, its size and where its bytes live (rl_gpumem_where).
 * False when no span holds it.
 */
bool nvn_pool_find(uint64_t gpu, uint64_t *memory, uint64_t *size, uint32_t *where);
/** @brief nvn_pool_find for a guest address: the span whose guest bytes hold it. */
bool nvn_pool_find_guest(uint64_t guest, uint64_t *memory, uint64_t *size, uint32_t *where);
/** @brief Whether any pool is mirrored (nvn_mirror.c). */
bool nvn_mirror_any(void);
/**
 * @brief A take, on the guest's thread where the console's driver sees the work (a queue submit, a CPU event signal):
 * the pages of mirrors tracked by write marks that the guest wrote since the last take are found from their marks
 * and dirtied, so the next sync uploads them before any GPU work recorded after it. A CPU write after the take
 * reaches the device at the next one (or a sync after the next take), as an unsynchronized write may on the console.
 */
void nvn_mirror_take(void);
/** @brief Takes made so far (nvn_mirror_take, with a mirror tracked by marks). */
uint64_t nvn_mirror_takes(void);
/** @brief For tests: 1 tracks new mirrors by write marks, 0 by faults, -1 back to RELIFT_NVN_MIRROR_FAULTS. */
void nvn_mirror_marks_force(int on);
/** @brief Whether RELIFT_NVN_MIRROR_POOLS picks pools to mirror (nvn_dev.c): a list or auto, even an empty one. */
bool nvn_mirror_pools_active(void);
/**
 * @brief Whether this run keeps pools as device mirrors (nvn_dev.c): the host cannot import guest memory
 * (host_import false), nvn.memory is mirror or placed (a pool that cannot be placed is mirrored), or
 * RELIFT_NVN_MIRROR_POOLS picks pools, or imported pools a program stores to move to mirrors (host address replay,
 * RELIFT_NVN_MIGRATE not 0). device.json's guestMemoryMirrored, so the tables made for the run mark the
 * pages their stores write.
 */
bool nvn_pools_may_mirror(bool host_import);
/** @brief Whether RELIFT_NVN_MIRROR_POOLS picks a pool over guest [memory, memory + size): it overlaps a listed range. */
bool nvn_mirror_pools_selects(uint64_t memory, uint64_t size);
/** @brief Reads RELIFT_NVN_MIRROR_POOLS from value instead of the environment (NULL: read the environment again), for tests. */
void nvn_mirror_pools_force(const char *value);
/** @brief One pool's RELIFT_NVN_POOL_USE counts since the last take, and its sums over the run. */
typedef struct nvn_pool_use {
    uint64_t guest, size;
    const char *backend;
    uint64_t reads, read_bytes, writes, faults, pages;
    uint64_t t_reads, t_pages, t_presents;
} nvn_pool_use;
/** @brief Whether RELIFT_NVN_POOL_USE is on: per pool GPU and CPU use counts and a ranking per report. */
bool nvn_pool_use_on(void);
/** @brief Whether RELIFT_NVN_POOL_USE also tracks CPU writes (=1; =gpu counts the GPU side only). */
bool nvn_pool_use_cpu_on(void);
/** @brief Sets RELIFT_NVN_POOL_USE as if read from the environment and forgets the counts, for tests. */
void nvn_pool_use_force(int on);
/** @brief A draw or dispatch binds size bytes at GPU address gpu for reading: counted on the pool that holds it. */
void nvn_pool_use_read(uint64_t gpu, uint64_t size);
/** @brief A draw or dispatch binds the bytes at gpu as storage its program may write: counted on the pool. */
void nvn_pool_use_write(uint64_t gpu);
/**
 * @brief A draw or dispatch binds the bytes at gpu as storage its program stores to: an imported pool there that
 * nvn_pool_wants_mirror picks is moved to a mirror at its GPU address at the next batch boundary (nvn_dev.c).
 */
void nvn_pool_stored(uint64_t gpu);
#ifdef RL_CHECKS
/** Model a shader store on a fill and request the migration boundary without address replay. */
extern uint64_t nvn_test_store_gpu;
#endif
/** @brief How many times nvn_pool_stored read its setting: only for a span not decided yet (for tests). */
uint64_t nvn_pool_stored_setting_reads(void);
/**
 * @brief The rule: whether an imported pool with NVN flags flags and size bytes that a program stores to is moved to
 * a mirror in device memory. Not for a CPU-uncached pool (the CPU streams into it).
 */
bool nvn_pool_wants_mirror(uint32_t flags, uint64_t size);
/** @brief Whether a pool is wanted as a mirror and not moved yet (cheap; the replay checks it after each command). */
bool nvn_pool_migrations_due(void);
/**
 * @brief On the replay thread with no batch recording: waits for the device and moves the wanted pools to mirrors at
 * their GPU addresses. False when a pool lost its address (the replay stops).
 */
bool nvn_pool_migrate_due(void);
/** @brief Pools moved to mirrors, and wanted ones left imported, so far. */
void nvn_pool_migrate_counts(uint64_t *moved, uint64_t *kept);
/** @brief For tests: 1 moves pools, 0 not, -1 reads RELIFT_NVN_MIGRATE again. */
void nvn_pool_migrate_force(int on);
/** @brief For tests: a move's mirror is taken as made at another address, so the import takes the address back. */
void nvn_pool_migrate_fail_force(bool on);
/** @brief A draw or dispatch binds the pool table (table), or stores through addresses it builds (anywhere). */
void nvn_pool_use_wide(bool table, bool anywhere);
/** @brief Once per present: counts the present on each pool and arms the imported pools' tracking again. */
void nvn_pool_use_present(void);
/**
 * @brief Takes the counts of every pool (live ones and finalized ones with reads) into out (up to cap; the count is
 * returned) and starts them again; the run's sums go on.
 */
uint32_t nvn_pool_use_get(nvn_pool_use *out, uint32_t cap);
/** @brief Takes the pool table binds and stores-anywhere counts since the last take. */
void nvn_pool_use_wide_get(uint64_t *table, uint64_t *anywhere);
/**
 * @brief The auto rule: a pool the GPU read (any binding over the run) whose CPU writes opened at most
 * RELIFT_NVN_MIRROR_AUTO_PAGES host pages per present on average over the presents it lived (default 16).
 */
bool nvn_pool_use_auto(const nvn_pool_use *u);
/**
 * @brief The report line of RELIFT_NVN_POOL_USE: the pools ranked by GPU reads per present with their writes and CPU
 * pages, then the auto picks as a RELIFT_NVN_MIRROR_POOLS list, written to RELIFT_NVN_POOL_USE_FILE when it is set.
 */
void nvn_pool_use_report(double frames);
/**
 * @brief Names the pool spans that hold GPU address gpu: guest base, size, backend (import, mirror, placed,
 * virtual-import, virtual-alias, none) and the offset, for the dispatch log.
 */
size_t nvn_pool_name(uint64_t gpu, char *out, size_t n);
/** @brief Frees a mirror made by nvn_mirror_make (waits for the device). */
void nvn_mirror_free(nvn_import *im);
/** @brief Removes a kept mirror now but retires its device objects after the next batch finishes. */
void nvn_mirror_free_late(nvn_import *im);
/** @brief Sets RELIFT_NVN_MIRROR_KEEP as if read from the environment (-1: read it again), for tests. */
void nvn_mirror_keep_force(int on);
/** @brief Test hook: forces the kept-import bound to bytes; -1 goes back to RELIFT_NVN_KEPT_MAX or the default. */
void nvn_kept_max_force(int64_t bytes);
/** @brief Whether the buffer is a mirror's: its bytes are the guest's only once nvn_mirror_sync recorded the copies. */
bool nvn_mirror_buffer(const void *buf);
/** @brief Whether the memory check (RELIFT_NVN_MEM_CHECK) is on. */
bool nvn_mirror_check_on(void);
/**
 * @brief The memory check at a bind of [guest, guest + size) through buffer buf: when buf is a mirror's, counts a
 * stale mirror range (a page of it dirtied before the last sync and not uploaded by it).
 */
void nvn_mirror_check_bind(const void *buf, uint64_t guest, uint64_t size);
/** @brief Whether the host device can import guest pages (VK_EXT_external_memory_host). */
bool nvn_vk_can_import(void);
/**
 * @brief Notes that the device may have written the size bytes at GPU address gpu, so that when the batch completes
 * they are copied to guest memory. Nothing for an address outside the mirrors.
 */
void nvn_mirror_written(uint64_t gpu, uint64_t size);
/**
 * @brief What noted mirror bytes as written, for the per-present split of the readback (nvn_mirror_why): a draw's
 * storage slot, a dispatch's storage buffer, a compute base's span, a copy into pool memory, a buffer texture's
 * storage, a ClearBuffer fill, an UpdateUniformBuffer write, a draw's transform feedback captured into a pool by the
 * device, a page the written-page bitmap marked, every mirror (nvn_mirror_written_all), anything else.
 */
enum {
    NVN_MW_SLOT,
    NVN_MW_STORAGE,
    NVN_MW_BASE,
    NVN_MW_COPY,
    NVN_MW_TEXTURE,
    NVN_MW_FILL,
    NVN_MW_UNIFORM,
    NVN_MW_XFB,
    NVN_MW_MARKED,
    NVN_MW_ALL,
    NVN_MW_OTHER,
    NVN_MW_CAUSES
};
/** @brief nvn_mirror_written for cause (NVN_MW_*). */
void nvn_mirror_written_by(uint64_t gpu, uint64_t size, int cause);
/**
 * @brief A storing program's binding [gpu, gpu + size) for the readback (cause NVN_MW_*): when every write the program
 * makes marks its pages (marked), nothing is noted, the written-page bitmap names the pages the readback copies;
 * otherwise the whole binding is noted, as a fallback. Counted in nvn_mirror_why where the binding is in a mirror.
 */
void nvn_mirror_binding_by(uint64_t gpu, uint64_t size, int cause, bool marked);
/**
 * @brief Where the mirror's bytes went, so far: per NVN_MW_* cause the bytes noted as written (before overlaps
 * merge) and the bytes read back (a merged span counts for the cause of its lowest piece); the bytes uploaded for
 * mirrors new (their zero pages skipped) and for pages written; the bytes a map change made dirty and how many such
 * ranges; and the tracker faults the landing of readbacks took (each makes its group of pages dirty for upload).
 */
typedef struct nvn_mirror_why {
    uint64_t noted[NVN_MW_CAUSES], read[NVN_MW_CAUSES];
    uint64_t up_fresh, up_written;
    uint64_t map_dirtied, map_mirrors;
    uint64_t land_faults;
    /**
     * @brief Bindings in a mirror of programs that store (nvn_mirror_binding_by): those whose writes all mark their
     * pages, read back by the bitmap, and those read back whole (fallback, with fallback_bytes noted).
     */
    uint64_t bind_marked, bind_fallback, fallback_bytes;
} nvn_mirror_why;
/** @brief The nvn_mirror_why counts so far into *out. */
void nvn_mirror_why_take(nvn_mirror_why *out);
/** @brief As nvn_mirror_written, for guest bytes (a buffer texture's storage the device wrote). */
void nvn_mirror_written_guest(uint64_t guest, uint64_t size);
/**
 * @brief Notes every byte of every mirror as possibly written by the batch being recorded: a program stores through
 * addresses it builds itself and does not mark the pages it writes. When the batch completes every mirror is read
 * back and the pages that differ are copied to guest memory, before the guest can read them. Counted
 * (nvn_mirror_all_stats); with only small pools mirrored the readback is small. The first call for each program key
 * of a run logs a warning naming the key, the stage and the paths whose writes lack marks (unmarked, NVN_UNMARKED_*).
 */
void nvn_mirror_written_all(const char *key, uint32_t stage, uint32_t unmarked);
/**
 * @brief The nvn_mirror_written_all counts so far: the calls (draws and dispatches that took it), the batches whose
 * readback it widened, and the bytes those readbacks copied from the device.
 */
void nvn_mirror_all_stats(uint64_t *calls, uint64_t *batches, uint64_t *read);
/** @brief Whether any byte of guest [guest, guest + size) is in a mirror (a pool whose bytes reach the device by copies). */
bool nvn_mirror_guest(uint64_t guest, uint64_t size);
/** @brief Staging chunks the mirror has made so far, for tests: uploads reuse their chunks from batch to batch. */
uint64_t nvn_mirror_staging_made(void);
/**
 * @brief Notes that the batch being recorded runs a program that marks the pages it stores to in the written-page
 * bitmap (NVN_IFACE_GLOBAL_STORE with marks): when the batch completes, the mirror pages marked are noted as written.
 */
void nvn_mirror_written_marked(void);
/**
 * @brief The device address of the written-page bitmap, made the first time, which every draw and dispatch pushes to
 * the programs that mark pages, also when no pool is mirrored (a table made for a mirroring device on a device that
 * places pools marks pages all the same); 0 (logged) when the device cannot make it.
 */
uint64_t nvn_mirror_written_pages_address(void);
/** @brief The guest address of GPU address gpu (an address in a memory pool), or gpu when no pool holds it. */
uint64_t nvn_gpu_guest(uint64_t gpu);
/**
 * @brief Writes at most n bytes (NUL-terminated) naming what holds GPU address gpu: the live pool spans that hold it,
 * the freed ones that held it, else the nearest spans below and above. Returns the length it wanted.
 */
size_t nvn_gpu_describe(uint64_t gpu, char *out, size_t n);
/** @brief Whether the size bytes at GPU address gpu lie in one imported pool (a program that reads others loses the device). */
bool nvn_gpu_mapped(uint64_t gpu, uint64_t size);
/** @brief This thread's mapping checks that took the pool read lock. */
uint64_t nvn_gpu_mapped_reads(void);
/**
 * @brief The imported buffer (*buf, a VkBuffer) and offset (*off) that hold
 * the size guest bytes at guest; false when no imported pool holds them all.
 */
bool nvn_guest_buffer(uint64_t guest, uint64_t size, void **buf, uint64_t *off);
/** @brief Whole guest-buffer lookups this thread has served without entering the pool lock. */
uint64_t nvn_guest_buffer_fast_hits(void);
/** @brief An imported pool's span: its GPU address and bytes, the guest address of its first byte, its buffer and the guest address of the buffer's first byte. */
typedef struct nvn_span {
    uint64_t gpu, size, memory;
    void *buf;
    uint64_t base;
} nvn_span;
/**
 * @brief The spans of the imported pools (cap of them into out, sorted by GPU address; *n how many there are) and the
 * generation of the span list they are, which nvn_pool_generation returns until the list changes.
 */
uint64_t nvn_pool_spans(nvn_span *out, uint32_t cap, uint32_t *n);
/** @brief Holds and releases the pool table's read lock: pools neither leave nor arrive meanwhile (nvn_dev.c). */
void nvn_pools_hold(void);
void nvn_pools_release(void);
/** @brief nvn_pool_spans with the read lock already held (nvn_pools_hold). */
uint64_t nvn_pool_spans_held(nvn_span *out, uint32_t cap, uint32_t *n);
/** @brief Tests only: called by the pool table's descriptor update between its snapshot of the pools and the update. */
extern void (*nvn_pools_between_hook)(void);
/** @brief The generation of the imported pools' span list: it changes with every pool added or removed. */
uint64_t nvn_pool_generation(void);
/** @brief Counts the pool spans taken away (a subset of nvn_pool_generation's changes). */
uint64_t nvn_pool_cuts(void);
/**
 * @brief The key the kept texture, image and sampler checks are valid for. With RELIFT_NVN_GEN_CUTS=1 it moves only on
 * what can make a kept positive result false (a registration, a texture, sampler or pool object replaced or freed, a
 * pool span taken away), not on a pool made.
 */
uint64_t nvn_valid_key(void);
/** @brief Whether RELIFT_NVN_GEN_CUTS is on. */
bool nvn_gen_cuts_on(void);
/** @brief Forces RELIFT_NVN_GEN_CUTS on (1) or off (0) over the setting and any A/B, or gives it back (-1), for tests. */
void nvn_gen_cuts_set(int on);
/** @brief Whether no pool and no kept import overlaps guest [memory, memory + size). */
bool nvn_pool_init_wait(uint64_t pool, uint64_t memory, uint64_t size);
bool nvn_pool_range_fresh(uint64_t memory, uint64_t size);

/**
 * @brief The imported buffer (*buf) and offset (*off) of the pool that holds the guest byte at guest, the bytes of
 * the pool before it (*before) and from it on (*rest); false when no imported pool holds it.
 */
bool nvn_guest_buffer_rest(uint64_t guest, void **buf, uint64_t *off, uint64_t *before, uint64_t *rest);
/** @brief Compiler data copied at SetShaders: bank c[1] (address and bytes, both 0 for none) and the number of
 * transform feedback buffers the NVN1 control declares. The caller can reuse the control before replay. */
typedef struct nvn_consts {
    uint64_t addr;
    uint32_t size;
    uint8_t xfb_buffers;
    uint8_t mesh_stage;
    char signature[65];
} nvn_consts;
/**
 * @brief The constant bank 1 of the NVN1 program whose code (header) is at code and whose control section is at
 * control: the bytes at the offset the control gives, up to the offset of its end; none when it gives none.
 */
nvn_consts nvn_v1_consts(const uint8_t *mem, uint64_t code, uint64_t control);
/**
 * @brief The code (guest addresses) of the stages of the program at guest
 * address prog (count in *n), or NULL; *consts and *control (when not NULL)
 * get each stage's compiler constants and the guest address of its GLSLC
 * control section (0 for none).
 */
typedef struct nvn_tess_layout {
    uint32_t values[4];
    uint8_t declared;
    bool present, invalid;
} nvn_tess_layout;
nvn_tess_layout nvn_tess_decode(bool v1, bool eval, const uint8_t *control, size_t size);
uint32_t nvn_tess_parameters(nvn_tess_layout control, nvn_tess_layout evaluation);
const uint64_t *nvn_program_code(uint64_t prog, uint32_t *n, const nvn_consts **consts, const uint64_t **control,
                                 const nvn_tess_layout **tess);
/** @brief Test hook: a program object at prog with one stage whose code is at GPU address code. */
bool nvn_program_test_make(uint64_t prog, uint64_t code);
/** @brief A BindProgram of prog was recorded: its stage changes wait for queued replay from now on. */
void nvn_program_bound(uint64_t prog);
/**
 * @brief The sample shading of the program at guest address prog as its last nvnProgramSetShaders took it up: 1
 * forced per sample, 2 forced per fragment, 0 the program's own (which the translation decides: a program reading
 * per-sample values shades per sample on the host as on the console).
 */
uint32_t nvn_program_sample_shading(uint64_t prog);

/** @brief DLSS network procs relift implements (nvn_dlss.c); the builder and parameter procs stay the driver's. */
#define NVN_DLSS_PROCS(X)                                                                                              \
    X(nvnDlssNetworkBuilderGetOptimalSettings)                                                                         \
    X(nvnDlssNetworkBuilderGetStorageSize)                                                                             \
    X(nvnDlssNetworkBuilderSetTextureIDs)                                                                              \
    X(nvnDlssNetworkBuilderGetTextureIDs)                                                                              \
    X(nvnDlssNetworkFinalize)                                                                                          \
    X(nvnDlssNetworkInitialize)                                                                                        \
    X(nvnDlssNetworkResize)

/** @brief Bytes of an NVNdlssParameters, as the driver's setters lay it out (nvnDlssParametersSetDefaults clears them). */
#define NVN_DLSS_PARAMS_BYTES 192u
/** @brief Offsets in NVNdlssParameters of the six texture and view pointer pairs the setters store. */
#define NVN_DLSS_PARAM_TEXTURES 6u
extern const uint8_t nvn_dlss_texture_offsets[NVN_DLSS_PARAM_TEXTURES];

/** @brief An NVNdlssParameters as the evaluation reads it. */
typedef struct nvn_dlss_params {
    /** @brief Guest addresses of the textures and their views (0 for none): input color, output color, motion
     * vectors, depth, bias current color mask, exposure. */
    uint64_t color, color_view, out, out_view, motion, motion_view, depth, depth_view, bias, bias_view, exposure,
        exposure_view;
    float jitter[2], motion_scale[2], pre_exposure;
    bool reset;
    uint32_t evaluation_index;
    /** @brief The input subrectangle's size, and the bases of each subrectangle (x, y). */
    uint32_t in_size[2], color_base[2], depth_base[2], motion_base[2], bias_base[2], out_base[2];
} nvn_dlss_params;

/** @brief Reads raw (NVN_DLSS_PARAMS_BYTES of an NVNdlssParameters) into out. */
void nvn_dlss_params_of(const uint8_t *raw, nvn_dlss_params *out);

/**
 * @brief The driver's nvnDlssNetworkBuilderGetOptimalSettings for an output of width by height and a method: out gets
 * the optimal, smallest and largest render sizes (width, height each).
 */
void nvn_dlss_optimal(uint32_t width, uint32_t height, uint32_t method, uint32_t out[6]);

/** @brief The network and sizes of the last DLSS evaluation: a temporal upscaler's history is only valid for them. */
typedef struct nvn_dlss_seen {
    uint64_t net;
    uint32_t sizes[4];
} nvn_dlss_seen;

/**
 * @brief Whether an evaluation on network net at sizes (input width and height, output width and height) continues
 * the history of the last one in seen (else the history starts again); seen becomes this evaluation.
 */
bool nvn_dlss_continues(nvn_dlss_seen *seen, uint64_t net, const uint32_t sizes[4]);

/**
 * @brief Copies the NVNtextureView at guest address view into out: NVN_VIEW_BYTES bytes, the ones past the first 16 as
 * zeros where the guest cannot read them (a driver with 16-byte views never reads them).
 */
void nvn_view_take(const uint8_t *mem, uint64_t view, uint8_t out[NVN_VIEW_BYTES]);

/** @brief What an NVNtextureView changes about its texture; a field the view leaves alone has its has_ flag false. */
typedef struct nvn_view {
    bool has_levels, has_layers, has_format, has_swizzle, has_ds_mode, has_target;
    int32_t base_level, num_levels, min_layer, num_layers;
    uint32_t format, swizzle[4], ds_mode, target;
} nvn_view;

/**
 * @brief Reads the NVNtextureView whose bytes are view (a copy) through the SDK driver's getters, as a call from
 * the proc running on c. Returns RL_OK, or RL_PENDING, which the caller must return at once. The getters' outputs lie
 * below the copy, never in the view a getter reads: placed right after 16 copied bytes, SDK 11.4.3's GetSwizzle read
 * G, B and A from the R it had just written, and every view's swizzle came back as its R four times.
 */
int nvn_view_read(rl_ctx *c, const uint8_t *mem, const uint8_t view[NVN_VIEW_BYTES], nvn_view *out);
/** @brief Bytes of an NVNtextureView that hold its swizzle (NVN1: one NVNtextureSwizzle per byte, R, G, B, A). */
#define NVN_VIEW_SWIZZLE_AT 12u
/**
 * @brief Drops what an NVN1 view's getters report but the game never asked for: the default 1D target, and the R, R,
 * R, R swizzle the driver reports when the view's swizzle bytes (view, NVN_VIEW_BYTES of them) are all zero.
 */
void nvn_view_settle_target(uint32_t generation, const uint8_t view[NVN_VIEW_BYTES], nvn_view *v);

/** @brief Command buffer procs that are not recorded (nvn_cmd.c). */
#define NVN_CMDBUF_PROCS(X)                                                                                            \
    X(nvnCommandBufferInitialize)                                                                                      \
    X(nvnCommandBufferFinalize)                                                                                        \
    X(nvnCommandBufferAddCommandMemory)                                                                                \
    X(nvnCommandBufferAddControlMemory)                                                                                \
    X(nvnCommandBufferGetCommandMemorySize)                                                                            \
    X(nvnCommandBufferGetCommandMemoryUsed)                                                                            \
    X(nvnCommandBufferGetCommandMemoryFree)                                                                            \
    X(nvnCommandBufferGetControlMemorySize)                                                                            \
    X(nvnCommandBufferGetControlMemoryUsed)                                                                            \
    X(nvnCommandBufferGetControlMemoryFree)                                                                            \
    X(nvnCommandBufferSetCommandMemoryCallbackEnabled)                                                                 \
    X(nvnCommandBufferSetControlMemoryCallbackEnabled)                                                                 \
    X(nvnCommandBufferSetMemoryCallback)                                                                               \
    X(nvnCommandBufferSetMemoryCallbackData)                                                                           \
    X(nvnCommandBufferGetMemoryCallback)                                                                               \
    X(nvnCommandBufferGetMemoryCallbackData)                                                                           \
    X(nvnCommandBufferIsRecording)                                                                                     \
    X(nvnCommandBufferSetRecordingMode)                                                                                \
    X(nvnCommandBufferCopyCommands)                                                                                    \
    X(nvnCommandBufferBeginRecording)                                                                                  \
    X(nvnCommandBufferEndRecording)                                                                                    \
    X(nvnCommandBufferSetCopyRowStride)                                                                                \
    X(nvnCommandBufferSetCopyImageStride)                                                                              \
    X(nvnCommandBufferGetCopyRowStride)                                                                                \
    X(nvnCommandBufferGetCopyImageStride)

/** @brief Command buffer procs recorded as commands (nvn_cmd.c), as X(op, proc). */
#define NVN_RECORDED(X) \
    X(NVN_CMD_BARRIER, nvnCommandBufferBarrier) \
    X(NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, nvnCommandBufferBeginTransformFeedback) \
    X(NVN_CMD_BIND_BLEND_STATE, nvnCommandBufferBindBlendState) \
    X(NVN_CMD_BIND_CHANNEL_MASK_STATE, nvnCommandBufferBindChannelMaskState) \
    X(NVN_CMD_BIND_COLOR_STATE, nvnCommandBufferBindColorState) \
    X(NVN_CMD_BIND_DEPTH_STENCIL_STATE, nvnCommandBufferBindDepthStencilState) \
    X(NVN_CMD_BIND_IMAGE, nvnCommandBufferBindImage) \
    X(NVN_CMD_BIND_MULTISAMPLE_STATE, nvnCommandBufferBindMultisampleState) \
    X(NVN_CMD_BIND_POLYGON_STATE, nvnCommandBufferBindPolygonState) \
    X(NVN_CMD_BIND_PROGRAM, nvnCommandBufferBindProgram) \
    X(NVN_CMD_BIND_STORAGE_BUFFER, nvnCommandBufferBindStorageBuffer) \
    X(NVN_CMD_BIND_TEXTURE, nvnCommandBufferBindTexture) \
    X(NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, nvnCommandBufferBindTransformFeedbackBuffer) \
    X(NVN_CMD_BIND_UNIFORM_BUFFER, nvnCommandBufferBindUniformBuffer) \
    X(NVN_CMD_BIND_UNIFORM_BUFFERS, nvnCommandBufferBindUniformBuffers) \
    X(NVN_CMD_BIND_VERTEX_ATTRIB_STATE, nvnCommandBufferBindVertexAttribState) \
    X(NVN_CMD_BIND_VERTEX_BUFFER, nvnCommandBufferBindVertexBuffer) \
    X(NVN_CMD_BIND_VERTEX_BUFFERS, nvnCommandBufferBindVertexBuffers) \
    X(NVN_CMD_BIND_STORAGE_BUFFERS, nvnCommandBufferBindStorageBuffers) \
    X(NVN_CMD_BIND_TEXTURES, nvnCommandBufferBindTextures) \
    X(NVN_CMD_BIND_SEPARATE_TEXTURE, nvnCommandBufferBindSeparateTexture) \
    X(NVN_CMD_BIND_SEPARATE_SAMPLER, nvnCommandBufferBindSeparateSampler) \
    X(NVN_CMD_BIND_SEPARATE_TEXTURES, nvnCommandBufferBindSeparateTextures) \
    X(NVN_CMD_BIND_SEPARATE_SAMPLERS, nvnCommandBufferBindSeparateSamplers) \
    X(NVN_CMD_BIND_TEXTURES_DEFERRED, nvnCommandBufferBindTexturesDeferred) \
    X(NVN_CMD_BIND_IMAGES_DEFERRED, nvnCommandBufferBindImagesDeferred) \
    X(NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED, nvnCommandBufferBindSeparateTexturesDeferred) \
    X(NVN_CMD_BIND_SEPARATE_SAMPLERS_DEFERRED, nvnCommandBufferBindSeparateSamplersDeferred) \
    X(NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED, nvnCommandBufferBindUniformBuffersDeferred) \
    X(NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED, nvnCommandBufferBindStorageBuffersDeferred) \
    X(NVN_CMD_BIND_IMAGES, nvnCommandBufferBindImages) \
    X(NVN_CMD_BIND_VERTEX_STREAM_STATE, nvnCommandBufferBindVertexStreamState) \
    X(NVN_CMD_CALL_COMMAND, nvnCommandBufferCallCommand) \
    X(NVN_CMD_CALL_COMMANDS, nvnCommandBufferCallCommands) \
    X(NVN_CMD_CLEAR_COLOR, nvnCommandBufferClearColor) \
    X(NVN_CMD_CLEAR_COLORI, nvnCommandBufferClearColori) \
    X(NVN_CMD_CLEAR_COLORUI, nvnCommandBufferClearColorui) \
    X(NVN_CMD_CLEAR_TEXTURE, nvnCommandBufferClearTexture) \
    X(NVN_CMD_CLEAR_TEXTUREI, nvnCommandBufferClearTexturei) \
    X(NVN_CMD_CLEAR_TEXTUREUI, nvnCommandBufferClearTextureui) \
    X(NVN_CMD_CLEAR_DEPTH_STENCIL, nvnCommandBufferClearDepthStencil) \
    X(NVN_CMD_COPY_BUFFER_TO_BUFFER, nvnCommandBufferCopyBufferToBuffer) \
    X(NVN_CMD_UPDATE_UNIFORM_BUFFER, nvnCommandBufferUpdateUniformBuffer) \
    X(NVN_CMD_COPY_BUFFER_TO_TEXTURE, nvnCommandBufferCopyBufferToTexture) \
    X(NVN_CMD_COPY_TEXTURE_TO_BUFFER, nvnCommandBufferCopyTextureToBuffer) \
    X(NVN_CMD_COPY_TEXTURE_TO_TEXTURE, nvnCommandBufferCopyTextureToTexture) \
    X(NVN_CMD_DOWNSAMPLE, nvnCommandBufferDownsample) \
    X(NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW, nvnCommandBufferDownsampleTextureView) \
    X(NVN_CMD_TILED_DOWNSAMPLE, nvnCommandBufferTiledDownsample) \
    X(NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW, nvnCommandBufferTiledDownsampleTextureView) \
    X(NVN_CMD_DISPATCH_COMPUTE, nvnCommandBufferDispatchCompute) \
    X(NVN_CMD_DISPATCH_COMPUTE_INDIRECT, nvnCommandBufferDispatchComputeIndirect) \
    X(NVN_CMD_DRAW_TEXTURE, nvnCommandBufferDrawTexture) \
    X(NVN_CMD_DRAW_ARRAYS, nvnCommandBufferDrawArrays) \
    X(NVN_CMD_DRAW_ARRAYS_INSTANCED, nvnCommandBufferDrawArraysInstanced) \
    X(NVN_CMD_DRAW_ELEMENTS_INSTANCED, nvnCommandBufferDrawElementsInstanced) \
    X(NVN_CMD_DRAW_ELEMENTS, nvnCommandBufferDrawElements) \
    X(NVN_CMD_DRAW_ELEMENTS_BASE_VERTEX, nvnCommandBufferDrawElementsBaseVertex) \
    X(NVN_CMD_DRAW_ARRAYS_INDIRECT, nvnCommandBufferDrawArraysIndirect) \
    X(NVN_CMD_SET_CONSERVATIVE_RASTER_MODE, nvnCommandBufferSetConservativeRasterMode) \
    X(NVN_CMD_DRAW_ELEMENTS_INDIRECT, nvnCommandBufferDrawElementsIndirect) \
    X(NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT, nvnCommandBufferMultiDrawArraysIndirectCount) \
    X(NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT, nvnCommandBufferMultiDrawElementsIndirectCount) \
    X(NVN_CMD_DRAW_MESH_TASKS, nvnCommandBufferDrawMeshTasks) \
    X(NVN_CMD_DRAW_MESH_TASKS_3D, nvnCommandBufferDrawMeshTasks3D) \
    X(NVN_CMD_DRAW_MESH_TASKS_INDIRECT, nvnCommandBufferDrawMeshTasksIndirect) \
    X(NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT, nvnCommandBufferDrawMeshTasks3DIndirect) \
    X(NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT, nvnCommandBufferMultiDrawMeshTasksIndirect) \
    X(NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT, nvnCommandBufferMultiDrawMeshTasksIndirectCount) \
    X(NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT, nvnCommandBufferMultiDrawMeshTasks3DIndirect) \
    X(NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT, nvnCommandBufferMultiDrawMeshTasks3DIndirectCount) \
    X(NVN_CMD_END_TRANSFORM_FEEDBACK, nvnCommandBufferEndTransformFeedback) \
    X(NVN_CMD_PAUSE_TRANSFORM_FEEDBACK, nvnCommandBufferPauseTransformFeedback) \
    X(NVN_CMD_RESUME_TRANSFORM_FEEDBACK, nvnCommandBufferResumeTransformFeedback) \
    X(NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFERS, nvnCommandBufferBindTransformFeedbackBuffers) \
    X(NVN_CMD_DRAW_TRANSFORM_FEEDBACK, nvnCommandBufferDrawTransformFeedback) \
    X(NVN_CMD_EVALUATE_DLSS, nvnCommandBufferEvaluateDlss) \
    X(NVN_CMD_FENCE_SYNC, nvnCommandBufferFenceSync) \
    X(NVN_CMD_REPORT_COUNTER, nvnCommandBufferReportCounter) \
    X(NVN_CMD_REPORT_VALUE, nvnCommandBufferReportValue) \
    X(NVN_CMD_PUSH_COMPUTE_CONSTANTS, nvnCommandBufferPushComputeConstants) \
    X(NVN_CMD_PUSH_GRAPHICS_CONSTANTS, nvnCommandBufferPushGraphicsConstants) \
    X(NVN_CMD_RESET_COUNTER, nvnCommandBufferResetCounter) \
    X(NVN_CMD_RESOLVE_DEPTH_BUFFER, nvnCommandBufferResolveDepthBuffer) \
    X(NVN_CMD_RESTORE_ZCULL_DATA, nvnCommandBufferRestoreZCullData) \
    X(NVN_CMD_SAVE_ZCULL_DATA, nvnCommandBufferSaveZCullData) \
    X(NVN_CMD_SET_BLEND_COLOR, nvnCommandBufferSetBlendColor) \
    X(NVN_CMD_SET_COMPUTE_OVERLAP_MODE, nvnCommandBufferSetComputeOverlapMode) \
    X(NVN_CMD_SET_COMPUTE_WORKLOAD_PRIORITY, nvnCommandBufferSetComputeWorkloadPriority) \
    X(NVN_CMD_SET_DEPTH_BOUNDS, nvnCommandBufferSetDepthBounds) \
    X(NVN_CMD_SET_GRAPHICS_WORKLOAD_PRIORITY, nvnCommandBufferSetGraphicsWorkloadPriority) \
    X(NVN_CMD_SET_RESOURCE_OCCUPANCY, nvnCommandBufferSetResourceOccupancy) \
    X(NVN_CMD_SET_CONSERVATIVE_RASTER_ENABLE, nvnCommandBufferSetConservativeRasterEnable) \
    X(NVN_CMD_SET_CONSERVATIVE_RASTER_DILATE, nvnCommandBufferSetConservativeRasterDilate) \
    X(NVN_CMD_SET_SAMPLE_MASK, nvnCommandBufferSetSampleMask) \
    X(NVN_CMD_SET_ALPHA_REF, nvnCommandBufferSetAlphaRef) \
    X(NVN_CMD_SET_POINT_SIZE, nvnCommandBufferSetPointSize) \
    X(NVN_CMD_SET_RENDER_ENABLE, nvnCommandBufferSetRenderEnable) \
    X(NVN_CMD_SET_RENDER_ENABLE_CONDITIONAL, nvnCommandBufferSetRenderEnableConditional) \
    X(NVN_CMD_SET_VIEWPORT_SWIZZLES, nvnCommandBufferSetViewportSwizzles) \
    X(NVN_CMD_SET_INNER_TESSELLATION_LEVELS, nvnCommandBufferSetInnerTessellationLevels) \
    X(NVN_CMD_SET_OUTER_TESSELLATION_LEVELS, nvnCommandBufferSetOuterTessellationLevels) \
    X(NVN_CMD_SET_PROVOKING_VERTEX_MODE, nvnCommandBufferSetProvokingVertexMode) \
    X(NVN_CMD_SHADING_RATE_IMAGE_PALETTE, nvnCommandBufferShadingRateImagePalette) \
    X(NVN_CMD_BIND_SHADING_RATE_IMAGE, nvnCommandBufferBindShadingRateImage) \
    X(NVN_CMD_SET_SHADING_RATE_PALETTE_MODE, nvnCommandBufferSetShadingRatePaletteMode) \
    X(NVN_CMD_BIND_COVERAGE_MODULATION_TABLE, nvnCommandBufferBindCoverageModulationTable) \
    X(NVN_CMD_SET_GEOMETRY_PROCESSING_MODE, nvnCommandBufferSetGeometryProcessingMode) \
    X(NVN_CMD_SET_DEPTH_CLAMP, nvnCommandBufferSetDepthClamp) \
    X(NVN_CMD_SET_DEPTH_RANGE, nvnCommandBufferSetDepthRange) \
    X(NVN_CMD_SET_DEPTH_RANGES, nvnCommandBufferSetDepthRanges) \
    X(NVN_CMD_SET_LINE_WIDTH, nvnCommandBufferSetLineWidth) \
    X(NVN_CMD_SET_PATCH_SIZE, nvnCommandBufferSetPatchSize) \
    X(NVN_CMD_SET_POLYGON_OFFSET_CLAMP, nvnCommandBufferSetPolygonOffsetClamp) \
    X(NVN_CMD_SET_PRIMITIVE_RESTART, nvnCommandBufferSetPrimitiveRestart) \
    X(NVN_CMD_SET_RASTERIZER_DISCARD, nvnCommandBufferSetRasterizerDiscard) \
    X(NVN_CMD_SET_RENDER_TARGETS, nvnCommandBufferSetRenderTargets) \
    X(NVN_CMD_SET_SAMPLER_POOL, nvnCommandBufferSetSamplerPool) \
    X(NVN_CMD_SET_SCISSOR, nvnCommandBufferSetScissor) \
    X(NVN_CMD_SET_SCISSORS, nvnCommandBufferSetScissors) \
    X(NVN_CMD_SET_SHADER_SCRATCH_MEMORY, nvnCommandBufferSetShaderScratchMemory) \
    X(NVN_CMD_SET_STENCIL_MASK, nvnCommandBufferSetStencilMask) \
    X(NVN_CMD_SET_STENCIL_REF, nvnCommandBufferSetStencilRef) \
    X(NVN_CMD_SET_STENCIL_VALUE_MASK, nvnCommandBufferSetStencilValueMask) \
    X(NVN_CMD_SET_TILED_CACHE_ACTION, nvnCommandBufferSetTiledCacheAction) \
    X(NVN_CMD_SET_TEXTURE_POOL, nvnCommandBufferSetTexturePool) \
    X(NVN_CMD_SET_TILED_CACHE_TILE_SIZE, nvnCommandBufferSetTiledCacheTileSize) \
    X(NVN_CMD_SET_VIEWPORT, nvnCommandBufferSetViewport) \
    X(NVN_CMD_SET_VIEWPORTS, nvnCommandBufferSetViewports) \
    X(NVN_CMD_SET_ZCULL_ZF32_COMPRESSION_ENABLE, nvnCommandBufferSetZCullZF32CompressionEnable) \
    X(NVN_CMD_WAIT_SYNC, nvnCommandBufferWaitSync) \
    X(NVN_CMD_WAIT_EVENT, nvnCommandBufferWaitEvent) \
    X(NVN_CMD_SIGNAL_EVENT, nvnCommandBufferSignalEvent) \
    X(NVN_CMD_CLEAR_BUFFER, nvnCommandBufferClearBuffer) \
    X(NVN_CMD_SET_COLOR_REDUCTION_ENABLE, nvnCommandBufferSetColorReductionEnable) \
    X(NVN_CMD_SET_COLOR_REDUCTION_THRESHOLDS, nvnCommandBufferSetColorReductionThresholds) \
    X(NVN_CMD_SET_SUBPIXEL_PRECISION_BIAS, nvnCommandBufferSetSubpixelPrecisionBias)

/** @brief Normalized debug command: domain x1, saved text x2, engine x3, action x4. */
enum nvn_debug_engine { NVN_ALL, NVN_GRAPHICS, NVN_COMPUTE };
enum nvn_debug_action { NVN_PUSH, NVN_POP, NVN_MARK };
bool nvn_label_on(void);
uint64_t nvn_sampler_address(uint32_t id);
void nvn_label_backing(uint64_t addr, unsigned kind, void **buf, void **memory);

/** @brief Recorded command ops. */
enum nvn_cmd_op {
    NVN_CMD_NONE = 0,
#define NVN_CMD_ENUM(op, proc) op,
    NVN_RECORDED(NVN_CMD_ENUM)
#undef NVN_CMD_ENUM
    /**
     * @brief A CUDA kernel launch the console DLSS library records (its callback 19): x1 the kernel's index, x2 grid
     * x | y << 32, x3 the parameter bytes (kept), x4 their size, x5 grid z | dynamic shared bytes << 32, x6 block x
     * | y << 16 | z << 32.
     */
    NVN_CMD_CUDA_LAUNCH,
    NVN_CMD_DEBUG,
    NVN_CMD_COUNT
};

/** @brief One recorded command: its op and argument registers. */
/**
 * @brief The arguments of a recorded CopyBufferToTexture or
 * CopyTextureToBuffer that hold the command buffer's copy row and image
 * strides when it was recorded (the procs take six).
 */
#define NVN_COPY_ROW_STRIDE_ARG 6
#define NVN_COPY_IMAGE_STRIDE_ARG 7

/**
 * @brief The words of the value a generic vertex output holds before its program stores to it, (0, 0, 0, 1) as float
 * bits. The translator (gpus/nv translate io vtg.rs, position_defaults and finish) writes it to every output the
 * vertex program declares; a fragment input the vertex program does not declare reads the same value here.
 * Inferred: the console's vertex stage leaves it in the output buffer; no per component measurement exists.
 */
static const uint32_t UNWRITTEN_VARYING[4] = { 0x00000000u, 0x00000000u, 0x00000000u, 0x3f800000u };

/**
 * @brief Takes the layer's lock (nvn_vk.c g.lock) for a guest thread. A blocked wait for the lock, a wait on the host
 * device (a fence, the first compile of a pipeline) and the host display run on a guest thread that holds a core's
 * run token, which keeps every other guest thread of that core from running for as long as the host takes: a
 * console core does not stall while its GPU or display works. So a guest thread that would block first leaves its
 * core (hos_sched_leave) and stays off it until nvn_unlock, the end of the work, returns it (hos_sched_return waits
 * for a core with no lock held, which is why the thread stays off its core while it holds the lock: it cannot
 * wait for a core that a lock waiter holds).
 */
void nvn_lock_at(const char *where);
/** @brief Replays released by nvnEventSignal and posted to the replay worker that it has not run yet. */
uint32_t nvn_event_pumps_pending(void);
/** @brief Logs nvnSyncWait's answers per present (polls and timed waits), then starts over. */
void nvn_sync_wait_report(double frames);
/** @brief Posts run(arg) to the replay worker as a replay released by an event signal (counted while pending). */
bool nvn_event_post(void (*run)(void *), void *arg);
/**
 * @brief The lock for a present: while another thread replays, the replay parks at its next command boundary
 * (nvn_vk_replay_yield) and the present runs then, appending its copy after what the replay recorded, instead of
 * waiting for the whole replay; it settles no writers. Every other taker waits while a replay is parked.
 * RELIFT_NVN_PRESENT_YIELD=0 makes it nvn_lock.
 */
void nvn_present_lock(void);
/** @brief Releases nvn_present_lock's lock and lets a parked replay go on. */
void nvn_present_unlock(void);
/** @brief At a command boundary of a replay, with the lock held: parks while a present waits for the lock. */
void nvn_vk_replay_yield(void);
/** @brief How many times a replay parked for a present since the start. */
uint64_t nvn_vk_present_yields(void);
/** @brief Takes the layer's lock; the calling function's name is kept for RELIFT_NVN_LOCK_LOG. */
#define nvn_lock() nvn_lock_at(__func__)
/** @brief Releases the layer's lock and, when the thread left its core since nvn_lock, takes its core back. */
void nvn_unlock(void);
/** @brief Leaves the thread's core before a host wait (nvn_unlock returns it); a no-op when it already left. */
void nvn_core_leave(void);
/** @brief Whether this thread gave up its guest core with nvn_core_leave and has not taken it back. */
bool nvn_core_left(void);
/** @brief Takes the core back outside the lock (after the host display); a no-op when the thread did not leave. */
void nvn_core_return(void);
/** @brief NVN lock waits and device waits made holding the lock, by thread kind: [0] game threads, [1] the replay worker. */
typedef struct nvn_vk_lock_stats {
    uint64_t wait_n[2], wait_ns[2], dev_n[2], dev_ns[2];
} nvn_vk_lock_stats;
/** @brief The lock and device wait counts since the last call, then cleared. */
void nvn_vk_lock_stats_take(nvn_vk_lock_stats *out);
/** @brief Device (fence) waits game threads made holding the NVN lock since the start (a test hook; never cleared). */
uint64_t nvn_vk_game_lock_device_waits(void);
/**
 * @brief Writes into out (size bytes) the device waits game threads made holding the NVN lock since the last call, per
 * present (frames) by the site that took the lock, and starts them again.
 */
void nvn_vk_game_dev_sites(char *out, size_t size, double frames);

typedef struct nvn_cmd {
    uint32_t op;
    /** @brief Queue-relative store compiled at recording time. Zero retains the ordinary command handler. */
    uint32_t edit;
    uint64_t x[8];
    uint64_t d[8];
} nvn_cmd;

/** @brief Resolve immutable scalar arguments to an edit on the eventual replay queue. */
uint32_t nvn_record_edit(const nvn_cmd *e);

/** @brief The commands of one NVNcommandHandle. */
/** @brief A test's choice (-1: read it again). */
void nvn_cmdset_index_force(int on);
/** @brief Test hook: the current recording's storage, valid only until it grows or ends. */
const nvn_cmd *nvn_recording_storage(uint64_t buffer);

typedef struct nvn_cmdset {
    /**
     * @brief The holders: the handle table, and every submitted run still replaying it (nvn_cmdset_acquire). The set
     * is freed when the last lets go.
     */
    _Atomic uint32_t refs;
    /** @brief Where in the table the handle's slot is, and the command memory the set was recorded at (pool, start byte). */
    uint32_t slot;
    uint64_t pool, start, buffer;
    /** @brief The bytes of command memory the set holds at `start`: the modeled size of its commands, no more than the
     * memory the game gave the buffer (the model counts more bytes per command than the driver writes, and the
     * excess would reach into the next buffer's memory and end its sets). */
    uint64_t span;
    /** @brief Where this set sits in the list of the sets alive. */
    uint32_t livepos;
    /** @brief The next set in its bucket of the command memory index (nvn_cmd.c sets.index), and the link to it. */
    struct nvn_cmdset *inext, **iprev;
    uint32_t n;
    /** @brief Guest bytes the commands pointed at, copied when they were recorded. */
    uint32_t nbytes;
    uint8_t *bytes;
    /** @brief Nonzero for a transferred recording with a separately owned byte arena. */
    uint32_t capacity;
    nvn_cmd cmds[];
} nvn_cmdset;

/** @brief Marks a recorded argument that is an offset into its set's bytes instead of a guest pointer. */
#define NVN_SNAP (1ull << 63)
/** @brief The bytes a recorded argument v points at (one marked NVN_SNAP), or NULL for a guest NULL. */
const void *nvn_cmd_bytes(const nvn_cmdset *s, uint64_t v);
/**
 * @brief The guest address of the u32 an NVNevent (at guest address event) keeps its value in, or 0 when event is
 * not an event the layer made.
 */
uint64_t nvn_event_word(uint64_t event);
/** @brief A submit's deferred bind arrays as the game's memory held them at the submit: n binds, each its command and
 * the offset of its count * 16 bytes in bytes (nvn_cmd.c deferred_take). */
typedef struct nvn_deferred_snap {
    struct nvn_deferred_reports *reports;
    bool producer;
    struct nvn_indirect_snap *indirect;
    const nvn_cmd **e;
    uint64_t *at;
    uint8_t *bytes;
    struct nvn_sched_item *refs;
    uint32_t n;
} nvn_deferred_snap;
/** @brief The snap of the submit the render thread is replaying, NULL inline. */
extern _Thread_local const nvn_deferred_snap *nvn_deferred_now;
void nvn_deferred_take(nvn_deferred_snap *snap, const uint8_t *mem, const nvn_cmdset *s);
void nvn_deferred_drop(nvn_deferred_snap *snap);
void nvn_deferred_producer(nvn_deferred_snap *snap);
bool nvn_counters_have_reports(void);
uint64_t nvn_deferred_write_begin(void);
void nvn_deferred_write_end(void);
void nvn_deferred_publish(uint64_t cut, uint64_t submit, uint32_t pos, uint64_t addr, uint64_t value,
                          uint64_t ticks, unsigned skip);
bool nvn_deferred_overlay(const nvn_deferred_snap *snap, uint32_t i, uint64_t submit, uint32_t pos, uint8_t **out);
uint64_t nvn_deferred_address(const nvn_deferred_snap *snap, uint32_t i);
/** @brief Replays the submitted command sets that wait for an event and can go on now (nvn_vk.c); the CPU calls it after it signals an event. */
void nvn_vk_pump(rl_ctx *c, const uint8_t *mem);
void nvn_vk_submit_parked(rl_ctx *c, const uint8_t *mem);
uint64_t nvn_vk_queue_watermark(uint64_t queue);
int nvn_vk_wait_queue_replay(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t point, const char *entry);
int nvn_vk_finish_replayed(rl_ctx *c, const uint8_t *mem);
uint64_t nvn_vk_replay_waits(void);
uint64_t nvn_event_cpu_signals(void);
#ifdef RL_CHECKS
void nvn_vk_replay_warn_ns_for_test(uint64_t ns);
bool nvn_vk_await_replay_waits_for_test(uint64_t count, unsigned ms);
#endif
/** @brief The batch number a fence made now is met at: the batch being recorded, else the last one submitted. */
uint64_t nvn_vk_fence_seq(void);
/** @brief Runs command set s on relift's Vulkan device for queue (nvn_vk.c). Returns RL_OK, or RL_PENDING after a stop. */
int nvn_vk_run(rl_ctx *c, const uint8_t *mem, uint64_t queue, const nvn_cmdset *s);
int nvn_vk_run_items(rl_ctx *c, const uint8_t *mem, uint64_t queue, const nvn_cmdset *s,
                     struct nvn_sched_item **prepared, uint32_t n, nvn_deferred_snap *snap);
/**
 * @brief The guest context the last replayed command ran with: always the guest thread that pumped it (a submit, a
 * queue sync or a pump), whichever thread had queued it, since replay may call driver code on that context.
 */
const rl_ctx *nvn_vk_exec_ctx(void);

/** @brief Records the calling proc as op in its command buffer (x0) and returns as the proc. */
uint64_t nvn_cmd_record(rl_ctx *c, const uint8_t *mem, uint32_t op);
/** @brief The proc name of slot (one relift gave a name it has no function for), or NULL. */
const char *nvn_slot_name(uint32_t slot);
/** @brief The proc name of op. */
const char *nvn_cmd_name(uint32_t op);
/** @brief The command set of handle, or NULL. */
const nvn_cmdset *nvn_cmdset_of(uint64_t handle);
/** @brief The command set of handle with one more holder (nvn_cmdset_release it), or NULL. */
const nvn_cmdset *nvn_cmdset_acquire(uint64_t handle);
/** @brief One more holder of s, which the caller holds already. */
void nvn_cmdset_hold(const nvn_cmdset *s);
/** @brief Gives up one holder of s; the last frees it. NULL does nothing. */
void nvn_cmdset_release(const nvn_cmdset *s);
/** @brief Writes into out how the set of handle ended (who recorded over it); false when it did not end so. */
/** @brief The bytes a recording of n commands holds in command memory of the given size after `consumed` bytes of it went to earlier recordings (0 memory: size unknown, no clamp). */
uint64_t nvn_cmd_span(uint32_t n, uint64_t memory, uint64_t consumed);
bool nvn_cmdset_gone_note(uint64_t handle, char *out, size_t n);
/** @brief Writes into out the buffers and pools holding the most live sets, with their counts and start offsets. */
void nvn_cmdset_where(char *out, size_t n);
/** @brief The sets alive now, their bytes, the sets made so far and those ended because a later recording wrote over their bytes. */
void nvn_cmdset_stats(uint64_t *live, uint64_t *bytes, uint64_t *made, uint64_t *overwritten);
/** @brief Runs the command set of handle on queue. Returns RL_OK, or RL_PENDING after a stop. */
int nvn_cmd_submit(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t handle);
#ifdef RL_CHECKS
extern _Thread_local void (*nvn_test_after_deferred_take)(const nvn_deferred_snap *snap);
#endif
/**
 * @brief The frame trace's order file (order.jsonl beside trace.jsonl, nvn_trace.c): one line per submit, per replayed
 * command (with its queue, submit, index in the set, arguments, and for event waits and signals the event's word and
 * whether a wait let the set through) and per queue-level sync call. Returns the line's number, 0 when no frame is
 * traced. kind is "submit", "command" or "queue"; name is the NVN call; args holds n words.
 */
uint64_t nvn_trace_order(const char *kind, const char *name, uint64_t queue, uint64_t submit, uint32_t pos,
                         const uint64_t *args, uint32_t n, uint32_t value, bool met);

/** @brief Nanoseconds as ticks of the console's 19.2 MHz GPU timer, the unit of a counter report's timestamp (12/625 per ns). */
static inline uint64_t nvn_gpu_ticks(uint64_t ns) { return ns / 625 * 12 + ns % 625 * 12 / 625; }
/** @brief Ticks of the 19.2 MHz GPU timer as nanoseconds (625/12 per tick). */
static inline uint64_t nvn_gpu_ns(uint64_t ticks) { return ticks / 12 * 625 + ticks % 12 * 625 / 12; }

/** @brief The guest address of a memory pool's storage and its size, or 0. */
uint64_t nvn_pool_memory(uint64_t pool, uint64_t *size);
/**
 * @brief Whether guest [memory, memory + size) lies inside one pool's span: a live pool's, or the kept import of a
 * finalized one (whose pages stay mapped).
 */
bool nvn_pool_covers(uint64_t memory, uint64_t size);
/** @brief Whether any live pool span resides in host memory. */
bool nvn_pool_has_host(void);
/**
 * @brief The guest address of texture d's storage: from its pool object while that lives (a virtual pool's mapping may
 * have moved it), else the address recorded when it was initialized if a live or kept pool span still covers the
 * storage, else 0 (the console's GPU would read unmapped memory there).
 */
uint64_t nvn_tex_storage(const nvn_tex_desc *d);
uint64_t nvn_tex_gpu(const nvn_tex_desc *d);
/** @brief The GPU address of a memory pool's first byte. */
/** @brief Makes the layer's record of a memory pool the driver initialized (imported into the host device unless virtual). */
bool nvn_pool_make(uint64_t pool, uint64_t memory, uint64_t size, uint32_t flags);
/**
 * @brief RELIFT_NVN_POOL_LOG is set: each memory pool made and finalized, each texture initialized and each texture
 * id registered is one "nvn-pool" log line, so the guest-visible layout of two runs (a placed and a mirrored one)
 * compares with diff. GPU addresses are the line's last field, since they differ between backends by nature.
 */
bool nvn_pool_log_on(void);
/** @brief RELIFT_NVN_CAPTURE_STATS=1: count what a capture at each submit and signal would copy (nvn_dev.c). */
bool nvn_capture_stats_on(void);
/** @brief The object at addr was replaced by another (nvn_obj.c): the registered sweep revisits ids that showed it. */
void nvn_texset_note_replaced(uint64_t addr);
/**
 * @brief Takes the pool pages written since the last take, for RELIFT_NVN_CAPTURE_STATS; nothing when it is off or when
 * a pool is mirrored (the mirrors' sync takes the same written pages).
 */
void nvn_capture_stats_take(const uint8_t *mem);
/** @brief Logs the capture counts per present over frames presents and clears them. */
void nvn_capture_stats_report(double frames);
/**
 * @brief Writes the pool log's line for the live pool at pool ("pool <what> 0x<pool>: memory, size, flags, backend,
 * gpu-align and gpu"); -1 when pool is no pool.
 */
int nvn_pool_log_line(char *buf, size_t n, const char *what, uint64_t pool);
uint64_t nvn_pool_gpu(uint64_t pool);

/** @brief Forget Begin strides in a finalized pool, even if its host buffer is kept. */
void nvn_xfb_stride_release(uint64_t gpu, uint64_t size);
/** @brief Forget Begin strides whose word 0 overlaps a CPU flush or device write in guest memory. */
bool nvn_xfb_strides_active(void);
void nvn_xfb_stride_written(uint64_t guest, uint64_t size);

/** @brief Device, queue, memory and object procs (nvn_dev.c). */
#define NVN_DEVICE_PROCS(X)                                                                                            \
    X(nvnDeviceInitialize)                                                                                             \
    X(nvnDeviceFinalize)                                                                                               \
    X(nvnDeviceGetInteger)                                                                                             \
    X(nvnDeviceSetWindowOriginMode)                                                                                    \
    X(nvnDeviceSetDepthMode)                                                                                           \
    X(nvnDeviceGetWindowOriginMode)                                                                                    \
    X(nvnDeviceGetDepthMode)                                                                                           \
    X(nvnDeviceGenerateDebugDomainId)                                                                                  \
    X(nvnDeviceGetImageHandle)                                                                                         \
    X(nvnDeviceGetTextureHandle)                                                                                       \
    X(nvnQueueInitialize)                                                                                              \
    X(nvnQueueFinalize)                                                                                                \
    X(nvnQueueFlush)                                                                                                   \
    X(nvnQueueFinish)                                                                                                  \
    X(nvnQueueSubmitCommands)                                                                                          \
    X(nvnQueueFenceSync)                                                                                               \
    X(nvnQueueWaitSync)                                                                                                \
    X(nvnMemoryPoolBuilderSetNativeHandleNVX)                                                                          \
    X(nvnMemoryPoolInitialize)                                                                                         \
    X(nvnMemoryPoolFinalize)                                                                                           \
    X(nvnMemoryPoolMap)                                                                                                \
    X(nvnMemoryPoolFlushMappedRange)                                                                                   \
    X(nvnMemoryPoolInvalidateMappedRange)                                                                              \
    X(nvnDeviceCommandBufferGetHandle)                                                                                 \
    X(nvnDeviceCommandBufferSetDefaults)                                                                               \
    X(nvnDeviceCommandBufferSetDevice)                                                                                 \
    X(nvnDeviceCommandBufferSetStorage)                                                                                \
    X(nvnDeviceCommandBufferSetCommandMemorySize)                                                                       \
    X(nvnDeviceCommandBufferSetComputeMemorySize)                                                                       \
    X(nvnMemoryPoolGetBufferAddress)                                                                                   \
    X(nvnMemoryPoolGetFlags)                                                                                           \
    X(nvnMemoryPoolGetSize)                                                                                            \
    X(nvnMemoryPoolMapVirtual)                                                                                         \
    X(nvnBufferInitialize)                                                                                             \
    X(nvnBufferFinalize)                                                                                               \
    X(nvnBufferMap)                                                                                                    \
    X(nvnBufferGetAddress)                                                                                             \
    X(nvnBufferGetSize)                                                                                                \
    X(nvnBufferGetMemoryPool)                                                                                          \
    X(nvnBufferGetMemoryOffset)                                                                                        \
    X(nvnBufferFlushMappedRange)                                                                                       \
    X(nvnBufferInvalidateMappedRange)                                                                                  \
    X(nvnSyncInitialize)                                                                                               \
    X(nvnSyncFinalize)                                                                                                 \
    X(nvnSyncInitializeFromFencedGLSync)                                                                               \
    X(nvnSyncCreateGLSync)                                                                                              \
    X(nvnSyncWait)

/** @brief Kinds of relift's NVN objects (nvn_obj.kind). */
enum nvn_kind {
    NVN_DEVICE = 1,
    NVN_QUEUE,
    NVN_POOL,
    NVN_BUFFER,
    NVN_SYNC,
    NVN_TEXTURE,
    NVN_SAMPLER,
    NVN_TEXTURE_POOL,
    NVN_SAMPLER_POOL,
    NVN_WINDOW,
    NVN_CMDBUF,
    NVN_PROGRAM,
    NVN_EVENT,
    NVN_DLSS_NETWORK
};

/** @brief The head of every relift NVN object; a kind's struct starts with it. */
typedef struct nvn_obj nvn_obj;
struct nvn_obj {
    /** @brief Guest address of the game's NVN object. */
    uint64_t addr;
    /** @brief enum nvn_kind. */
    uint32_t kind;
    /** @brief Holders: the table, and each nvn_obj_acquire not yet released. Atomic. */
    uint32_t refs;
    /** @brief Frees what the kind holds besides the struct itself; may be NULL. */
    void (*drop)(nvn_obj *o);
    /** @brief Which object this is among all the layer published, from 1 (set by nvn_obj_publish): an object published again at the same address differs. */
    uint64_t serial;
    /** @brief Optional capture metadata, owned by this object generation. */
    char *label;
};

/** @brief A slot left by a freed object in the object table. */
#define NVN_TOMB ((nvn_obj *)(uintptr_t)1)

/**
 * @brief A new zeroed object of size bytes for the NVN object at addr, not in the table yet: no lookup finds it until
 * nvn_obj_publish, so the caller fills it first. NULL when out of memory.
 */
nvn_obj *nvn_obj_new(uint64_t addr, uint32_t kind, size_t size);
/**
 * @brief Puts o, already filled, in the table, replacing any object at its address, the way the console's object is
 * usable once its Initialize returns. Returns o, or NULL (o dropped and freed) when the table cannot grow; NULL gives
 * NULL.
 */
nvn_obj *nvn_obj_publish(nvn_obj *o);
/** @brief The object for the NVN object at addr, of kind (0: any kind), or NULL. */
nvn_obj *nvn_obj_get(uint64_t addr, uint32_t kind);
/** @brief Lookup calls: [2] gpu_guest, tex_registered, pool_live, compute_base_span, dispatches. */
extern uint64_t nvn_lookups[8];
/** @brief How many acquires met an object whose last reference went while they read it, and looked again. */
uint64_t nvn_obj_lookup_retries(void);
/** @brief The serial of the object of kind at addr (see nvn_obj.serial), or 0 when there is none. */
uint64_t nvn_obj_serial(uint64_t addr, uint32_t kind);
/** @brief How many memory pools were removed so far (finalized, or replaced by an object made at their address). */
uint64_t nvn_obj_pools_removed(void);
/** @brief Describes the last removal of the object at addr (kind, how, thread, age) into out; false when none is remembered. */
bool nvn_obj_gone(uint64_t addr, char *out, size_t n);
/** @brief The first VI vsync after t, on the guest clock in fixed step and CLOCK_MONOTONIC otherwise. */
int64_t nvn_vsync_after(int64_t t);
/** @brief Wait on the same deadline as the VI event, in its clock domain. */
void nvn_vsync_wait(int64_t at);
/** @brief The time between two vsyncs of the vi timeline (ns). */
int64_t nvn_vsync_period(void);
/**
 * @brief Before a window texture is handed out: waits, as the console's window queue does, until a texture of the
 * window's textures is free (one is on screen, and at most textures - 2 presents wait to be shown).
 */
void nvn_pace_acquire(uint32_t textures);
/** @brief Releases the selected presenter source after its copy. False for the ordinary VI acquire path. */
bool nvn_pace_copy(uint32_t textures, uint64_t texture);
/** @brief Takes the wait a lazy window acquire (RELIFT_NVN_ACQUIRE_LAZY=1) put off, if there is one. */
void nvn_pace_settle(void);
/** @brief Takes the put-off wait at once, as the present does even with RELIFT_NVN_PACE_WAIT=present. */
void nvn_pace_settle_now(void);
/**
 * @brief Checks the window queue pacing, with the present's GPU work held by a host-set event (no timing): a present
 * returns without waiting for its GPU work, a texture of three is handed out with that present queued, and one of two
 * only once the present is shown (after its GPU work and a vsync). 0 when all hold, else the failing step's number.
 */
int nvn_pace_check(rl_ctx *c, uint64_t sync);
/** @brief With a private presenter slot, only the selected source copy holds its acquire. */
int nvn_pace_copy_check(rl_ctx *c, uint64_t sync);
/** @brief Arm a window acquire's sync for when the texture is available. */
void nvn_window_acquire_sync(uint32_t textures, uint64_t sync, uint64_t texture);
/**
 * @brief Presents a batch the GPU then finishes, and 30 ms later asks when it finished,
 * as early says: the stamp minus the time of the ask in ns (negative when the stamp is the GPU's finish, not the ask);
 * INT64_MIN without a device timeline.
 */
int64_t nvn_pace_reap_check(int early);
/** @brief Exercise window pacing with no GPU work, in the given test mode. */
void nvn_pace_test_frames(uint32_t frames, uint32_t interval, bool wait_at_present);
/** @brief One line of the frame trace (stats.trace), with rl_trace's kinds and fields. */
void nvn_trace(char kind, uint64_t a, uint64_t b, uint64_t c);
/** @brief Whether the frame trace (stats.trace) is on. */
bool nvn_trace_on(void);
/**
 * @brief Removes o from the table (a lookup no longer finds it) and drops the table's reference; the object is freed
 * when the last reference is gone. NULL does nothing.
 */
void nvn_obj_free(nvn_obj *o);
/** @brief The object table's slots now: live objects, tombstones and empty slots. */
uint32_t nvn_obj_table_slots(void);
/**
 * @brief Like nvn_obj_get, and the object stays allocated until nvn_obj_release, whatever the guest finalizes or
 * re-initializes meanwhile. For a thread that uses an object past the call that found it.
 */
nvn_obj *nvn_obj_acquire(uint64_t addr, uint32_t kind);
nvn_obj *nvn_sync_acquire_begin(uint64_t sync);
void nvn_sync_acquire_defer(nvn_obj *o);
void nvn_sync_acquire_end(nvn_obj *o, bool signal);
#ifdef RL_CHECKS
void nvn_sync_watch_acquire_wait_for_test(void (*hook)(void *), void *arg);
#endif
/** @brief Drops a reference nvn_obj_acquire took; NULL does nothing. */
void nvn_obj_release(nvn_obj *o);

/**
 * @brief Calls the driver's own proc name (one nvn_driver_proc accepts) with
 * up to 8 integer arguments; *ret gets x0. Returns RL_OK, or RL_PENDING,
 * which the calling proc returns at once. A name the driver does not have
 * stops the game.
 */
int nvn_driver_call(rl_ctx *c, const uint8_t *mem, const char *name, const uint64_t *args, unsigned n, uint64_t *ret);
/**
 * @brief Whether nvn_driver_call(name) would run only the driver's own getter: it is pure and its address is known (no
 * call of the driver's loader first, which only the replay thread makes).
 */
bool nvn_driver_call_ready(const char *name);
/**
 * @brief The guest stacks of the threads that prepare replay ranges, reserved at start-up in the code region (one per
 * host thread, whatever the replay starts): their count, and the block they fill.
 */
uint32_t nvn_par_stacks(void);
void nvn_par_stack_block(uint64_t *lo, uint64_t *hi);
/** @brief out becomes a copy of from with its stack pointer at the top of worker i's stack; false past the last. */
bool nvn_par_ctx_init(rl_ctx *out, const rl_ctx *from, uint32_t i);


/** @brief The NVN generation of the program's driver (nvn_version.c): 1 or 2 (also without a build record). */
uint32_t nvn_generation(void);
/** @brief Resolve the generated driver addresses once the loader has selected the module origin. */
void nvn_start_driver(uint64_t origin);
/** @brief The active driver record, NULL without one; it names what nvn_impure answers from. */
const void *nvn_driver_record(void);
/** @brief Why the build found the driver's own code for proc name impure, or NULL when it is pure or unread. */
const char *nvn_impure(const char *name);
/** @brief Why the build could not read the driver's device layout, or NULL. */
const char *nvn_layout_error(void);
/** @brief The driver's generation and versions, for messages. */
const char *nvn_version_name(void);
/** @brief The bit the driver sets in texture, separate texture and texel fetch handles (bit 32 in NVN1, none in NVN2). */
uint64_t nvn_sampled_handle_mark(void);
/** @brief Offset of byte x of row y inside a 512-byte GOB, in the layout of the program's GPU (nvn_swizzle.c). */
uint32_t nvn_gob_offset(uint32_t x, uint32_t y);
/** @brief The GOB layout function of the program's NVN generation, to call in a loop without asking for the generation each time. */
uint32_t (*nvn_gob_offset_fn(void))(uint32_t, uint32_t);
/** @brief Number of NVNformat values the driver knows. */
uint32_t nvn_format_count(void);
/** @brief The NVN1 answer for an NVNdeviceInfo the driver measures at device start; false for NVN2 or another info. */
bool nvn_version_measured(uint32_t info, int32_t *out);

/** @brief Number of procs that stay the SDK driver's own code (nvn_driver.c). */
#define NVN_DRIVER_PROC_COUNT 321u

/**
 * @brief Whether the kept proc name reads what the driver's own
 * nvnTextureInitialize stores in a texture: only NVN2 textures run it, so on
 * NVN1 such a proc is a slot like any proc the layer lacks.
 */
bool nvn_driver_reads_texture(const char *name);

/** @brief The index of a proc that stays the SDK driver's own code (nvn_driver.c), or -1. */
/** @brief Frees the slots that hold texture tex (an NVNtexture's guest address), at its finalize. */
void nvn_texset_texture_gone(uint64_t tex);
int nvn_driver_index(const char *name);

/**
 * @brief Runs the guest function at fn with up to 8 integer arguments, as a
 * call from the proc running on c; the proc's own return address and pc are
 * kept. Stores x0 in *ret (when ret is not NULL). Returns RL_OK, or
 * RL_PENDING, which the proc must return at once.
 */
int nvn_guest_call(rl_ctx *c, const uint8_t *mem, uint64_t fn, const uint64_t *args, unsigned n, uint64_t *ret);

/**
 * @brief Calls proc name as the game would after nvnBootstrapLoader(name): the driver's own function for a proc that
 * stays the driver's, else relift's. Arguments and the result as nvn_guest_call.
 */
int nvn_proc_call(rl_ctx *c, const uint8_t *mem, const char *name, const uint64_t *args, unsigned n, uint64_t *ret);

/** @brief Slots of the driver callback object the console's DLSS library gets from Handshake (.work/dlss/launch.md). */
#define NVN_DLSS_CALLBACKS 21u
/** @brief Where the callback object's vtable and the object sit in its page (after the thunks, 4 bytes each). */
#define NVN_DLSS_CB_VTABLE 0x100u
#define NVN_DLSS_CB_OBJECT 0x200u

/**
 * @brief The address of symbol sym of the library lib that a module registered with NvOsHosRegisterLibrary, through
 * the sdk's own NvOsLibraryLoad(name, &entry) (0 on success) and NvOsLibraryGetSymbol(entry, name) (the address, or
 * 0), run on c with the strings on its stack; *addr is 0 when either fails. RL_OK, RL_PENDING or a stop.
 */
int nvn_os_library_symbol(rl_ctx *c, const uint8_t *mem, const char *lib, const char *sym, uint64_t *addr);

/** @brief The guest address of the DLSS driver callback object (its vtable written now); 0 before the layer is up. */
uint64_t nvn_dlss_callbacks(const uint8_t *mem);

/** @brief The game's own DLSS library is up and picture.upscaler chooses it. */
bool nvn_dlss_game(void);

/**
 * @brief nvnCommandBufferEvaluateDlss(cmd, network, params) with the game's own DLSS: runs the library's Evaluate at
 * record time as the driver does (sdk 0x6594c0), which records its work into cmd through the callbacks. Returns as a
 * proc does.
 */
uint64_t nvn_dlss_evaluate(rl_ctx *c, const uint8_t *mem);

/** @brief The host function of callback slot i (nvn_dlss.c). */
rl_fn nvn_dlss_callback(uint32_t i);

/**
 * @brief Opens the GPU as the SDK driver does when its device starts: the
 * program's own NvRmGpuLibOpen, then NvRmGpuDeviceOpen of the default
 * device, which ask nvdrv about the GPU. Once per process; RL_OK, RL_PENDING,
 * or a stop when either fails.
 */
int nvn_gpu_open(rl_ctx *c, const uint8_t *mem);

/** @brief The driver's own function for any proc name, through its loader (0 when it has none); RL_OK or RL_PENDING. */
int nvn_driver_lookup(rl_ctx *c, const uint8_t *mem, const char *name, uint64_t *addr);

/**
 * @brief Writes into the guest's device object at dev, once, the fields the
 * driver's own code reads: the flags word, the NvRmGpuDevice, and what the
 * driver's own nvnDeviceInitialize leaves in the others (constants, and
 * words it copies from NvRmGpuDeviceGetInfo); the layer keeps its own device
 * state, so it never reads the guest's object. Returns RL_OK or a pending
 * stop.
 */
int nvn_device_fields(rl_ctx *c, const uint8_t *mem, uint64_t dev);

/** @brief nvn_device_fields on the device of the texture builder at builder. */
int nvn_builder_device_fields(rl_ctx *c, const uint8_t *mem, uint64_t builder);

/** @brief The SDK's NvRmGpuMappingModify, on the pool mappings the layer owns (nvn_dev.c). */
uint64_t nvnh_NvRmGpuMappingModify(rl_ctx *c, const uint8_t *mem);
uint64_t nvnh_NvRmMemHandleAllocNativeImage(rl_ctx *c, const uint8_t *mem);

/** @brief The NvRmGpuDevice nvn_gpu_open opened (a guest address), 0 before. */
uint64_t nvn_gpu_device(void);
/**
 * @brief The u32 at byte off of what the program's NvRmGpuDeviceGetInfo
 * returns for the GPU (opened first). Returns RL_OK or a pending stop.
 */
int nvn_gpu_info_u32(rl_ctx *c, const uint8_t *mem, int64_t off, uint32_t *out);

/** @brief A normal return from a proc: the guest address the return goes to (docs/abi.md section 5.4). */
static inline uint64_t nvn_ret(const rl_ctx *c) { return c->x[30]; }

/**
 * @brief The layer wrote guest [addr, addr + size) (nvn_wrote): the pages of mirrors tracked by write marks are dirty
 * now, so a sync of the replay uploads them before GPU work that follows the write, with no take between.
 */
/** @brief Per present: the bytes the layer's own writes dirtied in mirrors, by code offset in the binary (a measurement). */
void nvn_mirror_wrote_sites(char *out, size_t size, double frames);
void nvn_mirror_wrote(uint64_t addr, uint64_t size);
void nvn_watch_wrote(uint64_t addr, uint64_t size, bool before);
static inline void nvn_mark_dirty(nvn_guest_view view, uint64_t displacement, uint64_t size)
{
    uint64_t addr;
    if (!nvn_guest_range(view, displacement, size, &addr))
        return;
    nvn_watch_wrote(addr, size, true);
    nvn_dirty_mark_vm(addr, size);
    nvn_watch_wrote(addr, size, false);
    nvn_mirror_wrote(addr, size);
}
/** Logical writes happen once, in stream order. A delayed physical landing is not a new writer.
 * TRACKED writes have a separate dirty/capture transaction (also event and texture stores).
 * LANDING marks visibility alone, e.g. a dirty allocation after exact texel writes.
 * BOUND is only a possible GPU write. */
typedef enum nvn_write_kind {
    NVN_WRITE_CPU, NVN_WRITE_TRACKED, NVN_WRITE_DEVICE, NVN_WRITE_BOUND, NVN_WRITE_REPORT,
    NVN_WRITE_PUBLISH, NVN_WRITE_PUBLISH_TRACKED, NVN_WRITE_LANDING, NVN_WRITE_READBACK
} nvn_write_kind;
/** @brief Notify a guest write. For an ordinary CPU copy, pass the source so the store itself
 * is ordered after any publication already in progress and before dirty-page callbacks. */
bool nvn_notify_write(uint64_t guest, uint64_t size, nvn_write_kind kind, const void *src);
static inline void nvn_wrote(nvn_guest_view view, uint64_t addr, uint64_t size)
{
    if (nvn_guest_range(view, addr, size, &addr))
        nvn_notify_write(addr, size, NVN_WRITE_CPU, NULL);
}
void nvn_track_write_range(uint64_t guest, uint64_t size);
void nvn_copy(nvn_guest_view view, uint64_t addr, const void *src, size_t size);
void nvn_fill(nvn_guest_view view, uint64_t addr, int byte, size_t size);
void nvn_publish(nvn_guest_view view, uint64_t addr, unsigned n, uint64_t value, uint64_t ticks);
uint32_t nvn_signal_word(nvn_guest_view view, uint64_t addr, uint32_t value, bool add, nvn_write_kind kind);
int nvn_call_guest(rl_ctx *c, const uint8_t *mem, uint64_t fn);
void nvn_st8(nvn_guest_view view, uint64_t a, uint8_t v);
void nvn_st16(nvn_guest_view view, uint64_t a, uint16_t v);
void nvn_st32(nvn_guest_view view, uint64_t a, uint32_t v);
void nvn_st64(nvn_guest_view view, uint64_t a, uint64_t v);

/** @brief Longest proc name the layer reads from the guest. */
#define NVN_NAME_MAX 128u

/** @brief The NUL-terminated guest string at a, or NULL when a is 0 or the string does not end within max bytes. */
static inline const char *nvn_str(const uint8_t *mem, uint64_t a, size_t max)
{
    if (!a)
        return NULL;
    const char *s = (const char *)(mem + a);
    return memchr(s, 0, max) ? s : NULL;
}

/** @brief With RELIFT_NVN_SET_LOG=1, logs a named call and its first argument with the time (the order of a game's queue and sync calls). */
void nvn_evlog(const char *what, uint64_t a);
/** @brief The first generated proc without an entry in the replay worker's class table (nvn_core.c); NULL when every one has. */
const char *nvn_async_unclassified(void);
/** @brief Whether RELIFT_NVN_SET_LOG=1. */
bool nvn_set_log_on(void);

#define NVN_DECLARE(name) uint64_t nvnh_##name(rl_ctx *c, const uint8_t *mem);
#define NVN_DECLARE_RECORDED(op, name) NVN_DECLARE(name)
NVN_PROCS(NVN_DECLARE)
NVN_RECORDED(NVN_DECLARE_RECORDED)
#undef NVN_DECLARE_RECORDED
#undef NVN_DECLARE

/**
 * @brief A texture or a buffer is being made over [lo, lo + size) (nvnTextureInitialize, nvnBufferInitialize): every
 * image the GPU wrote there gets an exact write watch from now (vimg.alias_armed), so a guest CPU write into that
 * memory stops the image's write-backs, for an alias sync and for a buffer read alike (the game reuses a render
 * target's memory, as a glyph cache or a vertex buffer the CPU fills). An image nothing is made over is never watched
 * and costs nothing. Takes the NVN lock; returns at once while the GPU has written nothing.
 */
bool nvn_vk_unmap_images(rl_ctx *c, const uint8_t *mem, uint64_t guest, uint64_t size);
void nvn_vk_arm_aliases(uint64_t lo, uint64_t size);

/**
 * @brief At a present: every image the GPU wrote and did not draw in the last present (a target the game may be done
 * with, whose memory it may fill with the CPU next) gets an exact write watch until its next draw, so a CPU write
 * into it stops its write-backs. A target drawn every frame is never watched. Under the NVN lock.
 */
void nvn_vk_arm_idle(void);

/** @brief Sets RELIFT_NVN_CPU_MOVES as if read from the environment (1: moves on the GPU where they can, 0: on the CPU, -1: read it again), for tests. */
void nvn_vk_gpu_moves_force(int on);
/** @brief Protection calls the CPU-supersede rule has asked for so far (exact watches started, its own releases), for tests. */
uint64_t nvn_vk_supersede_prot(void);
/** @brief Write-backs of armed images that copied on the CPU so far (2 protection calls each), for tests. */
uint64_t nvn_vk_supersede_cpu_wbs(void);

/** @brief Whether the host device runs on the host CPU (a software device), for tests. */
bool nvn_vk_device_on_cpu(void);

/** @brief RELIFT_NVN_TRIM (dev, A/B): 0 off, 1 on, 2 check: exact cuts of repeated work on the render thread. */
int nvn_trim_mode(void);

#endif
