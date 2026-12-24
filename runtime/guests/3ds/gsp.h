/**
 * @file gsp.h
 * @brief The GPU's memory-side engines, the GSP module and the LCDs as an
 * application sees them (3dbrew: GSP Services, GSP Shared Memory, GPU/External
 * Registers, LCD Registers; libctru gspgpu.c, gx.c, gfx.c): pixel formats,
 * 8x8 tiling, memory fill, display transfer and texture copy over host
 * buffers (gsp_engines.c); the gsp::Gpu service with its shared memory,
 * interrupt relay queues, GX command queue and register file (srv_gsp.c);
 * the gsp::Lcd service and the two screens' presentation (lcd.c).
 *
 * Pixel formats are stored little-endian as the GPU reads them: RGBA8 is the
 * word R << 24 | G << 16 | B << 8 | A (bytes A, B, G, R), RGB8 the bytes B, G,
 * R, RGB565, RGB5A1 and RGBA4 halfwords with red in the top bits. A narrow
 * channel widens by repeating its top bits; a wide one narrows by dropping
 * its low bits. 3dbrew documents neither rounding, so a frame that relies on
 * the hardware's exact choice may differ in the lowest bit.
 */
#ifndef RELIFT_3DS_GSP_H
#define RELIFT_3DS_GSP_H

#include "ctr.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @name Pixel formats (GX_TRANSFER_FORMAT, GSPGPU_FramebufferFormat). */
/** @{ */
enum { CTR_PX_RGBA8 = 0, CTR_PX_RGB8 = 1, CTR_PX_RGB565 = 2, CTR_PX_RGB5A1 = 3, CTR_PX_RGBA4 = 4 };
/** @} */

/** @brief Bytes per pixel of format fmt (formats 5 to 7 read as RGBA4's 2, as the hardware's 3-bit field allows). */
uint32_t ctr_px_bytes(uint32_t fmt);
/** @brief The pixel at p of format fmt as R, G, B, A. */
void ctr_px_decode(uint32_t fmt, const uint8_t *p, uint8_t rgba[4]);
/** @brief Stores R, G, B, A at p in format fmt. */
void ctr_px_encode(uint32_t fmt, const uint8_t rgba[4], uint8_t *p);

/** @brief The index of pixel (x, y) of a width-wide 8x8-tiled image: tiles row by row, Morton order inside one. */
uint32_t ctr_tile_index(uint32_t x, uint32_t y, uint32_t width);

/** @name Display transfer flags (GPU/External Registers 0x1EF00C10, libctru GX_TRANSFER_*). */
/** @{ */
enum {
    CTR_XF_FLIP_V = 1u << 0,
    CTR_XF_OUT_TILED = 1u << 1,
    CTR_XF_RAW_COPY = 1u << 3,
    CTR_XF_TILED_TILED = 1u << 5,
};
/** @} */
/** @brief The scaling field (flags bits 24 and 25). */
enum { CTR_XF_SCALE_NO = 0, CTR_XF_SCALE_X = 1, CTR_XF_SCALE_XY = 2 };

/** @brief A display transfer: input and output sizes in pixels and the flags word. */
typedef struct ctr_xfer {
    uint32_t in_w, in_h, out_w, out_h, flags;
} ctr_xfer;

/**
 * @brief A display transfer from in to out: reads in_w by in_h pixels of the input format (8x8 tiled, or linear with
 * CTR_XF_OUT_TILED), averages each 2x1 or 2x2 block when scaling, converts to the output format and writes out_w by
 * out_h pixels (linear, or tiled with CTR_XF_OUT_TILED; tiled both sides with CTR_XF_TILED_TILED), rows flipped with
 * CTR_XF_FLIP_V. Output pixels with no input pixel are left as they are. False when a buffer is too small for the
 * sizes (nothing is written then).
 */
bool ctr_display_transfer(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, const ctr_xfer *x);

/**
 * @brief A texture copy (display transfer with CTR_XF_RAW_COPY): size bytes from in to out, each side read in lines
 * of line & 0xFFFF 16-byte units with line >> 16 16-byte units skipped after each (a width of 0 copies with no gaps).
 * False when a side runs past its buffer.
 */
bool ctr_texture_copy(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size, uint32_t size, uint32_t in_line,
                      uint32_t out_line);

/** @brief A memory fill of size bytes at p with value: width 0 writes halfwords, 1 three bytes, 2 words. */
void ctr_memory_fill(uint8_t *p, uint32_t size, uint32_t value, uint32_t width);

/**
 * @brief A screen's framebuffer as the viewer sees it: the LCD scans the stored image column by column (its rows are
 * the screen's columns, each from the bottom up), so pixel (x, y) of a w by h screen is at x * stride + (h - 1 - y) *
 * bpp. Writes w by h RGB888 rows to rgb.
 */
void ctr_fb_to_rgb(uint32_t fmt, const uint8_t *fb, uint32_t stride, uint32_t w, uint32_t h, uint8_t *rgb);

#endif
