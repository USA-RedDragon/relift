/** @file compute_image_check.h
 * @brief Private host witnesses for independent R32ui compute sites. */
#ifndef RELIFT_ORBIS_COMPUTE_IMAGE_CHECK_H
#define RELIFT_ORBIS_COMPUTE_IMAGE_CHECK_H

#include "ps_draw_owner.h"
#include "surface_gfx10.h"

enum { RL_CI_SITES = 256, RL_CI_BUFFERS = 16 };

/** @brief Compact representation of one proved eight-word recipe. Zero
 * words selects contiguous user registers. Otherwise user names the low
 * register of the pointer pair; offset is in bytes. Four denotes two
 * consecutive X4s; eight or sixteen denotes one whole transaction.
 * Set reached only for independently proved unconditional producers. */
typedef struct {
    uint32_t user, offset, words, first;
    bool store, reached;
} rl_ci_site;

/** @brief A trusted AOT owner supplies all sites in issue order, immutable
 * launch data, complete buffer extents and every guest buffer descriptor
 * read. The latter must be unconditional, read-only and include any unused
 * words. Buffer decoding and proof of completeness belong to the caller. */
typedef struct {
    uint32_t user[16];
    unsigned users, count, buffers, descriptions;
    rl_ci_site sites[RL_CI_SITES];
    rl_ps_draw_range buffer[RL_CI_BUFFERS], description[RL_CI_BUFFERS];
} rl_ci_plan;

typedef struct {
    rl_ps_draw_owner owner;
    rl_orbis_gfx10_level level[2];
    uint32_t input[16 + 8 * RL_CI_SITES];
    unsigned input_words;
} rl_ci_witness;

/** @brief Hold rl_ps_versions_lock through check and private snapshots.
 * Zero slice_stride means unused (index 0 sampled, 1 storage). Upload
 * exactly input_words at binding 1. Discard on any non-NULL result.
 * Unlock for submission; keep the witness private and immutable. Recheck
 * under a fresh lock through atomic publication. Not a lease or a proof
 * of queue ordering, cancellation, feature support or shader readiness. */
const char *rl_ci_check_locked(const rl_ci_plan *plan, rl_ci_witness *witness);
const char *rl_ci_recheck_locked(const rl_ci_witness *witness);

#endif
