#include "nvn_memory.h"
/**
 * @file nvn_untile.c
 * @brief Texture bytes moved between the guest's storage and a host image on the GPU (untile.comp): an upload reads
 * the storage through the pool's buffer, a write-back writes it there, each texel's bytes
 * unchanged, in the guest's layout (block-linear or pitch-linear), with no CPU pass over the texels and no staging
 * copy.
 *
 * Only what the shader can move bit for bit goes this way: color images with storage usage, of 4, 8 or 16 bytes
 * per texel, one sample, with 4-byte-aligned storage. Direct color uploads can also read a synchronized mirror
 * rather than an import. An upload of an image a shader
 * cannot store to (a depth format, a compressed one) of 4, 8 or 16 bytes per texel or block goes from the storage
 * into a packed device buffer on the GPU and from there into the image by a buffer copy (nvn_untile_upload_packed).
 * Anything else falls back to the CPU path (nvn_tex_copy through a staging buffer).
 */
#include "nvn_vk.h"
#include "nvn_untile_spv.h"
#include "spirvval.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/** @brief Descriptor sets and views a recorded move uses, freed once the batch that uses them has run. */
#define DEAD_MAX 512u

typedef struct params {
    uint32_t base[2];
    uint32_t width, height, depth;
    uint32_t gbh, gbd, gobs_w, block_rows;
    uint32_t pitch, maxwell;
    uint32_t pad;
    uint32_t dst[2];
} params;

/** @brief A device buffer a recorded packed upload goes through, freed once the batch that uses it has run. */
typedef struct packed_buf {
    VkBuffer buf;
    VkDeviceMemory mem;
} packed_buf;

#define PACKED_MAX 256u

/** @brief One slab of device memory the packed uploads of one batch are cut from by a bump pointer, reused once the batch has run. */
typedef struct packed_arena {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t addr, used;
} packed_arena;

/** @brief The size of a slab, 32 MiB: an upload up to this size is cut from one; a larger one gets a buffer of its own. */
#define ARENA_BYTES (32ull << 20)
/** @brief How many slabs one batch holds at most, and how many idle ones are kept for the next batches (256 MiB). */
#define ARENAS_PER_SLOT 8u
#define ARENAS_KEPT 8u

static struct {
    bool tried, failed;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkDescriptorPool pool;
    VkPipeline pipe[3][2][5];
    bool pipe_failed[3][2][5];
    /** @brief What each slot's batch holds until it finished (nvn_untile_release); cur is the recording slot. */
    VkDescriptorSet dead_sets[NVN_SLOTS][DEAD_MAX];
    VkImageView dead_views[NVN_SLOTS][DEAD_MAX];
    uint32_t ndead[NVN_SLOTS];
    packed_buf dead_bufs[NVN_SLOTS][PACKED_MAX];
    uint32_t ndead_bufs[NVN_SLOTS];
    packed_arena arenas[NVN_SLOTS][ARENAS_PER_SLOT];
    uint32_t narenas[NVN_SLOTS];
    packed_arena idle[ARENAS_KEPT];
    uint32_t nidle;
    uint64_t arena_made, arena_cut;
    uint32_t cur;
    uint64_t moves;
} U;

static bool ready(void)
{
    if (U.tried)
        return !U.failed;
    U.tried = true;
    VkDescriptorSetLayoutBinding b = { .binding = 0,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                       .descriptorCount = 1,
                                       .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1,
                                            .pBindings = &b };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(params) };
    VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = DEAD_MAX * NVN_SLOTS };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
                                       .maxSets = DEAD_MAX * NVN_SLOTS,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    U.failed = VK(vkCreateDescriptorSetLayout)(g.dev, &dli, NULL, &U.dsl) != VK_SUCCESS;
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pSetLayouts = &U.dsl,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    U.failed = U.failed || VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &U.pl) != VK_SUCCESS ||
               VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &U.pool) != VK_SUCCESS;
    return !U.failed;
}

static VkPipeline pipeline(uint32_t tile, uint32_t volume, uint32_t words_log2)
{
    VkPipeline *p = &U.pipe[tile][volume][words_log2];
    if (*p || U.pipe_failed[tile][volume][words_log2])
        return *p;
    if (!nvn_untile_spv[tile][volume][words_log2].code) {
        U.pipe_failed[tile][volume][words_log2] = true;
        return 0;
    }
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = nvn_untile_spv[tile][volume][words_log2].size,
                                     .pCode = nvn_untile_spv[tile][volume][words_log2].code };
    VkShaderModule sm = 0;
    rl_spirv_check(smi.pCode, smi.codeSize / 4, "an untile program");
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) == VK_SUCCESS) {
        VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                       .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                       .module = sm,
                                                       .pName = "main" },
                                            .layout = U.pl };
        if (VK(vkCreateComputePipelines)(g.dev, 0, 1, &cpi, NULL, p) != VK_SUCCESS)
            *p = 0;
        VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    }
    U.pipe_failed[tile][volume][words_log2] = !*p;
    return *p;
}

/** @brief How many idle slabs to keep: at most ARENAS_KEPT, and no more than 1/32 of the largest device-local heap (a handheld's shared memory keeps few). */
static uint32_t arenas_kept(void)
{
    uint64_t heap = 0;
    for (uint32_t i = 0; i < g.memprops.memoryHeapCount; i++)
        if ((g.memprops.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && g.memprops.memoryHeaps[i].size > heap)
            heap = g.memprops.memoryHeaps[i].size;
    uint64_t n = heap / 32 / ARENA_BYTES;
    return n > ARENAS_KEPT ? ARENAS_KEPT : (uint32_t)n;
}

void nvn_untile_release(uint32_t slot)
{
    uint32_t cur = U.cur;
    U.cur = slot;
    for (uint32_t i = 0; i < U.ndead[U.cur]; i++) {
        VK(vkFreeDescriptorSets)(g.dev, U.pool, 1, &U.dead_sets[U.cur][i]);
        VK(vkDestroyImageView)(g.dev, U.dead_views[U.cur][i], NULL);
    }
    U.ndead[U.cur] = 0;
    for (uint32_t i = 0; i < U.ndead_bufs[U.cur]; i++) {
        packed_buf b = U.dead_bufs[U.cur][i];
        if (nvn_vk_staging_release(b.buf, b.mem))
            continue;
        VK(vkDestroyBuffer)(g.dev, b.buf, NULL);
        VK(vkFreeMemory)(g.dev, b.mem, NULL);
    }
    U.ndead_bufs[U.cur] = 0;
    for (uint32_t i = 0; i < U.narenas[U.cur]; i++) {
        packed_arena a = U.arenas[U.cur][i];
        a.used = 0;
        if (U.nidle < arenas_kept()) {
            U.idle[U.nidle++] = a;
        } else {
            VK(vkDestroyBuffer)(g.dev, a.buf, NULL);
            VK(vkFreeMemory)(g.dev, a.mem, NULL);
        }
    }
    U.narenas[U.cur] = 0;
    U.cur = cur;
}

void nvn_untile_slot(uint32_t slot) { U.cur = slot; }

uint64_t nvn_untile_moves(void) { return U.moves; }

void nvn_untile_arena_stats(uint64_t *made, uint64_t *cut)
{
    *made = U.arena_made;
    *cut = U.arena_cut;
}

/**
 * @brief The device address of guest bytes [guest, guest + size), or 0 when unavailable. Only a texture upload
 * after the guest read barrier supplies a replay: it can use a mirror by recording outstanding CPU writes before
 * the move. Probes and writes still require an imported pool (a mirror write also needs readback tracking).
 */
static uint64_t move_address(uint64_t guest, uint64_t size, replay *upload)
{
    void *buf;
    uint64_t off;
    if (!nvn_guest_buffer(guest, size, &buf, &off))
        return 0;
    if (nvn_mirror_buffer(buf)) {
        if (!upload)
            return 0;
        /* The texture hash reads live guest bytes, including stores after the submit's mirror take. If the
         * move reads the old mirror, that hash suppresses the next upload even after the marks are taken. */
        nvn_track_harvest_range(guest, size);
        if (!nvn_mirror_sync(upload, false))
            return 0;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = (VkBuffer)buf };
    uint64_t a = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    return a ? a + off : 0;
}

static uint64_t guest_address(uint64_t guest, uint64_t size) { return move_address(guest, size, NULL); }

static bool movable(const vimg *v);
static bool packable(const vimg *v);

bool nvn_untile_can(const vimg *v)
{
    uint64_t a;
    return movable(v) && (a = guest_address(v->storage, v->d.size)) != 0 && a % 4 == 0;
}

bool nvn_untile_can_upload(const vimg *v)
{
    if (nvn_untile_can(v))
        return true;
    uint64_t a;
    return packable(v) && (a = guest_address(v->storage, v->d.size)) != 0 && a % 4 == 0;
}

/** @brief The format checks of nvn_untile_can, without the storage's: v's texels can move as words: of 4, 8 or 16 bytes, or 1 or 2 bytes a texel (not 3D). */
static bool movable(const vimg *v)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    if (!v->storage_ok || v->decoded || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT || d->samples > 1 ||
        d->target == NVN_TARGET_BUFFER || !nvn_tex_format(d->format, &bpb, &bw, &bh) || bw != 1 || bh != 1 ||
        (bpb != 1 && bpb != 2 && bpb != 4 && bpb != 8 && bpb != 16) || (bpb < 4 && d->target == NVN_TARGET_3D) ||
        d->size > UINT32_MAX || d->layer_stride % 4)
        return false;
    for (uint32_t l = 0; l < (d->levels ? d->levels : 1) && l < NVN_TEX_MAX_LEVELS; l++) {
        if (d->level_offset[l] % 4)
            return false;
        /* a word of 1 or 2-byte texels is moved whole: pitch-linear rows must start on word boundaries */
        uint32_t w = d->width >> l ? d->width >> l : 1;
        if (bpb < 4 && !d->block_h && (d->stride ? d->stride : w * bpb) % 4)
            return false;
    }
    return ready();
}

const char *nvn_untile_refusal(const vimg *v)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    if (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return v->format != VK_FORMAT_D32_SFLOAT && v->format != VK_FORMAT_D16_UNORM ? "a depth format with stencil"
               : getenv("RELIFT_NVN_DEPTH_GPU_MOVES") && *getenv("RELIFT_NVN_DEPTH_GPU_MOVES") == '0'
                   ? "RELIFT_NVN_DEPTH_GPU_MOVES=0"
                   : "the depth twin refused (3D, layout or storage outside an imported pool)";
    if (!v->storage_ok)
        return "no storage view";
    if (v->decoded)
        return "decoded on the host";
    if (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return "depth or stencil";
    if (d->samples > 1)
        return "multisample";
    if (d->target == NVN_TARGET_BUFFER)
        return "buffer texture";
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh))
        return "unknown format";
    if (bw != 1 || bh != 1)
        return "block compressed";
    if (bpb != 1 && bpb != 2 && bpb != 4 && bpb != 8 && bpb != 16)
        return "texel size";
    if (movable(v)) {
        uint64_t a = guest_address(v->storage, v->d.size);
        return !a ? "storage outside an imported pool or mirrored" : a % 4 ? "storage not word aligned" : NULL;
    }
    return "layout alignment or 3D small texels";
}

enum { MOVE_HISTORY_CAP = 64 };

typedef struct move_history_entry {
    uint64_t seq, order, guest, device, bytes, span, span_size;
    uint32_t width, height, level, layer;
    bool tile;
} move_history_entry;

typedef struct move_page_change {
    uint64_t order, guest, size;
    int content;
} move_page_change;

static atomic_flag page_history_busy = ATOMIC_FLAG_INIT;
static move_page_change page_history[MOVE_HISTORY_CAP];
static unsigned page_history_next, page_history_size;
static uint64_t history_order;
static bool page_history_dropped;

static pthread_once_t move_history_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t move_history_lock = PTHREAD_MUTEX_INITIALIZER;
static move_history_entry move_history[MOVE_HISTORY_CAP];
static unsigned move_history_next, move_history_size;
static bool move_history_on;

static void move_history_init(void)
{
    const char *env = getenv("RELIFT_NVN_HANG_LOG");
    __atomic_store_n(&move_history_on, env && *env && strcmp(env, "0"), __ATOMIC_RELEASE);
}

static bool move_history_enabled(void)
{
    pthread_once(&move_history_once, move_history_init);
    return __atomic_load_n(&move_history_on, __ATOMIC_ACQUIRE);
}

static void move_history_note(move_history_entry entry)
{
    pthread_mutex_lock(&move_history_lock);
    entry.order = __atomic_add_fetch(&history_order, 1, __ATOMIC_RELAXED);
    move_history[move_history_next] = entry;
    move_history_next = (move_history_next + 1u) % MOVE_HISTORY_CAP;
    if (move_history_size < MOVE_HISTORY_CAP)
        ++move_history_size;
    pthread_mutex_unlock(&move_history_lock);
}

void nvn_untile_note_page_change(uint64_t guest, uint64_t size, int content)
{
    if (!size || content == RL_VM_KEEP || !__atomic_load_n(&move_history_on, __ATOMIC_ACQUIRE))
        return;
    if (atomic_flag_test_and_set_explicit(&page_history_busy, memory_order_acquire)) {
        __atomic_store_n(&page_history_dropped, true, __ATOMIC_RELAXED);
        return;
    }
    uint64_t order = __atomic_add_fetch(&history_order, 1, __ATOMIC_RELAXED);
    page_history[page_history_next] = (move_page_change){ order, guest, size, content };
    page_history_next = (page_history_next + 1u) % MOVE_HISTORY_CAP;
    if (page_history_size < MOVE_HISTORY_CAP)
        ++page_history_size;
    atomic_flag_clear_explicit(&page_history_busy, memory_order_release);
}

static bool history_overlap(uint64_t a, uint64_t na, uint64_t b, uint64_t nb)
{
    return na && nb && (a < b ? b - a < na : a - b < nb);
}

void nvn_untile_report_lost(void)
{
    if (!move_history_enabled())
        return;
    move_history_entry snapshot[MOVE_HISTORY_CAP];
    pthread_mutex_lock(&move_history_lock);
    unsigned count = move_history_size;
    unsigned oldest = (move_history_next + MOVE_HISTORY_CAP - count) % MOVE_HISTORY_CAP;
    for (unsigned i = 0; i < count; ++i)
        snapshot[i] = move_history[(oldest + i) % MOVE_HISTORY_CAP];
    pthread_mutex_unlock(&move_history_lock);
    uint64_t finished = nvn_vk_finished();
    unsigned pending = 0;
    for (unsigned i = 0; i < count; ++i) {
        const move_history_entry *entry = &snapshot[i];
        if (entry->seq <= finished)
            continue;
        ++pending;
        const char *status = !entry->span_size ? " (NO SPAN)" :
            entry->guest < entry->span || entry->guest - entry->span > entry->span_size ||
            entry->bytes > entry->span_size - (entry->guest - entry->span) ? " (PAST ITS SPAN)" : "";
        rl_log(RL_LOG_ERROR, "nvn", "hang log: batch %llu %s %ux%u level %u layer %u: guest 0x%llx+0x%llx at device 0x%llx; pool span 0x%llx+0x%llx%s",
               (unsigned long long)entry->seq, entry->tile ? "write-back" : "upload", entry->width, entry->height,
               entry->level, entry->layer, (unsigned long long)entry->guest, (unsigned long long)entry->bytes,
               (unsigned long long)entry->device, (unsigned long long)entry->span,
               (unsigned long long)entry->span_size, status);
    }
    rl_log(RL_LOG_ERROR, "nvn", "hang log: %u moves in unfinished batches (history holds the last %u)", pending,
           MOVE_HISTORY_CAP);
    move_page_change changes[MOVE_HISTORY_CAP];
    if (atomic_flag_test_and_set_explicit(&page_history_busy, memory_order_acquire)) {
        rl_log(RL_LOG_ERROR, "nvn", "hang log: page-change history unavailable during a concurrent change");
        return;
    }
    unsigned nc = page_history_size;
    oldest = (page_history_next + MOVE_HISTORY_CAP - nc) % MOVE_HISTORY_CAP;
    for (unsigned i = 0; i < nc; ++i)
        changes[i] = page_history[(oldest + i) % MOVE_HISTORY_CAP];
    atomic_flag_clear_explicit(&page_history_busy, memory_order_release);
    unsigned matches = 0;
    for (unsigned i = 0; i < nc; ++i) {
        const move_page_change *change = &changes[i];
        unsigned hits = 0;
        for (unsigned j = 0; j < count; ++j) {
            const move_history_entry *entry = &snapshot[j];
            if (entry->seq > finished && entry->order < change->order &&
                history_overlap(entry->guest, entry->bytes, change->guest, change->size))
                ++hits;
        }
        if (hits) {
            ++matches;
            const char *kind = change->content == NVN_MOVE_KEPT_RELEASE ? "kept import released" :
                               change->content == RL_VM_DISCARD ? "discard" : "fresh pages";
            rl_log(RL_LOG_ERROR, "nvn", "hang log: %s 0x%llx+0x%llx overlaps %u unfinished moves", kind,
                   (unsigned long long)change->guest, (unsigned long long)change->size, hits);
        }
    }
    rl_log(RL_LOG_ERROR, "nvn", "hang log: %u page changes overlap unfinished moves%s", matches,
           __atomic_load_n(&page_history_dropped, __ATOMIC_RELAXED) ? " (some changes were concurrent)" : "");
}

/** @brief nvn_untile_move with the storage's first byte at device address addr. */
static bool move_at(replay *r, vimg *v, uint64_t addr, bool tile)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    nvn_tex_format(d->format, &bpb, &bw, &bh);
    /* 0 to 2: 4, 8 and 16-byte texels a word or more each; 3 and 4: 1 and 2-byte texels, a word of them to an invocation */
    uint32_t wl = bpb == 4 ? 0 : bpb == 8 ? 1 : bpb == 16 ? 2 : bpb == 1 ? 3 : 4;
    static const VkFormat view_format[5] = { VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32A32_UINT,
                                             VK_FORMAT_R8_UINT, VK_FORMAT_R16_UINT };
    bool volume = d->target == NVN_TARGET_3D;
    VkPipeline pipe = pipeline(tile, volume, wl);
    if (!pipe || !addr || addr % 4)
        return false;
    uint32_t levels = d->levels ? d->levels : 1;
    uint32_t layers = volume ? 1 : d->target == NVN_TARGET_CUBEMAP ? 6 : d->depth ? d->depth : 1;
    if (levels > NVN_TEX_MAX_LEVELS)
        levels = NVN_TEX_MAX_LEVELS;
    if (U.ndead[U.cur] + levels * layers > DEAD_MAX && !nvn_vk_flush(r))
        return false;
    if (levels * layers > DEAD_MAX || !nvn_vk_begin_report(r, NULL))
        return false;
    const bool report_moves = move_history_enabled();
    uint64_t span = 0, span_size = 0, before, rest, off;
    void *buf;
    if (report_moves && nvn_guest_buffer_rest(v->storage, &buf, &off, &before, &rest)) {
        span = v->storage - before;
        span_size = before + rest;
    }
    nvn_vk_barrier(g.cb);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint32_t dl = volume ? (d->depth >> l ? d->depth >> l : 1) : 1;
        uint32_t gbh = 0, gbd = 1;
        if (d->block_h)
            nvn_tex_level_blocks(d, l, &gbh, &gbd);
        for (uint32_t k = 0; k < layers; k++) {
            VkImageView view = nvn_vk_storage_view(v, volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D,
                                                   view_format[wl], l, k, 1);
            if (!view)
                return false;
            VkDescriptorSet set;
            VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = U.pool,
                                               .descriptorSetCount = 1,
                                               .pSetLayouts = &U.dsl };
            if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &set) != VK_SUCCESS) {
                VK(vkDestroyImageView)(g.dev, view, NULL);
                return false;
            }
            U.dead_sets[U.cur][U.ndead[U.cur]] = set;
            U.dead_views[U.cur][U.ndead[U.cur]++] = view;
            VkDescriptorImageInfo ii = { .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet wd = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .dstSet = set,
                                        .descriptorCount = 1,
                                        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        .pImageInfo = &ii };
            VK(vkUpdateDescriptorSets)(g.dev, 1, &wd, 0, NULL);
            uint64_t base = addr + d->layer_stride * k + d->level_offset[l];
            uint32_t gobs_w = (w * bpb + 63) / 64;
            params pc = { { (uint32_t)base, (uint32_t)(base >> 32) },
                          w,
                          h,
                          dl,
                          gbh,
                          gbd,
                          gobs_w,
                          gbh ? (h + 8 * gbh - 1) / (8 * gbh) : 0,
                          (uint32_t)(d->stride ? d->stride : (uint64_t)w * bpb),
                          nvn_generation() == 1,
                          0,
                          { 0, 0 } };
            nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, U.pl, 0, 1, &set);
            nvn_cmd_push(U.pl, VK_SHADER_STAGE_COMPUTE_BIT, sizeof pc, &pc);
            uint32_t gx = wl >= 3 ? (w * bpb + 3) / 4 : w;
            if (report_moves) {
                uint64_t bytes = gbh ? (uint64_t)((dl + gbd - 1u) / gbd) * pc.block_rows * gobs_w * 512u * gbh * gbd
                                     : (uint64_t)dl * h * pc.pitch;
                move_history_note((move_history_entry){ .seq = nvn_vk_submitted() + 1u,
                                                        .guest = v->storage + (base - addr), .device = base,
                                                        .bytes = bytes, .span = span, .span_size = span_size,
                                                        .width = w, .height = h,
                                                        .level = l, .layer = k, .tile = tile });
            }
            VK(vkCmdDispatch)(g.cb, (gx + 7) / 8, (h + 7) / 8, dl);
        }
    }
    nvn_vk_barrier(g.cb);
    U.moves++;
    return true;
}

/**
 * @brief What a depth image's GPU moves go through: a depth image cannot be a storage image, so its texels are copied
 * raw (vkCmdCopyImageToBuffer and back, which keep D16 and D32F bits unchanged) through a device buffer to or from a
 * color twin of the same size, levels and layers in the unsigned integer format of its texel size, and the twin moves
 * to or from the guest storage like any color image (move_at). No CPU pass, no wait for the device.
 */

typedef struct nvn_depth_twin {
    vimg tw;
    VkBuffer buf;
    VkDeviceMemory mem;
    /** @brief One region per level, all layers, packed in the buffer; aspectMask set at each copy. */
    VkBufferImageCopy at[NVN_TEX_MAX_LEVELS];
    uint32_t n;
} nvn_depth_twin;

static uint64_t depth_uploads, depth_write_backs;

void nvn_untile_depth_moves(uint64_t *uploads, uint64_t *write_backs)
{
    *uploads = depth_uploads;
    *write_backs = depth_write_backs;
}

/** @brief RELIFT_NVN_DEPTH_GPU_MOVES=0 keeps depth images' moves on the CPU (the path before the twin), to compare. */
static bool depth_moves_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_DEPTH_GPU_MOVES");
        on = !(e && *e == '0');
    }
    return on;
}

void nvn_untile_depth_free(vimg *v)
{
    nvn_depth_twin *t = v->dtwin;
    if (!t)
        return;
    if (t->buf)
        VK(vkDestroyBuffer)(g.dev, t->buf, NULL);
    if (t->mem)
        VK(vkFreeMemory)(g.dev, t->mem, NULL);
    for (uint32_t i = 0; i < t->tw.nkept; ++i)
        VK(vkDestroyImageView)(g.dev, t->tw.kept[i].view, NULL);
    free(t->tw.kept);
    if (t->tw.image)
        VK(vkDestroyImage)(g.dev, t->tw.image, NULL);
    if (t->tw.memory)
        VK(vkFreeMemory)(g.dev, t->tw.memory, NULL);
    free(t);
    v->dtwin = NULL;
}

/** @brief Allocates device-local memory for req and returns it, or NULL. */
static VkDeviceMemory device_memory(VkMemoryRequirements req)
{
    int32_t mt = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)mt };
    VkDeviceMemory m = NULL;
    return mt >= 0 && VK(vkAllocateMemory)(g.dev, &mai, NULL, &m) == VK_SUCCESS ? m : NULL;
}

/** @brief v's depth twin, made at its first move; NULL when v is not a D16 or D32F image the twin can move. */
static nvn_depth_twin *depth_twin(replay *r, vimg *v)
{
    if (v->dtwin)
        return v->dtwin;
    if (!depth_moves_on() || v->aspect != VK_IMAGE_ASPECT_DEPTH_BIT || v->d.samples > 1 ||
        (v->format != VK_FORMAT_D32_SFLOAT && v->format != VK_FORMAT_D16_UNORM) || v->d.target == NVN_TARGET_3D ||
        v->d.target == NVN_TARGET_BUFFER)
        return NULL;
    nvn_depth_twin *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    uint32_t bpb = v->format == VK_FORMAT_D32_SFLOAT ? 4 : 2;
    t->tw = (vimg){ .storage = v->storage,
                    .d = v->d,
                    .pool_serial = v->pool_serial,
                    .format = bpb == 4 ? VK_FORMAT_R32_UINT : VK_FORMAT_R16_UINT,
                    .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                    .storage_ok = true };
    uint32_t tb, tw, th;
    if (!movable(&t->tw) || !nvn_tex_format(v->d.format, &tb, &tw, &th) || tb != bpb) {
        free(t);
        return NULL;
    }
    VkImageSubresourceRange rr = nvn_vk_image_range(v);
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .flags = bpb == 4 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0,
                             .format = t->tw.format,
                             .extent = { v->d.width, v->d.height ? v->d.height : 1, 1 },
                             .mipLevels = rr.levelCount,
                             .arrayLayers = rr.layerCount,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_STORAGE_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    t->tw.usage = ci.usage;
    uint64_t at = 0;
    t->n = rr.levelCount < NVN_TEX_MAX_LEVELS ? rr.levelCount : NVN_TEX_MAX_LEVELS;
    for (uint32_t l = 0; l < t->n; l++) {
        uint32_t w = v->d.width >> l ? v->d.width >> l : 1, h = ci.extent.height >> l ? ci.extent.height >> l : 1;
        t->at[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                        .imageSubresource = { .mipLevel = l, .layerCount = rr.layerCount },
                                        .imageExtent = { w, h, 1 } };
        at += (uint64_t)w * h * bpb * rr.layerCount;
    }
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = at,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    bool ok = VK(vkCreateImage)(g.dev, &ci, NULL, &t->tw.image) == VK_SUCCESS;
    if (ok) {
        VK(vkGetImageMemoryRequirements)(g.dev, t->tw.image, &req);
        ok = (t->tw.memory = device_memory(req)) && VK(vkBindImageMemory)(g.dev, t->tw.image, t->tw.memory, 0) == VK_SUCCESS;
    }
    if (ok && (ok = VK(vkCreateBuffer)(g.dev, &bi, NULL, &t->buf) == VK_SUCCESS)) {
        VK(vkGetBufferMemoryRequirements)(g.dev, t->buf, &req);
        ok = (t->mem = device_memory(req)) && VK(vkBindBufferMemory)(g.dev, t->buf, t->mem, 0) == VK_SUCCESS;
    }
    v->dtwin = t;
    if (!ok || !nvn_vk_begin_report(r, NULL)) {
        nvn_untile_depth_free(v);
        return NULL;
    }
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = t->tw.image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, rr.levelCount, 0, rr.layerCount } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    return t;
}

/** @brief Records the raw copy of every level and layer between v and its twin t, through t's buffer. */
static void depth_copy(vimg *v, nvn_depth_twin *t, bool to_twin)
{
    VkBufferImageCopy d[NVN_TEX_MAX_LEVELS], c[NVN_TEX_MAX_LEVELS];
    for (uint32_t i = 0; i < t->n; i++) {
        d[i] = c[i] = t->at[i];
        d[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        c[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    }
    nvn_vk_barrier(g.cb);
    if (to_twin)
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, t->buf, t->n, d);
    else
        VK(vkCmdCopyImageToBuffer)(g.cb, t->tw.image, VK_IMAGE_LAYOUT_GENERAL, t->buf, t->n, c);
    nvn_vk_barrier(g.cb);
    if (to_twin)
        VK(vkCmdCopyBufferToImage)(g.cb, t->buf, t->tw.image, VK_IMAGE_LAYOUT_GENERAL, t->n, c);
    else
        VK(vkCmdCopyBufferToImage)(g.cb, t->buf, v->image, VK_IMAGE_LAYOUT_GENERAL, t->n, d);
    nvn_vk_barrier(g.cb);
}

/** @brief nvn_untile_move for a depth image, through its color twin; false (nothing recorded) when it cannot. */
static bool depth_move(replay *r, vimg *v, uint64_t addr, bool tile)
{
    nvn_depth_twin *t = addr && addr % 4 == 0 ? depth_twin(r, v) : NULL;
    if (!t || !nvn_vk_begin_report(r, NULL))
        return false;
    if (tile) {
        depth_copy(v, t, true);
        if (!move_at(r, &t->tw, addr, true))
            return false;
        depth_write_backs++;
        return true;
    }
    if (!move_at(r, &t->tw, addr, false) || !nvn_vk_begin_report(r, NULL))
        return false;
    depth_copy(v, t, false);
    depth_uploads++;
    return true;
}

vimg *nvn_untile_depth_storage(replay *r, vimg *v)
{
    if (v->d.format != 52 || v->format != VK_FORMAT_D32_SFLOAT || v->aspect != VK_IMAGE_ASPECT_DEPTH_BIT ||
        (v->d.target != 1 && v->d.target != 4))
        return NULL;
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, VK_FORMAT_R32_SFLOAT, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
        return NULL;
    nvn_depth_twin *t = depth_twin(r, v);
    return t ? &t->tw : NULL;
}

bool nvn_untile_depth_prepare(replay *r, vimg *v)
{
    if (!r || !v->dtwin || (r->depth_storage_graphics && r->st && r->st->depth.v == v))
        return false;
    for (uint32_t i = 0; i < r->ndepth_storage; ++i)
        if (r->depth_storage[i] == v)
            return true;
    if (r->ndepth_storage == sizeof r->depth_storage / sizeof r->depth_storage[0] || !nvn_vk_begin(r))
        return false;
    depth_copy(v, v->dtwin, true);
    r->depth_storage[r->ndepth_storage++] = v;
    return true;
}

int nvn_untile_depth_commit(replay *r, int code)
{
    if (!r || !r->ndepth_storage)
        return code;
    uint32_t count = r->ndepth_storage;
    r->ndepth_storage = 0;
    if (code != RL_OK)
        return code;
    if (!nvn_vk_begin(r))
        return nvn_vk_stop(r, "cannot commit a depth storage image");
    for (uint32_t i = 0; i < count; ++i) {
        vimg *v = r->depth_storage[i];
        depth_copy(v, v->dtwin, false);
        nvn_vk_written(v);
    }
    return RL_OK;
}

bool nvn_untile_move(replay *r, vimg *v, bool tile)
{
    if (tile)
        nvn_vk_mark_write_range(v->storage, v->d.size);
    /* A depth upload the packed path takes (4-byte texels) costs one copy there, two through the twin. */
    if (v->aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
        return (tile || !packable(v)) && depth_move(r, v, guest_address(v->storage, v->d.size), tile);
    return movable(v) && move_at(r, v, move_address(v->storage, v->d.size, tile ? NULL : r), tile);
}

bool nvn_untile_write_back(replay *r, vimg *v)
{
    void *buf;
    uint64_t off;
    bool depth = v->aspect == VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((!depth && !movable(v)) || !nvn_guest_buffer(v->storage, v->d.size, &buf, &off))
        return false;
    bool mirror = nvn_mirror_buffer(buf);
    if (mirror && !nvn_mirror_sync(r, false))
        return false;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = (VkBuffer)buf };
    uint64_t a = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    if (!a || !(depth ? depth_move(r, v, a + off, true) : move_at(r, v, a + off, true)))
        return false;
    nvn_vk_mark_write_range(v->storage, v->d.size);
    if (mirror)
        nvn_mirror_written_guest(v->storage, v->d.size);
    return true;
}

uint64_t nvn_untile_mirror_address(const vimg *v)
{
    void *buffer;
    uint64_t offset, before, rest;
    if (!movable(v) || !nvn_guest_buffer_rest(v->storage, &buffer, &offset, &before, &rest) ||
        rest < v->d.size || !nvn_mirror_resident(buffer, v->storage, v->d.size))
        return 0;
    VkBufferDeviceAddressInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer };
    uint64_t address = VK(vkGetBufferDeviceAddress)(g.dev, &info);
    return address && (address + offset) % 4 == 0 ? address + offset : 0;
}

bool nvn_untile_from_mirror(replay *r, vimg *v, uint64_t address)
{
    return address && address == nvn_untile_mirror_address(v) && move_at(r, v, address, false);
}

bool nvn_untile_keep_buffer(VkBuffer buf, VkDeviceMemory mem)
{
    if (U.ndead_bufs[U.cur] == PACKED_MAX)
        return false;
    U.dead_bufs[U.cur][U.ndead_bufs[U.cur]++] = (packed_buf){ .buf = buf, .mem = mem };
    return true;
}

/** @brief A device-local buffer of size bytes with a device address, kept in U.dead_bufs until the batch has run; 0 when none. */
static uint64_t packed_dedicated(uint64_t size, VkBuffer *out)
{
    packed_buf b = { 0 };
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    if (U.ndead_bufs[U.cur] == PACKED_MAX || VK(vkCreateBuffer)(g.dev, &bci, NULL, &b.buf) != VK_SUCCESS)
        return 0;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, b.buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &b.mem) != VK_SUCCESS) {
        VK(vkDestroyBuffer)(g.dev, b.buf, NULL);
        return 0;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b.buf };
    uint64_t a = VK(vkBindBufferMemory)(g.dev, b.buf, b.mem, 0) == VK_SUCCESS ? VK(vkGetBufferDeviceAddress)(g.dev, &ai) : 0;
    U.dead_bufs[U.cur][U.ndead_bufs[U.cur]++] = b;
    *out = b.buf;
    return a;
}

/** @brief A new slab of ARENA_BYTES of device memory with a device address; false when none. */
static bool arena_make(packed_arena *a)
{
    VkBuffer buf;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = ARENA_BYTES,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    VkDeviceMemory mem;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &mem) != VK_SUCCESS) {
        VK(vkDestroyBuffer)(g.dev, buf, NULL);
        return false;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buf };
    uint64_t addr = VK(vkBindBufferMemory)(g.dev, buf, mem, 0) == VK_SUCCESS ? VK(vkGetBufferDeviceAddress)(g.dev, &ai) : 0;
    if (!addr) {
        VK(vkDestroyBuffer)(g.dev, buf, NULL);
        VK(vkFreeMemory)(g.dev, mem, NULL);
        return false;
    }
    *a = (packed_arena){ .buf = buf, .mem = mem, .addr = addr };
    U.arena_made++;
    return true;
}

/**
 * @brief A device-local range of size bytes with a device address, for a packed upload: cut from a slab the recording batch
 * holds (a bump pointer, 256-byte aligned), with the buffer it lies in and its offset there; a slab is made only when the
 * batch has none with room and no idle one is kept, so the common upload costs no vkAllocateMemory. 0 when none.
 */
static uint64_t packed_new(uint64_t size, VkBuffer *out, uint64_t *offset)
{
    uint64_t need = (size + 255) & ~255ull;
    if (need > ARENA_BYTES) {
        *offset = 0;
        return packed_dedicated(size, out);
    }
    packed_arena *a = NULL;
    uint32_t n = U.narenas[U.cur];
    if (n && U.arenas[U.cur][n - 1].used + need <= ARENA_BYTES)
        a = &U.arenas[U.cur][n - 1];
    if (!a) {
        if (n == ARENAS_PER_SLOT) {
            *offset = 0;
            return packed_dedicated(size, out);
        }
        if (U.nidle)
            U.arenas[U.cur][n] = U.idle[--U.nidle];
        else if (!arena_make(&U.arenas[U.cur][n]))
            return 0;
        a = &U.arenas[U.cur][U.narenas[U.cur]++];
    }
    *offset = a->used;
    a->used += need;
    U.arena_cut++;
    *out = a->buf;
    return a->addr + *offset;
}

bool nvn_untile_refill(replay *r, vimg *src, vimg *v)
{
    /* The preceding GPU write-back left a depth source's raw texels in its color twin. */
    if (src->aspect == VK_IMAGE_ASPECT_DEPTH_BIT && src->dtwin)
        src = &src->dtwin->tw;
    const nvn_tex_desc *s = &src->d, *d = &v->d;
    uint32_t bpb, bw, bh;
    if (s->target != 1 || d->target != 1 || s->levels > 1 || d->levels > 1 || s->depth > 1 || d->depth > 1 ||
        s->level_offset[0] || d->level_offset[0] || !nvn_untile_can(src) || !nvn_untile_can(v) ||
        !nvn_tex_format(s->format, &bpb, &bw, &bh) || bpb < 4 || s->size > ARENA_BYTES)
        return false;
    /* Only whole block rows form a contiguous written prefix. Never take padding from the scratch slab. */
    uint64_t row = (uint64_t)s->width * bpb, rows = s->height;
    if (s->block_h) {
        if (row % 64)
            return false;
        uint32_t h, depth;
        nvn_tex_level_blocks(s, 0, &h, &depth);
        if (!h || depth != 1)
            return false;
        rows -= rows % (8 * h);
    } else if (s->stride && s->stride != row) {
        return false;
    }
    uint64_t delta = v->storage - src->storage, covered = rows * row;
    if (delta % 4 || delta > covered || d->size > covered - delta || covered > s->size ||
        U.ndead[U.cur] + 2 > DEAD_MAX || !nvn_vk_begin(r))
        return false;
    /* Neither single-level move may flush the batch that owns this range. */
    VkBuffer buf;
    uint64_t off, a = packed_new(s->size, &buf, &off);
    return a && move_at(r, src, a, true) && move_at(r, v, a + delta, false);
}

/** @brief Whether nvn_untile_upload_packed can take v: one aspect, 4, 8 or 16 bytes a texel or block, aligned layout. */
static bool packable(const vimg *v)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    if (v->decoded || (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT && v->aspect != VK_IMAGE_ASPECT_DEPTH_BIT) ||
        d->samples > 1 || d->target == NVN_TARGET_BUFFER || !nvn_tex_format(d->format, &bpb, &bw, &bh) ||
        (bpb != 4 && bpb != 8 && bpb != 16) || d->size > UINT32_MAX || d->layer_stride % 4 || d->stride % 4)
        return false;
    for (uint32_t l = 0; l < (d->levels ? d->levels : 1) && l < NVN_TEX_MAX_LEVELS; l++)
        if (d->level_offset[l] % 4)
            return false;
    return ready();
}

/** @brief nvn_untile_upload_packed with the storage's first byte at device address addr. */
static bool packed_at(replay *r, vimg *v, uint64_t addr)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    nvn_tex_format(d->format, &bpb, &bw, &bh);
    uint32_t wl = bpb == 4 ? 0 : bpb == 8 ? 1 : 2;
    bool volume = d->target == NVN_TARGET_3D;
    VkPipeline pipe = pipeline(2, 0, wl);
    if (!pipe || !addr || addr % 4)
        return false;
    uint32_t levels = d->levels ? d->levels : 1;
    uint32_t layers = volume ? 1 : d->target == NVN_TARGET_CUBEMAP ? 6 : d->depth ? d->depth : 1;
    if (levels > NVN_TEX_MAX_LEVELS)
        levels = NVN_TEX_MAX_LEVELS;
    uint64_t total = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint32_t dl = volume ? (d->depth >> l ? d->depth >> l : 1) : 1;
        total += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * dl * bpb * layers;
    }
    if ((U.ndead_bufs[U.cur] == PACKED_MAX && !nvn_vk_flush(r)) || !nvn_vk_begin_report(r, NULL))
        return false;
    VkBuffer buf;
    uint64_t boff;
    uint64_t dst = packed_new(total, &buf, &boff);
    if (!dst)
        return false;
    nvn_vk_barrier(g.cb);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint32_t dl = volume ? (d->depth >> l ? d->depth >> l : 1) : 1;
        uint32_t wb = (w + bw - 1) / bw, hb = (h + bh - 1) / bh;
        uint32_t gbh = 0, gbd = 1;
        if (d->block_h)
            nvn_tex_level_blocks(d, l, &gbh, &gbd);
        uint64_t layer_bytes = (uint64_t)wb * hb * dl * bpb;
        for (uint32_t k = 0; k < layers; k++) {
            uint64_t base = addr + d->layer_stride * k + d->level_offset[l], out = dst + at + layer_bytes * k;
            params pc = { { (uint32_t)base, (uint32_t)(base >> 32) },
                          wb,
                          hb,
                          dl,
                          gbh,
                          gbd,
                          (wb * bpb + 63) / 64,
                          gbh ? (hb + 8 * gbh - 1) / (8 * gbh) : 0,
                          (uint32_t)(d->stride ? d->stride : (uint64_t)wb * bpb),
                          nvn_generation() == 1,
                          0,
                          { (uint32_t)out, (uint32_t)(out >> 32) } };
            nvn_cmd_push(U.pl, VK_SHADER_STAGE_COMPUTE_BIT, sizeof pc, &pc);
            VK(vkCmdDispatch)(g.cb, (wb + 7) / 8, (hb + 7) / 8, dl);
        }
        bic[l] = (VkBufferImageCopy){ .bufferOffset = boff + at,
                                      .imageSubresource = { .aspectMask = v->aspect, .mipLevel = l, .layerCount = layers },
                                      .imageExtent = { w, h, dl } };
        at += layer_bytes * layers;
    }
    nvn_vk_barrier(g.cb);
    VK(vkCmdCopyBufferToImage)(g.cb, buf, v->image, VK_IMAGE_LAYOUT_GENERAL, levels, bic);
    nvn_vk_barrier(g.cb);
    U.moves++;
    return true;
}

bool nvn_untile_upload_packed(replay *r, vimg *v)
{
    return packable(v) && packed_at(r, v, guest_address(v->storage, v->d.size));
}

/** @brief A host-visible buffer of size bytes with a device address, mapped, for nvn_untile_check. */
typedef struct dev_buf {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *map;
    uint64_t addr;
} dev_buf;

static bool dev_buf_new(dev_buf *b, uint64_t size)
{
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &b->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, b->buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *p = NULL;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &b->mem) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, b->buf, b->mem, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, b->mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS)
        return false;
    b->map = p;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b->buf };
    b->addr = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    return b->addr != 0;
}

static void dev_buf_free(dev_buf *b)
{
    if (b->buf)
        VK(vkDestroyBuffer)(g.dev, b->buf, NULL);
    if (b->mem)
        VK(vkFreeMemory)(g.dev, b->mem, NULL);
}

/** @brief An image for d made as the layer makes texture images (mutable, storage through an extended usage). */
static bool check_image(vimg *v, const nvn_tex_desc *d)
{
    memset(v, 0, sizeof *v);
    v->d = *d;
    v->format = nvn_vk_format(d->format, &v->aspect);
    v->storage_ok = true;
    bool volume = d->target == NVN_TARGET_3D;
    uint32_t layers = volume ? 1 : d->target == NVN_TARGET_CUBEMAP ? 6 : d->depth ? d->depth : 1;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
                             .imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                             .format = v->format,
                             .extent = { d->width, d->height, volume ? d->depth : 1 },
                             .mipLevels = d->levels ? d->levels : 1,
                             .arrayLayers = layers,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &v->image) != VK_SUCCESS)
        return false;
    v->usage = ci.usage;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, v->image, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    return VK(vkAllocateMemory)(g.dev, &mai, NULL, &v->memory) == VK_SUCCESS &&
           VK(vkBindImageMemory)(g.dev, v->image, v->memory, 0) == VK_SUCCESS;
}

/**
 * @brief One case of nvn_untile_check: random guest bytes in a buffer are moved into an image and back out into a
 * zeroed buffer. The image's texels (copied out by the device) must equal the texels nvn_tex_copy reads from the
 * first buffer, and every byte of the second buffer must equal what the CPU write-back (nvn_tex_copy into a zeroed
 * storage) leaves there, padding included, so a CPU reader sees the same bytes either way.
 */
static bool check_case(nvn_tex_desc d, uint32_t seed)
{
    if (!nvn_tex_layout(&d))
        return false;
    uint32_t bpb, bw, bh;
    nvn_tex_format(d.format, &bpb, &bw, &bh);
    bool volume = d.target == NVN_TARGET_3D;
    uint32_t levels = d.levels ? d.levels : 1;
    uint32_t layers = volume ? 1 : d.target == NVN_TARGET_CUBEMAP ? 6 : d.depth ? d.depth : 1;
    uint64_t texels = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint64_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint64_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        texels += w * h * dl * layers;
    }
    dev_buf in = { 0 }, out = { 0 }, lin = { 0 };
    vimg v = { 0 };
    bool ok = dev_buf_new(&in, d.size) && dev_buf_new(&out, d.size) && dev_buf_new(&lin, texels * bpb) && check_image(&v, &d);
    uint8_t *want = ok ? malloc(texels * bpb) : NULL, *got = ok ? malloc(texels * bpb) : NULL;
    uint8_t *stage = ok ? malloc(d.size > texels * bpb ? d.size : texels * bpb) : NULL;
    ok = ok && want && got && stage;
    if (ok) {
        uint32_t x = seed * 2654435761u + 1;
        for (uint64_t i = 0; i < d.size; i++) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            stage[i] = (uint8_t)x;
        }
        memcpy(in.map, stage, d.size);
        memset(out.map, 0, d.size);
    }
    replay r = { 0 };
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    for (uint32_t l = 0; ok && l < levels; l++) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint32_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        bic[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                      .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers },
                                      .imageExtent = { w, h, dl } };
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < layers; k++)
            ok = nvn_tex_copy(&d, stage, l, k, &rg, want + at + (uint64_t)w * h * dl * bpb * k, false);
        at += (uint64_t)w * h * dl * bpb * layers;
    }
    if (ok) {
        nvn_vk_begin(&r);
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = v.image,
                                    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        /* In, out, and back in from out, in one batch: a write-back and an upload of the same storage after it
         * need no wait between them (upload_body). */
        ok = move_at(&r, &v, in.addr, false) && move_at(&r, &v, out.addr, true);
        if (ok) {
            VkClearColorValue zero = { .uint32 = { 0, 0, 0, 0 } };
            VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers };
            nvn_vk_barrier(g.cb);
            VK(vkCmdClearColorImage)(g.cb, v.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
            ok = move_at(&r, &v, out.addr, false);
        }
        if (ok) {
            VK(vkCmdCopyImageToBuffer)(g.cb, v.image, VK_IMAGE_LAYOUT_GENERAL, lin.buf, levels, bic);
            nvn_vk_barrier(g.cb);
        }
        ok = nvn_vk_flush(&r) && ok;
    }
    if (ok) {
        memcpy(stage, lin.map, texels * bpb);
        ok = memcmp(stage, want, texels * bpb) == 0;
        if (ok)
            memcpy(stage, out.map, d.size);
    }
    at = 0;
    for (uint32_t l = 0; ok && l < levels; l++) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint32_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < layers; k++)
            ok = nvn_tex_copy(&d, stage, l, k, &rg, got + at + (uint64_t)w * h * dl * bpb * k, false);
        at += (uint64_t)w * h * dl * bpb * layers;
    }
    ok = ok && memcmp(got, want, texels * bpb) == 0;
    uint8_t *cpu = ok ? calloc(1, d.size) : NULL;
    ok = ok && cpu;
    at = 0;
    for (uint32_t l = 0; ok && l < levels; l++) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint32_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < layers; k++)
            ok = nvn_tex_copy(&d, cpu, l, k, &rg, want + at + (uint64_t)w * h * dl * bpb * k, true);
        at += (uint64_t)w * h * dl * bpb * layers;
    }
    ok = ok && memcmp(cpu, stage, d.size) == 0;
    free(stage);
    free(cpu);
    free(want);
    free(got);
    if (v.image)
        VK(vkDestroyImage)(g.dev, v.image, NULL);
    if (v.memory)
        VK(vkFreeMemory)(g.dev, v.memory, NULL);
    dev_buf_free(&in);
    dev_buf_free(&out);
    dev_buf_free(&lin);
    return ok;
}

/**
 * @brief One packed-upload case of nvn_untile_check: random guest bytes (depth values in [0, 1) for a depth format,
 * which a buffer copy into a depth image only defines there) go into an image through nvn_untile_upload_packed, and
 * the image's texels or blocks, copied out by the device, must equal what nvn_tex_copy reads from the storage.
 */
static bool check_packed_case(nvn_tex_desc d, uint32_t seed)
{
    if (!nvn_tex_layout_block(&d, d.block_h))
        return false;
    uint32_t bpb, bw, bh;
    nvn_tex_format(d.format, &bpb, &bw, &bh);
    bool volume = d.target == NVN_TARGET_3D;
    uint32_t levels = d.levels ? d.levels : 1;
    uint32_t layers = volume ? 1 : d.target == NVN_TARGET_CUBEMAP ? 6 : d.depth ? d.depth : 1;
    uint64_t bytes = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint64_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint64_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        bytes += (w + bw - 1) / bw * ((h + bh - 1) / bh) * dl * layers * bpb;
    }
    dev_buf in = { 0 }, lin = { 0 };
    vimg v;
    memset(&v, 0, sizeof v);
    v.d = d;
    v.format = nvn_vk_format(d.format, &v.aspect);
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                             .format = v.format,
                             .extent = { d.width, d.height, volume ? d.depth : 1 },
                             .mipLevels = levels,
                             .arrayLayers = layers,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    bool ok = dev_buf_new(&in, d.size) && dev_buf_new(&lin, bytes) && VK(vkCreateImage)(g.dev, &ci, NULL, &v.image) == VK_SUCCESS;
    if (ok) {
        VkMemoryRequirements req;
        VK(vkGetImageMemoryRequirements)(g.dev, v.image, &req);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = req.size,
                                     .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        ok = VK(vkAllocateMemory)(g.dev, &mai, NULL, &v.memory) == VK_SUCCESS &&
             VK(vkBindImageMemory)(g.dev, v.image, v.memory, 0) == VK_SUCCESS;
    }
    uint8_t *want = ok ? malloc(bytes) : NULL;
    uint8_t *stage = ok ? malloc(d.size > bytes ? d.size : bytes) : NULL;
    ok = ok && want && stage;
    if (ok) {
        uint32_t x = seed * 2654435761u + 1;
        for (uint64_t i = 0; i < d.size; i++) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            stage[i] = (uint8_t)x;
        }
        if (v.aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
            for (uint64_t i = 0; i + 4 <= d.size; i += 4) {
                float f = (float)(rl_ld32(stage, i) >> 8) / 16777216.0f;
                memcpy(stage + i, &f, 4);
            }
        memcpy(in.map, stage, d.size);
    }
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    for (uint32_t l = 0; ok && l < levels; l++) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        uint32_t dl = volume ? (d.depth >> l ? d.depth >> l : 1) : 1;
        uint64_t layer_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * dl * bpb;
        bic[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                      .imageSubresource = { v.aspect, l, 0, layers },
                                      .imageExtent = { w, h, dl } };
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < layers; k++)
            ok = nvn_tex_copy(&d, stage, l, k, &rg, want + at + layer_bytes * k, false);
        at += layer_bytes * layers;
    }
    replay r = { 0 };
    if (ok) {
        nvn_vk_begin(&r);
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = v.image,
                                    .subresourceRange = { v.aspect, 0, levels, 0, layers } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        ok = packable(&v) && packed_at(&r, &v, in.addr);
        if (ok) {
            VK(vkCmdCopyImageToBuffer)(g.cb, v.image, VK_IMAGE_LAYOUT_GENERAL, lin.buf, levels, bic);
            nvn_vk_barrier(g.cb);
        }
        ok = nvn_vk_flush(&r) && ok;
    }
    if (ok) {
        memcpy(stage, lin.map, bytes);
        ok = memcmp(stage, want, bytes) == 0;
    }
    free(stage);
    free(want);
    if (v.image)
        VK(vkDestroyImage)(g.dev, v.image, NULL);
    if (v.memory)
        VK(vkFreeMemory)(g.dev, v.memory, NULL);
    dev_buf_free(&in);
    dev_buf_free(&lin);
    return ok;
}

/**
 * @brief One depth case of nvn_untile_check: random guest bytes (D32F values in [0, 1), any D16 bits) go into a depth
 * image through its color twin and out again into a zeroed buffer, in one batch. The image's texels, copied out by the
 * device, must equal what nvn_tex_copy reads from the storage, and the written-back storage must equal what the CPU
 * write-back leaves in a zeroed storage, padding included.
 */
static bool check_depth_case(nvn_tex_desc d, uint32_t seed)
{
    if (!nvn_tex_layout(&d))
        return false;
    uint32_t bpb, bw, bh;
    nvn_tex_format(d.format, &bpb, &bw, &bh);
    uint32_t levels = d.levels ? d.levels : 1, layers = d.depth ? d.depth : 1;
    uint64_t texels = 0;
    for (uint32_t l = 0; l < levels; l++)
        texels += (uint64_t)(d.width >> l ? d.width >> l : 1) * (d.height >> l ? d.height >> l : 1) * layers;
    dev_buf in = { 0 }, out = { 0 }, lin = { 0 };
    vimg v;
    memset(&v, 0, sizeof v);
    v.d = d;
    v.storage = 0x1000;
    v.format = nvn_vk_format(d.format, &v.aspect);
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = v.format,
                             .extent = { d.width, d.height, 1 },
                             .mipLevels = levels,
                             .arrayLayers = layers,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    bool ok = dev_buf_new(&in, d.size) && dev_buf_new(&out, d.size) && dev_buf_new(&lin, texels * bpb) &&
              VK(vkCreateImage)(g.dev, &ci, NULL, &v.image) == VK_SUCCESS;
    if (ok) {
        VkMemoryRequirements req;
        VK(vkGetImageMemoryRequirements)(g.dev, v.image, &req);
        ok = (v.memory = device_memory(req)) && VK(vkBindImageMemory)(g.dev, v.image, v.memory, 0) == VK_SUCCESS;
    }
    uint8_t *want = ok ? malloc(texels * bpb) : NULL, *cpu = ok ? calloc(1, d.size) : NULL;
    uint8_t *stage = ok ? malloc(d.size > texels * bpb ? d.size : texels * bpb) : NULL;
    ok = ok && want && cpu && stage;
    if (ok) {
        uint32_t x = seed * 2654435761u + 1;
        for (uint64_t i = 0; i < d.size; i++) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            stage[i] = (uint8_t)x;
        }
        if (bpb == 4)
            for (uint64_t i = 0; i + 4 <= d.size; i += 4) {
                float f = (float)(rl_ld32(stage, i) >> 8) / 16777216.0f;
                memcpy(stage + i, &f, 4);
            }
        memcpy(in.map, stage, d.size);
        memset(out.map, 0, d.size);
    }
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    for (uint32_t l = 0; ok && l < levels; l++) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        bic[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                      .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, l, 0, layers },
                                      .imageExtent = { w, h, 1 } };
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, 1 };
        for (uint32_t k = 0; ok && k < layers; k++)
            ok = nvn_tex_copy(&d, stage, l, k, &rg, want + at + (uint64_t)w * h * bpb * k, false) &&
                 nvn_tex_copy(&d, cpu, l, k, &rg, want + at + (uint64_t)w * h * bpb * k, true);
        at += (uint64_t)w * h * bpb * layers;
    }
    replay r = { 0 };
    if (ok) {
        nvn_vk_begin(&r);
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = v.image,
                                    .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, levels, 0, layers } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        ok = depth_move(&r, &v, in.addr, false);
        if (ok) {
            VK(vkCmdCopyImageToBuffer)(g.cb, v.image, VK_IMAGE_LAYOUT_GENERAL, lin.buf, levels, bic);
            nvn_vk_barrier(g.cb);
            ok = depth_move(&r, &v, out.addr, true);
        }
        ok = nvn_vk_flush(&r) && ok;
    }
    if (ok) {
        memcpy(stage, lin.map, texels * bpb);
        ok = memcmp(stage, want, texels * bpb) == 0;
        if (ok) {
            memcpy(stage, out.map, d.size);
            ok = memcmp(cpu, stage, d.size) == 0;
        }
    }
    free(stage);
    free(want);
    free(cpu);
    nvn_untile_depth_free(&v);
    if (v.image)
        VK(vkDestroyImage)(g.dev, v.image, NULL);
    if (v.memory)
        VK(vkFreeMemory)(g.dev, v.memory, NULL);
    dev_buf_free(&in);
    dev_buf_free(&out);
    dev_buf_free(&lin);
    return ok;
}

#ifdef RL_NVN_BEGIN_TEST
#include "nvn_begin_check.h"

bool nvn_untile_test_begin(nvn_begin_untile_case which)
{
    replay r = { 0 };
    nvn_tex_desc d = { .target = 1, .format = which == BEGIN_DEPTH_TWIN_UPLOAD ? 50 : 37,
                       .width = 16, .height = 16, .depth = 1, .levels = 1 };
    if (!ready() || !nvn_tex_layout(&d))
        return false;
    vimg v = { .d = d };
    v.format = nvn_vk_format(d.format, &v.aspect);
    const uint64_t address = 0x10000;
    if (which == BEGIN_UNTILE)
        (void)move_at(&r, &v, address, false);
    else if (which == BEGIN_PACKED)
        (void)packed_at(&r, &v, address);
    else
        (void)depth_move(&r, &v, address, false);
    return r.begin_failed;
}
#endif

int nvn_untile_check(uint32_t seed)
{
    if (!nvn_vk_ready() || !ready())
        return -1;
    static const nvn_tex_desc cases[] = {
        { .target = 1, .format = 56, .width = 2560, .height = 1440, .levels = 1 },
        { .target = 1, .format = 37, .width = 301, .height = 77, .levels = 4 },
        { .target = 1, .format = 63, .width = 1920, .height = 1080, .levels = 1 },
        { .target = NVN_TARGET_3D, .format = 11, .width = 120, .height = 68, .depth = 16, .levels = 1 },
        { .target = NVN_TARGET_3D, .format = 41, .width = 33, .height = 17, .depth = 9, .levels = 3 },
        { .target = 4, .format = 46, .width = 37, .height = 21, .depth = 3, .levels = 2 },
        { .target = 1, .format = 37, .width = 300, .height = 50, .levels = 1, .flags = 1u << 4 },
        /* 1 and 2-byte texels, moved a word at a time: the sizes of the render targets that share memory in the game's frames */
        { .target = 1, .format = 1, .width = 656, .height = 113, .levels = 1 },
        { .target = 1, .format = 1, .width = 306, .height = 104, .levels = 1 },
        { .target = 1, .format = 1, .width = 262, .height = 104, .levels = 1 },
        { .target = 1, .format = 1, .width = 154, .height = 98, .levels = 1 },
        { .target = 1, .format = 1, .width = 1920, .height = 1080, .levels = 1 },
        { .target = 1, .format = 1, .width = 301, .height = 77, .levels = 4 },
        { .target = 1, .format = 1, .width = 300, .height = 50, .levels = 1, .flags = 1u << 4 },
        { .target = 4, .format = 1, .width = 37, .height = 21, .depth = 3, .levels = 2 },
        { .target = 1, .format = 5, .width = 301, .height = 77, .levels = 4 },
        { .target = 1, .format = 5, .width = 150, .height = 50, .levels = 1, .flags = 1u << 4 },
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
        if (!check_case(cases[i], seed + i))
            return (int)i + 1;
    static const nvn_tex_desc packed[] = {
        { .target = 1, .format = 52, .width = 1920, .height = 1080, .levels = 1 },
        { .target = 1, .format = 70, .width = 301, .height = 77, .levels = 4 },
        { .target = 1, .format = 75, .width = 256, .height = 256, .levels = 9 },
        { .target = 4, .format = 75, .width = 64, .height = 32, .depth = 3, .levels = 2 },
        { .target = 1, .format = 70, .width = 200, .height = 40, .levels = 1, .flags = 1u << 4 },
        { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1, .block_h = 4 },
        { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1, .block_h = 16 },
        { .target = 4, .format = 77, .width = 3056, .height = 868, .depth = 3, .levels = 1 },
    };
    for (uint32_t i = 0; i < sizeof packed / sizeof packed[0]; i++)
        if (!check_packed_case(packed[i], seed + 50 + i))
            return 50 + (int)i;
    /* depth images through their color twin: the depth chain and the shadow map the game's frames alias */
    static const nvn_tex_desc depths[] = {
        { .target = 1, .format = 52, .width = 213, .height = 120, .levels = 1 },
        { .target = 1, .format = 52, .width = 854, .height = 480, .levels = 1 },
        { .target = 1, .format = 50, .width = 1000, .height = 1000, .levels = 1 },
        { .target = 1, .format = 50, .width = 301, .height = 77, .levels = 4 },
        { .target = 4, .format = 52, .width = 64, .height = 32, .depth = 3, .levels = 2 },
    };
    for (uint32_t i = 0; i < sizeof depths / sizeof depths[0]; i++)
        if (!check_depth_case(depths[i], seed + 80 + i))
            return 80 + (int)i;
    vimg outside = { .storage = 0x1000, .d = cases[0], .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .storage_ok = true };
    nvn_tex_layout(&outside.d);
    return nvn_untile_can(&outside) ? 100 : 0;
}
