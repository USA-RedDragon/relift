/** @file fast_unit_pin.h
 * @brief Detached original and both keyed compiler variants. Not a match. */
#ifndef RL_ORBIS_FAST_UNIT_PIN_H
#define RL_ORBIS_FAST_UNIT_PIN_H

#include "fast_match.h"
#include "fast_unit_launch.h"

/** @brief Both axes are [vertices, primitives], independently specified. */
typedef struct {
    uint32_t declared[2], reserved[2];
} rl_fast_unit_slots;

/** @brief Adapter 3 adds StoreReadDisjointness and StoreOrderAndCommit.
 * Only variant zero can execute, with exactly one private XYZ log slot. */
enum { RL_FAST_UNIT_STORE = 3, RL_FAST_STORE_TAIL = 12, RL_FAST_STORE_SCRATCH = 64 * 9 };

/** @brief Adapter 1, contract RL_FAST_UNIT_GROUP_DRAW (2) names the exact
 * ordered UnitGroupDraw obligations checked by the compiler. The complete
 * pre-relocation header includes all register pairs. The two keys follow
 * candidate.variants in order; both must agree with the independent launch
 * witness, which permits only the first variant. No optional tables or link.
 * Keep independent pin and offer storage including every counted span. */
typedef struct {
    uint32_t adapter, contract, groups, start_valid;
    rl_fast_words header, reachable;
    rl_fast_unit_slots slots[2];
    rl_fast_candidate candidate;
} rl_fast_unit_pin;

#endif
