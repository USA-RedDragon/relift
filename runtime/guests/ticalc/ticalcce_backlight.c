/**
 * @file ticalcce_backlight.c
 * @brief The TI-84 Plus CE backlight ports; see ticalcce_backlight.h.
 */
#include "ticalcce_backlight.h"

void ticalcce_backlight_init(ticalcce_backlight *b)
{
    *b = (ticalcce_backlight){{0}};
}

/// coverage: ticalc/ce-registers 0xB020
uint8_t ticalcce_backlight_read(const ticalcce_backlight *b, unsigned offset)
{
    offset &= 0xFFF;
    return offset >= 0x20 && offset <= 0x26 ? b->reg[offset - 0x20] : 0;
}

void ticalcce_backlight_write(ticalcce_backlight *b, unsigned offset, uint8_t value)
{
    offset &= 0xFFF;
    if (offset >= 0x20 && offset <= 0x26)
        b->reg[offset - 0x20] = value;
}

uint8_t ticalcce_backlight_brightness(const ticalcce_backlight *b)
{
    return (uint8_t)(255 - b->reg[4]);
}
