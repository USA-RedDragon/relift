/**
 * @file ngpsave.h
 * @brief The Neo Geo Pocket save file: the flash blocks the game programmed,
 * erased or protected, each with its chip and block number, behind a header
 * that names the cartridge's flash size. Blocks the game never touched are
 * not in the file, so the file stays small and a cartridge image that is
 * replaced by a fixed build keeps its code.
 */
#ifndef RELIFT_NGP_SAVE_H
#define RELIFT_NGP_SAVE_H

#include <stddef.h>
#include <stdint.h>

#include "ngprun.h"

/** @brief The bytes of the file's header: the magic, then the flash size of both chips as two 32-bit little-endian numbers. */
#define RL_NGP_SAVE_HEADER 16u

/** @brief The size of the file for the modified blocks of h, or 0 when none is modified. */
size_t rl_ngp_save_size(const rl_ngp *h);
/** @brief Writes the file for the modified blocks of h into out (rl_ngp_save_size bytes). Returns the bytes written. */
size_t rl_ngp_save_encode(const rl_ngp *h, uint8_t *out, size_t cap);
/**
 * @brief Puts the blocks of a file into the flash of h and keeps them in the set of modified blocks, so the next file
 * holds them too. Returns 0, or -1 with the flash unchanged when the file is not this cartridge's.
 */
int rl_ngp_save_apply(rl_ngp *h, const uint8_t *data, size_t len);
/** @brief Reads path and applies it. Returns 0, 1 when the file does not exist, or -1 when it is unusable. */
int rl_ngp_save_load(rl_ngp *h, const char *path);
/** @brief Writes the file for h to path atomically when the modified blocks changed since the last call. Returns 0, 1 when nothing changed, or -1. */
int rl_ngp_save_store(rl_ngp *h, const char *path);

#endif
