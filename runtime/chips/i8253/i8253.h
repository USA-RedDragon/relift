/**
 * @file i8253.h
 * @brief The i8253/i8254 interval timer, guest-neutral. Counter modes and
 * timing follow MAME's pit8253 (BSD-3-Clause, see NOTICE; ported with
 * neetan's i8253_pit.rs structure for the bus). Three channels; the machine
 * maps its ports to the data registers of channels 0-2 and the control
 * register, and gives the input clock in Hz (a ratio through
 * rl_i8253_set_clock for clocks that are not whole Hz).
 *
 * Time is nanoseconds since reset, monotonic, turned into whole clock
 * edges. As on the chip, a count written is loaded on the next clock edge
 * (after the GATE rising edge in modes 1 and 5) and counts down from the
 * edge after that; mode 3 counts down by 2. Modes 0-5 (6 and 7 alias 2 and
 * 3), binary and BCD counts, counter latch and, with readback set, the
 * i8254 read-back command.
 */
#ifndef RELIFT_I8253_H
#define RELIFT_I8253_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief One counter. */
typedef struct rl_i8253_ch {
    /** @brief The control word's low six bits, the mode (0-5) and the read/write access (1-3). */
    uint8_t control, mode, rw;
    uint8_t status;
    /** @brief Internal phase of the mode's state machine (see MAME's pit8253). */
    uint8_t phase;
    bool output, null_count, gate, gate_input, status_latched, rmsb, wmsb;
    /** @brief Bytes of the latched count still to read (0-2). */
    uint8_t latched_count;
    uint8_t lowcount;
    /** @brief Output level last reported through the bus. */
    bool reported;
    uint16_t value, count, latch;
    /** @brief The period in clock edges of the count last written (1..65536, BCD 1..10000). */
    uint32_t n;
    /** @brief The edge the counter is brought up to, and the edge it next wants a visit. */
    uint64_t last_updated, next_update;
} rl_i8253_ch;

/** @brief What the timer drives; any callback may be NULL. */
typedef struct rl_i8253_bus {
    void *user;
    /** @brief Output of channel ch (selected by report_mask) changes level at ns. */
    void (*out)(void *user, unsigned ch, bool level, uint64_t ns);
} rl_i8253_bus;

/** @brief The timer; everything a save state holds except the bus. */
typedef struct rl_i8253 {
    rl_i8253_ch ch[3];
    uint32_t hz;
    /** @brief The clock is hz / den Hz. */
    uint32_t den;
    /** @brief The i8254 read-back command (control byte with both select bits set) is decoded. */
    bool readback;
    /** @brief Channels whose output changes are reported (bit per channel). */
    uint8_t report_mask;
    uint64_t run_tick;
    rl_i8253_bus bus;
} rl_i8253;

/** @brief Which chip: the i8254 adds the read-back command. */
typedef enum rl_i8253_variant { RL_I8253_VARIANT_8253, RL_I8253_VARIANT_8254 } rl_i8253_variant;

/** @brief Power on at hz: every channel unprogrammed (mode 0, output low, gates high). */
void rl_i8253_reset(rl_i8253 *p, uint32_t hz, rl_i8253_variant variant, const rl_i8253_bus *bus);
/** @brief Sets the clock to num / den Hz (reset gives hz / 1). */
void rl_i8253_set_clock(rl_i8253 *p, uint32_t num, uint32_t den);
/** @brief Runs up to ns, reporting output changes of the selected channels in order. */
void rl_i8253_run(rl_i8253 *p, uint64_t ns);
/** @brief Write to the data port of channel ch at ns. */
void rl_i8253_write_data(rl_i8253 *p, unsigned ch, uint8_t v, uint64_t ns);
/** @brief Write to the control port at ns. */
void rl_i8253_write_control(rl_i8253 *p, uint8_t v, uint64_t ns);
/** @brief Read of the data port of channel ch at ns (status, latch or the live count). */
uint8_t rl_i8253_read_data(rl_i8253 *p, unsigned ch, uint64_t ns);
/** @brief Drives the gate input of channel ch at ns. */
void rl_i8253_set_gate(rl_i8253 *p, unsigned ch, bool level, uint64_t ns);
/** @brief The output level of channel ch at ns (runs the timer to ns first). */
bool rl_i8253_output(rl_i8253 *p, unsigned ch, uint64_t ns);
/** @brief The live count of channel ch at ns, as a read would return it (runs the timer to ns first). */
uint16_t rl_i8253_count(rl_i8253 *p, unsigned ch, uint64_t ns);
/** @brief The output a copy of a counter would have at ns (no state change; for the beeper's snapshots). */
bool rl_i8253_ch_output(const rl_i8253_ch *c, uint32_t hz, uint64_t ns);
/** @brief The first output change of a selected channel after the time run to, as ns, or UINT64_MAX when none. */
uint64_t rl_i8253_next_event(const rl_i8253 *p);

/** @brief Size of a saved state, and save and restore (the bus is not saved). */
size_t rl_i8253_state_size(void);
void rl_i8253_save(const rl_i8253 *p, uint8_t *out);
bool rl_i8253_load(rl_i8253 *p, const uint8_t *in, size_t len);

#endif
