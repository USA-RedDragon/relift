/**
 * @file sysfont.h
 * @brief The system font of VECT_SYSFONTSET: 256 glyphs of 8 rows, one byte
 * per row with the leftmost pixel in bit 7. Only ASCII 0x20 to 0x7E have
 * shapes; the others are blank.
 */
#ifndef RELIFT_NGP_SYSFONT_H
#define RELIFT_NGP_SYSFONT_H

#include <stdint.h>

extern const uint8_t rl_ngp_sysfont[256][8];

#endif
