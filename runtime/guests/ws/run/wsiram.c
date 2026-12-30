/**
 * @file wsiram.c
 * @brief Unit lookup by block key and the internal RAM code lookup of
 * wsprog.h: a group's instruction matches when internal RAM holds its bytes
 * at the key's 20-bit address.
 */
#include "wsprog.h"

static uint32_t linear(uint64_t key) { return (uint32_t)((((key >> 16) & 0xFFFFu) << 4) + (key & 0xFFFFu)) & 0xFFFFFu; }

rl_fn rl_ws_unit_fn(const rl_unit *u, uint64_t key)
{
    if (!u)
        return NULL;
    uint32_t lo = 0, hi = u->fn_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (u->fns[mid].guest_addr < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < u->fn_count && u->fns[lo].guest_addr == key ? u->fns[lo].fn : NULL;
}

static const rl_ws_iram_insn *group_insn(const rl_ws_iram_group *g, uint32_t key)
{
    uint32_t lo = 0, hi = g->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g->insns[mid].key < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < g->count && g->insns[lo].key == key ? &g->insns[lo] : NULL;
}

static bool matches(const uint8_t *mem, const rl_ws_iram_insn *i)
{
    uint64_t cs = i->key >> 16, ip = i->key & 0xFFFFu;
    for (uint32_t k = 0; k < i->len; k++)
        if (mem[linear(cs << 16 | ((ip + k) & 0xFFFFu))] != i->bytes[k])
            return false;
    return true;
}

bool rl_ws_iram_holds(const rl_ws_code *p, uint32_t g, const uint8_t *mem, uint64_t key)
{
    if (!p || g >= p->iram_count || key > UINT32_MAX)
        return false;
    const rl_ws_iram_insn *i = group_insn(&p->irams[g], (uint32_t)key);
    return i && matches(mem, i);
}

rl_fn rl_ws_iram_find(const rl_ws_code *p, const uint8_t *mem, uint64_t key)
{
    if (!p)
        return NULL;
    uint64_t real = key & 0xFFFFFFFFu;
    for (uint32_t g = 0; g < p->iram_count; g++) {
        const rl_ws_iram_insn *i = group_insn(&p->irams[g], (uint32_t)real);
        if (i && matches(mem, i)) {
            rl_fn f = rl_ws_unit_fn(p->irams[g].unit, key);
            if (f)
                return f;
        }
    }
    return NULL;
}
