/**
 * @file ticalcce_backlight.h
 * @brief The backlight ports of the TI-84 Plus CE (ports B020-B026,
 * memory-mapped at 0xF60020).
 *
 * Facts: WikiTI 84PCE:Ports:B020. B024 is the backlight PWM level: 00 is the
 * full duty cycle, FF the minimum; the boot code sets FF and the OS later
 * sets the user's brightness. B020-B023, B025 and B026 are unknown and
 * latch what is written (relift decision). The PWM runs only while port
 * 0005 bit 6 is set (the asic checks it).
 */
#ifndef RELIFT_TICALCCE_BACKLIGHT_H
#define RELIFT_TICALCCE_BACKLIGHT_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalcce_backlight {
    uint8_t reg[8];
} ticalcce_backlight;

/** @brief Power on: all 0. */
void ticalcce_backlight_init(ticalcce_backlight *b);
/** @brief Byte read of offset 0 to 0xFFF (only 0x20 to 0x26 exist). */
uint8_t ticalcce_backlight_read(const ticalcce_backlight *b, unsigned offset);
/** @brief Byte write. */
void ticalcce_backlight_write(ticalcce_backlight *b, unsigned offset, uint8_t value);
/** @brief Brightness 0 (dark) to 255 (full duty cycle). */
uint8_t ticalcce_backlight_brightness(const ticalcce_backlight *b);

#endif
