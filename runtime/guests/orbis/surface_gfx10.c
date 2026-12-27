/** @file surface_gfx10.c
 * @brief AMD addrlib GFX10 Navi1x 16 pipes, 256-byte interleave.
 * gfx10SwizzlePattern.h, R_X 1xaa PATINFO[22..24], Z_X [20..22].
 * See LICENSE-addrlib for provenance and permission.
 */
#include "surface_gfx10.h"

static uint32_t bit(uint32_t value, unsigned input, unsigned output)
{
    return ((value >> input) & 1) << output;
}

bool rl_orbis_gfx10_offset(uint32_t mode, uint32_t bytes, uint32_t pitch, uint32_t x, uint32_t y,
                            uint32_t pipe_bank_xor, uint64_t *offset)
{
    if (!offset || x >= pitch || (pipe_bank_xor & ~0xCFu) ||
        !((mode == RL_ORBIS_64KB_R_X && (bytes == 4 || bytes == 8 || bytes == 16)) ||
          (mode == RL_ORBIS_64KB_Z_X && (bytes == 1 || bytes == 2 || bytes == 4))))
        return false;
    uint32_t height = bytes == 1 ? 256 : bytes >= 8 ? 64 : 128, width = 65536 / height / bytes;
    if (pitch % width)
        return false;
    uint64_t tile = (uint64_t)(y / height) * (pitch / width) + x / width;
    if (tile > (UINT64_MAX >> 16))
        return false;
    uint32_t low = (x & 3) << 2 | (y & 7) << 4 | bit(x, 2, 7);
    if (mode == RL_ORBIS_64KB_Z_X) {
        low = bit(x, 0, 2) | bit(y, 0, 3) | bit(x, 1, 4) | bit(y, 1, 5) | bit(x, 2, 6) | bit(y, 2, 7);
        if (bytes == 2)
            low = (low >> 1) | bit(x, 3, 7);
    }
    uint32_t pipes = bit(x ^ y, 3, 8) | bit(x ^ y, 4, 9) | bit(y ^ (x >> 1), 5, 10) | bit(x ^ (y >> 1), 5, 11);
    uint32_t high = bytes == 2 ? bit(y, 4, 12) | bit(x, 6, 13) | bit(y, 6, 14) | bit(x, 7, 15)
                               : bit(y, 3, 12) | bit(x, 4, 13) | bit(y, 6, 14) | bit(x, 6, 15);
    if (bytes == 1) {
        low = (low >> 2) | bit(x, 3, 6) | bit(y, 4, 7);
        high = bit(y, 6, 12) | bit(x, 6, 13) | bit(y, 7, 14) | bit(x, 7, 15);
    } else if (bytes == 8) {
        low = bit(x, 0, 3) | bit(y, 0, 4) | bit(x, 1, 5) | bit(x, 2, 6) | bit(y, 1, 7);
        high = bit(y, 2, 12) | bit(x, 3, 13) | bit(y, 4, 14) | bit(x, 6, 15);
    } else if (bytes == 16) {
        low = bit(x, 0, 4) | bit(y, 0, 5) | bit(x, 1, 6) | bit(y, 1, 7);
        high = bit(y, 2, 12) | bit(x, 2, 13) | bit(y, 3, 14) | bit(x, 4, 15);
    }
    *offset = (tile << 16) | ((high | pipes | low) ^ (pipe_bank_xor << 8));
    return true;
}
