/** @file cards.c
 * @brief File backing for the two PS1 memory card slots.
 */
#include "cards.h"
#include "core.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define CARD_PATH_MAX 4096u

typedef struct card_slot {
    char path[CARD_PATH_MAX];
    uint64_t saved_writes;
    uint8_t image[RL_PS1_CARD_SIZE];
} card_slot;

struct rl_ps1_cards {
    rl_ps1 *m;
    card_slot slot[2];
};

static bool load(card_slot *card, const char *path)
{
    rl_ps1_card_format(card->image);
    if (!path)
        return true;
    size_t n = strlen(path);
    if (!n || n >= sizeof card->path)
        return false;
    memcpy(card->path, path, n + 1);
    FILE *f = fopen(path, "rb");
    if (!f)
        return errno == ENOENT;
    bool ok = fread(card->image, 1, sizeof card->image, f) == sizeof card->image &&
              fgetc(f) == EOF && feof(f) && !ferror(f);
    return fclose(f) == 0 && ok;
}

rl_ps1_cards *rl_ps1_cards_open(rl_ps1 *m, const char *slot1, const char *slot2)
{
    rl_ps1_cards *cards = calloc(1, sizeof *cards);
    if (!cards)
        return NULL;
    if (!load(&cards->slot[0], slot1) || !load(&cards->slot[1], slot2)) {
        free(cards);
        return NULL;
    }
    cards->m = m;
    for (unsigned i = 0; i < 2; i++)
        rl_ps1_set_card(m, i, cards->slot[i].image);
    return cards;
}

bool rl_ps1_cards_flush(rl_ps1_cards *cards)
{
    bool ok = true;
    for (unsigned i = 0; i < 2; i++) {
        card_slot *card = &cards->slot[i];
        uint64_t writes = rl_ps1_card_writes(cards->m, i);
        if (!card->path[0] || writes == card->saved_writes)
            continue;
        char temp[CARD_PATH_MAX + 40];
        FILE *f = rl_file_save_begin(card->path, temp, sizeof temp);
        if (!f || !rl_file_save_end(f, temp, card->path, fwrite(card->image, 1, sizeof card->image, f) == sizeof card->image)) {
            rl_log(RL_LOG_WARN, "ps1", "could not save memory card %s", card->path);
            ok = false;
            continue;
        }
        card->saved_writes = writes;
    }
    return ok;
}

void rl_ps1_cards_close(rl_ps1_cards *cards)
{
    if (!cards)
        return;
    for (unsigned i = 0; i < 2; i++)
        rl_ps1_set_card(cards->m, i, NULL);
    free(cards);
}
