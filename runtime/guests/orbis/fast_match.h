/** @file fast_match.h
 * @brief Detached FAST point contract. Borrow only from sealed authored storage. */
#ifndef RL_ORBIS_FAST_MATCH_H
#define RL_ORBIS_FAST_MATCH_H

#include "fast_launch.h"

typedef struct {
    const uint32_t *data;
    size_t count;
} rl_fast_words;

typedef struct {
    uint32_t version, indices, values, vectors, stride, images, ranges, words;
} rl_fast_layout;

typedef struct {
    uint32_t waves;
    rl_fast_layout entry;
    rl_fast_words compute;
} rl_fast_variant;

typedef struct {
    uint32_t reg;
    uint64_t mask;
} rl_fast_row;

typedef struct {
    uint32_t version, stage, wave_size;
    rl_fast_words original;
    uint32_t es_lo, es_hi, rsrc1, rsrc2;
    uint32_t out_config, idx_format, pos_format, vs_out_cntl, subgroup, gs_instance;
    uint32_t user_count, users[32], entry_count, entry_users[32], omitted_count, omitted_users[32];
    uint32_t row_count;
    const rl_fast_row *rows;
    uint32_t ranges, images, image_capacity;
    uint32_t publication_abi, link_key[9], link_extension[4];
    uint32_t scratch_words, publication_words;
    uint32_t math_abi, math_set, math_binding;
    bool math_required, nan_stop;
    rl_fast_words reader;
    rl_fast_variant variants[2];
} rl_fast_candidate;

typedef struct {
    rl_fast_row row;
    uint32_t value[64];
} rl_fast_vector;

typedef struct {
    uint32_t valid, index, s3, exec_lo, exec_hi, scc, vcc_lo, vcc_hi;
    uint32_t row_count;
    const rl_fast_vector *vectors;
} rl_fast_wave;

typedef struct {
    bool ordinary_hit, no_system_debugger, exports_enabled, relocation_proved;
    /** @brief Optional original context entry, never a default or PM4-derived value. */
    bool has_opaque_context;
    uint32_t opaque_context;
    uint32_t stage, es_lo, es_hi;
    rl_fast_words original;
    uint32_t user_count, users[32], values[32];
    uint32_t groups, waves;
    const rl_fast_wave *wave[2];
} rl_fast_evidence;

typedef struct {
    const rl_fast_candidate *candidate;
    const rl_fast_variant *variant;
    rl_orbis_fast_launch launch;
    const rl_fast_wave *wave[2];
} rl_fast_match;

/** @brief Compare a single conditional slice with an independent compiler pin.
 * NULL on success; no guest memory access, selection fallback or draw. */
const char *rl_orbis_fast_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                const rl_orbis_pm4_draw *d, const rl_fast_evidence *e,
                                const rl_fast_candidate *trusted, const rl_fast_candidate *slice,
                                size_t count, rl_fast_match *out);

#endif
