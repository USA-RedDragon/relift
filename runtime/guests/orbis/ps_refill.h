#ifndef RELIFT_ORBIS_PS_REFILL_H
#define RELIFT_ORBIS_PS_REFILL_H

#include "orbis_int.h"

enum {
    RL_PS_NEED_BYTES = 1, RL_PS_NEED_DESCRIPTOR = 2,
    RL_PS_REPEATS = 32, RL_PS_SITE_LIMIT = 33, RL_PS_WORD_LIMIT = 16,
    RL_PS_BATCH_SITES = 384, RL_PS_BATCH_ANSWERS = 384
};

typedef enum rl_ps_ownership { RL_PS_UNPROVEN, RL_PS_ISOLATED_FIXTURE } rl_ps_ownership;
typedef enum rl_ps_action { RL_PS_STOP, RL_PS_REPEAT, RL_PS_COMPLETE, RL_PS_RESTART, RL_PS_COMMITTED } rl_ps_action;

/** @brief Proposed binding 135, all u32. A clean attempt leaves every field zero. */
typedef struct rl_ps_request {
    uint32_t claimed, kind, epoch_lo, epoch_hi, attempt, site, root, version, offset, lo, hi, words;
} rl_ps_request;

_Static_assert(sizeof(rl_ps_request) == 12 * sizeof(uint32_t), "PS request layout");

/** @brief Producer is an earlier site index plus one, or zero for launch. */
typedef struct rl_ps_source {
    uint16_t producer, word;
} rl_ps_source;

/** @brief Frozen host recipe, never supplied by the request. Source selects a raw
 * pair (extent in bytes) or a scalar buffer tuple (launch base packs words 0:1,
 * extent is word 2; word 3 unused). Add delta or launch_delta to the immediate
 * byte offset. Request offset is the resolved sum. One result per site and epoch.
 */
typedef struct rl_ps_site {
    uint64_t base;
    uint32_t extent, root, version, offset, words, launch_delta;
    rl_ps_source source, delta;
    bool buffer;
} rl_ps_site;

typedef struct rl_ps_entry {
    rl_orbis_ps_read_span span;
    uint64_t token, va;
    uint32_t site, data[RL_PS_WORD_LIMIT];
} rl_ps_entry;

typedef struct rl_ps_refill {
    uint64_t epoch, topology, map, target, target_lifetime, target_offset, target_bytes;
    unsigned site_count, count, bytes, repeats;
    uint64_t target_token;
    uint32_t original[16], pixels[16];
    bool complete, restarted, color;
    const char *stop;
    rl_ps_site sites[RL_PS_SITE_LIMIT];
    rl_ps_entry entries[RL_PS_REPEATS];
} rl_ps_refill;

/** @brief Synthetic isolated fixtures only. No live writer or target ownership proof exists.
 * Keep command and state private to this thread, modes stable, and end on every exit.
 * Begin and step return unlocked. Only use entries for the immediate private attempt;
 * fence it before stepping again. Plain begin treats the target only as an exclusion.
 */
const char *rl_ps_refill_begin(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                              unsigned count, uint64_t target, uint64_t bytes);
void rl_ps_refill_end(void);

/** @brief Same fixture contract, one tightly packed 4x4 RGBA8 target only.
 * Begin, REPEAT and RESTART seed pixels from the versioned original. Modify only
 * pixels during a private attempt. After COMPLETE, commit once on the owner
 * thread. Only COMMITTED publishes; RESTART requires a fresh private attempt.
 */
const char *rl_ps_refill_color(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                              unsigned count, uint64_t target, uint64_t bytes);
rl_ps_action rl_ps_refill_commit(rl_ps_refill *r);

/** @brief Consume one fenced, immutable readback. NULL means unavailable, not zero.
 * RESTART discards all private results; replay the frozen command with the new epoch
 * and attempt zero. Both REPEAT and RESTART consume one of 32 extra attempts.
 * Terminal is PS ABI word 33. COMPLETE ends private resolution, never grants publication.
 */
rl_ps_action rl_ps_refill_step(rl_ps_refill *r, const rl_ps_request *q, const uint32_t *terminal);

#endif
