/**
 * @file ticalc_irq.h
 * @brief Interrupt mask, sources and the two hardware timers of the Z80 TI
 * calculators.
 *
 * Facts: WikiTI 83Plus:Ports:03 (mask), :04 (read: sources, ON key level in
 * bit 3; write: timer speed), :02 (write: acknowledge, not on the TI-83
 * Plus). The first timer fires at 560, 248, 170 or 118 Hz on the TI-83 Plus
 * and at 32768 / (64 + 80 i) Hz on the other models (i is port 04 bits 1-2,
 * the crystal being 32768 Hz); the second timer runs at twice that (the
 * table lists 1120, 497, 344, 236 Hz and 1024, 455.11, 292.57, 215.58 Hz).
 * On the TI-83 Plus the timers count CPU T-states at the 6 MHz clock, on
 * the others crystal ticks.
 *
 * A source sets its pending bit only while its mask bit is set, writing 0
 * to a mask bit clears the pending bit, and the interrupt line is high
 * while any bit is pending (z80e, see NOTICE). The crystal timers keep
 * their own flags in ticalc_ctimer; the machine ORs them in.
 */
#ifndef RELIFT_TICALC_IRQ_H
#define RELIFT_TICALC_IRQ_H

#include "ticalc_model.h"

/** @brief Source bits of ports 03 and 04. */
enum {
    TICALC_IRQ_ON = 0x01,
    TICALC_IRQ_TIMER1 = 0x02,
    TICALC_IRQ_TIMER2 = 0x04,
    TICALC_IRQ_LINK = 0x10
};

/** @brief Everything a save state holds. */
typedef struct ticalc_irq_state {
    uint8_t mask;
    uint8_t low_power;
    uint8_t pending;
    bool on_pressed;
    uint8_t speed;
    uint64_t acc1, acc2;
} ticalc_irq_state;

/** @brief The device. */
typedef struct ticalc_irq {
    ticalc_model model;
    ticalc_irq_state s;
} ticalc_irq;

/** @brief Power on: nothing enabled or pending, ON key released, timer speed 0. */
void ticalc_irq_init(ticalc_irq *q, ticalc_model model);
/** @brief Runs the timers over cpu T-states and crystal ticks (the model picks the one it counts). */
void ticalc_irq_advance(ticalc_irq *q, uint64_t cpu, uint64_t crystal);
/** @brief Port 03 read. */
uint8_t ticalc_irq_read_mask(const ticalc_irq *q);
/** @brief Port 03 write. */
void ticalc_irq_write_mask(ticalc_irq *q, uint8_t value);
/** @brief Port 04 read, without the crystal timer bits. */
uint8_t ticalc_irq_read_status(const ticalc_irq *q);
/** @brief Port 04 write: the timer speed (bits 1-2; the map mode is the memory device's). */
void ticalc_irq_write_control(ticalc_irq *q, uint8_t value);
/** @brief Port 02 write: a 0 in bit 0, 1, 2 or 4 acknowledges that source (not on the TI-83 Plus). */
void ticalc_irq_write_ack(ticalc_irq *q, uint8_t value);
/** @brief The ON key goes down or up. */
void ticalc_irq_set_on(ticalc_irq *q, bool pressed);
/** @brief The link port saw activity. */
void ticalc_irq_link_event(ticalc_irq *q);
/** @brief Clears the link source (the link assist was served). */
void ticalc_irq_link_clear(ticalc_irq *q);
/** @brief Whether any source is pending. */
bool ticalc_irq_line(const ticalc_irq *q);

#endif
