/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "gameid.h"

#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

bool rl_gb_game_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    if (!rom || len < 0x150)
        return false;
    size_t tl = 0;
    while (tl < 16 && rom[0x134 + tl])
        tl++;
    char id[48];
    if (!rl_settings_make_game_id(id, sizeof id, "gb-", rom + 0x134, tl))
        return false;
    int n = snprintf(out, size, "%s-%02x%02x", id, rom[0x14e], rom[0x14f]);
    return n > 0 && (size_t)n < size;
}
