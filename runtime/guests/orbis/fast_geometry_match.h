/** @file fast_geometry_match.h
 * @brief Borrow one authored build original and a separately selected offer. */
#ifndef RL_ORBIS_FAST_GEOMETRY_MATCH_H
#define RL_ORBIS_FAST_GEOMETRY_MATCH_H

#include "fast_writer.h"

/** @brief Adapter v1. Word spans carry actual element counts. Contract 1 is
 * the exact ordered DirectPointDraw obligation list checked by the emitter.
 * No omitted table bytes: the relative header carries every original pair.
 * Zero ranges, zero math ABI and publication ABI 1 encode absent options;
 * publication ABI 2 has no extension. All unused array elements are zero. */
typedef struct {
    uint32_t adapter, contract, groups, start_valid;
    rl_fast_words header, reachable;
    rl_fast_candidate candidate;
} rl_fast_geometry_pin;

/** @brief Freeze the queue, commands and all host storage before inspection.
 * Supply complete preselected slices and independent sealed creation and
 * draw copies. All pin and offer spans and the four copies must have disjoint
 * host storage. Counts describe readable arrays, not guest pointers.
 * The earlier writer receipt must be from the same author-owned epoch.
 * The compiler gives requirements, not actual worker or placement evidence. */
typedef struct {
    const rl_fast_geometry_pin *pin, *offer;
    size_t pins, offers;
    const rl_fast_creation *creation;
    bool ordinary_hit, no_system_debugger, exports_enabled;
    uint32_t user_count, users[32], values[32], groups, waves;
    const rl_fast_wave *wave[2];
} rl_fast_geometry_input;

/** @brief Before submission only. NULL returns borrowed metadata in out,
 * otherwise the first refusal leaves out untouched. No authority or draw. */
const char *rl_fast_geometry_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                   const rl_orbis_pm4_draw *draw, const rl_fast_geometry_input *input,
                                   rl_fast_match *out);

#endif
