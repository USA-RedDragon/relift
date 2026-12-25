/**
 * @file ay.h
 * @brief The Vectrex's AY-3-8912 in catch-up timing. The tone, noise,
 * envelope and mixer core is emu2149 (MIT, runtime/third_party/emu2149); this
 * file adds the 1.5 MHz clock, the register file the Vectrex sees (register 7
 * with its port direction bits, the single I/O port A that reads the eight
 * controller buttons), the bus-control sequence and the sample buffer.
 *
 * Time is in CPU clocks (1.5 MHz, the chip's clock too, counted from reset).
 * The chip makes one sample every 8 clocks; sample k is complete at clock 8k.
 * A bus cycle at clock t first catches the chip up, so a write is heard by
 * the samples completed after t only.
 *
 * The bus is the VIA's port A with BC1 on PB3 and BDIR on PB4: BDIR and BC1
 * high latch the register number from the bus, BDIR alone writes the selected
 * register from the bus, BC1 alone reads it onto the bus.
 */
#ifndef RELIFT_VECTREX_AY_H
#define RELIFT_VECTREX_AY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emu2149.h"

/** @brief CPU clocks per sample. */
#define VECTREX_AY_DIV 8u
/** @brief Samples the buffer holds before it drops the oldest. */
#define VECTREX_AY_BUF 2048u

/** @brief One sample: each channel's output (0 to 0xFF0) and their sum. */
typedef struct vectrex_ay_sample {
    uint16_t ch[3];
    uint16_t mix;
} vectrex_ay_sample;

/** @brief Everything a save state holds. */
typedef struct vectrex_ay_state {
    PSG psg;
    uint8_t mixer;
    uint8_t port_b;
    uint8_t reg;
    uint64_t samples;
} vectrex_ay_state;

/** @brief The device. */
typedef struct vectrex_ay {
    vectrex_ay_state s;
    /** @brief Reads I/O port A (register 14); NULL reads 0xFF. */
    uint8_t (*read_port)(void *user);
    void *user;
    vectrex_ay_sample buf[VECTREX_AY_BUF];
    size_t head;
    size_t count;
    uint64_t dropped;
} vectrex_ay;

/** @brief Power on: silent, clock 0, empty buffer; the port callback is kept. */
void vectrex_ay_reset(vectrex_ay *a);
/** @brief Sets the I/O port A read callback (may be NULL). */
void vectrex_ay_set_port(vectrex_ay *a, uint8_t (*read_port)(void *), void *user);
/** @brief Makes every sample completed by clock until. */
void vectrex_ay_catch_up(vectrex_ay *a, uint64_t until);
/** @brief Catches up to clock time, then latches the register number (low 4 bits of data). */
void vectrex_ay_latch(vectrex_ay *a, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then writes the latched register. */
void vectrex_ay_write(vectrex_ay *a, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then reads the latched register. */
uint8_t vectrex_ay_read(vectrex_ay *a, uint64_t time);
/** @brief The clock at which the next sample completes. */
uint64_t vectrex_ay_next(const vectrex_ay *a);
/** @brief Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t vectrex_ay_drain(vectrex_ay *a, vectrex_ay_sample *out, size_t max);

#endif
