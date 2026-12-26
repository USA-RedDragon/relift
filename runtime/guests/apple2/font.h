/**
 * @file font.h
 * @brief Relift's own 5 x 7 glyphs for the Apple II video: ASCII $20-$7F and
 * 32 MouseText shapes, drawn for this project (not a copy of any character
 * generator ROM).
 */
#ifndef RELIFT_A2_FONT_H
#define RELIFT_A2_FONT_H

#include <stdint.h>

/** @brief ASCII $20-$7F: 8 rows a glyph, 5 bits a row, bit 4 the leftmost column. */
extern const uint8_t a2_font[96][8];
/** @brief The 32 MouseText shapes in the same layout. */
extern const uint8_t a2_mousetext[32][8];

#endif
