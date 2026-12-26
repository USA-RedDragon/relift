/** @file surface_gfx10.h
 * @brief Single-sample base level, slice zero. Pitch and coordinates in
 * elements. External pipe/bank XOR in 256-byte units, not bytes.
 */
#ifndef RELIFT_ORBIS_SURFACE_GFX10_H
#define RELIFT_ORBIS_SURFACE_GFX10_H

#include <stdbool.h>
#include <stdint.h>

enum { RL_ORBIS_64KB_Z_X = 24, RL_ORBIS_64KB_R_X = 27 };

bool rl_orbis_gfx10_offset(uint32_t mode, uint32_t bytes, uint32_t pitch, uint32_t x, uint32_t y,
                            uint32_t pipe_bank_xor, uint64_t *offset);

#endif
