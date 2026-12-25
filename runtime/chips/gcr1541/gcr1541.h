/**
 * @file gcr1541.h
 * @brief Commodore 64H156 gate array, the GCR read and write logic of the
 * 1541 drive. A C port of MAME's c64h156 (src/devices/machine/64h156.cpp,
 * Curt Coder, BSD-3-Clause, see NOTICE) on top of the shared floppy drive
 * (runtime/chips/floppy): the live read state machine (the 16 MHz clock
 * divided by the speed zone DS, the cycle counter running from DS to 15, the
 * cell counter, the 40 tick time-domain filter that swallows reversals
 * arriving too soon, the random flux the read amplifier makes after a long
 * gap with its xorshift32 generator seeded as MAME seeds it, the 10-ones
 * SYNC detector, the bit counter that frames BYTE READY, the 10 bit shift
 * register and the YB byte latch with ACCL), the write path (OE low, SOE,
 * the write shift register loaded from YB or from the read register, flux
 * transitions into the drive unless the disk is write protected), the
 * stepper phase logic (update_stepper) that turns the STP0/STP1 phase pair
 * into one cylinder step, MTR, TED and TEST, the ATN acknowledge (ATNI xor
 * ATNA) and the disable input an external controller uses to take the drive.
 *
 * The drive is an rl_floppy_drive of type rl_gcr1541_drive_type: 84 cylinders
 * where cylinder n is half-track n (track 1 is cylinder 0, track 18 is
 * cylinder 34), one head, 300 rpm, 5.25 inch. A GCR disk is a floppy image
 * whose tracks are cell tracks of flux transitions (RL_FLOPPY_MG_F cells);
 * no encoding is involved.
 *
 * Differences from MAME: callbacks also fire when a reset or motor-off forces SYNC and BYTE high; enabling the
 * disable input always clears the disabled flag (MAME leaves it set when the motor is off).
 *
 * Not ported: MAME's device framework (device_t, devcb, save_item state
 * saving, the emu_timer), its checkpoint and rollback of the live state (the
 * chip is caught up to an explicit time instead and the state is the plain
 * struct below, so a board saves it by copying), and the write batching
 * (write_flush), which the shared drive does not need.
 *
 * Time is the board's 16 MHz crystal tick, a monotonic uint64_t (1 tick is
 * 62.5 ns; the 1541's 6502 runs at 1 MHz, so one CPU cycle is 16 ticks).
 * Every pin function takes the tick of the access and first runs the chip up
 * to it, so a board never has to call rl_gcr1541_run before one. The shared
 * floppy is given nanoseconds, exactly floor(ticks * 125 / 2). The chip
 * processes one tick at a time (skipping stretches where nothing can change)
 * and a tick is processed once the run target has passed its end, so after
 * rl_gcr1541_run(g, t) the chip is at tick t exactly.
 *
 * Output levels are pin levels as on the gate array: SYNC and BYTE are low
 * (false) when asserted. The callbacks fire at the tick that changed them.
 */
#ifndef RELIFT_CHIPS_GCR1541_H
#define RELIFT_CHIPS_GCR1541_H

#include "floppy.h"

#include <stdbool.h>
#include <stdint.h>

/** The 1541 mechanism: 84 half-track positions, one head, 300 rpm, 5.25 inch. */
extern const rl_floppy_drive_type rl_gcr1541_drive_type;

/**
 * Pin callbacks, any of which may be NULL. Each receives the tick at which
 * the pin changed. sync and byte get the pin level (false: SYNC detected,
 * BYTE READY asserted); atn gets ATNI xor ATNA; yb gets the byte on the YB
 * pins and fires at every bit time the register changes. No callback may call
 * back into the chip.
 */
typedef struct {
    void *user;
    void (*atn)(void *user, uint64_t tick, bool level);
    void (*sync)(void *user, uint64_t tick, bool level);
    void (*byte)(void *user, uint64_t tick, bool level);
    void (*yb)(void *user, uint64_t tick, uint8_t value);
} rl_gcr1541_pins;

/** A chip. Plain state: copy it to save it. Fields are private to gcr1541.c. */
typedef struct {
    rl_gcr1541_pins pins;
    rl_floppy_drive *drive;
    uint64_t tm;
    bool running;
    bool dry;
    uint64_t hit;
    bool mtr;
    bool disabled;
    bool accl;
    bool ted;
    bool soe;
    bool oe;
    bool atni;
    bool atna;
    bool sync;
    bool byte;
    bool byte_in;
    uint8_t ds;
    uint8_t stp;
    uint8_t yb;
    uint8_t accl_yb;
    uint8_t shift_reg_write;
    uint16_t shift_reg;
    uint64_t edge;
    int cycle_counter;
    int cell_counter;
    int bit_counter;
    int filter_counter;
    int zero_counter;
    int cycles_until_random_flux;
    uint32_t xorshift;
} rl_gcr1541;

/** Set the chip up on a drive (not owned, of rl_gcr1541_drive_type) with its pin callbacks (copied) and reset it at the tick. */
void rl_gcr1541_init(rl_gcr1541 *g, rl_floppy_drive *drive, const rl_gcr1541_pins *pins, uint64_t tick);
/** Hardware reset at the tick as MAME's device_reset: the live state stopped (SYNC and BYTE high), the random generator reseeded; pin registers keep their levels. */
void rl_gcr1541_reset(rl_gcr1541 *g, uint64_t tick);
/** Run the chip up to the tick (a no-op when it is already there or past it). */
void rl_gcr1541_run(rl_gcr1541 *g, uint64_t tick);
/**
 * First tick at which SYNC or BYTE may change, as a run target: running to
 * any tick below the returned value changes neither pin (the YB callback may
 * still fire; read YB with rl_gcr1541_yb_r). The chip is run to the tick
 * first. A chip that is not running, or that sees nothing change within a
 * 1000 CPU cycle horizon, returns the end of that horizon or UINT64_MAX when
 * the motor is off.
 */
uint64_t rl_gcr1541_next_event(rl_gcr1541 *g, uint64_t tick);
/** The shared drive's contents changed under the head (a disk was inserted or ejected): look for the next flux again. */
void rl_gcr1541_media_changed(rl_gcr1541 *g, uint64_t tick);

/** The YB byte the 6502 reads: the shift register, or the byte latched at BYTE READY while ACCL is set. */
uint8_t rl_gcr1541_yb_r(rl_gcr1541 *g, uint64_t tick);
/** The byte the 6502 puts on YB for writing. */
void rl_gcr1541_yb_w(rl_gcr1541 *g, uint64_t tick, uint8_t data);
/** TEST pin; MAME does nothing with it. */
void rl_gcr1541_test_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** ACCL: while set, the YB byte is latched at BYTE READY and BYTE is released by TED instead of by the bit counter. */
void rl_gcr1541_accl_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** TED; a falling edge with ACCL set and BYTE low releases BYTE. */
void rl_gcr1541_ted_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** Spindle motor: turns the shared drive's motor, starts the read state machine and applies the stepper phase. */
void rl_gcr1541_mtr_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** Output enable, VIA2 CB2: high reads, low writes (the write state starts and ends the drive's write). */
void rl_gcr1541_oe_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** SO enable, VIA2 CA2: lets BYTE READY out. */
void rl_gcr1541_soe_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** Serial attention input (the inverse of the bus ATN line on a 1541). */
void rl_gcr1541_atni_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** Serial attention acknowledge, VIA1 PB4. */
void rl_gcr1541_atna_w(rl_gcr1541 *g, uint64_t tick, bool state);
/** The stepper phase pair (VIA2 PB0 and PB1, 0..3); a phase one ahead of the head's cylinder steps it up, one behind steps it down. */
void rl_gcr1541_stp_w(rl_gcr1541 *g, uint64_t tick, unsigned phase);
/** The speed zone DS1 and DS0 (VIA2 PB6 and PB5, 0..3): a bit cell is (16 - ds) * 4 ticks, so a byte is 26, 28, 30 or 32 us for 3, 2, 1, 0. */
void rl_gcr1541_ds_w(rl_gcr1541 *g, uint64_t tick, unsigned zone);
/** The disable input as MAME's disable(state): false hands the drive to an external controller (the live state stops), true takes it back. */
void rl_gcr1541_disable_w(rl_gcr1541 *g, uint64_t tick, bool state);

/** SYNC pin level: false while ten or more one bits have been read. */
bool rl_gcr1541_sync_r(rl_gcr1541 *g, uint64_t tick);
/** BYTE pin level: false while BYTE READY is asserted. */
bool rl_gcr1541_byte_r(rl_gcr1541 *g, uint64_t tick);
/** ATNI xor ATNA. */
bool rl_gcr1541_atn_r(const rl_gcr1541 *g);
/** True when the disk is write protected or absent (VIA2 PB4 is its inverse). */
bool rl_gcr1541_wps_r(rl_gcr1541 *g, uint64_t tick);

#endif
