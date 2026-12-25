/**
 * @file ticalc68_irq.h
 * @brief Interrupt sources, the programmable timer and the power-down
 * (wake) logic of the 68000 TI calculators.
 *
 * Facts: J89hw.txt (see ticalc_model.h), sections OSCILLATORS and INTERRUPT
 * LEVELS and ports 600005, 600015, 600017 and 70001F; WikiTI 68k:Ports:600005.
 * Time comes in OSC1 (CPU) clocks; OSC2 ticks follow from the model's rates
 * (ticalc_model.h) in an exact integer remainder.
 *
 * Level 1 fires at OSC2 / 2^11 (256 Hz at 2^19). Level 5 is the programmable
 * timer: port 600015 bits 5-4 select the increment rate (OSC2 / 2^5, 2^9,
 * 2^12, 2^18), bit 3 enables incrementing, bit 7 disables the timer
 * interrupts (levels 1, 3 and 5), bit 2 enables level 3 at OSC2 / 2^19
 * (hardware 1 and 2; level 3 is USB on hardware 3, not built), bit 1 runs
 * OSC2 (clear stops every timer) and bit 0 is the LCD DMA enable (kept by
 * the LCD). The counter 600017 counts value, value + 1 ... 0xFF, 0x00
 * (level 5), value ...: writing 257 - n gives an interrupt every n-th
 * increment, and a write sets the initial and the current value. Reset
 * values: 600015 0x1B, 600017 0xB2 (hardware 1) or 0xCC (hardware 2+).
 * Port 70001F bits 2-1 (hardware 2+): 10 inhibits levels 1, 2, 3 and 5; 00
 * slows every OSC2 rate; relift scales OSC2 by 11/16 (the page gives 176 Hz
 * for 256 Hz, 40 for 60 ticks a minute and 13.2 for 19.3 Hz, ratios from 0.67
 * to 0.69).
 *
 * Acknowledge (J89hw.txt): level 2 by a write to 60001B, level 6 by a write
 * to 60001A, level 4 by the link status rules, level 7 by taking it. The
 * page names no acknowledge for levels 1, 3 and 5; relift clears those and
 * 7 when the CPU takes the interrupt (ticalc68_irq_take). Port 600005 stops
 * the CPU clock; the value says which levels wake it (bit n for level n + 1,
 * levels 1 to 5) and level 6 always wakes it.
 */
#ifndef RELIFT_TICALC68_IRQ_H
#define RELIFT_TICALC68_IRQ_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalc68_irq_state {
    uint8_t pending;
    uint8_t ctl;
    uint8_t counter;
    uint8_t start;
    bool reload_next;
    bool inhibit;
    bool halted;
    uint8_t wake;
    uint64_t osc_acc;
    uint32_t l1_acc, l3_acc, t_acc;
} ticalc68_irq_state;

/** @brief The device. */
typedef struct ticalc68_irq {
    unsigned hw;
    ticalc68_irq_state s;
} ticalc68_irq;

/** @brief Power on: nothing pending, the timer at its reset value. */
void ticalc68_irq_init(ticalc68_irq *q, unsigned hw);
/** @brief Runs over CPU clocks; misc is port 70001F. Returns the OSC2 ticks that passed. */
uint64_t ticalc68_irq_advance(ticalc68_irq *q, uint64_t cycles, uint8_t misc);
/** @brief Port 600015 read. */
uint8_t ticalc68_irq_ctl_read(const ticalc68_irq *q);
/** @brief Port 600015 write. */
void ticalc68_irq_ctl_write(ticalc68_irq *q, uint8_t value);
/** @brief Port 600017 read. */
uint8_t ticalc68_irq_timer_read(const ticalc68_irq *q);
/** @brief Port 600017 write. */
void ticalc68_irq_timer_write(ticalc68_irq *q, uint8_t value);
/** @brief Port 600005 write: stops the CPU until a listed level or level 6 is pending. */
void ticalc68_irq_halt(ticalc68_irq *q, uint8_t wake_mask);
/** @brief Whether the CPU clock is stopped. */
bool ticalc68_irq_halted(const ticalc68_irq *q);
/** @brief Sets the inhibit flag from port 70001F. */
void ticalc68_irq_set_misc(ticalc68_irq *q, uint8_t misc);
/** @brief A device raises a level (1 to 7); wakes the CPU when the level may. */
void ticalc68_irq_raise(ticalc68_irq *q, unsigned level);
/** @brief A device drops a level. */
void ticalc68_irq_clear(ticalc68_irq *q, unsigned level);
/** @brief The highest pending level, 0 when none. */
unsigned ticalc68_irq_level(const ticalc68_irq *q);
/** @brief The CPU takes level: clears the edge sources (1, 3, 5, 7). */
void ticalc68_irq_take(ticalc68_irq *q, unsigned level);

#endif
