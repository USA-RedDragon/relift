/**
 * @file nvn_pools.c
 * @brief The pool table: every imported guest memory pool as pieces of storage buffers, for the translation's search
 * of global accesses no route or slot takes (gpus/nv translate/mem/pools.rs).
 *
 * Set NVN_POOL_SET holds at binding NVN_POOL_ARRAY_BINDING an array of storage buffers, one per piece, and at
 * NVN_POOL_TABLE_BINDING a buffer of words: the number of pieces, then from word NVN_POOL_TABLE_FIRST, four words a
 * piece, the low and high words of the GPU address its descriptor starts at and its size, sorted by address, piece k
 * element k. A pool past the device's storage buffer range is cut into pieces of at most that range, each starting at
 * the storage buffer alignment below its first byte. Each batch slot has its own set and table, rewritten when the
 * pools changed since it was written last; both bindings are update-after-bind, so a rewrite before the batch's
 * submit reaches the draws it recorded. A pool's buffer is destroyed only after the device is idle (nvn_vk_unimport),
 * so no piece is gone under a batch in flight.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"

#include <stdlib.h>
#include <string.h>

#define MAX_PIECES (1u << NVN_POOL_SEARCH_STEPS)

static bool write_slot_held(uint32_t slot);
static bool write_pieces(uint32_t slot, nvn_span *sp, uint32_t n, uint64_t gen);

static struct {
    VkDescriptorSetLayout layout, empty;
    VkDescriptorPool pool;
    VkDescriptorSet set[NVN_SLOTS];
    staging table[NVN_SLOTS];
    uint64_t gen[NVN_SLOTS];
    bool written[NVN_SLOTS];
    uint32_t cap, pieces, spans, dropped, regions;
    bool failed;
} P;

VkDescriptorSetLayout nvn_empty_layout(void)
{
    if (!P.empty) {
        VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &P.empty) != VK_SUCCESS)
            P.empty = NULL;
    }
    return P.empty;
}

VkDescriptorSetLayout nvn_pools_layout(void)
{
    if (P.layout || P.failed)
        return P.layout;
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    uint32_t lim = p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers;
    if (p12.maxDescriptorSetUpdateAfterBindStorageBuffers < lim)
        lim = p12.maxDescriptorSetUpdateAfterBindStorageBuffers;
    /* room for the stage's other storage buffers */
    P.cap = lim > MAX_PIECES + 256 ? MAX_PIECES : lim > 512 ? lim - 256 : 0;
    if (!P.cap) {
        P.failed = true;
        rl_log(RL_LOG_WARN, "nvn", "no pool table: the device binds %u update-after-bind storage buffers", lim);
        return NULL;
    }
    VkDescriptorSetLayoutBinding b[2] = {
        { NVN_POOL_ARRAY_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, P.cap, VK_SHADER_STAGE_ALL, NULL },
        { NVN_POOL_TABLE_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL },
    };
    VkDescriptorBindingFlags f[2] = { VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                                      VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT };
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = 2, .pBindingFlags = f
    };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .pNext = &fi,
                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                                           .bindingCount = 2,
                                           .pBindings = b };
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, (P.cap + 1) * NVN_SLOTS };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                       .maxSets = NVN_SLOTS,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &P.layout) != VK_SUCCESS ||
        VK(vkCreateDescriptorPool)(g.dev, &pci, NULL, &P.pool) != VK_SUCCESS) {
        P.failed = true;
        P.layout = NULL;
        rl_log(RL_LOG_WARN, "nvn", "no pool table: the device cannot make its set");
        return NULL;
    }
    VkDescriptorSetLayout ls[NVN_SLOTS];
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        ls[i] = P.layout;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = P.pool,
                                       .descriptorSetCount = NVN_SLOTS,
                                       .pSetLayouts = ls };
    bool ok = VK(vkAllocateDescriptorSets)(g.dev, &ai, P.set) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < NVN_SLOTS; i++)
        ok = nvn_vk_staging_new_gpu(&P.table[i], 4ull * (NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * P.cap + NVN_POOL_INDEX_WORDS));
    if (!ok) {
        P.failed = true;
        rl_log(RL_LOG_WARN, "nvn", "no pool table: the device cannot make its set or table");
    }
    rl_log(RL_LOG_INFO, "nvn", "pool table: up to %u pieces", P.cap);
    return P.layout;
}

static int piece_cmp(const void *a, const void *b)
{
    uint64_t x = ((const nvn_pool_piece *)a)->gpu, y = ((const nvn_pool_piece *)b)->gpu;
    return x < y ? -1 : x > y;
}

uint32_t nvn_pool_pieces(const nvn_span *sp, uint32_t n, uint64_t range, uint64_t align, nvn_pool_piece *pc,
                         uint32_t cap, uint32_t *dropped)
{
    uint32_t np = 0;
    *dropped = 0;
    range -= range % align;
    for (uint32_t i = 0; i < n; i++) {
        /* the buffer offset of the span's first byte, down to the alignment */
        uint64_t first = sp[i].memory - sp[i].base, lead = first % align;
        uint64_t off = first - lead, gpu = sp[i].gpu - lead, left = sp[i].size + lead;
        while (left) {
            uint64_t size = left > range ? range : left;
            if (np == cap) {
                (*dropped)++;
                break;
            }
            pc[np++] = (nvn_pool_piece){ gpu, size, off, sp[i].buf };
            gpu += size;
            off += size;
            left -= size;
        }
    }
    qsort(pc, np, sizeof *pc, piece_cmp);
    return np;
}

/** @brief The pieces of pc (n, sorted by address) that start at or below address a. */
static uint32_t count_at_or_below(const nvn_pool_piece *pc, uint32_t n, uint64_t a)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (pc[mid].gpu <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/** @brief Writes the count of the pieces at or below each of the n units of 1 << shift bytes from start into w + at. */
static void unit_counts(uint32_t *w, uint32_t at, const nvn_pool_piece *pc, uint32_t n, uint64_t start, uint32_t units,
                        uint32_t shift)
{
    for (uint32_t u = 0; u < units; u++)
        w[at + u] = count_at_or_below(pc, n, start + ((uint64_t)u << shift));
}

/** @brief Whether more than one piece starts in [start, start + (1 << shift)): a unit the next level splits. */
static bool splits(const nvn_pool_piece *pc, uint32_t n, uint64_t start, uint32_t shift)
{
    return count_at_or_below(pc, n, start + ((uint64_t)1 << shift) - 1) - count_at_or_below(pc, n, start) > 1;
}

uint32_t nvn_pool_index(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t first, uint32_t words)
{
    const uint32_t top = 1u << NVN_POOL_TOP_BITS;
    const uint32_t per2 = 1u << (NVN_POOL_TOP_SHIFT - NVN_POOL_REGION_SHIFT);
    const uint32_t per3 = 1u << (NVN_POOL_REGION_SHIFT - NVN_POOL_CHUNK_SHIFT);
    if (words < top) {
        w[1] = w[2] = w[3] = 0;
        return 0;
    }
    uint32_t next = first + top;
    unit_counts(w, first, pc, n, 0, top, NVN_POOL_TOP_SHIFT);
    for (uint32_t t = 0; t < top; t++) {
        uint64_t gs = (uint64_t)t << NVN_POOL_TOP_SHIFT;
        if (!splits(pc, n, gs, NVN_POOL_TOP_SHIFT) || next + per2 > first + words)
            continue;
        uint32_t b2 = next;
        next += per2;
        unit_counts(w, b2, pc, n, gs, per2, NVN_POOL_REGION_SHIFT);
        w[first + t] = b2 | 1u << 31;
        for (uint32_t r = 0; r < per2; r++) {
            uint64_t rs = gs + ((uint64_t)r << NVN_POOL_REGION_SHIFT);
            if (!splits(pc, n, rs, NVN_POOL_REGION_SHIFT) || next + per3 > first + words)
                continue;
            unit_counts(w, next, pc, n, rs, per3, NVN_POOL_CHUNK_SHIFT);
            w[b2 + r] = next | 1u << 31;
            next += per3;
        }
    }
    w[1] = top;
    w[2] = first;
    /* past the 43 bits the top level covers: the pieces below that, the search going on from there (host
     * addresses as gpu addresses, e.g. llvmpipe, sit past it) */
    w[3] = count_at_or_below(pc, n, ((uint64_t)top << NVN_POOL_TOP_SHIFT) - 1);
    return next - first;
}

uint32_t nvn_pool_index_lookup(const uint32_t *w, uint64_t a, uint32_t *counted)
{
    uint32_t n = w[0], lo = (uint32_t)a, hi = (uint32_t)(a >> 32);
    bool intop = hi < (1u << (NVN_POOL_TOP_BITS + NVN_POOL_TOP_SHIFT - 32));
    uint32_t gb = (hi << (32 - NVN_POOL_TOP_SHIFT)) | (lo >> NVN_POOL_TOP_SHIFT);
    uint32_t v1 = w[intop ? w[2] + gb : 0];
    bool p1 = intop && (v1 >> 31);
    uint32_t r = (lo >> NVN_POOL_REGION_SHIFT) & ((1u << (NVN_POOL_TOP_SHIFT - NVN_POOL_REGION_SHIFT)) - 1);
    uint32_t v2 = w[p1 ? (v1 & 0x7fffffffu) + r : 0];
    bool p2 = p1 && (v2 >> 31);
    uint32_t c = (lo >> NVN_POOL_CHUNK_SHIFT) & ((1u << (NVN_POOL_REGION_SHIFT - NVN_POOL_CHUNK_SHIFT)) - 1);
    uint32_t v3 = w[p2 ? (v2 & 0x7fffffffu) + c : 0];
    uint32_t first = intop ? (p2 ? v3 : p1 ? v2 : v1) : w[3];
    uint32_t steps = 0;
    for (;;) {
        bool more = first < n;
        const uint32_t *e = w + NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * (more ? first : 0);
        uint64_t start = e[0] | (uint64_t)e[1] << 32;
        first++;
        steps++;
        if (!(more && start <= a))
            break;
    }
    if (counted)
        *counted = steps;
    return first - 1;
}

uint32_t nvn_pool_table_words(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t cap, uint32_t index_words)
{
    w[0] = n;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t *e = w + NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * k;
        e[0] = (uint32_t)pc[k].gpu;
        e[1] = (uint32_t)(pc[k].gpu >> 32);
        e[2] = (uint32_t)pc[k].size;
        e[3] = 0;
    }
    return nvn_pool_index(w, pc, n, NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * cap, index_words);
}

/**
 * @brief Writes slot's table and descriptors for the current pools. The pool table's read lock is held from the spans'
 * snapshot through the descriptor update: a finalized or discarded pool leaves the table under its write lock before
 * its buffer is destroyed, so no descriptor is written with a buffer another thread destroyed meanwhile (which the
 * host driver does not survive).
 */
static bool write_slot(uint32_t slot)
{
    nvn_pools_hold();
    bool ok = write_slot_held(slot);
    nvn_pools_release();
    return ok;
}

/** @brief Writes slot's table and descriptors for the n spans sp (generation gen), which it frees. */
static bool write_pieces(uint32_t slot, nvn_span *sp, uint32_t n, uint64_t gen)
{
    uint64_t range = g.max_storage_range ? g.max_storage_range : UINT32_MAX;
    uint32_t cap = P.cap;
    nvn_pool_piece *pc = malloc(cap * sizeof *pc);
    VkDescriptorBufferInfo *bi = malloc(cap * sizeof *bi);
    if (!pc || !bi) {
        free(sp);
        free(pc);
        free(bi);
        return false;
    }
    uint32_t np = nvn_pool_pieces(sp, n, range, g.storage_align, pc, cap, &P.dropped);
    uint32_t *w = (uint32_t *)(void *)P.table[slot].map;
    VkWriteDescriptorSet wr[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = P.set[slot],
          .dstBinding = NVN_POOL_ARRAY_BINDING,
          .descriptorCount = np,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = P.set[slot],
          .dstBinding = NVN_POOL_TABLE_BINDING,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &(VkDescriptorBufferInfo){ P.table[slot].buf, 0, VK_WHOLE_SIZE } },
    };
    for (uint32_t k = 0; k < np; k++) {
        bi[k] = (VkDescriptorBufferInfo){ (VkBuffer)pc[k].buf, pc[k].off, pc[k].size };
        /* a piece at 0 matches a null address a program searches for (the check stops at the next sync) */
        if (!pc[k].gpu)
            nvn_mirror_check_null("a pool table piece", NULL, 0, k, 0, pc[k].size, NULL);
    }
    P.regions = nvn_pool_table_words(w, pc, np, cap, NVN_POOL_INDEX_WORDS);
    if (np)
        VK(vkUpdateDescriptorSets)(g.dev, 2, wr, 0, NULL);
    else
        VK(vkUpdateDescriptorSets)(g.dev, 1, &wr[1], 0, NULL);
    P.gen[slot] = gen;
    P.written[slot] = true;
    P.pieces = np;
    P.spans = n;
    free(sp);
    free(pc);
    free(bi);
    return true;
}

void (*nvn_pools_between_hook)(void);

/** @brief write_slot with the pool table's read lock held (nvn_pools_hold). */
static bool write_slot_held(uint32_t slot)
{
    uint32_t n = 0;
    uint64_t gen = nvn_pool_spans_held(NULL, 0, &n);
    nvn_span *sp = malloc((n ? n : 1) * sizeof *sp);
    if (!sp)
        return false;
    gen = nvn_pool_spans_held(sp, n, &n);
    if (nvn_pools_between_hook)
        nvn_pools_between_hook();
    return write_pieces(slot, sp, n, gen);
}

VkDescriptorSet nvn_pools_set(uint32_t slot)
{
    if (!nvn_pools_layout() || P.failed || slot >= NVN_SLOTS)
        return NULL;
    if ((!P.written[slot] || P.gen[slot] != nvn_pool_generation()) && !write_slot(slot))
        return NULL;
    return P.set[slot];
}

void nvn_pools_counts(uint32_t *pieces, uint32_t *spans, uint32_t *dropped)
{
    *pieces = P.pieces;
    *spans = P.spans;
    *dropped = P.dropped;
}