/**
 * @file slowbus.h
 * @brief The BBC Micro's slow data bus: the IC32 addressable latch written
 * through system VIA port B (PB0-2 the bit address, PB3 the data), the
 * SN76489 sound chip on port A, and the keyboard read back on PA7.
 *
 * Latch bits: 0 sound write enable (active low: the chip takes port A when it
 * goes low), 1 speech read select, 2 speech write select, 3 keyboard write
 * enable (low: software addresses the matrix on PA; high: free-running scan,
 * CA2 while a key is down), 4 and 5 screen size C0 and C1 for the video
 * address wrap, 6 caps lock LED (low is lit), 7 shift lock LED (low is lit).
 *
 * Time is CPU cycles of the 2 MHz clock; the SN76489 runs at 4 MHz and takes
 * twice that. The sound chip is runtime/guests/sms/psg.c in its TI variant
 * (the SN76489AN's 15-bit noise register).
 */
#ifndef RELIFT_BBC_SLOWBUS_H
#define RELIFT_BBC_SLOWBUS_H

#include <stdbool.h>
#include <stdint.h>

#include "keyboard.h"
#include "psg.h"

/** @brief The bus. */
typedef struct bbc_slowbus {
    uint8_t latch;
    uint8_t pa;
    bool ca2;
    bbc_kbd kbd;
    sms_psg psg;
    void *ctx;
    /** @brief CA2 changed (to wire to the system VIA's CA2 input). */
    void (*out_ca2)(void *ctx, uint64_t time, bool level);
    /** @brief A latch bit changed: the new latch value (LEDs, screen size). */
    void (*out_latch)(void *ctx, uint64_t time, uint8_t latch);
} bbc_slowbus;

/** @brief Power on: latch all low (sound enable low writes nothing until PA is set), keys up, silent chip. */
void bbc_slowbus_reset(bbc_slowbus *b);
/** @brief Port B drives the latch: PB0-2 pick the bit, PB3 sets it. Bit 0 falling writes port A to the sound chip. */
void bbc_slowbus_write_pb(bbc_slowbus *b, uint64_t time, uint8_t pb);
/** @brief Port A's output pins (what the system VIA drives) changed. */
void bbc_slowbus_write_pa(bbc_slowbus *b, uint64_t time, uint8_t pa);
/** @brief PA7 as the keyboard drives it for the address on PA; the other bits read high. */
uint8_t bbc_slowbus_read_pa(const bbc_slowbus *b, uint8_t pa);
/** @brief Presses or releases a key, updating CA2. */
void bbc_slowbus_key(bbc_slowbus *b, uint64_t time, unsigned col, unsigned row, bool down);
/** @brief The video address wiring bits: bit 0 is IC32 bit 4 (C0), bit 1 is bit 5 (C1). */
unsigned bbc_slowbus_screen_bits(const bbc_slowbus *b);
/** @brief Caps lock LED lit. */
bool bbc_slowbus_caps_led(const bbc_slowbus *b);
/** @brief Shift lock LED lit. */
bool bbc_slowbus_shift_led(const bbc_slowbus *b);

#endif
