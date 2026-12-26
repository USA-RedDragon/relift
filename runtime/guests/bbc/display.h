/**
 * @file display.h
 * @brief The BBC Micro's picture: the 6845's per-scanline output (ma, ra,
 * characters, cursor) goes through the video ULA serialisers, or the SAA5050
 * in mode 7, into a frame of 3-bit colours expanded to 0xAARRGGBB pixels,
 * handed to the host once per VSYNC.
 *
 * A frame is at most BBC_DISPLAY_WIDTH wide and BBC_DISPLAY_HEIGHT tall. A
 * line is placed by its index among the displayed lines of the frame; in the
 * 6845's interlace sync-and-video mode (R8 bits 0-1 = 3) the two fields are
 * woven: field f puts its line n at row 2n+f, so the frame is twice as tall.
 * In every other mode each field draws rows 0 to n. Rows no line wrote are
 * black. The frame's width is the widest line drawn.
 */
#ifndef RELIFT_BBC_DISPLAY_H
#define RELIFT_BBC_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "crtc6845.h"
#include "vidula.h"

/** @brief Widest frame in pixels. */
#define BBC_DISPLAY_WIDTH 640
/** @brief Tallest frame in rows (two interlaced fields of 312 lines, rounded). */
#define BBC_DISPLAY_HEIGHT 640

/** @brief Called when a frame is complete: width x height pixels, a row every stride pixels. */
typedef void (*bbc_display_frame_fn)(void *ctx, const uint32_t *pixels, unsigned width, unsigned height, unsigned stride);

/** @brief The frame being drawn and its hook. */
typedef struct bbc_display {
    uint32_t pixels[BBC_DISPLAY_WIDTH * BBC_DISPLAY_HEIGHT];
    unsigned line;
    unsigned rows;
    unsigned width;
    bool weave;
    unsigned last_field;
    unsigned frames;
    bbc_display_frame_fn on_frame;
    void *ctx;
} bbc_display;

/** @brief Empties the frame; the hook stays. */
void bbc_display_reset(bbc_display *d);
/** @brief The 0xAARRGGBB of a 3-bit colour (bit 0 red, bit 1 green, bit 2 blue). */
uint32_t bbc_display_rgb(uint8_t colour);
/**
 * @brief One scanline from the 6845. ram is the screen memory the ULA reads
 * (main RAM, or the shadow RAM moved so that $3000 is its first byte),
 * ula the video ULA, c0 and c1 IC32 bits 4 and 5, ram_16k a 16 KiB machine.
 * mode is the 6845's R8; field its current field.
 */
void bbc_display_line(bbc_display *d, vidula *ula, const uint8_t *ram, const bbc_crtc_line *line, uint8_t mode,
                      unsigned field, bool c0, bool c1, bool ram_16k);
/** @brief VSYNC rose: the frame is complete and goes to the hook. */
void bbc_display_vsync(bbc_display *d);

#endif
