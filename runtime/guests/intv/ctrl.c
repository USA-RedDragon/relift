/**
 * @file ctrl.c
 * @brief The hand controller's port byte, from the public tables (see ctrl.h).
 */
#include "ctrl.h"

static const uint8_t disc_lines[16] = {0x04, 0x14, 0x16, 0x06, 0x02, 0x12, 0x13, 0x03,
                                       0x01, 0x11, 0x19, 0x09, 0x08, 0x18, 0x1C, 0x0C};

static const uint8_t key_lines[12] = {0x81, 0x41, 0x21, 0x82, 0x42, 0x22, 0x84, 0x44, 0x24, 0x88, 0x48, 0x28};

static const uint8_t button_lines[3] = {0xA0, 0x60, 0xC0};

uint8_t intv_hand_pins(const intv_hand *h)
{
    uint8_t low = 0;
    if (h->disc >= 0 && h->disc < 16)
        low |= disc_lines[h->disc];
    for (unsigned k = 0; k < 12u; k++)
        if (h->keys >> k & 1u)
            low |= key_lines[k];
    for (unsigned b = 0; b < 3u; b++)
        if (h->buttons >> b & 1u)
            low |= button_lines[b];
    return (uint8_t)~low;
}
