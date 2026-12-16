/**
 * @file slotpool.c
 * @brief The per-slot pool bookkeeping (slotpool.h).
 */
#include "slotpool.h"

void rl_slot_pools_select(rl_slot_pools *s, uint32_t slot, uint64_t *pool, uint32_t *used)
{
    slot %= RL_SLOT_POOLS;
    if (slot == s->cur)
        return;
    s->pool[s->cur] = *pool;
    s->used[s->cur] = *used;
    s->cur = slot;
    *pool = s->pool[slot];
    *used = s->used[slot];
}

bool rl_slot_pools_idle(const rl_slot_pools *s, uint32_t live_used)
{
    bool none = live_used == 0;
    for (uint32_t i = 0; i < RL_SLOT_POOLS; i++)
        none = none && (i == s->cur || s->used[i] == 0);
    return none;
}

uint64_t rl_slot_pools_reap(rl_slot_pools *s, uint32_t slot, uint64_t *pool, uint32_t *used, bool *idle)
{
    slot %= RL_SLOT_POOLS;
    uint64_t reset;
    if (slot == s->cur) {
        reset = *pool;
        *used = 0;
    } else {
        reset = s->pool[slot];
        s->used[slot] = 0;
    }
    *idle = rl_slot_pools_idle(s, *used);
    return reset;
}

uint64_t rl_slot_pools_drain(rl_slot_pools *s, uint64_t *pool)
{
    if (*pool) {
        uint64_t p = *pool;
        *pool = 0;
        return p;
    }
    for (uint32_t i = 0; i < RL_SLOT_POOLS; i++)
        if (i != s->cur && s->pool[i]) {
            uint64_t p = s->pool[i];
            s->pool[i] = 0;
            return p;
        }
    return 0;
}

int32_t rl_slot_ring_pick(const rl_slot_ring *r, uint32_t n, uint32_t prefer)
{
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = (prefer + k) % n;
        if (!r->held[i])
            return (int32_t)i;
    }
    return -1;
}

void rl_slot_ring_hold(rl_slot_ring *r, uint32_t i, uint32_t slot)
{
    r->held[i] |= 1u << (slot % RL_SLOT_POOLS);
}

uint32_t rl_slot_ring_release(rl_slot_ring *r, uint32_t n, uint32_t slot)
{
    uint32_t freed = 0, bit = 1u << (slot % RL_SLOT_POOLS);
    for (uint32_t i = 0; i < n; i++)
        if (r->held[i] & bit) {
            r->held[i] &= ~bit;
            if (!r->held[i])
                freed |= 1u << i;
        }
    return freed;
}
