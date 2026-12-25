/**
 * @file timers.h
 * @brief The Pokémon Mini's timer block: the RTC second counter ($2008 to
 * $200B), the 256 Hz timer with its 32, 8, 2 and 1 Hz interrupts ($2040,
 * $2041) and the three general purpose timers ($2018 to $201D, $2030 to
 * $203F, $2048 to $204F), each two 8-bit down counters or one 16-bit counter,
 * clocked from oscillator 1 (the 4 MHz CPU clock, divided by 2, 8, 32, 64,
 * 128, 256, 1024 or 4096) or oscillator 2 (the 32768 Hz crystal, divided by
 * 1 to 128), with timer 3's pivot comparator.
 *
 * Time is in oscillator 1 clocks (the CPU clock, rl_ctx.time) from power on.
 * A counter half holds its value in PM_UNIT parts to a count; every clock
 * takes the rate of its selected prescaler (pm_rates), so the count steps
 * down once a prescaled period. A load (a control register's reset bit)
 * starts a whole period; a step that finds the count at 0 loads the preset
 * without losing the period's phase and raises the half's interrupt, so
 * underflows come preset + 1 prescaled periods apart (the sound frequency
 * rule of pm-dev-docs PM_Audio, and the Timers page: a timer that
 * underflows takes its preset). In 16-bit mode the low
 * half's settings clock the pair, the high half takes the low half's
 * borrows and only the step that finds the whole value at 0 reloads both.
 * Timers 1 and 2 raise their high interrupt on a high (or 16-bit) underflow
 * and their low interrupt on a low underflow in 8-bit mode; timer 3 raises
 * its underflow interrupt on the high (or 16-bit) underflow and its pivot
 * interrupt when a step takes the count from above the pivot to at or below
 * it (the high byte against the pivot's high byte in 8-bit mode). Writing a
 * control register's reset bit reloads at once. The 256 Hz timer counts
 * every 15625 clocks (128 edges of oscillator 2) while enabled and the
 * second counter every 4000000 clocks, each keeping the part of a count it
 * has run while disabled.
 *
 * Relift's own code from the pokemon-mini.net hardware documentation and
 * pm-dev-docs (commit f35f0c6023795ce8b508a452720ebb17e1a57b07). Where they
 * are silent (readable bits, power-on values, the phase of a prescaled clock
 * after a reload) it follows PokeMini's observable behaviour, checked by
 * check/oracle/pokemini, whose README lists where PokeMini differs from
 * these rules.
 */
#ifndef RELIFT_POKEMINI_TIMERS_H
#define RELIFT_POKEMINI_TIMERS_H

#include <stdint.h>

/** @brief No event. */
#define PM_NEVER UINT64_MAX
/** @brief Oscillator 1 clocks per second (the CPU clock). */
#define PM_OSC1_HZ 4000000u
/** @brief Oscillator 2 edges per second. */
#define PM_OSC2_HZ 32768u
/** @brief Parts of a count: every exact prescaled rate is a whole number of parts per clock. */
#define PM_UNIT (UINT64_C(15625) << 24)

/** @brief The rate of every clock the block counts, in parts per oscillator 1 clock. */
typedef struct pm_rates {
    /** @brief Oscillator 1 prescalers 0 to 7 (CPU clock / 2 to / 4096), in PM_UNIT parts per count. */
    uint64_t osc1[8];
    /** @brief Oscillator 2 prescalers 0 to 7 (32768 Hz / 1 to / 128), in PM_UNIT parts per count. */
    uint64_t osc2[8];
    /** @brief The 256 Hz timer: t256_unit parts to a count, t256_step a clock. */
    uint64_t t256_unit, t256_step;
    /**
     * @brief 0 for the hardware's counting. 1 counts as PokeMini does, for
     * check/oracle/pokemini only: a load leaves no part of a period, so the
     * next clock steps the count, and a period is preset times the divider
     * plus one clock.
     */
    uint8_t step_at_once;
} pm_rates;

/** @brief The rates of the hardware: 4 MHz and 32768 Hz. */
extern const pm_rates pm_rates_exact;

/** @brief Called for each interrupt source the block raises, with the clock it rises at. */
typedef void pm_timers_irq(void *opaque, uint8_t irq, uint64_t when);

/** @brief One 8-bit half of a general purpose timer. */
typedef struct pm_half {
    /** @brief The count. */
    uint8_t count;
    /** @brief The value's part below a whole count, below PM_UNIT. */
    uint64_t part;
} pm_half;

/** @brief One general purpose timer. */
typedef struct pm_timer {
    /** @brief TMRn_SCALE: enable and prescale of the high (bits 7-4) and low (bits 3-0) halves. */
    uint8_t scale;
    /** @brief TMRn_OSC: oscillator 2 for the high (bit 1) and low (bit 0) halves; timer 1's also enables the oscillators (bits 5, 4). */
    uint8_t osc;
    /** @brief TMRn_CTRL_L and TMRn_CTRL_H as stored. */
    uint8_t ctrl_l, ctrl_h;
    /** @brief The presets and the pivot. */
    uint8_t pre_l, pre_h, pvt_l, pvt_h;
    /** @brief The low and high halves. */
    pm_half lo, hi;
} pm_timer;

/** @brief The timer block. */
typedef struct pm_timers {
    /** @brief The three general purpose timers. */
    pm_timer t[3];
    /** @brief SEC_CTRL's enable bit, the 24-bit second count and the clocks run into the next second. */
    uint8_t sec_ctrl;
    uint32_t sec_count;
    uint32_t sec_part;
    /** @brief TMR256_CTRL's enable bit, the count and the part of the next count run. */
    uint8_t t256_ctrl;
    uint8_t t256_count;
    uint64_t t256_part;
    /** @brief The clock the block has run to. */
    uint64_t now;
    /** @brief The rates (pm_rates_exact). */
    const pm_rates *rates;
    /** @brief The interrupt output. */
    pm_timers_irq *irq;
    void *opaque;
} pm_timers;

/** @brief Power on (the values PokeMini's reset gives) at clock 0, at the exact rates. */
void pm_timers_reset(pm_timers *b, pm_timers_irq *irq, void *opaque);
/** @brief Runs every counter to clock until, raising each interrupt at its clock. */
void pm_timers_catch_up(pm_timers *b, uint64_t until);
/** @brief The first clock after b->now at which an interrupt may rise, or PM_NEVER. */
uint64_t pm_timers_next_event(const pm_timers *b);
/** @brief Whether the block answers register reg (the low byte of $20xx). */
int pm_timers_owns(uint8_t reg);
/** @brief Catches up to now, then reads register reg. */
uint8_t pm_timers_read(pm_timers *b, uint64_t now, uint8_t reg);
/** @brief Catches up to now, then writes register reg. */
void pm_timers_write(pm_timers *b, uint64_t now, uint8_t reg, uint8_t value);

#endif
