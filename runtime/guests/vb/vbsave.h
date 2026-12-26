/**
 * @file vbsave.h
 * @brief The Virtual Boy save file: the cartridge's battery-backed RAM at
 * 0x06000000 as VB_SRAM_SIZE bytes, nothing else.
 *
 * The cartridge header has no field for the RAM's size, so every cartridge
 * gets 64 KiB (VB_SRAM_SIZE), mirrored through its 16 MiB window like the ROM
 * (Planet Virtual Boy's Sacred Tech Scroll: game pak RAM sizes are powers of
 * two and repeat through the range). 64 KiB is the size of the save file
 * Mednafen writes for a Virtual Boy cartridge, so a save moves between the
 * two, and the commercial cartridges' 8 KiB fit in it. A file is written only
 * when the game changed the RAM since the last load or write, and never for
 * RAM that is all zero and had no file behind it, so a cartridge without RAM
 * leaves no file.
 */
#ifndef RELIFT_VB_SAVE_H
#define RELIFT_VB_SAVE_H

#include "vb.h"

/**
 * @brief Reads the save at path into the cartridge RAM of h. Returns 0, 1 when
 * the file does not exist, or -1 with the RAM unchanged when it is not
 * VB_SRAM_SIZE bytes or cannot be read.
 */
RL_RUNTIME_API int rl_vb_save_load(rl_vb *h, const char *path);
/**
 * @brief Writes the cartridge RAM of h to path atomically when the game wrote
 * it since the last load or write. Returns 0, 1 when there was nothing to
 * write, or -1.
 */
RL_RUNTIME_API int rl_vb_save_store(rl_vb *h, const char *path);

#endif
