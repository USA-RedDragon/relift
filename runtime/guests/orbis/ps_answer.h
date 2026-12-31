#ifndef RELIFT_ORBIS_PS_ANSWER_H
#define RELIFT_ORBIS_PS_ANSWER_H

#include "ps_batch.h"
#include "ps_draw_owner.h"

typedef struct rl_ps_receipt {
    rl_ps_answer answer;
    uint64_t token;
} rl_ps_receipt;

typedef struct rl_ps_launch {
    rl_ps_ownership ownership;
    const rl_ps_draw_owner *owner;
    const rl_ps_receipt *resident;
    uint32_t user[32], users, written;
    uint32_t root, offset, words, extent, version;
    uint64_t epoch;
    uint32_t attempt, repeats;
} rl_ps_launch;

typedef struct rl_ps_reply {
    rl_ps_action action;
    const char *stop;
    rl_ps_receipt receipt;
} rl_ps_reply;

/** @brief Isolated one-site v1 only. Hold rl_ps_versions_lock for both calls.
 * Freeze the matched row triple, written launch words, proved extent and version,
 * and complete owner for the epoch. Supply only original private host receipts.
 * Rebuild binding 136 before each attempt; recheck under the publication lock.
 * Discard the epoch on failure. Drop the lock before execution or waiting.
 */
const char *rl_ps_answer_view_locked(const rl_ps_launch *launch, uint32_t view[33]);

/** @brief Consume fenced binding 135 and ABI word 33. STOP discards the epoch;
 * COMPLETE is clean, not publication authority. On REPEAT keep the returned
 * receipt immutable, advance attempt and total repeats, then rebuild the view.
 */
rl_ps_reply rl_ps_answer_locked(const rl_ps_launch *launch, const rl_ps_request *request, const uint32_t *terminal);

#endif
