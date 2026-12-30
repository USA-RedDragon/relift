#ifndef RELIFT_ORBIS_PS_REFILL_H
#define RELIFT_ORBIS_PS_REFILL_H

#include "orbis_int.h"

enum {
    RL_PS_NEED_BYTES = 1, RL_PS_NEED_DESCRIPTOR = 2,
    RL_PS_REPEATS = 32, RL_PS_SITE_LIMIT = RL_PS_REPEATS + 1, RL_PS_WORD_LIMIT = 16
};

typedef enum rl_ps_ownership { RL_PS_UNPROVEN, RL_PS_ISOLATED_FIXTURE } rl_ps_ownership;
typedef enum rl_ps_action { RL_PS_STOP, RL_PS_REPEAT, RL_PS_COMPLETE } rl_ps_action;

/** @brief Proposed binding 135, all u32. A clean attempt leaves every field zero. */
typedef struct rl_ps_request {
    uint32_t claimed, kind, epoch_lo, epoch_hi, attempt, site, root, version, offset, lo, hi, words;
} rl_ps_request;

_Static_assert(sizeof(rl_ps_request) == 12 * sizeof(uint32_t), "PS request layout");

/** @brief Host authority for one exact, fixed-offset site. Extent and offset in bytes. */
typedef struct rl_ps_site {
    uint64_t base;
    uint32_t extent, root, version, offset, words;
} rl_ps_site;

typedef struct rl_ps_entry {
    rl_orbis_ps_read_span span;
    uint32_t site, data[RL_PS_WORD_LIMIT];
} rl_ps_entry;

typedef struct rl_ps_refill {
    uint64_t epoch, target_lifetime, target_offset, target_bytes;
    unsigned site_count, count, bytes;
    bool complete;
    const char *stop;
    rl_ps_site sites[RL_PS_SITE_LIMIT];
    rl_ps_entry entries[RL_PS_REPEATS];
} rl_ps_refill;

/** @brief Synthetic isolated fixtures only. No live writer or target ownership proof exists.
 * Success holds the VM mutex across attempts. Do not reenter the VM, wait on guest work,
 * cancel or invoke callbacks. Keep the host state private and release on every exit.
 */
const char *rl_ps_refill_lock(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                              unsigned count, uint64_t target, uint64_t bytes);
void rl_ps_refill_unlock(void);

/** @brief Consume one fenced, immutable readback. NULL means unavailable, not zero.
 * Terminal is PS ABI word 33. COMPLETE ends private resolution, never grants publication.
 */
rl_ps_action rl_ps_refill_step_locked(rl_ps_refill *r, const rl_ps_request *q, const uint32_t *terminal);

#endif
