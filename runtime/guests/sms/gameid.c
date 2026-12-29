/**
 * @file gameid.c
 * @brief The game's id for its settings file, from the cartridge header.
 */
#include "sms.h"

#include <stdio.h>
#include <string.h>

uint64_t sms_rom_hash(const uint8_t *rom, size_t len)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < len; i++)
        hash = (hash ^ rom[i]) * 0x100000001b3ull;
    return hash;
}

bool rl_sms_game_id(sms_system system, const uint8_t *rom, size_t len, char *out, size_t size)
{
    if (!rom || len < 0x8000 || memcmp(rom + 0x7ff0, "TMR SEGA", 8))
        return false;
    unsigned hi = rom[0x7ffe] >> 4;
    char code[8];
    int n = hi ? snprintf(code, sizeof code, "%u%02x%02x", hi, rom[0x7ffd], rom[0x7ffc])
               : snprintf(code, sizeof code, "%02x%02x", rom[0x7ffd], rom[0x7ffc]);
    int m = n > 0 ? snprintf(out, size, "%s-%s", system == SMS_SYSTEM_GG ? "gg" : "sms", code) : -1;
    return m > 0 && (size_t)m < size;
}

bool sms_legacy_gg_id(const uint8_t *rom, size_t len, char *out, size_t size)
{
    if (!rom || len < 0x8000)
        return false;
    /* Do not assume an SMS image forced into GG mode is a GG cartridge. */
    unsigned region = rom[0x7fff] >> 4;
    return region >= 5 && region <= 7 && rl_sms_game_id(SMS_SYSTEM_MS, rom, len, out, size);
}
