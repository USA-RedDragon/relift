/**
 * @file desc.c
 * @brief The guest and CPU descriptors the layers above give the core, which
 * context belongs to which descriptor, the dispatch tables of the
 * descriptors after the first, and the guest byte order helpers.
 */
#include "core.h"

#include <stdlib.h>

static const rl_guest_desc *g_guest;
static const rl_cpu_desc *g_cpu;
static const rl_cpu_desc *g_cpus[RL_CORE_MAX_CPUS];
static uint32_t g_cpu_count;

/** @brief A context of a descriptor after the first: contexts not listed belong to the first. */
typedef struct ctx_owner {
    rl_ctx *ctx;
    uint32_t id;
} ctx_owner;

static ctx_owner g_owners[RL_CORE_MAX_CONTEXTS];
static uint32_t g_owner_count;

static bool pow2(uint64_t v) { return v && !(v & (v - 1)); }

static bool cpu_ok(const rl_cpu_desc *cpu)
{
    return cpu && pow2(cpu->ctx_align) && cpu->ctx_align >= sizeof(void *) && !(cpu->common_offset & 7) &&
           cpu->common_offset + sizeof(rl_ctx_common) <= cpu->ctx_size && cpu->code_shift <= 6 &&
           !(cpu->time_offset & 7) && (!cpu->time_offset || cpu->time_offset + sizeof(rl_time) <= cpu->ctx_size);
}

int rl_core_init(const rl_guest_desc *guest, const rl_cpu_desc *cpu)
{
    if (!guest || !cpu_ok(cpu) || !pow2(guest->page_size) || guest->address_bits < 12 || guest->address_bits > 56 ||
        guest->tick_hz == 0) {
        rl_log(RL_LOG_ERROR, "core", "malformed guest or CPU descriptor");
        return -1;
    }
    g_guest = guest;
    g_cpu = cpu;
    g_cpus[0] = cpu;
    g_cpu_count = 1;
    return 0;
}

int rl_core_add_cpu(const rl_cpu_desc *cpu)
{
    if (!g_cpu || !cpu_ok(cpu) || g_cpu_count >= RL_CORE_MAX_CPUS) {
        rl_log(RL_LOG_ERROR, "core", "malformed or extra CPU descriptor");
        return -1;
    }
    g_cpus[g_cpu_count] = cpu;
    return (int)g_cpu_count++;
}

uint32_t rl_core_cpu_count(void) { return g_cpu ? g_cpu_count : 0; }
const rl_guest_desc *rl_core_guest(void) { return g_guest; }
const rl_cpu_desc *rl_core_cpu(void) { return g_cpu; }
const rl_cpu_desc *rl_core_cpu_at(uint32_t id) { return g_cpu && id < g_cpu_count ? g_cpus[id] : NULL; }

uint32_t rl_ctx_cpu_id(const rl_ctx *c)
{
    uint32_t n = __atomic_load_n(&g_owner_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (__atomic_load_n(&g_owners[i].ctx, __ATOMIC_ACQUIRE) == c)
            return g_owners[i].id;
    return 0;
}

const rl_cpu_desc *rl_ctx_cpu(const rl_ctx *c)
{
    if (RL_LIKELY(g_cpu_count <= 1))
        return g_cpu;
    uint32_t id = rl_ctx_cpu_id(c);
    return id < g_cpu_count ? g_cpus[id] : g_cpu;
}

int rl_core_own_ctx(rl_ctx *c, uint32_t id)
{
    if (!id)
        return 0;
    for (uint32_t i = 0; i < RL_CORE_MAX_CONTEXTS; i++) {
        rl_ctx *expect = NULL;
        if (__atomic_compare_exchange_n(&g_owners[i].ctx, &expect, (rl_ctx *)(uintptr_t)1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            g_owners[i].id = id;
            __atomic_store_n(&g_owners[i].ctx, c, __ATOMIC_RELEASE);
            uint32_t n = __atomic_load_n(&g_owner_count, __ATOMIC_RELAXED);
            while (n < i + 1 &&
                   !__atomic_compare_exchange_n(&g_owner_count, &n, i + 1, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            }
            return 0;
        }
    }
    rl_log(RL_LOG_ERROR, "core", "more than %u contexts of secondary CPUs", (unsigned)RL_CORE_MAX_CONTEXTS);
    return -1;
}

void rl_core_disown_ctx(rl_ctx *c)
{
    uint32_t n = __atomic_load_n(&g_owner_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        rl_ctx *expect = c;
        if (__atomic_compare_exchange_n(&g_owners[i].ctx, &expect, NULL, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return;
    }
}

rl_ctx_common *rl_common(rl_ctx *c)
{
    return (rl_ctx_common *)(void *)((char *)c + rl_ctx_cpu(c)->common_offset);
}

rl_time *rl_ctx_time(rl_ctx *c)
{
    const rl_cpu_desc *cpu = rl_ctx_cpu(c);
    return cpu->time_offset ? (rl_time *)(void *)((char *)c + cpu->time_offset) : NULL;
}

int rl_cpu_table_build(uint32_t id, const rl_unit *const *units, uint32_t count, rl_cpu_table *out)
{
    *out = (rl_cpu_table){ 0 };
    const rl_cpu_desc *cpu = rl_core_cpu_at(id);
    if (!cpu || (count && !units))
        return -1;
    uint32_t sh = cpu->code_shift;
    uint64_t lo = UINT64_MAX, hi = 0;
    for (uint32_t u = 0; u < count; u++) {
        const rl_unit *x = units[u];
        if (!x || x->abi_version != RL_ABI_VERSION || x->ctx_size != cpu->ctx_size) {
            rl_log(RL_LOG_ERROR, "dispatch", "unit %s refused for CPU %s: abi %u ctx %u, runtime abi %u ctx %u",
                   x && x->name ? x->name : "?", cpu->name, x ? x->abi_version : 0, x ? x->ctx_size : 0,
                   RL_ABI_VERSION, cpu->ctx_size);
            return -1;
        }
        for (uint32_t f = 0; f < x->fn_count; f++) {
            const rl_fn_entry *e = &x->fns[f];
            if (e->guest_addr & ((1ull << sh) - 1)) {
                rl_log(RL_LOG_ERROR, "dispatch", "unit %s: misaligned entry 0x%llx", x->name ? x->name : "?",
                       (unsigned long long)e->guest_addr);
                return -1;
            }
            uint64_t end = e->guest_addr + ((e->flags & RL_FN_RANGE) && e->guest_size ? e->guest_size : 1u << sh);
            lo = e->guest_addr < lo ? e->guest_addr : lo;
            hi = end > hi ? end : hi;
        }
    }
    if (lo >= hi)
        return 0;
    uint64_t slots = (hi - lo + (1ull << sh) - 1) >> sh;
    if (slots > (1ull << 28))
        return -1;
    rl_fn *table = calloc(slots, sizeof *table);
    if (!table)
        return -1;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t u = 0; u < count; u++)
            for (uint32_t f = 0; f < units[u]->fn_count; f++) {
                const rl_fn_entry *e = &units[u]->fns[f];
                bool over = (e->flags & RL_FN_OVERRIDE) != 0;
                if (over != (pass == 1))
                    continue;
                uint64_t first = (e->guest_addr - lo) >> sh;
                uint64_t n = (e->flags & RL_FN_RANGE) && e->guest_size ? (e->guest_size + (1ull << sh) - 1) >> sh : 1;
                for (uint64_t i = first; i < first + n && i < slots; i++)
                    if (!table[i] || (over && i == first))
                        table[i] = e->fn;
            }
    *out = (rl_cpu_table){ table, lo, slots };
    return 0;
}

void rl_cpu_table_free(rl_cpu_table *t)
{
    free(t->table);
    *t = (rl_cpu_table){ 0 };
}

uint16_t rl_guest_order16(uint16_t v) { return (g_cpu && g_cpu->big_endian) != RL_HOST_BE ? __builtin_bswap16(v) : v; }
uint32_t rl_guest_order32(uint32_t v) { return (g_cpu && g_cpu->big_endian) != RL_HOST_BE ? __builtin_bswap32(v) : v; }
uint64_t rl_guest_order64(uint64_t v) { return (g_cpu && g_cpu->big_endian) != RL_HOST_BE ? __builtin_bswap64(v) : v; }
