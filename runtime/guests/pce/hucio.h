/**
 * @file hucio.h
 * @brief The HuC6280's on-chip timer, its interrupt controller and the
 * joypad port.
 *
 * Timer: a 7-bit down counter stepped every PCE_TIMER_DIVIDER master
 * clocks (1024 cycles at 7.16 MHz) while enabled; on an underflow it
 * reloads and raises the TIMER line, which stays up until a write to
 * $1403. Interrupt controller: $1402 holds the disable bits (bit 0 IRQ2,
 * 1 IRQ1, 2 TIMER), $1403 reads the raw lines. Joypad: $1000 writes SEL
 * (bit 0) and CLR (bit 1); reads give four button lines for the selected
 * half, through a multitap of up to five pads when one is plugged in.
 */
#ifndef RELIFT_PCE_HUCIO_H
#define RELIFT_PCE_HUCIO_H

#include <stdint.h>

/** @brief Bits of $1402 and $1403. */
enum { PCE_IRQ_IRQ2 = 1u << 0, PCE_IRQ_IRQ1 = 1u << 1, PCE_IRQ_TIMER = 1u << 2 };

/** @brief Pad buttons, as bits of pce_pad.buttons (set = pressed). */
enum {
    PCE_PAD_I = 1u << 0,
    PCE_PAD_II = 1u << 1,
    PCE_PAD_SELECT = 1u << 2,
    PCE_PAD_RUN = 1u << 3,
    PCE_PAD_UP = 1u << 4,
    PCE_PAD_RIGHT = 1u << 5,
    PCE_PAD_DOWN = 1u << 6,
    PCE_PAD_LEFT = 1u << 7,
};

/** @brief The timer. */
typedef struct pce_timer {
    uint8_t enable, reload, value, line;
    /** @brief The master clock of the next count. */
    uint64_t next;
} pce_timer;

/** @brief Starts the timer stopped. */
void pce_timer_reset(pce_timer *t);
/** @brief Runs every count due by master clock now. */
void pce_timer_run(pce_timer *t, uint64_t now);
/** @brief Reads $0C00: the counter in bits 0-6, latch's bit 7. */
uint8_t pce_timer_read(pce_timer *t, uint64_t now, uint8_t latch);
/** @brief Writes $0C00 (a even: reload) or $0C01 (bit 0 starts or stops). */
void pce_timer_write(pce_timer *t, uint64_t now, uint8_t a, uint8_t data);
/** @brief The master clock at which the next underflow raises the line, or UINT64_MAX. */
uint64_t pce_timer_next_irq(const pce_timer *t);

/** @brief The joypad port: one pad, or a multitap of five. */
typedef struct pce_pad {
    uint8_t buttons[5];
    uint8_t multitap;
    uint8_t sel, clr, counter;
    /** @brief 1 for a Japanese PC Engine (bit 6 of $1000 set), 0 for a TurboGrafx-16. */
    uint8_t japan;
    /** @brief Whether a CD-ROM unit is attached (bit 7 of $1000 clear). */
    uint8_t cd;
} pce_pad;

/** @brief Starts the port with nothing pressed. */
void pce_pad_reset(pce_pad *p, int multitap);
/** @brief Writes $1000. */
void pce_pad_write(pce_pad *p, uint8_t data);
/** @brief Reads $1000. */
uint8_t pce_pad_read(const pce_pad *p);

#endif
