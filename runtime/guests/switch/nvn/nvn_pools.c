#include "nvn_memory.h"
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PIECES (1u << NVN_POOL_SEARCH_STEPS)

static bool write_slot_held(uint32_t slot, nvn_rec_seg *seg);
static bool write_pieces(uint32_t slot, nvn_span *sp, uint32_t n, uint64_t gen, nvn_rec_seg *seg);

static struct {
    VkDescriptorSetLayout layout, empty;
    VkDescriptorPool pool;
    VkDescriptorSet set[NVN_SLOTS];
    staging table[NVN_SLOTS];
    uint64_t gen[NVN_SLOTS];
    bool written[NVN_SLOTS];
    nvn_pool_pt pt[NVN_SLOTS];
    uint64_t page_words, page_writes;
    uint32_t cap, pieces, spans, dropped, regions, page_blocks, last;
    uint32_t directory[NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * MAX_PIECES + NVN_POOL_INDEX_WORDS];
    bool failed;
} P;

VkDescriptorSetLayout nvn_empty_layout(void)
{
    if (!P.empty && NVN_OWNER("make an empty layout"))
        return NULL;
    if (!P.empty) {
        VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &P.empty) != VK_SUCCESS)
            P.empty = NULL;
    }
    return P.empty;
}

VkDescriptorSetLayout nvn_pools_layout(void)
{
    if (!P.layout && NVN_OWNER("make a pool layout"))
        return NULL;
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
        ok = nvn_vk_staging_new_gpu(&P.table[i], 4ull * (NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * P.cap +
                                                           NVN_POOL_INDEX_WORDS + NVN_POOL_PAGE_WORDS));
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
            pc[np++] = (nvn_pool_piece){ gpu, size, off, sp[i].buf, 0 };
            gpu += size;
            off += size;
            left -= size;
        }
    }
    qsort(pc, np, sizeof *pc, piece_cmp);
    for (uint32_t k = 0; k < np; k++)
        pc[k].slot = k;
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

/** @brief Advance the sorted piece count from the previous unit. A piece on the boundary belongs to
 * the initial count, not to the starts strictly inside the unit that can require a finer level. */
static uint32_t count_before(const nvn_pool_piece *pc, uint32_t n, uint32_t at, uint64_t end)
{
    while (at < n && pc[at].gpu < end)
        at++;
    return at;
}

uint64_t nvn_pool_index_builds;

uint32_t nvn_pool_index(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t first, uint32_t words)
{
    const uint32_t top = 1u << NVN_POOL_TOP_BITS;
    const uint32_t per2 = 1u << (NVN_POOL_TOP_SHIFT - NVN_POOL_REGION_SHIFT);
    const uint32_t per3 = 1u << (NVN_POOL_REGION_SHIFT - NVN_POOL_CHUNK_SHIFT);
    if (words < top) {
        w[1] = w[2] = w[3] = 0;
        return 0;
    }
    /* Each level advances its own cursor once through the pieces it covers. A child starts with the
     * parent's count and need only visit pieces inside that parent. Keep allocation in address order
     * so running out of index space splits exactly the same units as the lookup expects. */
    uint32_t next = first + top, end = 0;
    for (uint32_t t = 0; t < top; t++) {
        uint64_t gs = (uint64_t)t << NVN_POOL_TOP_SHIFT;
        uint32_t begin = count_before(pc, n, end, gs + 1);
        end = count_before(pc, n, begin, gs + (1ull << NVN_POOL_TOP_SHIFT));
        w[first + t] = begin;
        if (end - begin <= 1 || next + per2 > first + words)
            continue;
        uint32_t b2 = next, rend = begin;
        next += per2;
        w[first + t] = b2 | 1u << 31;
        for (uint32_t r = 0; r < per2; r++) {
            uint64_t rs = gs + ((uint64_t)r << NVN_POOL_REGION_SHIFT);
            uint32_t k = count_before(pc, end, rend, rs + 1);
            rend = count_before(pc, end, k, rs + (1ull << NVN_POOL_REGION_SHIFT));
            w[b2 + r] = k;
            if (rend - k <= 1 || next + per3 > first + words)
                continue;
            w[b2 + r] = next | 1u << 31;
            for (uint32_t c = 0; c < per3; c++) {
                k = count_before(pc, rend, k, rs + ((uint64_t)c << NVN_POOL_CHUNK_SHIFT) + 1);
                w[next++] = k;
            }
        }
    }
    w[1] = top;
    w[2] = first;
    w[3] = end; /* pieces below the 43-bit limit; wider addresses search from here */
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

/** @brief Units and top entries of a block of the page table. */
#define PT_UNITS (1u << NVN_POOL_TOP_BITS)
#define PT_PER NVN_POOL_PAGES_PER_BLOCK
#define PT_FAN (1u << NVN_POOL_FAN_BITS)

static uint64_t piece_last(const nvn_pool_piece *p);

/** @brief The word block b's entries start at, for a page table at dir. */
static uint32_t block_word(uint32_t dir, uint32_t b)
{
    return dir + PT_UNITS + NVN_POOL_ENTRY_WORDS + b * NVN_POOL_ENTRY_WORDS * PT_PER;
}

/** @brief The word child group g starts at, for a page table at dir with blocks blocks. */
static uint32_t group_word(uint32_t dir, uint32_t blocks, uint32_t gi)
{
    return block_word(dir, blocks) + gi * NVN_POOL_GROUP_WORDS;
}

/** @brief A free child group of st, or UINT32_MAX when all are taken. */
static uint32_t group_take(nvn_pool_pt *st)
{
    if (st->nfree)
        return st->free_groups[--st->nfree];
    return st->groups_next < NVN_POOL_PAGE_GROUPS ? st->groups_next++ : UINT32_MAX;
}

/** @brief Frees the child groups top entry t owns. */
static void groups_free(nvn_pool_pt *st, uint32_t t)
{
    for (uint32_t gi = st->head[t]; gi; gi = st->gnext[gi - 1u])
        st->free_groups[st->nfree++] = gi - 1u;
    st->head[t] = 0;
}

/** @brief The hits of piece p from byte s: the bytes from s it holds, at most cap (0 when it ends before s). */
static uint32_t hits_from(const nvn_pool_piece *p, uint64_t s, uint32_t cap)
{
    if (!p->size)
        return 0;
    uint64_t last = piece_last(p);
    if (last < s)
        return 0;
    return last - s >= cap ? cap : (uint32_t)(last - s + 1u);
}

/**
 * @brief Writes at e the entry of the 1 << sh bytes from s for the n pieces pc (children from st's free groups, owned
 * by top entry t): the search's answer below and from the one piece start past s, or children when two or more
 * distinct starts lie past s. Returns the words written.
 */
static uint64_t entry(nvn_pool_pt *st, uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir, uint32_t t,
                      uint32_t *e, uint64_t s, uint32_t sh)
{
    const uint64_t len = (uint64_t)1 << sh;
    uint32_t c0 = count_at_or_below(pc, n, s), c1 = count_at_or_below(pc, n, s + (len - 1));
    uint32_t x[NVN_POOL_ENTRY_WORDS] = { 0 };
    uint64_t words = NVN_POOL_ENTRY_WORDS;
    if (c1 > c0 && pc[c0].gpu != pc[c1 - 1].gpu) {
        /* two or more starts past s: children (a byte has none past it, so sh >= NVN_POOL_FAN_BITS here) */
        uint32_t gi = group_take(st);
        if (gi == UINT32_MAX) {
            st->missing++;
        } else {
            st->gnext[gi] = st->head[t];
            st->head[t] = gi + 1u;
            uint32_t at = group_word(dir, st->blocks, gi);
            x[7] = at;
            for (uint32_t q = 0; q < PT_FAN; q++)
                words += entry(st, w, pc, n, dir, t, w + at + q * NVN_POOL_ENTRY_WORDS,
                               s + ((uint64_t)q << (sh - NVN_POOL_FAN_BITS)), sh - NVN_POOL_FAN_BITS);
        }
    } else {
        uint32_t split = c1 > c0 ? (uint32_t)(pc[c1 - 1].gpu - s) : (uint32_t)len;
        x[6] = split;
        if (c0) {
            const nvn_pool_piece *p = &pc[c0 - 1];
            x[0] = p->slot;
            x[1] = (uint32_t)(s - p->gpu);
            x[2] = hits_from(p, s, split);
        }
        if (c1 > c0) {
            /* the hits of a piece starting at the split end where it does (from s), at most the entry's end */
            const nvn_pool_piece *p = &pc[c1 - 1];
            x[3] = p->slot;
            x[4] = (uint32_t)(s - p->gpu); /* wraps: the split's byte is 0 */
            x[5] = p->size ? split + hits_from(p, p->gpu, (uint32_t)len - split) : split;
        }
    }
    memcpy(e, x, sizeof x);
    return words;
}

/** @brief Writes top entries p0..p1 of block b of unit u (and their children) for the n pieces pc; returns the words. */
static uint64_t write_pages(nvn_pool_pt *st, uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir,
                            uint32_t u, uint32_t b, uint32_t p0, uint32_t p1)
{
    uint64_t start = (uint64_t)u << NVN_POOL_TOP_SHIFT, words = 0;
    uint32_t *e = w + block_word(dir, b);
    for (uint32_t p = p0; p <= p1; p++) {
        uint32_t t = b * PT_PER + p;
        groups_free(st, t);
        words += entry(st, w, pc, n, dir, t, e + p * NVN_POOL_ENTRY_WORDS, start + ((uint64_t)p << NVN_POOL_PAGE_SHIFT),
                       NVN_POOL_PAGE_SHIFT);
    }
    return words;
}

/**
 * @brief The directory the n pieces pc give (a block number + 2 for at most blocks units some piece overlaps, else
 * NVN_POOL_PAGE_DIR_MISS); units over the room and a piece reaching past the 43 bits count in *missing.
 */
static void directory(uint32_t *d, const nvn_pool_piece *pc, uint32_t n, uint32_t blocks, uint64_t *missing)
{
    for (uint32_t u = 0; u < PT_UNITS; u++)
        d[u] = NVN_POOL_PAGE_DIR_MISS;
    for (uint32_t k = 0; k < n; k++) {
        if (!pc[k].size)
            continue;
        uint64_t last = piece_last(&pc[k]);
        uint64_t a = pc[k].gpu >> NVN_POOL_TOP_SHIFT, z = last >> NVN_POOL_TOP_SHIFT;
        if (z >= PT_UNITS)
            (*missing)++; /* past the 43 bits every address answers no piece */
        for (uint64_t u = a; u <= z && u < PT_UNITS; u++)
            d[u] = UINT32_MAX;
    }
    for (uint32_t u = 0, used = 0; u < PT_UNITS; u++) {
        if (d[u] != UINT32_MAX)
            continue;
        if (used < blocks) {
            d[u] = 2u + used++; /* block number + 2 */
        } else {
            d[u] = NVN_POOL_PAGE_DIR_MISS;
            (*missing)++;
        }
    }
}

/** @brief Rewrites the top entries of the blocks the addresses [a, z] meet; returns the words written. */
static uint64_t write_range(nvn_pool_pt *st, uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir,
                            uint64_t a, uint64_t z)
{
    uint64_t words = 0, top = ((uint64_t)PT_UNITS << NVN_POOL_TOP_SHIFT) - 1;
    if (a > top)
        return 0;
    if (z > top)
        z = top;
    for (uint64_t u = a >> NVN_POOL_TOP_SHIFT; u <= z >> NVN_POOL_TOP_SHIFT; u++) {
        uint32_t dv = st->dir[u];
        if (dv < 2)
            continue;
        uint64_t us = u << NVN_POOL_TOP_SHIFT, ue = us + ((uint64_t)1 << NVN_POOL_TOP_SHIFT) - 1;
        uint64_t lo = a > us ? a : us, hi = z < ue ? z : ue;
        words += write_pages(st, w, pc, n, dir, (uint32_t)u, dv - 2u, (uint32_t)((lo - us) >> NVN_POOL_PAGE_SHIFT),
                             (uint32_t)((hi - us) >> NVN_POOL_PAGE_SHIFT));
    }
    return words;
}

/** @brief The last byte of piece p (UINT64_MAX when it wraps). */
static uint64_t piece_last(const nvn_pool_piece *p)
{
    uint64_t end = p->gpu + (p->size ? p->size - 1 : 0);
    return end < p->gpu ? UINT64_MAX : end;
}

/**
 * @brief The last address whose search answer piece k of the n pieces pc decides differently from the pieces before
 * it (whose last bytes reach at most before): up to the next piece's start, but no further than its own last byte or
 * before (past both, every answer is no piece).
 */
static uint64_t piece_reach(const nvn_pool_piece *pc, uint32_t n, uint32_t k, uint64_t before)
{
    uint64_t end = piece_last(&pc[k]);
    if (before > end)
        end = before;
    if (k + 1 < n && pc[k + 1].gpu - 1 < end)
        end = pc[k + 1].gpu - 1;
    return end < pc[k].gpu ? pc[k].gpu : end;
}

static bool pt_alloc(nvn_pool_pt *st, uint32_t cap)
{
    if (st->head && st->cap >= cap)
        return true;
    free(st->head);
    free(st->gnext);
    free(st->free_groups);
    free(st->prev);
    free(st->mnew);
    free(st->mold);
    free(st->used);
    st->head = calloc((size_t)NVN_POOL_PAGE_BLOCKS * PT_PER, sizeof *st->head);
    st->gnext = malloc(NVN_POOL_PAGE_GROUPS * sizeof *st->gnext);
    st->free_groups = malloc(NVN_POOL_PAGE_GROUPS * sizeof *st->free_groups);
    st->prev = malloc((cap ? cap : 1) * sizeof *st->prev);
    st->mnew = malloc(cap ? cap : 1);
    st->mold = malloc(cap ? cap : 1);
    st->used = malloc(cap ? cap : 1);
    st->cap = cap;
    st->valid = false;
    st->nprev = 0;
    return st->head && st->gnext && st->free_groups && st->prev && st->mnew && st->mold && st->used;
}

/** @brief Whether pieces a and b are the same piece (the slot aside). */
static bool same_piece(const nvn_pool_piece *a, const nvn_pool_piece *b)
{
    return a->gpu == b->gpu && a->size == b->size && a->off == b->off && a->buf == b->buf;
}

/**
 * @brief Marks in ma each of the na pieces a that has its like (slot included when slots) in the nb pieces b, both
 * sorted by address; with take, a matched piece of a takes its like's slot (each of b's once).
 */
static void match_pieces(nvn_pool_piece *a, uint32_t na, const nvn_pool_piece *b, uint32_t nb, uint8_t *ma,
                         uint8_t *taken, bool take)
{
    uint32_t j = 0;
    if (take)
        memset(taken, 0, nb ? nb : 1);
    for (uint32_t i = 0; i < na; i++) {
        ma[i] = 0;
        while (j < nb && b[j].gpu < a[i].gpu)
            j++;
        for (uint32_t k = j; k < nb && b[k].gpu == a[i].gpu; k++) {
            if (!same_piece(&a[i], &b[k]) || (take ? taken[k] : a[i].slot != b[k].slot))
                continue;
            ma[i] = 1;
            if (take) {
                taken[k] = 1;
                a[i].slot = b[k].slot;
            }
            break;
        }
    }
}

uint32_t nvn_pool_pt_slots(nvn_pool_pt *st, nvn_pool_piece *pc, uint32_t n, uint32_t cap)
{
    for (uint32_t k = 0; k < n; k++)
        pc[k].slot = k;
    if (!pt_alloc(st, cap) || !st->valid || n > cap)
        return n;
    /* st->mold marks which of the last pieces a new one took */
    match_pieces(pc, n, st->prev, st->nprev, st->mnew, st->mold, true);
    memset(st->used, 0, cap);
    for (uint32_t k = 0; k < n; k++)
        if (st->mnew[k])
            st->used[pc[k].slot] = 1;
    uint32_t next = 0, top = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (!st->mnew[k]) {
            while (st->used[next])
                next++;
            pc[k].slot = next;
            st->used[next] = 1;
        }
        if (pc[k].slot + 1 > top)
            top = pc[k].slot + 1;
    }
    return top;
}

void nvn_pool_pt_free(nvn_pool_pt *st)
{
    free(st->head);
    free(st->gnext);
    free(st->free_groups);
    free(st->prev);
    free(st->mnew);
    free(st->mold);
    free(st->used);
    memset(st, 0, sizeof *st);
}

uint32_t nvn_pool_pages_update(nvn_pool_pt *st, uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir,
                               uint32_t blocks, uint64_t *written)
{
    uint64_t words = 0;
    if (blocks > NVN_POOL_PAGE_BLOCKS)
        blocks = NVN_POOL_PAGE_BLOCKS;
    if (!pt_alloc(st, n > st->cap ? n : st->cap)) {
        /* no state: no unit has a block (every address answers no piece) */
        for (uint32_t u = 0; u < PT_UNITS; u++)
            w[dir + u] = NVN_POOL_PAGE_DIR_MISS;
        memset(w + dir + PT_UNITS, 0, NVN_POOL_ENTRY_WORDS * sizeof *w);
        st->valid = false;
        st->missing++;
        if (written)
            *written = PT_UNITS;
        return 0;
    }
    uint32_t *d = st->dnew;
    uint64_t dir_missing = 0;
    directory(d, pc, n, blocks, &dir_missing);
    bool full = !st->valid || st->blocks != blocks || st->dir_at != dir || memcmp(d, st->dir, sizeof st->dir);
    uint32_t used = 0;
    for (uint32_t u = 0; u < PT_UNITS; u++)
        used += d[u] >= 2;
    if (full) {
        memcpy(st->dir, d, sizeof st->dir);
        memset(st->head, 0, (size_t)NVN_POOL_PAGE_BLOCKS * PT_PER * sizeof *st->head);
        st->nfree = st->groups_next = 0;
        st->blocks = blocks;
        st->dir_at = dir;
        st->missing = dir_missing;
        memset(w + dir + PT_UNITS, 0, NVN_POOL_ENTRY_WORDS * sizeof *w);
        for (uint32_t u = 0; u < PT_UNITS; u++) {
            uint32_t dv = d[u];
            w[dir + u] = dv >= 2 ? block_word(dir, dv - 2u) : dv;
            if (dv >= 2)
                words += write_pages(st, w, pc, n, dir, u, dv - 2u, 0, PT_PER - 1);
        }
        words += PT_UNITS + NVN_POOL_ENTRY_WORDS;
    } else {
        /* the pieces that came or went decide the entries to rewrite, each up to where its answer ends */
        match_pieces((nvn_pool_piece *)(uintptr_t)pc, n, st->prev, st->nprev, st->mnew, NULL, false);
        match_pieces(st->prev, st->nprev, pc, n, st->mold, NULL, false);
        uint64_t before = 0; /* the furthest last byte of the pieces before k */
        for (uint32_t k = 0; k < n; k++) {
            if (!st->mnew[k])
                words += write_range(st, w, pc, n, dir, pc[k].gpu, piece_reach(pc, n, k, before));
            if (pc[k].size && piece_last(&pc[k]) > before)
                before = piece_last(&pc[k]);
        }
        before = 0;
        for (uint32_t k = 0; k < st->nprev; k++) {
            if (!st->mold[k])
                words += write_range(st, w, pc, n, dir, st->prev[k].gpu, piece_reach(st->prev, st->nprev, k, before));
            if (st->prev[k].size && piece_last(&st->prev[k]) > before)
                before = piece_last(&st->prev[k]);
        }
    }
    memcpy(st->prev, pc, n * sizeof *pc);
    st->nprev = n;
    st->valid = true;
    if (written)
        *written = words;
    return used;
}

uint32_t nvn_pool_pages(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir, uint32_t blocks)
{
    nvn_pool_pt st = { 0 };
    uint32_t used = nvn_pool_pages_update(&st, w, pc, n, dir, blocks, NULL);
    nvn_pool_pt_free(&st);
    return used;
}

nvn_page_answer nvn_pool_page_lookup(const uint32_t *w, uint64_t a, uint32_t *piece, uint32_t *off)
{
    /* the translator's walk (pool_page), word for word */
    uint32_t lo = (uint32_t)a, hi = (uint32_t)(a >> 32), dir = w[2] + NVN_POOL_INDEX_WORDS;
    bool intop = hi < (1u << (NVN_POOL_TOP_BITS + NVN_POOL_TOP_SHIFT - 32));
    uint32_t unit = intop ? (hi << (32 - NVN_POOL_TOP_SHIFT)) | (lo >> NVN_POOL_TOP_SHIFT) : 0;
    uint32_t d = w[dir + unit];
    uint32_t at = intop && d != NVN_POOL_PAGE_DIR_MISS
                      ? d + NVN_POOL_ENTRY_WORDS * ((lo >> NVN_POOL_PAGE_SHIFT) & (NVN_POOL_PAGES_PER_BLOCK - 1))
                      : dir + PT_UNITS;
    uint32_t sh = NVN_POOL_PAGE_SHIFT;
    for (;;) {
        const uint32_t *e = w + at;
        uint32_t in = lo & ((1u << sh) - 1u), k = in >= e[6] ? 3 : 0;
        *piece = e[k];
        *off = e[k + 1] + in;
        bool hit = in < e[k + 2];
        if (!e[7] || sh < NVN_POOL_FAN_BITS) {
            if (hit)
                return NVN_PAGE_HIT;
            break;
        }
        sh -= NVN_POOL_FAN_BITS;
        at = e[7] + NVN_POOL_ENTRY_WORDS * ((lo >> sh) & (PT_FAN - 1u));
    }
    /* The same full-width index as pool_search_words: the last piece starting at or below a. */
    uint32_t count = nvn_pool_index_lookup(w, a, NULL);
    if (count) {
        const uint32_t *p = w + NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * (count - 1);
        uint64_t delta = a - (p[0] | (uint64_t)p[1] << 32);
        if (delta < p[2]) {
            *piece = p[3];
            *off = (uint32_t)delta;
            return NVN_PAGE_HIT;
        }
    }
    return NVN_PAGE_MISS;
}

static void write_entries(uint32_t *w, const nvn_pool_piece *pc, uint32_t n)
{
    w[0] = n;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t *e = w + NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * k;
        e[0] = (uint32_t)pc[k].gpu;
        e[1] = (uint32_t)(pc[k].gpu >> 32);
        e[2] = (uint32_t)pc[k].size;
        e[3] = pc[k].slot;
    }
}

uint32_t nvn_pool_table_words(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t cap, uint32_t index_words)
{
    write_entries(w, pc, n);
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
    if (NVN_OWNER("update pool descriptors"))
        return false;
    nvn_pools_hold();
    bool ok = write_slot_held(slot, NULL);
    nvn_pools_release();
    return ok;
}

/**
 * @brief With RELIFT_NVN_POOL_DUMP=<file>, the latest piece set the pool table was written for, one line per piece
 * ("<gpu hex> <size hex>", sorted by address), for the page table's equality test (runtime/guests/switch/tests).
 */
static void pieces_dump(const nvn_pool_piece *pc, uint32_t n)
{
    static const char *path;
    static bool read;
    if (!read) {
        path = getenv("RELIFT_NVN_POOL_DUMP");
        read = true;
    }
    if (!path || !*path)
        return;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    for (uint32_t k = 0; k < n; k++)
        fprintf(f, "%llx %llx\n", (unsigned long long)pc[k].gpu, (unsigned long long)pc[k].size);
    fclose(f);
    rename(tmp, path);
}

/** @brief Writes slot's table and descriptors for the n spans sp (generation gen), which it frees.
 * With no sp, the last table already holds this generation's sorted pieces in its CPU page state. */
static bool write_pieces(uint32_t slot, nvn_span *sp, uint32_t n, uint64_t gen, nvn_rec_seg *seg)
{
    if (NVN_OWNER("update pool descriptors"))
        return false;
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
    uint32_t np = P.pieces, dropped = P.dropped;
    if (sp)
        np = nvn_pool_pieces(sp, n, range, g.storage_align, pc, cap, &dropped);
    else
        memcpy(pc, P.pt[P.last].prev, np * sizeof *pc);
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
    /* stable descriptor slots, so the page table's entries for pieces that stay are still right */
    uint32_t nd = nvn_pool_pt_slots(&P.pt[slot], pc, np, cap);
    wr[0].descriptorCount = nd;
    for (uint32_t k = 0; k < nd && np; k++) /* a slot no piece holds: any piece's (never read) */
        bi[k] = (VkDescriptorBufferInfo){ (VkBuffer)pc[0].buf, pc[0].off, pc[0].size };
    for (uint32_t k = 0; k < np; k++) {
        bi[pc[k].slot] = (VkDescriptorBufferInfo){ (VkBuffer)pc[k].buf, pc[k].off, pc[k].size };
        /* a piece at 0 matches a null address a program searches for (the check stops at the next sync) */
        if (!pc[k].gpu)
            nvn_mirror_check_null("a pool table piece", NULL, 0, k, 0, pc[k].size, NULL);
    }
    if (seg && !nvn_rec_insert_pool(seg, np ? 2 : 1, np ? wr : &wr[1])) {
        free(sp);
        free(pc);
        free(bi);
        return false;
    }
    P.dropped = dropped;
    pieces_dump(pc, np);
    write_entries(w, pc, np);
    uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * cap;
    if (sp) {
        nvn_pool_index_builds++;
        P.regions = nvn_pool_index(P.directory, pc, np, first, NVN_POOL_INDEX_WORDS);
    }
    memcpy(w + 1, P.directory + 1, (NVN_POOL_TABLE_FIRST - 1) * sizeof *w);
    memcpy(w + first, P.directory + first, P.regions * sizeof *w);
    if (P.directory[2]) {
        uint64_t words = 0;
        P.page_blocks = nvn_pool_pages_update(&P.pt[slot], w, pc, np, first + NVN_POOL_INDEX_WORDS,
                                              NVN_POOL_PAGE_BLOCKS, &words);
        P.page_words += words;
        P.page_writes++;
        /* The sorted piece array backs all addresses outside the dense page cache, including wide host VAs. */
    } else {
        P.pt[slot].valid = false;
    }
    if (!seg)
        VK(vkUpdateDescriptorSets)(g.dev, np ? 2 : 1, np ? wr : &wr[1], 0, NULL);
    P.last = slot;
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
static bool write_slot_held(uint32_t slot, nvn_rec_seg *seg)
{
    if (NVN_OWNER("update pool descriptors"))
        return false;
    uint32_t n = 0;
    /* The read lock covers the generation check through the driver update. Copy only the CPU
     * snapshot: nvn_pool_pt_slots reassigns descriptors for this slot's own previous page table.
     * On a page-state allocation failure prev is not usable, so take a fresh snapshot instead. */
    uint64_t gen = nvn_pool_generation();
    if (P.written[P.last] && P.gen[P.last] == gen && P.pt[P.last].valid)
        return write_pieces(slot, NULL, P.spans, gen, seg);
    nvn_pool_spans_held(NULL, 0, &n);
    nvn_span *sp = malloc((n ? n : 1) * sizeof *sp);
    if (!sp)
        return false;
    gen = nvn_pool_spans_held(sp, n, &n);
    if (nvn_pools_between_hook)
        nvn_pools_between_hook();
    return write_pieces(slot, sp, n, gen, seg);
}

/* Last preparation: generation check and snapshot are a single read-side
 * critical section. A cold slot is private until its first committed bind. */
bool nvn_pools_prepare_set(uint32_t slot, uint64_t generation, nvn_rec_seg *seg)
{
    nvn_pools_hold();
    bool ok = slot < NVN_SLOTS && P.layout && !P.failed && P.set[slot] && generation == nvn_pool_generation() &&
              (P.written[slot] ? P.gen[slot] == generation : write_slot_held(slot, seg));
    nvn_pools_release();
    return ok;
}

VkDescriptorSet nvn_pools_set(uint32_t slot)
{
    if (nvn_vk_range_worker()) {
        uint64_t gen = nvn_pool_generation();
        if (!P.layout || P.failed || slot >= NVN_SLOTS || !P.set[slot] ||
            (P.written[slot] && P.gen[slot] != gen)) {
            NVN_OWNER("stale pool descriptors");
            return NULL;
        }
        /* A virgin batch slot already owns a stable VkDescriptorSet. Encoding
         * its handle needs no writes; initialize it on the owner before the
         * recorder sees the segment. Never reuse a stale written generation. */
        nvn_rec_pool_point();
        nvn_spec_guard((nvn_effect){ .kind = NVN_POOL_BIND, .binding = { gen, slot } });
        return P.set[slot];
    }
    if (!nvn_pools_layout() || P.failed || slot >= NVN_SLOTS)
        return NULL;
    if ((!P.written[slot] || P.gen[slot] != nvn_pool_generation()) && !write_slot(slot))
        return NULL;
    return P.set[slot];
}

void nvn_pools_page_stats(uint64_t *words, uint64_t *writes)
{
    *words = P.page_words;
    *writes = P.page_writes;
}

void nvn_pools_counts(uint32_t *pieces, uint32_t *spans, uint32_t *dropped)
{
    *pieces = P.pieces;
    *spans = P.spans;
    *dropped = P.dropped;
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_descriptors(void)
{
    uint64_t h = 0;
    SNAP(P);
    for (unsigned i = 0; i < NVN_SLOTS; i++) {
        SNAP_ARRAY(P.pt[i].prev, P.pt[i].nprev);
    }
    return h;
}
#endif
