/**
 * @file ticalc_keypad.c
 * @brief The keypad matrix; see ticalc_keypad.h.
 */
#include "ticalc_keypad.h"

void ticalc_keypad_init(ticalc_keypad *k)
{
    *k = (ticalc_keypad){0};
}

void ticalc_keypad_set(ticalc_keypad *k, uint8_t code, bool pressed)
{
    unsigned group = code >> 4;
    if (group >= 7)
        return;
    uint8_t bit = (uint8_t)(1u << (code & 7));
    if (pressed)
        k->down[group] |= bit;
    else
        k->down[group] &= (uint8_t)~bit;
}

/// coverage: ticalc/ports 0x01
uint8_t ticalc_keypad_read(const ticalc_keypad *k)
{
    uint8_t connected = k->selected;
    uint8_t low = 0;
    bool grew = true;
    while (grew) {
        grew = false;
        low = 0;
        for (int g = 0; g < 7; g++)
            if (connected & (1u << g))
                low |= k->down[g];
        for (int g = 0; g < 7; g++)
            if (!(connected & (1u << g)) && (k->down[g] & low)) {
                connected |= (uint8_t)(1u << g);
                grew = true;
            }
    }
    return (uint8_t)~low;
}

void ticalc_keypad_write(ticalc_keypad *k, uint8_t value)
{
    if (value == 0xFF)
        k->selected = 0;
    else
        k->selected |= (uint8_t)(~value & 0x7F);
}
