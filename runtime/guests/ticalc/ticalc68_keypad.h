/**
 * @file ticalc68_keypad.h
 * @brief The keyboard matrix and the ON key of the 68000 TI calculators.
 *
 * Facts: J89hw.txt (see ticalc_model.h), ports 600018 (bits 6-0: column
 * mask, a 1 masks the column), 60001A (ON key) and 60001B (rows read), the
 * KEYBOARD MATRIX section (TI-89 and Titanium) and the matrix tables of the
 * TIGCC documentation (kbd.h, the TI-89 and TI-92 Plus tables; documentation
 * only, no code). The CPU writes the column mask to 600018 and reads the
 * rows from 60001B: a row bit reads 0 when a key of that row is pressed in
 * an unmasked column. The TI-89 and the Titanium use 7 columns and 8 rows,
 * the TI-92 Plus and Voyage 200 10 columns (mask bits 9-0, sharing bits 9-7
 * with the battery trigger field) and 8 rows.
 *
 * Level 2 is raised when a key is pressed in an unmasked column while no key
 * of an unmasked column was down. Three pressed corners of a rectangle make
 * the fourth corner read pressed (the page's example); this is applied to a
 * fixed point as for the Z80 keypad. The hardware has no debounce and its
 * glitches (extra interrupts) are not modeled. The ON key is outside the
 * matrix: 60001A bit 1 reads 0 while it is pressed, and it raises level 6.
 *
 * Key codes are column << 3 | row. Keys are named as in the TIGCC tables
 * ("alpha", "diamond", "F1", "ENTER", "(-)", "BckSpc", "ENTER1" and "ENTER2"
 * on the 92 Plus ...); ticalc68_keypad_find looks a name up.
 */
#ifndef RELIFT_TICALC68_KEYPAD_H
#define RELIFT_TICALC68_KEYPAD_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalc68_keypad {
    ticalc68_model model;
    uint8_t down[10];
    bool on;
} ticalc68_keypad;

/** @brief Power on: nothing pressed. */
void ticalc68_keypad_init(ticalc68_keypad *k, ticalc68_model model);
/** @brief Number of mask columns of the model (7 or 10). */
unsigned ticalc68_keypad_columns(ticalc68_model model);
/** @brief The name of a key code, NULL when the matrix has none there. */
const char *ticalc68_keypad_name(ticalc68_model model, uint8_t code);
/** @brief Finds a key by name; false when the model has none. */
bool ticalc68_keypad_find(ticalc68_model model, const char *name, uint8_t *code);
/** @brief A key goes down or up; mask is port 600018. True when level 2 is to be raised. */
bool ticalc68_keypad_set(ticalc68_keypad *k, uint16_t mask, uint8_t code, bool pressed);
/** @brief Port 60001B read for the column mask. */
uint8_t ticalc68_keypad_read(const ticalc68_keypad *k, uint16_t mask);
/** @brief The ON key goes down or up. True when level 6 is to be raised. */
bool ticalc68_keypad_set_on(ticalc68_keypad *k, bool pressed);
/** @brief Port 60001A read. */
uint8_t ticalc68_keypad_on_read(const ticalc68_keypad *k);

#endif
