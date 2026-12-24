/**
 * @file mmapper.c
 * @brief The memory mapper (ps3-guest.md section 9): address areas
 * (sys_mmapper_allocate_address 330, free_address 331), memory blocks
 * (sysPrxForUser sys_mmapper_allocate_memory, free_memory) and their
 * mappings into an area (sys_mmapper_search_and_map 337, sysPrxForUser
 * sys_mmapper_map_memory and unmap_memory). Arguments are PSL1GHT's
 * sys/memory.h and sprx/liblv2/exports.h. Areas start at 0x40000000, above
 * user memory, inferred from psdevwiki's range 0x30000000..0xBFFFFFFF for
 * the mapper; an area never covers the import window, user memory or a
 * loaded segment. Blocks take from the same user
 * memory budget as sys_memory_allocate.
 */
#include "ps3.h"
#include "ppc.h"

#include <pthread.h>
#include <string.h>

#define AREAS 16u
#define BLOCKS 256u
#define AREA_BASE 0x40000000u
#define AREA_END 0xC0000000u

typedef struct area {
    uint32_t addr, size;
} area;

typedef struct block {
    uint32_t id, size, addr;
} block;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static area g_areas[AREAS];
static block g_blocks[BLOCKS];

void rl_ps3_mmapper_reset(void)
{
    pthread_mutex_lock(&g_lock);
    memset(g_areas, 0, sizeof g_areas);
    memset(g_blocks, 0, sizeof g_blocks);
    pthread_mutex_unlock(&g_lock);
}

static bool overlaps(uint64_t at, uint64_t size)
{
    for (unsigned i = 0; i < AREAS; i++)
        if (g_areas[i].size && at < (uint64_t)g_areas[i].addr + g_areas[i].size && at + size > g_areas[i].addr)
            return true;
    return rl_ps3_reserved(at, size) || rl_ps3_loaded(at, size) ||
           (at < (uint64_t)RL_PS3_USER_BASE + RL_PS3_USER_MEMORY && at + size > RL_PS3_USER_BASE);
}

static uint32_t allocate_address(uint64_t size, uint64_t align, uint32_t out)
{
    if (!size || (size & 0x0FFFFFFFu) || size > AREA_END - AREA_BASE)
        return RL_PS3_EINVAL;
    if (!align)
        align = size;
    if (align & (align - 1))
        return RL_PS3_EINVAL;
    pthread_mutex_lock(&g_lock);
    area *a = NULL;
    for (unsigned i = 0; i < AREAS && !a; i++)
        if (!g_areas[i].size)
            a = &g_areas[i];
    uint64_t at = (AREA_BASE + align - 1) & ~(align - 1);
    while (a && at + size <= AREA_END && overlaps(at, size))
        at += align;
    uint32_t r = RL_PS3_ENOMEM;
    if (a && at + size <= AREA_END) {
        a->addr = (uint32_t)at;
        a->size = (uint32_t)size;
        rl_ps3_st32(out, a->addr);
        r = RL_PS3_OK;
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

static area *area_at(uint32_t addr)
{
    for (unsigned i = 0; i < AREAS; i++)
        if (g_areas[i].size && g_areas[i].addr == addr)
            return &g_areas[i];
    return NULL;
}

static block *block_by(uint32_t id)
{
    for (unsigned i = 0; i < BLOCKS; i++)
        if (g_blocks[i].id && g_blocks[i].id == id)
            return &g_blocks[i];
    return NULL;
}

static uint32_t free_address(uint32_t addr)
{
    pthread_mutex_lock(&g_lock);
    area *a = area_at(addr);
    uint32_t r = a ? RL_PS3_OK : RL_PS3_EINVAL;
    for (unsigned i = 0; a && i < BLOCKS; i++)
        if (g_blocks[i].id && g_blocks[i].addr >= a->addr && g_blocks[i].addr - a->addr < a->size)
            r = RL_PS3_EBUSY;
    if (r == RL_PS3_OK)
        a->size = 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

/** @brief Whether [at, at + size) inside area a holds no mapped block. */
static bool free_range(const area *a, uint64_t at, uint64_t size)
{
    if (at < a->addr || at + size > (uint64_t)a->addr + a->size)
        return false;
    for (unsigned i = 0; i < BLOCKS; i++)
        if (g_blocks[i].id && g_blocks[i].addr && at < (uint64_t)g_blocks[i].addr + g_blocks[i].size &&
            at + size > g_blocks[i].addr)
            return false;
    return true;
}

static uint32_t map_at(block *b, uint64_t at)
{
    if (!rl_ps3_map(at, b->size))
        return RL_PS3_ENOMEM;
    memset(rl_ps3_mem() + at, 0, b->size);
    b->addr = (uint32_t)at;
    return RL_PS3_OK;
}

static uint32_t search_and_map(uint32_t start, uint32_t id, uint32_t out)
{
    pthread_mutex_lock(&g_lock);
    area *a = area_at(start);
    block *b = block_by(id);
    uint32_t r = !a ? RL_PS3_EINVAL : !b ? RL_PS3_ESRCH : b->addr ? RL_PS3_EBUSY : RL_PS3_ENOMEM;
    uint64_t step = b && b->size >= 0x100000u ? 0x100000u : 0x10000u;
    for (uint64_t at = start; a && b && !b->addr && at + b->size <= (uint64_t)a->addr + a->size; at += step)
        if (free_range(a, at, b->size)) {
            r = map_at(b, at);
            break;
        }
    if (r == RL_PS3_OK)
        rl_ps3_st32(out, b->addr);
    pthread_mutex_unlock(&g_lock);
    return r;
}

static uint64_t hle_allocate_memory(rl_ctx *c)
{
    uint64_t size = c->r[3], flags = c->r[4];
    uint32_t out = (uint32_t)c->r[5];
    uint64_t page = (flags & 0x200u) ? 0x10000u : 0x100000u;
    if (!size || (size & (page - 1)) || size > RL_PS3_USER_MEMORY)
        return RL_PS3_EINVAL;
    if (!rl_ps3_memory_take(size))
        return RL_PS3_ENOMEM;
    pthread_mutex_lock(&g_lock);
    block *b = NULL;
    for (unsigned i = 0; i < BLOCKS && !b; i++)
        if (!g_blocks[i].id)
            b = &g_blocks[i];
    if (b) {
        b->id = rl_ps3_new_id();
        b->size = (uint32_t)size;
        b->addr = 0;
        rl_ps3_st32(out, b->id);
    }
    pthread_mutex_unlock(&g_lock);
    if (!b)
        rl_ps3_memory_give(size);
    return b ? RL_PS3_OK : RL_PS3_ENOMEM;
}

static uint64_t hle_free_memory(rl_ctx *c)
{
    pthread_mutex_lock(&g_lock);
    block *b = block_by((uint32_t)c->r[3]);
    uint32_t r = !b ? RL_PS3_ESRCH : b->addr ? RL_PS3_EBUSY : RL_PS3_OK;
    uint32_t size = b ? b->size : 0;
    if (r == RL_PS3_OK)
        b->id = 0;
    pthread_mutex_unlock(&g_lock);
    if (r == RL_PS3_OK)
        rl_ps3_memory_give(size);
    return r;
}

static uint64_t hle_map_memory(rl_ctx *c)
{
    uint32_t at = (uint32_t)c->r[3];
    pthread_mutex_lock(&g_lock);
    block *b = block_by((uint32_t)c->r[4]);
    area *a = NULL;
    for (unsigned i = 0; i < AREAS && !a; i++)
        if (g_areas[i].size && at >= g_areas[i].addr && at - g_areas[i].addr < g_areas[i].size)
            a = &g_areas[i];
    uint32_t r = !b ? RL_PS3_ESRCH : !a ? RL_PS3_EINVAL : b->addr ? RL_PS3_EBUSY : RL_PS3_OK;
    if (r == RL_PS3_OK)
        r = free_range(a, at, b->size) ? map_at(b, at) : RL_PS3_EBUSY;
    pthread_mutex_unlock(&g_lock);
    return r;
}

static uint64_t hle_unmap_memory(rl_ctx *c)
{
    uint32_t at = (uint32_t)c->r[3];
    pthread_mutex_lock(&g_lock);
    block *b = NULL;
    for (unsigned i = 0; i < BLOCKS && !b; i++)
        if (g_blocks[i].id && g_blocks[i].addr == at && at)
            b = &g_blocks[i];
    if (b) {
        b->addr = 0;
        rl_ps3_st32((uint32_t)c->r[4], b->id);
    }
    pthread_mutex_unlock(&g_lock);
    return b ? RL_PS3_OK : RL_PS3_EINVAL;
}

bool rl_ps3_mmapper_call(rl_ctx *c, uint64_t n, uint64_t *ret)
{
    switch (n) {
    case 330:
        *ret = allocate_address(c->r[3], c->r[5], (uint32_t)c->r[6]);
        return true;
    case 331:
        *ret = free_address((uint32_t)c->r[3]);
        return true;
    case 337:
        *ret = search_and_map((uint32_t)c->r[3], (uint32_t)c->r[4], (uint32_t)c->r[6]);
        return true;
    default:
        return false;
    }
}

uint64_t rl_ps3_hle_mmapper(rl_ctx *c, unsigned op)
{
    switch (op) {
    case 0:
        return hle_allocate_memory(c);
    case 1:
        return hle_free_memory(c);
    case 2:
        return hle_map_memory(c);
    default:
        return hle_unmap_memory(c);
    }
}