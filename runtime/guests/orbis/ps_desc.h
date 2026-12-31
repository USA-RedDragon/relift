#ifndef RELIFT_ORBIS_PS_DESC_H
#define RELIFT_ORBIS_PS_DESC_H

#include "ps_desc_record.h"
#include "ps_refill.h"

enum { RL_PS_DESC_LIMIT = 128 };

typedef enum rl_ps_desc_op {
    RL_PS_SAMPLE_2D = 1, RL_PS_LOAD_2D, RL_PS_SAMPLE_1D, RL_PS_SAMPLE_3D, RL_PS_SAMPLE_ARRAY,
    RL_PS_SAMPLE_CUBE, RL_PS_COMPARE_2D_LZ, RL_PS_SAMPLE_2D_LZ, RL_PS_SAMPLE_2D_LOD,
    RL_PS_LOAD_ARRAY, RL_PS_SAMPLE_LAYERED, RL_PS_SAMPLE_VOLUME_TEXEL, RL_PS_SAMPLE_MULTI_R8, RL_PS_QUERY_LOD,
    RL_PS_MIMG = 1u << 16
} rl_ps_desc_op;

/** @brief CheckedDescriptor.op is private frozen module metadata, not wire data.
 * Bits 14:7 are the GFX10 opcode, 6:4 the guest DIM, 3:0 the channel mask. */
static inline unsigned rl_ps_desc_code(rl_ps_desc_op op)
{
    return (op >> 7) & 255u;
}

static inline unsigned rl_ps_desc_dim(rl_ps_desc_op op)
{
    return (op >> 4) & 7u;
}

static inline bool rl_ps_desc_load(rl_ps_desc_op op)
{
    unsigned code = rl_ps_desc_code(op);
    return op == RL_PS_LOAD_2D || op == RL_PS_LOAD_ARRAY ||
           ((op & RL_PS_MIMG) && (code == 0 || code == 1 || code == 14));
}

static inline bool rl_ps_desc_valid_op(rl_ps_desc_op op)
{
    if (!(op & RL_PS_MIMG))
        return op >= RL_PS_SAMPLE_2D && op <= RL_PS_QUERY_LOD;
    unsigned code = rl_ps_desc_code(op), dim = rl_ps_desc_dim(op), mask = op & 15u;
    if ((op & ~0x7fffu) != RL_PS_MIMG || !mask)
        return false;
    if (dim == 0)
        return code == 32;
    if (dim == 3)
        return code == 36 || code == 39;
    if (dim != 1 && dim != 2 && dim != 5)
        return false;
    if (rl_ps_desc_load(op))
        return code != 14 || dim != 1 || !(mask & 4u);
    if (code == 96)
        return dim == 1 && !(mask & 12u);
    if (code == 160)
        return dim == 1 || dim == 5;
    if (code == 165)
        return dim == 1 && (mask == 1 || mask == 3 || mask == 7 || mask == 10 || mask == 15);
    if (code < 32 || code >= 96 || ((code & 8u) && (dim != 1 || mask != 1)))
        return false;
    return code < 64 || (dim != 2 && !(mask & (mask - 1)) && (code & 6u) != 2);
}

typedef struct rl_ps_desc_slice {
    uint32_t site, first;
} rl_ps_desc_slice;

/** @brief Frozen module operation and view. SAMPLE_2D is implicit; LZ is
 * proven literal zero. Loads have no sampler slice. Never infer from T#. */
typedef struct rl_ps_desc_use {
    uint32_t node, binding;
    rl_ps_desc_op op;
    rl_ps_desc_slice image, sampler;
} rl_ps_desc_use;

/** @brief Nonzero owner-local references, not guest addresses. */
typedef struct rl_ps_desc_pair {
    uint64_t view, sampler;
} rl_ps_desc_pair;

/** @brief Owner authorization through this attempt's fence, including backing
 * extent, ordering, target exclusion and exact typed resources for these words. */
typedef struct rl_ps_desc_pin {
    uint64_t epoch;
    uint32_t attempt, version;
    rl_ps_desc_op op;
    uint32_t words[12];
    rl_ps_desc_pair pair;
    const struct rl_ps_desc_image *image;
} rl_ps_desc_pin;

typedef struct rl_ps_desc_plan {
    const rl_ps_refill *bytes;
    uint32_t attempt, repeats, version;
    const rl_ps_desc_use *uses;
    unsigned use_count, capacity;
    const rl_ps_request *requests;
    unsigned request_count;
    const rl_ps_desc_pin *pins;
    unsigned pin_count;
    rl_ps_desc_pair inert;
} rl_ps_desc_plan;

typedef struct rl_ps_desc_row {
    uint32_t binding, record[18];
    rl_ps_desc_pair pair;
    const char *invalid;
    const struct rl_ps_desc_image *image;
} rl_ps_desc_row;

typedef struct rl_ps_desc_table {
    unsigned count;
    rl_ps_desc_row rows[RL_PS_DESC_LIMIT];
} rl_ps_desc_table;

/** @brief Rebuild from validated immutable byte entries and the ordered log of
 * fenced, terminal-clean descriptor demands since epoch start. Attempt is the
 * new header value; repeats includes restarts. Capacity is the remaining device
 * and SSBO budget in uses. Inert must be legal, private and never sampled.
 * On success append only each record to binding 136 in order. On stop discard
 * the whole attempt. Output must not overlap input. No live draw caller. */
const char *rl_ps_desc_build(const rl_ps_desc_plan *plan, rl_ps_desc_table *out);

#endif
