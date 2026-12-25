/**
 * @file ticalc68_keypad.c
 * @brief The keyboard matrix; see ticalc68_keypad.h.
 */
#include "ticalc68_keypad.h"

#include <string.h>

static const char *const layout89[][8] = {
    {"alpha", "diamond", "shift", "2nd", "right", "down", "left", "up"},
    {"F5", "CLEAR", "^", "/", "*", "-", "+", "ENTER"},
    {"F4", "BckSpc", "T", ",", "9", "6", "3", "(-)"},
    {"F3", "CATLG", "Z", ")", "8", "5", "2", "."},
    {"F2", "MODE", "Y", "(", "7", "4", "1", "0"},
    {"F1", "HOME", "X", "=", "|", "EE", "STO", "APPS"},
    {"", "", "", "", "", "", "", "ESC"},
};

static const char *const layout92[][8] = {
    {"Down", "Right", "Up", "Left", "Hand", "Shift", "Diamond", "2nd"},
    {"3", "2", "1", "F8", "W", "S", "Z", ""},
    {"6", "5", "4", "F3", "E", "D", "X", ""},
    {"9", "8", "7", "F7", "R", "F", "C", "STO"},
    {",", ")", "(", "F2", "T", "G", "V", "Space"},
    {"TAN", "COS", "SIN", "F6", "Y", "H", "B", "/"},
    {"P", "ENTER2", "LN", "F1", "U", "J", "N", "^"},
    {"*", "APPS", "CLEAR", "F5", "I", "K", "M", "="},
    {"", "ESC", "MODE", "+", "O", "L", "q", "BckSpc"},
    {"(-)", ".", "0", "F4", "Q", "A", "ENTER1", "-"},
};

void ticalc68_keypad_init(ticalc68_keypad *k, ticalc68_model model)
{
    *k = (ticalc68_keypad){0};
    k->model = model;
}

unsigned ticalc68_keypad_columns(ticalc68_model model)
{
    return ticalc68_big_screen(model) ? 10 : 7;
}

const char *ticalc68_keypad_name(ticalc68_model model, uint8_t code)
{
    unsigned col = code >> 3;
    unsigned row = 7u - (code & 7u);
    if (col >= ticalc68_keypad_columns(model))
        return NULL;
    const char *name = ticalc68_big_screen(model) ? layout92[col][row] : layout89[col][row];
    return name[0] ? name : NULL;
}

bool ticalc68_keypad_find(ticalc68_model model, const char *name, uint8_t *code)
{
    for (unsigned c = 0; c < 80; c++) {
        const char *n = ticalc68_keypad_name(model, (uint8_t)c);
        if (n && !strcmp(n, name)) {
            *code = (uint8_t)c;
            return true;
        }
    }
    return false;
}

static uint16_t unmasked(const ticalc68_keypad *k, uint16_t mask)
{
    unsigned n = ticalc68_keypad_columns(k->model);
    return (uint16_t)(~(unsigned)mask & ((1u << n) - 1u));
}

static bool any_down(const ticalc68_keypad *k, uint16_t open)
{
    for (unsigned c = 0; c < 10; c++)
        if ((open & (1u << c)) && k->down[c])
            return true;
    return false;
}

bool ticalc68_keypad_set(ticalc68_keypad *k, uint16_t mask, uint8_t code, bool pressed)
{
    unsigned col = code >> 3;
    if (col >= ticalc68_keypad_columns(k->model))
        return false;
    uint8_t bit = (uint8_t)(1u << (code & 7));
    uint16_t open = unmasked(k, mask);
    bool first = pressed && (open & (1u << col)) && !any_down(k, open);
    if (pressed)
        k->down[col] |= bit;
    else
        k->down[col] &= (uint8_t)~bit;
    return first;
}

/// coverage: ticalc/m68k-registers 0x60001B
uint8_t ticalc68_keypad_read(const ticalc68_keypad *k, uint16_t mask)
{
    uint16_t connected = unmasked(k, mask);
    uint8_t low = 0;
    bool grew = true;
    while (grew) {
        grew = false;
        low = 0;
        for (unsigned c = 0; c < 10; c++)
            if (connected & (1u << c))
                low |= k->down[c];
        for (unsigned c = 0; c < ticalc68_keypad_columns(k->model); c++)
            if (!(connected & (1u << c)) && (k->down[c] & low)) {
                connected |= (uint16_t)(1u << c);
                grew = true;
            }
    }
    return (uint8_t)~low;
}

bool ticalc68_keypad_set_on(ticalc68_keypad *k, bool pressed)
{
    bool edge = pressed && !k->on;
    k->on = pressed;
    return edge;
}

/// coverage: ticalc/m68k-registers 0x60001A
uint8_t ticalc68_keypad_on_read(const ticalc68_keypad *k)
{
    return k->on ? 0x00 : 0x02;
}
