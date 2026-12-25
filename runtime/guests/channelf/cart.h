/**
 * @file cart.h
 * @brief Channel F cartridge boards: plain ROM from 0x0800, ROM with 2 KiB
 * of RAM at 0x2800-0x2FFF behind a 3853, ROM with a 1024 x 1 bit 2102 RAM
 * on I/O ports 0x20/0x21 or 0x24/0x25, and the 256 KiB multicart whose bank
 * register is loaded by writes to 0x3000.
 *
 * The 2102 latch protocol and the multicart bank layout are ported from
 * MAME's src/devices/bus/chanf/rom.cpp (BSD-3-Clause, Fabio Priuli, after
 * Sean Riddle's notes); see NOTICE. The 2102's first port: a write latches
 * bit 0 read/write, bits 1 and 2 address bits 3 and 2, bit 3 the data bit
 * (written when bit 0 is set); a read gives the latch with the stored bit
 * in bit 7 while in read mode. The second port latches the other address
 * bits. The multicart maps 8 KiB from 0x0800: bank bits 0-4 pick 8 KiB of
 * the image and bit 5 adds 4 KiB.
 */
#ifndef RELIFT_CHANNELF_CART_H
#define RELIFT_CHANNELF_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Where cartridge ROM starts. */
#define CHANNELF_CART_BASE 0x0800u
/** @brief The 3853 boards' RAM. */
#define CHANNELF_RAM_BASE 0x2800u
#define CHANNELF_RAM_SIZE 0x0800u
/** @brief Writes here load the multicart's bank register. */
#define CHANNELF_BANK_ADDR 0x3000u
/** @brief The multicart image size. */
#define CHANNELF_MULTI_SIZE 0x40000u
/** @brief The multicart's window from CHANNELF_CART_BASE. */
#define CHANNELF_MULTI_WINDOW 0x2000u

/** @brief The boards, as guests/channelf/formats names them. */
typedef enum channelf_board {
    CHANNELF_BOARD_ROM = 0,
    CHANNELF_BOARD_RAM3853,
    CHANNELF_BOARD_RAM2102_20,
    CHANNELF_BOARD_RAM2102_24,
    CHANNELF_BOARD_MULTI
} channelf_board;

/** @brief The 2102 bit RAM behind its two latches. */
typedef struct channelf_2102 {
    uint8_t latch[2];
    uint16_t addr_latch;
    uint16_t addr;
    uint8_t read_write;
    uint8_t data0;
    /** @brief One bit per address, in bit 0 of each byte. */
    uint8_t bits[1024];
} channelf_2102;

/** @brief Whether board carries a 3853 (its RAM, vector and timer). */
bool channelf_board_has_3853(channelf_board board);
/** @brief The first of board's two 2102 ports, or 0 when it has none. */
uint8_t channelf_board_2102_port(channelf_board board);

/** @brief Power on: latches and address 0. The RAM keeps its bits. */
void channelf_2102_reset(channelf_2102 *r);
/** @brief Reads port offset (0 or 1). */
uint8_t channelf_2102_read(channelf_2102 *r, uint8_t offset);
/** @brief Writes port offset (0 or 1). */
void channelf_2102_write(channelf_2102 *r, uint8_t offset, uint8_t data);

/** @brief The multicart image offset of window byte off (0 to CHANNELF_MULTI_WINDOW - 1) for bank register value bank. */
size_t channelf_multi_offset(uint8_t bank, uint16_t off);

#endif
