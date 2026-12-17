/** @file cards.h
 * @brief The PS1 host's two file-backed SIO card slots.
 */
#ifndef RELIFT_PS1_CARDS_H
#define RELIFT_PS1_CARDS_H

#include "ps1.h"

typedef struct rl_ps1_cards rl_ps1_cards;

/** @brief Inserts two memory cards. A null path creates an in-memory card only.
 * Returns NULL if allocation fails or an existing image cannot be read in full.
 */
rl_ps1_cards *rl_ps1_cards_open(rl_ps1 *m, const char *slot1, const char *slot2);
/** @brief Flushes changed cards by atomic replacement. Failed writes remain pending. */
bool rl_ps1_cards_flush(rl_ps1_cards *cards);
/** @brief Detaches the cards and releases their storage (flush before closing). */
void rl_ps1_cards_close(rl_ps1_cards *cards);

#endif
