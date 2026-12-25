/**
 * @file pit.h
 * @brief The i8253/i8254 interval timer of the PC-98 (ports 71h, 73h, 75h
 * data of channels 0-2 and 77h control). Channel 0 drives IRQ0 (the system
 * tick), channel 1 the beeper and channel 2 the RS-232C baud clock.
 *
 * Time is nanoseconds since reset, monotonic. The clock is 2.4576 MHz (the
 * 5/10 MHz machines) or 1.9968 MHz (the 8 MHz machines); counter state is
 * kept as clock-edge indices and evaluated in closed form, so reads and
 * output levels are exact at any time and next_event can bound a run of
 * lifted code. Modes 0-5 (6 and 7 alias 2 and 3), binary and BCD counts,
 * counter latch and, with readback set, the i8254 read-back command.
 *
 * A write of the count takes effect on the next clock edge: in mode 0 the
 * output goes high N edges after the counter is loaded; modes 2 and 3 take
 * a new count at the end of the running period.
 */
#ifndef RELIFT_PC98_PIT_H
#define RELIFT_PC98_PIT_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The clock of the 5/10 MHz lineage, Hz. */
#define RL_PC98_PIT_HZ_5_10 2457600u
/** @brief The clock of the 8 MHz lineage, Hz. */
#define RL_PC98_PIT_HZ_8 1996800u

/** @brief One counter. */
typedef struct rl_pc98_pit_ch {
    uint8_t mode, rw, bcd;
    bool write_high, read_high, latched, status_latched;
    bool armed, triggered, gate, paused, pending;
    /** @brief Output level last reported through the bus. */
    bool reported;
    uint8_t status;
    uint16_t value, latch;
    /** @brief Period in clock edges (1..65536, BCD 1..10000); 0 until a count is written. */
    uint32_t n, pending_n;
    /** @brief The edge on which the counter holds n. */
    uint64_t load_tick, pending_at, paused_elapsed;
} rl_pc98_pit_ch;

/** @brief What the timer drives; any callback may be NULL. */
typedef struct rl_pc98_pit_bus {
    void *user;
    /** @brief Output of channel ch (selected by report_mask) changes level at ns. */
    void (*out)(void *user, unsigned ch, bool level, uint64_t ns);
} rl_pc98_pit_bus;

/** @brief The timer; everything a save state holds except the bus. */
typedef struct rl_pc98_pit {
    rl_pc98_pit_ch ch[3];
    uint32_t hz;
    /** @brief The i8254 read-back command (control byte with both select bits set) is decoded. */
    bool readback;
    /** @brief Channels whose output changes are reported (bit per channel). */
    uint8_t report_mask;
    uint64_t run_tick;
    rl_pc98_pit_bus bus;
} rl_pc98_pit;

/** @brief Power on at hz: every channel unprogrammed (mode 0, output low, gates high). */
void rl_pc98_pit_reset(rl_pc98_pit *p, uint32_t hz, const rl_pc98_pit_bus *bus);
/** @brief Runs up to ns, reporting output changes of the selected channels in order. */
void rl_pc98_pit_run(rl_pc98_pit *p, uint64_t ns);
/** @brief Write to the data port of channel ch at ns. */
void rl_pc98_pit_write_data(rl_pc98_pit *p, unsigned ch, uint8_t v, uint64_t ns);
/** @brief Write to the control port at ns. */
void rl_pc98_pit_write_control(rl_pc98_pit *p, uint8_t v, uint64_t ns);
/** @brief Read of the data port of channel ch at ns (status, latch or the live count). */
uint8_t rl_pc98_pit_read_data(rl_pc98_pit *p, unsigned ch, uint64_t ns);
/** @brief Drives the gate input of channel ch at ns. */
void rl_pc98_pit_set_gate(rl_pc98_pit *p, unsigned ch, bool level, uint64_t ns);
/** @brief The output level of channel ch at ns (runs the timer to ns first). */
bool rl_pc98_pit_output(rl_pc98_pit *p, unsigned ch, uint64_t ns);
/** @brief The live count of channel ch at ns, as a read would return it (runs the timer to ns first). */
uint16_t rl_pc98_pit_count(rl_pc98_pit *p, unsigned ch, uint64_t ns);
/** @brief The output a copy of a counter would have at ns (no state change; for the beeper's snapshots). */
bool rl_pc98_pit_ch_output(const rl_pc98_pit_ch *c, uint32_t hz, uint64_t ns);
/** @brief The first output change of a selected channel after the time run to, as ns, or UINT64_MAX when none. */
uint64_t rl_pc98_pit_next_event(const rl_pc98_pit *p);

#endif
