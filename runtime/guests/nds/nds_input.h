/** @file nds_input.h
 * @brief The Nintendo DS controls shared by the machine and mod callbacks.
 */
#ifndef RELIFT_NDS_INPUT_H
#define RELIFT_NDS_INPUT_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The buttons of rl_nds_input.keys, in the order of KEYINPUT. */
enum {
    RL_NDS_KEY_A = 1u << 0,
    RL_NDS_KEY_B = 1u << 1,
    RL_NDS_KEY_SELECT = 1u << 2,
    RL_NDS_KEY_START = 1u << 3,
    RL_NDS_KEY_RIGHT = 1u << 4,
    RL_NDS_KEY_LEFT = 1u << 5,
    RL_NDS_KEY_UP = 1u << 6,
    RL_NDS_KEY_DOWN = 1u << 7,
    RL_NDS_KEY_R = 1u << 8,
    RL_NDS_KEY_L = 1u << 9,
};

/** @brief What the player holds: the console's keys, the touch screen and the lid. */
typedef struct rl_nds_input {
    /** @brief RL_NDS_KEY_* pressed, as KEYINPUT. */
    uint16_t keys;
    /** @brief The X and Y buttons (EXTKEYIN, ARM7). */
    bool x, y;
    /** @brief The lid is closed (EXTKEYIN bit 7, the hinge). */
    bool lid_closed;
    /** @brief The pen is on the touch screen at pixel (touch_x, touch_y) of the lower screen (0..255, 0..191). */
    bool touch;
    uint8_t touch_x, touch_y;
    /** @brief The DSi's power button and its volume up and down buttons (DSi mode only; no host control sets them yet). */
    bool power, vol_up, vol_down;
    /** @brief DSi cartridge sensor: true while the boot cartridge is out of Slot-1. */
    bool slot1_ejected;
} rl_nds_input;

#endif
