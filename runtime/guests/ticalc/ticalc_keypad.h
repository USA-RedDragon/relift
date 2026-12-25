/**
 * @file ticalc_keypad.h
 * @brief The keypad matrix on port 01.
 *
 * Facts: WikiTI 83Plus:Ports:01. Keys sit in 7 groups (written bit 0 to
 * 6 of the group mask, a 0 bit selects the group) of up to 8 key bits. A
 * pressed key reads 0. Writing 0xFF unselects every group; any other value
 * adds the groups with a 0 bit to the selection. With nothing selected the
 * port reads 0xFF. The ON key is not in the matrix (port 04 bit 3).
 *
 * Ghosting (same page): keys pressed on one key bit in a selected group and
 * in another group connect the two, so the other group's keys then read
 * too; this is applied to a fixed point. The capacitance delay and the
 * debouncing the page describes are not modeled.
 *
 * Key codes are group << 4 | key bit.
 */
#ifndef RELIFT_TICALC_KEYPAD_H
#define RELIFT_TICALC_KEYPAD_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The key table of WikiTI 83Plus:Ports:01. */
enum ticalc_key {
    TICALC_KEY_DOWN = 0x00, TICALC_KEY_LEFT = 0x01, TICALC_KEY_RIGHT = 0x02, TICALC_KEY_UP = 0x03,
    TICALC_KEY_ENTER = 0x10, TICALC_KEY_PLUS = 0x11, TICALC_KEY_MINUS = 0x12, TICALC_KEY_MUL = 0x13,
    TICALC_KEY_DIV = 0x14, TICALC_KEY_POWER = 0x15, TICALC_KEY_CLEAR = 0x16,
    TICALC_KEY_NEG = 0x20, TICALC_KEY_3 = 0x21, TICALC_KEY_6 = 0x22, TICALC_KEY_9 = 0x23,
    TICALC_KEY_RPAREN = 0x24, TICALC_KEY_TAN = 0x25, TICALC_KEY_VARS = 0x26,
    TICALC_KEY_DOT = 0x30, TICALC_KEY_2 = 0x31, TICALC_KEY_5 = 0x32, TICALC_KEY_8 = 0x33,
    TICALC_KEY_LPAREN = 0x34, TICALC_KEY_COS = 0x35, TICALC_KEY_PRGM = 0x36, TICALC_KEY_STAT = 0x37,
    TICALC_KEY_0 = 0x40, TICALC_KEY_1 = 0x41, TICALC_KEY_4 = 0x42, TICALC_KEY_7 = 0x43,
    TICALC_KEY_COMMA = 0x44, TICALC_KEY_SIN = 0x45, TICALC_KEY_APPS = 0x46, TICALC_KEY_XTHETAN = 0x47,
    TICALC_KEY_STO = 0x51, TICALC_KEY_LN = 0x52, TICALC_KEY_LOG = 0x53, TICALC_KEY_SQUARE = 0x54,
    TICALC_KEY_INVERSE = 0x55, TICALC_KEY_MATH = 0x56, TICALC_KEY_ALPHA = 0x57,
    TICALC_KEY_GRAPH = 0x60, TICALC_KEY_TRACE = 0x61, TICALC_KEY_ZOOM = 0x62, TICALC_KEY_WINDOW = 0x63,
    TICALC_KEY_Y_EQUALS = 0x64, TICALC_KEY_2ND = 0x65, TICALC_KEY_MODE = 0x66, TICALC_KEY_DEL = 0x67
};

/** @brief Everything a save state holds. */
typedef struct ticalc_keypad {
    uint8_t selected;
    uint8_t down[7];
} ticalc_keypad;

/** @brief Power on: nothing selected, nothing pressed. */
void ticalc_keypad_init(ticalc_keypad *k);
/** @brief A key goes down or up (code = group << 4 | key bit). */
void ticalc_keypad_set(ticalc_keypad *k, uint8_t code, bool pressed);
/** @brief Port 01 read. */
uint8_t ticalc_keypad_read(const ticalc_keypad *k);
/** @brief Port 01 write. */
void ticalc_keypad_write(ticalc_keypad *k, uint8_t value);

#endif
