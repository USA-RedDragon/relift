/**
 * @file gameid.h
 * @brief The Game Boy game's id for its settings file (gameid.c).
 */
#ifndef RELIFT_GB_GAMEID_H
#define RELIFT_GB_GAMEID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief The game's id for its settings: the cartridge title (0x134, up to 16 bytes) and the global checksum
 * (0x14E, big-endian), as gb-<TITLE>-<checksum>. False when the header has no title.
 */
bool rl_gb_game_id(const uint8_t *rom, size_t len, char *out, size_t size);

#endif
