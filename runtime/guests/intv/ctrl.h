/**
 * @file ctrl.h
 * @brief The Intellivision hand controller: a 16-direction disc, a 12-key
 * keypad and three side buttons on one 8-bit port of the PSG, active low.
 *
 * Every input closes contacts that pull a fixed set of the eight lines low,
 * and contacts pressed together pull the union of their lines low (wired-OR
 * of the low levels, so the port reads the AND of each input's pattern).
 * The patterns, as the lines each input pulls low, are the public table of
 * MAME's src/devices/bus/intv_ctrl/handctrl.cpp (BSD-3-Clause, used as
 * facts only; MAME's table gives the port bytes, the complements of these):
 * keypad 1 0x81, 2 0x41, 3 0x21, 4 0x82, 5 0x42, 6 0x22, 7 0x84, 8 0x44,
 * 9 0x24, Clear 0x88, 0 0x48, Enter 0x28; top buttons 0xA0, lower left
 * 0x60, lower right 0xC0; disc from north clockwise in 22.5 degree steps
 * 0x04, 0x14, 0x16, 0x06, 0x02, 0x12, 0x13, 0x03, 0x01, 0x11, 0x19, 0x09,
 * 0x08, 0x18, 0x1C, 0x0C.
 */
#ifndef RELIFT_INTV_CTRL_H
#define RELIFT_INTV_CTRL_H

#include <stdint.h>

/** @brief Keypad keys, as bit numbers of intv_hand.keys. */
enum intv_key {
    INTV_KEY_1 = 0,
    INTV_KEY_2,
    INTV_KEY_3,
    INTV_KEY_4,
    INTV_KEY_5,
    INTV_KEY_6,
    INTV_KEY_7,
    INTV_KEY_8,
    INTV_KEY_9,
    INTV_KEY_CLEAR,
    INTV_KEY_0,
    INTV_KEY_ENTER
};

/** @brief Side buttons, as bits of intv_hand.buttons. */
enum intv_button {
    /** @brief The two top buttons (wired together). */
    INTV_BTN_TOP = 1,
    INTV_BTN_LOWER_LEFT = 2,
    INTV_BTN_LOWER_RIGHT = 4
};

/** @brief No disc direction pressed. */
#define INTV_DISC_NONE (-1)

/** @brief One controller's inputs, as the run layer fills them. */
typedef struct intv_hand {
    /** @brief INTV_DISC_NONE, or 0 to 15: north, then clockwise in 22.5 degree steps. */
    int8_t disc;
    /** @brief Pressed keys: bit k is enum intv_key k. */
    uint16_t keys;
    /** @brief Pressed side buttons (enum intv_button). */
    uint8_t buttons;
} intv_hand;

/** @brief The port byte the controller drives: 0xFF idle, each pressed input's lines low. */
uint8_t intv_hand_pins(const intv_hand *h);

#endif
