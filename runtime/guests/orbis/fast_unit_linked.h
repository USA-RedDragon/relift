/** @file fast_unit_linked.h
 * @brief Detached FlatPin fixture, separate from the POS0 and point APIs. */
#ifndef RL_ORBIS_FAST_UNIT_LINKED_H
#define RL_ORBIS_FAST_UNIT_LINKED_H

#include "fast_unit_draw.h"

enum { RL_FAST_UNIT_LINKED_V1 = 1, RL_FAST_UNIT_LINKED_WORDS = 910 + 512 };

/** @brief One trusted emission from unitparam::FlatPin, not two independently
 * selectable stages. Keep it and all borrowed data frozen through retirement. */
typedef struct {
    uint32_t version, key[9], control, provoking_last;
    const rl_fast_unit_pin *geometry;
    const rl_fast_ps_pin *pixel;
} rl_fast_unit_link;

/** @brief The original five POS0 rows (v0..3 and v7) remain in the unit
 * starts. Supply separate sealed and offered PARAM rows in v4,5,6,8 order. */
typedef struct {
    uint32_t count;
    rl_fast_vector row[4];
} rl_fast_unit_parameters;

typedef struct {
    const rl_fast_unit_link *seal;
    const rl_fast_unit_parameters *sealed, *start;
} rl_fast_unit_link_input;

/** @brief The immutable match includes the observed control and ordered entry
 * rows. Its unit member alone is not a valid POS0 match. */
typedef struct {
    rl_fast_unit_match unit;
    const rl_fast_unit_link *seal;
    rl_fast_unit_link link;
    rl_fast_vector vectors[9];
} rl_fast_unit_linked_match;

/** @brief At the prepared callback only. No memory grant or draw. */
const char *rl_fast_unit_linked_compare(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                       const rl_orbis_pm4_draw *draw, const rl_fast_unit_input *in,
                                       const rl_fast_unit_link_input *link, rl_fast_unit_linked_match *out);

/** @brief Apply all ownership, device and private target rules of rl_fast_unit_draw.
 * Only the sole PS pin from the matched FlatPin and independently witnessed
 * original bytes may be used. RL_FAST_UNIT_SEPARATE_OBSERVATIONS stays open.
 * No live use, guest publication or ownership transfer beyond heap pixels. */
const char *rl_fast_unit_linked_draw(const rl_fast_unit_linked_match *match, const rl_fast_pair_input *raster,
                                    const rl_fast_inputs *in, const rl_fast_target *target, rl_fast_pixels *out);

#endif
