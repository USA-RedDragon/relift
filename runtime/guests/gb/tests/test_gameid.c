/**
 * @file test_gameid.c
 * @brief The game's id for its settings file comes from the cartridge header, not the file name.
 */
#include "runner.h"
#include "gameid.h"

#include <string.h>

TEST(gb_game_id_comes_from_the_cartridge_header)
{
    static uint8_t rom[0x150];
    memset(rom, 0, sizeof rom);
    char id[64];
    CHECK(!rl_gb_game_id(rom, sizeof rom, id, sizeof id));
    memcpy(rom + 0x134, "TEST TITLE", 10);
    rom[0x14e] = 0x91;
    rom[0x14f] = 0xe6;
    CHECK(rl_gb_game_id(rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "gb-TEST-TITLE-91e6"));
    CHECK(!rl_gb_game_id(rom, 0x100, id, sizeof id));
}
