#ifndef RELIFT_ORBIS_PS_BATCH_H
#define RELIFT_ORBIS_PS_BATCH_H

#include "ps_refill.h"

typedef enum rl_ps_batch_error {
    RL_PS_BATCH_OK, RL_PS_BATCH_VERSION, RL_PS_BATCH_LENGTH, RL_PS_BATCH_SLOT,
    RL_PS_BATCH_EPOCH, RL_PS_BATCH_ATTEMPT, RL_PS_BATCH_ANSWERED, RL_PS_BATCH_FIELDS,
    RL_PS_BATCH_PARTIAL, RL_PS_BATCH_LIMIT
} rl_ps_batch_error;

typedef struct rl_ps_batch {
    rl_ps_batch_error error;
    unsigned count, sites[RL_PS_REPEATS];
} rl_ps_batch;

/** @brief Decode fenced binding 135 v2 against frozen launch-pair sites. Bit i of
 * answered denotes a resident site. Attempt is epoch-local; repeats includes
 * restarts. Errors return no sites. The caller checks terminal faults first.
 */
rl_ps_batch rl_ps_batch_decode(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               uint64_t answered, unsigned repeats);

/** @brief No further requests. This does not authorize publication. */
bool rl_ps_batch_complete(const rl_ps_batch *batch);

#endif
