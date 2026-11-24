/**
 * @file test_gameid.c
 * @brief The game's id for its settings file comes from the cartridge header, not the file name.
 */
#include "runner.h"
#include "n64.h"

#include <string.h>

TEST(n64_game_id_comes_from_the_cartridge_header)
{
    static uint8_t rom[0x40];
    memset(rom, 0, sizeof rom);
    char id[64];
    rom[0] = 0x80;
    rom[1] = 0x37;
    CHECK(!rl_n64_game_id(rom, sizeof rom, id, sizeof id));
    memcpy(rom + 0x3c, "ZQE", 3);
    CHECK(rl_n64_game_id(rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "n64-ZQE"));
    /* the same header byte-swapped (v64) */
    rom[0] = 0x37;
    rom[1] = 0x80;
    rom[0x3c] = 'Q';
    rom[0x3d] = 'Z';
    rom[0x3f] = 'E';
    CHECK(rl_n64_game_id(rom, sizeof rom, id, sizeof id));
    CHECK(!strcmp(id, "n64-ZQE"));
    rom[0] = 0x40;
    CHECK(!rl_n64_game_id(rom, sizeof rom, id, sizeof id));
}
