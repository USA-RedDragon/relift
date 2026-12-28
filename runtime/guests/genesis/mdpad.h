#ifndef RELIFT_GENESIS_MDPAD_H
#define RELIFT_GENESIS_MDPAD_H

#include <stdbool.h>
#include <stdint.h>

enum {
    MD_PAD_UP = 1u << 0,
    MD_PAD_DOWN = 1u << 1,
    MD_PAD_LEFT = 1u << 2,
    MD_PAD_RIGHT = 1u << 3,
    MD_PAD_A = 1u << 4,
    MD_PAD_B = 1u << 5,
    MD_PAD_C = 1u << 6,
    MD_PAD_START = 1u << 7,
    MD_PAD_X = 1u << 8,
    MD_PAD_Y = 1u << 9,
    MD_PAD_Z = 1u << 10,
    MD_PAD_MODE = 1u << 11,
    MD_PAD_L = 1u << 12,
    MD_PAD_R = 1u << 13,
};

static inline uint8_t md_pad_button_lines(bool th, uint16_t buttons)
{
    const uint16_t tl = th ? MD_PAD_B : MD_PAD_A;
    const uint16_t tr = th ? MD_PAD_C : MD_PAD_START;
    return (uint8_t)((buttons & tl ? 0x10u : 0u) | (buttons & tr ? 0x20u : 0u));
}

static inline uint8_t md_pad3_data(bool th, uint16_t buttons, uint8_t directions)
{
    const uint8_t d = th ? directions : (uint8_t)((directions & 3u) | 0x0Cu);
    return (uint8_t)(~(d | md_pad_button_lines(th, buttons)) & 0x3Fu);
}

#endif
