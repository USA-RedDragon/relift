/**
 * @file video.h
 * @brief TRS-80 video: 64x16 and 32x16 text in 6x12 cells on the Model I
 * (384x192), 64x16 and 32x16 in 8x12 cells on the III and 4 (512x192),
 * 80x24 and 40x24 in 8x10 cells on the 4 (640x240), 2x3 block graphics
 * for codes 80-BF, Model 4 inverse video and the III/4 alternate set.
 * Glyphs come from the user's character generator (Model I: 8 bytes per
 * code, 6 dots in bits 5-0, descenders of , ; g j p q y lowered two rows;
 * III/4: 8 bytes per code, 8 dots) or relift's own font.
 */
#ifndef RELIFT_TRS80_VIDEO_H
#define RELIFT_TRS80_VIDEO_H

#include <stdint.h>

#define RL_TRS80_FONT_ROWS 9

/** relift's own glyphs for codes 20-7F (font.c). */
extern const uint8_t rl_trs80_font[96][RL_TRS80_FONT_ROWS];

#endif
