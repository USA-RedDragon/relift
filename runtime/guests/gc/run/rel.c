/**
 * @file rel.c
 * @brief Resolve AOT REL entries against Dolphin OSLink's live module list.
 * OSLink, OSLinkFixed and OSUnlink are normal lifted guest code. They own
 * the relocations, BSS, section table and module lifetime, not the host.
 */
#include "gcmain.h"

static const rl_gc_rel *g_modules;
static uint32_t g_count;

void rl_gc_rel_set(const rl_gc_rel *modules, uint32_t count)
{
    g_modules = modules;
    g_count = count;
}

/* The OSModuleInfo and section pointers have been rebased by Link. Only
 * cached MEM1 is directly accessible to the emitted operand loads. */
static bool in_ram(uint32_t addr, uint32_t size)
{
    return addr >= RL_GC_MEM1_CACHED && size <= RL_GC_MEM1_SIZE && addr - RL_GC_MEM1_CACHED <= RL_GC_MEM1_SIZE - size;
}

static uint32_t word(rl_gc *m, uint32_t addr)
{
    const uint8_t *b = rl_gc_mem1(m) + (addr - RL_GC_MEM1_CACHED);
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static bool executable(rl_gc *m, uint32_t base, uint32_t pc)
{
    uint32_t n = word(m, base + 12);
    uint32_t table = word(m, base + 16);
    if (n > 256 || table < base + 0x40 || !in_ram(table, n * 8))
        return false;
    for (uint32_t i = 1; i < n; ++i) {
        uint32_t start = word(m, table + 8 * i);
        if (!(start & 1))
            continue;
        --start;
        uint32_t size = word(m, table + 8 * i + 4);
        if (start >= base && in_ram(start, size) && size >= 4 && pc - start <= size - 4)
            return true;
    }
    return false;
}

static rl_fn lookup(const rl_unit *unit, uint32_t offset)
{
    uint32_t lo = 0, hi = unit->fn_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (unit->fns[mid].guest_addr <= offset)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return NULL;
    const rl_fn_entry *e = &unit->fns[lo - 1];
    return offset == e->guest_addr || ((e->flags & RL_FN_RANGE) && offset - e->guest_addr < e->guest_size) ? e->fn : NULL;
}

rl_fn rl_gc_rel_find(uint32_t pc) { return rl_gc_rel_on(rl_gc_run_machine(), pc); }

rl_fn rl_gc_rel_on(rl_gc *m, uint32_t pc)
{
    if (!m || !g_count || (pc & 3) || !in_ram(pc, 4))
        return NULL;
    uint32_t base = word(m, 0x800030c8); /* OSModuleQueue.head */
    /* Bound traversal even if the guest has damaged its list. */
    for (uint32_t i = 0; i < g_count && in_ram(base, 0x40); ++i, base = word(m, base + 4)) {
        if (pc < base || !executable(m, base, pc))
            continue;
        uint32_t id = word(m, base);
        for (uint32_t j = 0; j < g_count; ++j) {
            const rl_gc_rel *r = &g_modules[j];
            if (r->id != id)
                continue;
            rl_fn fn = lookup(r->unit, pc - base);
            if (fn)
                *r->base = base;
            return fn;
        }
    }
    return NULL;
}