/** @file fast_unit_run.h
 * @brief Isolated compute for a matched authored UnitGroupDraw. */
#ifndef RL_ORBIS_FAST_UNIT_RUN_H
#define RL_ORBIS_FAST_UNIT_RUN_H

#include "fast_run.h"
#include "fast_unit_match.h"

/** @brief Borrow an immutable successful private match, including its open
 * separate-observations obligation, and exactly one independently authorized
 * GPU-read-only span. Follow rl_fast_run's exclusion, cancellation, lifetime
 * and ownership rules. NULL returns a private POS0 copy; on failure out is
 * empty. No draw, publication, store authority or live admission. */
const char *rl_fast_unit_run(const rl_fast_unit_match *match, const rl_fast_inputs *in, rl_fast_token *out);

#endif
