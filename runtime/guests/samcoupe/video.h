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
/** CLUT index of the border colour (port 254 bits 0-2 and 5). */
uint8_t rl_sam_border_index(const rl_sam *m);
/** CLUT indices of screen line y (0-191) at 512 across (modes 1, 2 and 4
 * doubled); 0xFF where the screen is off. */
void rl_sam_screen_line(const rl_sam *m, unsigned y, uint8_t idx[512]);

#endif
