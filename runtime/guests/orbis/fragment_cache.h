#ifndef RELIFT_ORBIS_FRAGMENT_CACHE_H
#define RELIFT_ORBIS_FRAGMENT_CACHE_H

#include "pm4.h"

/** @brief Start one observation interval, superseding the previous one even on failure.
 * Zero means refused. No pointer or pin escapes the VM lock. A current generation only
 * reports absence of intervening VM writes and topology changes at the instant checked;
 * it neither owns the submitted image nor authorizes skipping a read.
 */
uint64_t rl_orbis_fragment_arm(const rl_orbis_color *color);
bool rl_orbis_fragment_current(const rl_orbis_color *color, uint64_t generation);

#endif
