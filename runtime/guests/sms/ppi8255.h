/**
 * @file ppi8255.h
 * @brief The Intel 8255 PPI of the MSX in mode 0, at ports 0xA8 to 0xAB: port A
 * is the primary slot select, port B reads one row of the keyboard matrix,
 * port C carries the matrix row number (bits 0-3), the cassette motor (bit 4,
 * low is on), the cassette output (bit 5), the caps lock lamp (bit 6, low is
 * lit) and the key click (bit 7), and the control port sets the directions or
 * sets and resets one bit of port C.
 *
 * The matrix has 11 rows of 8 keys; a pressed key reads as a 0 bit. Rows 11 to
 * 15 are not wired and read 0xFF. Nothing here keeps time.
 */
#ifndef RELIFT_SMS_PPI8255_H
#define RELIFT_SMS_PPI8255_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Keyboard matrix rows. */
#define SMS_PPI_ROWS 11u

/** @brief The 8255 and the keyboard behind it. */
typedef struct sms_ppi {
    /** @brief Output latches of ports A, B and C. */
    uint8_t latch[3];
    /** @brief Control word of the last mode set; bit 7 is always 1. */
    uint8_t control;
    /** @brief Pressed keys: bit n of row r set when key (r, n) is down. */
    uint8_t pressed[SMS_PPI_ROWS];
    /** @brief Called when port C bit 7 changes, with the new level (may be NULL). */
    void (*click)(void *user, bool level);
    void *user;
} sms_ppi;

/** @brief Power on: every port an input with its latch 0, no key down; the click callback is kept. */
void sms_ppi_reset(sms_ppi *p);
/** @brief Sets the key click callback. */
void sms_ppi_set_click(sms_ppi *p, void (*click)(void *, bool), void *user);
/** @brief Writes port 0 (A), 1 (B), 2 (C) or 3 (control). */
void sms_ppi_write(sms_ppi *p, unsigned port, uint8_t data);
/** @brief Reads port 0 (A), 1 (B), 2 (C) or 3 (control: 0xFF). */
uint8_t sms_ppi_read(const sms_ppi *p, unsigned port);
/** @brief Presses or releases the key at row (0-10), column (0-7). */
void sms_ppi_key(sms_ppi *p, unsigned row, unsigned column, bool down);
/** @brief The primary slot register: port A as the CPU wrote it. */
uint8_t sms_ppi_slot_select(const sms_ppi *p);
/** @brief The cassette motor relay (port C bit 4 low). */
bool sms_ppi_motor(const sms_ppi *p);
/** @brief The cassette output level (port C bit 5). */
bool sms_ppi_cassette_out(const sms_ppi *p);
/** @brief The caps lock lamp (port C bit 6 low). */
bool sms_ppi_caps_led(const sms_ppi *p);
/** @brief The key click level (port C bit 7). */
bool sms_ppi_click_level(const sms_ppi *p);

#endif
