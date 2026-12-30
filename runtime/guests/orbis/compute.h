/**
 * @file compute.h
 * @brief RDNA2 PM4 dispatch of one work-item from an immutable AOT kernel.
 */
#ifndef RELIFT_ORBIS_COMPUTE_H
#define RELIFT_ORBIS_COMPUTE_H

#include "pm4.h"

struct rlvk_buf;
struct rlvk_dev;
bool rl_orbis_math_binding(const uint32_t *spv, size_t bytes);
const struct rlvk_buf *rl_orbis_rsq_table(const struct rlvk_dev *v);

typedef enum rl_orbis_recipe_kind {
    RL_ORBIS_RECIPE_CONST, RL_ORBIS_RECIPE_USER, RL_ORBIS_RECIPE_BITSET1, RL_ORBIS_RECIPE_COPY,
} rl_orbis_recipe_kind;

typedef struct rl_orbis_recipe_op {
    rl_orbis_recipe_kind kind;
    uint32_t a, b;
} rl_orbis_recipe_op;

typedef enum rl_orbis_compute_root {
    RL_ORBIS_COMPUTE_POINTER,
    RL_ORBIS_COMPUTE_TYPED_BUFFER,
    RL_ORBIS_COMPUTE_INDEXED_USER_BUFFER,
} rl_orbis_compute_root;

/** @brief Proven scalar origin of the read-only T#. Zero load_words is absent. */
typedef struct rl_orbis_compute_image_read {
    uint32_t pair, offset, load_words, first_word;
} rl_orbis_compute_image_read;

/** @brief Trusted host data. The SPIR-V must come from gfx10.3
 * Options::compute_one(user_sgprs) for these exact guest words, not from the
 * guest. The caller owns the aligned, exclusively accessible read/write guest
 * window for the duration of the walk.
 */
typedef struct rl_orbis_compute {
    const uint32_t *code, *spv;
    size_t code_bytes, spv_bytes;
    uint32_t rsrc2, rsrc1_mode, threads[3];
    uint64_t base;
    size_t bytes;
    /** @brief AOT source address for diagnostics only. With a nonzero
     * pointer_pair, binding 1 starts at the live user SGPR pair (index + 1)
     * plus the first accessed displacement, or at the base of the user V#
     * in typed-buffer mode; bytes covers the access span.
     */
    uint64_t source;
    uint32_t pointer_pair, group_stride;
    int32_t displacement;
    bool raw_buffer, group_store, wave64, rsrc1_dx10;
    const rl_orbis_recipe_op *recipe;
    size_t recipe_count;
    uint32_t view_abi;
    rl_orbis_compute_root root_kind;
    /** @brief Bound address before the mapping lock expands base and bytes. */
    uint64_t view_anchor;
    /** @brief Complete initial scalar read required before running a wide-load kernel. */
    uint32_t anchor_bytes;
    /** @brief Optional second immutable scalar read, never an alternate anchor. */
    uint32_t second_pair, second_displacement, second_bytes;
    uint64_t second_anchor;
    rl_orbis_compute_image_read image_read, image_store;
    uint32_t table_abi;
    bool image_store_1d, typed_grid;
    uint32_t typed_records;
    const uint8_t *cos_table_zstd;
    size_t cos_table_zstd_size;
    size_t (*cos_table_decode)(void *, size_t, const void *, size_t);
    struct { uint32_t pair, extent; bool write, scalar; } indexed[3];
    struct { uint64_t lo, hi; } indexed_span[3];
} rl_orbis_compute;

/** @brief Register once at startup before creating the shared Vulkan device. */
bool rl_orbis_compute_require(void);
void rl_orbis_compute_reset(void);
/** @brief Describe unsupported dispatch controls or return NULL for valid state. */
const char *rl_orbis_compute_state(const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d, const rl_orbis_compute *k);
/** @brief Select one unambiguous AOT program by code and dispatch state. */
const rl_orbis_compute *rl_orbis_compute_select(const rl_orbis_compute *kernels, size_t count, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d, const char **reason);
/** @brief Validate a live binding and derive the exact guest transfer span. */
const char *rl_orbis_compute_bind(rl_orbis_compute *k, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d);
/** @brief Select and run one AGC dispatch with live memory and shader-miss diagnostics. */
bool rl_orbis_compute_launch(const rl_orbis_compute *kernels, size_t count, rl_orbis_pm4 *p,
                             const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d, const char **reason);
/** @brief Execute the validated binding for this dispatch without recomputing its window. */
bool rl_orbis_compute_dispatch(const rl_orbis_compute *bound, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d);

bool rl_orbis_ci_compute_dispatch(const rl_orbis_compute *k, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d);

#endif
