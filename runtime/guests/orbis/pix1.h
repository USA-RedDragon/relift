/** @file pix1.h
 * @brief In-memory PIX1 diagnostic projection. Not a serialized ABI. */
#ifndef RL_ORBIS_PIX1_H
#define RL_ORBIS_PIX1_H

#include "graphics.h"

typedef struct {
    const uint32_t *data;
    size_t count;
} rl_pix1_words;

typedef struct { uint32_t index, value; } rl_pix1_reg;
typedef struct { uint32_t ranges, slots, fuel; } rl_pix1_limits;
typedef struct { uint32_t users, declared, inputs, colour, shader_mask, wave, mode; } rl_pix1_controls;

/** @brief Catalog Key, restricted to the four SH and six context entries below.
 * Sorted relative indices. The two SH address entries are unrelocated zeros. */
typedef struct {
    uint32_t stage;
    rl_pix1_words original;
    rl_pix1_reg sh[4], context[6];
    size_t sh_count, context_count;
    rl_pix1_words link;
    uint32_t user_mask;
    rl_pix1_controls controls;
    bool math_bank;
    uint32_t layout_version;
    rl_pix1_limits limits;
} rl_pix1_key;

typedef struct { uint32_t id, kind, node, dwords; } rl_pix1_site;
/** @brief UINT32_MAX denotes no sampler. */
typedef struct { uint32_t id, site, opcode, dmask, image_sgpr, sampler_sgpr; } rl_pix1_use;
typedef struct { uint32_t site, pair, bytes; } rl_pix1_hint;

typedef struct {
    uint32_t shader_mask, channels[4];
    bool barycentric;
    const rl_pix1_site *sites;
    size_t site_count;
    const rl_pix1_use *uses;
    size_t use_count;
    const rl_pix1_hint *hints;
    size_t hint_count;
} rl_pix1_requirements;

typedef struct {
    rl_pix1_key key;
    rl_pix1_words fragment;
    rl_pix1_requirements requirements;
} rl_pix1_row;

/** @brief Single contiguous physical allocation identity, not a mapping ID. */
typedef struct { uint64_t address, bytes, backing, offset; } rl_pix1_span;

enum {
    RL_PIX1_INT64 = 1, RL_PIX1_FRAGMENT_ATOMICS = 2, RL_PIX1_RTE = 4, RL_PIX1_PRESERVE = 8,
    RL_PIX1_NO_QUERY = 16, RL_PIX1_NO_EFFECTS = 32, RL_PIX1_PRIVATE = 64, RL_PIX1_NO_REUSE = 128,
    RL_PIX1_COMPLETE_SPANS = 256, RL_PIX1_CENTER = 512, RL_PIX1_REQUIRED = 1023,
    RL_PIX1_NO_DISCARD = 1024,
};

/** @brief All pointers borrow sealed typed storage with trustworthy physical
 * extents. Pin is an independent compiler result, not a candidate from rows.
 * Code is the complete authorized copy at inputs[0]; inputs[1] is VS code.
 * Include every other resource read, including image backing and metadata.
 * The owner must prove the facts in proof for this ticket, never infer them
 * from matching addresses. No live producer or serialized row reader yet. */
typedef struct {
    const rl_pix1_row *pin, *rows;
    size_t count, bytes;
    rl_pix1_words code;
    uint64_t ticket;
    const rl_pix1_span *inputs;
    size_t input_count;
    rl_pix1_span target;
    uint32_t proof;
    /** @brief Only for an authored MRTZ export with independent evidence
     * of no guest discard. Supply the whole padded depth storage. */
    rl_pix1_span depth;
} rl_pix1_request;

typedef struct {
    const rl_pix1_row *row;
    const rl_orbis_graphics *vertex;
    uint64_t ticket;
    uint32_t users[32], written;
    uint32_t color_info;
    uint64_t depth_address, paired_color_address;
} rl_pix1_link;

/** @brief Only after ordinary miss and exact vertex selection on this packet.
 * NULL means diagnostic match only, not authority to read, submit or publish.
 * On refusal leave disjoint out untouched. No guest reads by the matcher. */
const char *rl_pix1_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_draw *draw,
                          const rl_orbis_graphics *vertex, const rl_pix1_request *request, rl_pix1_link *out);

#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
/** @brief Fail closed on ambiguity, malformed rows, checked candidates and
 * changes to the ordinary selector's two explicit miss classifications. */
const char *rl_orbis_graphics_pix1(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                   const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_draw *draw,
                                   const rl_pix1_request *request, rl_pix1_link *out);
#endif

#endif
