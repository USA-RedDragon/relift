/**
 * @file cart.h
 * @brief The Odyssey 2 / Videopac cartridge boards, as the 8048 sees them:
 * two program windows (0x0400-0x0BFF and 0x0C00-0x0FFF of program space),
 * the P1 and P2 bits each board decodes, and the external data bus (MOVX)
 * the latch and data boards use. The board names are guests/odyssey2/formats'.
 *
 * Ported from MAME's src/devices/bus/odyssey2/rom.cpp, ktaa.cpp, rally.cpp
 * and 4in1.cpp (BSD-3-Clause, see NOTICE).
 */
#ifndef RELIFT_ODYSSEY2_CART_H
#define RELIFT_ODYSSEY2_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The boards. */
typedef enum o2_board {
    /** @brief 1 to 8 KiB in 2 KiB pages picked by P1 bits 0 and 1; smaller images mirror. */
    O2_BOARD_STANDARD = 0,
    /** @brief 12 KiB in 3 KiB pages picked by P1 bits 0 and 1. */
    O2_BOARD_PAGE3K,
    /** @brief 16 KiB: a page latch loaded by a MOVX write with A7 set while P1 bit 4 is low; P1 bit 0 forces the last page. */
    O2_BOARD_LATCH16K,
    /** @brief 4 KiB fixed program; while P1 bit 1 is high a MOVX read gives the byte at P2's low nibble times 256 plus the address. */
    O2_BOARD_P2DATA
} o2_board;

/** @brief The cartridge. */
typedef struct o2_cart {
    o2_board board;
    const uint8_t *rom;
    size_t len;
    /** @brief P1 bits 0, 1 and 4 and P2 bits 0-3, as the slot passes them. */
    uint8_t p1, p2;
    uint8_t latch;
} o2_cart;

/** @brief Whether board takes an image of len bytes. */
bool o2_cart_takes(o2_board board, size_t len);
/** @brief Starts the cartridge; returns 0, or -1 when the board does not take the image. */
int o2_cart_init(o2_cart *c, o2_board board, const uint8_t *rom, size_t len);
/** @brief The byte at program address addr (0x0400 to 0x0FFF). */
uint8_t o2_cart_rom(const o2_cart *c, uint16_t addr);
/** @brief The page the board maps now, numbered as discovery's sources: 0 for a board of one page. */
uint32_t o2_cart_page(const o2_cart *c);
/** @brief The slot's P1 write (bits 0, 1 and 4 reach the cartridge). */
void o2_cart_p1(o2_cart *c, uint8_t p1);
/** @brief The slot's P2 write (bits 0-3 reach the cartridge). */
void o2_cart_p2(o2_cart *c, uint8_t p2);
/** @brief A MOVX read through the cartridge (0xFF when it drives nothing). */
uint8_t o2_cart_io_read(const o2_cart *c, uint8_t addr);
/** @brief A MOVX write the cartridge sees (only while P1 bit 6 is low). */
void o2_cart_io_write(o2_cart *c, uint8_t addr, uint8_t value);

#endif
