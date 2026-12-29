/**
 * @file png.h
 * @brief A small PNG writer for debug captures: 8-bit RGB or RGBA with stored (uncompressed) deflate blocks, so it
 * needs no compression library and writes fast; and a small reader (png_read.c) for the pictures a menu theme ships.
 */
#ifndef RELIFT_CORE_PNG_H
#define RELIFT_CORE_PNG_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Writes a w by h picture of 4-byte pixels (RGBA, or BGRA when bgra) whose rows are stride bytes apart to path
 * as an 8-bit RGB PNG; alpha is dropped. False when the file cannot be written.
 */
RL_RUNTIME_API bool rl_png_write_rgb(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride,
                                     bool bgra);

bool rl_png_write_rgb_visible(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool bgra);

/** @brief As above, with optional unitless PNG pixel densities (pixel width/height = density_y/density_x). */
RL_RUNTIME_API bool rl_png_write_rgb_aspect(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride,
                                            bool bgra, uint32_t density_x, uint32_t density_y);

/** @brief Writes packed RGB8 pixels (three bytes each) whose rows are stride bytes apart. */
RL_RUNTIME_API bool rl_png_write_rgb24(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride);

/**
 * @brief Writes a w by h picture of RGBA pixels whose rows are stride bytes apart to path as an 8-bit RGBA PNG, keeping
 * alpha. premultiplied: the colours are multiplied by alpha (as relift's overlays draw them) and are divided back, so
 * the file holds straight alpha as PNG wants. False when the file cannot be written.
 */
RL_RUNTIME_API bool rl_png_write_rgba(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride,
                                      bool premultiplied);

/**
 * @brief Reads the n bytes of a PNG (8-bit greyscale, grey with alpha, RGB, RGBA or palette, not interlaced): its
 * straight RGBA pixels (malloc'd, w * h * 4 bytes) and its size, or NULL for a file it cannot read.
 */
RL_RUNTIME_API uint8_t *rl_png_read_rgba(const uint8_t *data, size_t n, uint32_t *w, uint32_t *h);

#endif