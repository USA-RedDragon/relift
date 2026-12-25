/**
 * @file vidula.h
 * @brief The BBC Micro's video ULA: the control register (SHEILA &20), the
 * palette register (&21) and the serialiser that turns the screen bytes the
 * 6845 addresses into 3-bit colours (bit 0 red, bit 1 green, bit 2 blue), one
 * scanline at a time. Mode 7 goes through the SAA5050.
 *
 * Control register: bit 0 flash colour select, bit 1 teletext, bits 2-3
 * characters per line (with bit 4 they pick pixels per byte), bit 4 the 6845
 * clock (1 for 2 MHz), bits 5-7 the cursor width. A palette write holds the
 * logical colour in bits 4-7 and the physical colour in bits 0-3 (bit 3 the
 * flash bit); colours are stored inverted, so the stored value is XORed with 7
 * unless the flash select is set and the bit-3 colour is flashing.
 *
 * Screen addressing follows the BBC's wiring (vidula_screen_addr): the 6845's
 * MA and RA, the system VIA's IC32 bits 4 and 5 (the screen size) and MA13
 * (teletext) make the RAM address, with hardware scrolling by the adder that
 * wraps the screen at its size.
 *
 * Ported from MAME src/mame/acorn/bbc_v.cpp (BSD-3-Clause, see the NOTICE of
 * this directory), without the Video NuLA extensions.
 */
#ifndef RELIFT_BBC_VIDULA_H
#define RELIFT_BBC_VIDULA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "saa5050.h"

/** @brief Colours a 640-pixel line can hold. */
#define VIDULA_MAX_PIXELS 640

/** @brief The ULA. */
typedef struct vidula {
    uint8_t control;
    uint8_t palette[16];
    uint8_t lookup[16];
    uint8_t cursor_size;
    uint8_t pixels_per_byte;
    uint8_t pixel_width;
    saa5050 teletext;
} vidula;

/** @brief Power on: control 0, every palette entry 0, teletext reset. */
void vidula_reset(vidula *u);
/** @brief Writes the control register. */
void vidula_write_control(vidula *u, uint8_t data);
/** @brief Writes the palette register. */
void vidula_write_palette(vidula *u, uint8_t data);
/** @brief CPU cycles per 6845 character for the current control register: 1 at 2 MHz, 2 at 1 MHz (teletext always 2 MHz). */
unsigned vidula_char_div(const vidula *u);
/** @brief Pixels one 6845 character covers on the 640-wide output. */
unsigned vidula_char_pixels(const vidula *u);
/** @brief Whether teletext is selected. */
bool vidula_teletext(const vidula *u);
/**
 * @brief The RAM address the video circuits read for 6845 address ma and
 * raster ra. c0 and c1 are IC32 bits 4 and 5; ram_16k masks the result to 16 KiB.
 */
uint16_t vidula_screen_addr(uint16_t ma, uint8_t ra, bool c0, bool c1, bool ram_16k);
/**
 * @brief Draws one scanline of a bitmap mode: chars characters from ma and ra,
 * the cursor (cursor_x, or -1) inverting its width in characters, DE low giving
 * black. out holds chars * pixels per byte * pixel width colours; returns the count.
 */
unsigned vidula_draw_line(const vidula *u, const uint8_t *ram, uint16_t ma, uint8_t ra, unsigned chars, int cursor_x, bool de, bool c0, bool c1, bool ram_16k, uint8_t *out);
/**
 * @brief Draws one scanline of teletext: lose is called once (twice when
 * interlace is off, so a 312-line frame steps the 20-line row by two), then
 * each character's 12 pixels, the cursor character inverted.
 */
unsigned vidula_draw_teletext(vidula *u, const uint8_t *ram, uint16_t ma, uint8_t ra, unsigned chars, int cursor_x, bool de, bool c0, bool c1, bool ram_16k, bool interlaced, uint8_t *out);
/** @brief VSYNC rose: DEW to the teletext generator. */
void vidula_vsync(vidula *u);

#endif
