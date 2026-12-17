/**
 * @file gameid_test.c
 * @brief The game's id for its settings file comes from the cartridge header, not the file name.
 */
#include "runner.h"
#include "sms.h"

#include <string.h>

TEST(sms_game_id_comes_from_the_cartridge_header)
{
    static uint8_t rom[0x8000];
    memset(rom, 0, sizeof rom);
    char id[64];
    CHECK(!rl_sms_game_id(SMS_SYSTEM_MS, rom, sizeof rom, id, sizeof id));
    memcpy(rom + 0x7ff0, "TMR SEGA", 8);
    rom[0x7ffc] = 0x45;
    rom[0x7ffd] = 0x23;
    rom[0x7ffe] = 0x4c;
    CHECK(rl_sms_game_id(SMS_SYSTEM_MS, rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "sms-42345"));
    CHECK(rl_sms_game_id(SMS_SYSTEM_GG, rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "gg-42345"));
    rom[0x7fff] = 0x4c;
    CHECK(!sms_legacy_gg_id(rom, sizeof rom, id, sizeof id));
    rom[0x7fff] = 0x6c;
    CHECK(sms_legacy_gg_id(rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "sms-42345"));
}
