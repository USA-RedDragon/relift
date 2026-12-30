#ifndef RELIFT_ORBIS_PS_BATCH_H
#define RELIFT_ORBIS_PS_BATCH_H

#include "ps_refill.h"

typedef enum rl_ps_batch_error {
    RL_PS_BATCH_OK, RL_PS_BATCH_VERSION, RL_PS_BATCH_LENGTH, RL_PS_BATCH_SLOT,
    RL_PS_BATCH_EPOCH, RL_PS_BATCH_ATTEMPT, RL_PS_BATCH_ANSWERED, RL_PS_BATCH_FIELDS,
    RL_PS_BATCH_PARTIAL, RL_PS_BATCH_LIMIT, RL_PS_BATCH_DEPENDENCY
} rl_ps_batch_error;

typedef struct rl_ps_batch_layout {
    size_t request_words, view_words;
} rl_ps_batch_layout;

/** @brief Counts for exact heap allocations at bindings 135 and 136, or zero on overflow. */
rl_ps_batch_layout rl_ps_batch_sizes(size_t sites);

typedef struct rl_ps_site_set {
    uint64_t bits[(RL_PS_BATCH_SITES + 63) / 64];
} rl_ps_site_set;

static inline bool rl_ps_has_site(rl_ps_site_set set, unsigned site)
{
    return site < RL_PS_BATCH_SITES && (set.bits[site / 64] & (UINT64_C(1) << (site % 64)));
}

typedef struct rl_ps_batch {
    rl_ps_batch_error error;
    unsigned count;
    rl_ps_site_set sites;
} rl_ps_batch;

/** @brief Decode fenced binding 135 v2 against frozen launch-pair sites. Bit i of
 * answered denotes a resident site. Attempt is epoch-local; repeats includes
 * restarts. Visit set bits in increasing site order. Errors return no sites.
 * The caller checks terminal faults first.
 */
rl_ps_batch rl_ps_batch_decode(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               rl_ps_site_set answered, unsigned repeats);

typedef struct rl_ps_answer {
    rl_ps_request request;
    uint32_t data[RL_PS_WORD_LIMIT];
} rl_ps_answer;

/** @brief As above, with site_count immutable host answers, indexed by site.
 * Only answered slots are read. Retain original requests and copied payloads,
 * never device view data. Revalidate all span tokens under the VM lock first;
 * invalidate the entire epoch on change. Decode authorizes no VM access.
 */
rl_ps_batch rl_ps_batch_roots(const uint32_t *words, size_t length, const rl_ps_site *sites,
                              size_t site_count, uint64_t epoch, uint32_t attempt,
                              rl_ps_site_set answered, unsigned repeats, const rl_ps_answer *answers);

/** @brief No further requests. This does not authorize publication. */
bool rl_ps_batch_complete(const rl_ps_batch *batch);

#endif
