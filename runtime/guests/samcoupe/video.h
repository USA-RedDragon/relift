/**
 * @file video.h
 * @brief SAM Coupe screen decoding shared by the renderer and its tests.
 */
#ifndef RELIFT_SAM_VIDEO_H
#define RELIFT_SAM_VIDEO_H

#include <stdint.h>

#include "sam.h"

/** A byte of the screen at offset from the start of page, wrapping into
 * the following pages the way the ASIC does for modes 3 and 4. */
uint8_t rl_sam_screen_byte(const rl_sam *m, unsigned page, uint32_t offset);
/** LPEN bit 0 over screen cell cx (0-31) of line y: bit 0 of the CLUT
 * address the ASIC's current cell data names, from the cell's first data
 * byte (mode 4 bit 0, mode 3 bits 1 or 3) or, in modes 1 and 2, from its
 * attribute's ink or paper as data bit 6 and the flash phase pick. */
uint8_t rl_sam_cell_bcd1(const rl_sam *m, unsigned y, unsigned cx);
/** CLUT index of the border colour (port 254 bits 0-2 and 5). */
uint8_t rl_sam_border_index(const rl_sam *m);
/** CLUT indices of screen line y (0-191) at 512 across (modes 1, 2 and 4
 * doubled); 0xFF where the screen is off. Mode 3's two-bit pixel p selects
 * CLUT entry (p >> 1) | (p & 1) << 1 with HMPR bits 5 and 6 as bits 2 and
 * 3; mode 1 and 2 cells with attribute bit 7 swap ink and paper for
 * RL_SAM_FLASH_FRAMES frames out of every two RL_SAM_FLASH_FRAMES, counted
 * from reset (the machine's last access time). */
void rl_sam_screen_line(const rl_sam *m, unsigned y, uint8_t idx[512]);

#endif
