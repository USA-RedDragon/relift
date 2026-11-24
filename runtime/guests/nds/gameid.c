/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "nds.h"

#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

bool rl_nds_game_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    return rom && len >= 0x10 && rl_settings_make_game_id(out, size, "nds-", rom + 0x0c, 4);
}
