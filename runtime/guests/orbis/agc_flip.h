#ifndef RELIFT_ORBIS_AGC_FLIP_H
#define RELIFT_ORBIS_AGC_FLIP_H

#include "pm4.h"

enum { RL_ORBIS_AGC_FLIP_DWORDS = 64, RL_ORBIS_AGC_WAIT_DWORDS = 32 };

#define RL_ORBIS_PRIMARY_LABEL UINT64_C(0xc800040a0)

bool rl_orbis_agc_wait_words(uint64_t index, uint32_t words[16]);
bool rl_orbis_agc_first_wait(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint64_t end);

/** @brief Identifies the first packet of the observed primary PS5 AGC flip. */
bool rl_orbis_agc_flip_starts(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);
/** @brief Validates the flip stream before passing its argument and index to VideoOut.
 * The low byte of the RELEASE_MEM context word is the observed per-process
 * encoder sequence; it does not select the output or buffer. Relift enqueues
 * in observed command order and does not emulate the release-label write.
 */
bool rl_orbis_agc_flip_decode(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint64_t end);
/** @brief Matches a GFX10 WAIT_REG_MEM to the unmodeled primary release labels. */
bool rl_orbis_agc_flip_waits_on_label(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);

#endif
