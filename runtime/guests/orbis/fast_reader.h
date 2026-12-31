/** @file fast_reader.h
 * @brief Authored-only host-copy bridge, not a draw or shader admission path. */
#ifndef RL_ORBIS_FAST_READER_H
#define RL_ORBIS_FAST_READER_H

#include "fast_draw_internal.h"
#include "ps_inputs.h"
#include <string.h>

typedef struct {
    uint32_t count, raw_bytes;
    uint16_t indices[3 * 128];
} rl_fast_reader;

/** @brief Stage a nonempty, no-clip v2 publication from one successful rl_fast_compute.
 * Borrow the same sealed match, token and geometry, and the independent compiler
 * key for the authored set 0 binding 1 reader. Never use guest pointers or live
 * matches. Seal inputs and use isolated replay only, vertex ABI base zero, u16
 * index_snapshot, one triangle-list instance, first provoking and no restart.
 * The caller owns the pixel plan, device checks, exclusion and final recheck. */
static inline const char *rl_fast_reader_stage(const rl_fast_match *match, const rl_fast_token *token,
                                               const rl_fast_geometry *geometry, const uint32_t key[9],
                                               rl_ps_inputs *inputs, rl_fast_reader *out)
{
    if (!out)
        return "reader result";
    *out = (rl_fast_reader){ 0 };
    if (!match || !match->candidate || !match->variant || !token || !token->data || !geometry ||
        !geometry->device || !geometry->buffer.buffer || !key || !inputs || token->candidate != match->candidate ||
        token->variant != match->variant || !geometry->triangles)
        return "reader source";
    const rl_fast_candidate *c = match->candidate;
    uint32_t waves = match->variant->waves;
    if (!waves || waves > 2 || match->variant != &c->variants[waves - 1] || c->publication_abi != 2 ||
        key[0] != 2 || key[1] || !key[2] || key[2] > 9 || !key[5] || key[5] > key[2])
        return "reader profile";
    if (token->words != 910 + 512 * key[2] || token->words != c->publication_words ||
        geometry->buffer.size < token->words * 4)
        return "reader extent";
    if (memcmp(key, c->link_key, sizeof c->link_key) || memcmp(key, token->data + 901, sizeof c->link_key))
        return "reader link";
    rl_fast_words record = { token->data, token->words };
    const char *stop = rl_fast_check_command(record, geometry->vertices, geometry->triangles, 64 * waves);
    if (stop)
        return stop;
    rl_ps_input span = { RL_PS_VERTEX, 0, token->words * 4 };
    stop = rl_ps_inputs_add(inputs, span, record.data);
    if (stop)
        return stop;
    out->raw_bytes = token->words * 4;
    out->count = 3 * geometry->triangles;
    for (unsigned i = 0; i < out->count; ++i)
        out->indices[i] = (uint16_t)record.data[512 + i];
    return NULL;
}

#endif
