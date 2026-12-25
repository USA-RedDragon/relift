/**
 * @file keyboard.c
 * @brief The keyboard matrix and option links.
 */
#include "keyboard.h"

#include <string.h>

void bbc_kbd_reset(bbc_kbd *k) { memset(k, 0, sizeof *k); }

void bbc_kbd_set(bbc_kbd *k, unsigned col, unsigned row, bool down)
{
    if (col >= BBC_KBD_COLS || row >= BBC_KBD_ROWS)
        return;
    if (down)
        k->col[col] |= (uint8_t)(1u << row);
    else
        k->col[col] &= (uint8_t)~(1u << row);
}

void bbc_kbd_set_links(bbc_kbd *k, uint8_t links) { k->links = links; }

bool bbc_kbd_read(const bbc_kbd *k, unsigned col, unsigned row)
{
    if (col >= BBC_KBD_COLS || row >= BBC_KBD_ROWS)
        return false;
    if (row == 0 && col >= 2 && ((k->links >> (col - 2)) & 1))
        return true;
    return ((k->col[col] >> row) & 1) != 0;
}

bool bbc_kbd_any(const bbc_kbd *k)
{
    for (unsigned c = 0; c < BBC_KBD_COLS; c++)
        if (k->col[c] & 0xfe)
            return true;
    return false;
}
