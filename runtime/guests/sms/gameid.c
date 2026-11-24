/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "sms.h"

#include <stdio.h>
#include <string.h>

bool rl_sms_game_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    if (!rom || len < 0x8000 || memcmp(rom + 0x7ff0, "TMR SEGA", 8))
        return false;
    unsigned hi = rom[0x7ffe] >> 4;
    char code[8];
    int n = hi ? snprintf(code, sizeof code, "%u%02x%02x", hi, rom[0x7ffd], rom[0x7ffc])
               : snprintf(code, sizeof code, "%02x%02x", rom[0x7ffd], rom[0x7ffc]);
    int m = n > 0 ? snprintf(out, size, "sms-%s", code) : -1;
    return m > 0 && (size_t)m < size;
}
