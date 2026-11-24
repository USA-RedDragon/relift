/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "gba.h"

#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

bool rl_gba_game_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    return rom && len >= 0xc0 && rl_settings_make_game_id(out, size, "gba-", rom + 0xac, 4);
}
