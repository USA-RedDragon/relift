#ifndef RELIFT_ORBIS_FAST_IMAGES_H
#define RELIFT_ORBIS_FAST_IMAGES_H

#include "ps_desc_image.h"

/** @brief Frozen with one FAST producer module. Set 1 binding 3, compute visibility. */
typedef struct rl_fast_image_site {
    uint32_t producer, node, base;
    rl_ps_desc_op op;
} rl_fast_image_site;

/** @brief Private owner witness from the reached and authorized scalar buffer
 * read. Version identifies this dynamic producer on the actual path. */
typedef struct rl_fast_image_witness {
    uint64_t epoch;
    uint32_t version, producer, node, base, words[8];
} rl_fast_image_witness;

/** @brief No guest descriptor reads. Owner keeps the path, mapping, inputs,
 * targets and backing immutable through the fence. No live draw caller. */
bool rl_fast_image_prepare(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                           const rl_fast_image_site *site, const rl_fast_image_witness *source,
                           uint64_t epoch, uint32_t version, uint64_t exec, rl_ps_desc_image *out);

#endif
