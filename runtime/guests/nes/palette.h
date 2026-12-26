/**
 * @file palette.h
 * @brief Colours of the picture unit's 9-bit pixels (ppu.h): the 6-bit
 * palette entry with the three emphasis bits above it, as RGB888.
 *
 * One table serves the 2C02, 2C07 and Dendy: ares decodes all three with the
 * same function.
 */
#ifndef RELIFT_NES_PALETTE_H
#define RELIFT_NES_PALETTE_H

#include <stddef.h>
#include <stdint.h>

/** @brief The colour of a 9-bit pixel as 0x00RRGGBB. */
uint32_t rl_nes_palette_rgb(unsigned pixel);
/** @brief Converts count pixels of a frame (ppu.h) to 0x00RRGGBB. */
void rl_nes_palette_fill(uint32_t *out, const uint16_t *pixels, size_t count);

#endif
