/** @file fast_run.h
 * @brief Private, authored Wave64 transaction. Not a live dispatch path. */
#ifndef RL_ORBIS_FAST_RUN_H
#define RL_ORBIS_FAST_RUN_H

#include "fast_match.h"
#include <stdatomic.h>

typedef struct {
    uint64_t addr;
    uint32_t bytes;
} rl_fast_span;

typedef struct {
    rl_fast_words bank;
    const atomic_bool *cancelled;
    uint32_t count;
    rl_fast_span span[64];
} rl_fast_inputs;

typedef struct {
    const rl_fast_candidate *candidate;
    const rl_fast_variant *variant;
    uint64_t version[64];
    uint32_t *data;
    uint32_t words;
} rl_fast_token;

/** @brief Require rl_orbis_compute_require before device creation. Call unlocked.
 * Borrow a successful immutable match, sealed ABI 3 bank if needed, and independently
 * authorized GPU-read-only spans (4/8/16/32/64 bytes) under external exclusion.
 * Hold that exclusion, immutable records and sticky cancellation through use.
 * NULL means a private copy in out; free its data. On error out is empty.
 * Versions attest to the final locked check only; no lease or render authority.
 */
const char *rl_fast_run(const rl_fast_match *match, const rl_fast_inputs *in, rl_fast_token *out);

#endif
