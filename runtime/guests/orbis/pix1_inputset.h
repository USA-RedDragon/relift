/** @file pix1_inputset.h
 * @brief Authored scalar demands only, in one-based instruction site order. */
#ifndef RL_ORBIS_PIX1_INPUTSET_H
#define RL_ORBIS_PIX1_INPUTSET_H
#ifdef RL_ORBIS_TEST_PIX1_INPUTSET

#include "pix1_inputs.h"
#include "ps_draw_owner.h"

enum { RL_PIX1_PAIR = 1, RL_PIX1_BUFFER };

/** @brief parent zero selects the original user words. Otherwise select a
 * zero-based word in the exact private result of a preceding site. */
typedef struct {
    uint32_t site, kind, parent, word, offset, bytes;
} rl_pix1_read;

typedef struct {
    uint64_t ticket;
    bool authored, isolated, repeat, no_reads;
    uint32_t users, user[32], written, required, max_storage_bytes;
    const rl_ps_draw_range *known;
    unsigned known_count, count;
    rl_pix1_read hints[RL_PIX1_ROWS];
    void (*after_copy)(unsigned count);
} rl_pix1_program;

typedef struct rl_pix1_set rl_pix1_set;

/** @brief Private immutable fixture with all sites independently authorized.
 * Enter unlocked. No real draws, writer lease, retry or guest publication.
 * On success borrow the projection and site bytes until release. */
const char *rl_pix1_resolve(const rl_pix1_program *program, rl_pix1_set **out);
const rl_pix1_inputs *rl_pix1_projection(const rl_pix1_set *set);
const rl_pix1_range *rl_pix1_at(const rl_pix1_set *set, uint32_t site);
void rl_pix1_release(rl_pix1_set *set);

#endif
#endif
