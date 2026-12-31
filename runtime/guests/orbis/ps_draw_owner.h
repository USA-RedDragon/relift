#ifndef RELIFT_ORBIS_PS_DRAW_OWNER_H
#define RELIFT_ORBIS_PS_DRAW_OWNER_H

#include "unchanged.h"

enum { RL_PS_DRAW_RANGES = 128 };

typedef struct {
    uint64_t addr;
    size_t bytes;
    bool target;
} rl_ps_draw_range;

typedef struct {
    rl_ps_draw_range range;
    uint64_t lifetime, view, offset, token;
} rl_ps_draw_witness;

typedef struct {
    uint64_t map;
    unsigned count;
    rl_ps_draw_witness ranges[RL_PS_DRAW_RANGES];
} rl_ps_draw_owner;

/** @brief Under rl_ps_versions_lock, record all disjoint ranges in VA order
 * before the first read. NULL means current, not a lease. Keep the result
 * private and immutable. Drop on any failure. Unlock for execution and waits.
 * Recheck under a fresh lock through final publication. Requires stable player
 * modes and managed writers; proves neither queue ordering nor cancellation.
 */
const char *rl_ps_draw_own_locked(rl_ps_draw_owner *owner, const rl_ps_draw_range *ranges, unsigned count);
const char *rl_ps_draw_owned_locked(const rl_ps_draw_owner *owner);

#endif
