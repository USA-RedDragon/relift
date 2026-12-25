/**
 * @file keyboard.h
 * @brief The BBC Micro keyboard matrix: 10 columns by 8 rows scanned through
 * the system VIA's slow bus, and the option links.
 *
 * Software addresses a key by writing column (PA bits 0-3) and row (PA bits
 * 4-6) with the latch's keyboard enable low; PA7 then reads the key. With the
 * enable high the board scans freely and raises CA2 while any key in rows 1
 * to 7 is down (row 0 holds Shift, Ctrl and the links and is not part of the
 * scan). Row 0 columns 2 to 9 are the startup option links: a closed link
 * reads as a pressed key; the setting byte has bit 0 for column 2 up to bit 7
 * for column 9. BREAK is not in the matrix: it resets the machine.
 */
#ifndef RELIFT_BBC_KEYBOARD_H
#define RELIFT_BBC_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Matrix columns. */
#define BBC_KBD_COLS 10
/** @brief Matrix rows. */
#define BBC_KBD_ROWS 8

/** @brief The matrix: one bit per row in each column byte, set when the key is down. */
typedef struct bbc_kbd {
    uint8_t col[BBC_KBD_COLS];
    uint8_t links;
} bbc_kbd;

/** @brief All keys up, links 0. */
void bbc_kbd_reset(bbc_kbd *k);
/** @brief Presses or releases the key at column, row. */
void bbc_kbd_set(bbc_kbd *k, unsigned col, unsigned row, bool down);
/** @brief Sets the startup option links (bit 0 is column 2 of row 0). */
void bbc_kbd_set_links(bbc_kbd *k, uint8_t links);
/** @brief Whether the key at column, row reads as pressed (links included). Columns above 9 read up. */
bool bbc_kbd_read(const bbc_kbd *k, unsigned col, unsigned row);
/** @brief Whether any key in rows 1 to 7 is down (the free-running scan's CA2). */
bool bbc_kbd_any(const bbc_kbd *k);

#endif
