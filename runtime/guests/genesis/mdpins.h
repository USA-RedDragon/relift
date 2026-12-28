/** @file mdpins.h
 * @brief Numbered console sockets and the passive Saturn adapter.
 */
#ifndef RELIFT_GENESIS_MDPINS_H
#define RELIFT_GENESIS_MDPINS_H

#include <stdint.h>

typedef enum md_pin_layout {
    MD_PINS_FRONT, MD_PINS_EXT, MD_PINS_SATURN,
} md_pin_layout;

typedef enum md_pin_wire {
    MD_WIRE_D0, MD_WIRE_D1, MD_WIRE_D2, MD_WIRE_D3, MD_WIRE_TL, MD_WIRE_TR, MD_WIRE_TH,
    MD_WIRE_VCC, MD_WIRE_GND, MD_WIRE_COUNT,
} md_pin_wire;

/** @brief Bitmap bit for a physical connector pin numbered 1 through 9. */
static inline uint16_t md_pin_bit(unsigned pin)
{
    return (uint16_t)(1u << (pin - 1u));
}

static inline uint16_t md_pin_wire_bit(md_pin_layout layout, md_pin_wire wire)
{
    static const uint8_t pins[][MD_WIRE_COUNT] = {
        [MD_PINS_FRONT] = {1, 2, 3, 4, 6, 9, 7, 5, 8},
        [MD_PINS_EXT] = {5, 4, 3, 2, 9, 6, 8, 1, 7},
        [MD_PINS_SATURN] = {3, 2, 8, 7, 6, 5, 4, 1, 9},
    };
    return md_pin_bit(pins[layout][wire]);
}

/** @brief Nominal series resistance only; the digital simulation does not infer delays from it. */
static inline unsigned md_pin_series_ohm(md_pin_layout layout, unsigned pin)
{
    if (layout != MD_PINS_FRONT)
        return 0;
    uint16_t bit = md_pin_bit(pin);
    return bit == md_pin_wire_bit(layout, MD_WIRE_TH) || bit == md_pin_wire_bit(layout, MD_WIRE_TR) ? 330u : 0u;
}

static inline uint16_t md_pin_levels(md_pin_layout layout, uint8_t lines)
{
    uint16_t pins = 0;
    for (unsigned i = 0; i <= MD_WIRE_TH; ++i)
        if (lines & (1u << i))
            pins |= md_pin_wire_bit(layout, (md_pin_wire)i);
    return pins;
}

static inline uint8_t md_pin_signals(md_pin_layout layout, uint16_t pins)
{
    uint8_t lines = 0;
    for (unsigned i = 0; i <= MD_WIRE_TH; ++i)
        if (pins & md_pin_wire_bit(layout, (md_pin_wire)i))
            lines |= (uint8_t)(1u << i);
    return lines;
}

static inline uint16_t md_pin_remap(md_pin_layout from, md_pin_layout to, uint16_t pins)
{
    if (from == to)
        return pins;
    uint16_t mapped = md_pin_levels(to, md_pin_signals(from, pins));
    if (pins & md_pin_wire_bit(from, MD_WIRE_VCC))
        mapped |= md_pin_wire_bit(to, MD_WIRE_VCC);
    if (pins & md_pin_wire_bit(from, MD_WIRE_GND))
        mapped |= md_pin_wire_bit(to, MD_WIRE_GND);
    return mapped;
}

#endif
