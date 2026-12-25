/**
 * @file video.h
 * @brief The Channel F's video RAM: 128 x 64 two-bit pixels written through
 * the CPU's and the console PSU's I/O ports, the per-row palette chosen by
 * the pixels in columns 125 and 126, and the visible 102 x 58 window.
 *
 * Relift's own code from the public hardware notes (Sean Riddle's Channel F
 * pages, the veswiki port and VRAM pages): a pulse on port 0 bit 5 (RAM WRT)
 * writes the colour on port 1 bits 6-7 at the column on port 4 bits 0-6 and
 * the row on port 5 bits 0-5. The port pins carry the complement of the
 * byte the CPU writes, so the colour is (~p1 >> 6) & 3, the column ~p4 &
 * 0x7F and the row ~p5 & 0x3F. Colour 0 is the row's background, 1 blue,
 * 2 red, 3 green; a row whose columns 125 and 126 both hold 0 is black and
 * white (colour 0 black, the others white). Bit 1 of column 125 and of
 * column 126 pick the background: 1 and 1 light green, 1 and 0 light blue,
 * 0 and 1 grey.
 */
#ifndef RELIFT_CHANNELF_VIDEO_H
#define RELIFT_CHANNELF_VIDEO_H

#include <stdint.h>

/** @brief VRAM columns. */
#define CHANNELF_VRAM_W 128u
/** @brief VRAM rows. */
#define CHANNELF_VRAM_H 64u
/** @brief Visible columns. */
#define CHANNELF_SCREEN_W 102u
/** @brief Visible rows. */
#define CHANNELF_SCREEN_H 58u
/** @brief The first visible column. */
#define CHANNELF_SCREEN_X 4u
/** @brief The first visible row. */
#define CHANNELF_SCREEN_Y 4u

/** @brief The eight colours, as 0x00RRGGBB. */
enum channelf_rgb {
    CHANNELF_BLACK = 0x101010u,
    CHANNELF_WHITE = 0xFDFDFDu,
    CHANNELF_RED = 0xFF3153u,
    CHANNELF_GREEN = 0x02CC5Du,
    CHANNELF_BLUE = 0x4B3FF3u,
    CHANNELF_GREY = 0xE0E0E0u,
    CHANNELF_LIGHT_GREEN = 0x91FFA6u,
    CHANNELF_LIGHT_BLUE = 0xCECEFFu
};

/** @brief Everything a save state holds. */
typedef struct channelf_video {
    /** @brief One byte per pixel, the colour in bits 0-1, row major. */
    uint8_t vram[CHANNELF_VRAM_H][CHANNELF_VRAM_W];
} channelf_video;

/** @brief Clears the VRAM. */
void channelf_video_reset(channelf_video *v);
/** @brief The write strobe: stores the colour and position the latches of ports 1, 4 and 5 put on the pins. */
void channelf_video_strobe(channelf_video *v, uint8_t p1, uint8_t p4, uint8_t p5);
/** @brief The palette of row y: 0 black and white, 1 grey, 2 light blue, 3 light green background. */
uint8_t channelf_video_palette(const channelf_video *v, uint8_t y);
/** @brief The RGB colour of VRAM pixel (x, y). */
uint32_t channelf_video_rgb(const channelf_video *v, uint8_t x, uint8_t y);
/** @brief Draws the visible window as 0x00RRGGBB into out, stride pixels per row. */
void channelf_video_render(const channelf_video *v, uint32_t *out, uint32_t stride);

#endif
