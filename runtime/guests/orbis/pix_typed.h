/** @file pix_typed.h
 * @brief Detached PIX1 typed bindings for authorized, immutable owner pins. */
#ifndef RELIFT_ORBIS_PIX_TYPED_H
#define RELIFT_ORBIS_PIX_TYPED_H

#include "pix1_pack.h"
#include "ps_desc_image.h"
#include "vkg_types.h"

typedef struct {
    rl_ps_desc_op op;
    uint32_t class_id;
} rl_pix1_typed_use;

typedef struct {
    const VkPhysicalDeviceLimits *limits;
    VkFormatFeatureFlags2 rgba, depth;
    uint64_t epoch;
    uint32_t attempt;
} rl_pix1_context;

typedef struct {
    VkImageCreateInfo image;
    VkImageViewCreateInfo view;
    VkSamplerCreateInfo sampler;
    VkImageLayout layout;
    uint32_t class_id;
    const rl_ps_desc_pin *pin;
} rl_pix1_binding;

typedef struct {
    uint32_t use_count, slot_count;
    const rl_pix1_typed_use *uses;
    const uint32_t *slot_views;
} rl_pix1_views;

/** @brief Validate one active pair before exact or dynamic placement. Pin must
 * hold the original rl_ps_desc_prepare result, not a reconstructed texture.
 * Supply optimal tiling feature flags. Create a private image from the recipe,
 * set view.image to it, upload the selected slices and transition to layout.
 * Owner checks image format limits, allocation and authorization through fence. */
const char *rl_pix1_recipe(const rl_pix1_context *ctx, rl_pix1_typed_use use, const rl_pix1_pair *pair,
                           const rl_ps_desc_pin *pin, rl_pix1_binding *out);

/** @brief Inert objects require zero-filled private backing, not a null binding.
 * An inert recipe does not establish operation support. */
const char *rl_pix1_inert(const rl_pix1_context *ctx, uint32_t class_id, rl_pix1_binding *out);

/** @brief As rl_pix1_pack, with parallel pins for pairs and frozen module views.
 * Supply K bindings. Bind all K at 3+j+(j>=4), including holes (pin == NULL).
 * slot_count reports active rows, not an iteration bound. Outputs disjoint;
 * a refusal leaves all unchanged. No guest or device access. */
const char *rl_pix1_pack_typed(const rl_pix1_source *s, const rl_pix1_views *views,
                               const rl_pix1_context *ctx, const rl_ps_desc_pin *pins,
                               void *memory, size_t capacity, rl_pix1_packed *out, rl_pix1_binding *bindings);

enum { RL_PIX1_FETCH = 1, RL_PIX1_SAMPLE, RL_PIX1_COMPARE };

/** @brief Frozen direct module: slot and sampler kind per original use, class
 * per binding. Kind from sampler presence and depth_compare, independent of
 * descriptor bits. Supply the full math bank byte count if required, zero
 * otherwise, dense color attachment count and other stages' descriptor totals. */
typedef struct {
    rl_pix1_views views;
    const uint32_t *exact_slots, *sampler_kinds;
    uint32_t colors, math_bytes, other_samplers, other_images, other_buffers;
} rl_pix1_exact_layout;

/** @brief Direct profile only. One pair and independent prepared pin per use
 * in ID order, including aliases and untaken paths. Return K active recipes
 * in binding order or a named refusal without changing any output. As for
 * rl_pix1_pack_typed, all spans are stable and outputs disjoint. No device
 * objects created; owner checks remaining allocations and lifetime. */
const char *rl_pix1_pack_exact(const rl_pix1_source *s, const rl_pix1_exact_layout *m,
                               const rl_pix1_context *ctx, const rl_ps_desc_pin *pins,
                               void *memory, size_t capacity, rl_pix1_packed *out, rl_pix1_binding *bindings);

#endif
