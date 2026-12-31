/** @file pix1_inputs.h
 * @brief Detached projection of a draw owner's sealed inputs. No PM4 or VM access. */
#ifndef RL_ORBIS_PIX1_INPUTS_H
#define RL_ORBIS_PIX1_INPUTS_H

#include "pix1_pack.h"

/** @brief Only for an owner that already established a coherent, immutable draw.
 * The ticket identifies one draw, linked module and generation, never just a VA.
 * Required comes from the linked module. Copy only written users before edits.
 * Initialize source pointers to NULL. Populate sorted disjoint ranges with exact
 * authorized private copies, not guest pointers. Each range version identifies
 * its immutable copy within this ticket. Pin combined bindings by view/version
 * after checking use class, layout, backing, aliases and original paired words.
 * Fetch has zero sampler words. Do not add skipped, synthetic or guessed rows.
 * No live producer exists here; a nonzero ticket or version proves nothing alone.
 */
typedef struct {
    uint64_t ticket;
    uint32_t required;
    rl_pix1_source source;
    rl_pix1_range ranges[RL_PIX1_ROWS];
    rl_pix1_pair pairs[RL_PIX1_SLOTS];
} rl_pix1_inputs;

/** @brief Borrow the sealed rows for rl_pix1_pack; out must not alias in.
 * Fail before lending on missing identity or launch inputs. Packing checks the
 * wire contract; it does not verify authority. Keep the owner, private copies
 * and view pins alive and unchanged through retirement, including failures.
 */
static inline const char *rl_pix1_inputs_source(const rl_pix1_inputs *in, uint64_t ticket, rl_pix1_source *out)
{
    if (!in || !out || !ticket || ticket != in->ticket)
        return "PIX1 input ticket";
    const rl_pix1_source *s = &in->source;
    if (s->ranges || s->pairs || s->range_count > RL_PIX1_ROWS || s->pair_count > RL_PIX1_SLOTS)
        return "PIX1 input storage";
    if (in->required & ~s->written)
        return "PIX1 unwritten input";
    for (uint32_t i = 0; i < s->range_count; i++)
        if (!in->ranges[i].version || !in->ranges[i].copy)
            return "PIX1 unversioned copy";
    for (uint32_t i = 0; i < s->pair_count; i++)
        if (!in->pairs[i].version || !in->pairs[i].view)
            return "PIX1 unversioned view";
    *out = *s;
    out->ranges = in->ranges;
    out->pairs = in->pairs;
    return NULL;
}

#endif
