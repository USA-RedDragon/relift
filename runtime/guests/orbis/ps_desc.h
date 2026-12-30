#ifndef RELIFT_ORBIS_PS_DESC_H
#define RELIFT_ORBIS_PS_DESC_H

#include "ps_desc_record.h"
#include "ps_refill.h"

enum { RL_PS_DESC_LIMIT = 128 };

typedef enum rl_ps_desc_op { RL_PS_SAMPLE_2D = 1, RL_PS_LOAD_2D } rl_ps_desc_op;

typedef struct rl_ps_desc_slice {
    uint32_t site, first;
} rl_ps_desc_slice;

/** @brief Frozen checked module metadata. Only ordinary 2D sample or load;
 * the load has no sampler slice. Do not project other operations onto these. */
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
