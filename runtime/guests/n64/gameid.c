/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "n64.h"

#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

bool rl_n64_game_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    if (!rom || len < 0x40)
        return false;
    uint8_t code[4];
    if (rom[0] == 0x80 && rom[1] == 0x37) {
        memcpy(code, rom + 0x3c, 3);
    } else if (rom[0] == 0x37 && rom[1] == 0x80) {
        code[0] = rom[0x3d];
        code[1] = rom[0x3c];
        code[2] = rom[0x3f];
    } else {
        return false;
    }
    return rl_settings_make_game_id(out, size, "n64-", code, 3);
}
