/**
 * @file saa5050.h
 * @brief The SAA5050 teletext character generator of the BBC Micro's mode 7,
 * ported from MAME's saa5050 device: each 7-bit code of a row becomes 12
 * pixels of 3-bit colour (bit 0 red, bit 1 green, bit 2 blue).
 *
 * The chip's pins become calls. saa5050_dew is DEW (vertical sync: start of a
 * frame; also steps the flash counter), saa5050_lose is LOSE (a new scanline:
 * the 20-line character row counter steps and the row's attribute state is
 * cleared to white on black, alphanumeric, contiguous, steady, normal
 * height), saa5050_char is one character clock: it takes the 7-bit code and
 * returns the 12 pixels. saa5050_tlc is TLC, false on the bottom row of a
 * double height pair, where the video address must repeat the row above.
 *
 * Control codes: alphanumeric colours 1-7 and graphics colours 17-23 (set
 * after), flash 8 and steady 9, normal 12 and double height 13, conceal 24,
 * contiguous 25 and separated 26 graphics, black 28 and new 29 background,
 * hold 30 and release 31 graphics. Character rounding smooths diagonal
 * joins; double height shows the top or bottom half stretched over a row.
 *
 * Glyphs: relift's own 5-pixel-wide table (saa5050_font.h, rows 1 to 7 of a
 * 10-row cell, drawn from the datasheet's character matrix), or a
 * user-supplied character ROM image of SAA5050_ROM_SIZE bytes passed to
 * saa5050_set_rom: 10 rows per code, codes 0 to 127, bit 4 the leftmost
 * pixel. The chip's own ROM is never shipped.
 */
#ifndef RELIFT_BBC_SAA5050_H
#define RELIFT_BBC_SAA5050_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Pixels one character makes. */
#define SAA5050_PIXELS 12
/** @brief Rows in a glyph cell of the character ROM. */
#define SAA5050_ROM_ROWS 10
/** @brief Size of a character ROM image: 128 codes of 10 rows. */
#define SAA5050_ROM_SIZE (128 * SAA5050_ROM_ROWS)

/** @brief The generator. */
typedef struct saa5050 {
    uint8_t rom[SAA5050_ROM_SIZE];
    uint16_t rounded[128 * 20];
    uint16_t char_data;
    uint8_t fg, bg, prev_col;
    uint8_t held_char, ra, frame_count;
    uint8_t curr_chartype, next_chartype, held_chartype;
    bool graphics, separated, flash, dbl_height, dbl_height_bottom_row, dbl_height_prev_row, hold_char;
} saa5050;

/** @brief Power on with the built-in glyph table. */
void saa5050_reset(saa5050 *t);
/** @brief Uses a character ROM image of SAA5050_ROM_SIZE bytes (copied), or the built-in table for NULL. */
void saa5050_set_rom(saa5050 *t, const uint8_t *rom);
/** @brief DEW: a frame starts. */
void saa5050_dew(saa5050 *t);
/** @brief LOSE: a scanline starts. */
void saa5050_lose(saa5050 *t);
/** @brief TLC: true except on the bottom row of a double height pair. */
bool saa5050_tlc(const saa5050 *t);
/** @brief One character clock: the 12 pixels of code (bit 7 is ignored). */
void saa5050_char(saa5050 *t, uint8_t code, uint8_t out[SAA5050_PIXELS]);

#endif
