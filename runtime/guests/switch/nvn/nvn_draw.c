#include "nvn_memory.h"
/**
 * @file nvn_draw.c
 * @brief NVN2 draws on the host device: the state commands a queue keeps,
 * programs from their SPIR-V translations, pipelines and the draws.
 *
 * Guest buffers a draw reads (vertices, indices, uniform buffers) are copied
 * into the upload arena when the draw is replayed, which is when the GPU
 * would read them. The state objects are read through the SDK driver's own
 * getters, so the layer depends on no bit layout of them.
 *
 * The translations bind each stage's constant bank c[3 + n] as (set 0,
 * binding n) and the driver banks c[n] as (set 1, binding n). A pipeline
 * holds several stages, so the layer moves stage s's user banks to set 0
 * binding 16 s + n and its driver banks to set 1 binding 4 s + n. Of the
 * driver banks, c[1] holds the program's compiler constants and c[2] the
 * texture handles nvnCommandBufferBindTexture binds; set 2 is the texture
 * set (nvn_texset.c), and the numeric kind and dimension of each bound
 * handle's texture go to the specialization constants the translation's
 * interface names.
 *
 * Fixed-function state the command buffer sets reaches the host three ways.
 * The sample mask (bit 0), the viewport count and per-viewport swizzles,
 * the provoking vertex (VK_EXT_provoking_vertex) and the conservative dilate are
 * in the pipeline key. The point size and the alpha reference are push constants
 * every draw sets (the translations of a vertex program that stores no point
 * size and of a fragment program that writes render target 0's alpha read
 * them), and the alpha test's compare function, which the bound color state
 * holds, is the specialization constant ALPHA_FUNC_SPEC of such a fragment
 * program. Render enable skips draws, and a conditional one reads its counters
 * when the draw replays. The tessellation levels are kept for the control stage
 * a draw without one writes (draws with tessellation stop until they are
 * supported). Each optional extension a setter needs, when the device has none,
 * logs one warning and draws without the effect, except a swizzle that is not
 * the identity, which stops.
 */
#include <stdatomic.h>
#include <relift/frame.h>

#include "nvn_async.h"
#include "nvn_attr.h"
#include "nvn_capture.h"
#include "nvn_depth.h"
#include "nvn_crumb.h"
#include "nvn_gs_table.h"
#include "nvn_mesh_grid_spv.h"
#include "nvn_index.h"
#include "nvn_module.h"
#include "nvn_ssaa.h"
#include "nvn_draw_texture_spv.h"
#include "vkdev.h"
#include "nvn_pipe.h"
#include <relift/progconst.h>
#include "gpumem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/** @brief What a program may do with the memory it binds, as the memory report counts it. */
static uint32_t memrep_use(const nvn_module *m)
{
    return RL_GPUMEM_LOAD | (m->plain_stores_guest ? RL_GPUMEM_STORE : 0) | (m->atomics_guest ? RL_GPUMEM_ATOMIC : 0);
}

/** @brief Notes a program's stores through addresses it builds, for the memory report. */
static void memrep_anywhere(const nvn_module *m)
{
    if (NVN_OWNER("GPU memory accounting"))
        return;
    if (m->global_store || m->marks_pages) {
        rl_gpumem_bind_anywhere(memrep_use(m) & ~(uint32_t)RL_GPUMEM_LOAD);
        if (!m->marks_pages)
            rl_gpumem_count(RL_GPUMEM_FALLBACK_UNMARKED, 1);
    }
}

#define UBO_BYTES NVN_UBO_HOST_BYTES
#define SET_POOL_SETS 4096u
/** @brief The user binding of constant bank c[24]: graphics push constant slot 0 (nvnCommandBufferPushGraphicsConstants). */
#define PUSH_BINDING (NVN_GFX_PUSH_BANK - 3u)
#define MAX_SPECS NVN_MAX_SPECS
/**
 * @brief Byte offset in driver bank c[0] of a vertex program's base instance: the program adds it to the zero-based
 * instance id the hardware gives (the translated vertex program of a game that draws its glyph quads reads it as
 * c[0] word 0x191 and indexes its instance records with the sum), so it holds the draw's first instance.
 */
#define NVN_C0_BASE_INSTANCE 0x644u
/** @brief Byte offset in driver bank c[0] of the first task of a mesh draw (the translator's MESH_FIRST_TASK_OFFSET). */
#define MESH_FIRST_TASK_OFFSET 0x1f4u
/** @brief Words of the mesh buffer's header and the offsets in it the translator's passes read and write (H_*). */
#define MESH_HEADER_WORDS 32u
#define MESH_H_TASKS 0u
#define MESH_H_MESHES 1u
#define MESH_H_OVERFLOW 3u
#define MESH_H_DISPATCH 4u
#define MESH_H_DRAW 8u
#define MESH_H_CAP 12u
#define MESH_H_TASK_RECS 13u
#define MESH_H_TASK_SCAN 14u
#define MESH_H_MESH_RECS 15u
#define MESH_H_INDEXES 16u
#define MESH_H_DRAW_INDEXED 17u
/** @brief Bytes of the mesh buffer, and the draws of a batch whose overflow flag is kept. */
#define MESH_BUFFER_BYTES (128ull << 20)
#define MESH_STATUS_SLOTS 4096u
#define MESH_DISPATCH_X 65535u
/**
 * @brief The graphics stages that may read the fixed-state push constants: the point size and the alpha reference, and
 * in any stage the written-page bitmap's address.
 */
#define FIXED_STAGES                                                                                                   \
    (VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT | (g.draw_mesh_tasks ? VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT : 0))
/**
 * @brief Whether the global stores of the programs that make batches write anywhere can reach program code: the guest
 * range [lowest base, highest base + 4 GiB) of the 64-bit words of their c[0] tables (a base plus a 32-bit offset,
 * the form their stores take) against the code read while such a batch is pending. Logged per present.
 */
static struct {
    uint64_t lo, hi, code_lo, code_hi, code_reads, reach;
} rch = { UINT64_MAX, 0, UINT64_MAX, 0, 0, 0 };

static void reach_note(const uint8_t *c0, const nvn_gfx *st)
{
    (void)st;
    for (uint32_t off = 0x20; off + 8 <= 0xb0; off += 8) {
        uint64_t a = rl_ld64(c0, off);
        if (!a || !nvn_gpu_mapped(a, 1))
            continue;
        uint64_t at = nvn_gpu_guest(a);
        if (at < rch.lo)
            rch.lo = at;
        if (at > rch.hi)
            rch.hi = at;
    }
}

static void reach_code(uint64_t code, uint64_t len)
{
    if (NVN_OWNER("shared draw diagnostics"))
        return;
    rch.code_reads++;
    if (code < rch.code_lo)
        rch.code_lo = code;
    if (code + len > rch.code_hi)
        rch.code_hi = code + len;
    if (rch.lo != UINT64_MAX && code + len > rch.lo && code < rch.hi + (4ull << 30))
        rch.reach++;
}

void nvn_draw_reach_report(double frames)
{
    if (!rch.code_reads)
        return;
    rl_log(RL_LOG_INFO, "nvn",
           "program code reads behind a write-anywhere batch: %.1f per present, code 0x%llx..0x%llx; storing bases "
           "0x%llx..0x%llx (+4 GiB reach); %.1f per present within reach",
           (double)rch.code_reads / frames, (unsigned long long)rch.code_lo, (unsigned long long)rch.code_hi,
           (unsigned long long)rch.lo, (unsigned long long)rch.hi, (double)rch.reach / frames);
    rch.code_reads = rch.reach = 0;
    rch.code_lo = UINT64_MAX;
    rch.code_hi = 0;
}

/** @brief RELIFT_NVN_MESH_WRITE_ALL=1: a mesh pass with any guest store may write anywhere (the path before). */
static bool mesh_write_all(void)
{
    static _Thread_local int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_MESH_WRITE_ALL");
        on = e && *e == '1';
    }
    return on;
}

/** @brief Mesh passes whose guest stores were bounded by their storage slots, since the start. */
static uint64_t mesh_ranged;

uint64_t nvn_draw_mesh_ranged(void) { return mesh_ranged; }


void nvn_draw_mesh_mark_writes(const nvn_gfx *st, bool stores)
{
    if (stores && mesh_write_all()) {
        nvn_vk_mark_write();
    } else if (stores) {
        static const uint32_t stages[3] = { NVN_STAGE_TASK, NVN_STAGE_MESH, 1 };
        for (uint32_t k = 0; k < 3; k++)
            for (uint32_t i = 0; i < NVN_STORAGE_SLOTS; i++)
                if (st->gstorage[stages[k]][i].size)
                    nvn_vk_mark_write_range(nvn_gpu_guest(st->gstorage[stages[k]][i].addr), st->gstorage[stages[k]][i].size);
        nvn_stat_add(&mesh_ranged, 1);
    }
}

/** @brief Programs that store through global addresses, by how often they made a batch one that may write anywhere. */
static struct {
    const nvn_module *m[16];
    uint32_t stage[16];
    uint64_t n[16];
} stores;

/**
 * @brief Whether every store m makes through a built address marks its page: the record says it marks, and names no
 * path that does not (unmarked_stores).
 */
static bool store_marked(const nvn_module *m) { return m->marks_pages && !m->unmarked_stores; }

bool nvn_draw_writes_marked(const nvn_module *m)
{
    if (!m->global_store && !m->bound_store)
        return false;
    return (!m->global_store || store_marked(m)) && (!m->bound_store || m->bound_marked);
}

void nvn_draw_mirror_storage(const nvn_module *m, uint64_t gpu, uint64_t size, int cause)
{
    if (m && m->stores_guest)
        nvn_mirror_binding_by(gpu, size, cause, nvn_draw_writes_marked(m));
}

/**
 * @brief What a program's writes need of the readback beyond its bindings: the marked pages of the batch, for a
 * program whose built-address or binding stores mark them; every mirror, for one that stores through built addresses
 * without marks.
 */
static int shader_residency(replay *r, nvn_module *const *modules, unsigned count)
{
    if (!g.sparse_mirrors || __atomic_load_n(&g.sparse_mirrors_wide, __ATOMIC_ACQUIRE))
        return RL_OK;
    for (unsigned i = 0; i < count; ++i) {
        nvn_module *m = modules[i];
        if (!m || !(m->external || m->ncbase || m->cbase_table || nvn_span_module_wide(m)))
            continue;
        if (nvn_mirror_sparse_anywhere())
            return RL_OK;
        return nvn_vk_range_worker() ? RL_PENDING : nvn_vk_stop(r, "cannot back sparse shader inputs: %s", nvn_mirror_failure());
    }
    return RL_OK;
}

static void mirror_program(const nvn_module *m, uint32_t stage)
{
    if (m->marks_pages || (m->bound_store && m->bound_marked))
        nvn_mirror_written_marked();
    if (!m->marks_pages && m->global_store)
        nvn_mirror_written_all(m->key, stage, m->unmarked_stores);
}

/** @brief A directly bound c[1] is read at execution. Neither recorded nor submitted writers may be ignored
 * when using its CPU bytes to bound a shader's stores. Records depending only on c0 still work without c[1]. */
static const uint8_t *store_c1(replay *r, const nvn_consts *k)
{
    return k->addr && k->size && !nvn_vk_unsettled(k->addr, k->size)
               ? nvn_rd("c1 for store ranges", r->mem, k->addr, k->size)
               : NULL;
}

/**
 * @brief store_ranges for a dispatch whose c[1] words a batch before it may still write: the ranges the words give
 * now, kept to verify (nvn_vk_mark_write_verified) instead of making the batch write anywhere. False when they cannot
 * be computed or kept.
 */
static bool store_chained(const nvn_module *m, const uint8_t *c0, const nvn_consts *k, const uint32_t *dims)
{
    uint8_t c1[16];
    uint64_t lo[16], hi[16], glo[16], ghi[16];
    uint64_t stamp = nvn_track_stamp();
    const uint8_t *src = nvn_rd("chained store ranges", rl_mem_base(), k->addr, k->size);
    if (!src)
        return false;
    memcpy(c1, src, k->size);
    uint32_t n = nvn_store_ranges(m, c0, NVN_BANK2_BYTES, c1, k->size, dims, lo, hi, 16);
    if (n == UINT32_MAX)
        return false;
    for (uint32_t i = 0; i < n; i++) {
        if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
            return false;
        glo[i] = nvn_gpu_guest(lo[i]);
        ghi[i] = glo[i] + (hi[i] - lo[i]);
    }
    if (!nvn_vk_mark_write_verified(glo, ghi, n, k->addr, k->size, c1, stamp))
        return false;
    for (uint32_t i = 0; i < n; i++)
        nvn_draw_mirror_storage(m, lo[i], hi[i] - lo[i], NVN_MW_BASE);
    return true;
}

/** @brief Record the dispatch's store ranges, falling back to write-anywhere if any range is unknown or unmapped. */
static bool store_ranges(replay *r, const nvn_module *m, const uint8_t *c0, const nvn_consts *k, const uint32_t *dims)
{
    uint64_t lo[16], hi[16];
    const uint8_t *c1 = store_c1(r, k);
    uint32_t n = nvn_store_ranges(m, c0, NVN_BANK2_BYTES, c1, c1 ? k->size : 0, dims, lo, hi, 16);
    /* A c0-only range needs no speculation. Otherwise predict only from a mirror; the binding
     * requests marks on a hit, and submit checks for a possible redirect on a miss. */
    if (n == UINT32_MAX && !c1 && k->addr && k->size && k->size <= 16 && store_marked(m) &&
        nvn_mirror_guest(k->addr, k->size) && !nvn_vk_recording_writes(k->addr, k->size) &&
        store_chained(m, c0, k, dims))
        return true;
    bool unmapped = false;
    for (uint32_t i = 0; n != UINT32_MAX && i < n; i++)
        if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
            unmapped = true;
    if (n != UINT32_MAX && !unmapped && nvn_span_on()) {
        for (uint32_t i = 0; i < n; i++)
            nvn_span_touch(nvn_gpu_guest(lo[i]), hi[i] - lo[i]);
        nvn_span_store_ranged();
    }
    if (n == UINT32_MAX || unmapped) {
        static uint32_t told;
        if (nvn_vk_wait_why_on() && told < 60 && c1) {
            /* the ranges computed but one is not GPU-mapped: name them */
            for (uint32_t i = 0; i < 16 && i < m->nrecs; i++)
                if (m->recs[i].kind == NVN_IFACE_STORE_RANGE) {
                    uint64_t b0 = 0, b1 = 0;
                    memcpy(&b0, c0 + (m->recs[i].bank & 0xffffu), 8);
                    if (m->recs[i].offset + 8 <= k->size)
                        memcpy(&b1, c1 + m->recs[i].offset, 8);
                    rl_log(RL_LOG_INFO, "nvn", "wait why: program %.8s record c0[0x%x]=0x%llx + c%u[0x%x]=0x%llx", m->key,
                           m->recs[i].bank & 0xffffu, (unsigned long long)b0, m->recs[i].bank >> 16 & 0xffu,
                           (unsigned)m->recs[i].offset, (unsigned long long)b1);
                }
        }
        if (nvn_vk_wait_why_on() && told++ < 60)
            rl_log(RL_LOG_INFO, "nvn", "wait why: program %.8s (stage %u) gets no ranges: c[1] at 0x%llx size %u%s", m->key,
                   (unsigned)NVN_STAGE_COMPUTE,
                   (unsigned long long)k->addr, (unsigned)k->size,
                   !k->addr || !k->size ? " missing" : !c1 ? " has a GPU write pending" : unmapped ? ", a range is not GPU-mapped" : ", a record is out of c[1] or c0");
        nvn_vk_mark_program(m->key, (int)NVN_STAGE_COMPUTE);
        nvn_vk_mark_store(false);
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        nvn_draw_mirror_storage(m, lo[i], hi[i] - lo[i], NVN_MW_BASE);
        uint64_t guest = nvn_gpu_guest(lo[i]);
        nvn_vk_mark_write_range(guest, hi[i] - lo[i]);
        nvn_indirect_write(guest, hi[i] - lo[i], NVN_IND_COMPUTE);
    }
    return true;
}

/**
 * @brief For RELIFT_NVN_WR_PROOF with a marking table: notes the ranges store_ranges would give a dispatch of m whose
 * stores also mark their pages, so the proof compares the marked pages with them. Changes nothing else.
 */
static void store_ranges_proof(replay *r, const nvn_module *m, const uint8_t *c0, const nvn_consts *k,
                               const uint32_t *dims)
{
    uint64_t lo[16], hi[16];
    const uint8_t *c1 = store_c1(r, k);
    uint32_t n = nvn_store_ranges(m, c0, NVN_BANK2_BYTES, c1, c1 ? k->size : 0, dims, lo, hi, 16);
    if (n == UINT32_MAX) {
        rl_log(RL_LOG_INFO, "nvn", "write proof: program %.8s: no ranges computed at this dispatch", m->key);
        return;
    }
    for (uint32_t i = 0; i < n; i++)
        if (nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
            nvn_vk_mark_write_range(nvn_gpu_guest(lo[i]), hi[i] - lo[i]);
}

/**
 * @brief For a dispatch of m whose bind marked the batch write-anywhere (module_keyed) and whose records range every
 * store: names those ranges to the batch (nvn_vk_mark_write_ranged), so the texture ids of register-handle draws can
 * be read from words the dispatch does not reach. Every other reader still takes the batch as writing anywhere.
 */
static void store_ranges_note(replay *r, const nvn_module *m, const uint8_t *c0, const nvn_consts *k)
{
    uint64_t lo[16], hi[16];
    const uint8_t *c1 = store_c1(r, k);
    uint32_t n = nvn_store_ranges(m, c0, NVN_BANK2_BYTES, c1, c1 ? k->size : 0, NULL, lo, hi, 16);
    for (uint32_t i = 0; n != UINT32_MAX && i < n; i++) {
        if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i])) {
            n = UINT32_MAX;
            break;
        }
        uint64_t ga = nvn_gpu_guest(lo[i]);
        hi[i] = ga + (hi[i] - lo[i]);
        lo[i] = ga;
        nvn_indirect_write(ga, hi[i] - ga, NVN_IND_COMPUTE);
    }
    nvn_vk_mark_write_ranged(lo, hi, n);
}

static void store_note(const nvn_module *m, uint32_t stage)
{
    if (NVN_OWNER("shared draw diagnostics"))
        return;
    uint32_t free_at = 16;
    for (uint32_t i = 0; i < 16; i++) {
        if (stores.m[i] == m) {
            stores.n[i]++;
            return;
        }
        /* A program not seen since the last report gives its place, so the table keeps up past 16 programs. */
        if (free_at == 16 && (!stores.m[i] || !stores.n[i]))
            free_at = i;
    }
    if (free_at < 16) {
        stores.m[free_at] = m;
        stores.stage[free_at] = stage;
        stores.n[free_at] = 1;
    }
}

void nvn_draw_store_report(double frames)
{
    for (uint32_t i = 0; i < 16; i++)
        if (stores.m[i] && stores.n[i])
            rl_log(RL_LOG_INFO, "nvn", "global stores: program %s (stage %u%s) %.1f binds per present",
                   stores.m[i]->key, stores.stage[i], stores.m[i]->marks_pages ? ", marks pages" : "",
                   (double)stores.n[i] / frames);
    memset(stores.n, 0, sizeof stores.n);
}

/**
 * @brief The fixed-state push constant block (the translator's: point size, then alpha reference, then the address of
 * the written-page bitmap, PUSH_WRITTEN_PAGES); compute programs read only the address.
 */
typedef struct fixed_push {
    float point_size, alpha_ref;
    /** @brief The vertex attributes (bit per location) bound with an unsigned or a signed scaled format. */
    uint32_t scaled_unsigned, scaled_signed;
    uint64_t written_pages;
    /** @brief The device address of a memory path capture's records (nvn_xfb.c), at PUSH_XFB_SCRATCH. */
    uint64_t xfb_scratch;
    union {
        /**
         * @brief The device address of an indirect mesh draw's first tasks, one u32 per draw by DrawIndex, at
         * PUSH_FIRST_TASKS (draw_mesh_gpu); 0 for every other draw.
         */
        uint64_t first_tasks;
        struct {
            float raster_viewport[4];
            int32_t raster_clip[4];
        };
        /**
         * @brief A geometry program run as compute (gscomp.rs), whose push words from offset 32 are not a mesh
         * program's: the device addresses of the vertex pass's records (PUSH_GS_RECORDS), of the primitive vertex
         * table (PUSH_GS_TABLE), the invocations of the dispatch, or for the vertex pass the first vertex index its
         * records start from (PUSH_GS_COUNT), and the rasterized output rows (PUSH_GS_OUT).
         */
        struct {
            uint64_t gs_records, gs_table;
            uint32_t gs_count, gs_pad;
            uint64_t gs_out;
        };
    };
    /**
     * @brief A compute program's written-word mask (PUSH_WORD_MASK): its device address, then the low word of the
     * guest GPU address of its window's first byte and the window's size in bytes. A size of 0 marks nothing.
     */
    union {
        struct {
            uint64_t word_mask;
            uint32_t word_window[2];
        };
        struct {
            uint32_t divisors[VERTEX_PULL_SLOTS], instance_base;
        };
    };
    nvn_vertex_range vertex_ranges[VERTEX_PULL_SLOTS];
} fixed_push;
_Static_assert(offsetof(fixed_push, raster_viewport) == 32, "conservative raster viewport");
_Static_assert(offsetof(fixed_push, raster_clip) == 48, "conservative raster clip rectangle");
_Static_assert(offsetof(fixed_push, gs_out) == 56, "PUSH_GS_OUT");
_Static_assert(offsetof(fixed_push, word_mask) == 64, "PUSH_WORD_MASK");
_Static_assert(offsetof(fixed_push, word_window) == 72, "PUSH_WORD_WINDOW");
_Static_assert(offsetof(fixed_push, vertex_ranges) == PUSH_VERTEX_RANGES, "PUSH_VERTEX_RANGES");
_Static_assert(sizeof(fixed_push) == 128, "minimum Vulkan push constant space");

typedef nvn_module module;

typedef nvn_pipe_key pipe_key;

uint32_t nvn_xfb_input_why(uint32_t mode, const nvn_pipe_key *key)
{
    if (nvn_prim_expands(mode))
        return NVN_XFB_AUTO_DEMOTE_INDEXED;
    for (uint32_t i = 0; i < key->nint; i++)
        if (!key->ints[i].per_instance)
            return NVN_XFB_AUTO_DEMOTE_INDEXED;
    return NVN_XFB_AUTO_DEVICE;
}

static struct {
    VkDescriptorSetLayout set_layout[5], cset_layout[5];
    VkPipelineLayout layout, clayout, mlayout;
    /** @brief The compute back end of mesh draws: descriptor set layouts, the buffer all its passes share and its set. */
    VkDescriptorSetLayout mset_layout[5];
    VkBuffer mbuf;
    VkDeviceMemory mmem;
    /**
     * @brief Set 3 carries shader fault headers and optional GPU trace records. Only the latter require trace_on.
     */
    VkDescriptorSetLayout tset_layout;
    VkDescriptorPool tpool;
    VkDescriptorSet tset;
    staging tbuf;
    bool trace_on;
    /** @brief The present and the draw or dispatch index in it of the last command (the trace's command index). */
    uint64_t cmd_present, cmd_index;
    /** @brief last_text's text, for a device loss report. */
    char last[512];
    uint64_t note_formats;
    /** @brief A 16-byte buffer for the storage slots a program never reaches (blank_buffer). */
    VkBuffer blank;
    VkDeviceMemory blank_mem;
    VkDescriptorPool mpool;
    VkDescriptorSet mset;
    /**
     * @brief The overflow word of each draw's mesh buffer in the batch being recorded, copied out for the host; each
     * slot has its own (mstatus_of), and mstatus is the recording slot's.
     */
    staging mstatus;
    staging mstatus_of[NVN_SLOTS];
    uint32_t mstatus_n_of[NVN_SLOTS];
    /** @brief The descriptor pool of each slot's batch; pool is the recording slot's. */
    VkDescriptorPool pools[NVN_SLOTS];
    /**
     * @brief The batch slots made so far (bit i: slot i), also those made before the layouts, slot 0 included: layouts
     * and mesh_layouts make their pools and mesh status buffers then, or a later switch to one finds none.
     */
    uint32_t slots_made;
    uint32_t slot;
    bool moverflow;
    bool mready;
    /** @brief Storage buffer slots per task and mesh program in the mesh layout, where both are compute stages. */
    uint32_t mesh_slots;
    /** @brief Uniform buffer slots (c[3] on) per task and mesh program in the mesh layout, for the same reason. */
    uint32_t mesh_ubos;
    VkDescriptorPool pool;
    VkBuffer zero;
    bool ready;
} d;

/**
 * @brief RELIFT_NVN_CODE_NO_WAIT=1: program code read while a batch that may write guest memory anywhere is in flight
 * is taken as it stands, without waiting for that batch (no game writes program code from a shader). Each such read
 * is checked once the batches that could write it are done: the code is read again and a different key is logged
 * as an error, so a game that does is seen, not missed.
 */
static bool code_no_wait(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_CODE_NO_WAIT", &on, &is_ab);
}

/** @brief The code reads RELIFT_NVN_CODE_NO_WAIT took behind a pending write, to check once it is done. */
#define CODE_CHECKS 64u
static _Thread_local struct {
    uint64_t code, len;
    char key[65];
} code_checks[CODE_CHECKS];
static _Thread_local uint32_t ncode_checks;
static uint64_t code_checks_bad;

static void code_check_done(const replay *r)
{
    if (nvn_vk_range_worker())
        return;
    for (uint32_t i = 0; i < ncode_checks;) {
        if (nvn_vk_pending_write(code_checks[i].code, code_checks[i].len)) {
            i++;
            continue;
        }
        char key[65];
        uint64_t len;
        bool keyed = nvn_shader_key(r->mem, code_checks[i].code, key, &len);
        if (keyed)
            nvn_rd_seen("program code check", r->mem, code_checks[i].code, len);
        if (!keyed || memcmp(key, code_checks[i].key, 65)) {
            if (code_checks_bad++ < 8)
                rl_log(RL_LOG_ERROR, "nvn",
                       "RELIFT_NVN_CODE_NO_WAIT: program code at 0x%llx changed under a batch that writes anywhere "
                       "(was %s): the setting is wrong for this game",
                       (unsigned long long)code_checks[i].code, code_checks[i].key);
        }
        code_checks[i] = code_checks[--ncode_checks];
    }
}

/**
 * @brief Whether a task or mesh program's stores through built addresses leave the batch's write set to its draw
 * (mesh_store_ranges): its records give the ranges of all of them, and the host draws it natively, with the stage's
 * c[0] and c[1] the records read. Marked or not: the marks still bring the pages back; the ranges only tell a reader
 * of other memory that the batch cannot write it.
 */
static bool mesh_store_deferred(const module *m) { return m->store_ranged && g.mesh_shader; }

/**
 * @brief Whether a program's stores through built addresses leave the batch's write set to its dispatch: a compute
 * program whose records give the ranges of all of them (store_ranges). Stores that also mark their pages still bring
 * them back; the ranges tell a reader of other memory that the batch cannot write it.
 */
static bool store_deferred(const module *m, int stage)
{
    if (stage == (int)NVN_STAGE_TASK || stage == (int)NVN_STAGE_MESH)
        return mesh_store_deferred(m);
    /* Binding (including an XFB stride lookup) is not a store. Mark the
     * draw only after checking its c[1] against the preceding writes. */
    return stage == (int)NVN_STAGE_COMPUTE ? m->store_ranged : stage >= 0 && stage < 5;
}

/** @brief The module of the program with key key at code for stage (module_of, after its key is known). */
static module *module_keyed(replay *r, uint64_t code, int stage, const char key[65]);
static bool module_bindless(const module *m);

/** @brief Tells the pool span waits, once per module, whether it reaches memory without an address it is bound. */
static void span_learn_as(const module *m, const char *key);

static inline void span_learn(module *m)
{
    if (nvn_vk_range_worker())
        return;
    if (m && !m->span_learned) {
        m->span_learned = true;
        nvn_span_learn(m->key, nvn_span_module_wide(m));
        if (nvn_why_on() && nvn_span_module_wide(m))
            rl_log(RL_LOG_INFO, "nvn", "span-learn %.16s: wide (pool table %d, built-address stores %d, bindless %d)",
                   m->key, (int)m->pools, (int)m->global_store, (int)module_bindless(m));
        bool tex_wide = module_bindless(m) || m->register_handles;
        for (uint32_t i = 0; i < m->nrecs && !tex_wide; i++)
            tex_wide = m->recs[i].kind == NVN_IFACE_TEXTURE && (m->recs[i].bank & 0xffu) != 2;
        nvn_span_learn_tex(m->key, tex_wide);
    }
}

/**
 * @brief Learns m for the program key key as well, when the module table gave a module of another key (a variant):
 * the pool span waits look modules up by the key SetShaders kept, not the variant's.
 */
static void span_learn_as(const module *m, const char *key)
{
    if (nvn_vk_range_worker())
        return;
    if (!m || !key || !strncmp(m->key, key, 16))
        return;
    bool wide = nvn_span_module_wide(m);
    nvn_span_learn(key, wide);
    bool tex_wide = module_bindless(m) || m->register_handles;
    for (uint32_t i = 0; i < m->nrecs && !tex_wide; i++)
        tex_wide = m->recs[i].kind == NVN_IFACE_TEXTURE && (m->recs[i].bank & 0xffu) != 2;
    nvn_span_learn_tex(key, tex_wide);
    if (nvn_why_on())
        rl_log(RL_LOG_INFO, "nvn", "span-learn %.16s as module %.16s: %s", key, m->key, wide ? "wide" : "narrow");
}

#define MODULE_MEMO 64u

/**
 * @brief Each stage has its own table of recent program keys. Alternating programs reuse process-lifetime modules
 * without taking the module table lock. Other stage numbers share a fallback slot and must not share a memo.
 */
bool nvn_module_memo_stage(int stage) { return stage >= 0 && stage < (int)NVN_STAGES; }

static module *module_of(replay *r, uint64_t code, int stage)
{
    char key[65];
    uint64_t len;
    /* A worker must validate the scan and any BRX bank, even on a SetShaders cache hit. */
    if (!nvn_vk_range_worker() && nvn_set_key_on() && nvn_set_key_get(code, key, &len)) {
        nvn_set_key_count(0);
        return module_keyed(r, code, stage, key);
    }
    nvn_set_key_count(1);
    if (!nvn_shader_key(r->mem, code, key, &len)) {
        nvn_vk_stop(r, "the program at 0x%llx has no end", (unsigned long long)code);
        return NULL;
    }
    nvn_rd_seen("program code key", r->mem, code, len);
    if (ncode_checks)
        code_check_done(r);
    uint32_t seen = 0;
    while (seen < ncode_checks && code_checks[seen].code != code)
        seen++;
    if (code_no_wait() && (seen < ncode_checks || ncode_checks < CODE_CHECKS) && nvn_vk_pending_write(code, len)) {
        reach_code(code, len);
        if (seen == ncode_checks) {
            code_checks[ncode_checks].code = code;
            code_checks[ncode_checks].len = len;
            memcpy(code_checks[ncode_checks].key, key, 65);
            ncode_checks++;
        }
    } else if (nvn_vk_pending_write(code, len)) {
        reach_code(code, len);
        uint64_t spec = nvn_vk_spec_code_on() ? nvn_vk_spec_writer(code, len) : 0;
        if (spec) {
            /* keyed without waiting; checked before the submit of the batch that holds the work */
            nvn_vk_spec_code(spec, r->mem, code, key);
        } else {
            nvn_set_key_count(2);
            nvn_vk_wait_why("program code", code, code + len);
        }
        if (!spec && (!nvn_vk_reading_guest(code, len) || !nvn_shader_key(r->mem, code, key, &len))) {
            nvn_vk_stop(r, "the program at 0x%llx has no end", (unsigned long long)code);
            return NULL;
        }
        if (!spec)
            nvn_rd_seen("program code key after its writer", r->mem, code, len);
    }
    return module_keyed(r, code, stage, key);
}

static module *module_keyed(replay *r, uint64_t code, int stage, const char raw[65])
{
    char key[65];
    memcpy(key, raw, sizeof key);
    if ((unsigned)stage < NVN_STAGES)
        nvn_shader_variant(key, r->st->consts[stage].signature);
    /** @brief The module each stage took last, reused while the program key is the same (RELIFT_NVN_STAGE_MEMO). */
    static _Thread_local struct {
        char key[65];
        module *m;
    } last[NVN_STAGES + 1];
    uint32_t ls = stage < 0 ? NVN_STAGES : (uint32_t)stage < NVN_STAGES ? (uint32_t)stage : NVN_STAGES;
    if (nvn_stage_memo_on() && last[ls].m && !memcmp(last[ls].key, key, 65)) {
        if (last[ls].m->global_store && !store_deferred(last[ls].m, stage)) {
            nvn_vk_mark_program(last[ls].m->key, stage);
            nvn_vk_mark_store(store_marked(last[ls].m));
        }
        return last[ls].m;
    }
    static _Thread_local struct {
        char key[65];
        module *m;
    } seen[NVN_STAGES + 1][MODULE_MEMO];
    uint32_t at = ((uint32_t)(uint8_t)key[0] * 31u + (uint8_t)key[1]) * 31u + (uint8_t)key[2];
    at = (at ^ (uint32_t)(uint8_t)key[3] * 0x9E37u) % MODULE_MEMO;
    bool memo = nvn_module_memo_stage(stage);
    module *m = NULL;
    if (memo && seen[ls][at].m && !memcmp(seen[ls][at].key, key, 65)) {
        m = seen[ls][at].m;
        memcpy(last[ls].key, key, 65);
        last[ls].m = m;
        if (m->global_store) {
            if (!store_deferred(m, stage)) {
                nvn_vk_mark_program(m->key, stage);
                nvn_vk_mark_store(store_marked(m));
            }
            store_note(m, stage);
        }
        span_learn(m);
        return m;
    }
    char why[800];
    m = nvn_module_get(key, stage, why, sizeof why);
    if (!m && NVN_OWNER("a shader module to load"))
        return NULL;
    if (!m && strstr(why, "is not in the build's shader table")) {
        /* Not prefetched at registration: queue it now. A draw or dispatch may write guest memory, so never skip it. */
        char xwhy[700];
        if (nvn_xlate_missing(key, xwhy, sizeof xwhy))
            m = nvn_module_get(key, stage, why, sizeof why);
        else
            snprintf(why, sizeof why, "program %s is not in the build's shader table, and %s", key, xwhy);
    }
    if (m) {
        span_learn_as(m, key);
        memcpy(last[ls].key, key, 65);
        last[ls].m = m;
        if (memo) {
            memcpy(seen[ls][at].key, key, 65);
            seen[ls][at].m = m;
        }
    }
    if (!m && !nvn_vk_range_worker()) {
        char noted[65];
        nvn_shader_note(r->mem, code, noted);
        const char *shaders = nvn_shader_dir();
        if (shaders)
            nvn_vk_stop(r,
                        "program %s (at 0x%llx): %s; a program missing from the table is recorded in %s/programs for the next "
                        "relift build (%s/failed.txt names programs the translator refused)",
                        key, (unsigned long long)code, why, shaders, nvn_shader_table_dir());
        else
            nvn_vk_stop(r, "program %s (at 0x%llx): %s; set RELIFT_NVN_SHADERS to enable recording", key,
                        (unsigned long long)code, why);

    } else if (m && m->global_store) {
        if (!store_deferred(m, stage)) {
            nvn_vk_mark_program(m->key, stage);
            nvn_vk_mark_store(store_marked(m));
        }
        store_note(m, stage);
    }
    span_learn(m);
    return m;
}

/** @brief The helper module of kind ("scan" or "vertex") of the compute back end for mesh module mesh. */
static module *module_helper(replay *r, const char *kind, const module *mesh, int stage)
{
    char key[65], why[200];
    nvn_shader_helper_key(kind, mesh->key, key);
    module *m = nvn_module_get(key, stage, why, sizeof why);
    if (!m)
        nvn_vk_stop(r, "the %s helper of mesh program %s: %s", kind, mesh->key, why);
    else if (m->global_store)
        nvn_vk_mark_store(store_marked(m));
    return m;
}

static bool slot_pool(uint32_t i);
static bool slot_mstatus(uint32_t i);

/** @brief Binds the batch slot's pool table (set NVN_POOL_SET) where the layout has it. */
static bool bind_pools(VkPipelineBindPoint at, VkPipelineLayout layout, VkDescriptorSetLayout has)
{
    if (!has)
        return true;
    VkDescriptorSet s = nvn_pools_set(d.slot);
    if (!s)
        return false;
    nvn_cmd_bind_sets(at, layout, NVN_POOL_SET, 1, &s);
    return true;
}

static bool layouts(void)
{
    if (d.ready)
        return true;
    /* made once, at the first draw, by the replay thread: a range whose first draw it is stays there */
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("the draws' layouts are not made yet") == RL_OK;
    VkDescriptorSetLayoutBinding ub[USER_BINDINGS * NVN_STAGES], db[(DRIVER_BINDINGS + NVN_STORAGE_SLOTS) * NVN_STAGES];
    static const VkShaderStageFlags stage_bits[NVN_STAGES] = { VK_SHADER_STAGE_VERTEX_BIT,
                                                               VK_SHADER_STAGE_FRAGMENT_BIT,
                                                               VK_SHADER_STAGE_GEOMETRY_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
                                                               VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                                                               VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                                               0,
                                                               VK_SHADER_STAGE_TASK_BIT_EXT,
                                                               VK_SHADER_STAGE_MESH_BIT_EXT };
    uint32_t nu = 0, nd = 0;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        if (!stage_bits[s] || (s >= NVN_STAGE_TASK && !g.mesh_shader))
            continue;
        for (uint32_t b = 0; b < USER_BINDINGS; b++)
            ub[nu++] = (VkDescriptorSetLayoutBinding){ USER_BINDINGS * s + b, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                                       stage_bits[s], NULL };
        for (uint32_t b = 0; b < DRIVER_BINDINGS; b++)
            db[nd++] = (VkDescriptorSetLayoutBinding){ DRIVER_BINDINGS * s + b, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                                       stage_bits[s], NULL };
    }
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        if (!stage_bits[s] || (s >= NVN_STAGE_TASK && !g.mesh_shader))
            continue;
        db[nd++] = (VkDescriptorSetLayoutBinding){ nvn_slot_binding(s), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NVN_STORAGE_SLOTS,
                                                       stage_bits[s], NULL };
    }
    VkDescriptorSetLayoutCreateInfo li[2] = {
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nu, .pBindings = ub },
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nd, .pBindings = db },
    };
    for (int i = 0; i < 2; i++)
        if (VK(vkCreateDescriptorSetLayout)(g.dev, &li[i], NULL, &d.set_layout[i]) != VK_SUCCESS)
            return false;
    if (!(d.set_layout[2] = nvn_texset_layout()))
        return false;
    const char *gpu_trace = getenv("RELIFT_NVN_GPU_TRACE");
    d.trace_on = gpu_trace && *gpu_trace && strcmp(gpu_trace, "0");
    {
        VkDescriptorSetLayoutBinding tb = { NVN_TRACE_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                            VK_SHADER_STAGE_ALL, NULL };
        VkDescriptorSetLayoutCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                               .bindingCount = 1,
                                               .pBindings = &tb };
        if (VK(vkCreateDescriptorSetLayout)(g.dev, &ti, NULL, &d.tset_layout) != VK_SUCCESS)
            return false;
    }
    d.set_layout[3] = d.tset_layout;
    d.set_layout[4] = nvn_pools_layout();
    VkPushConstantRange fixed = { FIXED_STAGES, 0, sizeof(fixed_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = d.set_layout[4] ? 5 : 4,
                                       .pSetLayouts = d.set_layout,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &fixed };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &d.layout) != VK_SUCCESS)
        return false;
    /* slot 0 is made at bring-up, without nvn_draw_slot_ready */
    d.slots_made |= 1u | 1u << d.slot;
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        if ((d.slots_made >> i & 1) && !slot_pool(i))
            return false;
    d.pool = d.pools[d.slot];
    d.ready = true;
    nvn_pipe_set_layouts(d.layout, d.clayout);
    return true;
}

bool nvn_draw_set_pool_new(VkDescriptorPool *out)
{
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SET_POOL_SETS * 8 },
                                   { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SET_POOL_SETS / 2 * NVN_STORAGE_SLOTS * NVN_STAGES } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = SET_POOL_SETS,
                                       .poolSizeCount = 2,
                                       .pPoolSizes = ps };
    if (VK(vkCreateDescriptorPool)(g.dev, &pci, NULL, out) != VK_SUCCESS) {
        *out = NULL;
        return false;
    }
    return true;
}

/** @brief Makes batch slot i's descriptor pool, the first time the slot is used. */
static bool slot_pool(uint32_t i)
{
    return d.pools[i] || nvn_draw_set_pool_new(&d.pools[i]);
}

/** @brief Makes batch slot i's mesh status buffer, the first time the slot is used. */
static bool slot_mstatus(uint32_t i)
{
    return d.mstatus_of[i].buf || nvn_vk_staging_new(&d.mstatus_of[i], 16ull * MESH_STATUS_SLOTS);
}

/**
 * @brief The layouts and buffers of the compute back end of mesh draws: sets 0 and 1 hold the constant banks of the
 * fragment program (stage 1) and of the task and mesh programs (stages 6 and 7, visible to compute), set 2 the
 * textures, set 3 the mesh buffer (binding 2) the passes and the draw's vertex program share.
 */
static bool mesh_layouts(void)
{
    if (d.mready)
        return true;
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("the mesh draws' layouts are not made yet") == RL_OK;
    if (!layouts())
        return false;
    VkDescriptorSetLayoutBinding ub[USER_BINDINGS * 3], db[(DRIVER_BINDINGS + NVN_STORAGE_SLOTS) * 3];
    static const uint32_t groups[3] = { 1, NVN_STAGE_TASK, NVN_STAGE_MESH };
    static const VkShaderStageFlags bits[3] = { VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT,
                                                VK_SHADER_STAGE_COMPUTE_BIT };
    /* task and mesh are both compute stages here: half of the per-stage storage buffers each, less the mesh buffer */
    uint32_t half = g.max_stage_storage > 1 ? (g.max_stage_storage - 1) / 2 : 0;
    d.mesh_slots = half < NVN_STORAGE_SLOTS ? half : NVN_STORAGE_SLOTS;
    /* and half of the per-stage uniform buffers each: the driver banks, the push bank, then the slots that fit */
    uint32_t uhalf = g.max_stage_uniform / 2, ufixed = DRIVER_BINDINGS + 1;
    d.mesh_ubos = uhalf <= ufixed ? 0 : uhalf - ufixed < NVN_UBO_SLOTS ? uhalf - ufixed : NVN_UBO_SLOTS;
    uint32_t nd = DRIVER_BINDINGS * 3, nu = 0;
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t b = 0; b < USER_BINDINGS; b++)
            if (!i || b < d.mesh_ubos || b == PUSH_BINDING)
                ub[nu++] = (VkDescriptorSetLayoutBinding){ USER_BINDINGS * groups[i] + b, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                                           bits[i], NULL };
        for (uint32_t b = 0; b < DRIVER_BINDINGS; b++)
            db[i * DRIVER_BINDINGS + b] = (VkDescriptorSetLayoutBinding){ DRIVER_BINDINGS * groups[i] + b,
                                                                          VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, bits[i], NULL };
        if (!i || d.mesh_slots == NVN_STORAGE_SLOTS)
            db[nd++] = (VkDescriptorSetLayoutBinding){ nvn_slot_binding(groups[i]), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                       NVN_STORAGE_SLOTS, bits[i], NULL };
    }
    VkDescriptorSetLayoutBinding mb = { NVN_MESH_BUFFER_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                        VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo li[3] = {
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nu, .pBindings = ub },
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nd, .pBindings = db },
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &mb },
    };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &li[0], NULL, &d.mset_layout[0]) != VK_SUCCESS ||
        VK(vkCreateDescriptorSetLayout)(g.dev, &li[1], NULL, &d.mset_layout[1]) != VK_SUCCESS ||
        VK(vkCreateDescriptorSetLayout)(g.dev, &li[2], NULL, &d.mset_layout[3]) != VK_SUCCESS)
        return false;
    d.mset_layout[2] = d.set_layout[2];
    d.mset_layout[4] = d.set_layout[4];
    VkPushConstantRange fixed[2] = { { FIXED_STAGES, 0, sizeof(fixed_push) },
                                     { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fixed_push) } };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = d.mset_layout[4] ? 5 : 4,
                                       .pSetLayouts = d.mset_layout,
                                       .pushConstantRangeCount = 2,
                                       .pPushConstantRanges = fixed };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &d.mlayout) != VK_SUCCESS)
        return false;
    nvn_pipe_set_mesh_layout(d.mlayout);
    uint64_t bytes = MESH_BUFFER_BYTES;
    if (bytes > g.max_storage_range)
        bytes = g.max_storage_range & ~3u;
    if (bytes > (uint64_t)g.max_index_value * 4)
        bytes = (uint64_t)g.max_index_value * 4;
    if (!nvn_vk_gpu_buffer(&d.mbuf, &d.mmem, bytes))
        return false;
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        if ((d.slots_made >> i & 1) && !slot_mstatus(i))
            return false;
    d.mstatus = d.mstatus_of[d.slot];
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 1,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &d.mset_layout[3] };
    if (VK(vkCreateDescriptorPool)(g.dev, &pci, NULL, &d.mpool) != VK_SUCCESS)
        return false;
    ai.descriptorPool = d.mpool;
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &d.mset) != VK_SUCCESS)
        return false;
    VkDescriptorBufferInfo bi = { d.mbuf, 0, bytes };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = d.mset,
                                .dstBinding = NVN_MESH_BUFFER_BINDING,
                                .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wr, 0, NULL);
    d.mready = true;
    return true;
}

/** @brief Reads what the draws of the batch that just finished left in their status words: a mesh buffer that overflowed. */
static void mesh_flushed(uint32_t slot)
{
    uint32_t n = slot == d.slot ? *nvn_vk_mesh_status_count() : d.mstatus_n_of[slot];
    uint32_t *w = n && d.mstatus_of[slot].map ? nvn_vk_snapshot(d.mstatus_of[slot].map, (size_t)n * 16) : NULL;
    for (uint32_t i = 0; w && i < n; i++)
        if (w[4 * i + 2]) {
            rl_log(RL_LOG_ERROR, "nvn", "a mesh draw made %u mesh workgroups, more than the %llu MiB mesh buffer holds",
                   w[4 * i], (unsigned long long)(MESH_BUFFER_BYTES >> 20));
            d.moverflow = true;
        }
    free(w);
    if (slot == d.slot)
        *nvn_vk_mesh_status_count() = 0;
    else
        d.mstatus_n_of[slot] = 0;
}

static void mesh_grid_finished(uint32_t slot);

void nvn_draw_reset(uint32_t slot)
{
    mesh_grid_finished(slot);
    if (d.mready)
        mesh_flushed(slot);
    if (d.pools[slot])
        VK(vkResetDescriptorPool)(g.dev, d.pools[slot], 0);
    nvn_rec_sets_reset(slot);
}

bool nvn_draw_slot_ready(uint32_t slot)
{
    d.slots_made |= 1u << slot;
    return (!d.ready || slot_pool(slot)) && (!d.mready || slot_mstatus(slot));
}

bool nvn_draw_test_slot_has_pool(void) { return d.pool && d.pool == d.pools[d.slot]; }

void nvn_draw_slot(uint32_t slot)
{
    d.mstatus_n_of[d.slot] = *nvn_vk_mesh_status_count();
    d.slot = slot;
    d.pool = d.pools[slot];
    d.mstatus = d.mstatus_of[slot];
    *nvn_vk_mesh_status_count() = d.mstatus_n_of[slot];
}

/** @brief NVNdrawPrimitive to a topology; false for one Vulkan has none of. */
bool nvn_draw_topology(const nvn_gfx *st, uint32_t mode, pipe_key *k)
{
    static const int map[] = { VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                               VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                               -1,
                               VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                               VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                               VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                               VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
                               -1,
                               -1,
                               -1,
                               VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
                               VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
                               VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
                               VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
                               VK_PRIMITIVE_TOPOLOGY_PATCH_LIST };
    if (mode >= sizeof map / sizeof map[0] || map[mode] < 0)
        return false;
    k->topology = (VkPrimitiveTopology)map[mode];
    k->patch_points = mode == NVN_DRAW_PATCHES ? st->patch_points : 0;
    return true;
}

/**
 * @brief A vertex format: the color formats, the three-component ones, and the formats that convert integers to
 * floats (NVN_FORMAT_*_UI2F and *_I2F, 0x51 to 0x68 and 0x6b, 0x6c) and the signed normalized 10-bit packed one (0x69),
 * which only vertex attributes take. The 32-bit component conversions and the signed integer 10-bit one have no host vertex format.
 */
static VkFormat vertex_format(uint32_t f)
{
    static const VkFormat three[] = {
        VK_FORMAT_R8G8B8_UNORM,   VK_FORMAT_R8G8B8_SNORM,    VK_FORMAT_R8G8B8_UINT,     VK_FORMAT_R8G8B8_SINT,
        VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT,
        VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT,  VK_FORMAT_R32G32B32_SINT,
    };
    if (f >= 25 && f <= 36)
        return three[f - 25];
    static const VkFormat converted[] = {
        VK_FORMAT_R8_USCALED,           VK_FORMAT_R8_SSCALED,           VK_FORMAT_R16_USCALED,
        VK_FORMAT_R16_SSCALED,          VK_FORMAT_UNDEFINED,            VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8G8_USCALED,         VK_FORMAT_R8G8_SSCALED,         VK_FORMAT_R16G16_USCALED,
        VK_FORMAT_R16G16_SSCALED,       VK_FORMAT_UNDEFINED,            VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8G8B8_USCALED,       VK_FORMAT_R8G8B8_SSCALED,       VK_FORMAT_R16G16B16_USCALED,
        VK_FORMAT_R16G16B16_SSCALED,    VK_FORMAT_UNDEFINED,            VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8G8B8A8_USCALED,     VK_FORMAT_R8G8B8A8_SSCALED,     VK_FORMAT_R16G16B16A16_USCALED,
        VK_FORMAT_R16G16B16A16_SSCALED, VK_FORMAT_UNDEFINED,            VK_FORMAT_UNDEFINED,
        VK_FORMAT_A2B10G10R10_SNORM_PACK32, VK_FORMAT_UNDEFINED, VK_FORMAT_A2B10G10R10_USCALED_PACK32,
        VK_FORMAT_A2B10G10R10_SSCALED_PACK32,
    };
    if (f >= 0x51 && f <= 0x6C)
        return converted[f - 0x51];
    VkImageAspectFlags a;
    return nvn_vk_format(f, &a);
}

/**
 * @brief The scaled format of the same layout as integer format f (UINT to USCALED, SINT to SSCALED; 8- and 16-bit
 * components only, whose every value a float holds exactly), with *sign when signed; VK_FORMAT_UNDEFINED for one without
 * or one the host device does not read vertices of. A float input over a scaled format reads each component's integer
 * value, which the vertex program turns back into the integer (the fixed-state push constants say which attributes).
 */
static VkFormat scaled_format(VkFormat f, bool *sign)
{
    VkFormat s;
    switch (f) {
    case VK_FORMAT_R8_UINT: s = VK_FORMAT_R8_USCALED; break;
    case VK_FORMAT_R8_SINT: s = VK_FORMAT_R8_SSCALED; break;
    case VK_FORMAT_R8G8_UINT: s = VK_FORMAT_R8G8_USCALED; break;
    case VK_FORMAT_R8G8_SINT: s = VK_FORMAT_R8G8_SSCALED; break;
    case VK_FORMAT_R8G8B8_UINT: s = VK_FORMAT_R8G8B8_USCALED; break;
    case VK_FORMAT_R8G8B8_SINT: s = VK_FORMAT_R8G8B8_SSCALED; break;
    case VK_FORMAT_R8G8B8A8_UINT: s = VK_FORMAT_R8G8B8A8_USCALED; break;
    case VK_FORMAT_R8G8B8A8_SINT: s = VK_FORMAT_R8G8B8A8_SSCALED; break;
    case VK_FORMAT_R16_UINT: s = VK_FORMAT_R16_USCALED; break;
    case VK_FORMAT_R16_SINT: s = VK_FORMAT_R16_SSCALED; break;
    case VK_FORMAT_R16G16_UINT: s = VK_FORMAT_R16G16_USCALED; break;
    case VK_FORMAT_R16G16_SINT: s = VK_FORMAT_R16G16_SSCALED; break;
    case VK_FORMAT_R16G16B16_UINT: s = VK_FORMAT_R16G16B16_USCALED; break;
    case VK_FORMAT_R16G16B16_SINT: s = VK_FORMAT_R16G16B16_SSCALED; break;
    case VK_FORMAT_R16G16B16A16_UINT: s = VK_FORMAT_R16G16B16A16_USCALED; break;
    case VK_FORMAT_R16G16B16A16_SINT: s = VK_FORMAT_R16G16B16A16_SSCALED; break;
    default: return VK_FORMAT_UNDEFINED;
    }
    *sign = f == VK_FORMAT_R8_SINT || f == VK_FORMAT_R8G8_SINT || f == VK_FORMAT_R8G8B8_SINT ||
            f == VK_FORMAT_R8G8B8A8_SINT || f == VK_FORMAT_R16_SINT || f == VK_FORMAT_R16G16_SINT ||
            f == VK_FORMAT_R16G16B16_SINT || f == VK_FORMAT_R16G16B16A16_SINT;
    static int8_t known[VK_FORMAT_R16G16B16A16_SSCALED + 1];
    if (!known[s]) {
        if (NVN_OWNER("an uncached vertex format"))
            return VK_FORMAT_UNDEFINED;
        VkFormatProperties fp;
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, s, &fp);
        known[s] = fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT ? 1 : -1;
    }
    return known[s] > 0 ? s : VK_FORMAT_UNDEFINED;
}

static bool integer_format(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R16G16B16_UINT:
    case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32_SINT:
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return true;
    default:
        return false;
    }
}

/** @brief Components, bytes per component and signedness of an integer vertex format; false for others. */
static bool integer_layout(VkFormat f, uint32_t *n, uint32_t *bytes, bool *sign)
{
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: *n = 1, *bytes = 1; break;
    case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: *n = 2, *bytes = 1; break;
    case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8_SINT: *n = 3, *bytes = 1; break;
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: *n = 4, *bytes = 1; break;
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: *n = 1, *bytes = 2; break;
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: *n = 2, *bytes = 2; break;
    case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16_SINT: *n = 3, *bytes = 2; break;
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: *n = 4, *bytes = 2; break;
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: *n = 1, *bytes = 4; break;
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: *n = 2, *bytes = 4; break;
    case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32_SINT: *n = 3, *bytes = 4; break;
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: *n = 4, *bytes = 4; break;
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: *n = 4, *bytes = 1; break;
    default: return false;
    }
    *sign = f == VK_FORMAT_R8_SINT || f == VK_FORMAT_R8G8_SINT || f == VK_FORMAT_R8G8B8_SINT ||
            f == VK_FORMAT_R8G8B8A8_SINT || f == VK_FORMAT_R16_SINT || f == VK_FORMAT_R16G16_SINT ||
            f == VK_FORMAT_R16G16B16_SINT || f == VK_FORMAT_R16G16B16A16_SINT || f == VK_FORMAT_R32_SINT ||
            f == VK_FORMAT_R32G32_SINT || f == VK_FORMAT_R32G32B32_SINT || f == VK_FORMAT_R32G32B32A32_SINT;
    return true;
}

/**
 * @brief Writes elements 0 to n-1 (vertices, or the one instance a draw
 * has) of an integer attribute, read from the
 * stream's guest bytes at src (stride bytes apart), as four 32-bit words
 * each (missing components 0, 0, 1) into out.
 *
 * The translated vertex programs take every attribute as a float vector
 * and use its bits as the guest's registers do, and a Vulkan integer
 * format feeds only an integer-typed input; an R32G32B32A32_SFLOAT input
 * over these words gives the program the integer's bits unchanged.
 */
void nvn_expand_integer(const uint8_t *src, uint64_t stride, VkFormat f, uint64_t n, uint32_t *out)
{
    uint32_t comps, bytes;
    bool sign;
    integer_layout(f, &comps, &bytes, &sign);
    for (uint64_t v = 0; v < n; v++) {
        const uint8_t *p = src + v * stride;
        uint32_t w[4] = { 0, 0, 0, 1 };
        if (f == VK_FORMAT_A2B10G10R10_UINT_PACK32) {
            uint32_t word;
            memcpy(&word, p, sizeof word);
            for (uint32_t j = 0; j < 4; ++j)
                w[j] = word >> (10 * j) & (j == 3 ? 3u : 1023u);
            memcpy(out + 4 * v, w, sizeof w);
            continue;
        }
        for (uint32_t c = 0; c < comps; c++) {
            uint32_t x;
            if (bytes == 1) {
                x = sign ? (uint32_t)(int32_t)(int8_t)p[c] : p[c];
            } else if (bytes == 2) {
                uint16_t h;
                memcpy(&h, p + 2 * c, 2);
                x = sign ? (uint32_t)(int32_t)(int16_t)h : h;
            } else {
                memcpy(&x, p + 4 * c, 4);
            }
            w[c] = x;
        }
        memcpy(out + 4 * v, w, sizeof w);
    }
}

uint32_t nvn_vertex_pull_spec(VkFormat f, uint32_t slot, uint32_t offset)
{
    uint32_t count, bytes;
    bool sign;
    if (slot >= VERTEX_PULL_SLOTS || offset > UINT16_MAX || !integer_layout(f, &count, &bytes, &sign))
        return 0;
    bool packed = f == VK_FORMAT_A2B10G10R10_UINT_PACK32;
    uint32_t log = packed || bytes == 4 ? 2u : bytes == 2 ? 1u : 0u;
    return count | log << 3 | (uint32_t)sign << 5 | slot << 7 |
           (uint32_t)packed << 9 | offset << 16;
}

/** @brief NVNblendFunc (1 ZERO, 2 ONE, ...) to a blend factor; -1 for one the layer does not map. */
static int blend_factor(uint32_t f)
{
    switch (f) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 16: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 17: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 18: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 97: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 98: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 99: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 100: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return -1;
    }
}

/**
 * @brief RELIFT_NVN_SHADOW_STATE (on by default; 0 disables): a state getter's answer is kept with the stamp of the state
 * object's bytes it was read from (gpustate.h), and a draw whose bound object still has that stamp takes the kept
 * answer instead of calling the driver's getter. Exact: the binds copy the objects' bytes from the command set, which
 * nvnCommandBuffer* recording copied from the game's object (nvn_cmd.c snap_rules), and the getters read only those
 * bytes and their arguments. =check calls the getter as well, counts every answer and pipeline key that differs, and
 * draws with the getter's.
 */
static int shadow_on = -1;
static int8_t shadow_is_ab = -1;

static int shadow_mode(void) { return nvn_flag_on("RELIFT_NVN_SHADOW_STATE", &shadow_on, &shadow_is_ab); }

void nvn_draw_shadow_force(int mode)
{
    shadow_on = mode;
    shadow_is_ab = mode < 0 ? -1 : 0;
}

/** @brief The clock of every queue's shadow-state stamps. */
static rl_gen_clock shadow_clock;
/** @brief Set while check mode makes the getters' key to compare with: every answer comes from a getter. */
static _Thread_local bool shadow_bypass;

static void shadow_mismatch(const char *what)
{
    if (nvn_vk_range_worker())
        return;
    static uint32_t logged;
    if (logged < 16) {
        logged++;
        rl_log(RL_LOG_WARN, "nvn", "shadow state check: %s differs from the driver's answer", what);
    }
}

/** @brief nvn_vk_getter through the answer d kept for the state stamped gen (see shadow_mode). */
static int sgetter(replay *r, nvn_sdec *kept, rl_gen gen, const char *name, const void *blob, size_t n,
                   const uint64_t *args, unsigned nargs, unsigned out_n, uint32_t *out, uint64_t *ret)
{
    int mode = shadow_bypass ? 0 : shadow_mode();
    size_t ob = out_n == 0 ? 0 : out_n == 1 ? 16u : 4u * out_n;
    if (mode && rl_gen_memo_hit(&kept->m, gen)) {
        if (mode == 2) {
            uint32_t o2[4] = { 0 };
            uint64_t r2 = 0;
            int rc = nvn_vk_getter(r, name, blob, n, args, nargs, out_n, o2, ret ? &r2 : NULL);
            if (rc != RL_OK)
                return rc;
            if ((ob && memcmp(o2, kept->out, ob)) || (ret && r2 != kept->ret)) {
                NVN_S1_ADD(mismatches);
                shadow_mismatch(name);
            }
        }
        if (ob)
            memcpy(out, kept->out, ob);
        if (ret)
            *ret = kept->ret;
        return RL_OK;
    }
    int rc = nvn_vk_getter(r, name, blob, n, args, nargs, out_n, out, ret);
    if (rc == RL_OK && mode) {
        if (ob)
            memcpy(kept->out, out, ob);
        kept->ret = ret ? *ret : 0;
        rl_gen_memo_set(&kept->m, gen);
        NVN_S1_ADD(decodes);
    }
    return rc;
}

/** @brief Fills the blend and channel mask of target t of k; RL_OK or a stop. */
static int blend_of(replay *r, uint32_t t, VkPipelineColorBlendAttachmentState *b)
{
    nvn_gfx *st = r->st;
    uint64_t on = 0, idx = t;
    uint32_t m[4] = { 1, 1, 1, 1 };
    int rc;
    memset(b, 0, sizeof *b);
    if (st->have_channel_mask &&
        (rc = sgetter(r, &st->dec.cmask[t], st->gen_channel_mask, "nvnChannelMaskStateGetChannelMask",
                      st->channel_mask, 4, &idx, 1, 4, m, NULL)) != RL_OK)
        return rc;
    b->colorWriteMask = (m[0] & 0xff ? VK_COLOR_COMPONENT_R_BIT : 0) | (m[1] & 0xff ? VK_COLOR_COMPONENT_G_BIT : 0) |
                        (m[2] & 0xff ? VK_COLOR_COMPONENT_B_BIT : 0) | (m[3] & 0xff ? VK_COLOR_COMPONENT_A_BIT : 0);
    if (st->have_color_state &&
        (rc = sgetter(r, &st->dec.benable[t], st->gen_color_state, "nvnColorStateGetBlendEnable", st->color_state, 4,
                      &idx, 1, 0, NULL, &on)) != RL_OK)
        return rc;
    if (!(on & 0xff))
        return RL_OK;
    if (!st->have_blend[t])
        return nvn_vk_stop(r, "blending on target %u without a blend state bound for it", t);
    uint32_t f[4], e[2];
    uint64_t adv = 0;
    rl_gen bg = st->gen_blend[t];
    if ((rc = sgetter(r, &st->dec.bfunc[t], bg, "nvnBlendStateGetBlendFunc", st->blend[t], 8, NULL, 0, 4, f, NULL)) !=
            RL_OK ||
        (rc = sgetter(r, &st->dec.bequ[t], bg, "nvnBlendStateGetBlendEquation", st->blend[t], 8, NULL, 0, 2, e,
                      NULL)) != RL_OK ||
        (rc = sgetter(r, &st->dec.badv[t], bg, "nvnBlendStateGetAdvancedMode", st->blend[t], 8, NULL, 0, 0, NULL,
                      &adv)) != RL_OK)
        return rc;
    if ((uint32_t)adv)
        return nvn_vk_stop(r, "advanced blend mode %u on target %u", (uint32_t)adv, t);
    int fs[4];
    for (int i = 0; i < 4; i++)
        if ((fs[i] = blend_factor(f[i])) < 0)
            return nvn_vk_stop(r, "blend function %u on target %u", f[i], t);
    static const int ops[] = { -1, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN,
                               VK_BLEND_OP_MAX };
    if (e[0] < 1 || e[0] > 5 || e[1] < 1 || e[1] > 5)
        return nvn_vk_stop(r, "blend equation %u/%u on target %u", e[0], e[1], t);
    b->blendEnable = VK_TRUE;
    b->srcColorBlendFactor = (VkBlendFactor)fs[0];
    b->dstColorBlendFactor = (VkBlendFactor)fs[1];
    b->srcAlphaBlendFactor = (VkBlendFactor)fs[2];
    b->dstAlphaBlendFactor = (VkBlendFactor)fs[3];
    b->colorBlendOp = (VkBlendOp)ops[e[0]];
    b->alphaBlendOp = (VkBlendOp)ops[e[1]];
    return RL_OK;
}

static int stencil_ops(replay *r, uint64_t face, VkStencilOpState *s)
{
    uint32_t o[3];
    uint64_t func = 0;
    int rc;
    nvn_gfx *st = r->st;
    uint32_t fi = face == 1 ? 0 : 1;
    if ((rc = sgetter(r, &st->dec.sop[fi], st->gen_depth_stencil, "nvnDepthStencilStateGetStencilOp", st->depth_stencil,
                      8, &face, 1, 3, o, NULL)) != RL_OK ||
        (rc = sgetter(r, &st->dec.sfunc[fi], st->gen_depth_stencil, "nvnDepthStencilStateGetStencilFunc",
                      st->depth_stencil, 8, &face, 1, 0, NULL, &func)) != RL_OK)
        return rc;
    for (int i = 0; i < 3; i++)
        if (o[i] < 1 || o[i] > 8)
            return nvn_vk_stop(r, "stencil op %u", o[i]);
    if ((uint32_t)func < 1 || (uint32_t)func > 8)
        return nvn_vk_stop(r, "stencil function %u", (uint32_t)func);
    *s = (VkStencilOpState){ (VkStencilOp)(o[0] - 1), (VkStencilOp)(o[2] - 1), (VkStencilOp)(o[1] - 1),
                             (VkCompareOp)((uint32_t)func - 1), 0, 0, 0 };
    return RL_OK;
}

/** @brief Fills the fixed-function part of k from the queue's state objects. */
/**
 * @brief Gives fragment program frag its A2C_SPEC (nvn_a2c_spec_value): for a draw whose host alpha to coverage is not
 * the console's (nvn_a2c_native), the draw's samples and dither, which make it compute the console's mask; for a draw
 * without alpha to coverage, NVN_A2C_FULL, so that it stores the gl_SampleMask it declares. A draw with alpha to
 * coverage whose program writes no alpha to render target 0 has no coverage to compute, so it draws every sample.
 */
static int a2c_spec(replay *r, const module *frag, pipe_key *k)
{
    if (frag && frag->pixld_count && nvn_pipe_raster_samples(k) > 1) {
        if (k->nspec[1] == MAX_SPECS)
            return nvn_vk_stop(r, "program %s has no room for its raster sample count", frag->key);
        k->spec_map[1][k->nspec[1]] = (VkSpecializationMapEntry){ PIXLD_COUNT_SPEC, 4 * k->nspec[1], 4 };
        k->spec[1][k->nspec[1]++] = nvn_pipe_raster_samples(k);
        nvn_spec_sort(&k->nspec[1], k->spec_map[1], k->spec[1]);
    }
    if (k->alpha_to_coverage && !nvn_a2c_native(k->alpha_to_coverage) && (!frag || !frag->a2c)) {
        static _Atomic uint32_t said;
        if (!nvn_vk_range_worker() && atomic_fetch_add(&said, 1) < 8)
            rl_log(RL_LOG_INFO, "nvn",
                   "alpha to coverage with fragment program %s, which writes no alpha to render target 0: no coverage "
                   "mask, every sample drawn",
                   frag ? frag->key : "none");
        k->alpha_to_coverage = 0;
        return RL_OK;
    }
    if (!frag || !frag->a2c)
        return RL_OK;
    /* Dynamic native coverage is applied by the rasterizer in addition to the shader's mask. Keep that mask
     * unchanged, as for an uncovered draw, so the warmed generic library can serve either enable state. */
    bool native = nvn_a2c_native(k->alpha_to_coverage);
    uint32_t v = native && g.dynamic_a2c ? NVN_A2C_FULL : nvn_a2c_spec_value(k->alpha_to_coverage, native);
    if (!v)
        return RL_OK;
    if (k->nspec[1] == MAX_SPECS)
        return nvn_vk_stop(r, "program %s has no room for its alpha to coverage constant", frag->key);
    k->spec_map[1][k->nspec[1]] = (VkSpecializationMapEntry){ A2C_SPEC, 4 * k->nspec[1], 4 };
    k->spec[1][k->nspec[1]++] = v;
    nvn_spec_sort(&k->nspec[1], k->spec_map[1], k->spec[1]);
    return RL_OK;
}

int nvn_draw_a2c_spec_for_test(replay *r, const nvn_module *frag, struct nvn_pipe_key *k) { return a2c_spec(r, frag, k); }

/** @brief Logs each distinct coverage modulation table the game binds, with its 16 entries. */
static void log_coverage_table(const float v[16])
{
    static float seen[8][16];
    static uint32_t nseen;
    for (uint32_t i = 0; i < nseen && i < 8; i++)
        if (!memcmp(seen[i], v, sizeof seen[i]))
            return;
    if (nseen < 8)
        memcpy(seen[nseen], v, sizeof seen[0]);
    nseen++;
    rl_log(RL_LOG_INFO, "nvn",
           "coverage modulation table: %g %g %g %g %g %g %g %g %g %g %g %g %g %g %g %g", (double)v[0], (double)v[1],
           (double)v[2], (double)v[3], (double)v[4], (double)v[5], (double)v[6], (double)v[7], (double)v[8],
           (double)v[9], (double)v[10], (double)v[11], (double)v[12], (double)v[13], (double)v[14], (double)v[15]);
}

/** @brief What a draw takes from the bound multisample state. */
typedef struct ms_read {
    uint32_t samples;
    bool a2c, dither, locations_on, grid;
    /** @brief Raster samples (0 when not set), coverage modulation mode, coverage to color enable and target. */
    uint32_t raster, modulation, c2c, c2c_target;
    /** @brief Coverage truncation: the color samples take the first raster samples' coverage, not the merged one. */
    bool truncation;
    /** @brief The programmable sample locations (x | y << 4 in 1/16 pixel), in grid order. */
    uint8_t locations[16];
} ms_read;

/** @brief Logs each distinct multisample state a draw reads, with every field the console has (the game's own values). */
static void log_multisample(const ms_read *m, uint32_t truncation, uint32_t grid)
{
    if (nvn_vk_range_worker())
        return;
    static uint32_t seen[32][8];
    static uint32_t nseen;
    uint32_t k[8] = { m->samples, m->a2c | m->dither << 1 | m->locations_on << 2 | truncation << 3 | grid << 4,
                      m->raster, m->modulation, m->c2c, m->c2c_target, 0, 0 };
    for (uint32_t i = 0; i < 16; i++)
        k[6] = k[6] * 31u + m->locations[i], k[7] = k[7] * 37u + m->locations[i];
    for (uint32_t i = 0; i < nseen && i < 32; i++)
        if (!memcmp(seen[i], k, sizeof k))
            return;
    if (nseen < 32)
        memcpy(seen[nseen], k, sizeof k);
    nseen++;
    rl_log(RL_LOG_INFO, "nvn",
           "multisample state: samples %u a2c %d dither %d raster %u modulation %u coverage to color %u target %u "
           "truncation %u locations %d grid %u",
           m->samples, m->a2c, m->dither, m->raster, m->modulation, m->c2c, m->c2c_target, truncation, m->locations_on,
           grid);
}

/**
 * Reads the bound multisample state through the driver's getters, once for each distinct state (the last
 * one read is kept with its bytes). Raster samples, truncation, modulation and coverage to color go to nvn_tir.
 * With the grid off the driver repeats the first n locations; with it on it copies all 16 slots to
 * SET_ANTI_ALIAS_SAMPLE_POSITIONS (SDK 22.2.8 sdk 0x69a210 to 0x69a268). As in NVK, consecutive groups of n
 * samples belong to consecutive pixels of the grid. Collapse a repeating grid to the single-pixel path.
 */
static int read_multisample(replay *r, ms_read *out)
{
    static uint8_t last[24];
    static ms_read last_read;
    static bool have;
    nvn_gfx *st = r->st;
    if (have && !memcmp(last, st->multisample, sizeof last)) {
        *out = last_read;
        return RL_OK;
    }
    if (NVN_OWNER("a multisample cache miss"))
        return RL_PENDING;
    static const char *const getters[] = {
        "nvnMultisampleStateGetSamples",
        "nvnMultisampleStateGetAlphaToCoverageEnable",
        "nvnMultisampleStateGetAlphaToCoverageDither",
        "nvnMultisampleStateGetRasterSamples",
        "nvnMultisampleStateGetCoverageModulationMode",
        "nvnMultisampleStateGetCoverageToColorEnable",
        "nvnMultisampleStateGetCoverageTruncationEnable",
        "nvnMultisampleStateGetSampleLocationsGridEnable",
        "nvnMultisampleStateGetSampleLocationsEnable",
    };
    /* whether the driver has each getter: older NVN1 drivers have no coverage truncation, so their states have none */
    static int8_t present[sizeof getters / sizeof getters[0]];
    uint64_t v[sizeof getters / sizeof getters[0]];
    for (uint32_t i = 0; i < sizeof getters / sizeof getters[0]; i++) {
        v[i] = 0;
        if (i >= 3 && !present[i]) {
            uint64_t a = 0;
            int rc = nvn_driver_lookup(r->c, r->mem, getters[i], &a);
            if (rc != RL_OK)
                return rc;
            present[i] = a ? 1 : -1;
        }
        if (present[i] < 0)
            continue;
        int rc = nvn_vk_getter(r, getters[i], st->multisample, 24, NULL, 0, 0, NULL, &v[i]);
        if (rc != RL_OK)
            return rc;
    }
    out->raster = (uint32_t)v[3] & 0x1f;
    out->modulation = (uint32_t)v[4] & 3;
    out->c2c = (uint32_t)v[5] & 0xff;
    out->c2c_target = 0;
    if (out->c2c) {
        uint64_t t = 0;
        int rc = nvn_vk_getter(r, "nvnMultisampleStateGetCoverageToColorOutput", st->multisample, 24, NULL, 0, 0, NULL,
                               &t);
        if (rc != RL_OK)
            return rc;
        out->c2c_target = (uint32_t)t & 7;
    }
    memset(out->locations, 0, sizeof out->locations);
    out->locations_on = (v[8] & 0xff) != 0;
    /* The packed locations are already in the BindMultisampleState snapshot. Some SDKs have no getter. */
    if (out->locations_on)
        memcpy(out->locations, st->multisample + NVN_SAMPLE_LOCATIONS_OFFSET, sizeof out->locations);
    out->samples = (uint32_t)v[0] > 1 ? (uint32_t)v[0] : 1;
    uint32_t n = out->raster > out->samples ? out->raster : out->samples;
    out->grid = (v[7] & 0xff) && out->locations_on && n > 1 && !nvn_ms_grid_is_plain(out->locations, n);
    out->a2c = (v[1] & 0xff) != 0;
    out->dither = (v[2] & 0xff) != 0;
    log_multisample(out, (uint32_t)v[6] & 0xff, (uint32_t)v[7] & 0xff);
    out->truncation = ((uint32_t)v[6] & 0xff) != 0;
    memcpy(last, st->multisample, sizeof last);
    last_read = *out;
    have = true;
    return RL_OK;
}

/**
 * @brief NVN's target independent rasterization and coverage to color, as the driver's BindMultisampleState programs
 * them (SDK 22.2.8 sdk 0x69a370 to 0x69a440; clc797.h): with raster samples above the state's samples it sets
 * SET_ANTI_ALIAS_RASTER to the raster samples' mode, SET_TIR on and SET_TIR_CONTROL to reduce coverage with alpha to
 * coverage and the Z pass count on raster samples (affinity map reduction, or the truncating reduction), and
 * SET_TIR_MODULATION to the modulation mode (0 none, 1 RGB, 2 alpha, 3 RGBA); SET_COVERAGE_TO_COLOR takes the enable
 * and the target. The NV extensions give the same hardware states (VK_NV_framebuffer_mixed_samples, whose
 * reduction is that merge, VK_NV_coverage_reduction_mode for the truncation, and VK_NV_fragment_coverage_to_color),
 * so only NVIDIA hosts with them take these. A bound modulation table (nvnCommandBufferBindCoverageModulationTable)
 * gives the first raster / color samples entries, each as the driver stores it (clamped, times 16 plus a half,
 * truncated; measured on the RTX 3090: entry k is the factor of k covered samples); truncation turns modulation off.
 */
static int nvn_tir(replay *r, const ms_read *m, pipe_key *k, uint32_t *raster)
{
    *raster = 0;
    if (m->raster > m->samples) {
        if (!g.mixed_samples)
            return nvn_vk_stop(r, "%u raster samples over %u color samples on a host without NVIDIA's mixed samples",
                               m->raster, m->samples);
        if (m->raster != 2 && m->raster != 4 && m->raster != 8 && m->raster != 16)
            return nvn_vk_stop(r, "%u raster samples", m->raster);
        *raster = m->raster;
        k->raster_samples = m->raster;
        if (m->truncation) {
            if (!g.coverage_reduction)
                return nvn_vk_stop(r, "coverage truncation on a host without NVIDIA's coverage reduction mode");
            k->coverage_truncate = 1;
        } else {
            k->coverage_modulation = m->modulation;
            if (m->modulation && r->st->modulation_table) {
                k->modulation_count = m->raster / m->samples;
                for (uint32_t i = 0; i < 16; i++) {
                    float v = r->st->modulation_values[i];
                    v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
                    k->modulation_table[i] = (uint8_t)(uint32_t)(v * 16.0f + 0.5f);
                }
            }
        }
    }
    if (m->c2c) {
        if (!g.coverage_to_color)
            return nvn_vk_stop(r, "coverage to color on a host without NVIDIA's coverage to color");
        k->coverage_to_color = 1u | m->c2c_target << 1;
    }
    return RL_OK;
}

/**
 * @brief Checks the targets of a draw with raster samples: every color target of the state's samples, a depth or
 * stencil target (when bound) of the raster samples, as NVIDIA's mixed samples need.
 */
static int tir_targets(replay *r, uint32_t samples, uint32_t raster)
{
    nvn_gfx *st = r->st;
    for (uint32_t i = 0; i < st->ncolor; i++)
        if (st->color[i].v && (uint32_t)nvn_vk_sample_bits(&st->color[i].v->d) != samples)
            return nvn_vk_stop(r, "raster samples %u with a color target of %u samples, not %u", raster,
                               st->color[i].v->d.samples, samples);
    if (st->depth.v && (uint32_t)nvn_vk_sample_bits(&st->depth.v->d) != raster)
        return nvn_vk_stop(r, "raster samples %u with a depth target of %u samples", raster, st->depth.v->d.samples);
    return RL_OK;
}

int nvn_draw_fixed_key(replay *r, nvn_pipe_key *k)
{
    memset(k, 0, sizeof *k);
    return nvn_draw_fixed_state(r, k);
}

/* The input topology need not describe the last stage. Native geometry programs do not carry an output
 * topology record; if the width cannot be represented, do not assume that they only emit triangles. */
static bool may_draw_lines(const nvn_gfx *st, const pipe_key *k)
{
    return k->polygon == VK_POLYGON_MODE_LINE || st->code[2] || k->mesh_mode == 1 ||
           k->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST || k->topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
           k->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY ||
           k->topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
}

static bool line_width_supported(float width)
{
    return width == 1.0f || (g.wide_lines && width > 0 && width >= g.line_min && width <= g.line_max &&
                            (g.line_step == 0 || fmodf(width - g.line_min, g.line_step) == 0));
}

typedef struct draw_modes {
    uint32_t origin;
    bool negative_one_to_one;
} draw_modes;

static draw_modes draw_modes_current(void)
{
    return (draw_modes){ .origin = nvn_device_origin_mode(), .negative_one_to_one = nvn_device_depth_mode() == 0 };
}

static int draw_fixed_state(replay *r, pipe_key *k, draw_modes modes)
{
    nvn_gfx *st = r->st;
    int rc;
    NVN_S1_ADD(fixed);
    k->negative_one_to_one = modes.negative_one_to_one;
    k->ncolor = st->ncolor;
    for (uint32_t i = 0; i < st->ncolor; i++) {
        k->color[i] = st->color[i].v ? st->color[i].format : VK_FORMAT_UNDEFINED;
        if ((rc = blend_of(r, i, &k->blend[i])) != RL_OK)
            return rc;
    }
    if (st->depth.v) {
        VkImageAspectFlags ds_aspects = nvn_vk_guest_aspect(st->depth.v);
        k->depth = ds_aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? st->depth.v->format : VK_FORMAT_UNDEFINED;
        k->stencil = ds_aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? st->depth.v->format : VK_FORMAT_UNDEFINED;
    }
    k->cull = VK_CULL_MODE_NONE;
    k->front = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    k->polygon = VK_POLYGON_MODE_FILL;
    if (st->have_polygon) {
        uint64_t cull, front, mode, bias;
        rl_gen pg = st->gen_polygon;
        if ((rc = sgetter(r, &st->dec.poly[0], pg, "nvnPolygonStateGetCullFace", st->polygon, 4, NULL, 0, 0, NULL,
                          &cull)) != RL_OK ||
            (rc = sgetter(r, &st->dec.poly[1], pg, "nvnPolygonStateGetFrontFace", st->polygon, 4, NULL, 0, 0, NULL,
                          &front)) != RL_OK ||
            (rc = sgetter(r, &st->dec.poly[2], pg, "nvnPolygonStateGetPolygonMode", st->polygon, 4, NULL, 0, 0, NULL,
                          &mode)) != RL_OK ||
            (rc = sgetter(r, &st->dec.poly[3], pg, "nvnPolygonStateGetPolygonOffsetEnables", st->polygon, 4, NULL, 0,
                          0, NULL, &bias)) != RL_OK)
            return rc;
        if ((uint32_t)mode > 2)
            return nvn_vk_stop(r, "polygon mode %u", (uint32_t)mode);
        k->cull = (uint32_t)cull & 3;
        bool ccw = ((uint32_t)front & 1) != (modes.origin != NVN_ORIGIN_UPPER_LEFT);
        k->front = ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        k->polygon = (uint32_t)mode == 0 ? VK_POLYGON_MODE_POINT
                     : (uint32_t)mode == 1 ? VK_POLYGON_MODE_LINE
                                           : VK_POLYGON_MODE_FILL;
        uint32_t want = k->polygon == VK_POLYGON_MODE_POINT ? 1u : k->polygon == VK_POLYGON_MODE_LINE ? 2u : 4u;
        k->bias_enable = ((uint32_t)bias & want) != 0;
    }
    k->depth_func = VK_COMPARE_OP_LESS;
    if (st->have_depth_stencil) {
        uint64_t test, write, func, stencil;
        const uint8_t *ds = st->depth_stencil;
        rl_gen dg = st->gen_depth_stencil;
        if ((rc = sgetter(r, &st->dec.depth[0], dg, "nvnDepthStencilStateGetDepthTestEnable", ds, 8, NULL, 0, 0, NULL,
                          &test)) != RL_OK ||
            (rc = sgetter(r, &st->dec.depth[1], dg, "nvnDepthStencilStateGetDepthWriteEnable", ds, 8, NULL, 0, 0, NULL,
                          &write)) != RL_OK ||
            (rc = sgetter(r, &st->dec.depth[2], dg, "nvnDepthStencilStateGetDepthFunc", ds, 8, NULL, 0, 0, NULL,
                          &func)) != RL_OK ||
            (rc = sgetter(r, &st->dec.depth[3], dg, "nvnDepthStencilStateGetStencilTestEnable", ds, 8, NULL, 0, 0,
                          NULL, &stencil)) != RL_OK)
            return rc;
        if ((uint32_t)func < 1 || (uint32_t)func > 8)
            return nvn_vk_stop(r, "depth function %u", (uint32_t)func);
        k->depth_test = (test & 0xff) != 0;
        k->depth_write = (write & 0xff) != 0;
        k->depth_func = (uint32_t)func - 1;
        k->stencil_test = (stencil & 0xff) != 0;
        if (k->stencil_test &&
            ((rc = stencil_ops(r, 1, &k->front_ops)) != RL_OK || (rc = stencil_ops(r, 2, &k->back_ops)) != RL_OK))
            return rc;
    }
    uint32_t state_samples = 1;
    bool a2c_on = false, a2c_dither = false;
    k->has_locations = 0;
    k->raster_samples = k->coverage_modulation = k->coverage_to_color = 0;
    k->coverage_truncate = k->modulation_count = 0;
    memset(k->modulation_table, 0, sizeof k->modulation_table);
    uint32_t raster = 0;
    if (st->have_multisample) {
        ms_read m;
        if ((rc = read_multisample(r, &m)) != RL_OK)
            return rc;
        a2c_on = m.a2c;
        a2c_dither = m.dither;
        state_samples = m.samples;
        k->has_locations = m.grid ? 2u : m.locations_on;
        memcpy(k->locations, m.locations, sizeof k->locations);
        if ((rc = nvn_tir(r, &m, k, &raster)) != RL_OK)
            return rc;
    }
    uint32_t drawn;
    if (raster) {
        if ((rc = tir_targets(r, state_samples, raster)) != RL_OK)
            return rc;
        drawn = state_samples;
    } else if (!nvn_vk_target_samples(st, &drawn))
        return nvn_vk_stop(r, "render targets of different sample counts are bound together");
    if (!drawn)
        drawn = state_samples;
    else if (state_samples != drawn)
        return nvn_vk_stop(r, "a multisample state of %u samples draws into render targets of %u", state_samples,
                           drawn);
    k->samples = drawn > 1 ? drawn : 0;
    uint32_t positions = nvn_pipe_raster_samples(k);
    if (positions == 1 && k->has_locations && k->locations[0] == 0x88)
        k->has_locations = 0;
    if (!k->has_locations && positions > 1 && !g.standard_samples)
        return nvn_vk_stop(r, "a draw of %u samples on a host device without the standard sample positions", positions);
    if (k->has_locations && !(g.sample_locations && (g.sample_location_counts & positions)))
        return nvn_vk_stop(r, "programmable sample locations at %u samples on a host device that cannot place them",
                           positions);
    if (k->has_locations == 2 && !(g.sample_grid_counts & positions))
        return nvn_vk_stop(r, "sample location grid at %u samples exceeds the host grid", positions);
    k->sample_shading = drawn > 1 && st->sample_shading == 1;
    if (k->sample_shading && !g.sample_shading)
        return nvn_vk_stop(r, "a program forced to shade per sample on a host device without sample rate shading");
    /*
     * The driver's BindMultisampleState sets SET_ANTI_ALIAS_ALPHA_CONTROL from the enable and the dither footprint
     * from the dither flag (PIXELS_2X2 with it, PIXELS_1X1 without; SDK 22.2.8, sdk 0x69a0f0). At one sample only the
     * dithered pattern is measured (the RTX 3090's Vulkan test, runtime/tools/a2c_gl): four levels over the 2x2
     * footprint. One sample without the dither has no measurement.
     */
    if (!nvn_pipe_a2c(k, a2c_on, a2c_dither))
        return nvn_vk_stop(r, "alpha to coverage at one sample without the dither, which is not measured");
    k->primitive_restart = st->primitive_restart;
    k->rasterizer_discard = st->rasterizer_discard;
    if (!k->rasterizer_discard && !line_width_supported(st->line_width) && may_draw_lines(st, k))
        return nvn_vk_stop(r, "line width %g is not representable on this host (wideLines %u, range %g..%g, step %g)",
                           st->line_width, (unsigned)g.wide_lines, g.line_min, g.line_max, g.line_step);

    k->sample_mask = st->sample_mask & ((1u << positions) - 1u);
    if (st->last_viewport && !g.multi_viewport)
        return nvn_vk_stop(r, "indexed viewports need multiViewport");
    k->viewport_swizzle = st->viewport_swizzle[0];
    k->last_viewport = st->last_viewport;
    for (uint32_t i = 1; i <= st->last_viewport; i++)
        k->extra_swizzles[i - 1] = (uint16_t)st->viewport_swizzle[i];
    k->provoking_last = st->provoking_last;
    if (k->provoking_last && !g.provoking_last) {
        k->provoking_last = 0;
        if (!g.provoking_warned) {
            if (NVN_OWNER("a provoking vertex warning"))
                return RL_PENDING;
            g.provoking_warned = true;
            rl_log(RL_LOG_WARN, "nvn", "the last vertex is the provoking vertex and the host device has no "
                   "VK_EXT_provoking_vertex with provokingVertexLast: the first vertex provokes");
        }
    }
    if (!nvn_depth_plan(k, st, g.depth_clamp, g.depth_bounds, g.depth_clip_enable, g.depth_zero_one))
        return nvn_vk_stop(r, "cannot preserve depth clamp %u and bounds %u on this host (format %u, depth write %u, "
                           "stencil %u, samples %u)", st->depth_clamp, st->depth_bounds, k->depth, k->depth_write,
                           k->stencil_test, k->samples);
    if ((rc = nvn_shading_rate_state(r, st, raster ? raster : drawn, &k->shading_rate)) != RL_OK)
        return rc;
    return nvn_subpixel_plan(r, k);
}

int nvn_draw_fixed_state(replay *r, pipe_key *k) { return draw_fixed_state(r, k, draw_modes_current()); }

/**
 * @brief The binding of attributes whose format is NVN_FORMAT_NONE (the
 * game disabled them while the program still reads them): a stride-0
 * buffer of (0, 0, 0, 1). The driver's nvnCommandBufferBindVertexAttribState
 * programs such an attribute as 0x3a400040, a constant (unfetched) single
 * 32-bit float, which reads as x = 0 with the missing components filled
 * as (0, 0, 1).
 */
#define DEFAULT_BINDING (NVN_VERTEX_BUFFERS - 1u)

void nvn_vertex_attribs_bound(uint32_t *state, uint32_t *constant, uint32_t n)
{
    uint32_t written = n >= 32 ? ~0u : (1u << n) - 1u;
    *state = written;
    *constant = ~written;
}

uint32_t nvn_vertex_attrib_source(uint32_t state, uint32_t constant, uint32_t i)
{
    if (i >= 32)
        return NVN_ATTRIB_UNKNOWN;
    if (state & (1u << i))
        return NVN_ATTRIB_BOUND;
    return constant & (1u << i) ? NVN_ATTRIB_CONSTANT : NVN_ATTRIB_UNKNOWN;
}

void nvn_vertex_streams_bound(uint32_t *state, uint32_t n) { *state |= n >= 32 ? ~0u : (1u << n) - 1u; }

bool nvn_vertex_stream_known(uint32_t state, uint32_t s) { return s < 32 && (state & (1u << s)); }

uint32_t nvn_vertex_stream_bytes(uint64_t addr, bool mapped)
{
    if (!addr)
        return NVN_STREAM_UNBOUND;
    return mapped ? NVN_STREAM_POOL : NVN_STREAM_ZEROS;
}

/** @brief Fills the vertex input of k for the attributes vs reads. */
static int vertex_state(replay *r, const module *vs, pipe_key *k, fixed_push *fp)
{
    fp->scaled_unsigned = fp->scaled_signed = 0;
    nvn_gfx *st = r->st;
    uint32_t streams = 0;
    bool real15 = false, def = false;
    uint32_t int_streams = 0, divisors[NVN_VERTEX_BUFFERS] = { 0 };
    int rc;
    for (uint32_t i = 0; i < NVN_VERTEX_ATTRIBS && i < 32; i++) {
        if (!(vs->inputs & (1u << i)))
            continue;
        uint32_t source = nvn_vertex_attrib_source(st->attrib_state, st->attrib_constant, i);
        if (source == NVN_ATTRIB_UNKNOWN)
            return nvn_vk_stop(r, "the vertex program reads attribute %u, which no bind on this queue wrote (%u bound)",
                               i, st->nattribs);
        uint32_t fo[2] = { 0, 0 };
        uint64_t stream = 0;
        if (source == NVN_ATTRIB_BOUND &&
            ((rc = sgetter(r, &st->dec.afmt[i], st->gen_attribs[i], "nvnVertexAttribStateGetFormat", st->attribs[i], 4,
                           NULL, 0, 2, fo, NULL)) != RL_OK ||
             (rc = sgetter(r, &st->dec.astream[i], st->gen_attribs[i], "nvnVertexAttribStateGetStreamIndex",
                           st->attribs[i], 4, NULL, 0, 0, NULL, &stream)) != RL_OK))
            return rc;
        if (fo[0] == 0) {
            def = true;
            if (!(streams & (1u << DEFAULT_BINDING)))
                k->bind[k->nbind++] = (nvn_vertex_binding){ DEFAULT_BINDING, 0,
                                                                         VK_VERTEX_INPUT_RATE_VERTEX };
            streams |= 1u << DEFAULT_BINDING;
            k->attr[k->nattr++] = (VkVertexInputAttributeDescription){ i, DEFAULT_BINDING,
                                                                       VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
            continue;
        }
        VkFormat f = vertex_format(fo[0]);
        if (f == VK_FORMAT_UNDEFINED)
            return nvn_vk_stop(r, "vertex attribute %u has format %u, which the float input cannot take", i, fo[0]);
        if ((uint32_t)stream >= NVN_VERTEX_BUFFERS || !nvn_vertex_stream_known(st->stream_state, (uint32_t)stream))
            return nvn_vk_stop(r, "vertex attribute %u reads stream %u, which no bind on this queue wrote (%u bound)", i,
                               (uint32_t)stream, st->nstreams);
        uint32_t s = (uint32_t)stream;
        if (!((streams | int_streams) & (1u << s)) || (def && s == DEFAULT_BINDING)) {
            uint64_t div;
            rc = sgetter(r, &st->dec.div[s], st->gen_streams[s], "nvnVertexStreamStateGetDivisor", st->streams[s], 8,
                         NULL, 0, 0, NULL, &div);
            if (rc != RL_OK)
                return rc;
            divisors[s] = (uint32_t)div;
        }
        bool sign = false;
        VkFormat sf = integer_format(f) && divisors[s] <= 1 ? scaled_format(f, &sign) : VK_FORMAT_UNDEFINED;
        if (sf != VK_FORMAT_UNDEFINED) {
            if (sign)
                fp->scaled_signed |= 1u << i;
            else
                fp->scaled_unsigned |= 1u << i;
            if ((uint32_t)stream == DEFAULT_BINDING)
                real15 = true;
            k->attr[k->nattr++] = (VkVertexInputAttributeDescription){ i, (uint32_t)stream, sf, fo[1] };
            streams |= 1u << stream;
            continue;
        }
        if (integer_format(f)) {
            uint32_t b = NVN_VERTEX_BUFFERS + k->nint;
            k->ints[k->nint].stream = (uint32_t)stream;
            k->ints[k->nint].offset = fo[1];
            k->ints[k->nint++].format = f;
            k->bind[k->nbind++] = (nvn_vertex_binding){ b, 16, VK_VERTEX_INPUT_RATE_VERTEX };
            k->ints[k->nint - 1].per_instance = k->nbind - 1;
            k->attr[k->nattr++] = (VkVertexInputAttributeDescription){ i, b, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
            int_streams |= 1u << stream;
            continue;
        }
        if ((uint32_t)stream == DEFAULT_BINDING)
            real15 = true;
        k->attr[k->nattr++] = (VkVertexInputAttributeDescription){ i, (uint32_t)stream, f, fo[1] };
        streams |= 1u << stream;
    }
    if (def && real15)
        return nvn_vk_stop(r, "a disabled vertex attribute and stream %u in one draw", DEFAULT_BINDING);
    if (def)
        streams &= ~(1u << DEFAULT_BINDING);
    for (uint32_t s = 0; s < NVN_VERTEX_BUFFERS; s++) {
        if (!((streams | int_streams) & (1u << s)))
            continue;
        uint64_t stride = 0;
        uint32_t div = divisors[s];
        if ((rc = sgetter(r, &st->dec.stride[s], st->gen_streams[s], "nvnVertexStreamStateGetStride", st->streams[s], 8,
                          NULL, 0, 0, NULL, &stride)) != RL_OK)
            return rc;
        for (uint32_t j = 0; j < k->nint; j++)
            if (k->ints[j].stream == s) {
                k->ints[j].stride = (uint32_t)stride;
                uint32_t bi = k->ints[j].per_instance;
                k->ints[j].per_instance = (uint32_t)div;
                if (div)
                    k->bind[bi].divisor = 1;
            }
        if (streams & (1u << s))
            k->bind[k->nbind++] = (nvn_vertex_binding){
                s, (uint32_t)stride, div
            };
    }
    return RL_OK;
}

/** @brief A uniform buffer descriptor for n bytes at src (host bytes) in the arena, padded to a whole bank. */
static int bank_of(replay *r, const void *src, uint64_t n, VkDescriptorBufferInfo *bi)
{
    static const uint8_t none[1];
    uint64_t off;
    if (!src) {
        src = none;
        n = 0;
    }
    if (n > UBO_BYTES)
        n = UBO_BYTES;
    if (!nvn_vk_upload_bank(r, src, n, UBO_BYTES, 256, &off))
        return nvn_vk_stop(r, "the upload arena is full");
    *bi = (VkDescriptorBufferInfo){ nvn_vk_arena_buf(), off, UBO_BYTES };
    return RL_OK;
}

/**
 * @brief The last bank a call site uploaded in the batch being recorded, with its bytes: the same bytes again in the
 * same batch bind the same arena offset after one compare (no hash, no arena lookup). Banks over 4 KiB are not kept.
 */
typedef struct bank_memo {
    uint64_t flushes, n;
    VkDescriptorBufferInfo bi;
    uint8_t bytes[4096];
} bank_memo;

static bool bank_fast(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_BANK_FAST", &on, &is_ab) > 0;
}

/** @brief bank_of through memo m: a hit when this batch's last bank of m had the same n bytes. */
static int bank_of_memo(replay *r, const void *src, uint64_t n, VkDescriptorBufferInfo *bi, bank_memo *m)
{
    if (!src || n > sizeof m->bytes || !bank_fast())
        return bank_of(r, src, n, bi);
    if (m->flushes == g.memo_gen && m->n == n && !memcmp(m->bytes, src, n)) {
        *bi = m->bi;
        return RL_OK;
    }
    int rc = bank_of(r, src, n, bi);
    if (rc == RL_OK) {
        memcpy(m->bytes, src, n);
        m->n = n;
        m->bi = *bi;
        m->flushes = g.memo_gen;
    }
    return rc;
}

/**
 * @brief Each graphics stage's c[0] upload in the batch being recorded, kept by what
 * nvn_graphics_table makes it from (the stage's storage slots, the base instance, the first task). A draw whose
 * inputs are the same binds that upload again instead of building 4 KiB, hashing it and comparing it with the arena.
 */
typedef struct c0_last {
    uint64_t flushes;
    VkDescriptorBufferInfo bi;
    struct {
        uint64_t addr, size;
    } slots[NVN_STORAGE_SLOTS];
    uint32_t inst_base, first_task;
} c0_last;

static c0_last *c0_last_of(uint32_t s)
{
    static _Thread_local c0_last last[NVN_STAGES];
    return s < NVN_STAGES && s != NVN_STAGE_COMPUTE ? &last[s] : NULL;
}

/**
 * @brief Bytes of c[0] of stage s that nvn_graphics_table and the first task can make nonzero:
 * only these are uploaded (the upload pads the bank with zeros as before), so the hash and copy read 1.5 KiB, not 4.
 */
static uint32_t c0_used(uint32_t s)
{
    static const uint32_t first[NVN_STAGES] = { 0x11, 0x51, 0x41, 0x21, 0x31, 0, 0x67, 0x77 };
    uint32_t n = s < NVN_STAGES && first[s] ? 16 * (first[s] + NVN_STORAGE_SLOTS) : 0;
    if (s == 0 && n < NVN_C0_BASE_INSTANCE + 4)
        n = NVN_C0_BASE_INSTANCE + 4;
    if (s >= NVN_STAGE_TASK && n < MESH_FIRST_TASK_OFFSET + 4)
        n = MESH_FIRST_TASK_OFFSET + 4;
    n = (n + 15) & ~15u;
    return n > NVN_GFX_C0_BYTES ? NVN_GFX_C0_BYTES : n;
}

static bool c0_inputs_equal(const c0_last *cl, const nvn_gfx *st, uint32_t s, uint32_t first_task)
{
    return (s != 0 || cl->inst_base == st->inst_base) && (s < NVN_STAGE_TASK || cl->first_task == first_task) &&
           !memcmp(cl->slots, st->gstorage[s], sizeof cl->slots);
}

static void c0_keep(c0_last *cl, const nvn_gfx *st, uint32_t s, uint32_t first_task, const VkDescriptorBufferInfo *bi)
{
    cl->flushes = g.memo_gen;
    cl->bi = *bi;
    memcpy(cl->slots, st->gstorage[s], sizeof cl->slots);
    cl->inst_base = st->inst_base;
    cl->first_task = first_task;
}

static const void *user_bank(replay *r, uint32_t s, uint32_t b, uint64_t addr, uint64_t size);

/** @brief Driver bank c[1] binds: from the pool's own buffer, or from a copy of the bytes (bank_of), since the start. */
static uint64_t c1_direct, c1_copied;

void nvn_draw_c1_counts(uint64_t *direct, uint64_t *copied)
{
    *direct = c1_direct;
    *copied = c1_copied;
}

/** @brief RELIFT_NVN_C1_DIRECT=0 copies driver bank c[1] on the CPU after its writers finished (the path before). */
static bool c1_direct_on(void)
{
    static _Thread_local int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_C1_DIRECT");
        on = !(e && *e == '0');
    }
    return on;
}

/**
 * @brief The descriptor of driver bank c[1] of a stage (the program's compiler constants, k): the pool's own buffer
 * when the bytes lie in imported guest memory at an offset the device can bind, so the GPU reads them in stream order
 * after whatever the batch wrote before, as the console's GPU does, and the CPU waits for nothing; else the bytes are
 * read now, after every batch that may write them finished, and copied (bank_of).
 */
static bool bank_direct_ok(uint64_t size)
{
    return size >= UBO_BYTES || (size && g.uniform_range_align && size % g.uniform_range_align == 0);
}

int nvn_draw_c1_bank(replay *r, const nvn_consts *k, VkDescriptorBufferInfo *bi)
{
    void *pool;
    uint64_t off;
    if (k->addr && bank_direct_ok(k->size) && c1_direct_on() && nvn_guest_buffer(k->addr, k->size, &pool, &off) &&
        off % g.uniform_align == 0) {
        *bi = (VkDescriptorBufferInfo){ (VkBuffer)pool, off, k->size > UBO_BYTES ? UBO_BYTES : k->size };
        nvn_stat_add(&c1_direct, 1);
        return RL_OK;
    }
    nvn_stat_add(&c1_copied, 1);
    if (k->addr && !nvn_vk_reading_guest(k->addr, k->size))
        return nvn_vk_stop(r, "the host device failed a submit");
    uint64_t n = k->size > UBO_BYTES ? UBO_BYTES : k->size;
    const uint8_t *src = k->addr ? nvn_rd("c1 bank copy", r->mem, k->addr, n) : NULL;
    if (k->addr && !src)
        return RL_PENDING;
    return bank_of(r, src, k->addr ? k->size : 0, bi);
}

/**
 * @brief The uniform buffer descriptor for user bank b of stage s at GPU address addr (size bytes): the pool's own
 * buffer when the bytes lie in imported guest memory, so the draw reads them when it executes, after the GPU
 * writes that precede it in the batch, as the hardware reads a bound buffer; else a copy of the bytes (bank_of).
 */
static int nvn_ubo_bind(replay *r, uint32_t s, uint32_t b, uint64_t addr, uint64_t size, const char *key,
                        VkDescriptorBufferInfo *bi)
{
    void *pool;
    uint64_t off;
    if (key && addr && size && rl_prog_const_wants(key, b + 3)) {
        if (NVN_OWNER("patched program constants"))
            return RL_PENDING;
        static _Thread_local uint8_t patched[UBO_BYTES];
        uint64_t n = size > UBO_BYTES ? UBO_BYTES : size;
        const void *src = user_bank(r, s, b, addr, size);
        if (!src)
            return nvn_vk_stop(r, "the host device failed a submit");
        memcpy(patched, src, (size_t)n);
        rl_prog_const_apply(key, b + 3, patched, (size_t)n);
        return bank_of(r, patched, n, bi);
    }
    if (addr && bank_direct_ok(size) && !(r->st->ubo_patched[s] & 1u << b) && nvn_guest_buffer(nvn_gpu_guest(addr), size, &pool, &off) &&
        off % 256 == 0) {
        *bi = (VkDescriptorBufferInfo){ (VkBuffer)pool, off, size > UBO_BYTES ? UBO_BYTES : size };
        return RL_OK;
    }
    const void *src = user_bank(r, s, b, addr, size);
    if (addr && !src)
        return nvn_vk_stop(r, "the host device failed a submit");
    return bank_of(r, src, addr ? size : 0, bi);
}

/** @brief Words of the bound-size table (driver set binding 3): one per user bank, the translator's BANK_SIZES_BANKS. */
#define BANK_SIZE_WORDS 24u

/**
 * @brief The driver set's bound sizes of stage s's user banks: the bytes the guest bound to each, at most the 64 KiB
 * a bank is, 0 for one nothing is bound to. The translator zeroes a program's read past this size, as the hardware
 * does; the host binds exactly this range, and a read beyond it is undefined there. The push bank is padded with
 * zeros (bank_of), so it is whole.
 */
static void bank_sizes(const nvn_gfx *st, uint32_t s, uint32_t w[BANK_SIZE_WORDS])
{
    memset(w, 0, BANK_SIZE_WORDS * sizeof *w);
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        uint64_t n = st->ubo[s][b].addr ? st->ubo[s][b].size : 0;
        w[b] = (uint32_t)(n > UBO_BYTES ? UBO_BYTES : n);
    }
    w[PUSH_BINDING] = UBO_BYTES;
}

/** @brief The descriptor of the bound-size table w: a small upload, the same again in a batch bound once (memo m). */
static int bank_sizes_bind(replay *r, const uint32_t w[BANK_SIZE_WORDS], VkDescriptorBufferInfo *bi, bank_memo *m)
{
    uint64_t off;
    if (m->flushes == g.memo_gen && m->n == sizeof(uint32_t) * BANK_SIZE_WORDS && !memcmp(m->bytes, w, m->n)) {
        *bi = m->bi;
        return RL_OK;
    }
    if (!nvn_vk_upload_bank(r, w, sizeof(uint32_t) * BANK_SIZE_WORDS, sizeof(uint32_t) * BANK_SIZE_WORDS, 256, &off))
        return nvn_vk_stop(r, "the upload arena is full");
    *bi = (VkDescriptorBufferInfo){ g.arena.buf, off, sizeof(uint32_t) * BANK_SIZE_WORDS };
    memcpy(m->bytes, w, sizeof(uint32_t) * BANK_SIZE_WORDS);
    m->n = sizeof(uint32_t) * BANK_SIZE_WORDS;
    m->bi = *bi;
    m->flushes = g.memo_gen;
    return RL_OK;
}

/**
 * @brief The driver bank c[0] of graphics stage s: each storage buffer slot k of the stage is 16 bytes
 * {GPU address, u32 size} at 16 * (first[s] + k), where first is the driver's per-stage table (sdk 0xbb0570,
 * read by nvnCommandBufferBindStorageBuffer, sdk 0x67be50: vertex 0x11, fragment 0x51, geometry 0x41, tessellation
 * control 0x21, tessellation evaluation 0x31, and on NVN2 task 0x67 and mesh 0x77); vertex programs read their slots at 0x110 and up. Every other word
 * is 0 (the layer does not know the driver's other c[0] fields yet).
 */
void nvn_graphics_table(const nvn_gfx *st, uint32_t s, uint8_t c0[NVN_GFX_C0_BYTES])
{
    static const uint32_t first[NVN_STAGES] = { 0x11, 0x51, 0x41, 0x21, 0x31, 0, 0x67, 0x77 };
    memset(c0, 0, NVN_GFX_C0_BYTES);
    for (uint32_t k = 0; k < NVN_STORAGE_SLOTS && s < NVN_STAGES && first[s]; k++) {
        uint32_t at = 16 * (first[s] + k), size = (uint32_t)st->gstorage[s][k].size;
        if (at + 16 > NVN_GFX_C0_BYTES)
            break;
        memcpy(c0 + at, &st->gstorage[s][k].addr, 8);
        memcpy(c0 + at + 8, &size, 4);
    }
    if (s == 0)
        memcpy(c0 + NVN_C0_BASE_INSTANCE, &st->inst_base, 4);
}

/** @brief The 16-byte buffer the slots a program never reaches are bound to, made at the first use. */
static bool blank_buffer(void)
{
    if (!d.blank && nvn_vk_range_worker())
        return nvn_vk_range_fail("the blank buffer is not made yet") == RL_OK;
    return d.blank || nvn_vk_gpu_buffer(&d.blank, &d.blank_mem, 16);
}

/** @brief Two descriptor sets found by their writes: the batch they were made in, the layouts, and every write. */
typedef struct set_entry {
    uint64_t flushes;
    VkDescriptorSetLayout layout[2];
    uint32_t n;
    nvn_buffer_write *key;
    uint32_t cap;
    VkDescriptorSet set[2];
} set_entry;

#define SET_CACHE 1024u
_Static_assert((USER_BINDINGS + DRIVER_BINDINGS + NVN_STORAGE_SLOTS) * NVN_STAGES <= NVN_DRAW_WRITES,
               "the recorder must fit every graphics buffer binding");
_Static_assert(sizeof(nvn_buffer_write) == 32, "the key must have no padding");

static set_entry set_cache[SET_CACHE];

/**
 * @brief A thread preparing replay ranges keeps its own set memo, of set_cache's size and indexing, valid for one range
 * (t_set_gen steps at each range it begins, as g.memo_gen does at a range start): the same draws hit and miss as in a
 * serial replay.
 */
static _Thread_local set_entry *t_sets;
static _Thread_local uint64_t t_set_gen;

void nvn_draw_range_begin(void) { t_set_gen++; }

bool nvn_draw_tracing(void) { return d.trace_on; }

/** @brief Constant set lookups, writes to set 0 and set 1, and new set pairs made, for the draw phase line (any
 * thread that prepares draws adds). */
static uint64_t set_stat[4];

/** @brief Descriptor sets allocated and descriptor writes made by draws and dispatches, since the start. */
static uint64_t sets_made, set_writes;

void nvn_draw_set_counts(uint64_t *made, uint64_t *writes)
{
    *made = sets_made;
    *writes = set_writes;
}

/**
 * @brief The writes double as the memo key and the recorder payload. Only the driver needs Vulkan write structs.
 */
static int constant_sets(replay *r, const VkDescriptorSetLayout *layouts_in, const nvn_buffer_write *key, uint32_t n,
                         VkDescriptorSet sets[3])
{
    /* The memo's index must not depend on where the range's uploads land: an arena write is hashed by the arena (real
     * or the range's window) and its offset from the range's start, so a range prepared elsewhere fills and evicts the
     * same entries as the same range replayed in place. */
    uint64_t h = 0xcbf29ce484222325ull ^ (uintptr_t)layouts_in[0] ^ ((uint64_t)(uintptr_t)layouts_in[1] << 7);
    VkBuffer arena = nvn_vk_arena_buf();
    uint64_t arena_base = nvn_vk_range_arena_base();
    for (uint32_t i = 0; i < n; i++) {
        const nvn_buffer_write *w = &key[i];
        uint64_t slot = w->binding | ((uint64_t)w->element << 32) | ((uint64_t)w->set << 48) | ((uint64_t)w->storage << 56);
        bool in_arena = w->info.buffer == arena;
        uint64_t buf = in_arena ? 0xa7e2a7e2a7e2a7e2ull : (uint64_t)(uintptr_t)w->info.buffer;
        uint64_t off = in_arena ? w->info.offset - arena_base : w->info.offset;
        h = (h ^ slot ^ buf) * 0x100000001b3ull;
        h = (h ^ off ^ (w->info.range << 17)) * 0x100000001b3ull;
        nvn_stat_add(&set_stat[1 + w->set], 1);
    }
    bool worker = nvn_vk_range_worker();
    if (worker && !t_sets && !(t_sets = calloc(SET_CACHE, sizeof *t_sets)))
        return nvn_vk_stop(r, "no memory for a range's set memo");
    uint64_t gen = worker ? t_set_gen : g.memo_gen;
    set_entry *e = &(worker ? t_sets : set_cache)[(h ^ h >> 29) % SET_CACHE];
    nvn_stat_add(&set_stat[0], 1);
    if (e->flushes == gen && e->n == n && e->layout[0] == layouts_in[0] && e->layout[1] == layouts_in[1] &&
        !memcmp(e->key, key, (size_t)n * sizeof key[0])) {
        sets[0] = e->set[0];
        sets[1] = e->set[1];
        return RL_OK;
    }
    nvn_stat_add(&set_stat[3], 1);
    /* The recorder allocates and writes the sets and the batch binds the virtual sets it gives, or, when the recorder
     * is not recording, the sets are made at once from its pools. */
    int vs = nvn_rec_sets(worker ? nvn_vk_range_slot() : d.slot, layouts_in, n, key, sets);
    if (vs == NVN_REC_SETS_FULL) {
        /* The pools are full: the batch goes, which frees the sets and the arena the writes point into, so the stage
         * runs again (never on a thread preparing a range, whose sets go to its segment). */
        if (!nvn_vk_flush(r))
            return nvn_vk_stop(r, "cannot allocate descriptor sets");
        return RL_OK;
    }
    if (vs == NVN_REC_SETS_FAILED)
        return nvn_vk_stop(r, "the command recorder could not allocate a draw's descriptor sets");
    nvn_stat_add(&sets_made, 2);
    nvn_stat_add(&set_writes, n);
    /* The entry's key keeps its room: a replaced entry is rewritten in place unless it needs more. */
    nvn_buffer_write *copy = e->key;
    uint32_t cap = e->cap;
    if (!copy || cap < n) {
        cap = n > 16 ? n : 16;
        copy = realloc(e->key, (size_t)cap * sizeof key[0]);
    }
    if (copy) {
        memcpy(copy, key, (size_t)n * sizeof key[0]);
        *e = (set_entry){ gen, { layouts_in[0], layouts_in[1] }, n, copy, cap, { sets[0], sets[1] } };
    } else {
        e->flushes = ~0ull;
    }
    return RL_OK;
}

int nvn_draw_test_sets(replay *r, const VkDescriptorSetLayout layouts[2], const nvn_buffer_write *key, uint32_t n,
                       VkDescriptorSet sets[3])
{
    return constant_sets(r, layouts, key, n, sets);
}

/** @brief Bytes bind_user_textures copied from user banks, for the draw phase line. */
static uint64_t ubo_copy_bytes, ubo_copies;

/** @brief Phases of a draw for RELIFT_NVN_DRAW_PHASES. */
enum { PH_MODULE, PH_TEX_SYNC, PH_TEX_BANK2, PH_TEX_SEPARATE, PH_TEX_USER, PH_TEXTURES, PH_LINK, PH_FIXED, PH_VERTEX_KEY, PH_PIPELINE, PH_MIRROR, PH_STREAMS, PH_BANKS, PH_STAGE, PH_RENDER, PH_RECORD, PH_N };
static const char *const ph_names[PH_N] = { "programs", "registered sync", "bank 2 textures", "separate", "user textures", "handle sources+spec", "link", "fixed state", "vertex key",
                                             "pipeline", "mirror sync", "vertex streams", "bank uploads", "descriptor sets", "writes+rendering", "vk record" };

/** @brief Draw phase counts (RELIFT_NVN_DRAW_PHASES): instructions per phase, and draws whose inputs equal the previous draw's. */
static struct {
    int on;
    uint64_t draws, insns[PH_N], l1d[PH_N], llc[PH_N], m[2];
    /** @brief Draws with the same programs, bank 2, constant bank bindings, vertex buffers, pipeline key, pipeline, sets. */
    uint64_t same_code, same_bank2, same_ubo, same_vb, same_key, same_pipe, same_sets, same_all_in;
    uint64_t code[5];
    uint8_t bank2[5][NVN_BANK2_BYTES];
    struct {
        uint64_t addr, size;
    } ubo[5][NVN_UBO_SLOTS], vb[NVN_VERTEX_BUFFERS];
    pipe_key key;
    VkPipeline pipe;
    VkDescriptorSet sets[3];
    uint64_t t;
    /** @brief Handle-source reads, and those whose words equal the last read of the same program record. */
    uint64_t hs_reads, hs_same, hs_last[1024];
    /** @brief Per stage and constant bank slot: draws whose binding equals the previous draw's. */
    uint64_t ubo_same[5][NVN_UBO_SLOTS], ubo_used[5][NVN_UBO_SLOTS];
} ph = { .on = -1 };

static bool ph_on(void)
{
    if (nvn_vk_range_worker())
        return false;
    if (__builtin_expect(ph.on < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_DRAW_PHASES");
        ph.on = !v || !*v || !strcmp(v, "0") ? 0 : !strcmp(v, "2") ? 2 : 1;
    }
    return ph.on;
}

/** @brief The frame attribution's segment of each draw phase (nvn_attr_mark: the time since the last mark). */
static const char *const ph_attr[PH_N] = { "draw: programs", "draw: registered sync", "draw: bank 2 textures",
                                           "draw: separate textures", "draw: user textures", "draw: handle sources+spec",
                                           "draw: link", "draw: fixed state", "draw: vertex key", "draw: pipeline",
                                           "draw: mirror sync", "draw: vertex streams", "draw: bank uploads",
                                           "draw: descriptor sets", "draw: writes+rendering", "draw: vk record" };

/** @brief A frame attribution mark (nvn_attr_mark) without a RELIFT_NVN_DRAW_PHASES phase. */
#define AMARK(segment)                                                                                                 \
    do {                                                                                                               \
        if (NVN_ATTR_ON())                                                                                             \
            nvn_attr_mark(segment);                                                                                    \
    } while (0)

static void ph_mark(uint32_t p)
{
    if (nvn_vk_range_worker())
        return;
    if (NVN_ATTR_ON())
        nvn_attr_mark(ph_attr[p]);
    if (ph.on <= 0)
        return;
    uint64_t now = nvn_vk_thread_insns(), m[2];
    nvn_vk_thread_misses(m);
    ph.insns[p] += now - ph.t;
    ph.l1d[p] += m[0] - ph.m[0];
    ph.llc[p] += m[1] - ph.m[1];
    ph.t = now;
    ph.m[0] = m[0];
    ph.m[1] = m[1];
}

/** @brief Compares a draw's inputs with the previous draw's and keeps them. */
static void ph_inputs(const nvn_gfx *st, const pipe_key *k, VkPipeline p, const VkDescriptorSet *sets)
{
    if (nvn_vk_range_worker())
        return;
    ph.draws++;
    bool code = !memcmp(ph.code, st->code, sizeof ph.code);
    bool b2 = !memcmp(ph.bank2, st->bank2, sizeof ph.bank2);
    bool ubo = true, vb = true;
    for (uint32_t s = 0; s < 5; s++)
        for (uint32_t i = 0; i < NVN_UBO_SLOTS; i++) {
            bool same = ph.ubo[s][i].addr == st->ubo[s][i].addr && ph.ubo[s][i].size == st->ubo[s][i].size;
            ubo &= same;
            ph.ubo_used[s][i] += st->ubo[s][i].addr != 0;
            ph.ubo_same[s][i] += same && st->ubo[s][i].addr;
            ph.ubo[s][i].addr = st->ubo[s][i].addr;
            ph.ubo[s][i].size = st->ubo[s][i].size;
        }
    for (uint32_t i = 0; i < NVN_VERTEX_BUFFERS; i++) {
        vb &= ph.vb[i].addr == st->vb[i].addr && ph.vb[i].size == st->vb[i].size;
        ph.vb[i].addr = st->vb[i].addr;
        ph.vb[i].size = st->vb[i].size;
    }
    bool key = !memcmp(&ph.key, k, sizeof *k), pipe = ph.pipe == p, ss = !memcmp(ph.sets, sets, sizeof ph.sets);
    ph.same_code += code;
    ph.same_bank2 += b2;
    ph.same_ubo += ubo;
    ph.same_vb += vb;
    ph.same_key += key;
    ph.same_pipe += pipe;
    ph.same_sets += ss;
    ph.same_all_in += code && b2 && ubo && vb;
    memcpy(ph.code, st->code, sizeof ph.code);
    memcpy(ph.bank2, st->bank2, sizeof ph.bank2);
    ph.key = *k;
    ph.pipe = p;
    memcpy(ph.sets, sets, sizeof ph.sets);
}

/** @brief Phases of a dispatch for RELIFT_NVN_DRAW_PHASES: instructions, L1D and LLC misses, and dispatches. */
enum { CPH_TABLE, CPH_BUFFERS, CPH_TEXTURES, CPH_PIPELINE, CPH_STAGE, CPH_WRITES, CPH_RECORD, CPH_N };
static const char *const cph_names[CPH_N] = { "table", "buffers", "textures", "pipeline", "stage (sets, bases, uploads)",
                                               "writes", "record" };
static struct {
    uint64_t n, insns[CPH_N], l1d[CPH_N], llc[CPH_N], t, m[2];
    int64_t ns[CPH_N], t_ns;
} cph;

static void cph_start(void)
{
    if (ph_on()) {
        cph.t = nvn_vk_thread_insns();
        nvn_vk_thread_misses(cph.m);
    }
}

static const char *const cph_attr[CPH_N] = { "dispatch: table", "dispatch: buffers", "dispatch: textures",
                                             "dispatch: pipeline", "dispatch: stage", "dispatch: writes", "dispatch: record" };

static void cph_mark(uint32_t p)
{
    if (NVN_ATTR_ON())
        nvn_attr_mark(cph_attr[p]);
    if (!ph_on())
        return;
    uint64_t now = nvn_vk_thread_insns(), m[2];
    nvn_vk_thread_misses(m);
    cph.insns[p] += now - cph.t;
    cph.l1d[p] += m[0] - cph.m[0];
    cph.llc[p] += m[1] - cph.m[1];
    cph.t = now;
    cph.m[0] = m[0];
    cph.m[1] = m[1];
}

/** @brief Logs the dispatch phases since the last line. */
static void cph_report(void)
{
    if (!cph.n)
        return;
    char line[600];
    int n = 0;
    for (uint32_t p = 0; p < CPH_N; p++)
        n += snprintf(line + n, sizeof line - (size_t)n, " %s %.0f/%.0f/%.1f;", cph_names[p], (double)cph.insns[p] / (double)cph.n,
                      (double)cph.l1d[p] / (double)cph.n, (double)cph.llc[p] / (double)cph.n);
    rl_log(RL_LOG_INFO, "nvn", "dispatch phases (%llu dispatches) instructions/L1D/LLC per dispatch:%s", (unsigned long long)cph.n,
           line);
    memset(&cph, 0, sizeof cph);
}

/** @brief The draw phase reports made so far (nvn_draw_phase_reports). */
static uint64_t ph_reports;

void nvn_draw_phase_force(int on) { ph.on = on; }

uint64_t nvn_draw_phase_reports(void) { return __atomic_load_n(&ph_reports, __ATOMIC_RELAXED); }

void nvn_draw_phase_report(double frames)
{
    if (!ph_on())
        return;
    __atomic_fetch_add(&ph_reports, 1, __ATOMIC_RELAXED);
    cph_report();
    if (!ph.draws)
        return;
    static bool sized;
    if (!sized) {
        sized = true;
        rl_log(RL_LOG_INFO, "nvn", "draw state sizes: nvn_gfx %zu bytes, pipe_key %zu, module %zu",
               sizeof(nvn_gfx), sizeof(pipe_key), sizeof(module));
    }
    char line[1400];
    int n = 0;
    uint64_t total = 0;
    for (uint32_t p = 0; p < PH_N; p++)
        total += ph.insns[p];
    for (uint32_t p = 0; p < PH_N; p++)
        n += snprintf(line + n, sizeof line - (size_t)n, " %s %.0f/%.0f/%.1f;", ph_names[p], (double)ph.insns[p] / (double)ph.draws,
                      (double)ph.l1d[p] / (double)ph.draws, (double)ph.llc[p] / (double)ph.draws);
    uint64_t tl1 = 0, tll = 0;
    for (uint32_t p = 0; p < PH_N; p++) {
        tl1 += ph.l1d[p];
        tll += ph.llc[p];
    }
    rl_log(RL_LOG_INFO, "nvn",
           "draw phases: %.1f draws per present, per draw %.0f instructions, %.0f L1D read misses, %.1f LLC misses; "
           "phase instructions/L1D/LLC:%s",
           (double)ph.draws / frames, (double)total / (double)ph.draws, (double)tl1 / (double)ph.draws,
           (double)tll / (double)ph.draws, line);
    nvn_texset_phase_report((double)ph.draws);
    memset(ph.l1d, 0, sizeof ph.l1d);
    memset(ph.llc, 0, sizeof ph.llc);
    rl_log(RL_LOG_INFO, "nvn", "user bank copies for texture handles: %.2f per draw, %.0f bytes each",
           (double)ubo_copies / (double)ph.draws, ubo_copies ? (double)ubo_copy_bytes / (double)ubo_copies : 0.0);
    ubo_copies = ubo_copy_bytes = 0;
    rl_log(RL_LOG_INFO, "nvn", "constant sets: %.2f lookups per draw, %.1f writes to the user set and %.1f to the driver set each, %.2f new pairs per draw",
           (double)set_stat[0] / (double)ph.draws, set_stat[0] ? (double)set_stat[1] / (double)set_stat[0] : 0.0,
           set_stat[0] ? (double)set_stat[2] / (double)set_stat[0] : 0.0, (double)set_stat[3] / (double)ph.draws);
    memset(set_stat, 0, sizeof set_stat);
    double dn = (double)ph.draws / 100.0;
    rl_log(RL_LOG_INFO, "nvn",
           "draw inputs equal to the previous draw's (%% of draws): programs %.1f, bank 2 %.1f, constant bank bindings %.1f, "
           "vertex buffers %.1f, all four %.1f; outputs: pipeline key %.1f, pipeline %.1f, descriptor sets %.1f",
           ph.same_code / dn, ph.same_bank2 / dn, ph.same_ubo / dn, ph.same_vb / dn, ph.same_all_in / dn, ph.same_key / dn,
           ph.same_pipe / dn, ph.same_sets / dn);
    char ul[600];
    int un = 0;
    for (uint32_t s = 0; s < 5; s++)
        for (uint32_t i = 0; i < NVN_UBO_SLOTS; i++)
            if (ph.ubo_used[s][i] && un < (int)sizeof ul - 40)
                un += snprintf(ul + un, sizeof ul - (size_t)un, " s%u c[%u] %.0f%% bound, %.0f%% same;", s, i + 3,
                               ph.ubo_used[s][i] / dn, 100.0 * (double)ph.ubo_same[s][i] / (double)ph.ubo_used[s][i]);
    rl_log(RL_LOG_INFO, "nvn", "draw constant banks:%s handle sources %.1f per draw, %.1f%% equal to the last read", ul,
           (double)ph.hs_reads / (double)ph.draws, ph.hs_reads ? 100.0 * (double)ph.hs_same / (double)ph.hs_reads : 0.0);
    memset(ph.ubo_same, 0, sizeof ph.ubo_same);
    memset(ph.ubo_used, 0, sizeof ph.ubo_used);
    ph.hs_reads = ph.hs_same = 0;
    ph.draws = ph.same_code = ph.same_bank2 = ph.same_ubo = ph.same_vb = ph.same_key = ph.same_pipe = ph.same_sets =
        ph.same_all_in = 0;
    memset(ph.insns, 0, sizeof ph.insns);
}

/**
 * @brief Writes the constant banks the bound modules read into descriptor sets,
 * the ones an earlier draw of the batch made with the same writes or new ones, as
 * sets[0] and sets[1], with the texture set in sets[2].
 * A bank that does not fit the upload arena submits the batch, which resets the pool and frees the sets; the sets
 * are then not written, and nvn_vk_stage runs the stage again with new ones.
 */
static int write_constants(replay *r, module *const *mods, uint32_t first_task, const VkDescriptorSetLayout *layouts_in,
                           VkDescriptorSet sets[3])
{
    uint64_t flushes = g.flushes;
    sets[2] = nvn_texset();
    nvn_buffer_write writes[NVN_DRAW_WRITES];
    uint32_t n = 0;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        if (!mods[s])
            continue;
        for (uint32_t k = 0; mods[s]->slot_array && k < NVN_STORAGE_SLOTS; k++) {
            if (layouts_in != d.set_layout && layouts_in != d.mset_layout)
                return nvn_vk_stop(r, "program %s of stage %u reaches its storage slots through descriptors, which only draws bind",
                                   mods[s]->key, s);
            if (layouts_in == d.mset_layout && s >= NVN_STAGE_TASK && d.mesh_slots < NVN_STORAGE_SLOTS)
                return nvn_vk_stop(r, "program %s of stage %u reaches its storage slots through descriptors, which the host "
                                      "device's storage buffer limit leaves no room for in a mesh pass",
                                   mods[s]->key, s);
            VkDeviceSize off = 0;
            uint64_t size = r->st->gstorage[s][k].size;
            VkBuffer pb = size ? nvn_draw_pool_span(r->st->gstorage[s][k].addr, size, g.storage_align, &off) : NULL;
            if (!pb && (!size || !(mods[s]->storage_slots & (1u << k)))) {
                /* a slot the program does not reach, or an empty one: never read through */
                if (!blank_buffer())
                    return nvn_vk_stop(r, "the host device cannot make a buffer");
                pb = d.blank;
                off = 0;
                size = VK_WHOLE_SIZE;
            } else if (!pb) {
                return nvn_vk_stop(r, "program %s of stage %u reaches storage slot %u (0x%llx+0x%llx), which no memory pool holds whole",
                                   mods[s]->key, s, k, (unsigned long long)r->st->gstorage[s][k].addr,
                                   (unsigned long long)size);
            } else {
                nvn_draw_mirror_storage(mods[s], r->st->gstorage[s][k].addr, size, NVN_MW_SLOT);
                nvn_memrep_bind(r->st->gstorage[s][k].addr, size, memrep_use(mods[s]));
            }
            writes[n].info = (VkDescriptorBufferInfo){ pb, off, size };
            writes[n].binding = nvn_slot_binding(s);
            writes[n].element = k;
            writes[n].set = 1;
            writes[n].storage = 1;
            n++;
        }
        for (uint32_t b = 0; b < DRIVER_BINDINGS; b++) {
            if (!(mods[s]->driver & (1u << b)))
                continue;
            int rc;
            if (b == 1) {
                nvn_bank_kind = 1;
                rc = nvn_draw_c1_bank(r, &r->st->consts[s], &writes[n].info);
            } else if (b == 2) {
                nvn_bank_kind = 2;
                {
                    static _Thread_local bank_memo b2[NVN_STAGES];
                    rc = bank_of_memo(r, r->st->bank2_host[s], NVN_BANK2_BYTES, &writes[n].info, &b2[s]);
                }
            } else if (b == 3) {
                static _Thread_local bank_memo sm[NVN_STAGES];
                uint32_t sz[BANK_SIZE_WORDS];
                bank_sizes(r->st, s, sz);
                rc = bank_sizes_bind(r, sz, &writes[n].info, &sm[s]);
            } else if (b == 0) {
                for (uint32_t k = 0; k < NVN_STORAGE_SLOTS && s != NVN_STAGE_COMPUTE; k++) {
                    /* the program reaches these through the addresses in c[0] itself: one at 0 loses the device */
                    if (nvn_mirror_check_null("a draw's storage slot (its address in c[0])", mods[s]->key, s, k,
                                              r->st->gstorage[s][k].addr, r->st->gstorage[s][k].size, r))
                        return nvn_vk_stop(r, "%s", nvn_mirror_check_first());
                    nvn_draw_mirror_storage(mods[s], r->st->gstorage[s][k].addr, r->st->gstorage[s][k].size,
                                            NVN_MW_SLOT);
                }
                c0_last *cl = c0_last_of(s);
                if (cl && cl->flushes == g.memo_gen && c0_inputs_equal(cl, r->st, s, first_task)) {
                    writes[n].info = cl->bi;
                    rc = RL_OK;
                } else {
                    uint8_t c0[NVN_GFX_C0_BYTES];
                    nvn_graphics_table(r->st, s, c0);
                    if (s >= NVN_STAGE_TASK)
                        memcpy(c0 + MESH_FIRST_TASK_OFFSET, &first_task, 4);
                    nvn_bank_kind = 0;
                    rc = bank_of(r, c0, cl ? c0_used(s) : sizeof c0, &writes[n].info);
                    if (rc == RL_OK && cl)
                        c0_keep(cl, r->st, s, first_task, &writes[n].info);
                }
            } else {
                rc = nvn_vk_stop(r, "program %s reads driver constant bank c[%u], which the layer does not fill yet",
                                 mods[s]->key, b);
            }
            if (rc != RL_OK)
                return rc;
            writes[n].binding = DRIVER_BINDINGS * s + b;
            writes[n].element = 0;
            writes[n].set = 1;
            writes[n].storage = 0;
            n++;
        }
        for (uint32_t b = 0; b < USER_BINDINGS; b++) {
            if (!(mods[s]->user & (1u << b)))
                continue;
            if (b == PUSH_BINDING) {
                nvn_bank_kind = 4;
                static _Thread_local bank_memo pm[NVN_STAGES];
                int trc = bank_of_memo(r, r->st->gfx_push[0], NVN_PUSH_BYTES, &writes[n].info, &pm[s]);
                if (trc != RL_OK)
                    return trc;
                writes[n].binding = USER_BINDINGS * s + b;
                writes[n].element = 0;
                writes[n].set = 0;
                writes[n].storage = 0;
                n++;
                continue;
            }
            if (b >= NVN_UBO_SLOTS)
                return nvn_vk_stop(r, "program %s reads constant bank c[%u]", mods[s]->key, b + 3);
            if (layouts_in == d.mset_layout && s >= NVN_STAGE_TASK && b >= d.mesh_ubos)
                return nvn_vk_stop(r, "program %s of stage %u reads constant bank c[%u], past the %u the host device's "
                                      "uniform buffer limit leaves each mesh pass",
                                   mods[s]->key, s, b + 3, d.mesh_ubos);
            uint64_t addr = r->st->ubo[s][b].addr, size = r->st->ubo[s][b].size;
            nvn_bank_kind = 3;
            int rc = nvn_ubo_bind(r, s, b, addr, size, mods[s]->key, &writes[n].info);
            if (rc != RL_OK)
                return rc;
            writes[n].binding = USER_BINDINGS * s + b;
            writes[n].element = 0;
            writes[n].set = 0;
            writes[n].storage = 0;
            n++;
        }
    }
    if (g.flushes != flushes)
        return RL_OK;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_BANKS);
    return constant_sets(r, layouts_in, writes, n, sets);
}

/**
 * @brief Makes the texture set hold the texture of each handle m reads from
 * driver bank bank_no (whose bytes are bank, len of them), and gives m's
 * kind and dimension constants their values (n of them so far in map and
 * vals). Handles at offsets img_lo to img_hi are image handles: they are
 * bound as storage images and replaced in the bank by their slots.
 */
static int bind_textures_from(replay *r, const module *m, uint32_t bank_no, const uint8_t *src, uint8_t *bank, uint32_t len,
                              uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals, uint32_t img_lo, uint32_t img_hi);

/** @brief RELIFT_NVN_BANK2_COPY=written: bank 2's host copy is remade only after a write to bank 2 or a program change. */
static bool bank2_copy_written(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_BANK2_COPY", &on, &is_ab);
}

static int bind_textures(replay *r, const module *m, uint32_t bank_no, uint8_t *bank, uint32_t len, uint32_t *n,
                         VkSpecializationMapEntry *map, uint32_t *vals, uint32_t img_lo, uint32_t img_hi)
{
    return bind_textures_from(r, m, bank_no, bank, bank, len, n, map, vals, img_lo, img_hi);
}

/** @brief bind_textures reading each handle from src and writing its slot into bank (the same bytes, or a copy of them). */
/** @brief Measurement: texture handle sets bound, and those the same as the last bind of that program and bank under an
 * unchanged texture-set key (RELIFT_NVN_TEXREP=1, reported per present). */
static struct {
    uint64_t calls, same, handles;
    const module *m[64];
    uint32_t bank[64];
    uint64_t key[64], hash[64];
} trep;

static int texrep_on(void)
{
    if (nvn_vk_range_worker())
        return 0;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_TEXREP");
        on = e && *e == '1';
    }
    return on;
}

bool nvn_draw_owner_stats(void) { return ph_on() || texrep_on(); }

static void texrep_note(const module *m, uint32_t bank_no, const uint8_t *src, uint32_t len)
{
    if (NVN_OWNER("shared draw diagnostics"))
        return;
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t k = 0;
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (m->recs[i].kind == NVN_IFACE_TEXTURE && m->recs[i].bank == bank_no && m->recs[i].offset + 4 <= len) {
            uint32_t v;
            memcpy(&v, src + m->recs[i].offset, 4);
            h = (h ^ v) * 0x100000001b3ull;
            k++;
        }
    if (!k)
        return;
    uint32_t slot = (uint32_t)(((uintptr_t)m >> 4) ^ bank_no * 7u) & 63u;
    uint64_t key = nvn_valid_key();
    trep.calls++;
    trep.handles += k;
    if (trep.m[slot] == m && trep.bank[slot] == bank_no && trep.key[slot] == key && trep.hash[slot] == h)
        trep.same++;
    trep.m[slot] = m;
    trep.bank[slot] = bank_no;
    trep.key[slot] = key;
    trep.hash[slot] = h;
}

void nvn_draw_texrep_report(double frames)
{
    if (!texrep_on() || frames <= 0)
        return;
    rl_log(RL_LOG_INFO, "nvn", "texture handle sets per present: %.1f bound (%.1f handles), %.1f the same as that program's last under an unchanged key",
           (double)trep.calls / frames, (double)trep.handles / frames, (double)trep.same / frames);
    trep.calls = trep.same = trep.handles = 0;
}

#define NVN_IMAGE_OFFSETS_FROM_INTERFACE UINT32_MAX

static bool bound_image(const module *m, const nvn_iface_rec *handle, uint32_t lo, uint32_t hi)
{
    if (lo != NVN_IMAGE_OFFSETS_FROM_INTERFACE)
        return handle->offset >= lo && handle->offset < hi;
    for (uint32_t i = 0; i < m->nrecs; ++i) {
        const nvn_iface_rec *image = &m->recs[i];
        if (image->kind == NVN_IFACE_BOUND_IMAGE && image->bank == handle->bank && image->offset == handle->offset)
            return true;
    }
    return false;
}

static int bind_textures_from(replay *r, const module *m, uint32_t bank_no, const uint8_t *src, uint8_t *bank, uint32_t len,
                              uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals, uint32_t img_lo, uint32_t img_hi)
{
    if (texrep_on())
        texrep_note(m, bank_no, src, len);
    /* A set of sampled handles only: bound together, so nvn_texset_bind_set can take the program's last bind of it. */
    uint32_t hs[32], ks[32], ds[32], ss[32], nh = 0;
    bool whole = true;
    for (uint32_t i = 0; i < m->nrecs && whole; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind != NVN_IFACE_TEXTURE || h->bank != bank_no)
            continue;
        if (h->offset > len || len - h->offset < 4 || bound_image(m, h, img_lo, img_hi) || nh == 32)
            whole = false;
        else
            memcpy(&hs[nh++], src + h->offset, 4);
    }
    if (whole && nh) {
        int rc = nvn_texset_bind_set(r, m, bank_no, nh, hs, ks, ds, ss);
        if (rc != RL_OK)
            return rc;
        uint32_t q = 0;
        for (uint32_t i = 0; i < m->nrecs; i++) {
            const nvn_iface_rec *h = &m->recs[i];
            if (h->kind != NVN_IFACE_TEXTURE || h->bank != bank_no)
                continue;
            uint32_t slot = (hs[q] & 0xfff00000u) | ss[q];
            memcpy(bank + h->offset, &slot, 4);
            for (uint32_t j = 0; j < m->nrecs; j++) {
                const nvn_iface_rec *c = &m->recs[j];
                if ((c->kind != NVN_IFACE_TEXTURE_KIND && c->kind != NVN_IFACE_TEXTURE_DIM) || c->bank != h->bank ||
                    c->offset != h->offset)
                    continue;
                if (*n == MAX_SPECS)
                    return nvn_vk_stop(r, "program %s has more than %u specialization constants", m->key, MAX_SPECS);
                map[*n] = (VkSpecializationMapEntry){ c->spec, 4 * *n, 4 };
                vals[(*n)++] = c->kind != NVN_IFACE_TEXTURE_KIND ? ds[q] : ks[q];
            }
            q++;
        }
        return RL_OK;
    }
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind != NVN_IFACE_TEXTURE)
            continue;
        if (h->bank != bank_no)
            continue;
        if (h->offset > len || len - h->offset < 4)
            return nvn_vk_stop(r, "program %s reads a texture handle at c[%u][0x%x], past the %u bytes bound", m->key,
                               h->bank, h->offset, len);
        uint32_t handle, kind, dim;
        memcpy(&handle, src + h->offset, 4);
        bool image = bound_image(m, h, img_lo, img_hi);
        uint32_t slot;
        int rc = image ? nvn_texset_image(r, handle, &slot, &kind, &dim) : nvn_texset_bind(r, handle, &kind, &dim, &slot);
        if (rc != RL_OK)
            return rc;
        if (!image)
            slot = (handle & 0xfff00000u) | slot;
        memcpy(bank + h->offset, &slot, 4);
        for (uint32_t j = 0; j < m->nrecs; j++) {
            const nvn_iface_rec *c = &m->recs[j];
            if ((c->kind != NVN_IFACE_TEXTURE_KIND && c->kind != NVN_IFACE_TEXTURE_DIM) || c->bank != h->bank ||
                c->offset != h->offset)
                continue;
            if (*n == MAX_SPECS)
                return nvn_vk_stop(r, "program %s has more than %u specialization constants", m->key, MAX_SPECS);
            uint32_t v = c->kind != NVN_IFACE_TEXTURE_KIND ? dim : image ? nvn_texset_surface_kind(slot, kind) : kind;
            if (v == UINT32_MAX)
                return nvn_vk_stop(r,
                                   "program %s reads or writes image id %u through its format, which the host device "
                                   "cannot store (format %u) and relift does not move raw",
                                   m->key, handle & 0xfffffu, nvn_texset_format(slot));
            map[*n] = (VkSpecializationMapEntry){ c->spec, 4 * *n, 4 };
            vals[(*n)++] = v;
        }
    }
    return RL_OK;
}

/**
 * @brief The bytes of user bank b of stage s as the program reads them: the guest's uniform buffer, or when a
 * texture handle in it was given a slot (bind_user_textures), the host copy with the slot in place of the id.
 */
static const void *user_bank(replay *r, uint32_t s, uint32_t b, uint64_t addr, uint64_t size)
{
    if (!addr)
        return NULL;
    if (r->st->ubo_patched[s] & 1u << b)
        return r->st->ubo_host[s][b];
    static _Thread_local uint8_t view[UBO_BYTES];
    return nvn_vk_uniform_view(r, nvn_gpu_guest(addr), size > UBO_BYTES ? UBO_BYTES : size, false, view);
}

/**
 * @brief Gives the texture handles module m reads from user banks (c[3] and up: handles the game keeps in its own
 * uniform buffers) their slots in the texture set, in a host copy of each bank.
 */
/** @brief RELIFT_NVN_UBO_TAIL=skip: bind_user_textures does not clear its bank copies past the bound size. */
static bool ubo_tail_skip(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_UBO_TAIL", &on, &is_ab);
}

static int bind_user_textures(replay *r, const module *m, uint32_t s, uint32_t *n, VkSpecializationMapEntry *map,
                              uint32_t *vals)
{
    nvn_gfx *st = r->st;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind == NVN_IFACE_TEXTURE && (h->bank == 1 || h->bank > 2 + NVN_UBO_SLOTS))
            return nvn_vk_stop(r, "program %s reads a texture handle at c[%u][0x%x]", m->key, h->bank, h->offset);
        if (h->kind != NVN_IFACE_TEXTURE || h->bank < 3 || st->ubo_patched[s] & 1u << (h->bank - 3))
            continue;
        uint32_t b = h->bank - 3;
        uint64_t addr = st->ubo[s][b].addr, size = st->ubo[s][b].size;
        if (!addr)
            return nvn_vk_stop(r, "program %s reads a texture handle from unbound uniform buffer c[%u]", m->key,
                               h->bank);
        if (size > UBO_BYTES)
            size = UBO_BYTES;
        if (!st->ubo_host[s][b] && !(st->ubo_host[s][b] = malloc(UBO_BYTES)))
            return nvn_vk_stop(r, "out of memory");
        static _Thread_local uint8_t view[UBO_BYTES];
        const uint8_t *src = nvn_vk_uniform_view(r, nvn_gpu_guest(addr), size, true, view);
        if (!src)
            return nvn_vk_stop(r, "the host device failed a submit");
        memcpy(st->ubo_host[s][b], src, size);
        /* Nothing reads the copy past size (bank_of uploads size bytes and the arena pads the rest with zeros):
         * RELIFT_NVN_UBO_TAIL=skip leaves the tail as it is instead of clearing up to 64 KiB per draw. */
        if (!ubo_tail_skip())
            memset(st->ubo_host[s][b] + size, 0, UBO_BYTES - size);
        nvn_stat_add(&ubo_copy_bytes, size);
        nvn_stat_add(&ubo_copies, 1);
        int rc = bind_textures(r, m, h->bank, st->ubo_host[s][b], (uint32_t)size, n, map, vals, 0, 0);
        if (rc != RL_OK)
            return rc;
        st->ubo_patched[s] |= 1u << b;
    }
    return RL_OK;
}

/**
 * @brief Keeps in their slots the textures m's handles in registers may name (NVN_IFACE_HANDLE_SOURCE records): the
 * words of the banks they are loaded from, read as the guest left them, not as the layer rewrote bound handles in its
 * copies. bank0 (compute's driver table, size0 bytes) stands in for c[0]; draws have none.
 */
/**
 * @brief RELIFT_NVN_HANDLE_MERGE=1: an indexed handle source binds every handle from its offset to the end of its bank,
 * so one of the same bank at a lower offset already binds all of it: such a source is skipped.
 */
static bool handle_merge_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_HANDLE_MERGE", &on, &is_ab);
}

/** @brief Whether record i of m (an indexed handle source) lies inside another indexed source of its bank (handle_merge_on). */
static bool indexed_covered(const module *m, uint32_t i)
{
    const nvn_iface_rec *h = &m->recs[i];
    for (uint32_t j = 0; j < m->nrecs; j++) {
        const nvn_iface_rec *o = &m->recs[j];
        if (j != i && o->kind == NVN_IFACE_HANDLE_SOURCE && o->spec && o->bank == h->bank &&
            (o->offset < h->offset || (o->offset == h->offset && j < i)))
            return true;
    }
    return false;
}

static int bind_handle_sources(replay *r, const module *m, uint32_t s, const uint8_t *bank0, uint32_t size0,
                               const uint8_t *bank2)
{
    nvn_gfx *st = r->st;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind != NVN_IFACE_HANDLE_SOURCE)
            continue;
        const uint8_t *bytes;
        uint32_t size;
        if (h->bank == 0 && bank0) {
            bytes = bank0;
            size = size0;
        } else if (h->bank == 2 && (s < NVN_STAGE_COMPUTE || bank2)) {
            bytes = bank2 ? bank2 : st->bank2[s];
            size = NVN_BANK2_BYTES;
        } else if (h->bank >= 3 && h->bank < 3 + NVN_UBO_SLOTS) {
            uint64_t addr = st->ubo[s][h->bank - 3].addr, ubo = st->ubo[s][h->bank - 3].size;
            if (!addr)
                continue;
            static _Thread_local uint8_t view[UBO_BYTES];
            size = ubo > UBO_BYTES ? UBO_BYTES : (uint32_t)ubo;
            if (!(bytes = nvn_vk_uniform_view(r, nvn_gpu_guest(addr), size, false, view)))
                return nvn_vk_stop(r, "the host device failed a submit");
        } else {
            return nvn_vk_stop(r, "program %s loads a texture handle from c[%u][0x%x]", m->key, h->bank, h->offset);
        }
        if (h->spec && handle_merge_on() && indexed_covered(m, i))
            continue;
        if (!nvn_vk_range_worker() && ph.on > 1) {
            uint64_t hh = 0x9e37;
            for (uint32_t o = h->offset; o + 4 <= size; o += 4) {
                uint32_t w;
                memcpy(&w, bytes + o, 4);
                hh = (hh ^ w) * 0x100000001b3ull;
                if (!h->spec)
                    break;
            }
            uint32_t at = (uint32_t)((uintptr_t)m >> 4) * 31u + i;
            at &= 1023u;
            ph.hs_reads++;
            ph.hs_same += ph.hs_last[at] == hh;
            ph.hs_last[at] = hh;
        }
        uint64_t key = ((uint64_t)(uintptr_t)m << 8) ^ ((uint64_t)i << 40) ^ ((uint64_t)s << 56) ^ h->bank;
        int rc = nvn_texset_bind_words_keyed(r, key | 1, bytes, size, h->offset, h->spec != 0);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

uint64_t nvn_draws_unobservable;

bool nvn_draw_module_writes(const nvn_module *m)
{
    return m->stores_guest || m->images || m->global_store || m->bound_store || m->mesh_buffer;
}

bool nvn_draw_unobservable(bool writes, bool counting, bool xfb) { return !writes && !counting && !xfb; }

/** @brief Stops a draw whose render targets the layer cannot open, naming the targets, viewport 0 and scissor. */
static int stop_no_targets(replay *r)
{
    const nvn_gfx *st = r->st;
    const float *v = st->viewports[0];
    return nvn_vk_stop(r,
                       "draw without render targets (%u color, first %p, depth %p; viewport %g,%g %gx%g, scissor %d "
                       "%d,%d %ux%u, rasterizer discard %d)",
                       st->ncolor, st->ncolor ? (void *)st->color[0].v : NULL, (void *)st->depth.v, (double)v[0],
                       (double)v[1], (double)v[2], (double)v[3], st->scissor_set, st->scissor.offset.x,
                       st->scissor.offset.y, st->scissor.extent.width, st->scissor.extent.height,
                       st->rasterizer_discard);
}

/** @brief Exact registered sync counts (RELIFT_NVN_KIND_STATS-free): draws by named ids, fallbacks by why, ids named. */
static struct {
    uint64_t named, ids, untraced, unresolved, pending, at;
} hl;

/**
 * @brief RELIFT_NVN_HANDLE_STATS: the full sweeps since the last report by program key, stage and why (0 untraced,
 * 1 not evaluated, 2 slot unreadable, 3 GPU write pending, 4 compute dispatch).
 */
static struct {
    char key[11];
    uint8_t stage, why;
    uint64_t n;
} hl_by[64];

/** @brief Counts one full sweep for hl_by. */
static void hl_note(const module *m, uint32_t s, int why)
{
    if (NVN_OWNER("shared draw diagnostics"))
        return;
    for (uint32_t i = 0; i < 64; i++) {
        if (!hl_by[i].n) {
            memcpy(hl_by[i].key, m->key, 10);
            hl_by[i].stage = (uint8_t)s;
            hl_by[i].why = (uint8_t)why;
        } else if (hl_by[i].stage != s || hl_by[i].why != why || memcmp(hl_by[i].key, m->key, 10) != 0) {
            continue;
        }
        hl_by[i].n++;
        return;
    }
}

/** @brief Most values one handle-load op set holds; more falls back to the full sweep. */
#define HL_SET 16u
/** @brief Most ids one draw names through its handle loads. */
#define HL_IDS 4096u

/**
 * @brief RELIFT_NVN_HANDLE_RANGED=0 (dev, lane and debug-key builds only; player packages
 * have the fix always, RL_NO_DEBUG_STUB): a handle load's words under a batch that may write anywhere are unknown even when
 * that batch's write-anywhere marks all come from dispatches with exact store ranges (nvn_vk_unsettled_ranged).
 */
static bool hl_unsettled(uint64_t guest, uint64_t size)
{
#if defined(RL_NO_DEBUG_STUB)
    return nvn_vk_unsettled_ranged(guest, size);
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_HANDLE_RANGED", &on, &is_ab) ? nvn_vk_unsettled_ranged(guest, size)
                                                                 : nvn_vk_unsettled(guest, size);
#endif
}

/** @brief The word of bank b of stage s at byte off for a handle-load offset; false when it cannot be read exactly. */
static bool hl_bank_word(replay *r, uint32_t s, uint32_t b, uint32_t off, uint32_t *out)
{
    nvn_gfx *st = r->st;
    if (off % 4)
        return false;
    if (b == 2 && s < NVN_STAGE_COMPUTE) {
        if (off + 4 > NVN_BANK2_BYTES)
            return false;
        memcpy(out, st->bank2[s] + off, 4);
        return true;
    }
    if (b < 3 || b >= 3 + NVN_UBO_SLOTS)
        return false;
    uint64_t addr = st->ubo[s][b - 3].addr, size = st->ubo[s][b - 3].size;
    if (!addr || off + 4 > size || !nvn_gpu_mapped(addr + off, 4))
        return false;
    uint8_t view[4];
    const uint8_t *src = nvn_vk_uniform_view(r, nvn_gpu_guest(addr + off), 4, false, view);
    /* laid over (src is view): the batch's uniform updates are its only writes there and earlier writers finished */
    if (!src || (src != view && hl_unsettled(nvn_gpu_guest(addr + off), 4)))
        return false;
    memcpy(out, src, 4);
    return true;
}

/**
 * @brief One value class of a handle-load evaluation: every v + 2^e * k (mod 2^32) for any k; e 32 is the one value v.
 * An op on classes gives a class holding every result (a superset): low bits below the coarser class are known.
 */
typedef struct {
    uint32_t v;
    uint8_t e;
} hl_val;

/** @brief Bits of a class that are known (below e). */
static uint32_t hl_known(uint8_t e)
{
    return e >= 32 ? 0xffffffffu : (1u << e) - 1u;
}

/** @brief The trailing zero bits of v (32 for 0). */
static uint8_t hl_tz(uint32_t v)
{
    return v ? (uint8_t)__builtin_ctz(v) : 32;
}

static uint8_t hl_min(uint32_t a, uint32_t b)
{
    return (uint8_t)(a < b ? (a < 32 ? a : 32) : (b < 32 ? b : 32));
}

/** @brief Most words one class of offsets may enumerate in a slot; more falls back to the full sweep. */
#define HL_WORDS 65536u

/** @brief Marks ids already in an evaluation's list (one bit per 2^20 ids). */
static uint64_t hl_seen[(1u << 20) / 64];

/**
 * @brief The texture ids m's register handles may name at this draw of stage s (NVN_IFACE_HANDLE_LOAD records): each
 * load's offset evaluated over the stage's banks as a set of value classes (NVN_HOP_ANY, a value the translator cannot
 * name, is every value), and the words there in its storage slot. A class with unknown bits stands for every offset of
 * its form inside the slot: the translation reaches the slot through a storage buffer descriptor whose range is the
 * slot's size, so no defined read lies past it. 0 when some load cannot be evaluated exactly (an unknown op, too many
 * values or words, an unbound or short slot, a word work recorded or in flight may still write), with *why set (1 not
 * evaluated, 2 slot unreadable, 3 a GPU write pending): the caller then sweeps every registered texture. ids holds
 * HL_IDS, each id once.
 */
uint32_t nvn_draw_handle_load_ids(replay *r, const module *m, uint32_t s, uint32_t *ids, int *why)
{
    hl_val stack[8][HL_SET];
    uint32_t depth[8], sp = 0, n = 0;
    *why = 1;
    uint32_t rc = 0;
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *h = &m->recs[i];
        if (h->kind != NVN_IFACE_HANDLE_LOAD)
            continue;
        uint32_t slot = h->bank, nops = h->offset;
        if (i + nops >= m->nrecs || slot >= NVN_STORAGE_SLOTS)
            goto out;
        sp = 0;
        for (uint32_t k = 1; k <= nops; k++) {
            const nvn_iface_rec *o = &m->recs[i + k];
            if (o->kind != NVN_IFACE_HANDLE_OP)
                goto out;
            uint32_t a = o->offset, b = o->spec;
            switch (o->bank) {
            case NVN_HOP_IMM:
            case NVN_HOP_CBUF:
            case NVN_HOP_ANY: {
                if (sp == 8)
                    goto out;
                uint32_t v = a;
                if (o->bank == NVN_HOP_CBUF && !hl_bank_word(r, s, a, b, &v))
                    goto out;
                stack[sp][0] = (hl_val){ o->bank == NVN_HOP_ANY ? 0 : v, o->bank == NVN_HOP_ANY ? 0 : 32 };
                depth[sp++] = 1;
                break;
            }
            case NVN_HOP_NEG:
            case NVN_HOP_SHL:
                if (sp < 1 || (o->bank == NVN_HOP_SHL && a >= 32))
                    goto out;
                for (uint32_t x = 0; x < depth[sp - 1]; x++) {
                    hl_val *t = &stack[sp - 1][x];
                    if (o->bank == NVN_HOP_NEG) {
                        t->v = 0u - t->v;
                    } else {
                        t->v <<= a;
                        t->e = hl_min(t->e + a, 32);
                    }
                    t->v &= hl_known(t->e);
                }
                break;
            case NVN_HOP_ADD:
            case NVN_HOP_MUL: {
                if (sp < 2 || depth[sp - 2] * depth[sp - 1] > HL_SET)
                    goto out;
                hl_val res[HL_SET];
                uint32_t nr = 0;
                for (uint32_t x = 0; x < depth[sp - 2]; x++)
                    for (uint32_t y = 0; y < depth[sp - 1]; y++) {
                        hl_val p = stack[sp - 2][x], q = stack[sp - 1][y], t;
                        if (o->bank == NVN_HOP_ADD) {
                            t.e = hl_min(p.e, q.e);
                        } else {
                            /* (p + 2^pe i)(q + 2^qe j) = pq + 2^(pe + tz q) i' + 2^(qe + tz p) j' + 2^(pe + qe) ij */
                            uint32_t e = (uint32_t)p.e + hl_tz(q.v);
                            e = e < (uint32_t)q.e + hl_tz(p.v) ? e : (uint32_t)q.e + hl_tz(p.v);
                            e = e < (uint32_t)p.e + q.e ? e : (uint32_t)p.e + q.e;
                            t.e = hl_min(e, 32);
                        }
                        t.v = (o->bank == NVN_HOP_ADD ? p.v + q.v : p.v * q.v) & hl_known(t.e);
                        res[nr++] = t;
                    }
                sp--;
                memcpy(stack[sp - 1], res, nr * sizeof *res);
                depth[sp - 1] = nr;
                break;
            }
            case NVN_HOP_LOP3: {
                if (sp < 3 || depth[sp - 3] * depth[sp - 2] * depth[sp - 1] > HL_SET)
                    goto out;
                hl_val res[HL_SET];
                uint32_t nr = 0;
                for (uint32_t x = 0; x < depth[sp - 3]; x++)
                    for (uint32_t y = 0; y < depth[sp - 2]; y++)
                        for (uint32_t z = 0; z < depth[sp - 1]; z++) {
                            hl_val va = stack[sp - 3][x], vb = stack[sp - 2][y], vc = stack[sp - 1][z];
                            uint8_t e = hl_min(hl_min(va.e, vb.e), vc.e);
                            uint32_t v = 0;
                            for (uint32_t bit = 0; bit < e; bit++) {
                                uint32_t idx = (va.v >> bit & 1) << 2 | (vb.v >> bit & 1) << 1 | (vc.v >> bit & 1);
                                v |= (a >> idx & 1u) << bit;
                            }
                            res[nr++] = (hl_val){ v, e };
                        }
                sp -= 2;
                memcpy(stack[sp - 1], res, nr * sizeof *res);
                depth[sp - 1] = nr;
                break;
            }
            case NVN_HOP_UNION: {
                if (a < 1 || sp < a)
                    goto out;
                hl_val res[HL_SET];
                uint32_t nr = 0;
                for (uint32_t e = sp - a; e < sp; e++)
                    for (uint32_t x = 0; x < depth[e]; x++) {
                        bool dup = false;
                        for (uint32_t y = 0; y < nr && !dup; y++)
                            dup = res[y].v == stack[e][x].v && res[y].e == stack[e][x].e;
                        if (dup)
                            continue;
                        if (nr == HL_SET)
                            goto out;
                        res[nr++] = stack[e][x];
                    }
                sp -= a - 1;
                memcpy(stack[sp - 1], res, nr * sizeof *res);
                depth[sp - 1] = nr;
                break;
            }
            default:
                goto out;
            }
        }
        if (sp != 1)
            goto out;
        uint64_t base = r->st->gstorage[s][slot].addr, size = r->st->gstorage[s][slot].size;
        *why = 2;
        for (uint32_t x = 0; x < depth[0]; x++) {
            hl_val c = stack[0][x];
            /* the offsets of the class inside the slot, at word alignment (a load of a word is aligned) */
            uint64_t step = c.e >= 32 ? 0 : 1ull << c.e, first = c.v;
            if (step && step < 4) {
                if (c.v & (step - 1))
                    continue;
                step = 4;
                first = 0;
            } else if (step) {
                if (first & 3)
                    continue;
                first &= step - 1;
            }
            if (!base || first + 4 > size || !nvn_gpu_mapped(base + first, 4))
                goto out;
            uint64_t last = step ? first + (size - 4 - first) / step * step : first;
            if (step && (last - first) / step >= HL_WORDS) {
                *why = 1;
                goto out;
            }
            if (!nvn_gpu_mapped(base + first, (uint32_t)(last + 4 - first)))
                goto out;
            if (hl_unsettled(nvn_gpu_guest(base + first), last + 4 - first)) {
                *why = 3;
                goto out;
            }
            const uint8_t *w = nvn_rd("texture handle load", r->mem, nvn_gpu_guest(base + first), last + 4 - first);
            if (!w)
                goto out;
            for (uint64_t off = 0;; off += step) {
                uint32_t word;
                memcpy(&word, w + off, 4);
                uint32_t id = word & 0xfffffu;
                if (!(hl_seen[id / 64] >> (id % 64) & 1)) {
                    if (n == HL_IDS) {
                        *why = 1;
                        goto out;
                    }
                    hl_seen[id / 64] |= 1ull << (id % 64);
                    ids[n++] = id;
                }
                if (!step || first + off + step > last)
                    break;
            }
        }
        *why = 1;
        i += nops;
    }
    *why = n ? 0 : 1;
    rc = n;
out:
    for (uint32_t k = 0; k < n; k++)
        hl_seen[ids[k] / 64] &= ~(1ull << (ids[k] % 64));
    return rc;
}

/**
 * @brief The registered sync of a draw whose stage s program m reads handles from registers: by the ids its handle
 * loads name when it has them all (exact), else the sweep of every registered texture.
 */
/**
 * @brief RELIFT_NVN_HANDLE_EXACT=0 (dev, lane and debug-key builds only; player packages have the fix always,
 * RL_NO_DEBUG_STUB): every register-handle draw sweeps every registered texture (the path before).
 */
static bool handle_exact_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_HANDLE_EXACT", &on, &is_ab) != 0;
#endif
}

static int sync_register_handles_body(replay *r, const module *m, uint32_t s);

/** @brief sync_register_handles_body, timed into the A/B CSV's per-present sync_us column (nvn_ab_ctr[2]). */
static int sync_register_handles(replay *r, const module *m, uint32_t s)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = sync_register_handles_body(r, m, s);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    nvn_ab_ctr[2] += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
    return rc;
}

static int sync_register_handles_body(replay *r, const module *m, uint32_t s)
{
    if (m->handles_traced && s < NVN_STAGE_COMPUTE && handle_exact_on()) {
        uint32_t ids[HL_IDS];
        int why;
        uint32_t n = nvn_draw_handle_load_ids(r, m, s, ids, &why);
        if (n) {
            hl.named++;
            nvn_ab_ctr[1]++;
            hl.ids += n;
            return nvn_texset_sync_named(r, ids, n);
        }
        hl.unresolved += why != 3;
        hl.pending += why == 3;
        hl_note(m, s, why == 0 ? 1 : why);
    } else {
        hl.untraced++;
        hl_note(m, s, 0);
    }
    nvn_ab_ctr[0]++;
    return nvn_texset_sync_registered(r);
}

/**
 * @brief RELIFT_NVN_HANDLE_STATS=1: every 600 presents logs the registered syncs by path, and per RELIFT_NVN_HANDLE_EXACT
 * arm (an A/B flips it) the image upload MiB per present and the draws that swept every texture.
 */
static void handle_load_report(void)
{
    static int on = -1;
    static uint64_t last_present, last_bytes, arm_bytes[2], arm_presents[2], arm_sweeps[2], sweeps_at;
    static int last_arm = -1;
    if (on < 0) {
        const char *v = getenv("RELIFT_NVN_HANDLE_STATS");
        on = v && *v && strcmp(v, "0") != 0;
    }
    if (on <= 0)
        return;
    if (g.presents != last_present) {
        uint64_t sweeps = hl.untraced + hl.unresolved + hl.pending;
        if (last_arm >= 0) {
            arm_bytes[last_arm] += nvn_vk_image_upload_bytes - last_bytes;
            arm_presents[last_arm] += g.presents - last_present;
            arm_sweeps[last_arm] += sweeps - sweeps_at;
        }
        last_present = g.presents;
        last_bytes = nvn_vk_image_upload_bytes;
        sweeps_at = sweeps;
        last_arm = handle_exact_on() ? 1 : 0;
    }
    if (g.presents < hl.at + 600)
        return;
    hl.at = g.presents;
    rl_log(RL_LOG_INFO, "nvn",
           "register handle syncs: %llu exact (%.1f ids each, %llu refreshes so far); full sweeps by %llu untraced or "
           "off, %llu unresolved, %llu pending GPU write; image uploads per present: exact %.2f MiB (%llu presents, "
           "%.1f full-sweep draws each), off %.2f MiB (%llu presents)",
           (unsigned long long)hl.named, hl.named ? (double)hl.ids / (double)hl.named : 0.0,
           (unsigned long long)nvn_texset_named_refreshes(), (unsigned long long)hl.untraced,
           (unsigned long long)hl.unresolved, (unsigned long long)hl.pending,
           arm_presents[1] ? (double)arm_bytes[1] / 1048576.0 / (double)arm_presents[1] : 0.0,
           (unsigned long long)arm_presents[1], arm_presents[1] ? (double)arm_sweeps[1] / (double)arm_presents[1] : 0.0,
           arm_presents[0] ? (double)arm_bytes[0] / 1048576.0 / (double)arm_presents[0] : 0.0,
           (unsigned long long)arm_presents[0]);
    for (uint32_t i = 0; i < 64 && hl_by[i].n; i++)
        rl_log(RL_LOG_INFO, "nvn", "register handle sweep by %.10s stage %u why %u: %.2f per present", hl_by[i].key,
               hl_by[i].stage, hl_by[i].why, (double)hl_by[i].n / 600.0);
    memset(hl_by, 0, sizeof hl_by);
    hl.named = hl.ids = hl.untraced = hl.unresolved = hl.pending = 0;
    sweeps_at = 0;
    memset(arm_bytes, 0, sizeof arm_bytes);
    memset(arm_presents, 0, sizeof arm_presents);
    memset(arm_sweeps, 0, sizeof arm_sweeps);
}

void nvn_draw_line_width(const nvn_gfx *st)
{
    /* The fixed-state check permits an unsupported width only when no lines will be rasterized. */
    float width = line_width_supported(st->line_width) ? st->line_width : 1.0f;
    if (nvn_dyn_changed(NVN_DYN_LINE_WIDTH, &width, sizeof width))
        VK(vkCmdSetLineWidth)(g.cb, width);
}

uint32_t nvn_draw_viewports(const nvn_gfx *st, VkRect2D area, uint32_t origin, VkViewport *out, VkRect2D *clips)
{
    float full[4] = { 0, 0, (float)area.extent.width, (float)area.extent.height };
    for (uint32_t i = 0; i <= st->last_viewport; i++) {
        const float *v = st->viewports[i];
        float w[4];
        nvn_window_viewport(origin, area.extent.height, v[2] && v[3] ? v : full, w);
        out[i] = (VkViewport){ w[0], w[1], w[2], w[3], st->depth_ranges[i][0], st->depth_ranges[i][1] };
        clips[i] = area;
        if (!(i ? st->scissor_mask & (1u << i) : st->scissor_set))
            continue;
        VkRect2D sc = i ? st->scissors[i] : st->scissor;
        int64_t x0 = sc.offset.x;
        int64_t y0 = nvn_window_top(origin, area.extent.height, sc.offset.y, sc.extent.height);
        int64_t x1 = x0 + sc.extent.width, y1 = y0 + sc.extent.height;
        x0 = x0 < 0 ? 0 : x0;
        y0 = y0 < 0 ? 0 : y0;
        x1 = x1 > area.extent.width ? area.extent.width : x1;
        y1 = y1 > area.extent.height ? area.extent.height : y1;
        clips[i] = x1 > x0 && y1 > y0
                       ? (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }
                       : (VkRect2D){ { 0, 0 }, { 0, 0 } };
    }
    return st->last_viewport + 1u;
}

void nvn_draw_push_fixed(const void *data, uint32_t bytes)
{
    nvn_cmd_push(d.layout, FIXED_STAGES, bytes, data);
}

static void apply_dynamic_state(replay *r, VkRect2D area, const nvn_pipe_key *k, bool full_viewport,
                                uint32_t origin)
{
    nvn_gfx *st = r->st;
    VkViewport vp[16];
    VkRect2D sc[16];
    VkRect2D guest = area;
    bool native = !nvn_subpixel_active(k) && nvn_motion_native_area(&guest);
    uint32_t count = nvn_draw_viewports(st, guest, origin, vp, sc);
    if (native)
        nvn_motion_native_scale(vp, sc, count);
    else if (!full_viewport && !nvn_subpixel_active(k))
        nvn_motion_jitter_viewports(st, vp, count, k->depth_test);
    if (nvn_subpixel_flat(k)) {
        int32_t clip[4];
        nvn_subpixel_clip(&vp[0], sc[0], area.extent, clip);
        vp[0].x = (float)clip[0];
        vp[0].y = (float)clip[1];
        vp[0].width = clip[2] > clip[0] ? (float)(clip[2] - clip[0]) : 1.0f;
        vp[0].height = clip[3] > clip[1] ? (float)(clip[3] - clip[1]) : 1.0f;
    }
    if (!native && !nvn_vk_range_worker())
        nvn_ssaa_viewports(vp, sc, count);
    if (full_viewport) {
        vp[0] = (VkViewport){ .width = area.extent.width, .height = area.extent.height, .maxDepth = 1 };
        count = 1;
    }
    uint32_t vf = count, ve = 0, sf = count, se = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (nvn_dyn_changed((nvn_dyn)(NVN_DYN_VIEWPORT + i), vp + i, sizeof *vp)) {
            if (!ve)
                vf = i;
            ve = i + 1;
        }
        if (nvn_dyn_changed((nvn_dyn)(NVN_DYN_SCISSOR + i), sc + i, sizeof *sc)) {
            if (!se)
                sf = i;
            se = i + 1;
        }
    }
    /* Re-emit both arrays on a count or mode change, even when the active
     * prefix is unchanged. WITH_COUNT always replaces the full array. */
    uint32_t dynamic_count = nvn_pipe_dynamic_count(k) ? count : 0;
    bool reset = nvn_dyn_changed(NVN_DYN_VIEWPORT_COUNT, &dynamic_count, sizeof dynamic_count);
    if (dynamic_count) {
        if (ve || reset)
            VK(vkCmdSetViewportWithCount)(g.cb, count, vp);
        if (se || reset)
            VK(vkCmdSetScissorWithCount)(g.cb, count, sc);
    } else {
        if (reset || ve)
            VK(vkCmdSetViewport)(g.cb, reset ? 0 : vf, reset ? count : ve - vf, reset ? vp : vp + vf);
        if (reset || se)
            VK(vkCmdSetScissor)(g.cb, reset ? 0 : sf, reset ? count : se - sf, reset ? sc : sc + sf);
    }
    if (nvn_dyn_changed(NVN_DYN_STENCIL_COMPARE_FRONT, &st->stencil_value_mask[0], sizeof st->stencil_value_mask[0]))
        VK(vkCmdSetStencilCompareMask)(g.cb, VK_STENCIL_FACE_FRONT_BIT, st->stencil_value_mask[0]);
    if (nvn_dyn_changed(NVN_DYN_STENCIL_COMPARE_BACK, &st->stencil_value_mask[1], sizeof st->stencil_value_mask[1]))
        VK(vkCmdSetStencilCompareMask)(g.cb, VK_STENCIL_FACE_BACK_BIT, st->stencil_value_mask[1]);
    if (nvn_dyn_changed(NVN_DYN_STENCIL_WRITE_FRONT, &st->stencil_mask[0], sizeof st->stencil_mask[0]))
        VK(vkCmdSetStencilWriteMask)(g.cb, VK_STENCIL_FACE_FRONT_BIT, st->stencil_mask[0]);
    if (nvn_dyn_changed(NVN_DYN_STENCIL_WRITE_BACK, &st->stencil_mask[1], sizeof st->stencil_mask[1]))
        VK(vkCmdSetStencilWriteMask)(g.cb, VK_STENCIL_FACE_BACK_BIT, st->stencil_mask[1]);
    if (nvn_dyn_changed(NVN_DYN_STENCIL_REF_FRONT, &st->stencil_ref[0], sizeof st->stencil_ref[0]))
        VK(vkCmdSetStencilReference)(g.cb, VK_STENCIL_FACE_FRONT_BIT, st->stencil_ref[0]);
    if (nvn_dyn_changed(NVN_DYN_STENCIL_REF_BACK, &st->stencil_ref[1], sizeof st->stencil_ref[1]))
        VK(vkCmdSetStencilReference)(g.cb, VK_STENCIL_FACE_BACK_BIT, st->stencil_ref[1]);
    if (nvn_dyn_changed(NVN_DYN_DEPTH_BIAS, st->polygon_offset, sizeof st->polygon_offset))
        VK(vkCmdSetDepthBias)(g.cb, st->polygon_offset[1], st->polygon_offset[2], st->polygon_offset[0]);
    if (nvn_dyn_changed(NVN_DYN_BLEND_CONSTANTS, st->blend_color, sizeof st->blend_color))
        VK(vkCmdSetBlendConstants)(g.cb, st->blend_color);
    nvn_draw_line_width(st);
    if (st->depth_bounds && g.depth_bounds) {
        float lo = nvn_depth_bound(st->depth_bounds_range[0]), hi = nvn_depth_bound(st->depth_bounds_range[1]);
        float bounds[2] = { lo, hi };
        if (nvn_dyn_changed(NVN_DYN_DEPTH_BOUNDS, bounds, sizeof bounds))
            VK(vkCmdSetDepthBounds)(g.cb, lo, hi);
    }
}

static void dynamic_state(replay *r, VkRect2D area, const nvn_pipe_key *k)
{
    apply_dynamic_state(r, area, k, false, nvn_device_origin_mode());
}

void nvn_widen_indices(const uint8_t *src, uint32_t n, bool restart, uint32_t marker, uint16_t *dst)
{
    uint8_t m = (uint8_t)marker;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = restart && src[i] == m ? 0xffffu : src[i];
}

uint32_t nvn_draw_vertex_streams(const pipe_key *k, uint32_t out[NVN_VERTEX_BUFFERS])
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < k->nbind && n < NVN_VERTEX_BUFFERS; i++)
        if (k->bind[i].binding < NVN_VERTEX_BUFFERS)
            out[n++] = k->bind[i].binding;
    return n;
}

/** @brief Whether k reads the default attribute values (0, 0, 0, 1) through DEFAULT_BINDING with stride 0. */
static bool default_stream(const pipe_key *k)
{
    for (uint32_t i = 0; i < k->nbind; i++)
        if (k->bind[i].binding == DEFAULT_BINDING)
            return k->bind[i].stride == 0;
    return false;
}

/** @brief What a draw puts into the batch being recorded, and where. */
typedef struct draw_data {
    const pipe_key *k;
    module *const *mods;
    bool indexed, has_def;
    uint32_t itype, first, count, nb, pulled_ints;
    uint32_t binding[NVN_VERTEX_BUFFERS];
    /** @brief The Vulkan index type the uploaded indices have (8-bit indices are widened to 16 bits). */
    VkIndexType ivk;
    /**
     * @brief A primitive mode the host has no topology of (nvn_prim_expands; 0 for the others), drawn as the xcount
     * 32-bit indices nvn_prim_expand gives, with primitive restart (xrestart) and the provoking conventions of the
     * guest and the host.
     */
    uint32_t xmode, xcount;
    bool xrestart, xguest_last, xhost_last;
    /** @brief The restart index the game set (xrestart): compared in the width of the indices. */
    uint32_t xmarker;
    int32_t base;
    uint64_t iaddr, def_off, ioff;
    VkDeviceSize offs[NVN_VERTEX_BUFFERS], int_off[NVN_VERTEX_ATTRIBS];
    /** @brief The buffer each vertex stream and the indices are read from: an imported pool's, or the arena. */
    VkBuffer vbuf[NVN_VERTEX_BUFFERS], ibuf;
    VkDescriptorSet sets[3];
} draw_data;

VkBuffer nvn_draw_pool_span(uint64_t addr, uint64_t n, uint64_t align, VkDeviceSize *off)
{
    void *buf;
    uint64_t o;
    if (!n || !nvn_guest_buffer(nvn_gpu_guest(addr), n, &buf, &o) || o % align)
        return NULL;
    *off = o;
    return (VkBuffer)buf;
}

void nvn_vertex_divisors(pipe_key *k, uint32_t base, bool split)
{
    uint32_t original = k->nbind, keep = 0;
    for (uint32_t i = 0; i < original; ++i) {
        nvn_vertex_binding b = k->bind[i];
        if (b.divisor <= 1 || (!split && b.divisor <= g.max_vertex_divisor && (!base || g.divisor_first_instance))) {
            k->bind[keep++] = b;
            continue;
        }
        for (uint32_t j = 0; j < k->nattr; ++j) {
            VkVertexInputAttributeDescription *a = &k->attr[j];
            if (a->binding != b.binding)
                continue;
            uint32_t n = k->nint++;
            k->ints[n].stream = b.binding;
            k->ints[n].stride = b.stride;
            k->ints[n].offset = a->offset;
            k->ints[n].format = a->format;
            k->ints[n].per_instance = b.divisor;
            a->binding = NVN_VERTEX_BUFFERS + n;
            a->offset = 0;
        }
    }
    if (keep != original) {
        memset(k->bind + keep, 0, (original - keep) * sizeof k->bind[0]);
        k->nbind = keep;
        for (uint32_t j = 0; j < k->nint; ++j)
            if (!integer_format(k->ints[j].format))
                k->bind[k->nbind++] = (nvn_vertex_binding){ NVN_VERTEX_BUFFERS + j, 16, 1 };
    }
}

static uint32_t vertex_pull_state(const nvn_gfx *st, const module *vs, pipe_key *k, fixed_push *fp)
{
    if (!g.bda || !vs->vertex_pulls || !k->nint || nvn_vk_range_worker())
        return 0;
    uint32_t streams[VERTEX_PULL_SLOTS], bias[VERTEX_PULL_SLOTS], used = 0, pulled = 0;
    fp->instance_base = st->inst_base;
    for (uint32_t j = 0; j < k->nint && k->nspec[0] < MAX_SPECS; ++j) {
        if (!integer_format(k->ints[j].format))
            continue;
        uint32_t b = NVN_VERTEX_BUFFERS + j, a = 0;
        while (a < k->nattr && k->attr[a].binding != b)
            ++a;
        if (a == k->nattr || !(vs->vertex_pulls & (1u << k->attr[a].location)))
            continue;
        uint32_t stream = k->ints[j].stream, slot = 0;
        while (slot < used && streams[slot] != stream)
            ++slot;
        if (slot == VERTEX_PULL_SLOTS || k->ints[j].offset > UINT16_MAX)
            continue;
        if (slot == used) {
            uint64_t start = st->vb[stream].addr, length = st->vb[stream].size;
            if (!start || !length || length > UINT32_MAX - 3u || length > UINT64_MAX - start ||
                !nvn_gpu_mapped(start, length))
                continue;
            void *buffer;
            uint64_t guest = nvn_gpu_guest(start), offset, before, rest;
            if (!nvn_guest_buffer_rest(guest, &buffer, &offset, &before, &rest) || !buffer)
                continue;
            bias[slot] = offset & 3u;
            uint64_t span = (length + bias[slot] + 3) & ~3ull;
            if (before < bias[slot] || rest < span - bias[slot])
                continue;
            if (g.sparse_mirrors && nvn_mirror_buffer(buffer) &&
                !nvn_mirror_resident(buffer, guest - bias[slot], span))
                continue;
            VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer };
            uint64_t base = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
            if (!base || (base & 3u) || offset > UINT64_MAX - base || length > UINT64_MAX - (base + offset))
                continue;
            uint64_t addr = base + offset - bias[slot];
            fp->vertex_ranges[slot] = (nvn_vertex_range){ { (uint32_t)addr, (uint32_t)(addr >> 32) },
                                                         k->ints[j].stride, (uint32_t)length + bias[slot] };
            fp->divisors[slot] = k->ints[j].per_instance;
            streams[used++] = stream;
        }
        uint32_t spec = nvn_vertex_pull_spec(k->ints[j].format, slot, k->ints[j].offset + bias[slot]);
        if (!spec)
            continue;
        uint32_t n = k->nspec[0]++;
        k->spec_map[0][n] = (VkSpecializationMapEntry){ VERTEX_PULL_SPEC + k->attr[a].location, 4 * n, 4 };
        k->spec[0][n] = spec;
        pulled |= 1u << j;
        for (uint32_t i = 0; i < k->nbind; ++i)
            if (k->bind[i].binding == b)
                k->bind[i].stride = 0;
    }
    if (pulled)
        nvn_spec_sort(&k->nspec[0], k->spec_map[0], k->spec[0]);
    return pulled;
}

static uint32_t vertex_width(VkFormat f)
{
    if (f >= VK_FORMAT_R8_UNORM && f < VK_FORMAT_R8G8B8_UNORM)
        return f < VK_FORMAT_R8G8_UNORM ? 1 : 2;
    if (f >= VK_FORMAT_R8G8B8_UNORM && f <= VK_FORMAT_A2B10G10R10_SINT_PACK32)
        return f < VK_FORMAT_R8G8B8A8_UNORM ? 3 : 4;
    if (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16G16B16A16_SFLOAT)
        return 2 * (1 + (f - VK_FORMAT_R16_UNORM) / 7);
    if (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT)
        return 4 * (1 + (f - VK_FORMAT_R32_UINT) / 3);
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
        return 4;
    if ((f >= VK_FORMAT_R4G4B4A4_UNORM_PACK16 && f <= VK_FORMAT_A1R5G5B5_UNORM_PACK16) ||
        f == VK_FORMAT_A4B4G4R4_UNORM_PACK16 || f == (VkFormat)1000470000)
        return 2;
    return 0;
}

static int stage_integer(replay *r, uint32_t s, uint32_t offset, uint32_t stride, VkFormat format, uint64_t n,
                         uint32_t divisor, uint64_t *off)
{
    const nvn_gfx *st = r->st;
    if (!n) {
        const uint32_t zero[4] = { 0 };
        return nvn_vk_upload_bytes(r, zero, sizeof zero, 0, 16, off) ? RL_OK : nvn_vk_stop(r, "the upload arena is full");
    }
    uint32_t comps, bytes;
    bool sign;
    bool integer = integer_layout(format, &comps, &bytes, &sign);
    uint32_t width = integer ? comps * bytes : vertex_width(format);
    if (!width || (!integer && divisor < 2))
        return nvn_vk_stop(r, "invalid vertex attribute format %u", (unsigned)format);
    /* Prove the last element fits before multiplying, allocating or making a
     * pointer. A zero stride reads the same element for every instance. */
    uint64_t first_end = (uint64_t)offset + width, size = st->vb[s].size;
    uint64_t last = n - 1;
    if (divisor > 1 && last >= st->inst_base)
        last = st->inst_base + (last - st->inst_base) / divisor;
    if (first_end > size || (stride && last > (size - first_end) / stride) || n > SIZE_MAX / 16)
        return nvn_vk_stop(r, "integer vertex attribute exceeds stream %u", s);
    uint64_t span = first_end + last * stride;
    if (!nvn_gpu_mapped(st->vb[s].addr, span))
        return nvn_vk_stop(r, "integer vertex attribute in stream %u is outside its pool", s);
    uint64_t guest = nvn_gpu_guest(st->vb[s].addr);
    if (span > UINT64_MAX - guest || !nvn_vk_reading_guest(guest, span))
        return nvn_vk_stop(r, "cannot read integer vertex attribute in stream %u", s);
    const uint8_t *attr = nvn_rd("integer vertex attributes", r->mem, guest, span);
    if (!attr)
        return RL_PENDING;
    if (!integer) {
        uint8_t *dst = nvn_vk_reserve_upload(r, n * 16, 16, off);
        if (!dst)
            return nvn_vk_stop(r, "the upload arena is full");
        for (uint64_t i = st->inst_base; i < n; ++i) {
            uint64_t src = st->inst_base + (i - st->inst_base) / divisor;
            memcpy(dst + i * 16, attr + offset + src * stride, width);
        }
        return RL_OK;
    }
    uint32_t *w = malloc(n * 16);
    if (!w)
        return nvn_vk_stop(r, "out of memory expanding an integer vertex attribute");
    nvn_expand_integer(attr + offset, stride, format, last + 1, w);
    if (divisor > 1) {
        for (uint64_t i = n; i-- > st->inst_base + 1ull;) {
            uint64_t src = st->inst_base + (i - st->inst_base) / divisor;
            memcpy(w + 4 * i, w + 4 * src, 16);
        }
    }
    bool ok = nvn_vk_upload_bytes(r, w, n * 16, 0, 16, off);
    free(w);
    if (!ok)
        return nvn_vk_stop(r, "the upload arena is full");
    return RL_OK;
}

int nvn_draw_stage_integer(replay *r, uint32_t s, uint32_t offset, uint32_t stride, VkFormat format, uint64_t n,
                           uint64_t *off)
{
    return stage_integer(r, s, offset, stride, format, n, 0, off);
}

/** @brief Puts a draw's vertices, indices and constant banks into the batch being recorded (an nvn_vk_stage step). */
static int stage_vertices(replay *r, void *arg)
{
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_MIRROR);
    draw_data *dd = arg;
    const pipe_key *kp = dd->k;
    const nvn_gfx *st = r->st;
    if (!nvn_vk_range_worker())
        rl_gpumem_command();
    bool indexed = dd->indexed;
    uint32_t itype = dd->itype, first = dd->first, count = dd->count;
    int32_t base = dd->base;
    dd->nb = 0;
    dd->has_def = false;
    uint32_t streams[NVN_VERTEX_BUFFERS], nstreams = nvn_draw_vertex_streams(kp, streams);
    for (uint32_t i = 0; i < nstreams; i++) {
        uint32_t s = streams[i];
        uint64_t off;
        if (s == DEFAULT_BINDING && !st->vb[s].addr && default_stream(kp)) {
            static const float one[4] = { 0, 0, 0, 1 };
            if (!nvn_vk_upload_bytes(r, (const uint8_t *)one, sizeof one, 0, 16, &off))
                return nvn_vk_stop(r, "the upload arena is full");
            dd->def_off = off;
            dd->has_def = true;
            continue;
        }
        uint32_t bytes = nvn_vertex_stream_bytes(st->vb[s].addr, nvn_gpu_mapped(st->vb[s].addr, st->vb[s].size));
        if (bytes == NVN_STREAM_UNBOUND)
            return nvn_vk_stop(r, "vertex stream %u has no buffer bound", s);
        if (bytes == NVN_STREAM_ZEROS) {
            if (NVN_OWNER("an unmapped vertex stream"))
                return RL_PENDING;
            (void)rl_report_unknown(0x4e564e5354524d5aull ^ st->vb[s].addr, "nvn",
                                    "vertex stream %u reads 0x%llx bytes at 0x%llx, which no memory pool holds any "
                                    "more: it reads zeros",
                                    s, (unsigned long long)st->vb[s].size, (unsigned long long)st->vb[s].addr);
            uint8_t *zero = calloc(1, st->vb[s].size ? st->vb[s].size : 16);
            bool ok = zero && nvn_vk_upload_bytes(r, zero, st->vb[s].size ? st->vb[s].size : 16, 0, 16, &off);
            free(zero);
            if (!ok)
                return nvn_vk_stop(r, "the upload arena is full");
            dd->binding[dd->nb] = s;
            dd->vbuf[dd->nb] = nvn_vk_arena_buf();
            dd->offs[dd->nb++] = off;
            continue;
        }
        VkDeviceSize po;
        VkBuffer pb = nvn_draw_pool_span(st->vb[s].addr, st->vb[s].size, 4, &po);
        if (pb) {
            off = po;
            nvn_memrep_bind(st->vb[s].addr, st->vb[s].size, RL_GPUMEM_LOAD);
        } else if (!nvn_vk_upload(r, st->vb[s].addr, st->vb[s].size, 0, 16, &off))
            return nvn_vk_stop(r, "the upload arena is full");
        dd->binding[dd->nb] = s;
        dd->vbuf[dd->nb] = pb ? pb : nvn_vk_arena_buf();
        dd->offs[dd->nb++] = off;
    }
    /* draw_record checked the full mapped range; compute geometry only takes subruns of it. */
    uint64_t index_guest = 0, index_bytes = 0;
    uint32_t index_width = 0;
    if (indexed) {
        if (itype > 2)
            return nvn_vk_stop(r, "index type %u", itype);
        index_width = 1u << itype;
        index_bytes = (uint64_t)count * index_width;
        index_guest = nvn_gpu_guest(dd->iaddr);
    }
    dd->ibuf = nvn_vk_arena_buf();
    if (dd->xmode) {
        const void *src = NULL;
        if (indexed) {
            if (!nvn_vk_reading_guest(index_guest, index_bytes))
                return nvn_vk_stop(r, "the host device failed a submit");
            src = nvn_rd("indices of a draw made a list", r->mem, index_guest, index_bytes);
            if (!src)
                return RL_PENDING;
        }
        uint64_t most = nvn_prim_expand_max(count);
        uint32_t *list = malloc(most ? (size_t)most * 4 : 4);
        if (!list)
            return nvn_vk_stop(r, "out of memory making a list of %u vertices of primitive %u", count, dd->xmode);
        dd->xcount = nvn_prim_expand_marker(dd->xmode, src, itype, count, dd->xrestart, dd->xmarker, dd->xguest_last,
                                            dd->xhost_last, list);
        bool ok = nvn_vk_upload_bytes(r, (const uint8_t *)list, dd->xcount ? (uint64_t)dd->xcount * 4 : 4, 0, 16,
                                      &dd->ioff);
        free(list);
        if (!ok)
            return nvn_vk_stop(r, "the upload arena is full");
        dd->ivk = VK_INDEX_TYPE_UINT32;
    } else if (indexed) {
        if (itype == 0) {
            if (!nvn_vk_reading_guest(index_guest, index_bytes))
                return nvn_vk_stop(r, "the host device failed a submit");
            const uint8_t *narrow = nvn_rd("8-bit indices to widen", r->mem, index_guest, index_bytes);
            if (!narrow)
                return RL_PENDING;
            uint16_t *wide = malloc(count ? (size_t)count * 2 : 2);
            if (!wide)
                return nvn_vk_stop(r, "out of memory widening %u 8-bit indices", count);
            nvn_widen_indices(narrow, count, kp->primitive_restart, st->restart_index, wide);
            bool ok = nvn_vk_upload_bytes(r, wide, (uint64_t)count * 2, 0, 16, &dd->ioff);
            free(wide);
            if (!ok)
                return nvn_vk_stop(r, "the upload arena is full");
            dd->ivk = VK_INDEX_TYPE_UINT16;
        } else if (kp->primitive_restart && (st->restart_index & nvn_index_mask(itype)) != nvn_index_mask(itype)) {
            /* the host restarts only at all ones: rewrite the game's marker to it, as 32-bit indices so that a real
             * 0xffff half-word index stays a vertex */
            if (!nvn_vk_reading_guest(index_guest, index_bytes))
                return nvn_vk_stop(r, "the host device failed a submit");
            const void *raw = nvn_rd("indices with a restart index to rewrite", r->mem, index_guest, index_bytes);
            uint32_t *wide = nvn_vk_reserve_upload(r, (uint64_t)count * 4, 16, &dd->ioff);
            if (!wide)
                return nvn_vk_stop(r, "the upload arena is full");
            if (!nvn_restart_rewrite(raw, itype, count, st->restart_index, wide))
                return nvn_vk_stop(r, "restart index 0x%x in a draw that also has the index 0xffffffff", st->restart_index);
            dd->ivk = VK_INDEX_TYPE_UINT32;
        } else {
            VkDeviceSize po;
            VkBuffer pb = nvn_draw_pool_span(dd->iaddr, index_bytes, index_width, &po);
            if (pb) {
                dd->ibuf = pb;
                dd->ioff = po;
                nvn_memrep_bind(dd->iaddr, index_bytes, RL_GPUMEM_LOAD);
            } else if (!nvn_vk_upload(r, dd->iaddr, index_bytes, 0, 16, &dd->ioff)) {
                return nvn_vk_stop(r, "the upload arena is full");
            }
            dd->ivk = itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        }
    }
    uint32_t cpu_ints = 0;
    for (uint32_t j = 0; j < kp->nint; ++j)
        if (!(dd->pulled_ints & (1u << j)))
            cpu_ints |= 1u << j;
    if (dd->pulled_ints) {
        static const uint32_t dummy[4] = { 0 };
        uint64_t off;
        if (!nvn_vk_upload_bytes(r, (const uint8_t *)dummy, sizeof dummy, 0, 16, &off))
            return nvn_vk_stop(r, "the upload arena is full");
        for (uint32_t j = 0; j < kp->nint; ++j) {
            if (dd->pulled_ints & (1u << j)) {
                uint32_t s = kp->ints[j].stream;
                dd->int_off[j] = off;
                nvn_memrep_bind(st->vb[s].addr, st->vb[s].size, RL_GPUMEM_LOAD);
            }
        }
    }
    if (cpu_ints) {
        bool per_vertex = false;
        for (uint32_t j = 0; j < kp->nint; ++j)
            if ((cpu_ints & (1u << j)) && !kp->ints[j].per_instance)
                per_vertex = true;
        uint64_t nv = per_vertex ? (uint64_t)first + count : 0;
        if (indexed && per_vertex) {
            if (!nvn_vk_reading_guest(index_guest, index_bytes))
                return nvn_vk_stop(r, "the host device failed a submit");
            const uint8_t *ip = nvn_rd("indices scanned", r->mem, index_guest, index_bytes);
            if (!ip)
                return RL_PENDING;
            int64_t hi = -1;
            uint32_t last = st->restart_index & nvn_index_mask(itype);
            for (uint32_t i = 0; i < count; i++) {
                uint32_t x = nvn_index_load(ip, itype, i);
                /* The host list may already be split, but ip still holds guest indices. */
                bool restart = st->primitive_restart && x == last;
                if (!restart && (int64_t)x + base > hi)
                    hi = (int64_t)x + base;
            }
            nv = (uint64_t)(hi + 1);
        }
        if (nv > (16u << 20))
            return nvn_vk_stop(r, "a draw reads %llu vertices of an integer attribute", (unsigned long long)nv);
        for (uint32_t j = 0; j < kp->nint; j++) {
            if (!(cpu_ints & (1u << j)))
                continue;
            uint32_t s = kp->ints[j].stream;
            if (!st->vb[s].addr)
                return nvn_vk_stop(r, "vertex stream %u has no buffer bound", s);
            uint64_t n = kp->ints[j].per_instance ? (uint64_t)st->inst_base + st->inst_count : nv;
            int rc = stage_integer(r, s, kp->ints[j].offset, kp->ints[j].stride, kp->ints[j].format, n,
                                   kp->ints[j].per_instance, &dd->int_off[j]);
            if (rc != RL_OK)
                return rc;
        }
    }
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_STREAMS);
    return RL_OK;
}

static int stage_draw(replay *r, void *arg)
{
    int rc = stage_vertices(r, arg);
    if (rc != RL_OK)
        return rc;
    draw_data *dd = arg;
    return write_constants(r, dd->mods, 0, d.set_layout, dd->sets);
}

#ifdef NVN_INDEX_TEST
int nvn_test_vertex_stage(replay *r, pipe_key *k, uint32_t push[32], uint64_t indices, uint32_t mask)
{
    fixed_push fp = { 0 };
    module vs = { .inputs = 1, .vertex_pulls = mask };
    int rc = vertex_state(r, &vs, k, &fp);
    if (rc != RL_OK)
        return rc;
    nvn_vertex_divisors(k, r->st->inst_base, false);
    draw_data dd = { .k = k, .indexed = true, .iaddr = indices, .itype = 2, .count = 2,
                     .pulled_ints = vertex_pull_state(r->st, &vs, k, &fp) };
    memcpy(push, &fp, sizeof fp);
    rc = nvn_vk_stage(r, stage_vertices, &dd, "a vertex staging test");
    if (rc == RL_OK && k->nint && !integer_format(k->ints[0].format)) {
        for (uint32_t i = 0; i < r->st->inst_count && i < 8; ++i)
            push[i] = rl_ld32(g.arena.map, dd.int_off[0] + 16ull * (r->st->inst_base + i));
    }
    return rc;
}
#endif

/**
 * @brief Whether draws run now: nvnCommandBufferSetRenderEnable(false) skips them, and a conditional render enable
 * runs them when the two 64-bit counter values at its address (a ReportCounter pair, 16 bytes apart) are equal or
 * unequal. The values are read after the host device finished what was recorded, the way the GPU reads them when the
 * draw reaches it, so a counter the GPU wrote earlier in the stream counts. The wait is skipped when nothing recorded or
 * in flight can still write the 32 bytes (no report due there and no write range of the device's work covers them):
 * guest memory then already holds what the GPU will read.
 */
/** @brief Why conditional render waited: which of its two words a pending report writes, how many draws it counts. */
static struct {
    uint64_t n, storage, both, first, second, none, zero_draws, typed[4], known;
    /** @brief Of the waits on a pending report on the first word only: the second word's value known 0, known other,
     * not known; and the first report's query slots since its reset: 1, 2-8, more or no reset in the batch. */
    uint64_t other_zero, other_val, other_unknown, slots1, slots8, slots_more;
} cw;

/** @brief Device-decided conditions per present, and check mode's comparisons with the waiting path. */
static struct {
    uint64_t gpu, checked, mismatched;
    /** @brief Decided on the device from the pair in guest memory behind a batch in flight (nvn_counters_cond_mem). */
    uint64_t mem;
    /** @brief Waits left: by the caller that cannot gate on the device, the other word not known, and by
     * nvn_counters_cond_why. */
    uint64_t cpu_caller, other_unknown, why[8];
} cgs;

bool nvn_draw_cond_known_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_COND_KNOWN");
        on = !(e && *e == '0');
    }
    return on;
}

/** @brief RELIFT_NVN_COND_KNOWN=0: conditional render waits for every pending report it reads (the path before). */
static bool cond_known_on(void) { return nvn_draw_cond_known_on(); }

static void cond_wait_note(const uint8_t *mem, uint64_t at, bool due)
{
    if (NVN_OWNER("shared draw diagnostics"))
        return;
    cw.n++;
    if (!due) {
        cw.storage++;
        return;
    }
    uint32_t t0, t1;
    int32_t s0, s1;
    int a = nvn_counters_pending_report(at, &t0, &s0), b = nvn_counters_pending_report(at + 16, &t1, &s1);
    if (a && b)
        cw.both++;
    else if (a)
        cw.first++;
    else if (b)
        cw.second++;
    else
        cw.none++;
    if ((!a || s0 == 0) && (!b || s1 == 0) && (a || b))
        cw.zero_draws++;
    if (a && !b) {
        uint64_t v1 = 0;
        int k = nvn_counters_known(at + 16, &v1);
        if (k == 0) {
            if (nvn_vk_unsettled(at + 16, 8))
                k = -1;
            else
                v1 = rl_ld64(nvn_rd("conditional render report (wait note)", mem, at + 16, 8), 0);
        }
        cw.other_unknown += k < 0;
        cw.other_zero += k >= 0 && v1 == 0;
        cw.other_val += k >= 0 && v1 != 0;
        cw.slots1 += s0 == 1;
        cw.slots8 += s0 > 1 && s0 <= 8;
        cw.slots_more += s0 > 8 || s0 < 0;
    }
    cw.typed[a ? (t0 < 3 ? t0 : 3) : 0]++;
}

void nvn_draw_cond_report(double frames)
{
    uint64_t declined = 0;
    for (int i = 0; i < 8; i++)
        declined += cgs.why[i];
    if (frames > 0 && cgs.mem)
        rl_log(RL_LOG_INFO, "nvn", "conditional render on the device from guest memory behind a batch in flight: %.1f per present",
               cgs.mem / frames);
    cgs.mem = 0;
    if (frames > 0 && (cgs.gpu || cgs.cpu_caller || cgs.other_unknown || declined)) {
        rl_log(RL_LOG_INFO, "nvn",
               "conditional render on the device: %.1f per present; checked %llu, %llu mismatched the waiting path; "
               "left waiting per present: caller cannot gate %.1f, other word unknown %.1f, declined: no support "
               "%.1f, report not in the batch recorded %.1f, overlap %.1f, not samples passed %.1f, reset or slots "
               "%.1f, ring full %.1f",
               cgs.gpu / frames, (unsigned long long)cgs.checked, (unsigned long long)cgs.mismatched,
               cgs.cpu_caller / frames, cgs.other_unknown / frames, cgs.why[1] / frames, cgs.why[2] / frames,
               cgs.why[3] / frames, cgs.why[4] / frames, cgs.why[5] / frames, cgs.why[6] / frames);
        cgs.gpu = cgs.cpu_caller = cgs.other_unknown = 0;
        memset(cgs.why, 0, sizeof cgs.why);
    }
    if ((!cw.n && !cw.known) || frames <= 0)
        return;
    rl_log(RL_LOG_INFO, "nvn",
           "conditional render: %.1f per present read pending reports of known value with no wait; waits per present: %.1f; %.1f a storage write, report on both words %.1f, first only %.1f, "
           "second only %.1f, neither (claimed completion) %.1f; %.1f with no draw counted since a reset in the batch; "
           "first word's type 0/1/2/other %.1f/%.1f/%.1f/%.1f",
           cw.known / frames, cw.n / frames, cw.storage / frames, cw.both / frames, cw.first / frames, cw.second / frames, cw.none / frames,
           cw.zero_draws / frames, cw.typed[0] / frames, cw.typed[1] / frames, cw.typed[2] / frames, cw.typed[3] / frames);
    rl_log(RL_LOG_INFO, "nvn",
           "conditional render waits on the first word's report: other word known 0 %.1f, known other %.1f, unknown "
           "%.1f; report's query slots since reset 1: %.1f, 2-8: %.1f, more or no reset: %.1f",
           cw.other_zero / frames, cw.other_val / frames, cw.other_unknown / frames, cw.slots1 / frames,
           cw.slots8 / frames, cw.slots_more / frames);
    memset(&cw, 0, sizeof cw);
}

/**
 * @brief Whether a samples-passed condition is decided on the device, with no wait (on; with the early hand-off of
 * recorded work it measured 19.6 ms a frame against 21.6 in one indoor scene). RELIFT_NVN_COND_GPU=0 waits, for a
 * measurement; check decides both ways and compares.
 */
static int cond_gpu_mode(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_COND_GPU", &on, &is_ab);
}

void nvn_cond_begin(const nvn_gfx *st)
{
    if (!st->cond_buf || NVN_OWNER("an unrecordable device predicate"))
        return;
    struct {
        VkStructureType sType;
        const void *pNext;
        VkBuffer buffer;
        VkDeviceSize offset;
        uint32_t flags;
    } bi = { (VkStructureType)1000081002, NULL, st->cond_buf, st->cond_off, 0 };
    g.begin_cond(g.cb, &bi);
}

void nvn_cond_end(const nvn_gfx *st)
{
    if (st->cond_buf && !NVN_OWNER("an unrecordable device predicate"))
        g.end_cond(g.cb);
}

static int render_enabled(replay *r, bool *run, bool gpu);

int nvn_draw_render_enabled(replay *r, bool *run) { return render_enabled(r, run, false); }

int nvn_draw_render_enabled_gpu(replay *r, bool *run) { return render_enabled(r, run, true); }

static int render_enabled(replay *r, bool *run, bool gpu)
{
    nvn_gfx *st = r->st;
    *run = true;
    st->cond_buf = NULL;
    if (nvn_vk_lost_text()) {
        /* No counter will be written again: stop with the device-lost report instead of reading the pair. */
        *run = false;
        return nvn_vk_stop(r, "a conditional render after the host device was lost");
    }
    if (st->render_mode == NVN_RENDER_ALWAYS)
        return RL_OK;
    if (st->render_mode == NVN_RENDER_NEVER) {
        *run = false;
        return RL_OK;
    }
    uint64_t at = nvn_gpu_guest(st->render_addr);
    bool due = nvn_counters_report_due(at, 32), unsettled = !due && nvn_vk_unsettled(at, 32);
    /* Do not allocate a global device predicate for a range that must replay in place. */
    if ((due || unsettled) && nvn_vk_range_worker())
        return nvn_vk_range_fail("a conditional render with unsettled reports");
    const uint8_t *p = nvn_rd("conditional render reports", r->mem, at, 32);
    if (!p)
        return RL_PENDING;
    if (nvn_vk_range_worker()) {
        /* The worker already refused both pending sources above. */
        *run = (rl_ld64(p, 0) == rl_ld64(p, 16)) == (st->render_mode == NVN_RENDER_IF_EQUAL);
        return RL_OK;
    }
    uint64_t v[2] = { 0, 0 };
    bool known = false;
    if (due && cond_known_on()) {
        /* Each compared value is either written by a pending report whose value is known now, or by nothing pending
         * (guest memory as it is): then the condition is the GPU's without waiting for it. */
        known = true;
        for (uint32_t w = 0; w < 2 && known; w++) {
            int k = nvn_counters_known(at + 16 * w, &v[w]);
            if (k < 0 || (k == 0 && nvn_vk_unsettled(at + 16 * w, 8)))
                known = false;
            else if (k == 0)
                v[w] = rl_ld64(p, 16 * w);
        }
        if (known)
            cw.known++;
    }
    int mode = due && !known && gpu ? cond_gpu_mode() : 0;
    if (due && !known && !gpu)
        cgs.cpu_caller++;
    if (mode) {
        /* The second counter known (a pending report of known value, or memory nothing pending writes) and the first
         * a samples-passed report pending in this batch: the device decides, in stream order, with no wait. */
        uint64_t other = 0;
        int k = nvn_counters_known(at + 16, &other);
        bool ok = k > 0 || (k == 0 && !nvn_counters_report_due(at + 16, 8) && !nvn_vk_unsettled(at + 16, 8));
        if (k == 0)
            other = rl_ld64(p, 16);
        VkBuffer pb = NULL;
        uint64_t po = 0;
        bool dec = ok && nvn_counters_cond_gpu(at, other, st->render_mode == NVN_RENDER_IF_EQUAL, &pb, &po);
        if (!dec && nvn_vk_lost_text())
            return nvn_vk_stop(r, "checking a conditional render");
        if (!ok)
            cgs.other_unknown++;
        else if (!dec)
            cgs.why[nvn_counters_cond_why & 7]++;
        if (dec) {
            cgs.gpu++;
            if (mode != 2 || nvn_vk_bound_on()) {
                st->cond_buf = pb;
                st->cond_off = po;
                uint64_t seen[3] = { st->render_addr, UINT64_MAX, other };
                nvn_trace_order("render", "conditional render on the device", r->queue, r->submit, r->pos, seen, 3,
                                true, true);
                return RL_OK;
            }
            if (!nvn_vk_flush(r))
                return nvn_vk_stop(r, "the host device failed a submit");
            bool cpu = (rl_ld64(p, 0) == rl_ld64(p, 16)) == (st->render_mode == NVN_RENDER_IF_EQUAL);
            uint32_t w = nvn_counters_cond_word(po);
            cgs.checked++;
            if ((w == 1) != cpu || w > 1) {
                if (cgs.mismatched++ < 10)
                    rl_log(RL_LOG_WARN, "nvn",
                           "conditional render check: the device's predicate %u, the waiting path's %d (counters "
                           "0x%llx and 0x%llx at 0x%llx)",
                           w, cpu, (unsigned long long)rl_ld64(p, 0), (unsigned long long)rl_ld64(p, 16),
                           (unsigned long long)at);
            }
        }
    }
    /* No report pending writes the pair, but a batch in flight may: the device reads both from the pool after that
     * batch and decides, with no wait. */
    if (unsettled && gpu && nvn_counters_cond_mem(at, st->render_mode == NVN_RENDER_IF_EQUAL, &st->cond_buf, &st->cond_off)) {
        cgs.mem++;
        uint64_t seen[3] = { st->render_addr, UINT64_MAX, UINT64_MAX };
        nvn_trace_order("render", "conditional render on the device from memory", r->queue, r->submit, r->pos, seen, 3,
                        true, true);
        return RL_OK;
    }
    if ((due || unsettled) && !known)
        cond_wait_note(r->mem, at, due);
    /* RELIFT_NVN_BOUND: the counters are taken as guest memory holds them now, without the device's pending reports. */
    if ((due || unsettled) && !known && nvn_vk_bound_on() && !nvn_vk_bound_keeps("nvn_draw.c: conditional render counters")) {
        nvn_vk_bound_skip("nvn_draw.c: conditional render counters");
    } else if ((due || unsettled) && !known && !nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    if (!known) {
        v[0] = rl_ld64(p, 0);
        v[1] = rl_ld64(p, 16);
    }
    bool equal = v[0] == v[1];
    *run = equal == (st->render_mode == NVN_RENDER_IF_EQUAL);
    uint64_t seen[3] = { st->render_addr, v[0], v[1] };
    nvn_trace_order("render", "conditional render", r->queue, r->submit, r->pos, seen, 3, *run, true);
    return RL_OK;
}

/**
 * @brief Finds the translation of the program bound to stage s (none leaves mods[s] NULL), checks what it reads,
 * binds its textures and notes its module and specialization constants in k.
 */
/**
 * @brief The input primitive name of the translation a geometry program needs after a draw of primitive mode (the GPU
 * takes it from the draw, not the program): NULL for triangles, the program's own key, and for a mode no geometry
 * program takes (*ok false).
 */
static const char *gs_input_name(uint32_t mode, bool *ok)
{
    *ok = true;
    switch (mode) {
    case 0: return "points";
    case 1:
    case NVN_DRAW_LINE_LOOP:
    case 3: return "lines";
    case NVN_DRAW_TRIANGLES:
    case NVN_DRAW_TRIANGLE_STRIP:
    case NVN_DRAW_QUADS:
    case NVN_DRAW_QUAD_STRIP:
    case NVN_DRAW_POLYGON:
    case NVN_DRAW_TRIANGLE_FAN: return NULL;
    case 10:
    case 11: return "lines adjacency";
    case 12:
    case 13: return "triangles adjacency";
    default: *ok = false; return NULL;
    }
}

bool nvn_draw_geometry_input_ok(uint32_t mode)
{
    bool ok;
    gs_input_name(mode, &ok);
    return ok;
}

/** @brief The geometry program at code translated for the input primitive of a draw of primitive mode. */
static module *geometry_of(replay *r, uint64_t code, uint32_t mode)
{
    module *m = module_of(r, code, 2);
    bool ok;
    const char *name = gs_input_name(mode, &ok);
    if (!m || !ok || !name)
        return m;
    char key[65], why[200];
    nvn_shader_gs_key(name, m->key, key);
    module *v = nvn_module_get(key, 2, why, sizeof why);
    if (!v)
        nvn_vk_stop(r, "geometry program %s for %s input: %s", m->key, name, why);
    return v;
}

static int prepare_stage(replay *r, pipe_key *k, module **mods, uint32_t s, uint32_t mode)
{
    nvn_gfx *st = r->st;
    if (!st->code[s])
        return RL_OK;
    if (!(mods[s] = s == 2 ? geometry_of(r, st->code[s], mode) : module_of(r, st->code[s], (int)s)))
        return NVN_PENDING();
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_MODULE);
    if (mods[s]->user >> USER_BINDINGS)
        return nvn_vk_stop(r, "program %s reads constant bank c[%d], past the %u user banks the layer binds", mods[s]->key,
                           3 + __builtin_ctz(mods[s]->user >> USER_BINDINGS) + (int)USER_BINDINGS, USER_BINDINGS);
    if (mods[s]->other_sets)
        return nvn_vk_stop(r, "program %s uses a guest memory set, which draws do not bind yet", mods[s]->key);
    if (mods[s]->register_handles) {
        if (NVN_OWNER("register-sourced texture handles"))
            return RL_PENDING;
        handle_load_report();
        int src = sync_register_handles(r, mods[s], s);
        if (src != RL_OK)
            return src;
    }
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_TEX_SYNC);
    /* RELIFT_NVN_BANK2_COPY=written: the host copy of bank 2 is made again only after a write to bank 2 or when the
     * stage's program changed. Handles are read from bank 2 itself, so the words the same program rewrote with slots
     * last time are rewritten the same way, and every other word still holds the guest's bytes. */
    bool copy = !bank2_copy_written() || st->bank2_dirty & 1u << s || st->bank2_for[s] != mods[s]->id;
    if (copy) {
        memcpy(st->bank2_host[s], st->bank2[s], NVN_BANK2_BYTES);
        st->bank2_dirty &= ~(1u << s);
        st->bank2_for[s] = mods[s]->id;
    }
    int trc = bind_textures_from(r, mods[s], 2, st->bank2[s], st->bank2_host[s], NVN_BANK2_BYTES, &k->nspec[s],
                                 k->spec_map[s], k->spec[s], NVN_BANK2_IMAGES, NVN_BANK2_IMAGES + 8u * NVN_IMAGE_SLOTS);
    if (trc != RL_OK)
        return trc;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_TEX_BANK2);
    if (mods[s]->driver & 1u << 2)
        trc = nvn_separate_handles(r, s);
    if (trc != RL_OK)
        return trc;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_TEX_SEPARATE);
    trc = bind_user_textures(r, mods[s], s, &k->nspec[s], k->spec_map[s], k->spec[s]);
    if (trc != RL_OK)
        return trc;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_TEX_USER);
    trc = bind_handle_sources(r, mods[s], s, NULL, 0, NULL);
    if (trc != RL_OK)
        return trc;
    nvn_module_origin_spec(mods[s], &k->nspec[s], k->spec_map[s], k->spec[s]);
    nvn_spec_sort(&k->nspec[s], k->spec_map[s], k->spec[s]);
    k->mods[s] = mods[s]->id;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_TEXTURES);
    return RL_OK;
}


/**
 * @brief Checks that the host can run geometry program gs after a draw of primitive mode: the device has geometry
 * shaders, the host supports the viewport index if written, and the draw's primitives are ones a
 * geometry program takes (gs is already the translation for their input primitive, geometry_of).
 *
 * Not done yet: hosts without geometry shaders. MoltenVK on Apple GPUs (the M2) reports geometryShader false, so
 * every geometry draw stops there, and with it every transform feedback capture found so far, as each capturing
 * program is a geometry program. Running them there needs the geometry stage emulated (run as a compute pass
 * whose output the rasterizing draw reads).
 */
static int geometry_draw(replay *r, const module *gs, uint32_t mode)
{
    if (!g.geometry_shader && !gs->gs_row_words)
        return nvn_vk_stop(r, "geometry program %s: the host device has no geometry shaders", gs->key);
    if (gs->writes_viewport && !g.multi_viewport)
        return nvn_vk_stop(r, "geometry program %s needs multiViewport", gs->key);
    if (!nvn_draw_geometry_input_ok(mode))
        return nvn_vk_stop(r, "geometry program %s after primitive mode %u, which no geometry program takes", gs->key,
                           mode);
    static char seen[32][65];
    static uint32_t nseen;
    bool known = false;
    for (uint32_t i = 0; i < nseen && i < 32 && !known; i++)
        known = !strcmp(seen[i], gs->key);
    if (!known && !nvn_vk_range_worker()) {
        if (nseen < 32)
            snprintf(seen[nseen], sizeof seen[0], "%s", gs->key);
        nseen++;
        rl_log(RL_LOG_INFO, "nvn", "first draw of geometry program %.16s (primitive mode %u) run %s%s", gs->key, mode,
               gs->gs_row_words ? "as compute" : "natively", gs->xfb_record ? ", capturing" : "");
    }
    return RL_OK;
}

static void count_command(void);

/**
 * @brief RELIFT_NVN_CHECK_ADDRS: before a draw or dispatch, every storage buffer slot of its stages first to last (the
 * compute slots for NVN_STAGE_COMPUTE) whose range is not inside one current memory pool is logged once per program and
 * slot (nvn-check), with the program, stage, slot and range: an access through it reads or writes outside the pools.
 */
static void check_slots(const nvn_gfx *st, module *const *mods, uint32_t first, uint32_t last)
{
    if (nvn_vk_range_worker())
        return;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_CHECK_ADDRS");
        on = e && *e && strcmp(e, "0");
    }
    if (!on)
        return;
    static char seen[4096][24];
    static uint32_t nseen;
    for (uint32_t s = first; s <= last && s < NVN_STAGES; s++) {
        if (!mods[s])
            continue;
        for (uint32_t k = 0; k < NVN_STORAGE_SLOTS; k++) {
            uint64_t addr = s == NVN_STAGE_COMPUTE ? st->storage[k].addr : st->gstorage[s][k].addr;
            uint64_t size = s == NVN_STAGE_COMPUTE ? st->storage[k].size : st->gstorage[s][k].size;
            if (!addr || !size || nvn_gpu_mapped(addr, size))
                continue;
            char tag[24];
            snprintf(tag, sizeof tag, "%.8s:%u:%u", mods[s]->key, s, k);
            bool dup = false;
            for (uint32_t i = 0; i < nseen && !dup; i++)
                dup = !strcmp(seen[i], tag);
            if (dup)
                continue;
            if (nseen < 4096)
                memcpy(seen[nseen++], tag, sizeof tag);
            char where[512];
            nvn_gpu_describe(addr, where, sizeof where);
            rl_log(RL_LOG_WARN, "nvn-check", "present %llu: program %.8s stage %u storage slot %u at 0x%llx+0x%llx is not in one memory pool: %s",
                   (unsigned long long)g.presents, mods[s]->key, s, k, (unsigned long long)addr,
                   (unsigned long long)size, where);
        }
    }
}

/**
 * @brief What the graphics stages first to last (task and mesh included) of a draw may write: their global stores
 * (the written-page marks, or every mirror page for a program that stores through built addresses without marks:
 * nvn_mirror_written_all reads them all back after the batch), and their storage buffer slots, as written for the
 * mirror and the guest. With RELIFT_NVN_POOL_USE, the stages' uniform and storage buffers count as pool reads, and the
 * storage buffers of a storing program as pool writes.
 */
/** @brief Whether m reads texture handles from memory (an NVN_IFACE_BINDLESS record): a span check's wide case. */
static bool module_bindless(const module *m)
{
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (m->recs[i].kind == NVN_IFACE_BINDLESS)
            return true;
    return false;
}

/**
 * @brief The write set of a native task or mesh draw stage s of m whose built-address stores mesh_store_deferred kept
 * from the bind: the ranges its records give from the stage's c[0] (nvn_graphics_table) and c[1], or, when one cannot
 * be computed, the bind's rule (marked writes, else anywhere).
 */
static void mesh_store_ranges(replay *r, const nvn_gfx *st, const module *m, uint32_t s)
{
    uint8_t c0[NVN_GFX_C0_BYTES];
    nvn_graphics_table(st, s, c0);
    const nvn_consts *k = &st->consts[s];
    const uint8_t *c1 = store_c1(r, k);
    uint64_t lo[16], hi[16];
    uint32_t n = nvn_store_ranges(m, c0, NVN_GFX_C0_BYTES, c1, c1 ? k->size : 0, NULL, lo, hi, 16);
    for (uint32_t i = 0; n != UINT32_MAX && i < n; i++)
        if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
            n = UINT32_MAX;
    if (n == UINT32_MAX) {
        nvn_vk_mark_program(m->key, (int)s);
        nvn_vk_mark_store(store_marked(m));
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        nvn_draw_mirror_storage(m, lo[i], hi[i] - lo[i], NVN_MW_BASE);
        nvn_vk_mark_write_range(nvn_gpu_guest(lo[i]), hi[i] - lo[i]);
    }
}

void nvn_draw_mesh_store_ranges_at(replay *r, const nvn_gfx *st, const nvn_module *m, uint32_t s)
{
    mesh_store_ranges(r, st, m, s);
}

/** Order shader stores before staging any descriptors. A draw can be culled,
 * so even a single-word range is only a bound. The compute mesh helpers do
 * not use the native stage's banks; their address bounds cannot be reused. */
static bool graphics_reports(replay *r, module *const *mods, bool native)
{
    const nvn_gfx *st = r->st;
    if (!nvn_counters_have_reports())
        return true;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        const module *m = mods[s];
        if (!m)
            continue;
        if (m->global_store) {
            uint64_t lo[16], hi[16];
            uint32_t n = UINT32_MAX;
            const nvn_consts *k = &st->consts[s];
            if (native && (m->store_ranged || m->store_c1_word)) {
                const uint8_t *c1 = store_c1(r, k);
                if (m->store_c1_word && c1 && k->size >= 8) {
                    lo[0] = rl_ld64(c1, 0);
                    hi[0] = lo[0] + 4;
                    n = 1;
                } else if (m->store_ranged) {
                    uint8_t c0[NVN_GFX_C0_BYTES];
                    nvn_graphics_table(st, s, c0);
                    n = nvn_store_ranges(m, c0, sizeof c0, c1, c1 ? k->size : 0, NULL, lo, hi, 16);
                }
            }
            if (n == UINT32_MAX)
                return nvn_counters_store_range(r, 0, UINT64_MAX);
            for (uint32_t i = 0; i < n; i++) {
                if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
                    return nvn_counters_store_range(r, 0, UINT64_MAX);
                if (!nvn_counters_store_range(r, nvn_gpu_guest(lo[i]), hi[i] - lo[i]))
                    return false;
            }
        }
        for (uint32_t j = 0; m->stores_guest && j < NVN_STORAGE_SLOTS; j++) {
            uint64_t size = st->gstorage[s][j].size;
            if (size && !nvn_counters_store_range(r, nvn_gpu_guest(st->gstorage[s][j].addr), size))
                return false;
        }
    }
    return true;
}

static void mark_stage_writes(replay *r, const nvn_gfx *st, module *const *mods, uint32_t first, uint32_t last,
                              bool native)
{
    bool use = nvn_pool_use_on();
    for (uint32_t s = first; s <= last && s < NVN_STAGES; s++) {
        if (s == NVN_STAGE_COMPUTE || !mods[s])
            continue;
        if (!nvn_vk_range_worker() && rl_gpumem_on())
            memrep_anywhere(mods[s]);
        mirror_program(mods[s], s);
        if (s < 5 && mods[s]->global_store) {
            nvn_vk_mark_program(mods[s]->key, (int)s);
            nvn_vk_mark_store(store_marked(mods[s]));
        }
        if ((s == NVN_STAGE_TASK || s == NVN_STAGE_MESH) && mods[s]->global_store && store_deferred(mods[s], (int)s)) {
            /* the compute back end draws it through helpers whose banks are not the stage's: the bind's rule */
            if (native) {
                mesh_store_ranges(r, st, mods[s], s);
            } else {
                nvn_vk_mark_program(mods[s]->key, (int)s);
                nvn_vk_mark_store(store_marked(mods[s]));
            }
        }
        for (uint32_t j = 0; mods[s]->stores_guest && j < NVN_STORAGE_SLOTS; j++) {
            nvn_vk_mark_write_range(nvn_gpu_guest(st->gstorage[s][j].addr), st->gstorage[s][j].size);
            nvn_pool_stored(st->gstorage[s][j].addr);
        }
        if (!use)
            continue;
        nvn_pool_use_wide(mods[s]->pools, mods[s]->global_store);
        nvn_span_wide(false, false, module_bindless(mods[s]));
        for (uint32_t j = 0; j < NVN_UBO_SLOTS; j++)
            nvn_pool_use_read(st->ubo[s][j].addr, st->ubo[s][j].size);
        for (uint32_t j = 0; j < NVN_STORAGE_SLOTS; j++) {
            nvn_pool_use_read(st->gstorage[s][j].addr, st->gstorage[s][j].size);
            if (mods[s]->stores_guest)
                nvn_pool_use_write(st->gstorage[s][j].addr);
        }
    }
}
static void note_last(const char *kind, module *const *mods, uint32_t n);
static const char *last_text(void);
static bool trace_buffer(void);
static void trace_report(const replay *r, const char *key, uint32_t stage, uint32_t words);
static int shader_report(replay *r, const module *m, uint32_t stage, const char *what);
/** @brief Bytes of a command's name in a fault report (command_name). */
#define COMMAND_NAME 64u
static void command_name(char out[COMMAND_NAME], const char *kind, bool counted);
/**
 * @brief How a draw or dispatch uses the GPU trace buffer: not at all, only fault headers (read when their batch has
 * finished, see faults_note), or trace records (cleared before and reported after it, waiting for the device each time).
 */
typedef enum { TRACE_NONE, TRACE_FAULTS, TRACE_SYNC } trace_use;
static trace_use trace_use_of(module *const *mods, uint32_t first, uint32_t n);
static int faults_note(replay *r, module *const *mods, uint32_t first, uint32_t n, const char *what);
static int faults_check_present(replay *r);
/** @brief Bytes of the GPU trace buffer: room for a program of 16383 instructions. */
/** @brief Words of each stage's region of the GPU trace buffer (the translator's TRACE_STAGE_WORDS). */
#define TRACE_STAGE_WORDS (16u + 16u * 16384u)
/** @brief A stage header without trace slots is a mandatory shader fault channel. */
#define FAULT_WORDS(stage) ((stage) * TRACE_STAGE_WORDS + 16u)
/** @brief Word of the GPU trace buffer where the handle condition's texture id bitmap starts (the translator's TRACE_IDS_AT). */
#define TRACE_IDS_AT (NVN_STAGES * TRACE_STAGE_WORDS)
/** @brief Words of the texture id bitmap: a bit for each of the 2^20 texture ids (the translator's TRACE_IDS_WORDS). */
#define TRACE_IDS_WORDS (1u << 15)
/**
 * @brief Bytes of the GPU trace buffer: a region for each stage (vertex 0 to mesh 7), programs of up to 16383
 * instructions, then the texture id bitmap.
 */
#define TRACE_BUF_BYTES (4u * (TRACE_IDS_AT + TRACE_IDS_WORDS))

typedef struct state_memo {
    bool valid, xfb_on;
    draw_modes modes;
    const module *vs, *fs;
    uint32_t ncolor;
    rt color[MAX_RT], depth;
    uint8_t mid[offsetof(nvn_gfx, counter_acc) - offsetof(nvn_gfx, nattribs)];
    uint8_t tail[offsetof(nvn_gfx, xfb) - offsetof(nvn_gfx, depth_clamp)];
    pipe_key before, after;
    uint32_t scaled_unsigned, scaled_signed;
} state_memo;

static bool state_memo_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_STATE_MEMO", &on, &is_ab);
}

#define STATE_MEMO_WAYS 8u

/** @brief The memo entry for these inputs (valid when they matched one), or a slot to fill; NULL when the memo is off. */
static state_memo *state_memo_find(const nvn_gfx *st, const pipe_key *k, module *const *mods, draw_modes modes)
{
    if (!state_memo_on() || st->shading.image)
        return NULL;
    static _Thread_local state_memo *ways;
    static _Thread_local uint32_t next;
    if (!ways && !(ways = calloc(STATE_MEMO_WAYS, sizeof *ways)))
        return NULL;
    for (uint32_t i = 0; i < STATE_MEMO_WAYS; i++) {
        state_memo *m = &ways[i];
        if (m->valid && m->xfb_on == st->xfb.on && m->modes.origin == modes.origin &&
            m->modes.negative_one_to_one == modes.negative_one_to_one &&
            m->vs == mods[0] && m->fs == mods[1] && m->ncolor == st->ncolor &&
            !memcmp(m->color, st->color, sizeof m->color) && !memcmp(&m->depth, &st->depth, sizeof m->depth) &&
            !memcmp(m->mid, &st->nattribs, sizeof m->mid) && !memcmp(m->tail, &st->depth_clamp, sizeof m->tail) &&
            !memcmp(&m->before, k, sizeof *k))
            return m;
    }
    state_memo *m = &ways[next++ % STATE_MEMO_WAYS];
    m->valid = false;
    m->xfb_on = st->xfb.on;
    m->modes = modes;
    m->vs = mods[0];
    m->fs = mods[1];
    m->ncolor = st->ncolor;
    memcpy(m->color, st->color, sizeof m->color);
    m->depth = st->depth;
    memcpy(m->mid, &st->nattribs, sizeof m->mid);
    memcpy(m->tail, &st->depth_clamp, sizeof m->tail);
    m->before = *k;
    return m;
}


/** @brief Bytes of one vertex's record in the vertex pass's output (the translator's gscomp::RECORD_BYTES). */
#define GS_RECORD_BYTES 0x400u
/** @brief Most bytes of records or output rows a geometry draw run as compute makes. */
#define GS_MAX_BYTES (256ull << 20)

/** @brief The buffers of the geometry-as-compute passes, shared by every such draw: each waits for the device first. */
static struct {
    staging records, table, rows;
    uint64_t records_gpu, table_gpu, rows_gpu;
} gsb;

/** @brief Grows s to hold bytes, with a device address in *gpu. */
static bool gs_buffer(staging *s, uint64_t *gpu, uint64_t bytes)
{
    if (s->size >= bytes) {
        VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s->buf };
        *gpu = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
        return true;
    }
    if (s->buf)
        nvn_vk_staging_free(s);
    return nvn_vk_xfb_scratch_new(s, bytes < 4096 ? 4096 : bytes, gpu);
}

/** @brief The draw index value of vertex i of a draw (an index plus the base vertex, else the vertex number). */
static int gs_index(replay *r, const uint8_t *ip, uint64_t bytes, uint32_t itype, int32_t base, uint32_t first,
                    uint32_t i, int64_t *v)
{
    if (!ip) {
        *v = (int64_t)first + i;
        return RL_OK;
    }
    uint32_t x;
    if (!nvn_index_read(ip, bytes, itype, i, &x))
        return nvn_vk_stop(r, "geometry index %u exceeds the index buffer", i);
    *v = (int64_t)x + base;
    return RL_OK;
}

/** @brief One instance of a geometry draw run as compute (gscomp.rs), with its own stash and emission slots. */
static int draw_gs_compute(replay *r, pipe_key *k, module **mods, uint32_t mode, bool indexed, uint32_t itype,
                           uint64_t iaddr, int32_t base, uint32_t first, uint32_t count, fixed_push *fp, uint32_t instance)
{
    if (NVN_OWNER("geometry compute scratch"))
        return RL_PENDING;
    nvn_gfx *st = r->st;
    module *gs = mods[2];
    int rc;
    module *gbase = module_of(r, st->code[2], 2);
    if (!gbase)
        return NVN_PENDING();
    module *stash = module_helper(r, "stash", mods[0], 0), *pass = module_helper(r, "pass", gbase, 0);
    if (!stash || !pass)
        return NVN_PENDING();
    if (pass->other_sets || stash->other_sets)
        return nvn_vk_stop(r, "a helper of geometry program %s uses a set the layer does not bind", gs->key);
    uint64_t index_bytes = indexed ? (uint64_t)count << itype : 0;
    if (k->primitive_restart && indexed) {
        /* the compute back end has no restart: draw each run of indices between markers as its own draw, which is
         * what the console's GPU does with the primitives (a primitive cut by a marker is not drawn) */
        if (!nvn_vk_reading_guest(nvn_gpu_guest(iaddr), index_bytes))
            return nvn_vk_stop(r, "the host device failed a submit");
        const uint8_t *indices = r->mem + nvn_gpu_guest(iaddr);
        const uint32_t sz = 1u << itype, m = st->restart_index & nvn_index_mask(itype);
        pipe_key plain = *k;
        plain.primitive_restart = 0;
        uint32_t from = 0;
        for (uint32_t i = 0;; i++) {
            uint32_t at = i;
#ifdef NVN_INDEX_TEST
            nvn_test_restart_step(&i, &count, &at);
#endif
            if (i < count && nvn_index_load(indices, itype, at) != m)
                continue;
            if (at > from) {
                rc = draw_gs_compute(r, &plain, mods, mode, true, itype, iaddr + (uint64_t)from * sz, base, first, at - from, fp, instance);
                if (rc != RL_OK)
                    return rc;
            }
            if (i == count) /* Flush the last run without incrementing UINT32_MAX. */
                break;
            from = at + 1;
        }
        return RL_OK;
    }
    uint32_t nprims;
    if (!nvn_xfb_primitives(mode, count, &nprims) || !nvn_gs_corners(mode))
        return nvn_vk_stop(r, "geometry program %s after primitive mode %u", gs->key, mode);
    uint32_t corners = nvn_gs_corners(mode), inv = gs->gs_invocations ? gs->gs_invocations : 1;
    uint64_t threads = (uint64_t)nprims * inv, slots = threads * gs->gs_max_vertices;
    uint64_t out_corners = gs->gs_topology == 6 ? 2 : gs->gs_topology == 7 ? 3 : 1;
    if (!nprims || !count)
        return RL_OK;
    if (threads > 65535ull * 64)
        return nvn_vk_stop(r, "geometry program %s over %u primitives, past what one dispatch covers", gs->key, nprims);
    if (slots * 4ull * gs->gs_row_words > GS_MAX_BYTES)
        return nvn_vk_stop(r, "geometry program %s output of %llu vertices is past the %llu MiB of rows", gs->key,
                           (unsigned long long)slots, (unsigned long long)(GS_MAX_BYTES >> 20));
    module *lm[5] = { pass, mods[1], NULL, NULL, NULL };
    nvn_shader_id link[5] = { 0 };
    if (!nvn_module_link(lm, link))
        return nvn_vk_stop(r, "cannot make the fragment program %s for the varyings geometry program %s writes",
                           mods[1] ? mods[1]->key : "none", gs->key);
    pipe_key kp = *k, kv = *k;
    kp.mods[0] = link[0] ? link[0] : pass->id;
    if (mods[1])
        kp.mods[1] = link[1];
    kp.mods[2] = 0;
    kp.nattr = kp.nbind = kp.nint = 0;
    kp.nspec[0] = kp.nspec[2] = 0;
    static const uint32_t list[8] = { 0, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, 0, 0, 0, 0, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    kp.topology = list[gs->gs_topology & 7];
    kp.primitive_restart = 0;
    kv.mods[0] = stash->id;
    kv.mods[1] = kv.mods[2] = 0;
    kv.nspec[1] = kv.nspec[2] = 0;
    kv.rasterizer_discard = 1;
    kv.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    kv.primitive_restart = 0;
    kv.sample_shading = 0;
    kv.alpha_to_coverage = 0;
    nvn_core_leave();
    VkPipeline pv = nvn_pipe_graphics(&kv), pp = nvn_pipe_graphics(&kp);
    if (!pv || !pp)
        return nvn_vk_stop(r, "the host driver cannot make a pipeline for geometry program %s run as compute: %s",
                           gs->key, nvn_pipe_why());
    uint32_t n_spec = k->nspec[2];
    VkSpecializationMapEntry smap[MAX_SPECS];
    uint32_t sval[MAX_SPECS];
    memcpy(smap, k->spec_map[2], n_spec * sizeof smap[0]);
    memcpy(sval, k->spec[2], n_spec * sizeof sval[0]);
    nvn_spec_sort(&n_spec, smap, sval);
    VkPipeline pg = nvn_pipe_gs_compute(gs->id, n_spec, smap, sval);
    if (!pg)
        return nvn_vk_stop(r, "the host driver cannot make a compute pipeline for geometry program %s: %s", gs->key,
                           nvn_pipe_why());
    const char *program_keys[5] = { stash->key, mods[1] ? mods[1]->key : NULL, gs->key, NULL, NULL };
    nvn_pipe_record_graphics(program_keys, &kp);
    note_last("draw", mods, 5);
    check_slots(st, mods, 0, 4);
    draw_data dd = { .k = &kv, .mods = mods, .indexed = indexed, .itype = itype, .first = first, .count = count,
                     .base = base, .iaddr = iaddr };
    /* The previous instance may still be reading rows and records. Retire it before clearing these buffers
     * and before staging: a flush releases that batch's descriptor sets and uploads. */
    if (!nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    if (indexed && !nvn_vk_reading_guest(nvn_gpu_guest(iaddr), index_bytes))
        return nvn_vk_stop(r, "the host device failed a submit");
    const uint8_t *ip = indexed ? r->mem + nvn_gpu_guest(iaddr) : NULL;
    int64_t lo = INT64_MAX, hi = -1;
    for (uint32_t i = 0; i < count; i++) {
        int64_t v = ip ? (int64_t)nvn_index_load(ip, itype, i) + base : (int64_t)first + i;
        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
    }
    if (lo < 0 || (uint64_t)(hi - lo + 1) * GS_RECORD_BYTES > GS_MAX_BYTES)
        return nvn_vk_stop(r, "geometry program %s over vertices %lld to %lld, past the records the pass keeps", gs->key,
                           (long long)lo, (long long)hi);
    uint64_t span = (uint64_t)(hi - lo + 1);
    if (!gs_buffer(&gsb.records, &gsb.records_gpu, span * GS_RECORD_BYTES) ||
        !gs_buffer(&gsb.table, &gsb.table_gpu, 4ull * nprims * corners) ||
        !gs_buffer(&gsb.rows, &gsb.rows_gpu, slots * 4ull * gs->gs_row_words))
        return nvn_vk_stop(r, "cannot make the buffers of geometry program %s run as compute", gs->key);
    uint32_t *tab = (uint32_t *)gsb.table.map;
    for (uint32_t p = 0; p < nprims; p++)
        for (uint32_t c = 0; c < corners; c++) {
            int64_t v;
            uint32_t i = nvn_gs_vertex_at(mode, p, c, count);
            if ((rc = gs_index(r, ip, index_bytes, itype, base, first, i, &v)) != RL_OK)
                return rc;
            tab[p * corners + c] = (uint32_t)(v - lo);
        }
    nvn_xfb_draw xd;
    memset(&xd, 0, sizeof xd);
    if ((rc = nvn_xfb_draw_prepare(r, gs, mode, count, &xd)) != RL_OK)
        return rc;
    uint64_t scratch = xd.scratch;
    if (!scratch && gs->xfb_record && !nvn_xfb_scratch(r, (uint64_t)nprims * gs->xfb_slots * gs->xfb_record, &scratch))
        return nvn_vk_stop(r, "cannot make the capture records of geometry program %s", gs->key);
    memset(gsb.rows.map, 0, slots * 4ull * gs->gs_row_words);
    memset(gsb.records.map, 0, span * GS_RECORD_BYTES);
    fixed_push vfp = *fp, gfp = *fp, pfp = *fp;
    vfp.xfb_scratch = gfp.xfb_scratch = pfp.xfb_scratch = scratch;
    vfp.gs_records = gfp.gs_records = pfp.gs_records = gsb.records_gpu;
    gfp.gs_table = gsb.table_gpu;
    vfp.gs_count = (uint32_t)lo;
    gfp.gs_count = (uint32_t)threads;
    gfp.gs_out = pfp.gs_out = vfp.gs_out = gsb.rows_gpu;
    VkRect2D area;
    if ((rc = nvn_counters_prepare(r)) != RL_OK || (rc = nvn_vk_stage(r, stage_draw, &dd, "a draw")) != RL_OK)
        return rc;
    mark_stage_writes(r, st, mods, 0, 4, true);
    bool layered = pass->writes_layer;
    if (!nvn_vk_begin_rendering_layered(r, &area, layered))
        return stop_no_targets(r);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pv);
    nvn_pipe_set_dynamic(g.cb, &kv);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, d.set_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    nvn_cmd_push(d.layout, FIXED_STAGES, sizeof vfp, &vfp);
    dynamic_state(r, area, &kv);
    for (uint32_t i = 0; i < dd.nb; i++)
        nvn_cmd_bind_vertex(dd.binding[i], dd.vbuf[i], dd.offs[i]);
    if (dd.has_def)
        nvn_cmd_bind_vertex(DEFAULT_BINDING, nvn_vk_arena_buf(), dd.def_off);
    for (uint32_t j = 0; j < kv.nint; j++)
        nvn_cmd_bind_vertex(NVN_VERTEX_BUFFERS + j, nvn_vk_arena_buf(), dd.int_off[j]);
    if (indexed) {
        nvn_cmd_bind_index(dd.ibuf, dd.ioff, dd.ivk);
        VK(vkCmdDrawIndexed)(g.cb, count, 1, 0, base, instance);
    } else {
        VK(vkCmdDraw)(g.cb, count, 1, first, instance);
    }
    nvn_vk_end_rendering();
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pg);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, d.layout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_COMPUTE, d.layout, d.set_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    nvn_cmd_push(d.layout, FIXED_STAGES, sizeof gfp, &gfp);
    VK(vkCmdDispatch)(g.cb, (uint32_t)((threads + 63) / 64), 1, 1);
    nvn_vk_barrier(g.cb);
    if (!nvn_vk_begin_rendering_layered(r, &area, layered))
        return nvn_vk_stop(r, "draw without render targets after geometry program %s", gs->key);
    uint32_t counted = nvn_counters_begin(st, false, false);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pp);
    nvn_pipe_set_dynamic(g.cb, &kp);
    if (kp.shading_rate)
        nvn_shading_rate_bind(st);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, d.set_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    nvn_cmd_push(d.layout, FIXED_STAGES, sizeof pfp, &pfp);
    dynamic_state(r, area, &kp);
    VK(vkCmdDraw)(g.cb, (uint32_t)(slots * out_corners), 1, 0, 0);
    nvn_vk_pass_drew(pass->key, mods[1] ? mods[1]->key : NULL, (uint32_t)(slots * out_corners));
    nvn_texset_uses_recorded();
    nvn_counters_end(counted);
    if (xd.mem && (rc = nvn_xfb_draw_finish(r, &xd)) != RL_OK)
        return rc;
    return RL_OK;
}

static bool begin_draw_targets(replay *r, VkRect2D *area, bool layered, const nvn_pipe_key *k, nvn_depth_mask *mask,
                               const nvn_module *fs)
{
    nvn_gfx *st = r->st;
    rt original = st->depth;
    if (mask)
        st->depth = (rt){ .v = &mask->image, .view = mask->image.view, .layers = 1, .format = k->depth };
    uint32_t writes = (1u << st->ncolor) - 1;
    if (!mask && (k->depth_write || k->stencil_test))
        writes |= 1u << MAX_RT;
    nvn_vk_pass_next_writes(writes);
    bool enabled = !mask && k->depth_test && !k->stencil_test && !k->alpha_to_coverage && !k->samples &&
                   !st->counting && !st->xfb.on && !nvn_subpixel_active(k);
    bool opened = nvn_vk_begin_geometry(r, area, layered, enabled ? fs : NULL);
    if (mask)
        st->depth = original;
    return opened;
}

typedef struct vertex_indirect {
    VkBuffer buf, cnt, index;
    VkDeviceSize off, count_off, index_off;
    uint32_t max, stride;
} vertex_indirect;

enum { DRAW_INDIRECT_CPU = -27 };

/**
 * @brief How a draw of a fragment program with an ordered pixel lock is drawn on a device without pixel interlock (or
 * with RELIFT_NVN_INTERLOCK=fallback): one primitive per render pass, in primitive order, instance by instance, with a
 * full memory barrier (every stage's writes before every stage's reads and writes, not by region) between passes, so
 * each pixel's read-modify-write in the lock's section runs one primitive at a time in the order the console's ticket
 * gives. A list without primitive restart draws ranges of its own vertices or indices; strips, fans and restart draw
 * each primitive's vertices (nvn_interlock_prims, read from the settled guest index buffer) from an index buffer in the
 * upload arena, in the host's order for that primitive. Indirect draws take the CPU path (DRAW_INDIRECT_CPU), which
 * settles and reads their records and draws each as a direct draw.
 */
typedef struct interlock_split {
    bool on, expanded;
    uint32_t size, prims;
    uint32_t *tuples;
} interlock_split;

static uint64_t interlock_stat[2];

void nvn_draw_interlock_counts(uint64_t *draws, uint64_t *passes)
{
    *draws = __atomic_load_n(&interlock_stat[0], __ATOMIC_RELAXED);
    *passes = __atomic_load_n(&interlock_stat[1], __ATOMIC_RELAXED);
}

static int interlock_prepare(replay *r, interlock_split *sp, const pipe_key *k, module *const *mods, const module *last,
                             bool xp, bool indexed, uint32_t itype, uint64_t iaddr, uint32_t first, uint32_t count,
                             bool bytecount, bool depth_bounds)
{
    const nvn_gfx *st = r->st;
    nvn_interlock_draw what = { .topology = k->topology,
                             .geometry = mods[2] != NULL,
                             .tessellation = mods[3] != NULL || mods[4] != NULL,
                             .primitive_id = mods[1]->reads_primitive_id,
                             .feedback = st->xfb.on || bytecount || (last && last->xfb_record),
                             .counting = st->counting,
                             .depth_bounds = depth_bounds };
    const char *why = nvn_interlock_refuse(&what);
    if (why)
        return nvn_vk_stop(r, "the fragment program %s holds an ordered pixel lock, the device draws it without pixel "
                              "interlock, and the exact fallback cannot split this draw: %s",
                           mods[1]->key, why);
    sp->on = true;
    sp->expanded = xp;
    sp->size = nvn_interlock_size(k->topology);
    bool listed = k->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST || k->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
                k->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (xp || (listed && !(indexed && k->primitive_restart)))
        return RL_OK;
    const void *idx = NULL;
    if (indexed) {
        uint64_t bytes = (uint64_t)count << itype;
        if (itype > 2 || !nvn_gpu_mapped(iaddr, bytes))
            return nvn_vk_stop(r, "the indices of a draw with an ordered pixel lock are in no one pool");
        if (!nvn_draw_indirect_settle(r, nvn_gpu_guest(iaddr), bytes))
            return nvn_vk_stop(r, "the host device failed a submit");
        if (!(idx = nvn_rd("ordered pixel lock indices", r->mem, nvn_gpu_guest(iaddr), bytes)))
            return RL_PENDING;
    }
    if (!(sp->tuples = malloc(4ull * 3 * (count + 1u))))
        return nvn_vk_stop(r, "out of memory for an ordered pixel lock's primitives");
    sp->prims = nvn_interlock_prims(k->topology, idx, itype, indexed ? 0 : first, count, indexed && k->primitive_restart,
                                    st->restart_index, k->provoking_last, sp->tuples);
    if (sp->prims == UINT32_MAX) {
        free(sp->tuples);
        sp->tuples = NULL;
        return nvn_vk_stop(r, "a draw with an ordered pixel lock has an index the host takes for a restart");
    }
    return RL_OK;
}

static int interlock_draws(replay *r, interlock_split *sp, VkRect2D *area, pipe_key *k, module *const *mods,
                           const module *last, uint32_t count, bool indexed, int32_t base, uint32_t first)
{
    nvn_gfx *st = r->st;
    uint32_t prims = sp->tuples ? sp->prims : count / sp->size;
    if (sp->tuples) {
        uint64_t off;
        uint64_t bytes = 4ull * sp->size * sp->prims;
        if (sp->prims && !nvn_vk_upload_bytes(r, sp->tuples, bytes, bytes, 4, &off))
            return nvn_vk_stop(r, "the upload arena is full");
        if (sp->prims)
            nvn_cmd_bind_index(nvn_vk_arena_buf(), off, VK_INDEX_TYPE_UINT32);
    }
    nvn_stat_add(&interlock_stat[0], 1);
    bool any = false;
    for (uint32_t inst = 0; inst < st->inst_count; inst++)
        for (uint32_t p = 0; p < prims; p++) {
            if (any) {
                nvn_cond_end(st);
                nvn_vk_command_note();
                nvn_vk_end_rendering();
                if (!begin_draw_targets(r, area, last->writes_layer, k, NULL, mods[1]))
                    return stop_no_targets(r);
                nvn_cond_begin(st);
            }
            any = true;
            nvn_stat_add(&interlock_stat[1], 1);
            uint32_t at = st->inst_base + inst;
            if (sp->tuples)
                VK(vkCmdDrawIndexed)(g.cb, sp->size, 1, p * sp->size, indexed ? base : 0, at);
            else if (indexed || sp->expanded)
                VK(vkCmdDrawIndexed)(g.cb, sp->size, 1, p * sp->size, indexed ? base : (int32_t)first, at);
            else
                VK(vkCmdDraw)(g.cb, sp->size, 1, first + p * sp->size, at);
        }
    return RL_OK;
}

typedef struct {
    uint64_t guest, seq;
    uint32_t words[5], size, ordinal, stride;
    bool multi, pending;
    const char *fallback;
} indirect_read;

static _Thread_local const indirect_read *active_read;

static const char *indirect_suffix(void)
{
    const indirect_read *a = active_read;
    return a ? nvn_indirect_report(a->guest, a->words, a->size, a->seq, a->multi, a->ordinal, a->stride,
                                   a->fallback, a->pending) : "";
}

/** @brief A draw: mode, then indexed (index type, index address, base vertex) or not (first vertex), and count. */
static int draw_record_one(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t iaddr, int32_t base,
                           uint32_t first, uint32_t count, uint64_t args, uint32_t first_index, nvn_depth_mask *mask,
                           const vertex_indirect *ind)
{
    nvn_gfx *st = r->st;
    AMARK("draw: before draw()");
    bool run;
    int cond = nvn_draw_render_enabled_gpu(r, &run);
    AMARK("draw: render enable");
    if (cond != RL_OK || !run)
        return cond;
    /* Compute geometry and memory capture both advance firstInstance per draw. */
    if (!ind && st->inst_count && st->inst_count - 1 > UINT32_MAX - st->inst_base)
        return nvn_vk_stop(r, "%u instances from firstInstance %u exceed the 32-bit instance range%s",
                           st->inst_count, st->inst_base, indirect_suffix());
    if (indexed) {
        if (itype > 2)
            return nvn_vk_stop(r, "index type %u", itype);
        /* Validate the whole range from the original binding, before firstIndex can wrap the address
         * or land in an unrelated pool. All CPU scans and recursive restart runs are slices of it. */
        uint64_t bytes = ((uint64_t)first_index + count) << itype;
        if (count && (bytes - 1 > UINT64_MAX - iaddr || !nvn_gpu_mapped(iaddr, bytes)))
            return nvn_vk_stop(r, "%u indices from %u at 0x%llx exceed the index buffer%s", count, first_index,
                               (unsigned long long)iaddr, indirect_suffix());
        iaddr += (uint64_t)first_index << itype;
    }
    if (__builtin_expect(nvn_vk_count_on != 0, 0))
        nvn_stat_add(&nvn_vk_count_draws, 1);
    NVN_S1_ADD(draws);
    if (!nvn_geometry_mode_draws(st->geometry_mode, false))
        return nvn_vk_stop(r, "a vertex draw in geometry processing mode %u, which runs the mesh pipeline",
                           st->geometry_mode);
    if (!nvn_vk_range_worker() && ph_on()) {
        ph.t = nvn_vk_thread_insns();
        nvn_vk_thread_misses(ph.m);
    }
    memset(st->ubo_patched, 0, sizeof st->ubo_patched);
    if (!layouts())
        return nvn_vk_stop(r, "cannot make the pipeline layout");
    /* The owner checked the feature snapshot before posting. Do not re-enter live
     * hooks here: a setting can change while this segment is still disposable. */
    bool worker = nvn_vk_range_worker();
    if (!worker && !ind) {
        if (st->ncolor >= 4)
            nvn_stat_add(&nvn_trace_wide_draws, 1);
        nvn_scene_draw(r);
        count_command();
        int faults = faults_check_present(r);
        if (faults != RL_OK)
            return faults;
    }
    if (!nvn_vk_range_worker() && nvn_trace_active)
        nvn_trace_begin(r, "draw");
    AMARK("draw: layouts+scene+motion");
    pipe_key k;
    memset(&k, 0, sizeof k);
    bool xp = nvn_prim_expands(mode);
    if (xp)
        k.topology = mode == NVN_DRAW_LINE_LOOP ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    else if (!nvn_draw_topology(st, mode, &k))
        return nvn_vk_stop(r, "draw primitive %u", mode);
    module *mods[NVN_STAGES] = { NULL };
    AMARK("draw: key clear");
    for (uint32_t s = 0; s < 5; s++) {
        int prc = prepare_stage(r, &k, mods, s, mode);
        if (prc != RL_OK)
            return prc;
    }
    int rc = shader_residency(r, mods, 5);
    if (rc != RL_OK)
        return rc;
    if (mods[1] && mods[1]->alpha_test) {
        uint64_t func = NVN_ALPHA_ALWAYS;
        if (st->have_color_state &&
            (rc = sgetter(r, &st->dec.alpha, st->gen_color_state, "nvnColorStateGetAlphaTest", st->color_state, 4, NULL, 0, 0,
                      NULL, &func)) != RL_OK)
            return rc;
        if ((uint32_t)func < 1 || (uint32_t)func > 8)
            return nvn_vk_stop(r, "alpha test function %u", (uint32_t)func);
        if (k.nspec[1] == MAX_SPECS)
            return nvn_vk_stop(r, "program %s has no room for its alpha test constant", mods[1]->key);
        k.spec_map[1][k.nspec[1]] = (VkSpecializationMapEntry){ ALPHA_FUNC_SPEC, 4 * k.nspec[1], 4 };
        k.spec[1][k.nspec[1]++] = (uint32_t)func;
        /* sorted by id like the warm-up's key: the driver's cache key hashes the specialization info in order */
        nvn_spec_sort(&k.nspec[1], k.spec_map[1], k.spec[1]);
    }
    if (!mods[0])
        return nvn_vk_stop(r, "draw without a vertex program");
    if (mode == NVN_DRAW_PATCHES) {
        if (!g.tessellation_shader)
            return nvn_vk_stop(r, "patch draw on a host without tessellation shaders");
        if (!mods[3] || !mods[4])
            return nvn_vk_stop(r, "patch draw without a tessellation %s program", mods[3] ? "evaluation" : "control");
        if (k.patch_points < 1 || k.patch_points > 32)
            return nvn_vk_stop(r, "patch draw with %u input vertices (expected 1 to 32)", k.patch_points);
        if (st->tess[0].present || st->tess[1].present) {
            uint32_t layout = nvn_tess_parameters(st->tess[0], st->tess[1]);
            if (layout == UINT32_MAX)
                return nvn_vk_stop(r, "invalid GLSLC tessellation layout for %s", mods[4]->key);
            k.mods[4] = nvn_module_tess_for(mods[4], layout);
            if (!k.mods[4])
                return nvn_vk_stop(r, "cannot create tessellation layout 0x%x for %s", layout, mods[4]->key);
        }
    } else if (mods[3] || mods[4]) {
        return nvn_vk_stop(r, "tessellation programs bound for non-patch primitive mode %u", mode);
    }
    if (mods[2] && (rc = geometry_draw(r, mods[2], mode)) != RL_OK)
        return rc;
    const module *last = nvn_module_last_stage(mods);
    bool gsc = mods[2] && mods[2]->gs_row_words;
    bool lock = mods[1] && mods[1]->interlock && !mods[1]->interlock_native;
    if (ind && (lock || xp || gsc || (mods[0]->driver & 1u) || mods[0]->vertex_pulls ||
                (last && last->xfb_record) ||
                (indexed && k.primitive_restart && (st->restart_index & nvn_index_mask(itype)) != nvn_index_mask(itype))))
        return DRAW_INDIRECT_CPU;
    if (!graphics_reports(r, mods, !gsc))
        return nvn_vk_stop(r, "cannot order graphics stores after counter reports");
    /* Before the draw's stage allocates descriptors: a native capture writes
     * only some records of the bound buffers, including on resumed draws. */
    if (st->xfb.on && last && last->xfb_mask && !last->xfb_record && nvn_counters_have_reports()) {
        for (uint32_t i = 0; i < NVN_XFB_BUFFERS; i++) {
            uint64_t bytes = st->xfb.size[i];
            if (!(last->xfb_mask & (1u << i)) || !bytes)
                continue;
            /* A direct list from Begin has a known maximum number of records.
             * Strips, expansion, indirect counts, geometry and Resume do not. */
            uint32_t stride = st->xfb.at_start ? last->xfb_stride[i] : 0;
            uint64_t vertices = (uint64_t)count * st->inst_count;
            bool list = k.topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST || k.topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
                        k.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            if (stride && list && !args && !st->xfb.bc.on && !mods[2] && !xp && vertices && vertices <= bytes / stride)
                bytes = vertices * stride;
            if (!nvn_counters_store_span(r, nvn_gpu_guest(st->xfb.addr[i]), bytes, stride, last->xfb_end[i]))
                return nvn_vk_stop(r, "the host device failed to order transform feedback after a counter report");
        }
    }
    /* A DrawTransformFeedback the device counts (vkCmdDrawIndirectByteCountEXT) is for the plain host path; every
     * other path needs the count now and waits for the words, as before. */
    bool bytecount = st->xfb.bc.on;
    if (bytecount && NVN_OWNER("draw from a transform feedback byte count"))
        return RL_PENDING;
    st->xfb.bc.on = false;
    uint32_t demote = bytecount ? nvn_xfb_demote_why(indexed, gsc, nvn_trace_active,
                                                     st->xfb.on || (last && last->xfb_record),
                                                     nvn_objmotion_on() || (st->ncolor == 1 && nvn_motion_ui_active(st->color[0].v)))
                                : NVN_XFB_AUTO_DEVICE;
    if (bytecount && demote != NVN_XFB_AUTO_DEVICE) {
        nvn_xfb_auto_demoted(demote);
        if ((rc = nvn_xfb_read_count(r, st->xfb.bc.control, &count)) != RL_OK)
            return rc;
        bytecount = false;
    }
    if (!gsc && !nvn_module_link(mods, k.mods))
        return nvn_vk_stop(r, "cannot make the fragment program %s for the varyings the stage before it writes",
                           mods[1]->key);
    fixed_push fp = {
        .point_size = st->point_size,
        .alpha_ref = st->alpha_ref,
        .written_pages = nvn_mirror_written_pages_address(),
    };
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_LINK);
    draw_modes modes = draw_modes_current();
    state_memo *sm = state_memo_find(st, &k, mods, modes);
    if (sm && sm->valid) {
        k = sm->after;
        fp.scaled_unsigned = sm->scaled_unsigned;
        fp.scaled_signed = sm->scaled_signed;
        if (ph.on > 0 || NVN_ATTR_ON())
            ph_mark(PH_FIXED);
    } else {
        pipe_key k0 = k;
        fixed_push fp0 = fp;
        rc = draw_fixed_state(r, &k, modes);
        if (ph.on > 0 || NVN_ATTR_ON())
            ph_mark(PH_FIXED);
        if (rc == RL_OK)
            rc = a2c_spec(r, mods[1], &k);
        if (rc == RL_OK)
            rc = vertex_state(r, mods[0], &k, &fp);
        if (rc != RL_OK)
            return rc;
        if (shadow_mode() == 2) {
            /* check: the same key from the getters alone, byte for byte; the draw takes the getters' */
            shadow_bypass = true;
            rc = draw_fixed_state(r, &k0, modes);
            if (rc == RL_OK)
                rc = a2c_spec(r, mods[1], &k0);
            if (rc == RL_OK)
                rc = vertex_state(r, mods[0], &k0, &fp0);
            shadow_bypass = false;
            if (rc != RL_OK)
                return rc;
            if (memcmp(&k0, &k, sizeof k) || fp0.scaled_unsigned != fp.scaled_unsigned ||
                fp0.scaled_signed != fp.scaled_signed) {
                NVN_S1_ADD(key_mismatches);
                shadow_mismatch("a draw's pipeline key");
            }
            k = k0;
            fp = fp0;
        }
        if (sm) {
            sm->after = k;
            sm->scaled_unsigned = fp.scaled_unsigned;
            sm->scaled_signed = fp.scaled_signed;
            sm->valid = true;
        }
    }
    if (ind && (k.nint || nvn_subpixel_active(&k)))
        return DRAW_INDIRECT_CPU;
    if (ind && !g.divisor_first_instance) {
        for (uint32_t i = 0; i < k.nbind; i++)
            if (k.bind[i].divisor > 1)
                return DRAW_INDIRECT_CPU;
    }
    interlock_split split = { 0 };
    if (lock && !k.rasterizer_discard && NVN_OWNER("an ordered pixel lock fallback draw"))
        return RL_PENDING;
    if (lock && !k.rasterizer_discard && (rc = interlock_prepare(r, &split, &k, mods, last, xp, indexed, itype, iaddr,
                                                                  first, count, bytecount, mask != NULL)) != RL_OK)
        return rc;
    if (bytecount && (demote = nvn_xfb_input_why(mode, &k)) != NVN_XFB_AUTO_DEVICE) {
        nvn_xfb_auto_demoted(demote);
        if ((rc = nvn_xfb_read_count(r, st->xfb.bc.control, &count)) != RL_OK)
            return rc;
        bytecount = false;
    }
    /* Geometry consumes ordered corners. Feedback sees the same order even under last-vertex provoking
     * (tools/prim_gl); rotating these lists for flat shading would permute the captured words. */
    nvn_vertex_divisors(&k, st->inst_base, st->inst_count > 1 && (gsc || (st->xfb.on && last && last->xfb_record)));
    bool ordered = xp && (mods[2] || (st->xfb.on && last && last->xfb_mask));
    if (mask && (gsc || last->writes_layer || st->depth.layers > 1))
        return nvn_vk_stop(r, "depth bounds snapshot for a layered or compute geometry draw");
    if (xp) {
        nvn_prim_draw pd = { .fill = mods[2] || k.rasterizer_discard || k.polygon == VK_POLYGON_MODE_FILL,
                             .flat_inputs = !mods[2] && !k.rasterizer_discard && mods[1] && mods[1]->flat_inputs,
                             .primitive_id = !mods[2] && !k.rasterizer_discard && mods[1] && mods[1]->reads_primitive_id,
                             .vertex_atomics = mods[0]->atomics_guest,
                             .xfb = st->xfb.on && last && last->xfb_mask };
        const char *why = nvn_prim_inexact(mode, st->provoking_last, &pd);
        if (why)
            return nvn_vk_stop(r, "draw primitive %u (vertex %s, fragment %s) is drawn on the host as a list, and %s",
                               mode, mods[0]->key, mods[1] ? mods[1]->key : "none", why);
        if (ordered && !mods[2] && mode == NVN_DRAW_POLYGON)
            k.provoking_last = 0; /* a polygon always provokes from vertex zero */
        /* Only the graphics list is already split by stage_draw. Compute consumes guest indices and
         * must still split them at each marker, inside the per-instance loop. */
        if (!gsc)
            k.primitive_restart = 0;
    }
    if (!worker) {
        rc = nvn_motion_draw(r, k.depth_test, k.depth_func, k.blend[0].blendEnable, &bytecount, &count);
        if (rc != RL_OK)
            return rc;
        if (k.depth_test)
            nvn_motion_draw_shape(r, mods[0] ? mods[0]->key : NULL, indexed ? iaddr : 0, count,
                                  indexed ? base : (int32_t)first);
    }
    if (gsc) {
        if (!worker)
            for (uint32_t i = 0; i < st->ncolor; i++)
                nvn_motion_ui_written(st->color[i].v);
        /* Keep c0's guest base instance and the full staged attribute span. Only the stash draw advances
         * firstInstance. Each instance completes all its primitives before the next one starts. */
        for (uint32_t i = 0; i < st->inst_count; i++) {
            rc = draw_gs_compute(r, &k, mods, mode, indexed, itype, iaddr, base, first, count, &fp, st->inst_base + i);
            if (rc != RL_OK)
                return rc;
        }
        return RL_OK;
    }
    uint32_t pulled_ints = vertex_pull_state(st, mods[0], &k, &fp);
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_VERTEX_KEY);
    k.capture_stats = g.pipe_exec && nvn_pipe_stats_wants(mods[1] ? mods[1]->key : NULL);
    /* RELIFT_NVN_SPLIT_PIPE: the recorder looks the pipeline up, notes it and binds it (nvn_rec_bind_graphics); a
     * draw whose batch is not recorded with the recorder looks it up at the bind, below. */
    if (nvn_rec_pipe_failed())
        return nvn_vk_stop(r, "the host driver cannot make a pipeline for a draw (the command recorder made it)");
    bool split_pipe = !k.capture_stats && !nvn_subpixel_active(&k) && ph.on <= 1 && nvn_rec_split_pipe_on();
    VkPipeline p = split_pipe ? NULL : nvn_pipe_graphics(&k);
    if (k.capture_stats)
        nvn_pipe_stats_log(p, mods[0] ? mods[0]->key : NULL, mods[1] ? mods[1]->key : NULL);
    if (!p && !split_pipe)
        return nvn_vk_stop(r, "the host driver cannot make a pipeline for this draw (vertex %s, fragment %s, geometry %s): %s",
                           mods[0] ? mods[0]->key : "none", mods[1] ? mods[1]->key : "none",
                           mods[2] ? mods[2]->key : "none", nvn_pipe_why());
    const char *program_keys[5];
    for (uint32_t s = 0; s < 5; s++)
        program_keys[s] = mods[s] ? mods[s]->key : NULL;
    if (!split_pipe)
        nvn_pipe_record_graphics(program_keys, &k);
    note_last("draw", mods, 5);
    check_slots(st, mods, 0, 4);
    /* GPU trace: each traced stage records into its own region of the buffer */
    bool traced = false;
    uint32_t trace_words = 0;
    for (uint32_t s = 0; s < 5; s++)
        if (mods[s] && mods[s]->trace_words) {
            if ((!d.trace_on && mods[s]->trace_words != FAULT_WORDS(s)) ||
                mods[s]->trace_words > TRACE_BUF_BYTES / 4u)
                return nvn_vk_stop(r, "program %s is a trace-mode translation: run with RELIFT_NVN_GPU_TRACE=1 "
                                   "(programs of up to 16383 instructions)", mods[s]->key);
            traced = true;
            if (mods[s]->trace_words > trace_words)
                trace_words = mods[s]->trace_words;
        }
    if (traced && NVN_OWNER("a GPU trace buffer"))
        return RL_PENDING;
    trace_use use = traced ? trace_use_of(mods, 0, 5) : TRACE_NONE;
    if (traced && (!trace_buffer() || (use == TRACE_SYNC && !nvn_vk_flush(r))))
        return nvn_vk_stop(r, "cannot make or clear the GPU trace buffer");
    if (use == TRACE_SYNC)
        memset(d.tbuf.map, 0, 4u * trace_words);
    if (mask && !nvn_depth_snapshot(r, mask, k.depth))
        return nvn_vk_stop(r, "cannot snapshot stored depth for the depth bounds test");
    draw_data dd = { .k = &k, .mods = mods, .indexed = indexed && !ind, .itype = itype, .first = first, .count = count,
                     .pulled_ints = pulled_ints, .base = base, .iaddr = iaddr, .xmode = xp ? mode : 0,
                     .xrestart = indexed && st->primitive_restart, .xmarker = st->restart_index,
                     .xguest_last = !ordered && st->provoking_last, .xhost_last = !ordered && k.provoking_last };
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_PIPELINE);
    /* Preparing the memory scratch waits for its previous use. A flush retires the descriptor sets and arena
     * ranges stage_draw allocates, so wait first. Native capture marks writes only after staging synced mirrors. */
    nvn_xfb_draw xd;
    bool memory = last && last->xfb_record;
    if (memory && (rc = nvn_xfb_draw_prepare(r, last, mode, count, &xd)) != RL_OK)
        return rc;
    if ((rc = nvn_vk_stage(r, stage_draw, &dd, "a draw")) != RL_OK)
        return rc;
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_STAGE);
    if (!bytecount)
        mark_stage_writes(r, st, mods, 0, 4, true);
    AMARK("draw: mark stage writes");
    if (nvn_pool_use_on()) {
        for (uint32_t s = 0; s < NVN_VERTEX_BUFFERS; s++)
            nvn_pool_use_read(st->vb[s].addr, st->vb[s].size);
        if (indexed && itype < 3)
            nvn_pool_use_read(iaddr, (uint64_t)count << itype);
    }
    AMARK("draw: pool use");
    if (!memory && (rc = nvn_xfb_draw_prepare(r, last, mode, count, &xd)) != RL_OK)
        return rc;
    fp.xfb_scratch = xd.scratch;
    VkRect2D area;
    if ((rc = nvn_counters_prepare(r)) != RL_OK)
        return rc;
    AMARK("draw: xfb+counters prepare");
    uint32_t area_w, area_h;
    if (nvn_vk_no_targets(st->ncolor, st->color, st->depth.v) && !nvn_vk_no_target_area(st, &area_w, &area_h)) {
        /* No target, and no viewport to size a pass by: the draw shows only through its programs' memory writes,
         * transform feedback and the counters. With none of those it changes nothing the guest can read. */
        bool fx = false;
        for (uint32_t s = 0; s < NVN_STAGES; s++)
            fx |= mods[s] && nvn_draw_module_writes(mods[s]);
        if (nvn_draw_unobservable(fx, st->counting, st->xfb.on)) {
            nvn_stat_add(&nvn_draws_unobservable, 1);
            if (nvn_draws_unobservable == 1)
                NVN_OWNER_LOG(RL_LOG_INFO, "nvn",
                       "a draw with no render target, no viewport and nothing that observes it is skipped (vs %s fs "
                       "%s); later ones are counted in the stats",
                       mods[0] ? mods[0]->key : "-", mods[1] ? mods[1]->key : "-");
            if (!nvn_vk_range_worker() && nvn_trace_active)
                nvn_trace_end(r, &(nvn_trace_cmd){ .mode = mode, .itype = itype, .first = first, .count = count,
                                                   .base = base, .indexed = indexed });
            return RL_OK;
        }
        return nvn_vk_stop(r,
                           "a draw with no render target, viewport or scissor that something observes (memory writes %d, "
                           "counters %d, transform feedback %d; vs %s fs %s): it needs the console's default viewport",
                           fx, st->counting, st->xfb.on, mods[0] ? mods[0]->key : "-", mods[1] ? mods[1]->key : "-");
    }
    if (ind) {
        if (!nvn_vk_begin(r))
            return nvn_vk_stop(r, "cannot begin an indirect draw");
        nvn_vk_end_rendering();
        nvn_vk_barrier(g.cb);
    }
    if (!begin_draw_targets(r, &area, last->writes_layer, &k, mask, mods[1]))
        return stop_no_targets(r);
    if (bytecount) {
        if (!nvn_vk_xfb_count(st, st->xfb.bc.control, &st->xfb.bc.buf, &st->xfb.bc.off, &st->xfb.bc.stride)) {
            nvn_xfb_auto_demoted(NVN_XFB_AUTO_NO_STRIDE);
            nvn_vk_end_rendering();
            if ((rc = nvn_xfb_read_count(r, st->xfb.bc.control, &count)) != RL_OK)
                return rc;
            bytecount = false;
            dd.count = count;
            if ((rc = nvn_vk_stage(r, stage_draw, &dd, "a feedback draw")) != RL_OK ||
                (rc = nvn_counters_prepare(r)) != RL_OK)
                return rc;
            if (!begin_draw_targets(r, &area, last->writes_layer, &k, mask, mods[1]))
                return stop_no_targets(r);
        }
        mark_stage_writes(r, st, mods, 0, 4, true);
    }
    uint32_t gs_instances = mods[2] ? (mods[2]->gs_invocations ? mods[2]->gs_invocations : 1) : 0;
    uint32_t counted = nvn_counters_begin_draw(st, gs_instances, mods[3] != NULL || mods[4] != NULL, xd.n != 0);
    if (xp)
        nvn_counters_list_draw(st);
    if (ph.on > 0 || NVN_ATTR_ON())
        ph_mark(PH_RENDER);
    if (split_pipe && !nvn_rec_bind_graphics(g.cb, &k, program_keys)) {
        if (!(p = nvn_pipe_graphics(&k)))
            return nvn_vk_stop(r, "the host driver cannot make a pipeline for this draw (vertex %s, fragment %s, geometry "
                                  "%s): %s",
                               mods[0] ? mods[0]->key : "none", mods[1] ? mods[1]->key : "none",
                               mods[2] ? mods[2]->key : "none", nvn_pipe_why());
        nvn_pipe_record_graphics(program_keys, &k);
        split_pipe = false;
    }
    if (split_pipe)
        nvn_cmd_forget_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS);
    else
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    AMARK("record: bind pipeline");
    nvn_pipe_set_dynamic(g.cb, &k);
    if (k.shading_rate)
        nvn_shading_rate_bind(st);
    AMARK("record: pipe dynamic state");
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, d.set_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    if (traced)
        nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, NVN_TRACE_SET, 1, &d.tset);
    AMARK("record: bind sets+pools");
    if (nvn_subpixel_active(&k)) {
        VkViewport vp[16];
        VkRect2D clips[16];
        VkRect2D guest = area;
        if (nvn_motion_native_area(&guest))
            return nvn_vk_stop(r, "conservative spans require an unscaled render target");
        nvn_draw_viewports(st, area, modes.origin, vp, clips);
        if ((rc = nvn_subpixel_area(r, &k, area.extent, &vp[0], clips[0], fp.raster_clip)) != RL_OK)
            return rc;
        if (!nvn_subpixel_flat(&k) &&
            (vp[0].x != 0 || vp[0].width != area.extent.width || fabsf(vp[0].height) != area.extent.height ||
             vp[0].y != (vp[0].height < 0 ? area.extent.height : 0) || area.extent.width > 16384 ||
             area.extent.height > 2048))
            return nvn_vk_stop(r, "conservative spans require a full viewport up to 16384 x 2048");
        if (nvn_subpixel_affine(&k) && area.extent.height > 1024)
            return nvn_vk_stop(r, "conservative interpolated spans require a viewport height up to 1024");
        memcpy(fp.raster_viewport, vp, sizeof fp.raster_viewport);
    }
    nvn_draw_push_fixed(&fp, sizeof fp);
    AMARK("record: push");
    if (mask) {
        uint32_t compare[2], ref[2];
        memcpy(compare, st->stencil_value_mask, sizeof compare);
        memcpy(ref, st->stencil_ref, sizeof ref);
        st->stencil_value_mask[0] = st->stencil_value_mask[1] = 1;
        st->stencil_ref[0] = st->stencil_ref[1] = 1;
        apply_dynamic_state(r, area, &k, false, modes.origin);
        memcpy(st->stencil_value_mask, compare, sizeof compare);
        memcpy(st->stencil_ref, ref, sizeof ref);
    } else
        apply_dynamic_state(r, area, &k, false, modes.origin);
    AMARK("record: dynamic_state");
    for (uint32_t i = 0; i < dd.nb; i++)
        nvn_cmd_bind_vertex(dd.binding[i], dd.vbuf[i], dd.offs[i]);
    if (dd.has_def)
        nvn_cmd_bind_vertex(DEFAULT_BINDING, nvn_vk_arena_buf(), dd.def_off);
    for (uint32_t j = 0; j < k.nint; j++)
        nvn_cmd_bind_vertex(NVN_VERTEX_BUFFERS + j, nvn_vk_arena_buf(), dd.int_off[j]);
    AMARK("record: vertex binds");
    if (!nvn_vk_range_worker() && nvn_label_on()) {
        const char *keys[6] = { NULL };
        for (uint32_t s = 0; s < 5; s++)
            keys[s] = mods[s] ? mods[s]->key : NULL;
        nvn_label_draw(r, g.cb, "draw", keys);
    }
    nvn_xfb_draw_begin(g.cb, &xd);
    if (ind && indexed)
        nvn_cmd_bind_index(ind->index, ind->index_off, itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    else if (indexed || xp)
        nvn_cmd_bind_index(dd.ibuf, dd.ioff, dd.ivk);
    AMARK("record: label+xfb+index");
    uint32_t stream = dd.nb ? dd.binding[0] : 0;
    nvn_draw_crumb note = { .args = args, .index = iaddr, .pipe = (uintptr_t)p,
                           .count = count, .instances = st->inst_count, .first = indexed ? first_index : first,
                           .base = base, .instance_base = st->inst_base,
                           .index_bytes = indexed ? 1u << (itype > 2 ? 2 : itype) : 0 };
    if (dd.nb && stream < NVN_VERTEX_BUFFERS) {
        note.vertex = st->vb[stream].addr;
        note.vertex_size = st->vb[stream].size;
    }
    if (mods[0])
        memcpy(note.vs, mods[0]->key, sizeof note.vs);
    if (mods[1])
        memcpy(note.fs, mods[1]->key, sizeof note.fs);
    nvn_draw_remember(&nvn_recent_draws, nvn_vk_submitted() + 1, &note);
    uint64_t crumb = nvn_crumb_before(r, 'd', &note);
    nvn_cond_begin(st);
    /* Primitive IDs restart for every instance. Give each instance its own region in capture scratch. */
    bool each = xd.mem && st->inst_count > 1;
    if (ind && indexed && ind->cnt)
        VK(vkCmdDrawIndexedIndirectCount)(g.cb, ind->buf, ind->off, ind->cnt, ind->count_off, ind->max, ind->stride);
    else if (ind && ind->cnt)
        VK(vkCmdDrawIndirectCount)(g.cb, ind->buf, ind->off, ind->cnt, ind->count_off, ind->max, ind->stride);
    else if (ind && indexed)
        VK(vkCmdDrawIndexedIndirect)(g.cb, ind->buf, ind->off, ind->max, ind->stride);
    else if (ind)
        VK(vkCmdDrawIndirect)(g.cb, ind->buf, ind->off, ind->max, ind->stride);
    if (split.on) {
        rc = interlock_draws(r, &split, &area, &k, mods, last, xp ? dd.xcount : count, indexed, base, first);
        free(split.tuples);
        if (rc != RL_OK)
            return rc;
    }
    for (uint32_t inst = 0; !ind && !split.on && inst < (each ? st->inst_count : 1); inst++) {
        uint32_t n = each ? 1 : st->inst_count, at = st->inst_base + inst;
        if (each) {
            fp.xfb_scratch = xd.scratch + (uint64_t)inst * xd.slots * xd.mem->xfb_record;
            nvn_cmd_push(d.layout, FIXED_STAGES, sizeof fp, &fp);
        }
        if (xp)
            VK(vkCmdDrawIndexed)(g.cb, dd.xcount, n, 0, indexed ? base : (int32_t)first, at);
        else if (indexed)
            VK(vkCmdDrawIndexed)(g.cb, count, n, 0, base, at);
        else if (bytecount)
            g.draw_indirect_byte_count(g.cb, n, at, st->xfb.bc.buf, st->xfb.bc.off, 0, st->xfb.bc.stride);
        else
            VK(vkCmdDraw)(g.cb, count, n, first, at);
    }
    nvn_crumb_after(crumb);
    nvn_cond_end(st);

    AMARK("record: cond+draw");
    nvn_vk_pass_drew(mods[0] ? mods[0]->key : NULL, mods[1] ? mods[1]->key : NULL, xp ? dd.xcount : count);
    AMARK("record: pass drew");
    bool ui_target = !worker && st->ncolor == 1 && nvn_motion_ui_active(st->color[0].v);
    bool ui_reads_target = ui_target && nvn_texset_draw_reads(st->color[0].v, false);
    if (!worker) {
        bool copy = !k.depth_test && !k.stencil_test && !k.blend[0].blendEnable && !k.rasterizer_discard &&
                    !bytecount && !st->cond_buf && mods[1] && st->inst_count == 1 && (count == 3 || count == 6) &&
                    st->ncolor == 1;
        for (uint32_t i = 0; i < st->ncolor; i++)
            nvn_motion_ui_copy(st->color[i].v, copy);
    }
    nvn_texset_uses_recorded();
    AMARK("record: texset uses");
    nvn_xfb_draw_end(g.cb, &xd);
    nvn_counters_end(counted);
    /* The original draw has finished. Replay only side-effect-free UI geometry, with the same
     * descriptors, push constants, vertex/index bindings, dynamic state and conditional rendering. */
    bool ui_kept = false;
    if (ui_target && !ui_reads_target && !k.depth_test && !k.stencil_test && !k.rasterizer_discard &&
        !traced && !bytecount && !st->xfb.on && !last->writes_layer && mods[1]) {
        bool writes = false;
        for (uint32_t i = 0; i < NVN_STAGES; i++)
            writes |= mods[i] && nvn_draw_module_writes(mods[i]);
        pipe_key ui = k;
        ui.depth = ui.stencil = VK_FORMAT_UNDEFINED;
        ui.depth_write = 0;
        ui.color[0] = VK_FORMAT_R16G16B16A16_SFLOAT;
        if (!writes && nvn_motion_ui_blend(&ui.blend[0])) {
            VkPipeline layer = nvn_pipe_graphics(&ui);
            if (layer && nvn_motion_ui_begin()) {
                nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, layer);
                nvn_pipe_set_dynamic(g.cb, &ui);
                nvn_cond_begin(st);
                if (xp)
                    VK(vkCmdDrawIndexed)(g.cb, dd.xcount, st->inst_count, 0, indexed ? base : (int32_t)first, st->inst_base);
                else if (indexed)
                    VK(vkCmdDrawIndexed)(g.cb, count, st->inst_count, 0, base, st->inst_base);
                else
                    VK(vkCmdDraw)(g.cb, count, st->inst_count, first, st->inst_base);
                nvn_cond_end(st);
                VK(vkCmdEndRendering)(g.cb);
                nvn_vk_barrier(g.cb);
                ui_kept = true;
            }
        }
    }
    if (!worker && !ui_kept && !k.rasterizer_discard)
        for (uint32_t i = 0; i < st->ncolor; i++)
            nvn_motion_ui_missed(st->color[i].v);
    if (!worker && k.depth_test && st->ncolor && st->color[0].v && !traced && nvn_objmotion_on()) {
        /* per-object motion: the same draw again with the vertex program's position capture variant, rasterizer
         * discard and no other stage; it writes only relift's scratch (nvn_objmotion.c), so nothing is marked */
        module *pc = !xp && !mods[2] && !mods[3] && !mods[4] && !st->xfb.on && st->inst_count == 1 &&
                             k.topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
                             k.topology <= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN && mods[0]
                         ? nvn_motion_poscap(mods[0]->key)
                         : NULL;
        /* only draws that moved on their own: the others keep the camera's motion */
        /* only the scene's own depth: a shadow map's positions are in the light's clip space and never drawn */
        if (pc && !nvn_motion_scene_depth(st->depth.v))
            pc = NULL;
        bool still = pc && !nvn_objmotion_moved(r, st->vb[0].addr, indexed ? iaddr : 0, st->code[NVN_STAGE_VERTEX],
                                                count, indexed ? base : (int32_t)first);
        if (still)
            pc = NULL, nvn_objmotion_skip(7);
        uint64_t at = pc ? nvn_objmotion_slot(r, st->vb[0].addr, indexed ? iaddr : 0, st->code[NVN_STAGE_VERTEX],
                                              indexed, itype, count, (int32_t)first, base, k.topology,
                                              k.primitive_restart, indexed ? dd.ibuf : NULL, dd.ioff, dd.ivk,
                                              st->depth.v ? (uint64_t)(uintptr_t)st->depth.v->image : 0)
                         : 0;
        if (!at && !still)
            nvn_objmotion_skip(mods[2] || mods[3] || mods[4] ? 0 : st->xfb.on ? 1 : st->inst_count != 1 ? 3 : xp || k.topology < VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || k.topology > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ? 4 : !pc ? 5 : 6);
        pipe_key kv = k;
        VkPipeline pv = NULL;
        if (at) {
            kv.mods[0] = pc->id;
            for (uint32_t s = 1; s < NVN_STAGES; s++)
                kv.mods[s] = 0;
            for (uint32_t s = 1; s < 5; s++)
                kv.nspec[s] = 0;
            kv.rasterizer_discard = 1;
            kv.sample_shading = 0;
            kv.alpha_to_coverage = 0;
            kv.capture_stats = 0;
            pv = nvn_pipe_graphics(&kv);
        }
        if (pv) {
            /* the queue's counting queries stay open across its draws: close them so this draw is never counted */
            nvn_counters_close_query();
            fixed_push cp = fp;
            cp.xfb_scratch = at;
            nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pv);
            nvn_pipe_set_dynamic(g.cb, &kv);
            nvn_cmd_push(d.layout, FIXED_STAGES, sizeof cp, &cp);
            if (indexed)
                VK(vkCmdDrawIndexed)(g.cb, count, 1, 0, base, st->inst_base);
            else
                VK(vkCmdDraw)(g.cb, count, 1, first, st->inst_base);
            /* RELIFT_GPU_PROFILE_DRAWS: the capture's own time, apart from the game's draws */
            nvn_gpuprof_draw("objcap", NULL, 0, 0, count, false);
        }
    }
    char what[COMMAND_NAME] = "";
    if (use != TRACE_NONE)
        command_name(what, ind ? (indexed ? "indirect indexed draw" : "indirect draw") : indexed ? "indexed draw" : "draw",
                     !ind);
    if (use == TRACE_SYNC) {
        if (!nvn_vk_flush(r))
            return nvn_vk_stop(r, "the host device failed the traced draw (%s)", last_text());
        for (uint32_t s = 0; s < 5; s++)
            if (mods[s] && mods[s]->trace_words && (rc = shader_report(r, mods[s], s, what)) != RL_OK)
                return rc;
    } else if (use == TRACE_FAULTS && (rc = faults_note(r, mods, 0, 5, what)) != RL_OK) {
        return rc;
    }
    if (xd.mem && (rc = nvn_xfb_draw_finish(r, &xd)) != RL_OK)
        return rc;
    if (!nvn_vk_range_worker() && nvn_trace_active) {
        nvn_trace_cmd tc = { .mode = mode, .itype = itype, .first = first, .count = count, .base = base, .indexed = indexed };
        for (uint32_t s = 0; s < 5; s++)
            tc.keys[s] = mods[s] ? mods[s]->key : NULL;
        nvn_trace_end(r, &tc);
    }
    AMARK("record: end");
    if (!worker && ph.on > 0) {
        ph_mark(PH_RECORD);
        if (ph.on > 1)
            ph_inputs(st, &k, p, dd.sets);
        else
            ph.draws++;
    }
    return RL_OK;
}

static int draw_record_inner(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t iaddr, int32_t base,
                       uint32_t first, uint32_t count, uint64_t args, uint32_t first_index)
{
    const nvn_gfx *st = r->st;
    if (!st->depth_bounds || g.depth_bounds || st->rasterizer_discard || !st->depth.v ||
        !(nvn_vk_guest_aspect(st->depth.v) & VK_IMAGE_ASPECT_DEPTH_BIT))
        return draw_record_one(r, mode, indexed, itype, iaddr, base, first, count, args, first_index, NULL, NULL);
    if (NVN_OWNER("stored depth bounds scratch"))
        return RL_PENDING;
    nvn_depth_mask mask = { 0 };
    int rc = draw_record_one(r, mode, indexed, itype, iaddr, base, first, count, args, first_index, &mask, NULL);
    if (mask.image.image && !nvn_depth_release(r, &mask))
        return nvn_vk_stop(r, "cannot finish the depth bounds snapshot draw");
    return rc;
}

static int draw_record(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t iaddr, int32_t base,
                       uint32_t first, uint32_t count, uint64_t args, uint32_t first_index)
{
    r->depth_storage_graphics = true;
    int rc = draw_record_inner(r, mode, indexed, itype, iaddr, base, first, count, args, first_index);
    r->depth_storage_graphics = false;
    return nvn_untile_depth_commit(r, rc);
}

const nvn_module *nvn_draw_module(replay *r, uint32_t s) { return module_of(r, r->st->code[s], (int)s); }

static int draw(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t iaddr, int32_t base, uint32_t first,
                uint32_t count)
{
    return draw_record(r, mode, indexed, itype, iaddr, base, first, count, 0, 0);
}

int nvn_draw_arrays(replay *r, uint32_t mode, uint32_t first, uint32_t count)
{
    r->st->inst_base = 0;
    r->st->inst_count = 1;
    return draw(r, mode, false, 0, 0, 0, first, count);
}

static VkPipeline mesh_pass_pipeline(replay *r, const module *m, uint32_t n, const VkSpecializationMapEntry *map,
                                     const uint32_t *vals);

/** @brief Records of an indirect mesh draw the device converts, and their count: at most MESH_IND_CAP. */
#define MESH_IND_CAP 16384u

/**
 * @brief Why an indirect mesh draw was drawn record by record on the CPU (after waiting for the device work that
 * wrote its records) instead of on the device (MESH_IND_GPU), counted since the start (nvn_draw_mesh_ind_counts).
 */
enum {
    MESH_IND_GPU,
    /** @brief RELIFT_NVN_MESH_GPU_INDIRECT=0. */
    MESH_IND_OFF,
    /** @brief The host lacks VK_EXT_mesh_shader's indirect draws, buffer device addresses or multiDrawIndirect. */
    MESH_IND_HOST,
    /** @brief A count in guest memory, without drawIndirectCount. */
    MESH_IND_COUNT,
    /** @brief More records than MESH_IND_CAP or maxDrawIndirectCount, or a stride not a multiple of 4. */
    MESH_IND_MAX,
    /** @brief The records or the count are not in one memory pool's buffer. */
    MESH_IND_POOL,
    /** @brief A trace (RELIFT_NVN_TRACE) or trace-mode programs. */
    MESH_IND_TRACE,
    /** @brief The programs run on the compute back end. */
    MESH_IND_COMPUTE,
    /** @brief The table's translation of a program has no first-task array (a table made before it). */
    MESH_IND_TABLE,
    /** @brief The device buffer of the converted records could not be made. */
    MESH_IND_BUFFER,
    /**
     * @brief A state a mesh draw stops on (geometry mode, no mesh program or pipeline, a missing fragment variant):
     * the CPU path stops only when a record draws something, as the console draws nothing for empty records.
     */
    MESH_IND_STATE,
    MESH_IND_KINDS
};

static uint64_t mesh_ind_counts[MESH_IND_KINDS];

void nvn_draw_mesh_ind_counts(uint64_t out[NVN_MESH_IND_KINDS])
{
    for (int i = 0; i < MESH_IND_KINDS && i < NVN_MESH_IND_KINDS; i++)
        out[i] = __atomic_load_n(&mesh_ind_counts[i], __ATOMIC_RELAXED);
}

void nvn_draw_mesh_ind_report(double frames)
{
    static uint64_t was[MESH_IND_KINDS];
    uint64_t now[NVN_MESH_IND_KINDS], any = 0;
    double f[MESH_IND_KINDS];
    nvn_draw_mesh_ind_counts(now);
    for (int i = 0; i < MESH_IND_KINDS; i++) {
        any |= now[i] - was[i];
        f[i] = frames > 0 ? (double)(now[i] - was[i]) / frames : 0;
        was[i] = now[i];
    }
    if (any)
        rl_log(RL_LOG_INFO, "nvn",
               "indirect mesh draws per present: %.1f on the device; on the CPU after a wait: off %.1f, host %.1f, "
               "count feature %.1f, too many %.1f, pool %.1f, trace %.1f, compute back end %.1f, table %.1f, "
               "buffer %.1f, state %.1f",
               f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10]);
}

_Static_assert(MESH_IND_KINDS == NVN_MESH_IND_KINDS, "nvn_draw_mesh_ind_counts kinds");

typedef nvn_mesh_ind mesh_ind;

/**
 * @brief The device buffer an indirect mesh draw's records become: MESH_IND_CAP VkDrawMeshTasksIndirectCommandEXT
 * (12 bytes; for 1D, fill y and z with 1 and copy x), then MESH_IND_CAP first tasks (the array the
 * programs read at 4 * DrawIndex), the raw and validated counts and one error word per batch slot.
 * Ordered by full barriers like the compute back end's mesh buffer.
 */
static struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t addr;
    bool tried;
    nvn_buffer_pass check;
    staging errors;
    bool pending[NVN_SLOTS];
} mind;

/* Report the device's cumulative count at normal batch retirement, never wait just to validate a draw. */
static void mesh_grid_finished(uint32_t slot)
{
    if (!mind.pending[slot])
        return;
    mind.pending[slot] = false;
    uint32_t rejected;
    if (!nvn_vk_read_bytes(&rejected, mind.errors.map + 4 * slot, 4))
        rl_log(RL_LOG_ERROR, "nvn", "cannot read indirect mesh validation status");
    else if (rejected)
        rl_log(RL_LOG_ERROR, "nvn", "rejected %u indirect mesh grids exceeding workgroup limits", rejected);
}

#define MESH_IND_FIRSTS (12ull * MESH_IND_CAP)
#define MESH_IND_RAW_COUNT (16ull * MESH_IND_CAP)
#define MESH_IND_DRAW_COUNT (MESH_IND_RAW_COUNT + 4)
#define MESH_IND_ERRORS (MESH_IND_DRAW_COUNT + 4)
#define MESH_IND_BYTES (MESH_IND_ERRORS + 4 * NVN_SLOTS)

static bool mesh_ind_buffer(void)
{
    if (mind.buf || mind.tried)
        return mind.buf != NULL;
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("the mesh indirect buffer is not made yet") == RL_OK;
    mind.tried = true;
    if (!g.bda)
        return nvn_vk_gpu_buffer(&mind.buf, &mind.mem, MESH_IND_BYTES);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = MESH_IND_BYTES,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &mind.buf) != VK_SUCCESS) {
        mind.buf = NULL;
        return false;
    }
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, mind.buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, 0);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &mind.mem) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, mind.buf, mind.mem, 0) != VK_SUCCESS) {
        if (mind.mem)
            VK(vkFreeMemory)(g.dev, mind.mem, NULL);
        VK(vkDestroyBuffer)(g.dev, mind.buf, NULL);
        mind.buf = NULL;
        mind.mem = NULL;
        rl_log(RL_LOG_ERROR, "nvn", "cannot make the buffer of indirect mesh draws on the device");
        return false;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = mind.buf };
    mind.addr = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    return true;
}

uint64_t nvn_mesh_ind_first_tasks(void) { return g.bda && mesh_ind_buffer() ? mind.addr + MESH_IND_FIRSTS : 0; }

VkBuffer nvn_mesh_ind_device(uint64_t *firsts, uint64_t *count)
{
    *firsts = MESH_IND_FIRSTS;
    /* Pool-migration tests also exercise the copy alone on hosts without mesh shaders. */
    *count = g.mesh_shader ? MESH_IND_DRAW_COUNT : MESH_IND_RAW_COUNT;
    return mesh_ind_buffer() ? mind.buf : NULL;
}

bool nvn_mesh_ind_convert(VkCommandBuffer cb, const nvn_mesh_ind *ind)
{
    if (NVN_OWNER("a mesh indirect conversion"))
        return false;
    if (!ind->max || ind->max > MESH_IND_CAP || !mesh_ind_buffer())
        return false;
    const uint32_t *limits = ind->task ? g.task_limits : g.mesh_limits;
    uint32_t slot = g.slot;
    uint32_t push[] = { limits[0], limits[1], limits[2], limits[3], ind->max,
                        ind->cnt ? MESH_IND_RAW_COUNT / 4 : 0, MESH_IND_DRAW_COUNT / 4,
                        g.max_draw_indirect, MESH_IND_ERRORS / 4 + slot };
    if (g.mesh_shader && ((!mind.errors.buf && !nvn_vk_readback_new(&mind.errors, 4 * NVN_SLOTS)) ||
                          (!mind.check.pipeline && !nvn_buffer_pass_make(&mind.check, mind.buf, MESH_IND_BYTES,
                              nvn_mesh_grid_spv, sizeof nvn_mesh_grid_spv, sizeof push))))
        return false;
    nvn_vk_barrier(cb);
    if (!ind->grid) {
        VK(vkCmdFillBuffer)(cb, mind.buf, 0, 12ull * ind->max, 1);
        nvn_vk_barrier(cb);
    }
    VkBufferCopy cp[256];
    uint32_t n = 0;
    for (uint32_t i = 0; i < ind->max; i++) {
        uint64_t at = ind->src_off + (uint64_t)i * ind->stride;
        cp[n++] = (VkBufferCopy){ at, 12ull * i, ind->grid ? 12 : 4 };
        if (!ind->grid)
            cp[n++] = (VkBufferCopy){ at + 4, MESH_IND_FIRSTS + 4ull * i, 4 };
        if (n == sizeof cp / sizeof cp[0] || i + 1 == ind->max) {
            VK(vkCmdCopyBuffer)(cb, ind->src, mind.buf, n, cp);
            n = 0;
        }
    }
    if (ind->cnt) {
        VkBufferCopy c = { ind->cnt_off, MESH_IND_RAW_COUNT, 4 };
        VK(vkCmdCopyBuffer)(cb, ind->cnt, mind.buf, 1, &c);
    }
    if (g.mesh_shader) {
        VkBufferCopy status = { MESH_IND_ERRORS + 4 * slot, 4 * slot, 4 };
        if (!mind.pending[slot])
            VK(vkCmdFillBuffer)(cb, mind.buf, status.srcOffset, 4, 0);
        nvn_vk_barrier(cb);
        nvn_buffer_pass_run(cb, &mind.check, push, sizeof push, (ind->max + 63) / 64, 1);
        nvn_vk_barrier(cb);
        VK(vkCmdCopyBuffer)(cb, mind.buf, mind.errors.buf, 1, &status);
        mind.pending[slot] = true;
    }
    nvn_vk_barrier(cb);
    return true;
}

void nvn_mesh_ind_draw(VkCommandBuffer cb, const nvn_mesh_ind *ind)
{
    if (NVN_OWNER("a native indirect mesh command"))
        return;
    nvn_vk_before_cmd(VKG_COUNT);
    nvn_vk_command_note();
    if (ind->cnt)
        g.draw_mesh_indirect_count(cb, mind.buf, 0, mind.buf, MESH_IND_DRAW_COUNT, ind->max, 12);
    else
        g.draw_mesh_indirect(cb, mind.buf, 0, ind->max, 12);
}

/** @brief nvn_mesh_ind_convert into the batch being recorded, outside a render pass. */
static bool mesh_ind_convert(replay *r, const mesh_ind *ind) { return nvn_vk_begin(r) && nvn_mesh_ind_convert(g.cb, ind); }

/** @brief What a mesh draw puts into the batch being recorded. */
typedef struct mesh_data {
    module *const *mods;
    uint32_t first;
    const VkDescriptorSetLayout *layouts;
    VkDescriptorSet sets[3];
    /** @brief An indirect draw on the device, whose records are converted with the banks (mesh_ind_convert). */
    const mesh_ind *ind;
} mesh_data;

/** @brief Puts a mesh draw's constant banks into the batch being recorded (an nvn_vk_stage step). */
static int stage_mesh(replay *r, void *arg)
{
    mesh_data *dd = arg;
    int rc = write_constants(r, dd->mods, dd->first, dd->layouts, dd->sets);
    if (rc == RL_OK && dd->ind && !mesh_ind_convert(r, dd->ind))
        return nvn_vk_stop(r, "cannot record an indirect mesh draw's conversion");
    return rc;
}

/** @brief The alpha test function constant of the fragment program, in k (as a draw makes it). */
static int mesh_alpha(replay *r, pipe_key *k, module *frag)
{
    nvn_gfx *st = r->st;
    if (!frag || !frag->alpha_test)
        return RL_OK;
    uint64_t func = 8;
    int rc;
    if (st->have_color_state &&
        (rc = sgetter(r, &st->dec.alpha, st->gen_color_state, "nvnColorStateGetAlphaTest", st->color_state, 4, NULL, 0, 0,
                      NULL, &func)) != RL_OK)
        return rc;
    if ((uint32_t)func < 1 || (uint32_t)func > 8)
        return nvn_vk_stop(r, "alpha test function %u", (uint32_t)func);
    if (k->nspec[1] == MAX_SPECS)
        return nvn_vk_stop(r, "program %s has no room for its alpha test constant", frag->key);
    k->spec_map[1][k->nspec[1]] = (VkSpecializationMapEntry){ ALPHA_FUNC_SPEC, 4 * k->nspec[1], 4 };
    k->spec[1][k->nspec[1]++] = (uint32_t)func;
    nvn_spec_sort(&k->nspec[1], k->spec_map[1], k->spec[1]);
    return RL_OK;
}

/**
 * @brief The draw of the native back end: vkCmdDrawMeshTasksEXT over the task workgroups; with ind, the records of
 * an indirect draw converted on the device (mesh_ind_convert) and drawn by vkCmdDrawMeshTasksIndirect(Count)EXT,
 * each draw's first task read from the converted array by DrawIndex, c[0]'s first task 0.
 */
static int draw_mesh_native(replay *r, module *const *mods, pipe_key *k, uint32_t first, VkExtent3D grid,
                            const mesh_ind *ind, uint32_t groups)
{
    if (NVN_OWNER("native mesh commands have no recorder encoding"))
        return RL_PENDING;
    nvn_gfx *st = r->st;
    int rc;
    k->mesh_mode = 1;
    if ((rc = nvn_draw_fixed_state(r, k)) != RL_OK || (rc = a2c_spec(r, mods[1], k)) != RL_OK)
        return rc;
    nvn_core_leave();
    VkPipeline p = nvn_pipe_graphics(k);
    if (!p)
        return nvn_vk_stop(r, "the host driver cannot make a pipeline for this mesh draw: %s", nvn_pipe_why());
    bool traced = (mods[NVN_STAGE_TASK] && mods[NVN_STAGE_TASK]->trace_words) ||
                  (mods[NVN_STAGE_MESH] && mods[NVN_STAGE_MESH]->trace_words) || (mods[1] && mods[1]->trace_words);
    if (traced && NVN_OWNER("a GPU trace buffer"))
        return RL_PENDING;
    if (traced && (!d.trace_on || !trace_buffer() || !nvn_vk_flush(r)))
        return nvn_vk_stop(r, "a mesh draw with trace-mode programs needs RELIFT_NVN_GPU_TRACE=1");
    if (traced)
        memset(d.tbuf.map, 0, 4u * TRACE_IDS_AT);
    mesh_data dd = { .mods = mods, .first = first, .layouts = d.set_layout, .ind = ind };
    uint64_t written_pages = nvn_mirror_written_pages_address();
    if ((rc = nvn_vk_stage(r, stage_mesh, &dd, "a mesh draw")) != RL_OK)
        return rc;
    VkRect2D area;
    if ((rc = nvn_counters_prepare(r)) != RL_OK)
        return rc;
    if (!nvn_vk_begin_rendering(r, &area))
        return stop_no_targets(r);
    uint32_t counted = nvn_counters_begin(st, false, false);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    nvn_pipe_set_dynamic(g.cb, k);
    if (k->shading_rate)
        nvn_shading_rate_bind(st);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, d.set_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    fixed_push fp = {
        .point_size = st->point_size,
        .alpha_ref = st->alpha_ref,
        .written_pages = written_pages,
        .first_tasks = ind && !ind->grid ? nvn_mesh_ind_first_tasks() : 0,
    };
    if (traced)
        nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, NVN_TRACE_SET, 1, &d.tset);
    nvn_cmd_push(d.layout, FIXED_STAGES, sizeof fp, &fp);
    dynamic_state(r, area, k);
    nvn_cond_begin(st);
    if (!ind)
        g.draw_mesh_tasks(g.cb, grid.width, grid.height, grid.depth);
    else
        nvn_mesh_ind_draw(g.cb, ind);
    nvn_cond_end(st);
    nvn_counters_end(counted);
    if (!nvn_vk_range_worker())
        for (uint32_t i = 0; i < st->ncolor; i++)
            nvn_motion_ui_written(st->color[i].v);
    nvn_vk_mesh_drew(mods[NVN_STAGE_MESH] ? mods[NVN_STAGE_MESH]->key : NULL, mods[1] ? mods[1]->key : NULL, groups);
    nvn_texset_uses_recorded();
    if (traced) {
        nvn_vk_end_rendering();
        if (!nvn_vk_flush(r))
            return nvn_vk_stop(r, "the host device failed the traced mesh draw (%s)", last_text());
        for (uint32_t s = 1; s < NVN_STAGES; s++)
            if (mods[s] && mods[s]->trace_words && (s == 1 || s >= NVN_STAGE_TASK))
                trace_report(r, mods[s]->key, s, mods[s]->trace_words);
    }
    return RL_OK;
}

/** @brief Cover n guest workgroups, without exceeding Vulkan's guaranteed grid or wrapping a padded 32-bit slot ID. */
static bool dispatch_dims(uint32_t n, uint32_t slots, uint32_t *x, uint32_t *y)
{
    if (!slots)
        slots = 1;
    uint32_t groups = n ? 1 + (n - 1) / slots : 1;
    *x = groups < MESH_DISPATCH_X ? groups : MESH_DISPATCH_X;
    *y = 1 + (groups - 1) / MESH_DISPATCH_X;
    return *y <= MESH_DISPATCH_X && (uint64_t)*x * *y * slots <= (UINT64_C(1) << 32);
}

#ifdef NVN_INDEX_TEST
int nvn_test_dispatch_dims(uint32_t n, uint32_t slots, uint32_t *x, uint32_t *y)
{
    return dispatch_dims(n, slots, x, y);
}
#endif

void nvn_draw_mesh_status_copy(VkBuffer mesh, VkBuffer status)
{
    uint32_t *used = nvn_vk_mesh_status_count();
    VkBufferCopy cp = { 4ull * MESH_H_MESHES, 16ull * *used, 12 };
    VK(vkCmdCopyBuffer)(g.cb, mesh, status, 1, &cp);
    (*used)++;
}

/**
 * @brief The draw of the compute back end (the translator's mesh_fallback): the task program over count workgroups,
 * the scan of its mesh counts, the mesh program by indirect dispatch, then an indirect draw of the records with the
 * helper vertex program, all in the buffer every pass shares and in submission order. mi and ti are the mesh and
 * task programs' pipelines (ti NULL without a task program).
 */
static int draw_mesh_compute(replay *r, module *const *mods, pipe_key *k, const nvn_mesh_info *mi,
                             const nvn_mesh_info *ti, uint32_t first, uint32_t count)
{
    nvn_gfx *st = r->st;
    int rc;
    if (!mesh_layouts())
        return nvn_vk_stop(r, "cannot make the mesh pass layouts");
    if (d.moverflow)
        return nvn_vk_stop(r, "an earlier mesh draw overflowed the mesh buffer");
    module *mesh = mods[NVN_STAGE_MESH], *task = mods[NVN_STAGE_TASK];
    module *scan_m = module_helper(r, "scan", mesh, NVN_STAGE_MESH), *vert = module_helper(r, "vertex", mesh, 0);
    if (!scan_m || !vert)
        return NVN_PENDING();
    /* What the pass may write: a program storing through global addresses made its batch one that may write anywhere
     * when it was looked up (program_of, module_helper); every other guest store goes through a storage buffer slot of
     * the task, mesh or fragment stage (the helpers bind the mesh stage's), so the slots' ranges bound it.
     * RELIFT_NVN_MESH_WRITE_ALL=1 marks the batch as writing anywhere for any store (the path before). */
    bool mesh_stores = mesh->stores_guest || (task && task->stores_guest) || scan_m->stores_guest || vert->stores_guest ||
                  (mods[1] && mods[1]->stores_guest);
    nvn_draw_mesh_mark_writes(st, mesh_stores);
    if (vert->other_sets || scan_m->other_sets)
        return nvn_vk_stop(r, "a helper of mesh program %s uses a set the layer does not bind", mesh->key);
    for (uint32_t s = NVN_STAGE_TASK; s <= NVN_STAGE_MESH; s++)
        for (uint32_t i = 0; mods[s] && i < NVN_STORAGE_SLOTS; i++)
            if (st->gstorage[s][i].size && !nvn_gpu_mapped(st->gstorage[s][i].addr, (uint32_t)st->gstorage[s][i].size)) {
                char where[512];
                nvn_gpu_describe(st->gstorage[s][i].addr, where, sizeof where);
                return nvn_vk_stop(r, "program %s: storage buffer %u at 0x%llx (0x%x bytes) is not in one memory pool: %s",
                                   mods[s]->key, i, (unsigned long long)st->gstorage[s][i].addr,
                                   (uint32_t)st->gstorage[s][i].size, where);
            }
    uint64_t total = d.mstatus.size ? MESH_BUFFER_BYTES : 0;
    if (total > g.max_storage_range)
        total = g.max_storage_range & ~3u;
    if (total > (uint64_t)g.max_index_value * 4)
        total = (uint64_t)g.max_index_value * 4;
    uint64_t words = total / 4, pw = ti ? ti->payload_words : 0, n = ti ? count : 0;
    uint64_t scan_at = MESH_HEADER_WORDS + n * pw, mesh_at = scan_at + (ti ? n + 1 : 0);
    uint64_t per = (uint64_t)mi->record_words + (mi->indexed ? mi->index_words : 0);
    if (!per || mesh_at >= words || (words - mesh_at) / per < 1)
        return nvn_vk_stop(r, "a mesh draw of %u tasks needs more than the %llu MiB mesh buffer", count,
                           (unsigned long long)(MESH_BUFFER_BYTES >> 20));
    uint64_t cap = (words - mesh_at) / per;
    uint64_t verts = (uint64_t)mi->max_vertices + 1;
    if (cap * verts > (uint64_t)g.max_index_value)
        cap = g.max_index_value / verts;
    uint32_t hdr[MESH_HEADER_WORDS] = { 0 };
    hdr[MESH_H_TASKS] = (uint32_t)n;
    hdr[MESH_H_CAP] = (uint32_t)cap;
    hdr[MESH_H_TASK_RECS] = MESH_HEADER_WORDS;
    hdr[MESH_H_TASK_SCAN] = (uint32_t)scan_at;
    hdr[MESH_H_MESH_RECS] = (uint32_t)mesh_at;
    hdr[MESH_H_INDEXES] = (uint32_t)(mesh_at + cap * mi->record_words);
    uint32_t mx, my;
    if (!dispatch_dims(count, ti ? ti->slots : mi->slots, &mx, &my))
        return nvn_vk_stop(r, "mesh dispatch for %u workgroups exceeds the compute grid", count);
    if (!ti) {
        hdr[MESH_H_MESHES] = count;
        hdr[MESH_H_DISPATCH] = mx;
        hdr[MESH_H_DISPATCH + 1] = my;
        hdr[MESH_H_DISPATCH + 2] = 1;
    }
    pipe_key kg;
    memset(&kg, 0, sizeof kg);
    static const uint32_t list[4] = { 0, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    if (mi->topology < 1 || mi->topology > 3)
        return nvn_vk_stop(r, "mesh program %s has output topology %u", mesh->key, mi->topology);
    kg.topology = list[mi->topology];
    kg.mods[0] = vert->id;
    kg.nspec[1] = k->nspec[1];
    memcpy(kg.spec_map[1], k->spec_map[1], sizeof kg.spec_map[1]);
    memcpy(kg.spec[1], k->spec[1], sizeof kg.spec[1]);
    if (mods[1] && !(kg.mods[1] = nvn_module_fragment_for(vert, mods[1])))
        return nvn_vk_stop(r, "cannot make the fragment program %s for the varyings the helper vertex program writes",
                           mods[1]->key);
    kg.mesh_mode = 2;
    if ((rc = nvn_draw_fixed_state(r, &kg)) != RL_OK || (rc = a2c_spec(r, mods[1], &kg)) != RL_OK)
        return rc;
    kg.topology = list[mi->topology];
    nvn_core_leave();
    VkPipeline gp = nvn_pipe_graphics(&kg);
    if (!gp)
        return nvn_vk_stop(r, "the host driver cannot make a pipeline for this mesh draw: %s", nvn_pipe_why());
    VkPipeline tp = NULL, sp, mp;
    if (task && !(tp = mesh_pass_pipeline(r, task, k->nspec[NVN_STAGE_TASK], k->spec_map[NVN_STAGE_TASK],
                                          k->spec[NVN_STAGE_TASK])))
        return NVN_PENDING();
    if (!(sp = mesh_pass_pipeline(r, scan_m, 0, NULL, NULL)) ||
        !(mp = mesh_pass_pipeline(r, mesh, k->nspec[NVN_STAGE_MESH], k->spec_map[NVN_STAGE_MESH],
                                  k->spec[NVN_STAGE_MESH])))
        return NVN_PENDING();
    mesh_data dd = { .mods = mods, .first = first, .layouts = d.mset_layout };
    fixed_push cfp = { .written_pages = nvn_mirror_written_pages_address() };
    if ((rc = nvn_vk_stage(r, stage_mesh, &dd, "a mesh draw")) != RL_OK)
        return rc;
    if (*nvn_vk_mesh_status_count() >= MESH_STATUS_SLOTS && !nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    VkRect2D area;
    if ((rc = nvn_counters_prepare(r)) != RL_OK)
        return rc;
    if (!nvn_vk_begin(r))
        return nvn_vk_stop(r, "cannot begin a command buffer");
    VkDescriptorSet sets[4] = { dd.sets[0], dd.sets[1], dd.sets[2], d.mset };
    VK(vkCmdUpdateBuffer)(g.cb, d.mbuf, 0, sizeof hdr, hdr);
    nvn_vk_barrier(g.cb);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, d.mlayout, 0, 4, sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_COMPUTE, d.mlayout, d.mset_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    nvn_cmd_push(d.mlayout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof cfp, &cfp);
    if (task) {
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, tp);
        VK(vkCmdDispatch)(g.cb, mx, my, 1);
        nvn_vk_barrier(g.cb);
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, sp);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_barrier(g.cb);
    }
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, mp);
    VK(vkCmdDispatchIndirect)(g.cb, d.mbuf, 4ull * MESH_H_DISPATCH);
    nvn_vk_barrier(g.cb);
    nvn_draw_mesh_status_copy(d.mbuf, d.mstatus.buf);
    nvn_vk_barrier(g.cb);
    if (!nvn_vk_begin_rendering(r, &area))
        return stop_no_targets(r);
    uint32_t counted = nvn_counters_begin(st, false, false);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
    nvn_pipe_set_dynamic(g.cb, &kg);
    if (kg.shading_rate)
        nvn_shading_rate_bind(st);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.mlayout, 0, 4, sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_GRAPHICS, d.mlayout, d.mset_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    fixed_push fp = {
        .point_size = st->point_size,
        .alpha_ref = st->alpha_ref,
        .written_pages = cfp.written_pages,
    };
    nvn_cmd_push(d.mlayout, FIXED_STAGES, sizeof fp, &fp);
    dynamic_state(r, area, &kg);
    nvn_draw_crumb mc = { .pipe = (uintptr_t)gp, .count = count, .instances = 1, .first = first };
    memcpy(mc.vs, mesh->key, sizeof mc.vs);
    if (mods[1])
        memcpy(mc.fs, mods[1]->key, sizeof mc.fs);
    uint64_t crumb = nvn_crumb_on() ? nvn_crumb_before(r, 'm', &mc) : 0;
    if (mi->indexed) {
        nvn_cmd_bind_index(d.mbuf, 0, VK_INDEX_TYPE_UINT32);
        VK(vkCmdDrawIndexedIndirect)(g.cb, d.mbuf, 4ull * MESH_H_DRAW_INDEXED, 1, 20);
    } else {
        VK(vkCmdDrawIndirect)(g.cb, d.mbuf, 4ull * MESH_H_DRAW, 1, 16);
    }
    nvn_crumb_after(crumb);
    nvn_vk_mesh_drew(mesh->key, mods[1] ? mods[1]->key : NULL, count);
    nvn_texset_uses_recorded();
    nvn_counters_end(counted);
    if (!nvn_vk_range_worker())
        for (uint32_t i = 0; i < st->ncolor; i++)
            nvn_motion_ui_written(st->color[i].v);
    nvn_vk_end_rendering();
    return RL_OK;
}

static int draw_mesh_grid_inner(replay *r, uint32_t first, VkExtent3D grid, mesh_ind *ind, bool xyz)
{
    nvn_gfx *st = r->st;
    bool run;
    int rc = nvn_draw_render_enabled_gpu(r, &run);
    if (rc != RL_OK || !run || (!ind && (!grid.width || !grid.height || !grid.depth)))
        return rc;
    bool convert_1d = ind && !xyz;
#define MESH_IND_STOP(...) (convert_1d ? (ind->why = MESH_IND_STATE, RL_OK) : nvn_vk_stop(r, __VA_ARGS__))
    if (!nvn_geometry_mode_draws(st->geometry_mode, true))
        return MESH_IND_STOP("a mesh draw in geometry processing mode %u, which does not run the mesh pipeline",
                             st->geometry_mode);
    if (!layouts())
        return MESH_IND_STOP("cannot make the pipeline layout");
    if (!st->code[NVN_STAGE_MESH])
        return MESH_IND_STOP("a mesh draw without a mesh program");
    memset(st->ubo_patched, 0, sizeof st->ubo_patched);
    if (!nvn_vk_range_worker() && nvn_trace_active)
        nvn_trace_begin(r, "mesh");
    pipe_key k;
    memset(&k, 0, sizeof k);
    module *mods[NVN_STAGES] = { NULL };
    static const uint32_t used[] = { NVN_STAGE_TASK, NVN_STAGE_MESH, 1 };
    for (uint32_t i = 0; i < sizeof used / sizeof used[0]; i++)
        if ((rc = prepare_stage(r, &k, mods, used[i], 0)) != RL_OK)
            return rc;
    module *mesh = mods[NVN_STAGE_MESH], *task = mods[NVN_STAGE_TASK];
    nvn_mesh_info mi, ti;
    if (!nvn_mesh_info_of(mesh->recs, mesh->nrecs, &mi))
        return MESH_IND_STOP("mesh program %s has no pipeline in the build's shader table", mesh->key);
    if (task && (!nvn_mesh_info_of(task->recs, task->nrecs, &ti) || ti.native != mi.native))
        return MESH_IND_STOP("task program %s and mesh program %s were not translated for one back end", task->key,
                             mesh->key);
    if ((rc = mesh_alpha(r, &k, mods[1])) != RL_OK)
        return rc;
    if (xyz && !mi.native)
        return nvn_vk_stop(r, "3D mesh grids require a native mesh program");
    if (convert_1d) {
        bool traced = (task && task->trace_words) || mesh->trace_words || (mods[1] && mods[1]->trace_words);
        ind->why = !mi.native               ? MESH_IND_COMPUTE
                   : traced                 ? MESH_IND_TRACE
                   : !mi.first_tasks || (task && !ti.first_tasks) ? MESH_IND_TABLE
                   : !g.mesh_shader         ? MESH_IND_STATE
                   : mods[1] && !nvn_module_fragment_for(mesh, mods[1]) ? MESH_IND_STATE
                   : !mesh_ind_buffer()     ? MESH_IND_BUFFER
                                            : MESH_IND_GPU;
        if (ind->why != MESH_IND_GPU)
            return RL_OK;
    }
#undef MESH_IND_STOP
    if ((rc = shader_residency(r, mods, NVN_STAGES)) != RL_OK)
        return rc;
    if (!graphics_reports(r, mods, mi.native))
        return nvn_vk_stop(r, "cannot order mesh stores after counter reports");
    note_last("mesh draw", mods, NVN_STAGES);
    check_slots(st, mods, NVN_STAGE_TASK, NVN_STAGE_MESH);
    nvn_draw_note_state *note = nvn_vk_draw_note();
    note->mesh = true;
    for (uint32_t s = NVN_STAGES; s-- > NVN_STAGE_TASK;) {
        const nvn_consts *cb = &st->consts[s];
        uint32_t w[4] = { 0 };
        if (cb->addr && cb->size >= 16) {
            const uint8_t *p = nvn_rd("mesh draw c1 log", r->mem, cb->addr, 16);
            if (!p)
                return RL_PENDING;
            memcpy(w, p, 16);
        }
        note->c1[s].addr = cb->addr;
        note->c1[s].size = cb->size;
        memcpy(note->c1[s].w, w, sizeof w);
        for (uint32_t j = 0; j < 4; j++) {
            note->c1[s].slot[j].addr = st->gstorage[s][j].addr;
            note->c1[s].slot[j].size = st->gstorage[s][j].size;
        }
    }
    uint32_t groups = grid.width;
    if (mi.native) {
        if (!g.mesh_shader)
            return nvn_vk_stop(r, "mesh program %s was translated for VK_EXT_mesh_shader, which the host device lacks",
                               mesh->key);
        if (mods[1] && !(k.mods[1] = nvn_module_fragment_for(mesh, mods[1])))
            return nvn_vk_stop(r, "cannot make the fragment program %s for the varyings the mesh program writes",
                               mods[1]->key);
        if (ind) {
            ind->task = task != NULL;
        } else {
            const uint32_t *limits = task ? g.task_limits : g.mesh_limits;
            if (grid.width > limits[1] || grid.height > limits[2] || grid.depth > limits[3] ||
                grid.depth > limits[0] / grid.width / grid.height)
                return nvn_vk_stop(r, "%s grid %ux%ux%u exceeds workgroup limits (%ux%ux%u, total %u)",
                                   task ? "task" : "mesh", grid.width, grid.height, grid.depth,
                                   limits[1], limits[2], limits[3], limits[0]);
            groups = grid.width * grid.height * grid.depth;
        }
        rc = draw_mesh_native(r, mods, &k, ind ? 0 : first, grid, ind, groups);
    } else {
        if (st->cond_buf && ((rc = nvn_draw_render_enabled(r, &run)) != RL_OK || !run))
            return rc;
        rc = draw_mesh_compute(r, mods, &k, &mi, task ? &ti : NULL, first, grid.width);
    }
    if (rc == RL_OK)
        mark_stage_writes(r, st, mods, 1, NVN_STAGES - 1, mi.native);
    if (!nvn_vk_range_worker() && rc == RL_OK && nvn_trace_active) {
        nvn_trace_cmd tc = { .first = first, .count = groups, .groups = { grid.width, grid.height, grid.depth } };
        for (uint32_t s = 0; s < NVN_STAGES; s++)
            tc.keys[s] = mods[s] ? mods[s]->key : NULL;
        nvn_trace_end(r, &tc);
    }
    return rc;
}

static int draw_mesh_grid(replay *r, uint32_t first, VkExtent3D grid, mesh_ind *ind, bool xyz)
{
    r->depth_storage_graphics = true;
    int rc = draw_mesh_grid_inner(r, first, grid, ind, xyz);
    r->depth_storage_graphics = false;
    return nvn_untile_depth_commit(r, rc);
}

static int draw_mesh(replay *r, uint32_t first, uint32_t count, mesh_ind *ind)
{
    return draw_mesh_grid(r, first, (VkExtent3D){ count, 1, 1 }, ind, false);
}

static int draw_mesh_grid_indirect(replay *r, uint64_t addr, uint64_t count_addr, int32_t max, int32_t stride,
                                   bool counted)
{
    bool run;
    int rc = nvn_draw_render_enabled_gpu(r, &run);
    if (rc != RL_OK || !run || max <= 0)
        return rc;
    if (NVN_OWNER("a native indirect mesh grid"))
        return RL_PENDING;
    if (!g.mesh_shader || !g.draw_mesh_indirect || (max > 1 && !g.multi_draw_indirect) ||
        (uint32_t)max > g.max_draw_indirect || (uint32_t)max > MESH_IND_CAP ||
        (counted && !g.draw_mesh_indirect_count))
        return nvn_vk_stop(r, "the host cannot draw %d %sindirect mesh grids", max, counted ? "counted " : "");
    if (stride <= 0)
        stride = 12;
    if (stride < 12 || stride % 4)
        return nvn_vk_stop(r, "indirect mesh grid stride %d is not a four-byte aligned XYZ record", stride);
    mesh_ind ind = { .max = (uint32_t)max, .stride = (uint32_t)stride, .grid = true };
    uint64_t bytes = (uint64_t)(ind.max - 1) * ind.stride + 12;
    if (!nvn_gpu_mapped(addr, bytes) || !(ind.src = nvn_draw_pool_span(addr, bytes, 4, &ind.src_off)))
        return nvn_vk_stop(r, "indirect mesh grid at 0x%llx is not in an aligned device buffer", (unsigned long long)addr);
    if (counted && (!count_addr || !nvn_gpu_mapped(count_addr, 4) ||
                    !(ind.cnt = nvn_draw_pool_span(count_addr, 4, 4, &ind.cnt_off))))
        return nvn_vk_stop(r, "indirect mesh grid count at 0x%llx is not in an aligned device buffer",
                           (unsigned long long)count_addr);
    return draw_mesh_grid(r, 0, (VkExtent3D){ 0 }, &ind, true);
}

/**
 * @brief Whether indirect mesh draws run on the device (RELIFT_NVN_MESH_GPU_INDIRECT=1; off by default: it cost
 * 0.9 ms a present in one measured workload, and its copies end the render pass; per draw, so an A/B switches
 * within a run).
 */
static bool mesh_gpu_indirect_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_MESH_GPU_INDIRECT", &on, &is_ab) != 0;
}

static bool mesh_ind_held(uint64_t indirect, uint64_t count_addr, uint32_t max, uint32_t stride)
{
    if (nvn_vk_range_worker())
        return false;
    uint64_t at = nvn_gpu_guest(indirect), size = (uint64_t)max * stride;
    uint64_t count = count_addr ? nvn_gpu_guest(count_addr) : 0;
    if (nvn_counters_report_due(at, size) || (count_addr && nvn_counters_report_due(count, 4)))
        return false;
    return nvn_vk_unsettled(at, size) || nvn_mirror_owed_at(at, size) ||
           (count_addr && (nvn_vk_unsettled(count, 4) || nvn_mirror_owed_at(count, 4)));
}

/** @brief Why ind cannot be drawn on the device before the programs are looked at, else MESH_IND_GPU. */
static int mesh_ind_plan(uint64_t indirect, uint64_t count_addr, uint32_t max, uint32_t stride, mesh_ind *ind)
{
    *ind = (mesh_ind){ .max = max, .stride = stride };
    if (!mesh_gpu_indirect_on() && !mesh_ind_held(indirect, count_addr, max, stride))
        return MESH_IND_OFF;
    if (!g.draw_mesh_indirect || !g.bda || !g.multi_draw_indirect)
        return MESH_IND_HOST;
    if (count_addr && !g.draw_mesh_indirect_count)
        return MESH_IND_COUNT;
    if (max > MESH_IND_CAP || max > g.max_draw_indirect || stride % 4)
        return MESH_IND_MAX;
    if (!nvn_vk_range_worker() && nvn_trace_active)
        return MESH_IND_TRACE;
    void *buf = NULL;
    if (max && (!nvn_gpu_mapped(indirect, (uint64_t)(max - 1) * stride + 8) ||
                !nvn_guest_buffer(nvn_gpu_guest(indirect), (uint64_t)(max - 1) * stride + 8, &buf, &ind->src_off)))
        return MESH_IND_POOL;
    ind->src = buf;
    if (count_addr) {
        if (!nvn_gpu_mapped(count_addr, 4) || !nvn_guest_buffer(nvn_gpu_guest(count_addr), 4, &buf, &ind->cnt_off))
            return MESH_IND_POOL;
        ind->cnt = buf;
    }
    return MESH_IND_GPU;
}

static inline uint32_t indirect_word(const uint8_t *p)
{
    typedef uint32_t unaligned_word __attribute__((aligned(1), may_alias));
    uint32_t value = *(const volatile unaligned_word *)p;
#ifdef NVN_INDEX_TEST
    nvn_test_indirect_read(p);
#endif
    return value;
}

/**
 * @brief The draws of an indirect mesh command: up to max records of stride bytes at the GPU address indirect, each
 * {task count, first task} (NV_mesh_shader's VkDrawMeshTasksIndirectCommandNV), as many as the u32 at count_addr says
 * when it is not 0. The GPU reads them when the draw reaches it, after the work recorded before (which may write
 * them). On the native back end the device does the same: the records and count are copied into the draw's
 * indirect commands and first-task array after a barrier, in the batch (mesh_ind_convert). Otherwise (MESH_IND_*)
 * they are read now, after the host device finished what was recorded before the command, and drawn one by one.
 */
static int draw_mesh_indirect(replay *r, uint64_t indirect, uint64_t count_addr, uint32_t max, uint32_t stride)
{
    bool run;
    int rc = nvn_draw_render_enabled_gpu(r, &run);
    if (rc != RL_OK || !run)
        return rc;
    if (!max)
        return RL_OK;
    mesh_ind ind;
    int why = mesh_ind_plan(indirect, count_addr, max, stride, &ind);
    if (why == MESH_IND_GPU) {
        ind.why = MESH_IND_GPU;
        if ((rc = draw_mesh(r, 0, 0, &ind)) != RL_OK)
            return rc;
        why = ind.why;
    }
    nvn_stat_add(&mesh_ind_counts[why], 1);
    if (why == MESH_IND_GPU) {
        nvn_stat_add(&nvn_ab_engaged, 1);
        return RL_OK;
    }
    /* The records and the count are read now: the device work that wrote them must have finished, nothing else need. */
    uint32_t n = max;
    if (count_addr && !nvn_gpu_mapped(count_addr, 4)) {
        char where[512];
        nvn_gpu_describe(count_addr, where, sizeof where);
        return nvn_vk_stop(r, "an indirect mesh draw's count at 0x%llx is in no pool: %s", (unsigned long long)count_addr,
                           where);
    }
    if (count_addr) {
        if (!nvn_draw_indirect_settle(r, nvn_gpu_guest(count_addr), 4))
            return nvn_vk_stop(r, "the host device failed a submit");
        const uint8_t *word = nvn_rd("mesh indirect count", r->mem, nvn_gpu_guest(count_addr), 4);
        if (!word)
            return RL_PENDING;
        uint32_t c = indirect_word(word);
        n = c < max ? c : max;
    }
    if (n && !nvn_gpu_mapped(indirect, (uint64_t)(n - 1) * stride + 8)) {
        char where[512];
        nvn_gpu_describe(indirect, where, sizeof where);
        return nvn_vk_stop(r, "an indirect mesh draw's %u records of %u bytes at 0x%llx are in no one pool: %s", n,
                           stride, (unsigned long long)indirect, where);
    }
    if (n && !nvn_draw_indirect_settle(r, nvn_gpu_guest(indirect), (uint64_t)(n - 1) * stride + 8))
        return nvn_vk_stop(r, "the host device failed a submit");
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *rec = nvn_rd("mesh indirect record", r->mem, nvn_gpu_guest(indirect + (uint64_t)i * stride), 8);
        if (!rec)
            return RL_PENDING;
        uint32_t first = indirect_word(rec + 4);
        uint32_t count = indirect_word(rec);
        rc = draw_mesh(r, first, count, NULL);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

/** @brief The compute pipeline layout: set 0 the stage's user banks, set 1 its driver banks, set 2 the texture set. */
static bool compute_layouts(void)
{
    if (d.clayout)
        return true;
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("the compute layouts are not made yet") == RL_OK;
    if (!layouts())
        return false;
    VkDescriptorSetLayoutBinding ub[USER_BINDINGS], db[DRIVER_BINDINGS + NVN_STORAGE_SLOTS + 1];
    for (uint32_t b = 0; b < USER_BINDINGS; b++)
        ub[b] = (VkDescriptorSetLayoutBinding){ USER_BINDINGS * NVN_STAGE_COMPUTE + b, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                                1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    for (uint32_t b = 0; b < DRIVER_BINDINGS; b++)
        db[b] = (VkDescriptorSetLayoutBinding){ DRIVER_BINDINGS * NVN_STAGE_COMPUTE + b,
                                                VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    for (uint32_t j = 0; j < NVN_STORAGE_SLOTS; j++)
        db[DRIVER_BINDINGS + j] = (VkDescriptorSetLayoutBinding){ NVN_SLOT_BINDING_BASE + j, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                                  1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    db[DRIVER_BINDINGS + NVN_STORAGE_SLOTS] = (VkDescriptorSetLayoutBinding){
        NVN_COMPUTE_BASE_TABLE_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL
    };
    VkDescriptorSetLayoutCreateInfo li[2] = {
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = USER_BINDINGS, .pBindings = ub },
        { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
          .bindingCount = DRIVER_BINDINGS + NVN_STORAGE_SLOTS + 1,
          .pBindings = db },
    };
    for (int i = 0; i < 2; i++)
        if (VK(vkCreateDescriptorSetLayout)(g.dev, &li[i], NULL, &d.cset_layout[i]) != VK_SUCCESS)
            return false;
    d.cset_layout[2] = d.set_layout[2];
    d.cset_layout[3] = d.set_layout[3];
    d.cset_layout[4] = d.set_layout[4];
    VkPushConstantRange pages = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fixed_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = d.set_layout[4] ? 5 : 4,
                                       .pSetLayouts = d.cset_layout,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pages };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &d.clayout) != VK_SUCCESS)
        return false;
    nvn_pipe_set_layouts(d.layout, d.clayout);
    return true;
}

bool nvn_draw_layouts(void) { return layouts() && compute_layouts(); }

/** @brief The compute pipeline of mesh pass m in the mesh pass layout, with n specialization constants in map and vals. */
static VkPipeline mesh_pass_pipeline(replay *r, const module *m, uint32_t n, const VkSpecializationMapEntry *map,
                                     const uint32_t *vals)
{
    VkSpecializationMapEntry sm[MAX_SPECS];
    uint32_t sv[MAX_SPECS];
    memcpy(sm, map, n * sizeof sm[0]);
    memcpy(sv, vals, n * sizeof sv[0]);
    nvn_spec_sort(&n, sm, sv);
    nvn_core_leave();
    VkPipeline p = nvn_pipe_mesh_compute(m->id, n, sm, sv);
    if (!p)
        nvn_vk_stop(r, "the host driver cannot make a compute pipeline for %s", m->key);
    return p;
}

/** @brief What a dispatch puts into the batch being recorded. */
typedef struct dispatch_data {
    const module *m;
    const uint8_t *c0;
    /** @brief A Switch 1 dispatch's driver bank c[2] (nvn_compute_bank2_v1), NULL on Switch 2. */
    const uint8_t *bank2;
    VkDescriptorSet sets[3];
    /** @brief Where c[0] went in the batch (buffer NULL when the program does not read it). */
    VkDescriptorBufferInfo c0_at;
} dispatch_data;

/** @brief Puts a dispatch's constant banks into the batch being recorded (an nvn_vk_stage step). */
/**
 * @brief Where the descriptor of a compute program's base at c[0] byte off lies: the buffer (*buf) and offset (*boff)
 * of the memory from *start (a GPU address at or below the base) for *n bytes. It covers the base's pool from as far
 * below the base as the device's storage buffer range and alignment allow, so an access at any offset into the pool
 * reads what the console reads; false when no pool holds the base's address.
 */
static bool compute_base_span(const uint8_t *c0, uint32_t off, void **buf, uint64_t *boff, uint64_t *start, uint64_t *n)
{
    nvn_lookups[5]++;
    uint64_t gpu = rl_ld64(c0, off), o, before, rest;
    if (!gpu || !nvn_guest_buffer_rest(nvn_gpu_guest(gpu), buf, &o, &before, &rest))
        return false;
    uint64_t range = g.max_storage_range ? g.max_storage_range : UINT32_MAX, align = g.storage_align;
    if (rest > range - align)
        rest = range - align; /* room to start the descriptor at the alignment below the base */
    uint64_t below = before < range - rest ? before : range - rest;
    uint64_t lead = (o - below) % align;
    if (lead && below >= align - lead)
        below -= align - lead;
    else if (lead && below + lead <= before && below + lead + rest <= range)
        below += lead;
    else if (lead)
        return false;
    *boff = o - below;
    *start = gpu - below;
    *n = below + rest;
    return true;
}

/**
 * @brief The guest GPU bytes [*gpu, *gpu + *bytes) m's accesses through its compute base at c[0] byte off may reach:
 * the base's range record (nvn_base_range) within the base's descriptor span, or without one the whole span
 * (compute_base_span). False when there is no span, or the range and the span share no byte.
 */
static bool base_bytes(const module *m, const uint8_t *c0, uint32_t c0_size, uint32_t off, uint64_t *gpu,
                       uint64_t *bytes)
{
    void *buf;
    uint64_t boff, s, n;
    if (!compute_base_span(c0, off, &buf, &boff, gpu, bytes))
        return false;
    if (!nvn_base_range(m, c0, c0_size, off, &s, &n))
        return true;
    uint64_t lo = s > *gpu ? s : *gpu, end = *gpu + *bytes, hi = s + n < end ? s + n : end;
    if (hi <= lo)
        return false;
    *gpu = lo;
    *bytes = hi - lo;
    return true;
}

/**
 * @brief The storage buffer over a compute program's base at c[0] byte off (module.h cbase), and in *start the low word
 * of the GPU address it starts at (the base table's word). An address of 0 is a null descriptor where the device
 * allows it.
 */
static int nvn_compute_base(replay *r, const module *m, const uint8_t *c0, uint32_t off, VkDescriptorBufferInfo *bi,
                            uint32_t *start)
{
    void *buf = NULL;
    uint64_t boff, gpu, n;
    if (!rl_ld64(c0, off) && g.null_descriptor) {
        *bi = (VkDescriptorBufferInfo){ NULL, 0, VK_WHOLE_SIZE };
        *start = 0;
        return RL_OK;
    }
    if (!compute_base_span(c0, off, &buf, &boff, &gpu, &n))
        return nvn_vk_stop(r, "compute program %s reaches the address 0x%llx in c[0] at 0x%x, which no memory pool holds "
                              "at the storage buffer alignment",
                           m->key, (unsigned long long)rl_ld64(c0, off), off);
    *bi = (VkDescriptorBufferInfo){ (VkBuffer)buf, boff, n };
    *start = (uint32_t)gpu;
    return RL_OK;
}

static int stage_dispatch(replay *r, void *arg)
{
    dispatch_data *dd = arg;
    const nvn_gfx *st = r->st;
    const module *m = dd->m;
    VkDescriptorSet *sets = dd->sets;
    int rc = RL_OK;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = d.pool,
                                       .descriptorSetCount = 2,
                                       .pSetLayouts = d.cset_layout };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, sets) != VK_SUCCESS) {
        if (!nvn_vk_flush(r) || VK(vkAllocateDescriptorSets)(g.dev, &ai, sets) != VK_SUCCESS)
            return nvn_vk_stop(r, "cannot allocate descriptor sets");
    }
    uint64_t flushes = g.flushes;
    sets[2] = nvn_texset();
    VkDescriptorBufferInfo bi[USER_BINDINGS + DRIVER_BINDINGS + NVN_STORAGE_SLOTS + 1];
    VkWriteDescriptorSet wr[USER_BINDINGS + DRIVER_BINDINGS + NVN_STORAGE_SLOTS + 1];
    uint32_t nw = 0;
    uint32_t starts[NVN_COMPUTE_BASE_BYTES / 8] = { 0 };
    for (uint32_t j = 0; j < m->ncbase; j++) {
        if ((rc = nvn_compute_base(r, m, dd->c0, m->cbase[j], &bi[nw], &starts[m->cbase[j] / 8])) != RL_OK)
            return rc;
        wr[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = sets[1],
                                         .dstBinding = NVN_SLOT_BINDING_BASE + j,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .pBufferInfo = &bi[nw] };
        nw++;
    }
    if (m->cbase_table) {
        if ((rc = bank_of(r, starts, sizeof starts, &bi[nw])) != RL_OK)
            return rc;
        wr[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = sets[1],
                                         .dstBinding = NVN_COMPUTE_BASE_TABLE_BINDING,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .pBufferInfo = &bi[nw] };
        nw++;
    }
    for (uint32_t b = 0; b < DRIVER_BINDINGS; b++) {
        if (!(m->driver & (1u << b)))
            continue;
        const nvn_consts *k = &st->consts[NVN_STAGE_COMPUTE];
        if (b == 0) {
            rc = bank_of(r, dd->c0, NVN_BANK2_BYTES, &bi[nw]);
            dd->c0_at = bi[nw];
        }
        else if (b == 1)
            rc = nvn_draw_c1_bank(r, k, &bi[nw]);
        else if (b == 2 && dd->bank2)
            rc = bank_of(r, dd->bank2, NVN_BANK2_BYTES, &bi[nw]);
        else if (b == 3) {
            static _Thread_local bank_memo csm;
            uint32_t sz[BANK_SIZE_WORDS];
            bank_sizes(st, NVN_STAGE_COMPUTE, sz);
            rc = bank_sizes_bind(r, sz, &bi[nw], &csm);
        }
        else
            rc = nvn_vk_stop(r, "compute program %s reads driver constant bank c[%u]", m->key, b);
        if (rc != RL_OK)
            return rc;
        wr[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = sets[1],
                                         .dstBinding = DRIVER_BINDINGS * NVN_STAGE_COMPUTE + b,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .pBufferInfo = &bi[nw] };
        nw++;
    }
    for (uint32_t b = 0; b < USER_BINDINGS; b++) {
        if (!(m->user & (1u << b)))
            continue;
        if (b >= NVN_UBO_SLOTS)
            return nvn_vk_stop(r, "compute program %s reads constant bank c[%u]", m->key, b + 3);
        uint64_t addr = st->ubo[NVN_STAGE_COMPUTE][b].addr, size = st->ubo[NVN_STAGE_COMPUTE][b].size;
        if ((rc = nvn_ubo_bind(r, NVN_STAGE_COMPUTE, b, addr, size, m->key, &bi[nw])) != RL_OK)
            return rc;
        wr[nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = sets[0],
                                         .dstBinding = USER_BINDINGS * NVN_STAGE_COMPUTE + b,
                                         .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .pBufferInfo = &bi[nw] };
        nw++;
    }
    if (g.flushes != flushes)
        return RL_OK;
    sets_made += 2;
    set_writes += nw;
    if (nw)
        VK(vkUpdateDescriptorSets)(g.dev, nw, wr, 0, NULL);
    return RL_OK;
}

bool nvn_compute_table(const nvn_gfx *st, const uint32_t groups[3], uint32_t nubo, uint32_t nssbo,
                       nvn_compute_handles h, uint32_t end, uint8_t c0[NVN_BANK2_BYTES], uint32_t *img_lo,
                       uint32_t *table_end)
{
    memset(c0, 0, NVN_BANK2_BYTES);
    memcpy(c0 + NVN_C0_GROUPS, groups, 12);
    if (nubo > NVN_UBO_SLOTS || nssbo > NVN_STORAGE_SLOTS || h.textures > NVN_IMAGE_SLOTS ||
        h.images > NVN_IMAGE_SLOTS || h.separate_textures > NVN_SEPARATE_SLOTS || h.separate_samplers > NVN_SEPARATE_SLOTS)
        return false;
    uint32_t at = 0x10, buffers = 16 * (nubo + nssbo);
    uint32_t handles = 8 * (h.textures + h.separate_textures + h.separate_samplers + h.images);
    if (at + buffers + handles > end || end - at - buffers - handles > NVN_PUSH_BYTES || end > NVN_BANK2_BYTES ||
        (end > at + buffers + handles && st->push_used[NVN_STAGE_COMPUTE] & ~1u))
        return false;
    uint32_t pushed = end - at - buffers - handles;
    memcpy(c0 + at, st->push[NVN_STAGE_COMPUTE][0], pushed);
    at += pushed;
    for (uint32_t i = 0; i < nubo; i++, at += 16) {
        uint32_t size = (uint32_t)st->ubo[NVN_STAGE_COMPUTE][i].size;
        memcpy(c0 + at, &st->ubo[NVN_STAGE_COMPUTE][i].addr, 8);
        memcpy(c0 + at + 8, &size, 4);
    }
    for (uint32_t i = 0; i < nssbo; i++, at += 16) {
        uint32_t size = (uint32_t)st->storage[i].size;
        memcpy(c0 + at, &st->storage[i].addr, 8);
        memcpy(c0 + at + 8, &size, 4);
    }
    const uint8_t *bank = st->bank2[NVN_STAGE_COMPUTE];
    for (uint32_t i = 0; i < h.textures; i++, at += 8)
        memcpy(c0 + at, bank + NVN_BANK2_TEXTURES + 8 * i, 4);
    memcpy(c0 + at, bank + NVN_BANK2_SEPARATE_TEXTURES, 8 * h.separate_textures);
    at += 8 * h.separate_textures;
    memcpy(c0 + at, bank + NVN_BANK2_SEPARATE_SAMPLERS, 8 * h.separate_samplers);
    at += 8 * h.separate_samplers;
    *img_lo = at;
    for (uint32_t i = 0; i < h.images; i++, at += 8)
        memcpy(c0 + at, &st->image[NVN_STAGE_COMPUTE][i], 4);
    *table_end = at;
    return true;
}

/**
 * The Switch 1 driver (Pokémon Scarlet's nnSdk; addresses are image offsets) records a compute command as a token
 * (nvnCommandBufferDispatchCompute 0x4cb7a0: token 0xe {x, y, z}; BindStorageBuffer 0x4c4080, BindUniformBuffer
 * 0x4c3920, BindTexture 0x4c48a0, BindImage 0x4c62e0 and BindProgram 0x4c3280 take tokens 0xd, 0xc, 8, 0xb and 7 for
 * the compute stage) and fills the dispatch when the queue runs the token (0x4b4120). It keeps an image of c[0] in its
 * compute state at +0x880, NVN_V1_C0_BYTES long, cleared when the state is reset (0x4cb560):
 *   0x100 + 4 i  nvnCommandBufferSetProgramSubroutines' values for the compute stage (0x4e0778), uploaded only once
 *                a subroutine was set (+0xce0)
 *   0x200        the group counts x, y and z (0x4cc5a8; an indirect dispatch copies its three words there, 0x4cc778)
 *   0x210 + 16 k uniform buffer slot k: GPU address, u32 size (0x4cbbe0; slots 0 to 4 are also hardware banks c[3] to
 *                c[7], 0x4cbc10)
 *   0x310 + 16 k storage buffer slot k: GPU address, u32 size (0x4cbd00)
 *   0x420        a GPU address of the driver's own (0x4cb5a8), which no compute program of the game reads
 * and uploads bytes 0x200 to 0x430 (0x100 to 0x430 after a subroutine) into the dispatch's memory, whose start it
 * binds as c[0] (0x4cc4c0). Everything else of the table is 0.
 */
void nvn_compute_table_v1(const nvn_gfx *st, const uint32_t groups[3], uint8_t c0[NVN_BANK2_BYTES])
{
    memset(c0, 0, NVN_BANK2_BYTES);
    memcpy(c0 + NVN_V1_C0_GROUPS, groups, 12);
    for (uint32_t k = 0; k < NVN_UBO_SLOTS; k++) {
        uint32_t size = (uint32_t)st->ubo[NVN_STAGE_COMPUTE][k].size;
        memcpy(c0 + NVN_V1_C0_UNIFORM + 16 * k, &st->ubo[NVN_STAGE_COMPUTE][k].addr, 8);
        memcpy(c0 + NVN_V1_C0_UNIFORM + 16 * k + 8, &size, 4);
    }
    for (uint32_t k = 0; k < NVN_STORAGE_SLOTS; k++) {
        uint32_t size = (uint32_t)st->storage[k].size;
        memcpy(c0 + NVN_V1_C0_STORAGE + 16 * k, &st->storage[k].addr, 8);
        memcpy(c0 + NVN_V1_C0_STORAGE + 16 * k + 8, &size, 4);
    }
}

/**
 * The Switch 1 driver's c[2] of a compute dispatch (0x4cbd40, bound as hardware bank 2): words 0 to 7 hold 0 to 7
 * (its constants at 0xaa55e0 and 0xaa40f0), then the texture handles from NVN_BANK2_TEXTURES (BindTexture's slots),
 * the NVN_V1_COMPUTE_IMAGES image handles from NVN_BANK2_IMAGES (BindImage's slots), and the separate texture and
 * sampler handles at NVN_BANK2_SEPARATE_TEXTURES and NVN_BANK2_SEPARATE_SAMPLERS, 8 bytes each.
 */
void nvn_compute_bank2_v1(const nvn_gfx *st, uint8_t bank2[NVN_BANK2_BYTES])
{
    memcpy(bank2, st->bank2[NVN_STAGE_COMPUTE], NVN_BANK2_BYTES);
    for (uint32_t i = 0; i < 8; i++)
        memcpy(bank2 + 4 * i, &i, 4);
    for (uint32_t k = 0; k < NVN_V1_COMPUTE_IMAGES; k++) {
        uint64_t h = st->image[NVN_STAGE_COMPUTE][k];
        memcpy(bank2 + NVN_BANK2_IMAGES + 8 * k, &h, 8);
    }
}

/**
 * @brief The Switch 1 slots a dispatch of m reads: uniform buffers through the hardware banks (c[3] to c[7]) or
 * through c[0] addresses, storage buffers through c[0]; *nubo and *nssbo are one past the highest of each.
 */
static void nvn_v1_compute_slots(const module *m, uint32_t *nubo, uint32_t *nssbo)
{
    *nubo = *nssbo = 0;
    for (uint32_t b = 0; b < NVN_V1_HW_UNIFORMS; b++)
        if (m->user & 1u << b)
            *nubo = b + 1;
    for (uint32_t j = 0; j < m->ncbase; j++) {
        uint32_t off = m->cbase[j];
        if (off >= NVN_V1_C0_UNIFORM && off < NVN_V1_C0_UNIFORM + 16 * NVN_UBO_SLOTS && off % 16 == 0 &&
            (off - NVN_V1_C0_UNIFORM) / 16 + 1 > *nubo)
            *nubo = (off - NVN_V1_C0_UNIFORM) / 16 + 1;
        if (off >= NVN_V1_C0_STORAGE && off < NVN_V1_C0_STORAGE + 16 * NVN_STORAGE_SLOTS && off % 16 == 0 &&
            (off - NVN_V1_C0_STORAGE) / 16 + 1 > *nssbo)
            *nssbo = (off - NVN_V1_C0_STORAGE) / 16 + 1;
    }
}

nvn_control_layout nvn_control_layout_of(const uint8_t *header)
{
    /* Switch 1 (Scarlet sdk 0x4b1d90 and 0x4b21d0, every section version alike): the workgroup size at +0x748, the
     * shared bytes at +0x754. Switch 2: +0x58 and +0x64. */
    if (rl_ld32(header, 4) == NVN_CONTROL_V1_FORMAT)
        return (nvn_control_layout){ 1, 0x748, 0x754, 0x768 };
    return (nvn_control_layout){ 2, 0x58, NVN_CONTROL_SHARED_BYTES, 0xbc };
}

/**
 * @brief nvnCommandBufferDispatchCompute: the bound compute program's bank
 * c[0] is the driver's per-dispatch table as the compiled code reads it:
 * word 0 is 0 and the next three hold the dispatch's group counts x, y and z
 * (NVN_C0_GROUPS; the only per-dispatch values in the driver's dispatch
 * record; the compute programs that read c[0][0..0xc] as a CUDA kernel's
 * block size also read its stack and parameter words, which NVN never
 * fills); from 0x10 come the constants
 * the game pushed (nvnCommandBufferPushComputeConstants, slot 0), then the program's uniform
 * buffers and its storage buffers, 16 bytes each ({GPU address, u32 size}),
 * then its texture handles and its image handles, 8 bytes each; the counts
 * are bytes 0xb1, 0xb2, 0xb3 and 0xb6 of the program's control section and
 * the table ends at its 16-bit word at 0xba (a program with 9 uniform buffers, 8 storage buffers and 6
 * handles ends at 0x150, past a byte), so the pushed constants fill what lies
 * before the buffers: a program with 2 uniform and 5 storage buffers and one
 * handle that ends at 0xf8 has 0x70 bytes of them at 0x10, its buffers at
 * 0x80 and its handle at 0xf0 (the offsets its translation reads them at).
 * The workgroup size comes from the control section (0x58, 0x5c, 0x60).
 */
/** @brief The GPU trace buffer and its set, made at the first traced dispatch. */
static bool trace_buffer(void)
{
    if (d.tset)
        return true;
    if (!nvn_vk_staging_new(&d.tbuf, TRACE_BUF_BYTES))
        return false;
    memset(d.tbuf.map, 0, TRACE_BUF_BYTES);
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                      .maxSets = 1,
                                      .poolSizeCount = 1,
                                      .pPoolSizes = &ps };
    if (VK(vkCreateDescriptorPool)(g.dev, &pi, NULL, &d.tpool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = d.tpool,
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &d.tset_layout };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &d.tset) != VK_SUCCESS)
        return false;
    VkDescriptorBufferInfo bi = { d.tbuf.buf, 0, TRACE_BUF_BYTES };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = d.tset,
                                .dstBinding = NVN_TRACE_BINDING,
                                .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wr, 0, NULL);
    return true;
}

/** @brief Counts a draw or dispatch: the command index the GPU trace and RELIFT_NVN_TRACE give it in its present. */
static void count_command(void)
{
    if (d.cmd_present != g.presents) {
        d.cmd_present = g.presents;
        d.cmd_index = 0;
    } else {
        d.cmd_index++;
    }
}

/**
 * @brief Which hits a GPU trace report shows: at most RELIFT_NVN_GPU_TRACE_LINES of them (default 64), those whose
 * instruction lies at RELIFT_NVN_GPU_TRACE_PCS=<from>-<to> (hex, inclusive; default every one), so a report can reach
 * past a long run of early instructions (a fragment program's handle loads) to the ones in question.
 */
void trace_window(uint32_t *lines, uint32_t *from, uint32_t *to)
{
    const char *l = getenv("RELIFT_NVN_GPU_TRACE_LINES"), *pcs = getenv("RELIFT_NVN_GPU_TRACE_PCS");
    *lines = l && *l ? (uint32_t)strtoul(l, NULL, 0) : 64u;
    *from = 0;
    *to = UINT32_MAX;
    if (pcs && *pcs) {
        char *end = NULL;
        *from = (uint32_t)strtoul(pcs, &end, 16);
        *to = end && *end == '-' ? (uint32_t)strtoul(end + 1, NULL, 16) : *from;
    }
}

/** @brief RELIFT_NVN_GPU_TRACE=ids: only the per-present texture id lines, no per-draw report. */
static bool trace_ids_only(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("RELIFT_NVN_GPU_TRACE");
        on = v && !strcmp(v, "ids");
    }
    return on > 0;
}

/** @brief The texture ids the handle condition saw: in the present being traced and in the whole run. */
static struct {
    uint32_t present[TRACE_IDS_WORDS], run[TRACE_IDS_WORDS], fresh[TRACE_IDS_WORDS];
    uint64_t at;
    bool any;
} tid;

static uint32_t bits_of(const uint32_t *w)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < TRACE_IDS_WORDS; i++)
        n += (uint32_t)__builtin_popcount(w[i]);
    return n;
}

/**
 * @brief Logs the traced present's texture ids (`gpu-trace handle ids`): how many the programs read through register
 * handles, how many of them no earlier present read, the device memory of their host images and the part of it that
 * is ASTC decoded on the CPU (with its guest bytes, the decode's input), and the ids read in the run so far.
 */
static void trace_ids_log(void)
{
    uint64_t mem = 0, astc_mem = 0, astc_guest = 0;
    uint32_t astc = 0, none = 0;
    for (uint32_t i = 0; i < TRACE_IDS_WORDS; i++)
        for (uint32_t w = tid.fresh[i]; w; w &= w - 1) {
            const vimg *v = nvn_texset_slot_image(32u * i + (uint32_t)__builtin_ctz(w));
            if (!v) {
                none++;
                continue;
            }
            mem += v->memory_size;
            if (v->decoded) {
                astc++;
                astc_mem += v->memory_size;
                astc_guest += v->d.size;
            }
        }
    rl_log(RL_LOG_INFO, "gpu-trace",
           "handle ids present %llu: %u read, %u first read in the run (%.1f MiB device; %u ASTC decoded, %.1f MiB "
           "guest, %.1f MiB device; %u with no image in their slot), %u read in the run",
           (unsigned long long)tid.at, bits_of(tid.present), bits_of(tid.fresh), (double)mem / 1048576.0, astc,
           (double)astc_guest / 1048576.0, (double)astc_mem / 1048576.0, none, bits_of(tid.run));
    memset(tid.present, 0, sizeof tid.present);
    memset(tid.fresh, 0, sizeof tid.fresh);
}

/**
 * @brief After a traced draw or dispatch: takes the texture id bitmap the handle condition set into the present's and
 * the run's sets, and clears it. A new present first logs the previous one's line.
 */
static void trace_ids_take(void)
{
    if (tid.any && tid.at != g.presents) {
        trace_ids_log();
        tid.any = false;
    }
    tid.at = g.presents;
    if (rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
        return;
    uint32_t *b = (uint32_t *)(void *)d.tbuf.map + TRACE_IDS_AT;
    for (uint32_t i = 0; i < TRACE_IDS_WORDS; i++) {
        uint32_t w = b[i];
        if (!w)
            continue;
        b[i] = 0;
        tid.any = true;
        tid.present[i] |= w;
        tid.fresh[i] |= w & ~tid.run[i];
        tid.run[i] |= w;
    }
    rl_vkdev_read_end();
}

/** @brief A word name for a trace source or destination: R<n>, UR<n> or c<bank>[0x<offset>]. */
static void trace_name(uint32_t id, char *s, size_t n)
{
    if (id & 0x80000000u)
        snprintf(s, n, "c%u[0x%x]", (id >> 16) & 0x7fffu, id & 0xffffu);
    else if (id == 0x200u)
        snprintf(s, n, "miss address low");
    else if (id == 0x201u)
        snprintf(s, n, "high");
    else if (id == 0x202u)
        snprintf(s, n, "handle");
    else if (id >= 0x100u)
        snprintf(s, n, "UR%u", id - 0x100u);
    else
        snprintf(s, n, "R%u", id);
}

/** @brief Decode the original Maxwell word, not the common trap used to report it. */
static const char *shader_fault_name(uint32_t lo, uint32_t hi)
{
    if (hi >> 20 == 0xe3a) {
        static const char *const modes[] = {
            "BPT.DRAIN_ILLEGAL", "BPT.CAL without debugger", "BPT.PAUSE without debugger", "BPT.TRAP",
            "BPT.INT without debugger", "BPT.DRAIN", "illegal BPT mode 6", "illegal BPT mode 7",
        };
        return modes[(lo >> 6) & 7];
    }
    if (hi >> 20 == 0xe39)
        return lo & 0x20 ? "privileged IDE" : "privileged IDE.EN";
    if (hi >> 19 == 0x1dd4)
        return lo & 0x80000000u ? "privileged STP.WAIT" : "privileged STP";
    if (hi >> 20 == 0xe36)
        return "RTT without trap context";
    return "illegal instruction";
}

/**
 * @brief Names the draw or dispatch being recorded, for a fault report: its kind, then the present and command index
 * that count_command gave it when it was counted (an indirect draw is not).
 */
static void command_name(char out[COMMAND_NAME], const char *kind, bool counted)
{
    if (counted)
        snprintf(out, COMMAND_NAME, "%s, present %llu command %llu", kind, (unsigned long long)d.cmd_present,
                 (unsigned long long)d.cmd_index);
    else
        snprintf(out, COMMAND_NAME, "%s", kind);
}

/**
 * @brief Check the mandatory shader fault header before any optional trace reporting; a fault's stop names what, the
 * draw or dispatch (command_name).
 */
static int shader_report(replay *r, const module *m, uint32_t stage, const char *what)
{
    uint32_t base = stage * TRACE_STAGE_WORDS, fault[4];
    if (m->trace_words >= base + 5u) {
        if (!nvn_vk_read_bytes(fault, d.tbuf.map + 4ull * (base + 1u), sizeof fault))
            return nvn_vk_stop(r, "cannot read shader fault status for program %s", m->key);
        if (fault[0])
            return nvn_vk_stop(r, "Maxwell %s at pc 0x%x (word 0x%08x%08x) in program %s stage %u (%s)",
                               shader_fault_name(fault[2], fault[3]), fault[1], fault[3], fault[2], m->key, stage,
                               what);
    }
    if (d.trace_on && m->trace_words > FAULT_WORDS(stage))
        trace_report(r, m->key, stage, m->trace_words);
    return RL_OK;
}

/**
 * @brief Whether the stages first to first + n - 1 (mods[i] has stage first + i) use the GPU trace buffer, and how.
 * Without RELIFT_NVN_GPU_TRACE every translation there records only its fault header (a trace-mode one stops the draw
 * first), which a program writes only when an invocation faults: such work needs neither a clear before it nor a wait
 * after it. In trace mode every traced draw and dispatch is cleared before and reported after, as before.
 */
static trace_use trace_use_of(module *const *mods, uint32_t first, uint32_t n)
{
    bool traced = false;
    for (uint32_t i = 0; i < n; i++)
        traced |= mods[i] && mods[i]->trace_words;
    if (!traced)
        return TRACE_NONE;
    if (d.trace_on)
        return TRACE_SYNC;
    for (uint32_t i = 0; i < n; i++)
        if (mods[i] && mods[i]->trace_words && mods[i]->trace_words != FAULT_WORDS(first + i))
            return TRACE_SYNC;
    return TRACE_FAULTS;
}

/** @brief Programs a stage's pending fault headers name at most; one more waits for the device first. */
#define FAULT_KEYS 16u

/**
 * @brief Fault-checked work not yet known clean: for each stage, the programs whose draws or dispatches may have
 * written its fault header (in the order first drawn), the first such command of each (command_name) and the newest
 * batch each was recorded in (nvn_vk_fence_seq); and the present the last check was made in. The header is cleared only when the trace buffer is made, so a set flag
 * stays set until it is read, and an entry is dropped once its batch finished with the flag still clear.
 */
static struct {
    struct {
        const char *key;
        uint64_t seq;
        char what[COMMAND_NAME];
    } at[NVN_STAGES][FAULT_KEYS];
    uint32_t n[NVN_STAGES];
    uint64_t present;
} pending_faults;

/**
 * @brief A stage's fault flag is set: waits for every batch (so each writer finished and the first one's pc and word
 * are visible), then stops with the fault as shader_report does, naming every program that may have made it and, in
 * the same order, the first command of each since it was last known clean.
 */
static int faults_report(replay *r, uint32_t stage)
{
    if (!nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed fault-checked work (%s)", last_text());
    uint32_t fault[4];
    if (!nvn_vk_read_bytes(fault, d.tbuf.map + 4ull * (stage * TRACE_STAGE_WORDS + 1u), sizeof fault))
        return nvn_vk_stop(r, "cannot read shader fault status for program %s", pending_faults.at[stage][0].key);
    char keys[FAULT_KEYS * 72], whats[FAULT_KEYS * (COMMAND_NAME + 12u)];
    size_t at = 0, wat = 0;
    for (uint32_t i = 0; i < pending_faults.n[stage] && at < sizeof keys; i++)
        at += (size_t)snprintf(keys + at, sizeof keys - at, "%s%s", i ? " or " : "", pending_faults.at[stage][i].key);
    for (uint32_t i = 0; i < pending_faults.n[stage] && wat < sizeof whats; i++)
        wat += (size_t)snprintf(whats + wat, sizeof whats - wat, "%s%s or later", i ? "; " : "",
                                pending_faults.at[stage][i].what);
    return nvn_vk_stop(r, "Maxwell %s at pc 0x%x (word 0x%08x%08x) in program %s stage %u (%s)",
                       shader_fault_name(fault[2], fault[3]), fault[1], fault[3], fault[2], keys, stage, whats);
}

/**
 * @brief Reads the fault flag of each stage with pending work (one word, no wait): a set one stops (faults_report);
 * otherwise the entries whose batch had finished before the read are clean and dropped.
 */
static int faults_check(replay *r)
{
    uint64_t finished = nvn_vk_finished();
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        if (!pending_faults.n[s])
            continue;
        uint32_t flag;
        if (!nvn_vk_read_bytes(&flag, d.tbuf.map + 4ull * (s * TRACE_STAGE_WORDS + 1u), sizeof flag))
            return nvn_vk_stop(r, "cannot read shader fault status for program %s", pending_faults.at[s][0].key);
        if (flag)
            return faults_report(r, s);
        uint32_t kept = 0;
        for (uint32_t i = 0; i < pending_faults.n[s]; i++)
            if (pending_faults.at[s][i].seq > finished)
                pending_faults.at[s][kept++] = pending_faults.at[s][i];
        pending_faults.n[s] = kept;
    }
    return RL_OK;
}

/**
 * @brief After recording a fault-checked draw or dispatch (stages as for trace_use_of): notes its programs against the
 * batch it is in, and what (command_name) as the first command of a program not pending yet; then checks the pending
 * flags. A stage with FAULT_KEYS programs pending waits for the device once.
 */
static int faults_note(replay *r, module *const *mods, uint32_t first, uint32_t n, const char *what)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = first + i;
        if (!mods[i] || !mods[i]->trace_words)
            continue;
        uint32_t k = 0;
        while (k < pending_faults.n[s] && strcmp(pending_faults.at[s][k].key, mods[i]->key))
            k++;
        if (k == FAULT_KEYS) {
            int rc;
            if (!nvn_vk_flush(r))
                return nvn_vk_stop(r, "the host device failed fault-checked work (%s)", last_text());
            if ((rc = faults_check(r)) != RL_OK)
                return rc;
            if ((k = pending_faults.n[s]) == FAULT_KEYS)
                return nvn_vk_stop(r, "fault-checked work of stage %u did not finish after a wait", s);
        }
        if (k == pending_faults.n[s]) {
            pending_faults.at[s][k].key = mods[i]->key;
            snprintf(pending_faults.at[s][k].what, sizeof pending_faults.at[s][k].what, "%s", what);
            pending_faults.n[s]++;
        }
        pending_faults.at[s][k].seq = nvn_vk_fence_seq();
    }
    return faults_check(r);
}

/** @brief At the first draw or dispatch of a present: checks the fault-checked work still pending (faults_check). */
static int faults_check_present(replay *r)
{
    if (nvn_vk_range_worker() || pending_faults.present == g.presents)
        return RL_OK;
    pending_faults.present = g.presents;
    return faults_check(r);
}

/**
 * @brief Logs what a traced dispatch of program key found: each instruction with hits, in program order, with the
 * first hit's value, sources and invocation, and which hit came first in time (the lowest sequence number).
 */
static void trace_report(const replay *r, const char *key, uint32_t stage, uint32_t words)
{
    trace_ids_take();
    if (trace_ids_only())
        return;
    if (words < stage * TRACE_STAGE_WORDS + 32u)
        return;
    words -= stage * TRACE_STAGE_WORDS;
    if (words > TRACE_STAGE_WORDS)
        words = TRACE_STAGE_WORDS;
    uint32_t *t = nvn_vk_snapshot(d.tbuf.map + 4ull * stage * TRACE_STAGE_WORDS, 4ull * words);
    if (!t)
        return;
    uint32_t slots = (words - 16u) / 16u - 1u, shown = 0, first = UINT32_MAX, first_seq = UINT32_MAX;
    for (uint32_t k = 0; k < slots; k++) {
        const uint32_t *s = t + 16 + 16 * k;
        if (s[0] && s[1] < first_seq) {
            first_seq = s[1];
            first = k;
        }
    }
    if (first == UINT32_MAX) {
        free(t);
        rl_log(RL_LOG_INFO, "gpu-trace", "present %llu command %llu program %.8s: no hits",
               (unsigned long long)d.cmd_present, (unsigned long long)d.cmd_index, key);
        return;
    }
    static bool dumped;
    if (!dumped) {
        dumped = true;
        char why[96];
        snprintf(why, sizeof why, "first traced dispatch with hits (program %.8s)", key);
        nvn_trace_ring_dump(why, 0);
        for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
            uint64_t addr = r->st->ubo[NVN_STAGE_COMPUTE][b].addr, size = r->st->ubo[NVN_STAGE_COMPUTE][b].size;
            if (!addr)
                continue;
            uint32_t w[4] = { 0 };
            if (nvn_gpu_mapped(addr, 16))
                memcpy(w, nvn_rd("gpu trace uniform log", r->mem, nvn_gpu_guest(addr), 16), 16);
            char where[512];
            nvn_gpu_describe(addr, where, sizeof where);
            rl_log(RL_LOG_INFO, "gpu-trace", "  compute uniform slot %u (c[%u]): gpu 0x%llx guest 0x%llx size %llu: %08x %08x %08x %08x; %s",
                   b, b + 3, (unsigned long long)addr, (unsigned long long)nvn_gpu_guest(addr), (unsigned long long)size,
                   w[0], w[1], w[2], w[3], where);
        }
    }
    uint32_t lines, from, to;
    trace_window(&lines, &from, &to);
    for (uint32_t k = 0; k < slots && shown < lines; k++) {
        const uint32_t *s = t + 16 + 16 * k;
        if (!s[0] || s[2] < from || s[2] > to)
            continue;
        char line[512], name[32];
        float f;
        memcpy(&f, &s[4], 4);
        trace_name(s[3], name, sizeof name);
        int at = snprintf(line, sizeof line, "pc 0x%04x %s = 0x%08x (%g), %u hits, seq %u, invocation (%u, %u, %u):",
                          s[2], name, s[4], (double)f, s[0], s[1], s[5], s[6], s[7]);
        for (uint32_t j = 0; j < 4 && at > 0 && (size_t)at < sizeof line; j++) {
            if (s[8 + 2 * j] == UINT32_MAX)
                continue;
            float v;
            memcpy(&v, &s[9 + 2 * j], 4);
            trace_name(s[8 + 2 * j], name, sizeof name);
            at += snprintf(line + at, sizeof line - (size_t)at, " %s=0x%08x (%g)", name, s[9 + 2 * j], (double)v);
        }
        rl_log(RL_LOG_INFO, "gpu-trace", "present %llu command %llu program %.8s %s%s",
               (unsigned long long)d.cmd_present, (unsigned long long)d.cmd_index, key, line,
               k == first ? " [first in time]" : "");
        if (s[3] == 0x202u) {
            /* A texture or surface read through a handle from a register: the handle and what it names. */
            rl_log(RL_LOG_INFO, "gpu-trace", "present %llu command %llu program %.8s image read at pc 0x%04x: handle 0x%08x, "
                   "texture id %u, sampler id %u, %u reads",
                   (unsigned long long)d.cmd_present, (unsigned long long)d.cmd_index, key, s[2], s[4], s[4] & 0xfffffu,
                   s[4] >> 20, s[0]);
            nvn_trace_image_read(key, s[2], s[4], s[0]);
        }
        shown++;
    }
    free(t);
}

const char *nvn_draw_last(void) { return last_text(); }

static void note_last(const char *kind, module *const *mods, uint32_t n)
{
    const char *keys[NVN_STAGES] = { NULL };
    for (uint32_t s = 0; s < n && s < NVN_STAGES; s++)
        keys[s] = mods[s] ? mods[s]->key : NULL;
    nvn_draw_note(kind, keys, n);
    for (uint32_t s = 0; s < n; s++)
        if (mods[s] && !nvn_spec_guard((nvn_effect){ .kind = NVN_PROGRAM_RAN, .program = mods[s]->key }))
            rl_frame_program_ran(mods[s]->key);
}

void nvn_draw_note(const char *kind, const char *const *keys, uint32_t n)
{
    nvn_draw_note_state *note = nvn_vk_draw_note();
    note->kind = kind;
    note->n = n < NVN_STAGES ? n : NVN_STAGES;
    note->mesh = false;
    for (uint32_t s = 0; s < note->n; s++) {
        if (keys[s])
            strncpy(note->key[s], keys[s], 8);
        note->key[s][keys[s] ? 8 : 0] = 0;
    }
}

/** @brief The text of the last note (the kind, the program keys, a mesh draw's task and mesh constants), made now. */
static const char *last_text(void)
{
    const nvn_draw_note_state *note = nvn_vk_draw_note();
    d.note_formats++;
    if (!note->kind) {
        d.last[0] = 0;
        return d.last;
    }
    int at = snprintf(d.last, sizeof d.last, "%s", note->kind);
    for (uint32_t s = 0; s < note->n && at > 0 && (size_t)at < sizeof d.last; s++)
        if (note->key[s][0])
            at += snprintf(d.last + at, sizeof d.last - (size_t)at, " %.8s", note->key[s]);
    for (uint32_t s = NVN_STAGES; note->mesh && s-- > NVN_STAGE_TASK && at > 0 && (size_t)at < sizeof d.last;) {
        const __typeof__(note->c1[0]) *c = &note->c1[s];
        at += snprintf(d.last + at, sizeof d.last - (size_t)at, "; %s c1 0x%llx+0x%x: %08x %08x %08x %08x",
                       s == NVN_STAGE_TASK ? "task" : "mesh", (unsigned long long)c->addr, c->size, c->w[0], c->w[1],
                       c->w[2], c->w[3]);
        for (uint32_t j = 0; j < 4 && at > 0 && (size_t)at < sizeof d.last; j++)
            at += snprintf(d.last + at, sizeof d.last - (size_t)at, "; slot %u 0x%llx+0x%llx", j,
                           (unsigned long long)c->slot[j].addr, (unsigned long long)c->slot[j].size);
    }
    return d.last;
}

uint64_t nvn_draw_note_formats(void) { return d.note_formats; }

bool nvn_compute_shared_words(const uint8_t *mem, uint64_t ctl, uint32_t at, uint32_t limit, uint32_t *words)
{
    uint32_t bytes = rl_ld32(mem, ctl + at);
    if (bytes > limit)
        return false;
    *words = bytes ? (bytes + 3u) / 4u : 1u;
    return true;
}

/**
 * @brief The memory report's bindings of a compute dispatch: every compute base in c[0] (the table the program reads
 * its buffers through) bound from its address to its pool's end, then the dispatch's storage and uniform buffers
 * that no base already names.
 */
static void memrep_compute(const nvn_gfx *st, const module *m, const uint8_t *c0, uint32_t nubo, uint32_t nssbo)
{
    uint32_t use = memrep_use(m);
    rl_gpumem_command();
    for (uint32_t j = 0; j < m->ncbase; j++)
        nvn_memrep_bind(rl_ld64(c0, m->cbase[j]), UINT64_MAX, use);
    for (uint32_t i = 0; i < nssbo; i++) {
        bool named = false;
        for (uint32_t j = 0; j < m->ncbase; j++)
            named = named || rl_ld64(c0, m->cbase[j]) == st->storage[i].addr;
        if (st->storage[i].addr && !named)
            nvn_memrep_bind(st->storage[i].addr, (uint32_t)st->storage[i].size, use);
    }
    for (uint32_t i = 0; i < nubo; i++)
        if (st->ubo[NVN_STAGE_COMPUTE][i].addr)
            nvn_memrep_bind(st->ubo[NVN_STAGE_COMPUTE][i].addr, st->ubo[NVN_STAGE_COMPUTE][i].size, RL_GPUMEM_LOAD);
    memrep_anywhere(m);
}

/** @brief Hands the dispatch about to be recorded to the differential capture (nvn_diff.c) with its binding table. */
static void diff_begin(replay *r, const module *m, const uint32_t groups[3], VkBuffer ibuf, VkDeviceSize ioff,
                       const uint8_t *c0, uint32_t nubo, uint32_t nssbo, const VkSpecializationMapEntry *map,
                       const uint32_t *vals, uint32_t n, bool cuda)
{
    const nvn_gfx *st = r->st;
    nvn_diff_range rg[NVN_STORAGE_SLOTS + NVN_UBO_SLOTS + 32];
    uint32_t nr = 0;
    for (uint32_t i = 0; i < nssbo && i < NVN_STORAGE_SLOTS; i++)
        if (st->storage[i].addr && (uint32_t)st->storage[i].size)
            rg[nr++] = (nvn_diff_range){ st->storage[i].addr, (uint32_t)st->storage[i].size, 0, i, true };
    for (uint32_t i = 0; i < nubo && i < NVN_UBO_SLOTS; i++)
        if (st->ubo[NVN_STAGE_COMPUTE][i].addr && st->ubo[NVN_STAGE_COMPUTE][i].size)
            rg[nr++] = (nvn_diff_range){ st->ubo[NVN_STAGE_COMPUTE][i].addr, st->ubo[NVN_STAGE_COMPUTE][i].size, 1, i,
                                         false };
    for (uint32_t j = 0; j < m->ncbase && nr < sizeof rg / sizeof rg[0]; j++) {
        void *buf;
        uint64_t boff, gpu, bytes;
        if (compute_base_span(c0, m->cbase[j], &buf, &boff, &gpu, &bytes))
            rg[nr++] = (nvn_diff_range){ gpu, bytes, 2, m->cbase[j], m->stores_guest };
    }
    const nvn_consts *k = &st->consts[NVN_STAGE_COMPUTE];
    nvn_diff_dispatch dd = { .key = m->key,
                            .groups = { groups[0], groups[1], groups[2] },
                            .indirect = ibuf != NULL,
                            .ibuf = ibuf,
                            .ioff = ioff,
                            .c0 = c0,
                            .c0_bytes = NVN_BANK2_BYTES,
                            .c1_guest = cuda ? 0 : k->addr,
                            .c1_size = cuda ? 0 : k->size,
                            .spec_map = map,
                            .spec_vals = vals,
                            .nspec = n,
                            .push = !cuda && st->push_used[NVN_STAGE_COMPUTE] ? st->push[NVN_STAGE_COMPUTE][0] : NULL,
                            .range = rg,
                            .nrange = nr };
    fixed_push fp = { .written_pages = nvn_mirror_written_pages_address() };
    dd.fixed_push = &fp;
    dd.fixed_push_bytes = sizeof fp;
    nvn_diff_dispatch_begin(r, &dd);
}

/**
 * @brief RELIFT_NVN_POOL_USE: a dispatch's buffers as pool reads (its compute bases, storage and uniform buffers) and,
 * for a storing program, its bases and storage buffers as pool writes.
 */
/** @brief A storing program's compute bases and storage buffers ask for their pools' move (nvn_pool_stored). */
static void pool_store_dispatch(const nvn_gfx *st, const module *m, const uint8_t *c0, uint32_t nssbo)
{
    if (!m->stores_guest)
        return;
    for (uint32_t j = 0; j < m->ncbase; j++)
        nvn_pool_stored(rl_ld64(c0, m->cbase[j]));
    for (uint32_t i = 0; i < nssbo && i < NVN_STORAGE_SLOTS; i++)
        nvn_pool_stored(st->storage[i].addr);
}

static void pool_use_dispatch(const nvn_gfx *st, const module *m, const uint8_t *c0, uint32_t nubo, uint32_t nssbo)
{
    nvn_pool_use_wide(m->pools, m->global_store);
    nvn_span_wide(false, false, module_bindless(m));
    for (uint32_t j = 0; j < m->ncbase; j++) {
        void *buf;
        uint64_t boff, gpu, bytes;
        if (!compute_base_span(c0, m->cbase[j], &buf, &boff, &gpu, &bytes))
            continue;
        uint64_t base = rl_ld64(c0, m->cbase[j]);
        nvn_pool_use_read(base, bytes - (base - gpu));
        if (m->stores_guest)
            nvn_pool_use_write(base);
    }
    for (uint32_t i = 0; i < nssbo && i < NVN_STORAGE_SLOTS; i++) {
        nvn_pool_use_read(st->storage[i].addr, st->storage[i].size);
        if (m->stores_guest)
            nvn_pool_use_write(st->storage[i].addr);
    }
    for (uint32_t i = 0; i < nubo && i < NVN_UBO_SLOTS; i++)
        nvn_pool_use_read(st->ubo[NVN_STAGE_COMPUTE][i].addr, st->ubo[NVN_STAGE_COMPUTE][i].size);
}

/** @brief RELIFT_NVN_DISPATCH_LOG=<key prefix>: the program keys whose dispatches are logged (dispatch_log). */
static bool dispatch_log_wants(const char *key)
{
    static const char *want;
    static int got = 0;
    if (!__atomic_load_n(&got, __ATOMIC_ACQUIRE)) {
        want = getenv("RELIFT_NVN_DISPATCH_LOG");
        __atomic_store_n(&got, 1, __ATOMIC_RELEASE);
    }
    return want && *want && key && !strncmp(key, want, strlen(want));
}

/**
 * @brief One line per dispatch of a program RELIFT_NVN_DISPATCH_LOG names: its grid (or that it is indirect), its
 * workgroup, and each compute base it reads at c[0] with the pool that holds it (guest base, size, backend).
 */
static void dispatch_log(const module *m, const uint8_t *c0, const uint32_t grid[3], bool indirect, const uint32_t *wg)
{
    char line[2048];
    int len = snprintf(line, sizeof line, "dispatch %s present %llu: grid ", m->key, (unsigned long long)g.presents);
    if (indirect)
        len += snprintf(line + len, sizeof line - (size_t)len, "indirect");
    else
        len += snprintf(line + len, sizeof line - (size_t)len, "%u x %u x %u", grid[0], grid[1], grid[2]);
    len += snprintf(line + len, sizeof line - (size_t)len, ", workgroup %u x %u x %u", wg[0], wg[1], wg[2]);
    for (uint32_t j = 0; j < m->ncbase && len < (int)sizeof line - 160; j++) {
        uint64_t a = rl_ld64(c0, m->cbase[j]);
        char where[256];
        nvn_pool_name(a, where, sizeof where);
        len += snprintf(line + len, sizeof line - (size_t)len, "; c0+0x%x 0x%llx in %s", m->cbase[j],
                        (unsigned long long)a, a ? where : "none (null)");
    }
    rl_log(RL_LOG_INFO, "nvn", "%s", line);
}

/**
 * @brief Tells the pool span waits, once per compute module, when its only reach past its binds is affine stores from
 * its storage slots: every built-address store is a NVN_IFACE_STORE_AFFINE entry (no STORE_RANGE ones), each based
 * on the c[0] word of a storage slot (checked against the slot's bound address), and it reads no pool table nor
 * bindless handles. The waits then compute each dispatch's ranges as nvn_store_ranges does here.
 */
static void span_learn_affine(const module *m, const nvn_gfx *st, const uint8_t *c0, uint32_t storage_at,
                              uint32_t nssbo, const uint32_t block[3], bool v1)
{
    const char *why = NULL;
#define SPAN_NO(w)                                                                                                     \
    do {                                                                                                               \
        why = (w);                                                                                                     \
        goto out;                                                                                                      \
    } while (0)
    bool loads = false;
    for (uint32_t i = 0; i < m->nrecs; i++)
        loads |= m->recs[i].kind == NVN_IFACE_GLOBAL_MEMORY;
    if ((!m->global_store && !loads) || (m->global_store && !m->store_ranged))
        return;
    if (m->pools || module_bindless(m))
        SPAN_NO("pool table or bindless");
    if (!nvn_loads_ranged(m))
        SPAN_NO("built-address loads no record bounds");
    uint32_t slot[4], n = 0, nl = 0;
    nvn_iface_rec recs[20];
    nvn_span_load ld[NVN_SPAN_LOADS];
    for (uint32_t i = 0; i < m->nrecs; i++) {
        const nvn_iface_rec *r = &m->recs[i];
        if (r->kind == NVN_IFACE_STORE_RANGE)
            SPAN_NO("a store range record");
        if (r->kind == NVN_IFACE_LOAD_RANGE || (r->kind == NVN_IFACE_LOAD_AFFINE && !(r->bank >> 16))) {
            /* a load from the c[0] word of a bound slot: a v1 table's compute uniform buffer row, or a storage slot */
            uint32_t at = r->bank & 0xffffu;
            bool affine = r->kind == NVN_IFACE_LOAD_AFFINE;
            if (nl == NVN_SPAN_LOADS || at + 8 > NVN_BANK2_BYTES || (affine && i + 5 > m->nrecs))
                SPAN_NO("too many load ranges or a short load entry");
            nvn_span_load e = { .affine = affine, .lo = (int32_t)r->offset, .hi = (int32_t)r->spec };
            uint64_t bound, base;
            if (!affine && v1 && at >= NVN_V1_C0_UNIFORM && (at - NVN_V1_C0_UNIFORM) % 16u == 0 &&
                (at - NVN_V1_C0_UNIFORM) / 16u < NVN_UBO_SLOTS) {
                e.from = NVN_SPAN_LOAD_UBO;
                e.slot = (uint8_t)((at - NVN_V1_C0_UNIFORM) / 16u);
                bound = st->ubo[NVN_STAGE_COMPUTE][e.slot].addr;
            } else if (at >= storage_at && (at - storage_at) % 16u == 0 && (at - storage_at) / 16u < nssbo) {
                e.from = NVN_SPAN_LOAD_STORAGE;
                e.slot = (uint8_t)((at - storage_at) / 16u);
                bound = st->storage[e.slot].addr;
            } else {
                SPAN_NO("a load range not on a bound slot's address");
            }
            memcpy(&base, c0 + at, 8);
            if (base != bound)
                SPAN_NO("a load base word not the slot's bound address");
            if (affine) {
                for (uint32_t p = 1; p < 5; p++)
                    if (m->recs[i + p].kind != NVN_IFACE_LOAD_AFFINE || m->recs[i + p].bank != (at | p << 16))
                        SPAN_NO("a short load entry");
                memcpy(e.recs, r, sizeof e.recs);
            }
            ld[nl++] = e;
            continue;
        }
        if (r->kind != NVN_IFACE_STORE_AFFINE || r->bank >> 16)
            continue;
        uint32_t at = r->bank & 0xffffu;
        if (n == 4 || i + 5 > m->nrecs || at < storage_at || (at - storage_at) % 16u || (at - storage_at) / 16u >= nssbo ||
            at + 8 > NVN_BANK2_BYTES)
            SPAN_NO("an entry not on a storage slot");
        uint32_t k = (at - storage_at) / 16u;
        uint64_t base;
        memcpy(&base, c0 + at, 8);
        if (base != st->storage[k].addr)
            SPAN_NO("a base word not the slot's bound address");
        for (uint32_t p = 1; p < 5; p++)
            if (m->recs[i + p].kind != NVN_IFACE_STORE_AFFINE || m->recs[i + p].bank != (at | p << 16))
                SPAN_NO("a short entry");
        slot[n] = k;
        memcpy(&recs[5 * n], r, 5 * sizeof *r);
        n++;
    }
    if (n || nl)
        nvn_span_learn_affine(m->key, block, n, slot, recs, nl, ld);
    else
        why = "no affine entries";
out:
    if (nvn_why_on())
        rl_log(RL_LOG_INFO, "nvn", "span-learn %.16s: %s (%u load ranges)", m->key,
               why ? why : "stores are affine and loads ranged from bound slots", nl);
#undef SPAN_NO
}

/** @brief GPU breadcrumb for a dispatch: the program's key in vs, the groups in count, instances and first. */
static uint64_t crumb_dispatch(replay *r, const module *m, void *pipe, uint32_t x, uint32_t y, uint32_t z, uint64_t args)
{
    if (!nvn_crumb_on())
        return 0;
    nvn_draw_crumb c = { .pipe = (uintptr_t)pipe, .count = x, .instances = y, .first = z, .args = args };
    memcpy(c.vs, m->key, sizeof c.vs);
    return nvn_crumb_before(r, 'c', &c);
}

/** Resolve only the report dependencies of a storing dispatch. Store records
 * can be wider than the actual stores. A stale c[1] cannot exclude any report. */
static bool dispatch_reports(replay *r, const module *m, const uint8_t *c0, const uint32_t *dims,
                             uint32_t nssbo, uint32_t storage_at, nvn_store_probe *probe)
{
    if (!(m->global_store || m->stores_guest) || !nvn_counters_have_reports())
        return true;
    const nvn_gfx *st = r->st;
    if (m->global_store) {
        const nvn_consts *k = &st->consts[NVN_STAGE_COMPUTE];
        const uint8_t *c1 = store_c1(r, k);
        uint64_t lo[16], hi[16];
        uint32_t n = nvn_store_ranges(m, c0, NVN_BANK2_BYTES, c1, c1 ? k->size : 0, dims, lo, hi, 16);
        bool exact = m->store_word && m->store_ranged && !m->bound_store && !nssbo && !m->ncbase &&
                     dims && dims[0] && dims[1] && dims[2];
        if (exact && n == 1 && !(lo[0] % 4) && hi[0] - lo[0] == 4 && nvn_gpu_mapped(lo[0], 4)) {
            probe->definite = nvn_gpu_guest(lo[0]);
            if (probe->definite)
                return true;
        }
        if (n == UINT32_MAX) {
            /* A nonempty direct dispatch with one unconditional word store
             * can be reconciled after execution even if c[1] is still pending.
             * Other ranges are bounds only; don't assume all their bytes changed. */
            if (exact && !c1 && k->addr && c1_direct_on()) {
                const nvn_iface_rec *word = NULL;
                for (uint32_t j = 0; j < m->nrecs; j++) {
                    const nvn_iface_rec *a = &m->recs[j];
                    if (a->kind == NVN_IFACE_STORE_AFFINE || (word && a->kind == NVN_IFACE_STORE_RANGE)) {
                        word = NULL;
                        break;
                    }
                    if (a->kind == NVN_IFACE_STORE_RANGE)
                        word = a;
                }
                if (word && (word->bank >> 16 & 255u) == 1 && (word->bank & 65535u) + 8 <= NVN_BANK2_BYTES &&
                    (uint64_t)word->offset + 8 <= k->size && (uint64_t)word->offset + 8 <= UBO_BYTES &&
                    (int16_t)(word->spec >> 16) - (int16_t)word->spec == 6) {
                    /* First includes the three preceding bytes (nvn_store_ranges). */
                    uint64_t delta = rl_ld64(c0, word->bank & 65535u) + (int16_t)word->spec + 3;
                    if (nvn_counters_probe_prepare(probe, k->addr + word->offset, delta))
                        return true;
                }
            }
            return nvn_counters_store_range(r, 0, UINT64_MAX);
        }
        for (uint32_t i = 0; i < n; i++) {
            if (!nvn_gpu_mapped(lo[i], hi[i] - lo[i]))
                return nvn_counters_store_range(r, 0, UINT64_MAX);
            if (!nvn_counters_store_range(r, nvn_gpu_guest(lo[i]), hi[i] - lo[i]))
                return false;
        }
    }
    for (uint32_t i = 0; m->stores_guest && i < nssbo; i++)
        if (st->storage[i].size && !nvn_counters_store_range(r, nvn_gpu_guest(st->storage[i].addr), st->storage[i].size))
            return false;
    for (uint32_t j = 0; m->stores_guest && j < m->ncbase; j++) {
        uint32_t off = m->cbase[j];
        uint64_t gpu, bytes;
        if (off >= storage_at && off < storage_at + 16 * nssbo && (off - storage_at) % 16 == 0)
            continue;
        if (base_bytes(m, c0, NVN_BANK2_BYTES, off, &gpu, &bytes) &&
            !nvn_counters_store_range(r, nvn_gpu_guest(gpu), bytes))
            return false;
    }
    return true;
}

#ifdef RL_NVN_BEGIN_TEST
#include "nvn_begin_check.h"
static _Thread_local bool test_dispatch_begin_only;
#endif

static int dispatch_from_inner(replay *r, uint32_t x, uint32_t y, uint32_t z, VkBuffer ibuf, VkDeviceSize ioff)
{
#ifdef RL_NVN_BEGIN_TEST
    if (test_dispatch_begin_only)
        goto dispatch_begin;
#endif
    /* A direct dispatch with no invocations neither reads nor writes guest memory.
     * Indirect counts are not known here and must retain the normal ordering. */
    if (!ibuf && (!x || !y || !z))
        return RL_OK;
    nvn_lookups[6]++;
    cph_start();
    nvn_gfx *st = r->st;
    nvn_scene_capturing = false;
    memset(st->ubo_patched, 0, sizeof st->ubo_patched);
    count_command();
    int faults = faults_check_present(r);
    if (faults != RL_OK)
        return faults;
    if (!compute_layouts())
        return nvn_vk_stop(r, "cannot make the compute pipeline layout");
    if (!nvn_vk_range_worker() && nvn_trace_active)
        nvn_trace_begin(r, "dispatch");
    nvn_diff_dispatch_reset();
    uint64_t code = st->code[NVN_STAGE_COMPUTE], ctl = st->control[NVN_STAGE_COMPUTE];
    if (!code)
        return nvn_vk_stop(r, "dispatch without a compute program");
    if (!ctl)
        return nvn_vk_stop(r, "the compute program at 0x%llx has no GLSLC control section", (unsigned long long)code);
    module *m = module_of(r, code, NVN_STAGE_COMPUTE);
    if (!m)
        return NVN_PENDING();
    if (m->other_sets)
        return nvn_vk_stop(r, "compute program %s uses a guest memory set, which the layer does not bind yet", m->key);
    int sparse_rc = shader_residency(r, &m, 1);
    if (sparse_rc != RL_OK)
        return sparse_rc;
    note_last("dispatch", &m, 1);
    bool scene = nvn_scene_wants(m->key);
    {
        module *cm[NVN_STAGES] = { NULL };
        cm[NVN_STAGE_COMPUTE] = m;
        check_slots(st, cm, NVN_STAGE_COMPUTE, NVN_STAGE_COMPUTE);
    }
    bool traced = m->trace_words != 0;
    if (traced && NVN_OWNER("a GPU trace buffer"))
        return RL_PENDING;
    if (traced && ((!d.trace_on && m->trace_words != FAULT_WORDS(NVN_STAGE_COMPUTE)) ||
                           m->trace_words > TRACE_BUF_BYTES / 4u))
        return nvn_vk_stop(r, "compute program %s is a trace-mode translation of %u trace words: run with "
                           "RELIFT_NVN_GPU_TRACE=1 (programs up to %u words)", m->key, m->trace_words,
                           TRACE_BUF_BYTES / 4u);
    trace_use use = traced ? trace_use_of(&m, NVN_STAGE_COMPUTE, 1) : TRACE_NONE;
    if (traced && (!trace_buffer() || (use == TRACE_SYNC && !nvn_vk_flush(r))))
        return nvn_vk_stop(r, "cannot make or clear the GPU trace buffer");
    if (use == TRACE_SYNC)
        memset(d.tbuf.map, 0, 4u * m->trace_words);
    const nvn_control_layout cl = nvn_control_layout_of(nvn_rd("compute control header", r->mem, ctl, 8));
    const uint8_t *ctlw = nvn_rd("compute control", r->mem, ctl, cl.bytes);
    uint8_t c0[NVN_BANK2_BYTES];
    uint32_t nubo, nssbo, img_lo = 0, at = 0, groups_at, storage_at;
    nvn_compute_handles handles = { 0 };
    if (cl.gen == 1) {
        /* The Switch 1 driver fills every slot; the dispatch reads the ones the program reaches. */
        nvn_compute_table_v1(st, (uint32_t[3]){ x, y, z }, c0);
        nvn_v1_compute_slots(m, &nubo, &nssbo);
        groups_at = NVN_V1_C0_GROUPS;
        storage_at = NVN_V1_C0_STORAGE;
    } else {
        nubo = ctlw[0xb1];
        nssbo = ctlw[0xb2];
        handles = (nvn_compute_handles){ ctlw[0xb3], ctlw[0xb4], ctlw[0xb5], ctlw[0xb6] };
        uint32_t end = ctlw[0xba] | ctlw[0xbb] << 8;
        if (!nvn_compute_table(st, (uint32_t[3]){ x, y, z }, nubo, nssbo, handles, end, c0, &img_lo, &at))
            return nvn_vk_stop(r,
                               "compute program %s: invalid driver table ending at 0x%x (%u uniform, %u storage, "
                               "%u texture, %u separate texture, %u separate sampler, %u image)",
                               m->key, end, nubo, nssbo, handles.textures, handles.separate_textures,
                               handles.separate_samplers, handles.images);
        groups_at = NVN_C0_GROUPS;
        storage_at = img_lo - 8 * (handles.textures + handles.separate_textures + handles.separate_samplers) - 16 * nssbo;
    }
    if (m->global_store)
        reach_note(c0, st);
    for (uint32_t i = 0; i < nssbo; i++)
        if ((uint32_t)st->storage[i].size && !nvn_gpu_mapped(st->storage[i].addr, (uint32_t)st->storage[i].size)) {
            char where[512];
            nvn_gpu_describe(st->storage[i].addr, where, sizeof where);
            return nvn_vk_stop(r,
                               "compute program %s: storage buffer %u at 0x%llx (0x%x bytes) is not in one memory pool: %s",
                               m->key, i, (unsigned long long)st->storage[i].addr, (uint32_t)st->storage[i].size, where);
        }
    VkSpecializationMapEntry map[MAX_SPECS];
    uint32_t vals[MAX_SPECS], n = 4;
    for (uint32_t i = 0; i < 3; i++) {
        map[i] = (VkSpecializationMapEntry){ i, 4 * i, 4 };
        vals[i] = rl_ld32(ctlw, cl.workgroup + 4 * i);
    }
    /* the workgroup counts and size for affine store ranges; an indirect dispatch's counts are not known here */
    const uint32_t dims_v[6] = { x, y, z, vals[0], vals[1], vals[2] }, *dims = ibuf ? NULL : dims_v;
    if (!m->span_affine_learned) {
        m->span_affine_learned = true;
        /* the Switch 1 table fills every storage slot (nvn_compute_table_v1), whatever nssbo counts */
        span_learn_affine(m, st, c0, storage_at, cl.gen == 1 ? NVN_STORAGE_SLOTS : nssbo, vals, cl.gen == 1);
    }
    map[3] = (VkSpecializationMapEntry){ NVN_SHARED_SPEC, 4 * 3, 4 };
    if (!nvn_compute_shared_words(ctlw - ctl, ctl, cl.shared, g.max_compute_shared, &vals[3]))
        return nvn_vk_stop(r, "compute program %s declares %u bytes of shared memory, more than the device's %u", m->key,
                           rl_ld32(ctlw, cl.shared), g.max_compute_shared);
    cph_mark(CPH_TABLE);
    nvn_vk_dispatch_reset();
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (nvn_dispatch_unbounded(m->recs[i].kind))
            nvn_vk_dispatch_anywhere();
    for (uint32_t i = 0; i < nssbo; i++)
        if (st->storage[i].addr)
            nvn_vk_dispatch_buffer(nvn_gpu_guest(st->storage[i].addr), (uint32_t)st->storage[i].size, true);
    for (uint32_t i = 0; i < nubo; i++)
        if (st->ubo[NVN_STAGE_COMPUTE][i].addr)
            nvn_vk_dispatch_buffer(nvn_gpu_guest(st->ubo[NVN_STAGE_COMPUTE][i].addr), st->ubo[NVN_STAGE_COMPUTE][i].size,
                                   false);
    for (uint32_t j = 0; j < m->ncbase; j++) {
        void *buf;
        uint64_t boff, gpu, bytes;
        if (compute_base_span(c0, m->cbase[j], &buf, &boff, &gpu, &bytes))
            nvn_vk_dispatch_buffer(nvn_gpu_guest(gpu), (uint32_t)(bytes > UINT32_MAX ? UINT32_MAX : bytes),
                                   m->stores_guest);
    }
    if (rl_gpumem_on())
        memrep_compute(st, m, c0, nubo, nssbo);
    int rc = RL_OK;
    for (uint32_t i = 0; i < nssbo && rc == RL_OK; i++)
        if (st->storage[i].addr)
            rc = nvn_vk_reading_buffer(r, nvn_gpu_guest(st->storage[i].addr), (uint32_t)st->storage[i].size);
    for (uint32_t i = 0; i < nubo && rc == RL_OK; i++)
        if (st->ubo[NVN_STAGE_COMPUTE][i].addr)
            rc = nvn_vk_reading_buffer(r, nvn_gpu_guest(st->ubo[NVN_STAGE_COMPUTE][i].addr),
                                       st->ubo[NVN_STAGE_COMPUTE][i].size);
    for (uint32_t j = 0; j < m->ncbase && rc == RL_OK; j++) {
        uint64_t gpu, bytes;
        /* RELIFT_NVN_WB_BOUND, a measurement only (wrong where the program reads or overwrites an image's bytes): no
         * write-back before a dispatch over its bases, an upper bound for narrowing them */
        static int wbb_on = -1;
        static int8_t wbb_ab = -1;
        if (nvn_flag("RELIFT_NVN_WB_BOUND", &wbb_on, &wbb_ab))
            continue;
        if (base_bytes(m, c0, sizeof c0, m->cbase[j], &gpu, &bytes))
            rc = nvn_vk_reading_buffer(r, nvn_gpu_guest(gpu), bytes);
    }
    if (rc != RL_OK)
        return rc;
    cph_mark(CPH_BUFFERS);
    if (m->register_handles)
        hl_note(m, NVN_STAGE_COMPUTE, 4);
    rc = m->register_handles ? nvn_texset_sync_registered(r) : RL_OK;
    if (rc != RL_OK)
        return rc;
    uint8_t *bank2 = NULL;
    if (cl.gen == 1) {
        /* Switch 1: the handles are in the dispatch's c[2] (nvn_compute_bank2_v1), as a draw stage's are. */
        bank2 = st->bank2_host[NVN_STAGE_COMPUTE];
        nvn_compute_bank2_v1(st, bank2);
    }
    if ((rc = bind_handle_sources(r, m, NVN_STAGE_COMPUTE, c0, sizeof c0, bank2)) != RL_OK)
        return rc;
    if (bank2) {
        if ((rc = bind_textures(r, m, 2, bank2, NVN_BANK2_BYTES, &n, map, vals, NVN_BANK2_IMAGES,
                                NVN_BANK2_IMAGES + 8 * NVN_V1_COMPUTE_IMAGES)) != RL_OK)
            return rc;
        if ((m->driver & (1u << 2)) && (rc = nvn_separate_handles(r, NVN_STAGE_COMPUTE)) != RL_OK)
            return rc;
    } else {
        if ((rc = bind_textures(r, m, 0, c0, sizeof c0, &n, map, vals, img_lo, at)) != RL_OK)
            return rc;
        rc = nvn_compute_resolve_separate(r, c0, handles, img_lo);
        if (rc != RL_OK)
            return rc;
    }
    if ((rc = bind_user_textures(r, m, NVN_STAGE_COMPUTE, &n, map, vals)) != RL_OK)
        return rc;
    if (scene) {
        bool done;
        uint32_t push_bytes = cl.gen == 1 ? 0 : storage_at - 0x10 - 16 * nubo;
        if ((rc = nvn_scene_replace(r, &done, push_bytes)) != RL_OK || done)
            return rc;
    }
    cph_mark(CPH_TEXTURES);
    nvn_spec_sort(&n, map, vals);
    VkPipeline p = nvn_pipe_compute(m->id, n, map, vals);
    if (!p)
        return nvn_vk_stop(r, "the host driver cannot make a compute pipeline for %s: %s", m->key, nvn_pipe_why());
    nvn_pipe_record_compute(m->key, n, map, vals);
    if (nvn_pipe_stats_wants(m->key)) {
        /* RELIFT_PIPE_STATS: the driver's statistics and the dispatch's shape, once per pipeline */
        nvn_pipe_stats_log(p, "cs", m->key);
        static _Thread_local const void *said[256];
        static _Thread_local uint32_t nsaid;
        bool seen = false;
        for (uint32_t i = 0; i < nsaid && !seen; i++)
            seen = said[i] == (const void *)p;
        if (!seen && nsaid < 256) {
            said[nsaid++] = p;
            rl_log(RL_LOG_INFO, "nvn",
                   "pipestat cs %s: groups %u x %u x %u%s, spec %u=%u %u=%u %u=%u, shared %u bytes, %u storage buffers",
                   m->key, x, y, z, ibuf ? " (indirect)" : "", n > 0 ? map[0].constantID : 0, n > 0 ? vals[0] : 0,
                   n > 1 ? map[1].constantID : 0, n > 1 ? vals[1] : 0, n > 2 ? map[2].constantID : 0, n > 2 ? vals[2] : 0,
                   rl_ld32(ctlw, cl.shared), nssbo);
        }
    }
    dispatch_data dd = { .m = m, .c0 = c0, .bank2 = bank2, .c0_at = { 0 } };
    fixed_push fp = { .written_pages = nvn_mirror_written_pages_address() };
    cph_mark(CPH_PIPELINE);
    nvn_store_probe probe = { 0 };
    if (!dispatch_reports(r, m, c0, dims, nssbo, storage_at, &probe))
        return nvn_vk_stop(r, "the host device failed to order a dispatch after a counter report");
    if ((rc = nvn_vk_stage(r, stage_dispatch, &dd, "a dispatch")) != RL_OK)
        return rc;
    if (!nvn_counters_probe_record(r, &probe))
        return nvn_vk_stop(r, "the host device failed to capture a dispatch store address");
    cph_mark(CPH_STAGE);
    for (uint32_t i = 0; i < nssbo; i++) {
        if (nvn_mirror_check_null("a dispatch's storage buffer", m->key, NVN_STAGE_COMPUTE, i, st->storage[i].addr,
                                  st->storage[i].size, r))
            return nvn_vk_stop(r, "%s", nvn_mirror_check_first());
        nvn_draw_mirror_storage(m, st->storage[i].addr, st->storage[i].size, NVN_MW_STORAGE);
        if (m->stores_guest) {
            uint64_t guest = nvn_gpu_guest(st->storage[i].addr);
            nvn_vk_mark_write_range(guest, st->storage[i].size);
            nvn_indirect_write(guest, st->storage[i].size, NVN_IND_COMPUTE);
        }
    }
    for (uint32_t j = 0; m->stores_guest && j < m->ncbase; j++) {
        uint64_t gpu, bytes;
        uint32_t off = m->cbase[j];
        if (off >= storage_at && off < storage_at + 16 * nssbo && (off - storage_at) % 16 == 0)
            continue; /* a storage buffer of the dispatch, marked whole above */
        if (base_bytes(m, c0, sizeof c0, off, &gpu, &bytes)) {
            nvn_draw_mirror_storage(m, gpu, bytes, NVN_MW_BASE);
            uint64_t guest = nvn_gpu_guest(gpu);
            nvn_vk_mark_write_range(guest, bytes);
            nvn_indirect_write(guest, bytes, NVN_IND_COMPUTE);
        }
    }
    if (store_deferred(m, NVN_STAGE_COMPUTE) && store_ranges(r, m, c0, &st->consts[NVN_STAGE_COMPUTE], dims)) {
        if (m->bound_store && m->bound_marked)
            nvn_mirror_written_marked();
    } else {
        if (m->global_store && m->store_ranged && !store_deferred(m, NVN_STAGE_COMPUTE) &&
            !(store_marked(m) && nvn_vk_marks_cover_stores()))
            store_ranges_note(r, m, c0, &st->consts[NVN_STAGE_COMPUTE]);
        mirror_program(m, NVN_STAGE_COMPUTE);
        if (m->store_ranged && store_marked(m) && nvn_vk_wr_proof_on())
            store_ranges_proof(r, m, c0, &st->consts[NVN_STAGE_COMPUTE], dims);
    }
    if (nvn_span_on()) {
        /* the span checks see what the ranged loads read, as they see the stores' ranges (store_ranges) */
        uint64_t llo[16], lhi[16];
        uint32_t nl = nvn_load_ranges(m, c0, NVN_BANK2_BYTES, dims, llo, lhi, 16);
        for (uint32_t i = 0; nl != UINT32_MAX && i < nl; i++)
            if (nvn_gpu_mapped(llo[i], lhi[i] - llo[i]))
                nvn_span_touch(nvn_gpu_guest(llo[i]), lhi[i] - llo[i]);
    }
    pool_store_dispatch(st, m, c0, nssbo);
    if (nvn_pool_use_on())
        pool_use_dispatch(st, m, c0, nubo, nssbo);
    if (dispatch_log_wants(m->key))
        dispatch_log(m, c0, (uint32_t[3]){ x, y, z }, ibuf != NULL, vals);
    if (nvn_diff_on())
        diff_begin(r, m, (uint32_t[3]){ x, y, z }, ibuf, ioff, c0, nubo, nssbo, map, vals, n, false);
#ifdef RL_NVN_BEGIN_TEST
dispatch_begin:
#endif
    if (!(ibuf ? nvn_vk_begin(r) : nvn_vk_begin_dispatch(r))) {
        nvn_vk_begin_error(r, NULL);
        return RL_PENDING;
    }
#ifdef RL_NVN_BEGIN_TEST
    if (test_dispatch_begin_only)
        return RL_OK;
#endif
    cph_mark(CPH_WRITES);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, p);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, d.clayout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_COMPUTE, d.clayout, d.cset_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    if (m->trace_words)
        nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, d.clayout, NVN_TRACE_SET, 1, &d.tset);
    nvn_cmd_push(d.clayout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof fp, &fp);
    if (!nvn_vk_range_worker() && nvn_label_on()) {
        const char *keys[6] = { NULL, NULL, NULL, NULL, NULL, m->key };
        nvn_label_draw(r, g.cb, "dispatch", keys);
    }
    uint64_t crumb = crumb_dispatch(r, m, p, x, y, z, ibuf ? ioff : 0);
    if (ibuf) {
        nvn_vk_dispatch_indirect(g.cb, ibuf, ioff, dd.c0_at.buffer, dd.c0_at.offset + groups_at);
    } else {
        VK(vkCmdDispatch)(g.cb, x, y, z);
    }
    if (probe.definite)
        nvn_notify_write(probe.definite, 4, NVN_WRITE_DEVICE, NULL);
    nvn_crumb_after(crumb);
    nvn_vk_dispatched();
    nvn_texset_uses_recorded();
    nvn_diff_dispatch_end(r);
    char what[COMMAND_NAME] = "";
    if (use != TRACE_NONE)
        command_name(what, ibuf ? "indirect dispatch" : "dispatch", true);
    if (use == TRACE_SYNC) {
        if (!nvn_vk_flush(r))
            return nvn_vk_stop(r, "the host device failed the traced dispatch of %s", m->key);
        int report = shader_report(r, m, NVN_STAGE_COMPUTE, what);
        if (report != RL_OK)
            return report;
    } else if (use == TRACE_FAULTS) {
        int report = faults_note(r, &m, NVN_STAGE_COMPUTE, 1, what);
        if (report != RL_OK)
            return report;
    }
    if (nvn_gpuprof_on()) {
        char k[48];
        snprintf(k, sizeof k, "cs %.8s %ux%ux%u%s", m->key, x, y, z, ibuf ? " indirect" : "");
        nvn_gpuprof_note(k);
    }
    if (!nvn_vk_range_worker() && nvn_trace_active) {
        const nvn_consts *k = &st->consts[NVN_STAGE_COMPUTE];
        nvn_trace_cmd tc = { .groups = { x, y, z },
                             .c0 = c0,
                             .c0_bytes = sizeof c0,
                             .c1_guest = k->addr,
                             .c1_size = k->size,
                             .spec_map = map,
                             .spec_vals = vals,
                             .nspec = n };
        tc.keys[NVN_STAGE_COMPUTE] = m->key;
        nvn_trace_end(r, &tc);
    }
    cph_mark(CPH_RECORD);
    cph.n++;
    return RL_OK;
}

static int cuda_dispatch_inner(replay *r, const char *key, const uint8_t *params, uint32_t nparams, const uint32_t grid[3],
                      const uint32_t block[3], uint32_t dynamic_shared)
{
#ifdef RL_NVN_BEGIN_TEST
    if (test_dispatch_begin_only)
        goto dispatch_begin;
#endif
    char why[256] = "";
    count_command();
    if (!compute_layouts())
        return nvn_vk_stop(r, "cannot make the compute pipeline layout");
    module *m = nvn_module_get(key, NVN_STAGE_COMPUTE, why, sizeof why);
    if (!m)
        return nvn_vk_stop(r, "CUDA kernel %s: %s", key, why);
    if (m->other_sets || m->user)
        return nvn_vk_stop(r, "CUDA kernel %s reads %s, which the CUDA launch does not bind yet", key,
                           m->other_sets ? "a guest memory set" : "a constant bank of its module");
    int sparse_rc = shader_residency(r, &m, 1);
    if (sparse_rc != RL_OK)
        return sparse_rc;
    note_last("cuda launch", &m, 1);
    uint8_t c0[NVN_BANK2_BYTES];
    memset(c0, 0, sizeof c0);
    if (nparams > sizeof c0 - NVN_CUDA_PARAMS)
        return nvn_vk_stop(r, "CUDA kernel %s takes %u parameter bytes, more than c[0] holds", key, nparams);
    for (int i = 0; i < 3; i++) {
        rl_st32(c0, 4u * (uint32_t)i, block[i]);
        rl_st32(c0, 0xcu + 4u * (uint32_t)i, grid[i]);
    }
    rl_st32(c0, 0x28, NVN_CUDA_LOCAL_BYTES);
    memcpy(c0 + NVN_CUDA_PARAMS, params, nparams);
    VkSpecializationMapEntry map[MAX_SPECS];
    uint32_t vals[MAX_SPECS], n = 4;
    for (uint32_t i = 0; i < 3; i++) {
        map[i] = (VkSpecializationMapEntry){ i, 4 * i, 4 };
        vals[i] = block[i];
    }
    map[3] = (VkSpecializationMapEntry){ NVN_SHARED_SPEC, 4 * 3, 4 };
    if (!nvn_cuda_shared_words(m, dynamic_shared, g.max_compute_shared, &vals[3]))
        return nvn_vk_stop(r, "CUDA kernel %s: no declared shared size, or %u dynamic bytes past the device's %u", key,
                           dynamic_shared, g.max_compute_shared);
    nvn_vk_dispatch_reset();
    for (uint32_t i = 0; i < m->nrecs; i++)
        if (nvn_dispatch_unbounded(m->recs[i].kind))
            nvn_vk_dispatch_anywhere();
    for (uint32_t j = 0; j < m->ncbase; j++) {
        void *buf;
        uint64_t boff, gpu, bytes;
        if (compute_base_span(c0, m->cbase[j], &buf, &boff, &gpu, &bytes))
            nvn_vk_dispatch_buffer(nvn_gpu_guest(gpu), (uint32_t)(bytes > UINT32_MAX ? UINT32_MAX : bytes),
                                   m->stores_guest);
    }
    if (rl_gpumem_on())
        memrep_compute(r->st, m, c0, 0, 0);
    const bool capture = nvn_diff_on();
    if (capture)
        nvn_diff_dispatch_reset();
    if (m->register_handles)
        hl_note(m, NVN_STAGE_COMPUTE, 4);
    int rc = m->register_handles ? nvn_texset_sync_registered(r) : RL_OK;
    if (rc != RL_OK)
        return rc;
    if ((rc = bind_handle_sources(r, m, NVN_STAGE_COMPUTE, c0, sizeof c0, NULL)) != RL_OK)
        return rc;
    if ((rc = bind_textures(r, m, 0, c0, sizeof c0, &n, map, vals, NVN_IMAGE_OFFSETS_FROM_INTERFACE, 0)) != RL_OK)
        return rc;
    nvn_spec_sort(&n, map, vals);
    VkPipeline p = nvn_pipe_compute(m->id, n, map, vals);
    if (!p)
        return nvn_vk_stop(r, "the host driver cannot make a compute pipeline for CUDA kernel %s", m->key);
    nvn_pipe_record_compute(m->key, n, map, vals);
    if (nvn_pipe_stats_wants(m->key)) {
        /* RELIFT_PIPE_STATS: the driver's statistics and the launch's shape, once per pipeline */
        nvn_pipe_stats_log(p, "cuda", m->key);
        static _Thread_local const void *said[256];
        static _Thread_local uint32_t nsaid;
        bool seen = false;
        for (uint32_t i = 0; i < nsaid && !seen; i++)
            seen = said[i] == (const void *)p;
        if (!seen && nsaid < 256) {
            said[nsaid++] = p;
            rl_log(RL_LOG_INFO, "nvn",
                   "pipestat cuda %s: grid %u x %u x %u, block %u x %u x %u, dynamic shared %u bytes, shared words %u, "
                   "%u parameter bytes",
                   m->key, grid[0], grid[1], grid[2], block[0], block[1], block[2], dynamic_shared, vals[3], nparams);
        }
    }
    dispatch_data dd = { .m = m, .c0 = c0, .c0_at = { 0 } };
    fixed_push fp = { .written_pages = nvn_mirror_written_pages_address() };
    if ((rc = nvn_vk_stage(r, stage_dispatch, &dd, "a CUDA launch")) != RL_OK)
        return rc;
    for (uint32_t j = 0; m->stores_guest && j < m->ncbase; j++) {
        void *buf;
        uint64_t boff, gpu, bytes;
        if (compute_base_span(c0, m->cbase[j], &buf, &boff, &gpu, &bytes)) {
            nvn_draw_mirror_storage(m, gpu, bytes, NVN_MW_BASE);
            nvn_vk_mark_write_range(nvn_gpu_guest(gpu), bytes);
        }
    }
    mirror_program(m, NVN_STAGE_COMPUTE);
    pool_store_dispatch(r->st, m, c0, 0);
    if (nvn_pool_use_on())
        pool_use_dispatch(r->st, m, c0, 0, 0);
    if (capture)
        diff_begin(r, m, grid, NULL, 0, c0, 0, 0, map, vals, n, true);
#ifdef RL_NVN_BEGIN_TEST
dispatch_begin:
#endif
    if (!nvn_vk_begin_dispatch(r)) {
        nvn_vk_begin_error(r, NULL);
        return RL_PENDING;
    }
#ifdef RL_NVN_BEGIN_TEST
    if (test_dispatch_begin_only)
        return RL_OK;
#endif
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, p);
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, d.clayout, 0, 3, dd.sets);
    if (!bind_pools(VK_PIPELINE_BIND_POINT_COMPUTE, d.clayout, d.cset_layout[4]))
        return nvn_vk_stop(r, "cannot make the required pool descriptor set");
    nvn_cmd_push(d.clayout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof fp, &fp);
    uint64_t crumb = crumb_dispatch(r, m, p, grid[0], grid[1], grid[2], 0);
    VK(vkCmdDispatch)(g.cb, grid[0], grid[1], grid[2]);
    nvn_crumb_after(crumb);
    nvn_vk_dispatched();
    nvn_texset_uses_recorded();
    if (capture)
        nvn_diff_dispatch_end(r);
    return RL_OK;
}

#ifdef RL_NVN_BEGIN_TEST
int nvn_draw_test_dispatch_begin(replay *r, unsigned kind)
{
    test_dispatch_begin_only = true;
    const uint32_t dims[3] = { 1, 1, 1 };
    int rc = kind == 2 ? cuda_dispatch_inner(r, "test", NULL, 0, dims, dims, 0)
                       : dispatch_from_inner(r, 1, 1, 1, kind ? (VkBuffer)(uintptr_t)1 : NULL, 0);
    test_dispatch_begin_only = false;
    return rc;
}
#endif

int nvn_cuda_dispatch(replay *r, const char *key, const uint8_t *params, uint32_t nparams, const uint32_t grid[3],
                      const uint32_t block[3], uint32_t dynamic_shared)
{
    return nvn_untile_depth_commit(r, cuda_dispatch_inner(r, key, params, nparams, grid, block, dynamic_shared));
}

static int dispatch_from(replay *r, uint32_t x, uint32_t y, uint32_t z, VkBuffer ibuf, VkDeviceSize ioff)
{
    return nvn_untile_depth_commit(r, dispatch_from_inner(r, x, y, z, ibuf, ioff));
}

static int dispatch(replay *r, uint32_t x, uint32_t y, uint32_t z) { return dispatch_from(r, x, y, z, NULL, 0); }

/**
 * @brief nvnCommandBufferDispatchComputeIndirect(NVNcommandBuffer *, NVNbufferAddress): the group counts x, y and z
 * are the three u32 at the GPU address indirect, which the GPU reads when the dispatch runs (an earlier dispatch in
 * the same command buffer may write them). The host dispatch reads them from the pool's buffer, and a copy of them
 * fills c[0]'s first 12 bytes, where the driver's per-dispatch table has them. The barrier after every dispatch makes
 * earlier writes visible to both. Counts outside one memory pool stop, naming what holds the address.
 */
static int dispatch_indirect(replay *r, uint64_t indirect)
{
    void *buf = NULL;
    uint64_t off = 0;
    if (!nvn_gpu_mapped(indirect, 12) || !nvn_guest_buffer(nvn_gpu_guest(indirect), 12, &buf, &off)) {
        char where[512];
        nvn_gpu_describe(indirect, where, sizeof where);
        return nvn_vk_stop(r, "an indirect dispatch's group counts at 0x%llx are in no one pool: %s",
                           (unsigned long long)indirect, where);
    }
    return dispatch_from(r, 0, 0, 0, (VkBuffer)buf, off);
}

static int stage_of(const replay *r, uint64_t code, const nvn_consts *metadata)
{
    if (metadata->mesh_stage)
        return metadata->mesh_stage;
    /* the stage SetShaders found with the program's key, as a draw takes the key (module_of): no walk of the code */
    int kept = !nvn_vk_range_worker() && nvn_set_key_on() ? nvn_set_key_stage(code) : -1;
    if (kept >= 0)
        return kept;
    nvn_rd_seen("program code header", r->mem, code, 0x50);
    return nvn_shader_stage(r->mem, code);
}

static int bind_program(replay *r, const nvn_cmd *e)
{
    uint32_t n = 0, mask = (uint32_t)e->x[2] & 0xffu;
    const nvn_consts *consts = NULL;
    const uint64_t *control = NULL;
    const nvn_tess_layout *tess = NULL;
    const uint64_t *code = e->x[1] ? nvn_program_code(e->x[1], &n, &consts, &control, &tess) : NULL;
    if (e->x[1] && !code)
        return nvn_vk_stop(r, "nvnCommandBufferBindProgram: 0x%llx is not a program", (unsigned long long)e->x[1]);
    if (mask & (1u << 1))
        r->st->sample_shading = e->x[1] ? nvn_program_sample_shading(e->x[1]) : 0;
    /* each code's stage once per bind, not once per stage bit */
    int stage[NVN_PROGRAM_STAGES];
    for (uint32_t i = 0; i < n && i < NVN_PROGRAM_STAGES; i++)
        stage[i] = mask ? stage_of(r, code[i], &consts[i]) : -1;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        if (!(mask & (1u << s)))
            continue;
        r->st->code[s] = 0;
        r->st->consts[s] = (nvn_consts){ 0 };
        r->st->control[s] = 0;
        if (s == 3 || s == 4)
            r->st->tess[s - 3] = (nvn_tess_layout){ 0 };
        for (uint32_t i = 0; i < n; i++)
            if ((i < NVN_PROGRAM_STAGES ? stage[i] : stage_of(r, code[i], &consts[i])) == (int)s) {
                r->st->code[s] = code[i];
                r->st->consts[s] = consts[i];
                r->st->control[s] = control[i];
                if (s == 3 || s == 4)
                    r->st->tess[s - 3] = tess[i];
            }
    }
    if (nvn_generation() != 1 && (mask & ((1u << NVN_STAGE_TASK) | (1u << NVN_STAGE_MESH) | (1u << 1)))) {
        nvn_gfx *st = r->st;
        bool bind_task = (mask & (1u << NVN_STAGE_TASK)) && st->code[NVN_STAGE_TASK];
        bool bind_mesh = (mask & (1u << NVN_STAGE_MESH)) && st->code[NVN_STAGE_MESH];
        const nvn_mesh_state *src = bind_task || bind_mesh ? nvn_program_mesh(e->x[1]) : NULL;
        if (bind_task && src)
            memcpy(st->mesh_state.task, src->task, sizeof src->task);
        if (!st->code[NVN_STAGE_TASK]) {
            st->mesh_state.task[0] = 32;
            st->mesh_state.task[1] = 0;
        }
        if (bind_mesh && src)
            memcpy(st->mesh_state.mesh, src->mesh, sizeof src->mesh);
        char key[65] = { 0 };
        if (st->code[NVN_STAGE_MESH])
            nvn_mesh_key(&st->mesh_state, key);
        for (unsigned s = 0; s < NVN_STAGES; s++)
            if (st->code[s] && (s == NVN_STAGE_TASK || s == NVN_STAGE_MESH || s == 1))
                memcpy(st->consts[s].signature, key, sizeof key);
    }
    return RL_OK;
}

static int keep(replay *r, const nvn_cmd *e, unsigned reg, void *dst, size_t n, bool *have)
{
    const void *b = nvn_cmd_bytes(r->s, e->x[reg]);
    if (!b)
        return nvn_vk_stop(r, "%s without its state", nvn_cmd_name(e->op));
    memcpy(dst, b, n);
    if (have)
        *have = true;
    return RL_OK;
}

/**
 * @brief keep for state objects the getters read: count objects of elem bytes each, each stamped anew in gens only
 * when its bytes differ from the ones it holds (RELIFT_NVN_SHADOW_STATE).
 */
static int keep_stamped(replay *r, const nvn_cmd *e, unsigned reg, uint8_t *dst, size_t elem, uint32_t count,
                        rl_gen *gens, bool *have)
{
    const uint8_t *b = nvn_cmd_bytes(r->s, e->x[reg]);
    if (!b)
        return nvn_vk_stop(r, "%s without its state", nvn_cmd_name(e->op));
    for (uint32_t i = 0; i < count; i++)
        rl_gen_store(&shadow_clock, &gens[i], dst + elem * i, b + elem * i, elem);
    if (have)
        *have = true;
    return RL_OK;
}

static void faces(uint32_t face, uint32_t v, uint32_t out[2])
{
    if (face & 1)
        out[0] = v;
    if (face & 2)
        out[1] = v;
}

/** @brief The single bind a bulk bind (BindUniformBuffers, BindTextures and so on) makes of each slot, or NVN_CMD_NONE. */
static uint32_t single_of(uint32_t op)
{
    switch (op) {
    case NVN_CMD_BIND_UNIFORM_BUFFERS:
        return NVN_CMD_BIND_UNIFORM_BUFFER;
    case NVN_CMD_BIND_STORAGE_BUFFERS:
        return NVN_CMD_BIND_STORAGE_BUFFER;
    case NVN_CMD_BIND_VERTEX_BUFFERS:
        return NVN_CMD_BIND_VERTEX_BUFFER;
    case NVN_CMD_BIND_TEXTURES:
        return NVN_CMD_BIND_TEXTURE;
    case NVN_CMD_BIND_IMAGES:
        return NVN_CMD_BIND_IMAGE;
    case NVN_CMD_BIND_SEPARATE_TEXTURES:
        return NVN_CMD_BIND_SEPARATE_TEXTURE;
    case NVN_CMD_BIND_SEPARATE_SAMPLERS:
    case NVN_CMD_BIND_SEPARATE_SAMPLERS_DEFERRED:
        return NVN_CMD_BIND_SEPARATE_SAMPLER;
    case NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED:
        return NVN_CMD_BIND_UNIFORM_BUFFER;
    case NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED:
        return NVN_CMD_BIND_STORAGE_BUFFER;
    case NVN_CMD_BIND_TEXTURES_DEFERRED:
        return NVN_CMD_BIND_TEXTURE;
    case NVN_CMD_BIND_IMAGES_DEFERRED:
        return NVN_CMD_BIND_IMAGE;
    case NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED:
        return NVN_CMD_BIND_SEPARATE_TEXTURE;
    default:
        return NVN_CMD_NONE;
    }
}

/**
 * @brief The single binds of count slots from first, element i taken from v (16 bytes of buffer address and size, or
 * 8 bytes of handle, or for vertex buffers 16 bytes of address and size at stream first + i), as the e->x[0] command
 * buffer's binds of each slot in turn.
 */
static int bind_slots(replay *r, const nvn_cmd *e, uint32_t single, uint64_t first, uint32_t count, const uint8_t *v)
{
    bool vertex = single == NVN_CMD_BIND_VERTEX_BUFFER,
         buffers = single == NVN_CMD_BIND_UNIFORM_BUFFER || single == NVN_CMD_BIND_STORAGE_BUFFER;
    for (uint32_t i = 0; i < count; i++) {
        nvn_cmd one = { .op = single, .x = { e->x[0], vertex ? first + i : e->x[1], vertex ? 0 : first + i } };
        if (vertex) {
            memcpy(&one.x[2], v + 16u * i, 16);
        } else if (buffers) {
            memcpy(&one.x[3], v + 16u * i, 16);
        } else {
            memcpy(&one.x[3], v + 8u * i, 8);
        }
        int rc = nvn_draw_cmd(r, &one);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

/**
 * @brief The bulk binds (nvnCommandBufferBindUniformBuffers, BindStorageBuffers, BindVertexBuffers, BindTextures,
 * BindImages, BindSeparateTextures and BindSeparateSamplers: a stage, a first slot, a count and an array of 16 byte
 * buffer ranges or 8 byte handles) as the single binds of each slot in turn.
 */
static int bind_many(replay *r, const nvn_cmd *e)
{
    uint32_t single = single_of(e->op);
    unsigned reg = single == NVN_CMD_BIND_VERTEX_BUFFER ? 1 : 2;
    uint32_t count = (uint32_t)e->x[reg + 1];
    const uint8_t *v = nvn_cmd_bytes(r->s, e->x[reg + 2]);
    if (count && !v)
        return nvn_vk_stop(r, "%s without its array", nvn_cmd_name(e->op));
    return bind_slots(r, e, single, e->x[reg], count, v);
}

/** @brief Deferred binds found at the cursor, found by a search, and slots stored directly (nvn_draw_defer_counts). */
static uint64_t defer_cursor_hits, defer_searched, defer_direct_slots;

void nvn_draw_defer_counts(uint64_t *cursor_hits, uint64_t *searched, uint64_t *direct_slots)
{
    *cursor_hits = defer_cursor_hits;
    *searched = defer_searched;
    *direct_slots = defer_direct_slots;
}

/**
 * @brief RELIFT_NVN_DEFER_FAST (on; 0 off; always on in player packages): a deferred bind takes its snapshot entry
 * at a cursor that follows the replay (a search only when the cursor does not match), and a deferred texture bind
 * stores each slot's handle as nvn_draw_cmd's single texture bind does, with the same checks, without making and
 * dispatching a command per slot. Same entry, same bytes, same slots.
 */
static bool defer_fast_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_DEFER_FAST", &on, &is_ab) == 1;
#endif
}

/** @brief The most slots a deferred bind may name: the arrays the console's binds fill have far fewer. */
#define DEFERRED_SLOTS 0x1000u

/**
 * @brief The deferred binds (nvnCommandBufferBindTexturesDeferred, BindImagesDeferred, BindSeparateTexturesDeferred,
 * BindSeparateSamplersDeferred, BindUniformBuffersDeferred and BindStorageBuffersDeferred: a stage, a first slot, a
 * count and the GPU address of the array of buffer ranges or handles). The driver records only the address and the
 * GPU reads the array when it runs the command, so the array is read here, as the replay reaches the command, not
 * when the guest recorded it, and then bound as the same single binds of each slot.
 */
static int bind_deferred(replay *r, const nvn_cmd *e)
{
    uint32_t single = single_of(e->op), count = (uint32_t)e->x[3];
    uint64_t addr = e->x[4];
    if (count > DEFERRED_SLOTS)
        return nvn_vk_stop(r, "%s of %u slots", nvn_cmd_name(e->op), count);
    if (count && !addr)
        return nvn_vk_stop(r, "%s without its array", nvn_cmd_name(e->op));
    const nvn_deferred_snap *snap = r->deferred ? r->deferred : nvn_deferred_now;
    bool fast = count && snap && defer_fast_on();
    uint32_t at = UINT32_MAX;
    if (fast) {
        /* the snapshot's binds are in flatten order, the order the replay reaches them: the next one is at the
         * cursor; a search finds any other (the same entry the search below finds, or one copied from the same
         * address at the same moment) */
        static _Thread_local const nvn_deferred_snap *cur_snap;
        static _Thread_local uint32_t cur;
        if (cur_snap != snap) {
            cur_snap = snap;
            cur = 0;
        }
        if (cur < snap->n && snap->e[cur] == e) {
            at = cur;
            defer_cursor_hits++;
        } else {
            for (uint32_t i = 0; i < snap->n; i++)
                if (snap->e[i] == e) {
                    at = i;
                    break;
                }
            defer_searched++;
        }
        if (at != UINT32_MAX)
            cur = at + 1;
    } else if (count && snap) {
        for (uint32_t i = 0; i < snap->n; i++)
            if (snap->e[i] == e) {
                at = i;
                break;
            }
    }
    if (at != UINT32_MAX) {
        nvn_stat_add(&nvn_ab_engaged, 1);
        const uint8_t *v = snap->bytes + snap->at[at];
        uint8_t *overlay = NULL;
        if (snap->reports) {
            uint64_t guest = nvn_deferred_address(snap, at), len = (uint64_t)count * 16;
            if ((nvn_vk_range_worker() || nvn_counters_have_reports()) && nvn_counters_report_due(guest, len) &&
                !nvn_draw_indirect_settle(r, guest, len))
                return nvn_vk_stop(r, "the host device failed a submit");
            if (!nvn_deferred_overlay(snap, at, r->submit, r->pos, &overlay))
                return nvn_vk_stop(r, "out of memory preserving a deferred bind report");
        }
        if (!fast || single != NVN_CMD_BIND_TEXTURE || overlay) {
            int rc = bind_slots(r, e, single, e->x[2], count, overlay ? overlay : v);
            free(overlay);
            return rc;
        } else {
            /* nvn_draw_cmd's NVN_CMD_BIND_TEXTURE case for each slot, without building and dispatching a command */
            uint32_t s = (uint32_t)e->x[1];
            nvn_gfx *st = r->st;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t slot = (uint32_t)(e->x[2] + i), h;
                if (s >= NVN_STAGES || NVN_BANK2_TEXTURES + 8u * slot + 4 > NVN_BANK2_BYTES)
                    return nvn_vk_stop(r, "texture of stage %u slot %u", s, slot);
                memcpy(&h, v + 8u * i, 4);
                memcpy(st->bank2[s] + NVN_BANK2_TEXTURES + 8u * slot, &h, 4);
                st->bank2_dirty |= 1u << s;
            }
            defer_direct_slots += count;
            return RL_OK;
        }
    }
    if (count && !nvn_draw_indirect_settle(r, nvn_gpu_guest(addr), (uint64_t)count * 16))
        return nvn_vk_stop(r, "the host device failed a submit");
    const uint8_t *slots = count ? nvn_rd("deferred bind array", r->mem, nvn_gpu_guest(addr), (uint64_t)count * 16) : NULL;
    if (count && !slots)
        return RL_PENDING;
    return bind_slots(r, e, single, e->x[2], count, slots);
}

/**
 * @brief The separate texture or separate sampler (the e->op) of stage x1, slot x2: the handle x3 goes where the
 * driver writes it in the stage's c[2] and the slot is marked bound.
 */
static int bind_separate(replay *r, const nvn_cmd *e)
{
    bool sampler = e->op == NVN_CMD_BIND_SEPARATE_SAMPLER;
    uint32_t s = (uint32_t)e->x[1], slot = (uint32_t)e->x[2], h = (uint32_t)e->x[3];
    if (s >= NVN_STAGES || slot >= NVN_SEPARATE_SLOTS)
        return nvn_vk_stop(r, "separate %s of stage %u slot %u", sampler ? "sampler" : "texture", s, slot);
    uint32_t at = (sampler ? NVN_BANK2_SEPARATE_SAMPLERS : NVN_BANK2_SEPARATE_TEXTURES) + 8u * slot;
    memcpy(r->st->bank2[s] + at, &h, 4);
    r->st->bank2_dirty |= 1u << s;
    r->st->separate_bound[s][sampler][slot / 32] |= 1u << (slot % 32);
    return RL_OK;
}

static void palette_seen(const uint8_t pal[16]);

bool nvn_shading_rate_khr_has(uint8_t rate) { return rate >= 5 && rate <= 11; }

bool nvn_khr_palette(const uint8_t pal[16], uint32_t supported, uint8_t lut[16])
{
    static const uint8_t codes[] = { 0, 4, 1, 5, 9, 6, 10 };
    for (unsigned i = 0; i < 16; i++) {
        uint8_t rate = pal[i];
        if (!nvn_shading_rate_khr_has(rate) || !(supported & (1u << rate)))
            return false;
        lut[i] = codes[rate - 5];
    }
    return true;
}

/**
 * @brief The shading-rate image runs on the host as on the console with VK_NV_shading_rate_image, whose palette
 * entries are the hardware's rate codes (NVIDIA's Ampere class header, open-gpu-doc clc797.h,
 * SET_VARIABLE_PIXEL_RATE_SHADING_INDEX_TO_RATE: 0 cull, 1 to 4 per sample, 5 one per pixel, 6 to 11 one per 2x1 to
 * 4x4 pixels, the order of VkShadingRatePaletteEntryNV). The image is the bound R8_UINT texture, one index per 16x16
 * pixels (the host checks its texel size is 16x16; inferred: the console's Ampere tile matches the 3090's). The
 * console picks the palette by viewport index or by the VPRS table index a program writes
 * (SET_VARIABLE_PIXEL_RATE_SHADING_TABLE_SELECT). The translated programs write no table index, which reads as 0
 * (inferred). In viewport mode each viewport instead gets its own palette. Without NV,
 * convert indices on the GPU when the KHR attachment supports the whole palette at this sample count; otherwise
 * keep full-rate shading and report the partial replay.
 */
int nvn_shading_rate_state(replay *r, nvn_gfx *st, uint32_t samples, uint32_t *on)
{
    *on = 0;
    st->shading.attachment = NULL;
    uint32_t active = st->shading.mode ? 1u : (2u << st->last_viewport) - 1u;
    if (!st->shading.image || !(st->shading.enabled & active))
        return RL_OK;
    uint8_t lut[16];
    if (!g.shading_rate_image) {
        if (!g.khr_rates[0])
            return RL_OK;
        /* KHR has one attachment for the pass, not one palette per viewport. */
        if ((st->shading.enabled & active) != active)
            return nvn_stats_mark(NVN_STATS_PARTIAL);
        for (uint32_t i = 1; i <= st->last_viewport && !st->shading.mode; i++)
            if (memcmp(st->shading.palette[0], st->shading.palette[i], sizeof st->shading.palette[0]))
                return nvn_stats_mark(NVN_STATS_PARTIAL);
        if (!samples || samples > 64 || !nvn_khr_palette(st->shading.palette[0], g.khr_rates[__builtin_ctz(samples)], lut))
            return nvn_stats_mark(NVN_STATS_PARTIAL);
    }
    if (NVN_OWNER("shading rate attachment"))
        return RL_PENDING;
    vimg *v = nvn_vk_image(r, st->shading.image);
    if (!v)
        return NVN_PENDING();
    if (!g.shading_rate_image) {
        if (!nvn_vk_refresh(r, v))
            return nvn_vk_stop(r, "cannot refresh KHR shading-rate indices");
        st->shading.grid = (VkExtent2D){ v->d.width, v->d.height };
        st->shading.attachment = nvn_vk_rate_attachment(r, v, lut);
        if (!st->shading.attachment)
            return nvn_vk_stop(r, "cannot convert R8_UINT indices to a KHR shading-rate attachment");
        *on = 2;
        return RL_OK;
    }
    VkImageView view = nvn_vk_rate_view(v);
    if (!view)
        return nvn_vk_stop(r, "shading-rate image 0x%llx is not a 2D R8_UINT texture the host can use as one",
                           (unsigned long long)st->shading.image);
    if (!nvn_vk_refresh(r, v))
        return nvn_vk_stop(r, "cannot refill shading-rate image 0x%llx from its storage",
                           (unsigned long long)st->shading.image);
    st->shading.view = view;
    *on = 1;
    return RL_OK;
}

void nvn_shading_rate_bind(const nvn_gfx *st)
{
    if (!g.shading_rate_image || NVN_OWNER("dynamic shading rate extension commands"))
        return; /* KHR rates are part of the pass, not dynamic NV state. */
    uint32_t count = st->last_viewport + 1u, entries[16][16];
    struct {
        uint32_t count;
        const uint32_t *entries;
    } pal[16];
    for (uint32_t i = 0; i < count; i++) {
        uint32_t slot = st->shading.mode ? 0 : i;
        for (uint32_t j = 0; j < 16; j++)
            entries[i][j] = st->shading.enabled & (1u << slot) ? st->shading.palette[slot][j] : 5u;
        pal[i].count = 16;
        pal[i].entries = entries[i];
    }
    g.bind_shading_rate_image(g.cb, st->shading.view, VK_IMAGE_LAYOUT_GENERAL);
    g.set_shading_rate_palette(g.cb, 0, count, pal);
}

/**
 * @brief nvnCommandBufferShadingRateImagePalette(NVNcommandBuffer *, int viewport, int count, const int *rates): the
 * driver packs a 16-entry palette of four-bit rates for the viewport, rates[0..count) then 5 (one invocation per pixel)
 * for the rest, all 5 and the palette off when rates is NULL. Draws use it through nvn_shading_rate_state.
 */
static int shading_rate_palette(replay *r, const nvn_cmd *e)
{
    nvn_gfx *st = r->st;
    uint32_t vp = (uint32_t)e->x[1] & 0xfu;
    int32_t n = (int32_t)e->x[2];
    const uint8_t *rates = nvn_cmd_bytes(r->s, e->x[3]);
    bool coarse = false;
    for (uint32_t i = 0; i < 16; i++) {
        uint8_t v = rates && (int32_t)i < n ? (uint8_t)(rl_ld32(rates, 4 * i) & 0xfu) : 5u;
        st->shading.palette[vp][i] = v;
        coarse |= v != 5u;
    }
    if (rates)
        st->shading.enabled |= (uint16_t)(1u << vp);
    else
        st->shading.enabled &= (uint16_t)~(1u << vp);
    uint8_t lut[16];
    if (vp == 0)
        st->shading.attachment = NULL;
    if (rates && coarse && !g.shading_rate_image && !nvn_khr_palette(st->shading.palette[vp], g.khr_rates[0], lut))
        nvn_stats_mark(NVN_STATS_PARTIAL);
    if (rates)
        palette_seen(st->shading.palette[vp]);
    return RL_OK;
}

/** @brief Logs each distinct palette once per run (up to 32): which rates the game uses, and which the host lacks. */
static void palette_seen(const uint8_t pal[16])
{
    static uint64_t seen[32];
    static uint32_t nseen;
    uint64_t key = 0;
    char text[64], *p = text;
    bool khr = true;
    for (uint32_t i = 0; i < 16; i++) {
        key = key << 4 | pal[i];
        p += snprintf(p, 4, "%x", pal[i]);
        khr = khr && nvn_shading_rate_khr_has(pal[i]);
    }
    for (uint32_t i = 0; i < nseen; i++)
        if (seen[i] == key)
            return;
    if (nseen == 32)
        return;
    seen[nseen++] = key;
    uint8_t lut[16];
    const char *host = g.shading_rate_image ? "applied exactly (VK_NV_shading_rate_image)"
                       : nvn_khr_palette(pal, g.khr_rates[0], lut) ? "supported (VK_KHR_fragment_shading_rate, 1 sample)"
                       : khr ? "not applied: every pixel is shaded; VK_KHR_fragment_shading_rate could give these rates"
                             : "not applied: every pixel is shaded; it has rates VK_KHR_fragment_shading_rate lacks";
    rl_log(RL_LOG_INFO, "nvn", "shading-rate palette %s (index 0 first): %s", text, host);
}

static int resolve_separate(replay *r, uint32_t s, uint8_t *textures, uint32_t ntex, uint32_t nsamp)
{
    nvn_gfx *st = r->st;
    for (uint32_t i = 0; i < ntex || i < nsamp; i++) {
        if (i < ntex && st->separate_bound[s][0][i / 32] & 1u << (i % 32)) {
            uint32_t handle, slot;
            memcpy(&handle, st->bank2[s] + NVN_BANK2_SEPARATE_TEXTURES + 8u * i, 4);
            int rc = nvn_texset_separate_texture(r, handle, &slot);
            if (rc != RL_OK)
                return rc;
            slot = slot == UINT32_MAX ? 0 : (handle & 0xfff00000u) | slot;
            memcpy(textures + 8u * i, &slot, 4);
        }
        if (i < nsamp && st->separate_bound[s][1][i / 32] & 1u << (i % 32)) {
            uint32_t handle;
            memcpy(&handle, st->bank2[s] + NVN_BANK2_SEPARATE_SAMPLERS + 8u * i, 4);
            int rc = nvn_texset_sampler(r, handle >> 20);
            if (rc != RL_OK)
                return rc;
        }
    }
    return RL_OK;
}

int nvn_separate_handles(replay *r, uint32_t s)
{
    return resolve_separate(r, s, r->st->bank2_host[s] + NVN_BANK2_SEPARATE_TEXTURES, NVN_SEPARATE_SLOTS,
                            NVN_SEPARATE_SLOTS);
}

int nvn_compute_resolve_separate(replay *r, uint8_t *c0, nvn_compute_handles h, uint32_t image_offset)
{
    uint32_t start = image_offset - 8 * (h.separate_textures + h.separate_samplers);
    return resolve_separate(r, NVN_STAGE_COMPUTE, c0 + start, h.separate_textures, h.separate_samplers);
}

/**
 * @brief nvnCommandBufferSetConservativeRasterMode(cb, mode, n): the driver (SDK 22.2.0, sdk 0x684470 of one game)
 * calls macro 0xe60 with p = (n & 0xf) << 16 | (mode 0: 0, mode 2: 0x1100, any other: 0x1110), and the macro writes
 * SET_CONSERVATIVE_RASTER_CONTROL = (p & ~0xf) | (current & 0xf), keeping the bloat (decoded from the driver's macro
 * code). By NVIDIA's Ampere class header (open-gpu-doc clc797.h): bits 10:8 the triangle snap mode, 14:12 the line and
 * point snap mode (0 post-snap, 1 pre-snap), bit 4 copy inner to outer, 19:16 the uncertainty region size, so mode 0
 * is post-snap and the others pre-snap.
 */
/**
 * @brief nvnCommandBufferSetGeometryProcessingMode(cb, mode) calls macro 0xe26 with the mode, then 0xed6 and 0xe3e
 * with 0 (one game's sdk 0x681400). Run on the driver's own macros over its device-init state (the xfb lane's MME
 * decoder): mode 0 writes nothing over the init state, the vertex pipeline; modes 1 and 2 set SET_MESH_CONTROL to 1
 * and SET_GS_MODE to 1, turn the vertex, tessellation and geometry pipeline shaders off (SET_PIPELINE_SHADER 0 to
 * 4), clear the post-VTG attribute skip masks and bind the stage constant buffer groups; 0xed6 writes
 * SET_OFFSET_RENDER_TARGET_INDEX 0 and 0xe3e SET_USER_CLIP_OP 0, both the init values, for every mode. relift picks
 * the pipeline by the draw command, so what the mode changes is which draws run: vertex draws in mode 0, mesh draws
 * in 1 and 2 (one game's frame trace: 1020 vertex draws all in mode 0, 49 mesh draws all in 1 or 2). A draw of the
 * other kind has the console run its stages with the pipeline off, which relift does not model, so it stops; any
 * other mode stops at its first draw.
 */
bool nvn_geometry_mode_draws(uint32_t mode, bool mesh)
{
    if (mode > 2)
        return false;
    static const nvn_stat_note pairing[2][2] = {
        { NVN_NOTE_VERTEX_IN_VERTEX, NVN_NOTE_VERTEX_IN_MESH },
        { NVN_NOTE_MESH_IN_VERTEX, NVN_NOTE_MESH_IN_MESH },
    };
    bool mesh_mode = mode != 0;
    nvn_stats_note(pairing[mesh][mesh_mode], 1);
    return mesh == mesh_mode;
}

uint32_t nvn_conservative_control(uint32_t cur, uint32_t mode, uint32_t n)
{
    uint32_t p = (n & 0xfu) << 16 | (mode == 0 ? 0u : mode == 2 ? 0x1100u : 0x1110u);
    return (p & ~0xfu) | (cur & 0xfu);
}

/**
 * @brief Post-snap is what VK_EXT_conservative_rasterization rasterizes; the uncertainty region size is not checked,
 * as it sizes the region around unsnapped vertices that only pre-snap rasterization uses (inferred from the class
 * header's grouping of the field with the snap modes; no capture compares two sizes in post-snap).
 */
bool nvn_conservative_control_is_post_snap(uint32_t control) { return (control & 0x7710u) == 0; }

uint32_t nvn_indirect_stride(bool indexed, int64_t stride)
{
    return stride ? (uint32_t)stride : indexed ? 20u : 16u;
}

void nvn_indirect_record(const uint8_t *rec, bool indexed, nvn_indirect_draw *out)
{
    out->count = indirect_word(rec);
    out->instances = indirect_word(rec + 4);
    out->first = indirect_word(rec + 8);
    out->base_vertex = indexed ? (int32_t)indirect_word(rec + 12) : 0;
    out->base_instance = indirect_word(rec + (indexed ? 16 : 12));
}

/** @brief nvn_draw_indirect_settle's outcomes since the start (nvn_draw_indirect_counts). */
static uint64_t ind_counts[3];
/** @brief Indirect draw commands (draw_indirect) since the start: the other callers of nvn_draw_indirect_settle. */
static uint64_t ind_cmds;

/**
 * @brief RELIFT_NVN_MIRROR_INDIRECT (on; 0 for the path before, RELIFT_NVN_AB can name it): an indirect draw's words in
 * a pool mirror wait for their writers alone (nvn_vk_reading_guest), not for a submit of everything and its wait.
 */
static bool mirror_indirect_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_MIRROR_INDIRECT", &on, &is_ab) > 0;
}

bool nvn_draw_indirect_settle(replay *r, uint64_t guest, uint64_t size)
{
    if (!nvn_worker_read(guest, size))
        return false;
    int k = 0;
    bool mirror = nvn_mirror_guest(guest, size);
    if (!nvn_counters_report_due(guest, size) && !nvn_vk_recording_writes(guest, size) &&
        (!mirror || mirror_indirect_on()))
        k = nvn_vk_pending_write(guest, size) ? 1 : 2;
    /* k 1: only batches already submitted may write the bytes; waiting for them leaves the batch being recorded open.
     * Bytes in a pool mirror are read as other mirrored CPU reads are (nvn_vk_reading_guest): their writers are waited
     * for and the device's bytes a readback still owes land, with no submit of the batch being recorded. */
    bool ok = k == 2 && !mirror ? true : k ? nvn_vk_reading_guest(guest, size) : nvn_vk_flush(r);
    /* Waiting for the writer leaves on-demand pages inaccessible. Resolve small argument blocks now,
     * without a signal on the first load. Don't walk the holes of a large strided multi-draw. */
    if (ok && mirror && size <= 20) {
        if (nvn_vk_range_worker()) {
            if (nvn_mirror_on_demand()) {
                nvn_vk_range_fail("resolve indirect mirror pages");
                return false;
            }
        } else
            nvn_mirror_resolve(guest, size);
    }
    if (ok)
        nvn_stat_add(&ind_counts[k], 1);
    return ok;
}

#ifdef RL_CHECKS
static void (*test_indirect_watch)(uint32_t instances, uint32_t first);
void nvn_draw_indirect_watch_for_test(void (*hook)(uint32_t instances, uint32_t first))
{
    __atomic_store_n(&test_indirect_watch, hook, __ATOMIC_RELEASE);
}
#endif

void nvn_draw_indirect_counts(uint64_t out[3])
{
    for (int i = 0; i < 3; i++)
        out[i] = __atomic_load_n(&ind_counts[i], __ATOMIC_RELAXED);
}

void nvn_draw_indirect_report(double frames)
{
    static uint64_t was[3], cmds_was;
    uint64_t now[3], cmds = __atomic_load_n(&ind_cmds, __ATOMIC_RELAXED);
    nvn_draw_indirect_counts(now);
    if (frames > 0 && (now[0] + now[1] + now[2] != was[0] + was[1] + was[2] || cmds != cmds_was))
        rl_log(RL_LOG_INFO, "nvn",
               "indirect draw reads per present: %.1f submitted and waited, %.1f waited for batches in flight, %.1f "
               "read at once; %.1f of them from indirect draw commands, the rest from a DrawTransformFeedback's "
               "control words",
               (double)(now[0] - was[0]) / frames, (double)(now[1] - was[1]) / frames,
               (double)(now[2] - was[2]) / frames, (double)(cmds - cmds_was) / frames);
    memcpy(was, now, sizeof was);
    cmds_was = cmds;
}

static int try_vertex_indirect(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t index,
                               uint64_t args, uint64_t count, uint32_t max, uint32_t stride, const char **reason)
{
    const nvn_gfx *st = r->st;
    uint32_t size = indexed ? 20u : 16u;
    const char *why = !max ? "empty" : max > g.max_draw_indirect ? "device-limit" :
        !g.indirect_first_instance ? "first-instance" : nvn_vk_range_worker() ? "range-worker" :
        max > 1 && !g.multi_draw_indirect ? "multi-draw" : count && !g.draw_indirect_count ? "device-count" :
        count && (stride < size || stride % 4) ? "stride" : indexed && (itype < 1 || itype > 2) ? "index-type" :
        st->xfb.on || st->xfb.bc.on ? "feedback" : st->counting ? "counting" : st->depth_bounds ? "depth-bounds" :
        nvn_trace_active ? "trace" : nvn_objmotion_on() ? "object-motion" : nvn_pool_use_on() ? "pool-use" :
        st->ncolor == 1 && nvn_motion_ui_active(st->color[0].v) ? "motion-ui" : nvn_prim_expands(mode) ? "primitive" : NULL;
    if (why) {
        *reason = why;
        return DRAW_INDIRECT_CPU;
    }
    uint64_t bytes = (uint64_t)(max - 1) * stride + size;
    uint64_t ag = nvn_gpu_guest(args), cg = count ? nvn_gpu_guest(count) : 0;
    why = !nvn_vk_unsettled(ag, bytes) && (!count || !nvn_vk_unsettled(cg, 4)) ? "settled" :
        nvn_counters_report_due(ag, bytes) || (count && nvn_counters_report_due(cg, 4)) ? "counter-report" :
        !nvn_gpu_mapped(args, bytes) || (count && !nvn_gpu_mapped(count, 4)) ? "unmapped" : NULL;
    if (why) {
        *reason = why;
        return DRAW_INDIRECT_CPU;
    }
    vertex_indirect ind = { .max = max, .stride = count ? stride : size };
    ind.buf = nvn_draw_pool_span(args, bytes, 4, &ind.off);
    *reason = "argument-buffer";
    if (!ind.buf)
        return DRAW_INDIRECT_CPU;
    *reason = "count-buffer";
    if (count && (!(indexed ? g.fns.f[VKG_vkCmdDrawIndexedIndirectCount] : g.fns.f[VKG_vkCmdDrawIndirectCount]) ||
                  !(ind.cnt = nvn_draw_pool_span(count, 4, 4, &ind.count_off))))
        return DRAW_INDIRECT_CPU;
    *reason = "unsaved";
    if (nvn_vk_unsaved_over(ag, bytes, NULL, 0) || (count && nvn_vk_unsaved_over(cg, 4, NULL, 0)))
        return DRAW_INDIRECT_CPU;
    *reason = "index-buffer";
    if (indexed && (!nvn_gpu_mapped(index, 1u << itype) ||
                    !(ind.index = nvn_draw_pool_span(index, 1u << itype, 1u << itype, &ind.index_off))))
        return DRAW_INDIRECT_CPU;
    *reason = "draw-state";
    nvn_memrep_bind(args, bytes, RL_GPUMEM_LOAD);
    if (count)
        nvn_memrep_bind(count, 4, RL_GPUMEM_LOAD);
    r->depth_storage_graphics = true;
    int rc = draw_record_one(r, mode, indexed, itype, index, 0, 0, 0, args, 0, NULL, &ind);
    r->depth_storage_graphics = false;
    return rc == DRAW_INDIRECT_CPU ? rc : nvn_untile_depth_commit(r, rc);
}

/**
 * @brief nvnCommandBufferDrawArraysIndirect(cb, mode, indirect), DrawElementsIndirect(cb, mode, type, index, indirect),
 * MultiDrawArraysIndirectCount(cb, mode, indirect, parameter, max, stride) and MultiDrawElementsIndirectCount(cb, mode,
 * type, index, indirect, parameter, max, stride). The records at the GPU address indirect are the GL indirect commands
 * NVN takes (NVNdrawArraysIndirectData: count, instance count, first, base instance; NVNdrawElementsIndirectData: count,
 * instance count, first index, base vertex, base instance), stride bytes apart (0: packed, 16 or 20 bytes); the multi
 * forms draw the smaller of max and the u32 at parameter. The GPU reads them when the draw runs, after the work before
 * it (which may write them), so the replay waits for the work that may write them first (nvn_draw_indirect_settle),
 * then draws each record as the direct draw with the same values: first index i reads the index buffer from index +
 * i * the index size. Records or a count outside one memory pool stop, naming what holds the address.
 */
static int draw_indirect(replay *r, uint32_t mode, bool indexed, uint32_t itype, uint64_t index, uint64_t indirect,
                         uint64_t count_addr, uint32_t max, uint64_t stride_in)
{
    nvn_gfx *st = r->st;
    nvn_stat_add(&ind_cmds, 1);
    uint32_t stride = nvn_indirect_stride(indexed, (int64_t)stride_in);
    uint32_t size = indexed ? 20u : 16u;
    const char *reason;
    int device = try_vertex_indirect(r, mode, indexed, itype, index, indirect, count_addr, max, stride, &reason);
    if (device != DRAW_INDIRECT_CPU)
        return device;
    bool diag = nvn_deferred_now && nvn_deferred_now->indirect && !nvn_vk_range_worker();
    bool pending = diag && max && nvn_vk_unsettled(nvn_gpu_guest(indirect), (uint64_t)(max - 1) * stride + size);
    uint32_t n = max;
    if (count_addr) {
        if (!nvn_gpu_mapped(count_addr, 4)) {
            char where[512];
            nvn_gpu_describe(count_addr, where, sizeof where);
            return nvn_vk_stop(r, "an indirect draw's count at 0x%llx is in no pool: %s",
                               (unsigned long long)count_addr, where);
        }
        if (!nvn_draw_indirect_settle(r, nvn_gpu_guest(count_addr), 4))
            return nvn_vk_stop(r, "the host device failed a submit");
        const uint8_t *word = nvn_rd("indirect draw count", r->mem, nvn_gpu_guest(count_addr), 4);
        if (!word)
            return RL_PENDING;
        uint32_t c = indirect_word(word);
        n = c < max ? c : max;
    }
    if (n && !nvn_gpu_mapped(indirect, (uint64_t)(n - 1) * stride + size)) {
        char where[512];
        nvn_gpu_describe(indirect, where, sizeof where);
        return nvn_vk_stop(r, "an indirect draw's %u records of %u bytes at 0x%llx are in no one pool: %s", n, stride,
                           (unsigned long long)indirect, where);
    }
    if (n && !nvn_draw_indirect_settle(r, nvn_gpu_guest(indirect), (uint64_t)(n - 1) * stride + size))
        return nvn_vk_stop(r, "the host device failed a submit");
    for (uint32_t i = 0; i < n; i++) {
        nvn_indirect_draw rec;
        const uint8_t *p = nvn_rd("indirect draw record", r->mem, nvn_gpu_guest(indirect + (uint64_t)i * stride), size);
        if (!p)
            return RL_PENDING;
        nvn_indirect_record(p, indexed, &rec);
#ifdef RL_CHECKS
        void (*watch)(uint32_t, uint32_t) = __atomic_load_n(&test_indirect_watch, __ATOMIC_ACQUIRE);
        if (watch) {
            if (NVN_OWNER("indirect draw observation"))
                return RL_PENDING;
            watch(rec.instances, rec.first);
        }
#endif
        indirect_read observed;
        if (diag) {
            observed.guest = (uint64_t)(p - r->mem);
            observed.seq = nvn_indirect_sequence();
            observed.size = size;
            observed.ordinal = i;
            observed.stride = stride;
            observed.multi = count_addr != 0;
            observed.pending = pending;
            observed.fallback = reason;
            observed.words[0] = rec.count;
            observed.words[1] = rec.instances;
            observed.words[2] = rec.first;
            observed.words[3] = indexed ? (uint32_t)rec.base_vertex : rec.base_instance;
            observed.words[4] = rec.base_instance;
        }
        if (!rec.instances || !rec.count)
            continue;
        st->inst_base = rec.base_instance;
        st->inst_count = rec.instances;
        uint64_t args = indirect + (uint64_t)i * stride;
        if (diag)
            active_read = &observed;
        int rc = indexed ? draw_record(r, mode, true, itype, index, rec.base_vertex, 0, rec.count, args, rec.first)
                         : draw_record(r, mode, false, 0, 0, 0, rec.first, rec.count, args, 0);
        if (diag)
            active_read = NULL;
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

/**
 * @brief nvnCommandBufferSetDepthBounds(NVNcommandBuffer *, NVNboolean enable, float n, float f): with the test on, a
 * fragment whose depth target already holds a value outside [n, f] is discarded, the test Vulkan's depth bounds test
 * makes (the stored value, not the fragment's). The range goes to the host clamped to [0, 1], which Vulkan requires
 * without VK_EXT_depth_range_unrestricted; stored depth is in [0, 1] there, so the result is the same. A draw with no
 * depth target passes the test, as in Vulkan.
 */
static int set_depth_bounds(nvn_gfx *st, const nvn_cmd *e)
{
    st->depth_bounds = (e->x[1] & 0xff) != 0;
    memcpy(&st->depth_bounds_range[0], &e->d[0], 4);
    memcpy(&st->depth_bounds_range[1], &e->d[1], 4);
    return RL_OK;
}

/** @brief Clamp an indexed update and keep earlier slots active on subsequent partial updates. */
static uint32_t viewport_range(nvn_gfx *st, uint32_t first, uint32_t count)
{
    if (first >= 16 || !count)
        return 0;
    if (count > 16 - first)
        count = 16 - first;
    uint32_t last = first + count - 1;
    if (last > st->last_viewport)
        st->last_viewport = (uint16_t)last;
    return count;
}

/* The only draw handlers shared by serial and speculative dispatch. */
int nvn_draw_range_cmd(replay *r, const nvn_cmd *e)
{
    nvn_gfx *st = r->st;
    switch (e->op) {
    case NVN_CMD_SET_VIEWPORT:
        for (int i = 0; i < 4; i++)
            st->viewports[0][i] = (float)(int32_t)e->x[1 + i];
        return RL_OK;
    case NVN_CMD_SET_RENDER_ENABLE:
        st->render_mode = (e->x[1] & 0xff) ? NVN_RENDER_ALWAYS : NVN_RENDER_NEVER;
        return RL_OK;
    case NVN_CMD_SET_RENDER_ENABLE_CONDITIONAL:
        if ((uint32_t)e->x[1] > 1)
            return nvn_stats_mark(NVN_STATS_IGNORED);
        st->render_mode = (uint32_t)e->x[1] == 0 ? NVN_RENDER_IF_EQUAL : NVN_RENDER_IF_NOT_EQUAL;
        st->render_addr = e->x[2];
        return RL_OK;
    case NVN_CMD_DRAW_MESH_TASKS:
        return draw_mesh(r, (uint32_t)e->x[1], (uint32_t)e->x[2], NULL);
    case NVN_CMD_DRAW_MESH_TASKS_INDIRECT:
        return draw_mesh_indirect(r, e->x[1], 0, 1, 8);
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT:
        return draw_mesh_indirect(r, e->x[1], 0, (uint32_t)e->x[2], (uint32_t)e->x[3]);
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT:
        return draw_mesh_indirect(r, e->x[1], e->x[2], (uint32_t)e->x[3], (uint32_t)e->x[4]);
    case NVN_CMD_DRAW_ARRAYS:
        st->inst_base = 0;
        st->inst_count = 1;
        return draw(r, (uint32_t)e->x[1], false, 0, 0, 0, (uint32_t)e->x[2], (uint32_t)e->x[3]);
    case NVN_CMD_DRAW_ARRAYS_INSTANCED:
        st->inst_base = (uint32_t)e->x[4];
        st->inst_count = (uint32_t)e->x[5];
        return st->inst_count ? draw(r, (uint32_t)e->x[1], false, 0, 0, 0, (uint32_t)e->x[2], (uint32_t)e->x[3]) : RL_OK;
    case NVN_CMD_DRAW_ELEMENTS:
        st->inst_base = 0;
        st->inst_count = 1;
        return draw(r, (uint32_t)e->x[1], true, (uint32_t)e->x[2], e->x[4], 0, 0, (uint32_t)e->x[3]);
    case NVN_CMD_DRAW_ELEMENTS_BASE_VERTEX:
        st->inst_base = 0;
        st->inst_count = 1;
        return draw(r, (uint32_t)e->x[1], true, (uint32_t)e->x[2], e->x[4], (int32_t)e->x[5], 0, (uint32_t)e->x[3]);
    case NVN_CMD_DRAW_ARRAYS_INDIRECT:
        return draw_indirect(r, (uint32_t)e->x[1], false, 0, 0, e->x[2], 0, 1, 0);
    case NVN_CMD_DRAW_ELEMENTS_INDIRECT:
        return draw_indirect(r, (uint32_t)e->x[1], true, (uint32_t)e->x[2], e->x[3], e->x[4], 0, 1, 0);
    case NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT:
        return draw_indirect(r, (uint32_t)e->x[1], false, 0, 0, e->x[2], e->x[3], (uint32_t)e->x[4], e->x[5]);
    case NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT:
        return draw_indirect(r, (uint32_t)e->x[1], true, (uint32_t)e->x[2], e->x[3], e->x[4], e->x[5],
                             (uint32_t)e->x[6], e->x[7]);
    case NVN_CMD_DRAW_ELEMENTS_INSTANCED:
        st->inst_base = (uint32_t)e->x[6];
        st->inst_count = (uint32_t)e->x[7];
        return st->inst_count ? draw(r, (uint32_t)e->x[1], true, (uint32_t)e->x[2], e->x[4], (int32_t)e->x[5], 0,
                                     (uint32_t)e->x[3])
                              : RL_OK;
    default:
        return NVN_UNHANDLED;
    }
}

typedef struct texture_rect_push {
    float dst[4], src[4];
    uint32_t image, sampler;
} texture_rect_push;

typedef struct texture_rect_stage {
    texture_rect_push push;
    uint32_t handle;
} texture_rect_stage;

static int stage_draw_texture(replay *r, void *user)
{
    texture_rect_stage *stage = user;
    uint32_t kind, dim;
    int rc = nvn_texset_bind(r, stage->handle, &kind, &dim, &stage->push.image);
    if (rc != RL_OK)
        return rc;
    if (kind || dim != 1)
        return nvn_vk_stop(r, "DrawTexture needs a floating-point 2D texture (kind %u, dimension %u)", kind, dim);
    return RL_OK;
}

static nvn_shader_id rect_shader(const uint32_t *words, size_t size)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size, .pCode = words };
    VkShaderModule shader;
    if (VK(vkCreateShaderModule)(g.dev, &info, NULL, &shader) != VK_SUCCESS)
        return 0;
    nvn_shader_id id = nvn_module_wrap(shader);
    if (!id)
        VK(vkDestroyShaderModule)(g.dev, shader, NULL);
    return id;
}

static bool rect_modules(nvn_shader_id *ids)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static nvn_shader_id vertex, fragment;
    pthread_mutex_lock(&lock);
    if (!vertex)
        vertex = rect_shader(nvn_rect_vert_spv, sizeof nvn_rect_vert_spv);
    if (!fragment)
        fragment = rect_shader(nvn_rect_frag_spv, sizeof nvn_rect_frag_spv);
    ids[0] = vertex;
    ids[1] = fragment;
    pthread_mutex_unlock(&lock);
    return ids[0] && ids[1];
}

static bool rect_argument(const nvn_cmdset *s, uint64_t arg, float dst[4])
{
    uint64_t size = 4 * sizeof *dst;
    if (!s || s->nbytes < size || (arg & ~NVN_SNAP) > s->nbytes - size)
        return false;
    const void *data = nvn_cmd_bytes(s, arg);
    if (!data)
        return false;
    memcpy(dst, data, size);
    return isfinite(dst[0]) && isfinite(dst[1]) && isfinite(dst[2]) && isfinite(dst[3]);
}

static int draw_texture_rect(replay *r, const nvn_cmd *e)
{
    bool run;
    int rc = nvn_draw_render_enabled_gpu(r, &run);
    if (rc != RL_OK || !run)
        return rc;
    texture_rect_stage rect = { .handle = (uint32_t)e->x[1] };
    rect.push.sampler = rect.handle >> 20;
    if (!rect_argument(r->s, e->x[2], rect.push.dst) || !rect_argument(r->s, e->x[3], rect.push.src))
        return nvn_vk_stop(r, "DrawTexture needs two finite rectangles");
    if (rect.push.dst[0] == rect.push.dst[2] || rect.push.dst[1] == rect.push.dst[3])
        return RL_OK;
    pipe_key key = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP };
    if (!layouts() || !rect_modules(key.mods))
        return nvn_vk_stop(r, "cannot prepare the DrawTexture shaders and pipeline layout");
    rc = nvn_draw_fixed_state(r, &key);
    if (rc != RL_OK)
        return rc;
    key.cull = VK_CULL_MODE_NONE;
    key.polygon = VK_POLYGON_MODE_FILL;
    key.primitive_restart = key.bias_enable = 0;
    key.last_viewport = 0;
    key.viewport_swizzle = NVN_VIEWPORT_SWIZZLE_IDENTITY;
    if (r->st->depth_bounds && !g.depth_bounds && key.depth != VK_FORMAT_UNDEFINED && !key.rasterizer_discard)
        return nvn_vk_stop(r, "DrawTexture depth bounds require native depth bounds testing");
    VkPipeline pipe = nvn_pipe_graphics(&key);
    if (!pipe)
        return nvn_vk_stop(r, "cannot create the DrawTexture pipeline: %s", nvn_pipe_why());
    rc = nvn_vk_stage(r, stage_draw_texture, &rect, "DrawTexture");
    if (rc == RL_OK)
        rc = nvn_counters_prepare(r);
    if (rc != RL_OK)
        return rc;
    nvn_vk_pass_next_writes(1u | ((key.depth_write || key.stencil_test) ? 1u << MAX_RT : 0));
    VkRect2D area;
    if (!nvn_vk_begin_rendering(r, &area))
        return stop_no_targets(r);
    uint32_t counted = nvn_counters_begin_draw(r->st, 0, false, false);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    nvn_pipe_set_dynamic(g.cb, &key);
    if (key.shading_rate)
        nvn_shading_rate_bind(r->st);
    apply_dynamic_state(r, area, &key, true, nvn_device_origin_mode());
    nvn_motion_native_area(&area);
    bool upper_left = nvn_device_origin_mode() == NVN_ORIGIN_UPPER_LEFT;
    for (unsigned i = 0; i < 4; i += 2) {
        rect.push.dst[i] = 2.0f * (rect.push.dst[i] / (float)area.extent.width) - 1.0f;
        float y = 2.0f * (rect.push.dst[i + 1] / (float)area.extent.height) - 1.0f;
        rect.push.dst[i + 1] = upper_left ? y : -y;
    }
    VkDescriptorSet textures = nvn_texset();
    nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 2, 1, &textures);
    nvn_cmd_push(d.layout, FIXED_STAGES, sizeof rect.push, &rect.push);
    nvn_cond_begin(r->st);
    VK(vkCmdDraw)(g.cb, 4, 1, 0, 0);
    nvn_cond_end(r->st);
    nvn_vk_pass_drew(NULL, NULL, 4);
    nvn_texset_uses_recorded();
    nvn_counters_end(counted);
    return RL_OK;
}

int nvn_draw_cmd(replay *r, const nvn_cmd *e)
{
    nvn_gfx *st = r->st;
    switch (e->op) {
    case NVN_CMD_DRAW_TEXTURE:
        return draw_texture_rect(r, e);
    case NVN_CMD_BIND_UNIFORM_BUFFERS:
    case NVN_CMD_BIND_STORAGE_BUFFERS:
    case NVN_CMD_BIND_VERTEX_BUFFERS:
    case NVN_CMD_BIND_TEXTURES:
    case NVN_CMD_BIND_IMAGES:
    case NVN_CMD_BIND_SEPARATE_TEXTURES:
    case NVN_CMD_BIND_SEPARATE_SAMPLERS:
        return bind_many(r, e);
    case NVN_CMD_BIND_TEXTURES_DEFERRED:
    case NVN_CMD_BIND_IMAGES_DEFERRED:
    case NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED:
    case NVN_CMD_BIND_SEPARATE_SAMPLERS_DEFERRED:
    case NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED:
    case NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED:
        return bind_deferred(r, e);
    case NVN_CMD_BIND_SEPARATE_TEXTURE:
    case NVN_CMD_BIND_SEPARATE_SAMPLER:
        return bind_separate(r, e);
    case NVN_CMD_BIND_PROGRAM:
        return bind_program(r, e);
    case NVN_CMD_BIND_UNIFORM_BUFFER: {
        uint32_t s = (uint32_t)e->x[1], slot = (uint32_t)e->x[2];
        if (s >= NVN_STAGES || slot >= NVN_UBO_SLOTS)
            return nvn_vk_stop(r, "uniform buffer of stage %u slot %u", s, slot);
        st->ubo[s][slot].addr = e->x[3];
        st->ubo[s][slot].size = e->x[4];
        return RL_OK;
    }
    case NVN_CMD_BIND_TEXTURE: {
        uint32_t s = (uint32_t)e->x[1], slot = (uint32_t)e->x[2], h = (uint32_t)e->x[3];
        if (s >= NVN_STAGES || NVN_BANK2_TEXTURES + 8u * slot + 4 > NVN_BANK2_BYTES)
            return nvn_vk_stop(r, "texture of stage %u slot %u", s, slot);
        memcpy(st->bank2[s] + NVN_BANK2_TEXTURES + 8u * slot, &h, 4);
        st->bank2_dirty |= 1u << s;
        return RL_OK;
    }
    case NVN_CMD_BIND_STORAGE_BUFFER: {
        uint32_t s = (uint32_t)e->x[1], slot = (uint32_t)e->x[2];
        if (s >= NVN_STAGES)
            return nvn_vk_stop(r, "storage buffer of stage %u", s);
        if (slot >= NVN_STORAGE_SLOTS)
            return nvn_vk_stop(r, "storage buffer slot %u", slot);
        if (s == NVN_STAGE_COMPUTE) {
            st->storage[slot].addr = e->x[3];
            st->storage[slot].size = e->x[4];
        } else {
            st->gstorage[s][slot].addr = e->x[3];
            st->gstorage[s][slot].size = e->x[4];
        }
        return RL_OK;
    }
    case NVN_CMD_BIND_IMAGE: {
        uint32_t s = (uint32_t)e->x[1], slot = (uint32_t)e->x[2];
        if (s >= NVN_STAGES)
            return nvn_vk_stop(r, "image of stage %u", s);
        if (slot >= NVN_IMAGE_SLOTS)
            return nvn_vk_stop(r, "image slot %u", slot);
        if (s == NVN_STAGE_COMPUTE) {
            st->image[s][slot] = (uint32_t)e->x[3];
        } else {
            uint32_t h = (uint32_t)e->x[3];
            memcpy(st->bank2[s] + NVN_BANK2_IMAGES + 8u * slot, &h, 4);
            st->bank2_dirty |= 1u << s;
        }
        return RL_OK;
    }
    case NVN_CMD_DISPATCH_COMPUTE:
        return dispatch(r, (uint32_t)e->x[1], (uint32_t)e->x[2], (uint32_t)e->x[3]);
    case NVN_CMD_DISPATCH_COMPUTE_INDIRECT:
        return dispatch_indirect(r, e->x[1]);
    case NVN_CMD_BIND_VERTEX_BUFFER: {
        uint32_t i = (uint32_t)e->x[1];
        if (i >= NVN_VERTEX_BUFFERS)
            return nvn_vk_stop(r, "vertex buffer %u", i);
        st->vb[i].addr = e->x[2];
        st->vb[i].size = e->x[3];
        return RL_OK;
    }
    case NVN_CMD_BIND_VERTEX_ATTRIB_STATE:
        st->nattribs = (uint32_t)e->x[1] > NVN_VERTEX_ATTRIBS ? NVN_VERTEX_ATTRIBS : (uint32_t)e->x[1];
        nvn_vertex_attribs_bound(&st->attrib_state, &st->attrib_constant, st->nattribs);
        return st->nattribs ? keep_stamped(r, e, 2, st->attribs[0], 4, st->nattribs, st->gen_attribs, NULL) : RL_OK;
    case NVN_CMD_BIND_VERTEX_STREAM_STATE:
        st->nstreams = (uint32_t)e->x[1] > NVN_VERTEX_BUFFERS ? NVN_VERTEX_BUFFERS : (uint32_t)e->x[1];
        nvn_vertex_streams_bound(&st->stream_state, st->nstreams);
        return st->nstreams ? keep_stamped(r, e, 2, st->streams[0], 8, st->nstreams, st->gen_streams, NULL) : RL_OK;
    case NVN_CMD_BIND_DEPTH_STENCIL_STATE:
        return keep_stamped(r, e, 1, st->depth_stencil, 8, 1, &st->gen_depth_stencil, &st->have_depth_stencil);
    case NVN_CMD_BIND_COLOR_STATE:
        return keep_stamped(r, e, 1, st->color_state, 4, 1, &st->gen_color_state, &st->have_color_state);
    case NVN_CMD_BIND_CHANNEL_MASK_STATE:
        return keep_stamped(r, e, 1, st->channel_mask, 4, 1, &st->gen_channel_mask, &st->have_channel_mask);
    case NVN_CMD_BIND_POLYGON_STATE:
        return keep_stamped(r, e, 1, st->polygon, 4, 1, &st->gen_polygon, &st->have_polygon);
    case NVN_CMD_BIND_MULTISAMPLE_STATE:
        return keep_stamped(r, e, 1, st->multisample, 24, 1, &st->gen_multisample, &st->have_multisample);
    case NVN_CMD_BIND_BLEND_STATE: {
        uint8_t b[8];
        uint64_t t = 0;
        int rc = keep(r, e, 1, b, 8, NULL);
        if (rc == RL_OK)
            rc = nvn_vk_getter(r, "nvnBlendStateGetBlendTarget", b, 8, NULL, 0, 0, NULL, &t);
        if (rc != RL_OK)
            return rc;
        if ((uint32_t)t >= MAX_RT)
            return nvn_vk_stop(r, "blend state for target %u", (uint32_t)t);
        rl_gen_store(&shadow_clock, &st->gen_blend[(uint32_t)t], st->blend[(uint32_t)t], b, 8);
        st->have_blend[(uint32_t)t] = true;
        return RL_OK;
    }
    case NVN_CMD_SET_VIEWPORTS: {
        uint32_t first = (uint32_t)e->x[1], n = (uint32_t)e->x[2];
        const float *v = nvn_cmd_bytes(r->s, e->x[3]);
        n = v ? viewport_range(st, first, n) : 0;
        for (uint32_t i = 0; i < n; i++)
            memcpy(st->viewports[first + i], v + 4 * i, 16);
        return RL_OK;
    }
    case NVN_CMD_PUSH_COMPUTE_CONSTANTS:
    case NVN_CMD_PUSH_GRAPHICS_CONSTANTS: {
        bool compute = e->op == NVN_CMD_PUSH_COMPUTE_CONSTANTS;
        uint32_t slot = compute ? (uint32_t)e->x[1] : (uint32_t)e->x[1] & 7u, off = (uint32_t)e->x[2];
        uint32_t size = (uint32_t)e->x[3] < NVN_PUSH_BYTES ? (uint32_t)e->x[3] & ~3u : NVN_PUSH_BYTES;
        const uint8_t *data = nvn_cmd_bytes(r->s, e->x[4]);
        if (slot >= (compute ? NVN_PUSH_SLOTS : NVN_GFX_PUSH_SLOTS) || off % 4 || off + size > NVN_PUSH_BYTES)
            return nvn_vk_stop(r, "%s of %u bytes at offset %u into slot %u", nvn_cmd_name(e->op), size, off, slot);
        if (size && !data)
            return nvn_vk_stop(r, "%s without its data", nvn_cmd_name(e->op));
        uint8_t *dst = compute ? st->push[NVN_STAGE_COMPUTE][slot] : st->gfx_push[slot];
        if (size)
            memcpy(dst + off, data, size);
        if (compute)
            st->push_used[NVN_STAGE_COMPUTE] |= 1u << slot;
        else
            st->gfx_push_used |= 1u << slot;
        return RL_OK;
    }
    case NVN_CMD_SET_COMPUTE_OVERLAP_MODE:
        st->compute_overlap = (uint32_t)e->x[1];
        return RL_OK;
    case NVN_CMD_SET_DEPTH_CLAMP:
        st->depth_clamp = (e->x[1] & 0xff) != 0;
        return RL_OK;
    case NVN_CMD_SET_DEPTH_RANGE:
        for (int i = 0; i < 2; i++)
            memcpy(&st->depth_ranges[0][i], &e->d[i], 4);
        return RL_OK;
    case NVN_CMD_SET_DEPTH_RANGES: {
        uint32_t first = (uint32_t)e->x[1], n = (uint32_t)e->x[2];
        const float *v = nvn_cmd_bytes(r->s, e->x[3]);
        n = v ? viewport_range(st, first, n) : 0;
        for (uint32_t i = 0; i < n; i++)
            memcpy(st->depth_ranges[first + i], v + 2 * i, 8);
        return RL_OK;
    }
    case NVN_CMD_SET_SCISSORS: {
        uint32_t first = (uint32_t)e->x[1], n = (uint32_t)e->x[2];
        const int32_t *v = nvn_cmd_bytes(r->s, e->x[3]);
        n = v ? viewport_range(st, first, n) : 0;
        for (uint32_t i = 0; i < n; i++) {
            st->scissor_mask |= (uint16_t)(1u << (first + i));
            st->scissors[first + i] = (VkRect2D){ { v[4 * i], v[4 * i + 1] },
                                                  { (uint32_t)v[4 * i + 2], (uint32_t)v[4 * i + 3] } };
        }
        if (v && first == 0 && n) {
            st->scissor = st->scissors[0];
            st->scissor_set = true;
        }
        return RL_OK;
    }
    case NVN_CMD_SET_STENCIL_VALUE_MASK:
        faces((uint32_t)e->x[1], (uint32_t)e->x[2], st->stencil_value_mask);
        return RL_OK;
    case NVN_CMD_SET_STENCIL_MASK:
        faces((uint32_t)e->x[1], (uint32_t)e->x[2], st->stencil_mask);
        return RL_OK;
    case NVN_CMD_SET_STENCIL_REF:
        faces((uint32_t)e->x[1], (uint32_t)e->x[2], st->stencil_ref);
        return RL_OK;
    case NVN_CMD_SET_DEPTH_BOUNDS:
        return set_depth_bounds(st, e);
    case NVN_CMD_SET_CONSERVATIVE_RASTER_MODE:
        st->conservative_control = nvn_conservative_control(st->conservative_control, (uint32_t)e->x[1], (uint32_t)e->x[2]);
        return RL_OK;
    case NVN_CMD_SET_POLYGON_OFFSET_CLAMP:
        for (int i = 0; i < 3; i++)
            memcpy(&st->polygon_offset[i], &e->d[i], 4);
        return RL_OK;
    case NVN_CMD_SET_PRIMITIVE_RESTART:
        st->primitive_restart = (e->x[1] & 0xff) != 0;
        st->restart_index = (uint32_t)e->x[2];
        if (st->primitive_restart) {
            if (NVN_OWNER("primitive restart statistics"))
                return RL_PENDING;
            nvn_stats_restart(st->restart_index);
        }
        return RL_OK;
    case NVN_CMD_SET_RASTERIZER_DISCARD:
        st->rasterizer_discard = (e->x[1] & 0xff) != 0;
        return RL_OK;
    case NVN_CMD_SET_SUBPIXEL_PRECISION_BIAS:
        if ((uint32_t)e->x[1] > 8 || (uint32_t)e->x[2] > 8)
            return nvn_vk_stop(r, "invalid conservative raster precision bias (%u,%u)", (uint32_t)e->x[1], (uint32_t)e->x[2]);
        st->subpixel_x = (uint32_t)e->x[1];
        st->subpixel_y = (uint32_t)e->x[2];
        return RL_OK;
    case NVN_CMD_SET_CONSERVATIVE_RASTER_ENABLE:
        st->conservative_raster = (e->x[1] & 0xff) != 0;
        return RL_OK;
    case NVN_CMD_SET_CONSERVATIVE_RASTER_DILATE: {
        float v;
        memcpy(&v, &e->d[0], 4);
        float q = ceilf(v * 4.0f);
        st->conservative_dilate = q >= 3.0f ? 3u : q > 0.0f ? (uint32_t)q : 0u;
        return RL_OK;
    }
    case NVN_CMD_SET_SAMPLE_MASK:
        st->sample_mask = (uint32_t)e->x[1] & 0xffffu;
        return RL_OK;
    case NVN_CMD_SET_ALPHA_REF:
        memcpy(&st->alpha_ref, &e->d[0], 4);
        return RL_OK;
    case NVN_CMD_SET_POINT_SIZE:
        memcpy(&st->point_size, &e->d[0], 4);
        return RL_OK;
    case NVN_CMD_SET_VIEWPORT_SWIZZLES: {
        uint32_t first = (uint32_t)e->x[1], n = (uint32_t)e->x[2];
        const uint32_t *v = nvn_cmd_bytes(r->s, e->x[3]);
        n = v ? viewport_range(st, first, n) : 0;
        for (uint32_t i = 0; i < n; i++)
            st->viewport_swizzle[first + i] = (v[4 * i] & 7u) | (v[4 * i + 1] & 7u) << 4 | (v[4 * i + 2] & 7u) << 8 |
                                              (v[4 * i + 3] & 7u) << 12;
        return RL_OK;
    }
    case NVN_CMD_SET_INNER_TESSELLATION_LEVELS: {
        const float *v = nvn_cmd_bytes(r->s, e->x[1]);
        if (v)
            memcpy(st->tess_inner, v, sizeof st->tess_inner);
        return RL_OK;
    }
    case NVN_CMD_SET_OUTER_TESSELLATION_LEVELS: {
        const float *v = nvn_cmd_bytes(r->s, e->x[1]);
        if (v)
            memcpy(st->tess_outer, v, sizeof st->tess_outer);
        return RL_OK;
    }
    case NVN_CMD_SET_PROVOKING_VERTEX_MODE:
        st->provoking_last = (uint32_t)e->x[1] == 1;
        return RL_OK;
    case NVN_CMD_SHADING_RATE_IMAGE_PALETTE:
        return shading_rate_palette(r, e);
    case NVN_CMD_BIND_SHADING_RATE_IMAGE:
        st->shading.image = e->x[1];
        st->shading.attachment = NULL;
        return e->x[1] && !g.shading_rate_image && !g.khr_rates[0] ? nvn_stats_mark(NVN_STATS_PARTIAL) : RL_OK;
    case NVN_CMD_SET_SHADING_RATE_PALETTE_MODE:
        st->shading.mode = (uint32_t)e->x[1] == 1 ? 0u : 1u;
        return RL_OK;
    case NVN_CMD_SET_GEOMETRY_PROCESSING_MODE:
        st->geometry_mode = (uint32_t)e->x[1];
        return RL_OK;
    case NVN_CMD_BIND_COVERAGE_MODULATION_TABLE:
        st->modulation_table = e->x[1] != 0;
        if (st->modulation_table) {
            int rc = keep(r, e, 1, st->modulation_values, sizeof st->modulation_values, NULL);
            if (rc != RL_OK)
                return rc;
            log_coverage_table(st->modulation_values);
        }
        return RL_OK;
    case NVN_CMD_SET_PATCH_SIZE:
        st->patch_points = (uint32_t)e->x[1];
        return RL_OK;
    case NVN_CMD_SET_LINE_WIDTH:
        memcpy(&st->line_width, &e->d[0], 4);
        return RL_OK;
    case NVN_CMD_SET_BLEND_COLOR: {
        /* nvnCommandBufferSetBlendColor(cmdBuf, const float *color): four floats behind the pointer, kept when the
         * command was recorded, never the float argument registers. */
        const float *v = nvn_cmd_bytes(r->s, e->x[1]);
        if (v)
            memcpy(st->blend_color, v, sizeof st->blend_color);
        return RL_OK;
    }
    case NVN_CMD_REPORT_VALUE:
        return nvn_counters_report_value(r, (uint32_t)e->x[1], e->x[2]);
    case NVN_CMD_REPORT_COUNTER:
        return nvn_counters_report(r, (uint32_t)e->x[1], e->x[2]);
    case NVN_CMD_RESET_COUNTER:
        return nvn_counters_reset(r, (uint32_t)e->x[1]);
    case NVN_CMD_DRAW_MESH_TASKS_3D:
        return draw_mesh_grid(r, 0, (VkExtent3D){ (uint32_t)e->x[1], (uint32_t)e->x[2], (uint32_t)e->x[3] }, NULL, true);
    case NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT:
        return draw_mesh_grid_indirect(r, e->x[1], 0, 1, 12, false);
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT:
        return draw_mesh_grid_indirect(r, e->x[1], 0, (int32_t)e->x[2], (int32_t)e->x[3], false);
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT:
        return draw_mesh_grid_indirect(r, e->x[1], e->x[2], (int32_t)e->x[3], (int32_t)e->x[4], true);
    default:
        {
            int rc = nvn_draw_range_cmd(r, e);
            return rc == NVN_UNHANDLED ? nvn_xfb_cmd(r, e) : rc;
        }
    }
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_draw(void)
{
    uint64_t h = 0;
    SNAP(d);
    SNAP(rch);
    SNAP(stores);
    SNAP(mesh_ranged);
    SNAP(c1_direct);
    SNAP(c1_copied);
    SNAP(set_stat);
    SNAP(sets_made);
    SNAP(set_writes);
    SNAP(ubo_copies);
    SNAP(ubo_copy_bytes);
    SNAP(ph);
    SNAP(cph);
    SNAP(trep);
    SNAP(hl);
    SNAP(cw);
    SNAP(cgs);
    SNAP(mesh_ind_counts);
    SNAP(ind_counts);
    SNAP(ind_cmds);
    SNAP(nvn_trace_wide_draws);
    SNAP(nvn_draws_unobservable);
    return h;
}
#endif
