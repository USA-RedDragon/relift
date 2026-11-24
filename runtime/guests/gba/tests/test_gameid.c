/**
 * @file test_gameid.c
 * @brief The game's id for its settings file comes from the cartridge header, not the file name.
 */
#include "runner.h"
#include "gba.h"

#include <string.h>

TEST(gba_game_id_comes_from_the_cartridge_header)
{
    static uint8_t rom[0xc0];
    memset(rom, 0, sizeof rom);
    char id[64];
    CHECK(!rl_gba_game_id(rom, sizeof rom, id, sizeof id));
    memcpy(rom + 0xac, "AXYE", 4);
    CHECK(rl_gba_game_id(rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "gba-AXYE"));
}
