/**
 * @file vectrex.h
 * @brief The Vectrex machine around the 6809: the memory map, the shared 6522
 * VIA (runtime/chips/via6522) wired the way the console wires it, the
 * AY-3-8912, the two controllers and the analog beam.
 *
 * Time is in CPU clocks (1.5 MHz, the VIA's phi2) from power on. The machine
 * is lazy: reads and writes carry the clock they happen at, and
 * vectrex_catch_up runs the VIA, the AY and the beam to a clock.
 *
 * The map: 0000-7FFF the cartridge (PB6 picks the half of a 64 KiB cart; a
 * smaller power-of-two cart mirrors), 8000-C7FF open bus (0xFF), C800-CFFF 1
 * KiB RAM mirrored, D000-D7FF the VIA (16 registers mirrored), D800-DFFF RAM
 * and VIA together (a read gives the VIA, a write goes to both), E000-FFFF the
 * 8 KiB system ROM, bytes the user supplies and relift never ships.
 *
 * The VIA wiring: port A is the DAC and the AY data bus; PB0 is the analog mux
 * enable (low enables), PB1-2 the mux select (Y hold, X/Y offset, Z level,
 * sound DAC), PB3 BC1 and PB4 BDIR of the AY, PB5 the joystick comparator
 * (high while the DAC is below the pot the mux selects), PB6 the cart bank,
 * PB7 /RAMP (the integrators run while it is low, from the pin or timer 1);
 * CA2 is /ZERO and CB2 is /BLANK (the shift register drives it for dashed
 * lines); CA1 is controller 2 button 4.
 * Relift's own wiring from the public hardware facts, with vectrexy (MIT) as
 * the model for the beam and the DAC rules; see the NOTICE of this directory.
 */
#ifndef RELIFT_VECTREX_H
#define RELIFT_VECTREX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ay.h"
#include "beam.h"
#include "via6522.h"

/** @brief The system ROM size. */
#define VECTREX_SYS_SIZE 0x2000u
/** @brief The RAM size. */
#define VECTREX_RAM_SIZE 0x400u
/** @brief The largest cartridge: two 32 KiB halves. */
#define VECTREX_CART_MAX 0x10000u
/** @brief The CPU clock in Hz. */
#define VECTREX_CPU_HZ 1500000u
/** @brief No event. */
#define VECTREX_NEVER UINT64_MAX

/** @brief The controllers: buttons 1-4 of each as bits 0-3 (set while pressed), stick axes -128 (left, down) to 127. */
typedef struct vectrex_input {
    uint8_t buttons[2];
    int8_t x[2], y[2];
} vectrex_input;

/** @brief The machine. */
typedef struct vectrex {
    rl_via6522 via;
    vectrex_ay ay;
    vectrex_beam beam;
    const uint8_t *sys;
    const uint8_t *cart;
    size_t cart_len;
    uint8_t ram[VECTREX_RAM_SIZE];
    uint8_t bank;
    uint8_t pb;
    uint8_t ay_bus;
    int8_t pot;
    bool writing_dac;
    int8_t sound_dac;
    vectrex_input in;
} vectrex;

/**
 * @brief Power on. sys is the user's VECTREX_SYS_SIZE bytes, cart the
 * cartridge (kept by pointer; 0 to VECTREX_CART_MAX bytes), segs storage for
 * the beam's segments. Returns 0, or -1 for a system ROM of the wrong size or
 * a cartridge that is too long.
 */
int vectrex_init(vectrex *m, const uint8_t *sys, size_t sys_len, const uint8_t *cart, size_t cart_len, vectrex_segment *segs,
                 size_t seg_cap);
/** @brief Runs the VIA, the AY and the beam up to clock now. */
void vectrex_catch_up(vectrex *m, uint64_t now);
/** @brief The first clock after the VIA's and the AY's current time at which one may change on its own. */
uint64_t vectrex_next_event(const vectrex *m);
/** @brief A guest read of addr at clock now. */
uint8_t vectrex_read(vectrex *m, uint16_t addr, uint64_t now);
/** @brief A guest write of addr at clock now. */
void vectrex_write(vectrex *m, uint16_t addr, uint8_t value, uint64_t now);
/** @brief Catches up to now, then sets the controllers. */
void vectrex_set_input(vectrex *m, uint64_t now, const vectrex_input *in);
/** @brief The VIA's IRQ output level (true is asserted). */
bool vectrex_irq(const vectrex *m);

#endif
