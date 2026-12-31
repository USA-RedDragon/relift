/**
 * @file compute.c
 * @brief Dispatch one RDNA2 work-item via the runtime ABI, not the wave oracle.
 * Register offsets and masks from AMD PAL c5e80007 gfx9_plus_merged_offset.h
 * and gfx9_plus_merged_mask.h (MIT). These are not GNM register definitions.
 */
#include "bulk_copy.h"
#include "pm4_shadow.h"
#include "compute.h"
#include "orbis_int.h"
#include "compute_recipe.h"
#include "vkdev.h"
#include "vkg_types.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SHADER_INT64 = offsetof(VkPhysicalDeviceFeatures, shaderInt64) / sizeof(uint32_t), ABI_WORDS = 36, ABI_CI_INACTIVE = 32, ABI_FAULT = 33, ABI_BASE = 34, USER_DATA = 0x2e40 };
enum { VIEW_WORDS = 42, VIEW_BASE = 36, VIEW_MISS = 38, VIEW_WRAP = 0x10000,
       VIEW_SWIZZLE = 0x20000, VIEW_ADD_TID = 0x40000, VIEW_RESERVED = 0x80000,
       VIEW_GROUP_UNINITIALIZED = 1u << 20, VIEW_GROUP_CONFLICT = 1u << 21, VIEW_GROUP_BOUNDS = 1u << 22, VIEW_INPUT_STORE = 1u << 24,
       VIEW_BUFFER_FORMAT = 1u << 26, VIEW_BUFFER_TYPE = 1u << 28 };
static bool registered, missing_shader_int64;

static size_t abi_bytes(const rl_orbis_compute *k)
{
    size_t pages = k->view_abi == 2 ? k->bytes / RL_ORBIS_PAGE : 0;
    return ((k->view_abi ? VIEW_WORDS : ABI_WORDS) + pages) * sizeof(uint32_t);
}
static uint32_t max_storage_range;
static bool rsq_three_descriptors;
enum { RSQ_TABLE_ABI = 1, COS_TABLE_ABI = 2, MATH_TABLE_BINDING = 2, COS_TABLE_BYTES = 9077744 };
static const uint32_t rsq_words[31464] = {
#include "rsq_table.inc"
};
enum { COS_TABLE_BASE = sizeof rsq_words };
static pthread_mutex_t math_lock = PTHREAD_MUTEX_INITIALIZER;
static const rlvk_dev *math_owner;
static rlvk_buf math_buffers[2];
static bool cos_table_invalid;

static void math_finish(void)
{
    pthread_mutex_lock(&math_lock);
    if (math_owner && (rl_vkdev_wait_idle(math_owner) == RLVK_SUCCESS || rl_vkdev_lost())) {
        for (unsigned i = 0; i < 2; ++i)
            if (math_buffers[i].buffer)
                rl_vkdev_buf_free(math_owner, &math_buffers[i]);
    }
    pthread_mutex_unlock(&math_lock);
}

static size_t math_table_size(uint32_t abi)
{
    return abi == COS_TABLE_ABI ? COS_TABLE_BASE + COS_TABLE_BYTES : sizeof rsq_words;
}

static bool cos_decode(const rl_orbis_compute *k, uint8_t *bytes)
{
    if (k->cos_table_decode(bytes, COS_TABLE_BYTES, k->cos_table_zstd, k->cos_table_zstd_size) != COS_TABLE_BYTES)
        return false;
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < COS_TABLE_BYTES; ++i)
        hash = (hash ^ bytes[i]) * UINT64_C(0x100000001b3);
    return hash == UINT64_C(0x9f2d912f18ab0416);
}

static const char *math_prepare(const rlvk_dev *v, const rl_orbis_compute *k)
{
    const bool cos = k->table_abi == COS_TABLE_ABI;
    const unsigned index = k->table_abi - 1;
    const char *unavailable = cos ? "V_COS_F32 table is unavailable" : "V_RSQ_F32 table is unavailable";
    pthread_mutex_lock(&math_lock);
    if (math_owner && math_owner != v) {
        pthread_mutex_unlock(&math_lock);
        return unavailable;
    }
    const char *error = NULL;
    if (cos && cos_table_invalid)
        error = "V_COS_F32 table decode or checksum failed";
    if (!error && !math_buffers[index].buffer) {
        rlvk_buf pending = { 0 };
        if (!rl_vkdev_buf_make(v, &pending, math_table_size(k->table_abi), RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, true)) {
            error = unavailable;
        } else {
            memcpy(pending.map, rsq_words, sizeof rsq_words);
            if (cos && !cos_decode(k, (uint8_t *)pending.map + COS_TABLE_BASE)) {
                cos_table_invalid = true;
                error = "V_COS_F32 table decode or checksum failed";
            }
            if (!error && !pending.coherent) {
                rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE,
                                                   .memory = pending.memory, .size = UINT64_MAX };
                if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)))
                    error = unavailable;
            }
        }
        if (!error && !math_owner && atexit(math_finish) != 0)
            error = unavailable;
        if (!error) {
            math_owner = v;
            math_buffers[index] = pending;
        } else {
            rl_vkdev_buf_free(v, &pending);
        }
    }
    pthread_mutex_unlock(&math_lock);
    return error;
}

const rlvk_buf *rl_orbis_rsq_table(const rlvk_dev *v)
{
    const rl_orbis_compute k = { .table_abi = RSQ_TABLE_ABI };
    return math_prepare(v, &k) ? NULL : &math_buffers[RSQ_TABLE_ABI - 1];
}

static bool rsq_binding(const rl_orbis_compute *k)
{
    return rl_orbis_math_binding(k->spv, k->spv_bytes);
}

bool rl_orbis_math_binding(const uint32_t *spv, size_t bytes)
{
    if (!spv || bytes % 4)
        return false;
    const size_t n = bytes / 4;
    for (size_t i = 5; i < n;) {
        const uint32_t *p = spv + i;
        size_t words = p[0] >> 16;
        if (!words || words > n - i)
            return false;
        unsigned opcode = p[0] & 0xffffu;
        if (opcode >= 19 && opcode <= 39)
            break;
        if (opcode == 71 && words == 4 && p[2] == 33 && p[3] == MATH_TABLE_BINDING)
            return true;
        i += words;
    }
    return false;
}
static uint32_t max_group_count[3];
static uint32_t max_local_x;

static bool atomic64_enabled(const void *chain)
{
    for (const VkBaseInStructure *f = chain; f; f = f->pNext) {
        if (f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
            return ((const VkPhysicalDeviceVulkan12Features *)f)->shaderBufferInt64Atomics;
        if (f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES)
            return ((const VkPhysicalDeviceShaderAtomicInt64Features *)f)->shaderBufferInt64Atomics;
    }
    return false;
}

static void enable_atomic64(rl_vkdev_build *b)
{
    for (const VkBaseInStructure *f = b->pnext; f; f = f->pNext)
        if (f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES ||
            f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES)
            return;
    typedef void(RLVK_CALL *features_fn)(rlvk_handle, VkPhysicalDeviceFeatures2 *);
    features_fn get = (features_fn)b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    if (!get)
        return;
    static VkPhysicalDeviceShaderAtomicInt64Features atom;
    atom = (VkPhysicalDeviceShaderAtomicInt64Features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &atom };
    get(b->phys, &features);
    atom.shaderSharedInt64Atomics = 0;
    if (atom.shaderBufferInt64Atomics)
        rl_vkdev_chain(b, &atom);
}

static bool needs_atomic64(const rl_orbis_compute *k)
{
    for (size_t i = 5; i + 1 < k->spv_bytes / 4 && k->spv[i] == 0x20011; i += 2)
        if (k->spv[i + 1] == 12)
            return true;
    return false;
}

static bool require_features(void *user, rl_vkdev_build *b)
{
    (void)user;
    typedef void(RLVK_CALL * props_fn)(rlvk_handle, void *);
    props_fn props = (props_fn)b->gipa(b->instance, "vkGetPhysicalDeviceProperties");
    VkPhysicalDeviceProperties info = { 0 };
    missing_shader_int64 = !b->have[SHADER_INT64];
    if (!props || missing_shader_int64)
        return false;
    props(b->phys, &info);
    if (info.apiVersion < RLVK_API_VERSION_1_2)
        return false;
    max_storage_range = info.limits.maxStorageBufferRange;
    rsq_three_descriptors = info.limits.maxPerStageDescriptorStorageBuffers >= 3 &&
                            info.limits.maxDescriptorSetStorageBuffers >= 3;
    max_local_x = info.limits.maxComputeWorkGroupSize[0];
    if (max_local_x > info.limits.maxComputeWorkGroupInvocations)
        max_local_x = info.limits.maxComputeWorkGroupInvocations;
    enable_atomic64(b);
    memcpy(max_group_count, info.limits.maxComputeWorkGroupCount, sizeof max_group_count);
    b->want[SHADER_INT64] = 1;
    return true;
}

bool rl_orbis_compute_require(void)
{
    if (!registered) {
        if (rl_vkdev_made())
            return false;
        rl_vkdev_require("Orbis RDNA2 compute", RLVK_API_VERSION_1_2, RLVK_QUEUE_COMPUTE_BIT, require_features, NULL);
        registered = true;
    }
    return true;
}

static bool native_dispatch(const rl_orbis_pm4_dispatch *d)
{
    return d->header == 0xc0031500u || d->header == 0xc0011600u || d->header == 0xc0021600u;
}

enum { USER_SGPR_MASK = 0x3e, TGID_X_EN = 0x80, WAVE32_INITIATOR = 0x8041 };

static bool native_wave32(const rl_orbis_pm4_dispatch *d)
{
    return native_dispatch(d) && d->initiator == WAVE32_INITIATOR;
}

static uint32_t user_sgprs(uint32_t rsrc2)
{
    return (rsrc2 & USER_SGPR_MASK) >> 1;
}

/** @brief AMD PAL c5e80007 gfx9_plus_merged_mask.h:495-505.
 * TG_SIZE and scratch are named even though their input ABIs are not translated.
 */
static const char *rsrc2_mismatch(uint32_t live, uint32_t compiled)
{
    static const struct { uint32_t mask; const char *reason; } fields[] = {
        { 0x00000001u, "unsupported COMPUTE_PGM_RSRC2.SCRATCH_EN" },
        { USER_SGPR_MASK, "unsupported COMPUTE_PGM_RSRC2.USER_SGPR" },
        { 0x00000040u, "unsupported COMPUTE_PGM_RSRC2.TRAP_PRESENT" },
        { TGID_X_EN, "unsupported COMPUTE_PGM_RSRC2.TGID_X_EN" },
        { 0x00000100u, "unsupported COMPUTE_PGM_RSRC2.TGID_Y_EN" },
        { 0x00000200u, "unsupported COMPUTE_PGM_RSRC2.TGID_Z_EN" },
        { 0x00000400u, "unsupported COMPUTE_PGM_RSRC2.TG_SIZE_EN" },
        { 0x00001800u, "unsupported COMPUTE_PGM_RSRC2.TIDIG_COMP_CNT" },
        { 0x00ff8000u, "unsupported COMPUTE_PGM_RSRC2.LDS_SIZE" },
        { 0x7f006000u, "unsupported COMPUTE_PGM_RSRC2.EXCP_EN" },
        { 0x80000000u, "unsupported COMPUTE_PGM_RSRC2 reserved bit" },
    };
    uint32_t difference = live ^ compiled;
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
        if (difference & fields[i].mask)
            return fields[i].reason;
    return NULL;
}

/** @brief AMD PAL c5e80007 gfx9_plus_merged_shift.h:456-467: native uses CS enable
 * and ORDER_MODE; W32 selects the bounded singleton raw profile. FORCE_START,
 * THREAD_DIMENSIONS and PARTIAL_TG remain unsupported.
 */
const char *rl_orbis_compute_state(const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d, const rl_orbis_compute *k)
{
    if (p->profile != &rl_orbis_pm4_gfx10)
        return "unsupported compute profile";
    if (rl_orbis_pm4_reg(p, 0x2e12) & (1u << 20))
        return "unsupported COMPUTE_PGM_RSRC1.PRIV";
    if (rl_orbis_pm4_reg(p, 0x2e12) & (1u << 22))
        return "unsupported COMPUTE_PGM_RSRC1.DEBUG_MODE";
    uint32_t local_x = rl_orbis_pm4_reg(p, 0x2e07);
    bool native = native_dispatch(d);
    bool wave32 = native_wave32(d);
    bool live = k && k->view_abi;
    if (k) {
        bool cos = k->table_abi == COS_TABLE_ABI;
        bool payload = k->cos_table_zstd || k->cos_table_zstd_size || k->cos_table_decode;
        if (cos && (!k->cos_table_zstd || k->cos_table_zstd_size != 1534194 || !k->cos_table_decode))
            return "V_COS_F32 table ABI mismatch";
        if (k->table_abi > COS_TABLE_ABI || (payload && !cos) ||
            (k->table_abi && (k->view_abi != 2 || !k->wave64 || (k->rsrc1_mode & 0x8ff000u) != 0xc0000u)) ||
            rsq_binding(k) != (k->table_abi != 0))
            return (cos || payload) ? "V_COS_F32 table ABI mismatch" : "V_RSQ_F32 table ABI mismatch";
    }
    bool multi_lane = native && local_x > 1;
    uint32_t remaining = wave32 ? 32 : 64;
    if (live && k->view_abi == 2 && k->rsrc2 == 0x88 && !k->image_read.load_words &&
        (!k->image_store.load_words || (k->image_store_1d && k->wave64)) &&
        k->threads[0] == 128 && k->threads[1] == 1 && k->threads[2] == 1)
        remaining = 128;
    if (live && (!native || k->wave64 == wave32))
        return "compute live view wave width mismatch";
    if (live && (!d->x || !d->y || !d->z))
        return "compute live view requires nonzero workgroup counts";
    if (native) {
        if (d->initiator != (1u | 1u << 6) && !wave32)
            return "unsupported native COMPUTE_DISPATCH_INITIATOR controls";
        if (!live && wave32 && (local_x < 2 || local_x > 64))
            return "unsupported native wave32 COMPUTE_NUM_THREAD_X (expected 2..64)";
        if (!live && !wave32 && local_x > 32)
            return "unsupported native wave64 COMPUTE_NUM_THREAD_X (expected 1..32)";
        if (!live && (!d->x || d->x > 65535 || d->y != 1 || d->z != 1))
            return "unsupported native workgroup counts (expected X=1..65535 and Y=Z=1)";
    } else {
        if (d->header != 0xc0031502u && d->header != 0xc0011602u)
            return "unsupported compute packet header controls";
        if ((d->initiator & ~4u) != 0x8001)
            return "unsupported legacy COMPUTE_DISPATCH_INITIATOR controls";
        if (d->x != 1 || d->y != 1 || d->z != 1)
            return "unsupported legacy workgroup counts";
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (rl_orbis_pm4_reg(p, 0x2e04 + i))
            return "unsupported COMPUTE_START offset";
        uint32_t threads = rl_orbis_pm4_reg(p, 0x2e07 + i);
        if (live) {
            if (!threads || threads != k->threads[i])
                return "compute live view COMPUTE_NUM_THREAD state mismatch";
            if (threads > remaining)
                return "compute live view requires at most one wave per workgroup";
            remaining /= threads;
        } else if (threads != 1 && (i != 0 || !multi_lane))
            return "unsupported COMPUTE_NUM_THREAD state";
    }
    uint32_t rsrc2 = rl_orbis_pm4_reg(p, 0x2e13);
    uint32_t compiled = multi_lane ? 0x88 : (rsrc2 & USER_SGPR_MASK) | (native ? TGID_X_EN : 0);
    if (user_sgprs(rsrc2) > 16)
        return "unsupported COMPUTE_PGM_RSRC2.USER_SGPR count";
    if (live) {
        if ((rsrc2 & 0x1800u) == 0x1800u)
            return "unsupported COMPUTE_PGM_RSRC2.TIDIG_COMP_CNT";
        const char *field = rsrc2_mismatch(rsrc2, k->rsrc2);
        if (field)
            return field;
        compiled = rsrc2 & (USER_SGPR_MASK | 0x380u | 0x1800u | 0xff8000u);
    }
    const char *mismatch = rsrc2_mismatch(rsrc2, compiled);
    if (mismatch)
        return mismatch;
    if (rl_orbis_pm4_reg(p, 0x2e28))
        return "unsupported compute scratch state";
    return NULL;
}

static bool native_raw(const rl_orbis_compute *k)
{
    return k->raw_buffer && (k->rsrc2 & TGID_X_EN);
}

static bool matches(const rl_orbis_compute *k, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d)
{
    const bool native = native_dispatch(d);
    if (!k || (k->view_abi || k->group_store || native_raw(k)) != native ||
        k->wave64 != (native && !native_wave32(d)))
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (rl_orbis_pm4_reg(p, 0x2e07 + i) != k->threads[i])
            return false;
    if (!k->code || !k->code_bytes || k->code_bytes % 4 || !k->spv || k->spv_bytes < 20 || k->spv_bytes % 4)
        return false;
    if (k->view_abi) {
        if (k->view_abi > 2 || k->group_store || k->recipe || k->recipe_count)
            return false;
    } else if (!k->bytes || k->bytes % 4 || k->base % 4 || k->base > UINT64_MAX - k->bytes) {
        return false;
    }
    uint32_t rsrc1_mask = 0x8ff000u | (k->rsrc1_dx10 ? 1u << 21 : 0);
    if ((!k->view_abi && rsrc2_mismatch(rl_orbis_pm4_reg(p, 0x2e13), k->rsrc2)) ||
        (rl_orbis_pm4_reg(p, 0x2e12) & rsrc1_mask) != k->rsrc1_mode)
        return false;
    uint32_t hi = rl_orbis_pm4_reg(p, 0x2e0d);
    if (hi > 255)
        return false;
    uint64_t pc = ((uint64_t)hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0c) << 8);
    if (k->code_bytes > (UINT64_C(1) << 48) - pc)
        return false;
    for (size_t i = 0; i < k->code_bytes / 4; i++) {
        uint32_t w;
        if (!rl_shadow_read(p, SH_SHADER, pc + i * 4, &w, 4) || w != k->code[i])
            return false;
    }
    return true;
}

enum { PIPELINE_LIMIT = 16, PIPELINE_KEY_BUDGET = 16 * 1024 * 1024 };

typedef struct compute_pipeline {
    rlvk_handle pipeline, layout, sets;
    uint32_t *code;
    size_t bytes;
    bool table, dispatch_base;
} compute_pipeline;

typedef struct compute_cache {
    const rlvk_dev *v;
    unsigned used;
    compute_pipeline entries[PIPELINE_LIMIT];
} compute_cache;

static pthread_mutex_t pipeline_lock = PTHREAD_MUTEX_INITIALIZER;
static compute_cache pipelines;
static bool pipeline_cleanup;

static void drop_pipeline(const rlvk_dev *v, compute_pipeline *entry)
{
    v->vkDestroyPipeline(v->device, entry->pipeline, NULL);
    v->vkDestroyPipelineLayout(v->device, entry->layout, NULL);
    v->vkDestroyDescriptorSetLayout(v->device, entry->sets, NULL);
    free(entry->code);
}

static void check_pipelines(const rlvk_dev *v)
{
    compute_cache stale = { 0 };
    pthread_mutex_lock(&pipeline_lock);
    if (pipelines.used && (pipelines.v != v || rl_vkdev_lost())) {
        stale = pipelines;
        pipelines = (compute_cache){ 0 };
    }
    pthread_mutex_unlock(&pipeline_lock);
    for (unsigned i = 0; i < stale.used; ++i)
        drop_pipeline(stale.v, &stale.entries[i]);
}

static bool take_pipeline(const rlvk_dev *v, const rl_orbis_compute *k, compute_pipeline *out)
{
    bool found = false;
    pthread_mutex_lock(&pipeline_lock);
    for (unsigned i = pipelines.v == v && !rl_vkdev_lost() ? pipelines.used : 0; i; --i) {
        compute_pipeline *entry = &pipelines.entries[i - 1];
        if (entry->bytes == k->spv_bytes && entry->table == (k->table_abi != 0) &&
            entry->dispatch_base == (k->view_abi != 0) && !memcmp(entry->code, k->spv, k->spv_bytes)) {
            *out = *entry;
            memmove(entry, entry + 1, (pipelines.used - i) * sizeof *entry);
            pipelines.entries[--pipelines.used] = (compute_pipeline){ 0 };
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&pipeline_lock);
    return found;
}

static void save_pipeline(const rlvk_dev *v, const rl_orbis_compute *k, compute_pipeline *entry)
{
    if (k->spv_bytes > PIPELINE_KEY_BUDGET || rl_vkdev_lost())
        return;
    if (!entry->code) {
        entry->code = malloc(k->spv_bytes);
        if (!entry->code)
            return;
        rl_bulk_copy(entry->code, k->spv, k->spv_bytes);
        entry->bytes = k->spv_bytes;
        entry->table = k->table_abi != 0;
        entry->dispatch_base = k->view_abi != 0;
    }
    compute_pipeline evicted[PIPELINE_LIMIT];
    unsigned drop = 0;
    pthread_mutex_lock(&pipeline_lock);
    if (!pipeline_cleanup)
        pipeline_cleanup = atexit(rl_orbis_compute_reset) == 0;
    if (pipeline_cleanup && !rl_vkdev_lost() && (!pipelines.used || pipelines.v == v)) {
        pipelines.v = v;
        size_t bytes = entry->bytes;
        for (unsigned i = 0; i < pipelines.used; ++i)
            bytes += pipelines.entries[i].bytes;
        while (pipelines.used - drop == PIPELINE_LIMIT || bytes > PIPELINE_KEY_BUDGET) {
            evicted[drop] = pipelines.entries[drop];
            bytes -= evicted[drop].bytes;
            ++drop;
        }
        if (drop) {
            pipelines.used -= drop;
            memmove(pipelines.entries, pipelines.entries + drop, pipelines.used * sizeof *entry);
        }
        pipelines.entries[pipelines.used++] = *entry;
        *entry = (compute_pipeline){ 0 };
    }
    pthread_mutex_unlock(&pipeline_lock);
    for (unsigned i = 0; i < drop; ++i)
        drop_pipeline(v, &evicted[i]);
}

typedef struct dispatch_program {
    const rlvk_dev *v;
    compute_pipeline bundle;
} dispatch_program;

typedef struct job {
    rlvk_retired retired;
    const rlvk_dev *v;
    rlvk_handle commands, descriptors, fence;
    compute_pipeline program;
    rlvk_buf buf[2];
} job;

static void destroy(rlvk_retired *entry)
{
    job *j = (job *)entry;
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    v->vkDestroyFence(dev, j->fence, NULL);
    v->vkDestroyCommandPool(dev, j->commands, NULL);
    v->vkDestroyDescriptorPool(dev, j->descriptors, NULL);
    drop_pipeline(v, &j->program);
    for (unsigned i = 0; i < 2; i++)
        rl_vkdev_buf_free(v, &j->buf[i]);
    free(j);
}

/** @brief X-fast serial execution is one legal order for groups that do not
 * race. Both buffers, including the sticky fault record, are shared across
 * groups. A failed attempt discards the whole grid; retry starts at (0,0,0).
 */
static bool record_grid(const job *j, rlvk_handle cmd, const rl_orbis_pm4_dispatch *d)
{
    const rlvk_dev *v = j->v;
    typedef void(RLVK_CALL *dispatch_fn)(rlvk_handle, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    dispatch_fn dispatch = (dispatch_fn)v->gipa(v->instance, "vkCmdDispatchBase");
    if (!dispatch)
        return false;
    VkBufferMemoryBarrier buffers[2];
    for (unsigned i = 0; i < 2; ++i) {
        buffers[i] = (VkBufferMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
            .srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT,
            .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
            .buffer = (VkBuffer)j->buf[i].buffer,
            .size = j->buf[i].size,
        };
    }
    for (uint32_t z = 0; z < d->z; ++z) {
        for (uint32_t y = 0; y < d->y; ++y) {
            for (uint32_t x = 0; x < d->x; ++x) {
                if (x || y || z)
                    v->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                            0, 0, NULL, 2, buffers, 0, NULL);
                dispatch(cmd, x, y, z, 1, 1, 1);
            }
        }
    }
    return true;
}

enum { STORAGE_LIMIT = 1024 * 1024 * 1024, STORAGE_STEP = 64 * 1024 * 1024 };

static bool make_storage(const rlvk_dev *v, rlvk_buf *buffer, size_t bytes, bool sparse)
{
    if (buffer->buffer)
        return buffer->size >= bytes;
    if (sparse && bytes >= STORAGE_STEP && bytes < STORAGE_LIMIT) {
        size_t capacity = (bytes + STORAGE_STEP - 1) & ~(size_t)(STORAGE_STEP - 1);
        if (capacity > bytes && capacity <= max_storage_range) {
            if (rl_vkdev_buf_make(v, buffer, capacity, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, true))
                return true;
            if (rl_vkdev_lost())
                return false;
        }
    }
    return rl_vkdev_buf_make(v, buffer, bytes, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, true);
}

enum image_page { IMAGE_GAP, IMAGE_INPUT, IMAGE_OUTPUT, IMAGE_TABLE };
enum { IMAGE_MIN_PAGES = 64, IMAGE_HINT_PAGES = 256, VIEW_READ_ONLY = 0, VIEW_IMAGE_STORE_ONLY = 2 };

static void upload_pages(uint8_t *dst, const uint8_t *src, size_t n, const uint8_t *pages)
{
    if (!pages) {
        rl_bulk_copy(dst, src, n);
        return;
    }
    for (size_t i = 0; i < n; i += RL_ORBIS_PAGE)
        if (pages[i / RL_ORBIS_PAGE] != IMAGE_GAP)
            memcpy(dst + i, src + i, RL_ORBIS_PAGE);
}

static bool create_bound_pipeline(const rlvk_dev *v, compute_pipeline *program, const uint32_t *spv, size_t bytes,
                                  unsigned count, const rlvk_descriptor_set_layout_binding *bindings, bool base)
{
    rlvk_handle module;
    rlvk_handle dev = v->device;
    rlvk_descriptor_set_layout_create_info sl = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                  .bindingCount = count,
                                                  .pBindings = bindings };
    rlvk_pipeline_layout_create_info pl = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                            .setLayoutCount = 1,
                                            .pSetLayouts = &program->sets };
    rlvk_shader_module_create_info sm = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = spv };
    if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &sl, NULL, &program->sets)) ||
        rl_vkdev_result(v->vkCreatePipelineLayout(dev, &pl, NULL, &program->layout)) ||
        rl_vkdev_result(v->vkCreateShaderModule(dev, &sm, NULL, &module)))
        return false;
    rlvk_compute_pipeline_create_info cp = { .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
                                             .flags = base ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0,
                                             .stage = { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                        .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
                                                        .module = module,
                                                        .pName = "main" },
                                             .layout = program->layout,
                                             .basePipelineIndex = -1 };
    rlvk_result result = rl_vkdev_result(v->vkCreateComputePipelines(dev, 0, 1, &cp, NULL, &program->pipeline));
    v->vkDestroyShaderModule(dev, module, NULL);
    return result == RLVK_SUCCESS;
}

static bool create_pipeline(const rlvk_dev *v, const rl_orbis_compute *k, compute_pipeline *program)
{
    const unsigned count = k->table_abi ? 3 : 2;
    rlvk_descriptor_set_layout_binding bindings[3];
    for (unsigned i = 0; i < count; i++) {
        bindings[i] = (rlvk_descriptor_set_layout_binding){ .binding = i,
                                                            .descriptorCount = 1,
                                                            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                            .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT };
    }
    return create_bound_pipeline(v, program, k->spv, k->spv_bytes, count, bindings, k->view_abi != 0);
}

static bool acquire_program(dispatch_program *program, const rl_orbis_compute *k)
{
    const rlvk_dev *v = program->v;
    check_pipelines(v);
    if (!v || rl_vkdev_lost())
        return false;
    if (take_pipeline(v, k, &program->bundle) || create_pipeline(v, k, &program->bundle))
        return true;
    drop_pipeline(v, &program->bundle);
    program->bundle = (compute_pipeline){ 0 };
    check_pipelines(v);
    return false;
}

static bool finish_program(dispatch_program *program, const rl_orbis_compute *k, bool ok)
{
    if (ok)
        save_pipeline(program->v, k, &program->bundle);
    if (program->bundle.pipeline)
        drop_pipeline(program->v, &program->bundle);
    check_pipelines(program->v);
    return ok;
}

/** @brief Only the sparse attempt discards every fault and retries serially.
 * The AOT image_store proof gives one terminal write per affine XYZ tuple;
 * sparse rights allow no target reads or other stores. */
static bool independent_image_grid(const rl_orbis_compute *k, const rl_orbis_pm4_dispatch *d, const uint8_t *pages)
{
    return pages && k->view_abi == 2 && k->image_store.load_words && !k->image_store_1d && k->wave64 &&
           k->threads[2] == 1 && (uint64_t)k->threads[0] * k->threads[1] == 64 &&
           (uint64_t)d->x * k->threads[0] <= UINT32_MAX && (uint64_t)d->y * k->threads[1] <= UINT32_MAX;
}

static bool typed_grid_shape(const rl_orbis_compute *k, const rl_orbis_pm4_dispatch *d)
{
    return k->typed_grid && k->view_abi == 2 && k->root_kind == RL_ORBIS_COMPUTE_TYPED_BUFFER &&
           k->wave64 && k->threads[0] == 64 && k->threads[1] == 1 && k->threads[2] == 1 &&
           d->x && d->x <= UINT32_MAX / 64 && d->y == 1 && d->z == 1;
}

/** @brief The complete indexed extent must fit the uploaded window even for
 * direct dispatch callers. Otherwise preserve the ordered first miss. */
static bool independent_typed_grid(const rl_orbis_compute *k, const rl_orbis_pm4_dispatch *d, const uint32_t *abi)
{
    if (!typed_grid_shape(k, d))
        return false;
    uint32_t root = k->pointer_pair - 1;
    if (root >= 16 || root + 3 >= user_sgprs(k->rsrc2))
        return false;
    uint32_t high = abi[root + 1];
    uint64_t base = abi[root] | ((uint64_t)(high & 0xffffu) << 32);
    uint32_t stride = high >> 16;
    uint64_t span = (uint64_t)stride * abi[root + 2];
    return k->typed_records && k->typed_records == abi[root + 2] &&
           !(base % 4) && stride >= 16 && !(stride % 4) && stride < (1u << 14) &&
           base >= k->base && span <= k->bytes && base - k->base <= k->bytes - span;
}

static bool flush_compute(const rlvk_dev *v, const rlvk_buf *buf)
{
    if (buf->coherent)
        return true;
    rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = buf->memory, .size = UINT64_MAX };
    return rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)) == RLVK_SUCCESS;
}

static bool compute_set(job *j, unsigned count, const rlvk_descriptor_pool_size *sizes, rlvk_handle *set)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = count, .pPoolSizes = sizes
    };
    if (rl_vkdev_result(v->vkCreateDescriptorPool(dev, &dp, NULL, &j->descriptors)))
        return false;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = j->descriptors,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &j->program.sets };
    return rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &da, set)) == RLVK_SUCCESS;
}

static bool begin_compute(job *j, rlvk_handle set, rlvk_handle *cmd)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    rlvk_command_pool_create_info pool = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = v->family };
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (rl_vkdev_result(v->vkCreateCommandPool(dev, &pool, NULL, &j->commands)) ||
        rl_vkdev_result(v->vkCreateFence(dev, &fi, NULL, &j->fence)))
        return false;
    rlvk_command_buffer_allocate_info alloc = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
                                                .commandPool = j->commands,
                                                .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                .commandBufferCount = 1 };
    rlvk_command_buffer_begin_info begin = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
                                             .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (rl_vkdev_result(v->vkAllocateCommandBuffers(dev, &alloc, cmd)) || rl_vkdev_result(v->vkBeginCommandBuffer(*cmd, &begin)))
        return false;
    v->vkCmdBindPipeline(*cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, j->program.pipeline);
    v->vkCmdBindDescriptorSets(*cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, j->program.layout, 0, 1, &set, 0, NULL);
    return true;
}

static bool prepare(job *j, const rl_orbis_compute *k, const rl_orbis_pm4_dispatch *d,
                    const uint32_t *abi, const void *memory, const uint8_t *pages, rlvk_handle *cmd)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    const unsigned count = k->table_abi ? 3 : 2;
    for (unsigned i = 0; i < 2; i++) {
        size_t n = i ? k->bytes : abi_bytes(k);
        if (!make_storage(v, &j->buf[i], n, i && pages))
            return false;
        upload_pages(j->buf[i].map, i ? memory : abi, n, i ? pages : NULL);
        if (!flush_compute(v, &j->buf[i]))
            return false;
    }
    rlvk_descriptor_pool_size ps = { .type = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = count };
    rlvk_handle set;
    if (!compute_set(j, 1, &ps, &set))
        return false;
    for (unsigned i = 0; i < count; i++) {
        const rlvk_buf *buf = i == MATH_TABLE_BINDING ? &math_buffers[k->table_abi - 1] : &j->buf[i];
        rlvk_descriptor_buffer_info info = { .buffer = buf->buffer, .range = i == 1 ? k->bytes : buf->size };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                        .dstSet = set,
                                        .dstBinding = i,
                                        .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        .descriptorCount = 1,
                                        .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    if (!begin_compute(j, set, cmd))
        return false;
    if (independent_typed_grid(k, d, abi)) {
        uint32_t groups = 1 + (k->typed_records - 1) / 64;
        v->vkCmdDispatch(*cmd, groups < d->x ? groups : d->x, 1, 1);
    } else if (k->view_abi && !independent_image_grid(k, d, pages)) {
        if (!record_grid(j, *cmd, d))
            return false;
    } else {
        v->vkCmdDispatch(*cmd, d->x, d->y, d->z);
    }
    rlvk_memory_barrier barrier = { .sType = RLVK_ST_MEMORY_BARRIER,
                                    .srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT,
                                    .dstAccessMask = RLVK_ACCESS_HOST_READ_BIT };
    v->vkCmdPipelineBarrier(*cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL,
                            0, NULL);
    return rl_vkdev_result(v->vkEndCommandBuffer(*cmd)) == RLVK_SUCCESS;
}

typedef struct compute_storage {
    const rlvk_dev *owner;
    rlvk_buf buffer;
    uint8_t *snapshot;
} compute_storage;

static pthread_mutex_t storage_lock = PTHREAD_MUTEX_INITIALIZER;
static compute_storage idle_storage;
static bool storage_cleanup;

static void drop_storage(compute_storage storage)
{
    if (storage.owner)
        rl_vkdev_buf_free(storage.owner, &storage.buffer);
    free(storage.snapshot);
}

void rl_orbis_compute_reset(void)
{
    check_pipelines(NULL);
    pthread_mutex_lock(&storage_lock);
    compute_storage storage = idle_storage;
    idle_storage = (compute_storage){ 0 };
    pthread_mutex_unlock(&storage_lock);
    drop_storage(storage);
}

static compute_storage take_storage(size_t bytes)
{
    if (bytes < RL_ORBIS_PAGE)
        return (compute_storage){ 0 };
    pthread_mutex_lock(&storage_lock);
    compute_storage storage = idle_storage;
    idle_storage = (compute_storage){ 0 };
    pthread_mutex_unlock(&storage_lock);
    if (storage.buffer.size >= bytes && storage.owner == rl_vkdev() && !rl_vkdev_lost())
        return storage;
    drop_storage(storage);
    return (compute_storage){ 0 };
}

static void release_storage(compute_storage storage)
{
    if (storage.buffer.size >= RL_ORBIS_PAGE && storage.buffer.size <= STORAGE_LIMIT) {
        pthread_mutex_lock(&storage_lock);
        if (!storage_cleanup)
            storage_cleanup = atexit(rl_orbis_compute_reset) == 0;
        if (storage_cleanup && !idle_storage.owner && !rl_vkdev_lost()) {
            idle_storage = storage;
            storage = (compute_storage){ 0 };
        }
        pthread_mutex_unlock(&storage_lock);
    }
    drop_storage(storage);
}

typedef struct compute_output {
    compute_storage storage;
    uint8_t *bytes;
    size_t offset, size;
} compute_output;

static bool collect_output(const rl_orbis_compute *k, uint32_t *abi, const uint8_t *before, const uint8_t *after,
                           const uint8_t *pages, compute_output *output)
{
    size_t first = k->bytes, end = 0;
    for (size_t off = 0; off < k->bytes;) {
        size_t size = k->bytes - off < RL_ORBIS_PAGE ? k->bytes - off : RL_ORBIS_PAGE;
        if ((!pages || pages[off / RL_ORBIS_PAGE] != IMAGE_GAP) &&
            memcmp(before + off, after + off, size)) {
            if (k->view_abi == 2 && !abi[VIEW_WORDS + off / RL_ORBIS_PAGE]) {
                abi[ABI_FAULT] |= VIEW_INPUT_STORE;
                return false;
            }
            if (off < first)
                first = off;
            end = off + size;
        }
        off += size;
    }
    if (!end)
        return true;
    output->bytes = malloc(end - first);
    if (!output->bytes)
        return false;
    rl_bulk_copy(output->bytes, after + first, end - first);
    output->offset = first;
    output->size = end - first;
    return true;
}

static rlvk_result submit_compute(job *j, rlvk_handle cmd)
{
    const rlvk_dev *v = j->v;
    rlvk_submit_info sub = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    rlvk_result result = rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &sub, j->fence));
    rl_vkdev_guest_queue_unlock();
    return result;
}

#include "compute_image_run.inc"

static bool execute(dispatch_program *program, const rl_orbis_compute *k, const rl_orbis_pm4_dispatch *d, uint32_t *abi, void *memory,
                    const uint8_t *pages, compute_output *output)
{
    const rlvk_dev *v = program->v;
    if (rl_vkdev() != v || rl_vkdev_lost() || !program->bundle.pipeline)
        return false;
    job *j = calloc(1, sizeof *j);
    if (!j)
        return false;
    j->v = v;
    if (output->storage.owner && output->storage.owner != v) {
        free(j);
        return false;
    }
    j->buf[1] = output->storage.buffer;
    output->storage = (compute_storage){ 0 };
    j->program = program->bundle;
    program->bundle = (compute_pipeline){ 0 };
    rlvk_handle cmd;
    bool ok = false;
    if (prepare(j, k, d, abi, memory, pages, &cmd)) {
        rlvk_result result = submit_compute(j, cmd);
        if (result == RLVK_SUCCESS) {
            if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX)) != RLVK_SUCCESS) {
                rl_vkdev_retire(&j->retired, destroy);
                return false;
            }
            if (rl_vkdev_read_begin(v, &j->buf[0]) == RLVK_SUCCESS) {
                memcpy(abi, j->buf[0].map, (k->view_abi ? VIEW_WORDS : ABI_WORDS) * sizeof *abi);
                rl_vkdev_read_end();
                if (!abi[ABI_FAULT] && rl_vkdev_read_begin(v, &j->buf[1]) == RLVK_SUCCESS) {
                    ok = collect_output(k, abi, memory, j->buf[1].map, pages, output);
                    rl_vkdev_read_end();
                    if (ok) {
                        output->storage.owner = v;
                        output->storage.buffer = j->buf[1];
                        j->buf[1] = (rlvk_buf){ 0 };
                    }
                }
                if (ok || (k->view_abi && abi[ABI_FAULT])) {
                    program->bundle = j->program;
                    j->program = (compute_pipeline){ 0 };
                }
            }
        }
    }
    destroy(&j->retired);
    return ok;
}

const rl_orbis_compute *rl_orbis_compute_select(const rl_orbis_compute *kernels, size_t count, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d, const char **reason)
{
    const char *legacy = rl_orbis_compute_state(p, d, NULL);
    const char *failure = legacy;
    const rl_orbis_compute *found = NULL;
    for (size_t i = 0; kernels && i < count; i++) {
        const rl_orbis_compute *k = &kernels[i];
        if ((!k->view_abi && legacy) || !matches(k, p, d))
            continue;
        const char *error = rl_orbis_compute_state(p, d, k);
        if (error) {
            failure = error;
            continue;
        }
        if (found) {
            found = NULL;
            failure = "ambiguous AOT shader";
            break;
        }
        found = k;
    }
    if (reason)
        *reason = found ? NULL : failure;
    return found;
}

/** @brief RDNA 2 ISA §8.1.5 Tables 31–35. Only an indexed, linear V# with
 * identity select and four 32-bit channels can use the structured span.
 * Permit either RESOURCE_LEVEL value by compatibility inference, as with
 * ordered vertex tables; this is not a native-hardware claim. */
static const char *bind_typed_buffer(rl_orbis_compute *k, const rl_orbis_pm4 *p)
{
    uint32_t root = k->pointer_pair - 1;
    if (k->view_abi != 2 || root >= 16 || root % 4 || root + 3 >= user_sgprs(k->rsrc2) ||
        k->displacement || k->anchor_bytes)
        return "compute typed buffer invalid user V# root";
    uint32_t reg = USER_DATA + root;
    uint32_t first = reg - p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < 4; ++i)
        if (!p->written[RL_PM4_SH][first + i])
            return "compute typed buffer unwritten user V#";
    uint32_t low = rl_orbis_pm4_reg(p, reg);
    uint32_t hi = rl_orbis_pm4_reg(p, reg + 1);
    uint32_t count = rl_orbis_pm4_reg(p, reg + 2);
    uint32_t control = rl_orbis_pm4_reg(p, reg + 3);
    uint32_t format = (control >> 12) & 127u;
    uint32_t stride = (hi >> 16) & 0x3fffu;
    if (hi >> 30)
        return "compute typed buffer unsupported swizzle";
    if ((control & 0xfffu) != 0xfacu)
        return "compute typed buffer unsupported DST_SEL";
    if (format < 75 || format > 77)
        return "compute typed buffer unsupported FORMAT";
    if (stride < 16 || stride % 4)
        return "compute typed buffer unsupported STRIDE";
    if ((control >> 21) & 3u)
        return "compute typed buffer unsupported INDEX_STRIDE";
    if (control & (1u << 23))
        return "compute typed buffer unsupported ADD_TID";
    if ((control >> 28) & 3u)
        return "compute typed buffer unsupported OOB_SELECT";
    if (control >> 30)
        return "compute typed buffer unsupported TYPE";
    if (control & 0x0e180000u)
        return "compute typed buffer reserved V# bits";
    uint64_t base = low | ((uint64_t)(hi & 0xffffu) << 32);
    uint64_t span = (uint64_t)count * stride;
    if (base % 4)
        return "compute typed buffer misaligned BASE_ADDRESS";
    if (!count)
        return "compute typed buffer zero NUM_RECORDS";
    if (span > SIZE_MAX || span > (UINT64_C(1) << 48) - base)
        return "compute typed buffer extent overflow";
    k->base = base;
    k->view_anchor = base;
    k->bytes = (size_t)span;
    if (k->typed_grid)
        k->typed_records = count;
    return NULL;
}

/** @brief Indexed vector tuples use only untyped dword loads and stores.
 * RDNA 2 ISA §8.1.4 Table 31 derives their format and channel selection
 * from the opcode, except invalid FORMAT. Accept either RESOURCE_LEVEL
 * by PS5 compatibility inference, not as a native-hardware claim. */
static const char *bind_indexed_buffers(rl_orbis_compute *k, const rl_orbis_pm4 *p)
{
    uint64_t lo = UINT64_MAX, hi = 0;
    if (k->view_abi != 2)
        return "compute indexed V# requires guarded view";
    for (size_t i = 0; i < sizeof k->indexed / sizeof *k->indexed; ++i) {
        uint32_t need = k->indexed[i].extent;
        if (!need)
            continue;
        uint32_t pair = k->indexed[i].pair;
        if (pair > 12 || pair + 3 >= user_sgprs(k->rsrc2))
            return "compute indexed V# invalid user tuple";
        for (size_t j = 0; j < i; ++j)
            if (k->indexed[j].extent && k->indexed[j].pair < pair + 4 && pair < k->indexed[j].pair + 4)
                return "compute indexed V# overlapping user tuples";
        uint32_t reg = USER_DATA + pair;
        uint32_t first = reg - p->profile->ranges[RL_PM4_SH].first;
        for (unsigned j = 0; j < 4; ++j)
            if (!p->written[RL_PM4_SH][first + j])
                return "compute indexed V# unwritten user word";
        uint32_t low = rl_orbis_pm4_reg(p, reg);
        uint32_t upper = rl_orbis_pm4_reg(p, reg + 1);
        uint32_t count = rl_orbis_pm4_reg(p, reg + 2);
        uint32_t flags = rl_orbis_pm4_reg(p, reg + 3);
        if (upper >> 30)
            return "compute indexed V# unsupported SWIZZLE";
        uint32_t stride = upper >> 16;
        if (k->indexed[i].scalar) {
            if (!stride)
                stride = 1;
            if (k->indexed[i].write || (uint64_t)stride * count < need)
                return "compute indexed V# invalid scalar byte extent";
            if (flags >> 28 != 3)
                return "compute indexed V# unsupported scalar OOB_SELECT or TYPE";
            uint32_t form = flags & ~0x30000000u;
            if (form != 0x01014facu && form != 0x01014004u)
                return "compute indexed V# unsupported FORMAT or control";
        } else {
            if (stride < need || stride % 4)
                return "compute indexed V# unsupported STRIDE";
            if (flags & 0xe0000000u)
                return "compute indexed V# unsupported OOB_SELECT or TYPE";
            if (!(flags & 0x0007f000u))
                return "compute indexed V# invalid FORMAT";
            if (flags & (1u << 23))
                return "compute indexed V# unsupported ADD_TID";
            if (flags & 0x0e180000u)
                return "compute indexed V# reserved V# control";
            if (flags & 0x00600000u)
                return "compute indexed V# unsupported INDEX_STRIDE";
        }
        uint64_t base = low | ((uint64_t)(upper & 0xffffu) << 32);
        uint64_t span = (uint64_t)stride * count;
        if (base % 4 || !count || span > (UINT64_C(1) << 48) - base)
            return "compute indexed V# invalid BASE_ADDRESS or NUM_RECORDS";
        uint64_t end = base + span;
        for (size_t j = 0; j < i; ++j)
            if (k->indexed_span[j].lo < end && base < k->indexed_span[j].hi)
                return "compute indexed V# overlapping distinct tuples";
        k->indexed_span[i].lo = base;
        k->indexed_span[i].hi = end;
        if (base < lo)
            lo = base;
        if (end > hi)
            hi = end;
    }
    if (lo >= hi || hi - lo > SIZE_MAX)
        return "compute indexed V# invalid binding window";
    k->base = lo;
    k->bytes = (size_t)(hi - lo);
    return NULL;
}

static bool scalar_width(uint32_t bytes)
{
    return bytes == 4 || bytes == 8 || bytes == 16 || bytes == 32 || bytes == 64;
}

static bool scalar_range(const rl_orbis_pm4 *p, uint32_t pair, uint32_t offset, uint32_t bytes, uint64_t *at)
{
    uint64_t addr = rl_orbis_pm4_reg(p, USER_DATA + pair) |
                    ((uint64_t)rl_orbis_pm4_reg(p, USER_DATA + pair + 1) << 32);
    if (!scalar_width(bytes) || offset >= (1u << 20) || (offset | addr) % 4 || addr >= (UINT64_C(1) << 48) ||
        offset + bytes > (UINT64_C(1) << 48) - addr)
        return false;
    *at = addr + offset;
    return true;
}

/** @brief AMD RDNA 2 ISA §8.1.5 Table 35, Mesa d31140da gfx10-rsrc.json.
 * Raw dword accesses must fit NUM_RECORDS bytes including displacement.
 * Restrict to identity DST_SEL, 32_UINT, resource level 1, OOB_SELECT 3.
 */
const char *rl_orbis_compute_bind(rl_orbis_compute *k, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d)
{
    bool images = k->image_read.load_words || k->image_store.load_words;
    if (images && (k->second_pair || k->second_bytes || k->second_displacement || k->second_anchor))
        return "compute image read with second scalar range is unsupported";
    if (k->image_store_1d && (!k->image_store.load_words || k->image_read.load_words || k->rsrc2 != 0x88 ||
        k->threads[0] != 128 || k->threads[1] != 1 || k->threads[2] != 1 || d->x != 32 || d->y != 1 || d->z != 1))
        return "compute 1D image store requires exactly 32 X groups of 128 threads";
    if (k->image_store.load_words) {
        if (k->view_abi != 2 || k->root_kind != RL_ORBIS_COMPUTE_POINTER || !k->wave64 ||
            !k->threads[0] || !k->threads[1] || k->threads[2] != 1 ||
            d->x > UINT32_MAX / k->threads[0] || d->y > UINT32_MAX / k->threads[1])
            return "compute image store cannot prove disjoint launch coordinates";
    }
    if (k->root_kind == RL_ORBIS_COMPUTE_TYPED_BUFFER) {
        k->typed_grid = typed_grid_shape(k, d);
        return bind_typed_buffer(k, p);
    }
    if (k->root_kind == RL_ORBIS_COMPUTE_INDEXED_USER_BUFFER)
        return bind_indexed_buffers(k, p);
    if (k->root_kind != RL_ORBIS_COMPUTE_POINTER)
        return "compute unsupported root kind";
    if (k->view_abi) {
        uint32_t pair = k->pointer_pair - 1;
        if (k->second_pair) {
            uint32_t other = k->second_pair - 1;
            uint32_t users = user_sgprs(k->rsrc2);
            if (k->view_abi != 2 || pair >= 16 || pair + 1 >= users || pair % 2 ||
                !scalar_range(p, pair, (uint32_t)k->displacement, k->anchor_bytes, &k->view_anchor))
                return "compute first scalar read invalid, misaligned or wrapping";
            if (other >= 16 || other + 1 >= users || other % 2 || other == pair ||
                !scalar_range(p, other, k->second_displacement, k->second_bytes, &k->second_anchor))
                return "compute second scalar read invalid, misaligned or wrapping";
            k->base = k->view_anchor;
            return NULL;
        }
        if (k->view_abi > 2 || pair >= 16 || pair + 1 >= user_sgprs(k->rsrc2) || pair % 2)
            return "invalid compute live view user pointer";
        uint64_t addr = rl_orbis_pm4_reg(p, USER_DATA + pair) |
                        ((uint64_t)rl_orbis_pm4_reg(p, USER_DATA + pair + 1) << 32);
        uint64_t at = addr + (uint64_t)(int64_t)k->displacement;
        if (addr >= (UINT64_C(1) << 48) || at >= (UINT64_C(1) << 48) || at % 4)
            return "compute live view anchor wraps or is misaligned";
        if (k->anchor_bytes > (UINT64_C(1) << 48) - at)
            return "compute scalar read wraps";
        k->view_anchor = at;
        k->base = at;
        return NULL;
    }
    if (native_raw(k) && d->x != 1) {
        if (!k->group_stride || k->group_stride < k->bytes || k->group_stride % 4 || !d->x || d->y != 1 || d->z != 1)
            return "native raw V# lacks a disjoint X group stride";
        uint64_t span = (uint64_t)(d->x - 1) * k->group_stride + k->bytes;
        if (span > UINT32_MAX)
            return "native raw X group window exceeds 32-bit offset range";
        k->bytes = (size_t)span;
    }
    if (k->group_store) {
        if (!d->x || d->x > 65535 || d->y != 1 || d->z != 1 || k->bytes != 4 || k->raw_buffer || !k->pointer_pair)
            return "invalid per-group dword window";
        k->bytes = 4u * d->x;
    }
    uint32_t binding[4];
    if (k->recipe || k->recipe_count) {
        if (!k->raw_buffer || k->pointer_pair || !k->wave64 || !native_raw(k) ||
            k->threads[0] != 1 || k->threads[1] != 1 || k->threads[2] != 1 ||
            !rl_orbis_recipe_eval(k, p, binding))
            return "invalid V# recipe";
    } else {
        if (!k->pointer_pair)
            return k->raw_buffer ? "V# missing" : NULL;
        uint32_t s = k->pointer_pair - 1;
        if (s >= 16 || s + 1 >= user_sgprs(k->rsrc2))
            return "invalid USER_SGPR pair";
        uint32_t reg = USER_DATA + s;
        binding[0] = rl_orbis_pm4_reg(p, reg);
        binding[1] = rl_orbis_pm4_reg(p, reg + 1);
        if (k->raw_buffer) {
            if (s % 4 || s + 3 >= user_sgprs(k->rsrc2))
                return "V# USER_SGPR quad";
            binding[2] = rl_orbis_pm4_reg(p, reg + 2);
            binding[3] = rl_orbis_pm4_reg(p, reg + 3);
        }
    }
    uint32_t hi = binding[1];
    uint64_t addr = binding[0] | ((uint64_t)hi << 32);
    if (k->raw_buffer) {
        uint32_t count = binding[2];
        uint32_t flags = binding[3];
        if (hi & 0xc0000000u)
            return "V# swizzle";
        if (hi & 0x3fff0000u)
            return "V# stride";
        if ((flags & 0xfffu) != 0xfacu)
            return "V# dst";
        if (((flags >> 12) & 127) != 20)
            return "V# format";
        if (flags & (1u << 23))
            return "V# tid";
        if (((flags >> 28) & 3) != 3)
            return "V# oob";
        if (flags != 0x31014facu)
            return "V# unsupported control bits";
        if (k->displacement < 0 || (uint32_t)k->displacement > count || k->bytes > count - (uint32_t)k->displacement)
            return "V# count";
        if (addr % 4 || addr > (UINT64_C(1) << 48) - count)
            return "V# base";
    }
    k->base = addr + (uint64_t)(int64_t)k->displacement;
    if ((k->displacement < 0 ? k->base > addr : k->base < addr) || k->base % 4 || k->base > UINT64_MAX - k->bytes)
        return "invalid GLOBAL pointer";
    if (k->group_store && (addr >= (UINT64_C(1) << 48) || k->base > (UINT64_C(1) << 48) - k->bytes))
        return "per-group GLOBAL window exceeds guest address width";
    return NULL;
}

/** @brief Each retry strictly enlarges the page window inside a finite locked
 * address space. V1 stays in one block; V2 validates every page before copying. Only new edges need reading: execute copies back from its private
 * Vulkan buffer only on success, so failed stores and atomics never reach the
 * saved input. Each attempt uploads that original input and a fresh ABI.
 */
typedef struct compute_span {
    uint64_t lo, hi;
} compute_span;

/** @brief Mesa gfx10-rsrc.json SQ_IMG_RSRC_WORD0..7, with only PERF_MOD ignored.
 * The gfx1036 tile proof covers 4x4 row-major tiles, x-major within a tile.
 */
static const char *bind_image(const rl_orbis_compute *k, const rl_orbis_pm4 *p, bool store,
                              compute_span *descriptor, compute_span *image, uint32_t w[16],
                              compute_span prior, const uint32_t prior_words[16])
{
    const rl_orbis_compute_image_read *d = store ? &k->image_store : &k->image_read;
    bool linear = store && k->image_store_1d;
    const uint64_t limit = UINT64_C(1) << 48;
    if (k->view_abi != 2 || k->root_kind != RL_ORBIS_COMPUTE_POINTER || !p->publish || !p->read ||
        d->pair >= 16 || d->pair % 2 || d->pair + 1 >= user_sgprs(k->rsrc2) ||
        (d->load_words != 8 && d->load_words != 16) || d->first_word > d->load_words - 8 ||
        d->first_word % 4 || d->offset >= (1u << 20) || d->offset % 4 ||
        (linear && (d->pair != 2 || d->offset != 0x10 || d->load_words != 8 || d->first_word)))
        return "invalid compute image descriptor binding";
    uint64_t root = rl_orbis_pm4_reg(p, USER_DATA + d->pair) |
                    (uint64_t)rl_orbis_pm4_reg(p, USER_DATA + d->pair + 1) << 32;
    uint64_t length = 4u * d->load_words;
    if (root >= limit || root % 4 || d->offset + length > limit - root)
        return "compute image descriptor wraps or is misaligned";
    descriptor->lo = root + d->offset;
    descriptor->hi = descriptor->lo + length;
    uint64_t first_page = descriptor->lo & ~(RL_ORBIS_PAGE - 1);
    uint64_t last_page = (descriptor->hi - 1) & ~(RL_ORBIS_PAGE - 1);
    for (uint64_t page = first_page; page <= last_page; page += RL_ORBIS_PAGE) {
        uint32_t right;
        if (rl_orbis_compute_page(k->base, page, &right))
            return "compute image descriptor outside checked guest pages";
    }
    if (prior.hi && prior.lo < descriptor->hi && descriptor->lo < prior.hi) {
        if (prior.lo != descriptor->lo || prior.hi != descriptor->hi)
            return "compute image descriptor reads partially overlap";
        memcpy(w, prior_words, (size_t)length);
    } else if (!rl_shadow_read(p, SH_DESCRIPTOR, descriptor->lo, w, (size_t)length)) {
        return "compute image descriptor read failed";
    }
    const uint32_t *t = w + d->first_word;
    if (linear) {
        if ((t[1] & 0xffffff00u) != ((22u << 20) | 0xc0000000u) || t[2] != 0x3ffu || t[3] != 0x80000204u ||
            t[4] || t[5] != 0x00700000u || t[6] || t[7])
            return "unsupported compute image store descriptor (expected 4096 linear 1D R32_FLOAT)";
        image->lo = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
        if (16384 > limit - image->lo)
            return "compute 1D image store extent wraps";
        image->hi = image->lo + 16384;
        return NULL;
    }
    uint32_t format = store ? 71 : 77;
    uint32_t layout = store ? 0xa0500facu : 0x90100facu;
    uint32_t mask = store ? ~0x1fffu : UINT32_MAX;
    uint32_t shape_mask = store ? 0xf0003000u : 0x70003000u;
    if ((t[1] & 0x3fffff00u) != (format << 20) || (t[2] & shape_mask) || t[3] != layout ||
        (t[4] & mask) || (t[5] & ~0x00700000u) || t[6] || t[7])
        return store ? "unsupported compute image store descriptor (expected 3D 4KB_S RGBA16F)" :
                       "unsupported compute image read descriptor (expected 2D 256B_S RGBA32F)";
    uint32_t width = (((t[2] & 0xfffu) << 2) | (t[1] >> 30)) + 1;
    uint32_t height = ((t[2] >> 14) & 0x3fffu) + 1;
    uint32_t depth = (t[4] & 0x1fffu) + 1;
    length = store ? (uint64_t)((width + 7) / 8) * ((height + 7) / 8) * ((depth + 7) / 8) * 4096 :
                     (uint64_t)((width + 3) / 4) * ((height + 3) / 4) * 256;
    image->lo = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    if (length > UINT32_MAX || length > limit - image->lo || (store && image->lo % 4096))
        return "compute image extent wraps, is misaligned or exceeds supported size";
    image->hi = image->lo + length;
    return NULL;
}

static bool image_input_page(compute_span span, uint64_t page)
{
    return page < span.hi && span.lo < page + RL_ORBIS_PAGE;
}

static bool read_image_pages(const rl_orbis_pm4 *p, uint64_t lo, uint8_t *memory, const uint8_t *pages,
                             size_t count, bool gaps)
{
    for (size_t i = 0; i < count;) {
        size_t first = i++;
        while (i < count && pages[i] == pages[first])
            ++i;
        if (pages[first] == IMAGE_TABLE || (pages[first] == IMAGE_GAP) != gaps)
            continue;
        size_t off = first * RL_ORBIS_PAGE;
        if (!rl_shadow_read(p, SH_COMPUTE, lo + off, memory + off, (i - first) * RL_ORBIS_PAGE))
            return false;
    }
    return true;
}

static bool stage_image(const rl_orbis_pm4 *p, uint64_t lo, uint8_t *memory, uint32_t *rights,
                        uint8_t *pages, size_t count, const compute_span descriptor[2], const compute_span image[2])
{
    size_t hints = 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t at = lo + i * RL_ORBIS_PAGE;
        if (image_input_page(descriptor[0], at) || image_input_page(descriptor[1], at)) {
            pages[i] = IMAGE_TABLE;
            uint8_t *table = memory + i * RL_ORBIS_PAGE;
            if (!rl_shadow_read(p, SH_COMPUTE, at, table, RL_ORBIS_PAGE))
                return false;
            for (size_t off = 0; off + 8 <= RL_ORBIS_PAGE && hints < IMAGE_HINT_PAGES; off += 4) {
                uint64_t value;
                memcpy(&value, table + off, sizeof value);
                if (value < lo || (value - lo) / RL_ORBIS_PAGE >= count)
                    continue;
                size_t page = (size_t)((value - lo) / RL_ORBIS_PAGE);
                for (size_t j = page; j < count && j <= page + 1 && hints < IMAGE_HINT_PAGES; ++j)
                    if (pages[j] == IMAGE_GAP) {
                        pages[j] = IMAGE_INPUT;
                        ++hints;
                    }
            }
        } else if (image_input_page(image[0], at)) {
            pages[i] = IMAGE_INPUT;
        } else if (image_input_page(image[1], at)) {
            pages[i] = IMAGE_OUTPUT;
        }
    }
    for (size_t i = 0; i < count; ++i)
        rights[i] = pages[i] == IMAGE_INPUT || pages[i] == IMAGE_TABLE ? VIEW_READ_ONLY : VIEW_IMAGE_STORE_ONLY;
    return read_image_pages(p, lo, memory, pages, count, false);
}

/** @brief Each attempt uploads the original affine window and a fresh ABI.
 * Failed stores and atomics never reach the saved input.
 */
static bool run_window(const rl_orbis_compute *k, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                       const rl_orbis_pm4_dispatch *d, uint32_t result[VIEW_WORDS], uint32_t ci_inactive,
                       dispatch_program *program)
{
    uint32_t *abi = result;
    rl_orbis_compute window = *k;
    uint64_t end = k->base + k->bytes;
    uint64_t lo = k->base, hi = end;
    bool typed = k->root_kind == RL_ORBIS_COMPUTE_TYPED_BUFFER;
    bool indexed = k->root_kind == RL_ORBIS_COMPUTE_INDEXED_USER_BUFFER;
    compute_span descriptor[2] = {{0}}, image[2] = {{0}};
    uint32_t descriptor_snapshot[2][16];
    if (typed) {
        if (!p->publish)
            return rl_orbis_pm4_fail(p, packet, "compute typed buffer requires atomic publication");
        if (!rl_orbis_compute_view_writable_locked(lo, k->bytes))
            return rl_orbis_pm4_fail(p, packet, "compute typed buffer extent is not writable");
        lo &= ~(RL_ORBIS_PAGE - 1);
        hi = (hi + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1);
    } else if (indexed) {
        if (!p->publish)
            return rl_orbis_pm4_fail(p, packet, "compute indexed V# requires atomic publication");
        for (size_t i = 0; i < sizeof k->indexed / sizeof *k->indexed; ++i) {
            uint64_t start = k->indexed_span[i].lo, stop = k->indexed_span[i].hi;
            if (k->indexed[i].write && !rl_orbis_compute_view_writable_locked(start, (size_t)(stop - start)))
                return rl_orbis_pm4_fail(p, packet, "compute indexed V# output extent is not writable");
        }
        lo &= ~(RL_ORBIS_PAGE - 1);
        hi = (hi + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1);
    } else if (k->view_abi) {
        uint64_t anchor = k->pointer_pair ? k->view_anchor : lo;
        if (anchor < lo || anchor >= end)
            return rl_orbis_pm4_fail(p, packet, "compute live view anchor outside mapped span");
        uint64_t page = anchor & ~(RL_ORBIS_PAGE - 1);
        if (page > lo)
            lo = page;
        if (k->second_pair) {
            uint64_t other = k->second_anchor;
            if (k->view_abi != 2 || !k->pointer_pair || !scalar_width(k->anchor_bytes) || k->anchor_bytes > end - anchor)
                return rl_orbis_pm4_fail(p, packet, "compute first scalar read outside locked span");
            if (other < k->base || other >= end || !scalar_width(k->second_bytes) || k->second_bytes > end - other)
                return rl_orbis_pm4_fail(p, packet, "compute second scalar read outside locked span");
            if (other < lo)
                lo = other & ~(RL_ORBIS_PAGE - 1);
            uint64_t last = anchor + k->anchor_bytes;
            if (other + k->second_bytes > last)
                last = other + k->second_bytes;
            page = (last - 1) & ~(RL_ORBIS_PAGE - 1);
        } else if (k->anchor_bytes) {
            if (k->view_abi != 2 || !k->pointer_pair || (k->anchor_bytes != 32 && k->anchor_bytes != 64) ||
                k->anchor_bytes > end - anchor)
                return rl_orbis_pm4_fail(p, packet, "compute wide scalar read outside locked span");
            page = (anchor + k->anchor_bytes - 1) & ~(RL_ORBIS_PAGE - 1);
        }
        if (page + RL_ORBIS_PAGE < hi)
            hi = page + RL_ORBIS_PAGE;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!(i ? k->image_store.load_words : k->image_read.load_words))
            continue;
        const char *reason = bind_image(k, p, i != 0, &descriptor[i], &image[i], descriptor_snapshot[i],
                                        i ? descriptor[0] : (compute_span){0}, descriptor_snapshot[0]);
        if (reason)
            return rl_orbis_pm4_fail(p, packet, "%s", reason);
        uint64_t first = descriptor[i].lo < image[i].lo ? descriptor[i].lo : image[i].lo;
        uint64_t last = descriptor[i].hi > image[i].hi ? descriptor[i].hi : image[i].hi;
        if (first < lo)
            lo = first & ~(RL_ORBIS_PAGE - 1);
        if (last > hi)
            hi = (last + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1);
    }
    compute_output output = { 0 };
    uint8_t *memory = NULL;
    window.base = lo;
    window.bytes = 0;
    bool ok = false;
    for (;;) {
        if (hi - lo > max_storage_range) {
            rl_orbis_pm4_fail(p, packet, "dispatch exceeds host storage buffer range");
            break;
        }
        if (k->view_abi) {
            const char *reason = rl_orbis_compute_view_aliases_locked(lo, hi - lo);
            if (reason) {
                rl_orbis_pm4_fail(p, packet, "%s", reason);
                break;
            }
        }
        if (k->view_abi == 2) {
            if ((lo | hi) % RL_ORBIS_PAGE) {
                rl_orbis_pm4_fail(p, packet, "compute live view requires page alignment");
                break;
            }
            size_t pages = (hi - lo) / RL_ORBIS_PAGE;
            uint32_t *table = realloc(abi == result ? NULL : abi, (VIEW_WORDS + pages) * sizeof *abi);
            if (!table) {
                rl_orbis_pm4_fail(p, packet, "compute page table allocation failed");
                break;
            }
            abi = table;
            memset(abi, 0, VIEW_WORDS * sizeof *abi);
            const rl_vm_block first = rl_vm_query(rl_orbis_vm(), k->base);
            uint64_t run_end = lo;
            uint32_t run_writable = 0;
            for (size_t i = 0; i < pages; ++i) {
                uint64_t page = lo + i * RL_ORBIS_PAGE;
                const char *reason = page < run_end ? NULL :
                    rl_orbis_compute_page_run_locked(&first, page, &run_end, &run_writable);
                if (!reason)
                    abi[VIEW_WORDS + i] = run_writable;
                if (!reason && typed && !abi[VIEW_WORDS + i])
                    reason = "compute typed buffer extent is not writable";
                if (!reason && indexed) {
                    bool writable = false;
                    for (size_t j = 0; j < sizeof k->indexed / sizeof *k->indexed; ++j)
                        if (k->indexed[j].write && k->indexed_span[j].lo < page + RL_ORBIS_PAGE &&
                            page < k->indexed_span[j].hi)
                            writable = true;
                    if (writable && !abi[VIEW_WORDS + i])
                        reason = "compute indexed V# output page is not writable";
                    else if (!writable)
                        abi[VIEW_WORDS + i] = 0;
                }
                bool input = image_input_page(descriptor[0], page) || image_input_page(descriptor[1], page) ||
                             image_input_page(image[0], page);
                bool target = image_input_page(image[1], page);
                if (target && input)
                    reason = "compute image target aliases an input page";
                else if (target && (reason || !abi[VIEW_WORDS + i]))
                    reason = "compute image target outside writable checked guest pages";
                else if (reason && input)
                    reason = "compute image input outside checked guest pages";
                else if (!reason && (input || target))
                    abi[VIEW_WORDS + i] = target ? 2 : 0;
                if (reason) {
                    free(abi);
                    drop_storage(output.storage);
                    free(memory);
                    if (k->second_pair) {
                        uint64_t at = lo + i * RL_ORBIS_PAGE;
                        if (at <= k->view_anchor + k->anchor_bytes - 1 && k->view_anchor < at + RL_ORBIS_PAGE)
                            return rl_orbis_pm4_fail(p, packet, "compute first scalar read: %s", reason);
                        if (at <= k->second_anchor + k->second_bytes - 1 && k->second_anchor < at + RL_ORBIS_PAGE)
                            return rl_orbis_pm4_fail(p, packet, "compute second scalar read: %s", reason);
                    }
                    return rl_orbis_pm4_fail(p, packet, "%s", reason);
                }
            }
        }
        if (image[1].hi && !rl_orbis_compute_view_writable_locked(image[1].lo, (size_t)(image[1].hi - image[1].lo))) {
            rl_orbis_pm4_fail(p, packet, "compute image target outside writable checked guest pages");
            break;
        }
        if (!memory) {
            output.storage = take_storage((size_t)(hi - lo));
            memory = output.storage.snapshot;
            output.storage.snapshot = NULL;
        }
        uint8_t *next = realloc(memory, (size_t)(hi - lo));
        if (!next) {
            rl_orbis_pm4_fail(p, packet, "compute window allocation failed");
            break;
        }
        memory = next;
        size_t count = (size_t)(hi - lo) / RL_ORBIS_PAGE;
        uint8_t *staged = NULL;
        if (!window.bytes && image[1].hi && count >= IMAGE_MIN_PAGES && p->read == rl_orbis_compute_view_read_locked &&
            rl_orbis_compute_view_readable_locked(lo, (size_t)(hi - lo)))
            staged = calloc(count, 1);
        if (staged && !stage_image(p, lo, memory, abi + VIEW_WORDS, staged, count, descriptor, image)) {
            free(staged);
            break;
        }
        uint64_t old_end = window.base + window.bytes;
        if (!staged && lo < window.base) {
            size_t prefix = (size_t)(window.base - lo);
            memmove(memory + prefix, memory, window.bytes);
            if (!rl_shadow_read(p, SH_COMPUTE, lo, memory, prefix))
                break;
        }
        if (!staged && hi > old_end && !rl_shadow_read(p, SH_COMPUTE, old_end, memory + (old_end - lo), (size_t)(hi - old_end)))
            break;
        for (unsigned i = 0; i < 2; ++i)
            if (descriptor[i].hi)
                memcpy(memory + (descriptor[i].lo - lo), descriptor_snapshot[i], (size_t)(descriptor[i].hi - descriptor[i].lo));
        window.base = lo;
        window.bytes = (size_t)(hi - lo);
        memset(abi, 0, VIEW_WORDS * sizeof *abi);
        for (unsigned i = 0; i < user_sgprs(k->rsrc2); i++)
            abi[i] = rl_orbis_pm4_reg(p, USER_DATA + i);
        if (ci_inactive)
            abi[ABI_CI_INACTIVE] = ci_inactive;
        unsigned base_word = k->view_abi ? VIEW_BASE : ABI_BASE;
        abi[base_word] = (uint32_t)lo;
        abi[base_word + 1] = (uint32_t)(lo >> 32);
        bool completed = (k->view_abi || acquire_program(program, k)) &&
                         execute(program, &window, d, abi, memory, staged, &output);
        if (staged && !completed && abi[ABI_FAULT] && !rl_vkdev_lost()) {
            bool filled = read_image_pages(p, lo, memory, staged, count, true);
            free(staged);
            abi[ABI_FAULT] = 0;
            if (!filled)
                break;
            continue;
        }
        free(staged);
        if (completed) {
            ok = true;
            const uint8_t *before = memory + output.offset;
            uint64_t dst = lo + output.offset;
            if (output.size && p->publish) {
                size_t skip = typed && dst < k->base ? (size_t)(k->base - dst) : 0;
                size_t n = output.size > skip ? output.size - skip : 0;
                if (typed && n > 0) {
                    uint64_t at = dst + skip;
                    n = at >= end ? 0 : n > end - at ? (size_t)(end - at) : n;
                }
                if (n)
                    rl_shadow_access(SH_COMPUTE, dst + skip, n, true);
                const char *reason = n ? p->publish(dst + skip, before + skip, output.bytes + skip, n,
                                                    k->view_abi != 0) : NULL;
                if (reason)
                    ok = rl_orbis_pm4_fail(p, packet, "%s", reason);
            } else {
                for (size_t i = 0; ok && i < output.size;) {
                    if (before[i] == output.bytes[i]) {
                        ++i;
                        continue;
                    }
                    size_t start = i++;
                    while (i < output.size && before[i] != output.bytes[i])
                        ++i;
                    ok = rl_shadow_write(p, SH_COMPUTE, dst + start, output.bytes + start, i - start);
                }
            }
            free(output.bytes);
            break;
        }
        if (typed || indexed || !k->view_abi || abi[ABI_FAULT] != 2 || abi[VIEW_MISS] != 1)
            break;
        uint64_t at = abi[VIEW_MISS + 1] | ((uint64_t)abi[VIEW_MISS + 2] << 32);
        uint32_t n = abi[VIEW_MISS + 3];
        if (k->view_abi == 2 && at < (UINT64_C(1) << 48) && n <= (UINT64_C(1) << 48) - at) {
            uint32_t right;
            if (!rl_orbis_mapped(at, n))
                break;
            const char *reason = rl_orbis_compute_page(k->base, at & ~(RL_ORBIS_PAGE - 1), &right);
            if (reason) {
                abi[ABI_FAULT] = 0;
                rl_orbis_pm4_fail(p, packet, "%s", reason);
                break;
            }
        }
        uint64_t floor = k->view_abi == 2 ? 0 : k->base;
        uint64_t limit = k->view_abi == 2 ? UINT64_C(1) << 48 : end;
        if (!n || at < floor || at >= limit || n > limit - at || (at >= lo && at + n <= hi))
            break;
        abi[ABI_FAULT] = 0;
        if (at < lo) {
            lo = at & ~(RL_ORBIS_PAGE - 1);
            if (lo < floor)
                lo = floor;
        }
        if (at + n > hi) {
            hi = (at + n + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1);
            if (hi > limit)
                hi = limit;
        }
    }
    if (abi != result) {
        memcpy(result, abi, VIEW_WORDS * sizeof *abi);
        free(abi);
    }
    output.storage.snapshot = memory;
    if (ok)
        release_storage(output.storage);
    else
        drop_storage(output.storage);
    return ok;
}

static bool preflight(dispatch_program *program, const rl_orbis_compute *k, rl_orbis_pm4 *p,
                      const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    const rlvk_dev *v = rl_vkdev();
    program->v = v;
    check_pipelines(v);
    if (!v || rl_vkdev_lost())
        return k->view_abi && missing_shader_int64
                   ? rl_orbis_pm4_fail(p, packet, "compute live view requires shaderInt64")
                   : false;
    if (k->view_abi && k->threads[0] == 128 && (k->wave64 ? 2u : 4u) > max_local_x)
        return rl_orbis_pm4_fail(p, packet, "multiwave dispatch exceeds host local workgroup limits");
    if (d->x > max_group_count[0] || d->y > max_group_count[1] || d->z > max_group_count[2])
        return rl_orbis_pm4_fail(p, packet, "dispatch exceeds host workgroup limits");
    if (needs_atomic64(k) && !atomic64_enabled(v->device_pnext))
        return rl_orbis_pm4_fail(p, packet, "compute dispatch requires shaderBufferInt64Atomics");
    if (k->table_abi) {
        if (!rsq_three_descriptors || max_storage_range < math_table_size(k->table_abi)) {
            const char *op = k->table_abi == COS_TABLE_ABI ? "V_COS_F32" : "V_RSQ_F32";
            return rl_orbis_pm4_fail(p, packet, "%s table exceeds host storage buffer limits", op);
        }
        const char *error = math_prepare(v, k);
        if (error)
            return rl_orbis_pm4_fail(p, packet, "%s", error);
    }
    return !k->view_abi || acquire_program(program, k);
}

static bool dispatch_bound(dispatch_program *program, const rl_orbis_compute *k, rl_orbis_pm4 *p,
                           const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    if (rl_vkdev() != program->v || rl_vkdev_lost())
        return false;
    if (k->view_abi && (!k->bytes || k->bytes % 4 || k->base % 4 || k->base >= (UINT64_C(1) << 48) ||
                        k->bytes > (UINT64_C(1) << 48) - k->base))
        return rl_orbis_pm4_fail(p, packet, "invalid compute live view span");
    if (needs_atomic64(k) && k->base % 8)
        return rl_orbis_pm4_fail(p, packet, "compute dispatch Int64Atomics needs a qword-aligned window");
    uint32_t abi[VIEW_WORDS] = { 0 };
    bool ok = run_window(k, p, packet, d, abi, 0, program);
    uint32_t fault = abi[ABI_FAULT];
    if (fault && k->view_abi) {
        if (fault & (1u << 25))
            return rl_orbis_pm4_fail(p, packet, "compute image target read or unauthorized store (fault %#x)", fault);
        if (k->image_store.load_words && (fault & 16))
            return rl_orbis_pm4_fail(p, packet, "compute image store rejected a descriptor or texel value (fault %#x)", fault);
        if (fault & VIEW_INPUT_STORE)
            return rl_orbis_pm4_fail(p, packet, "compute live view store to input-only memory (fault %#x)", fault);
        if (fault & VIEW_WRAP)
            return rl_orbis_pm4_fail(p, packet, "compute live view guest address wraps (fault %#x)", fault);
        if ((fault & 2) && abi[VIEW_MISS] == 1) {
            rl_orbis_pm4_detail(p, "first compute live view miss at %#llx (%u bytes; fault %#x)",
                                (unsigned long long)((uint64_t)abi[VIEW_MISS + 1] |
                                                     ((uint64_t)abi[VIEW_MISS + 2] << 32)),
                                abi[VIEW_MISS + 3], fault);
            return rl_orbis_pm4_fail(p, packet, "compute live view miss (%u bytes; fault %#x) outside mapped span or no progress", abi[VIEW_MISS + 3], fault);
        }
        char trap[48] = { 0 };
        if (fault & 64)
            snprintf(trap, sizeof trap, " a wave hit S_TRAP id %u;", (fault >> 8) & 255);
        return rl_orbis_pm4_fail(p, packet, "compute live view fault %#x:%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s", fault,
                                 fault & 1 ? " misaligned memory access;" : "",
                                 fault & 2 ? " outside memory window;" : "",
                                 fault & 4 ? " unsupported buffer resource;" : "",
                                 fault & 8 ? " ran past shader end;" : "",
                                 fault & 16 ? " unsupported image, sampler or buffer format;" : "",
                                 fault & 32 ? " VGPR index out of range;" : "", trap,
                                 fault & 128 ? " ambiguous LDS allocation padding;" : "",
                                 fault & (1u << 23) ? " invalid vertex export;" : "",
                                 fault & (1u << 30) ? " unsupported quad layout;" : "",
                                 fault & VIEW_SWIZZLE ? " unsupported V# swizzle;" : "",
                                 fault & VIEW_ADD_TID ? " unsupported V# ADD_TID;" : "",
                                 fault & VIEW_RESERVED ? " reserved V# control;" : "",
                                 fault & VIEW_BUFFER_FORMAT ? " invalid V# FORMAT;" : "",
                                 fault & VIEW_BUFFER_TYPE ? " unsupported V# TYPE;" : "",
                                 fault & VIEW_GROUP_UNINITIALIZED ? " read of uninitialized group memory;" : "",
                                 fault & VIEW_GROUP_CONFLICT ? " conflicting store to group memory;" : "",
                                 fault & VIEW_GROUP_BOUNDS ? " group memory bounds;" : "");
    }
    if (fault) {
        char trap[48] = { 0 };
        if (fault & 64)
            snprintf(trap, sizeof trap, " a wave hit S_TRAP id %u;", (fault >> 8) & 255);
        return rl_orbis_pm4_fail(p, packet, "compute dispatch fault %#x:%s%s%s%s%s%s%s%s%s", fault, trap,
                                 fault & 1 ? " misaligned memory access;" : "", fault & 2 ? " outside memory window;" : "",
                                 fault & 4 ? " unsupported buffer resource;" : "", fault & 8 ? " ran past shader end;" : "",
                                 fault & 16 ? " unsupported image, sampler or buffer format;" : "", fault & 32 ? " VGPR index out of range;" : "",
                                 fault & 128 ? " ambiguous LDS allocation padding;" : "",
                                 fault & ~(fault & 64 ? 0xffffu : 191u) ? " unknown fault bits;" : "");
    }
    return ok;
}

bool rl_orbis_compute_dispatch(const rl_orbis_compute *k, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    const char *error = rl_orbis_compute_state(p, d, k);
    if (error && k && (k->view_abi || k->table_abi || rsq_binding(k)))
        return rl_orbis_pm4_fail(p, packet, "%s", error);
    if (!registered || error || !matches(k, p, d))
        return false;
    dispatch_program program = { 0 };
    if (!preflight(&program, k, p, packet, d))
        return false;
    bool ok = dispatch_bound(&program, k, p, packet, d);
    return finish_program(&program, k, ok);
}

bool rl_orbis_compute_launch(const rl_orbis_compute *kernels, size_t count, rl_orbis_pm4 *p,
                             const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d, const char **reason)
{
    const rl_orbis_compute *kernel = rl_orbis_compute_select(kernels, count, p, d, reason);
    if (!kernel) {
        if (!*reason)
            *reason = "no unique supported AOT shader";
        return false;
    }
    rl_orbis_compute bound = *kernel;
    *reason = rl_orbis_compute_bind(&bound, p, d);
    if (*reason)
        return false;
    if (!kernel->view_abi) {
        if ((kernel->raw_buffer || kernel->group_store) && !rl_orbis_agc_accessible(bound.base, bound.bytes, RL_VM_RW)) {
            *reason = kernel->raw_buffer ? "V# base is not accessible" : "per-group GLOBAL window is not accessible";
            return false;
        }
        return rl_orbis_compute_dispatch(&bound, p, packet, d);
    }
    dispatch_program program = { 0 };
    if (!registered || !preflight(&program, &bound, p, packet, d))
        return false;
    uint64_t mapped_base;
    size_t mapped_bytes;
    *reason = rl_orbis_compute_view_lock(bound.base, &mapped_base, &mapped_bytes);
    if (*reason)
        return finish_program(&program, &bound, false);
    if (bound.root_kind == RL_ORBIS_COMPUTE_POINTER) {
        bound.base = mapped_base;
        bound.bytes = mapped_bytes;
    }
    p->read = rl_orbis_compute_view_read_locked;
    p->write = rl_orbis_compute_view_write_locked;
    if (bound.view_abi == 1) {
        uint32_t writable = 0;
        *reason = rl_orbis_compute_page(bound.base, bound.base, &writable);
        if (!*reason && !writable)
            *reason = "unguarded compute view cannot bind input-only memory";
    }
    bool ok = !*reason && matches(&bound, p, d) && dispatch_bound(&program, &bound, p, packet, d);
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    rl_orbis_compute_view_unlock();
    return finish_program(&program, &bound, ok);
}

bool rl_orbis_ci_compute_dispatch(const rl_orbis_compute *k, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    if (!registered || !rl_vkdev() || !p->publish)
        return rl_orbis_pm4_fail(p, packet, "CI compute requires a Vulkan compute queue and shaderInt64");
    if (!k->wave64 || k->view_abi || k->bytes != 1024 || d->x != 1 || d->y != 1 || d->z != 1)
        return rl_orbis_pm4_fail(p, packet, "unsupported CI compute window or grid");
    if (needs_atomic64(k) && !atomic64_enabled(rl_vkdev()->device_pnext))
        return rl_orbis_pm4_fail(p, packet, "CI compute requires shaderBufferInt64Atomics");
    uint32_t abi[VIEW_WORDS] = { 0 };
    dispatch_program program = { .v = rl_vkdev() };
    bool ok = run_window(k, p, packet, d, abi, 64 - rl_orbis_pm4_reg(p, 0x2e07), &program);
    if (!finish_program(&program, k, ok)) {
        uint32_t fault = abi[ABI_FAULT];
        return rl_orbis_pm4_fail(p, packet, "CI compute execution or writeback failed (fault %#x)%s%s%s", fault,
                                 fault & VIEW_GROUP_UNINITIALIZED ? " read of uninitialized LDS;" : "",
                                 fault & VIEW_GROUP_CONFLICT ? " conflicting LDS writes;" : "",
                                 fault & VIEW_GROUP_BOUNDS ? " LDS bounds or alignment;" : "");
    }
    return true;
}
