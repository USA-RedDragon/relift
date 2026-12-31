/** @file pix1_vk.h
 * @brief Detached PIX1 execution. No automatic draw caller. */
#ifndef RL_ORBIS_PIX1_VK_H
#define RL_ORBIS_PIX1_VK_H

#include "pix1.h"
#include "pix1_inputs.h"
#include "pix1_sink.h"

/** @brief Authored fixture assumption only; no live owner or decoder proof.
 * Owner-certified tight RGBA8 UNORM, identity swizzle, normalized nearest
 * clamp-to-edge, level zero. One immutable private copy per supplied pair. */
typedef struct {
    uint64_t view, version;
    const uint8_t *texels;
    size_t bytes;
    uint32_t width, height;
} rl_pix1_rgba8;

/** @brief Single-use isolated fixture. Keep the matched packet, owner, sealed
 * sources, pure descriptor-free vertex and row pinned until return. No other
 * submitter, session change or unmanaged writer. Initialize consumed to false.
 * The owner certifies exact correspondence of each pair and its typed copy. */
typedef struct {
    const rl_pix1_link *link;
    const rl_orbis_pm4_draw *draw;
    const rl_pix1_inputs *inputs;
    const rl_ps_draw_owner *owner;
    const atomic_bool *cancelled;
    rl_pix1_rgba8 copies[RL_PIX1_SLOTS];
    atomic_bool consumed;
} rl_pix1_fixture;

/** @brief NULL only after publication. Never resubmit a failed fixture. */
const char *rl_pix1_vk(rl_pix1_fixture *fixture);

#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
/** @brief Enabled features from the draw registration, after device creation. */
const char *rl_pix1_draw_features(void);
#endif

#endif
