/** @file fast_relocation.h
 * @brief Check one sealed, preselected stage-2 creation without guest access. */
#ifndef RL_ORBIS_FAST_RELOCATION_H
#define RL_ORBIS_FAST_RELOCATION_H

#include "fast_match.h"

/** @brief Independent immutable observations, not guest pointers. The owner
 * supplies the count of eligible creations, a non-reused creation generation,
 * and the generation and source VA of each last program-register value write.
 * Inline or unknown writers have no generation. Original header and created
 * program precede relocation; relocated header and bound program are from
 * those same guest ranges at the prepared draw. Hold exclusive ownership
 * from observation through retirement. No live producer exists here. */
typedef struct {
    size_t owners;
    uint64_t generation, base, code;
    struct { uint64_t generation, source; } writer[2];
    rl_fast_words original, relocated, created, bound;
} rl_fast_creation;

/** @brief Compare against the full, pre-relocation header paired with a
 * trusted compiler candidate. NULL sets only stage, original, es_lo/hi,
 * optional opaque control from the pre-relocation context table and
 * relocation_proved. On error do not consume the unchanged output. Pass a
 * success to rl_orbis_fast_match for actual PM4 values and all other checks.
 * This checks correspondence, not the authority or lifetime of observations. */
const char *rl_fast_relocation(const rl_fast_candidate *pin, rl_fast_words header,
                               const rl_fast_creation *record, rl_fast_evidence *out);

#endif
