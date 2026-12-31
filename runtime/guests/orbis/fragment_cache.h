#ifndef RELIFT_ORBIS_FRAGMENT_CACHE_H
#define RELIFT_ORBIS_FRAGMENT_CACHE_H

#include "fragment_projection.h"

/** @brief Collect both planes and their aliases with the Orbis VM lock held.
 * Rows include the entire effective host pages. Only [0, count) is valid;
 * failure always clears count. OK reports coverage, not read eligibility:
 * unobserved covers the VM's VideoOut registry, not transient external tools,
 * pending writes or a future read. No pointer escapes the walk.
 */
rl_fragment_result rl_orbis_fragment_facts_locked(const rl_orbis_color *color, rl_fragment_region *rows,
                                                  size_t capacity, size_t *count);

/** @brief Start one observation interval, superseding the previous one even on failure.
 * Zero means refused. No pointer or pin escapes the VM lock. A current generation only
 * reports absence of intervening VM writes and topology changes at the instant checked;
 * it neither owns the submitted image nor authorizes skipping a read.
 * Before installing any Orbis debugger, watch, capture or host import,
 * invalidate under the VM lock and exclude new arms until release. Current
 * mode checks can veto an interval, not detect a transient attach/detach.
 */
uint64_t rl_orbis_fragment_arm(const rl_orbis_color *color);
bool rl_orbis_fragment_current(const rl_orbis_color *color, uint64_t generation);

#ifdef RL_ORBIS_COPY_READS
/** @brief Diagnostic only. In addition to fragment_current, reject any attempted
 * GPU transfer read overlapping either inverse plane and any well-formed queue
 * label read since arm. No proof about raw loans, other signals, skipped memory
 * accesses or device recovery. Never defer a publication based on this result.
 */
bool rl_orbis_fragment_read_quiet(const rl_orbis_color *color, uint64_t generation);
#endif

#endif
