/**
 * @file cart.h
 * @brief Atari 400/800, XL, XE and XEGS cartridges by CAR type number (the
 * numbering of guests/a8/formats, car.rs): which ROM bytes the $8000-$9FFF
 * (RD4) and $A000-$BFFF (RD5) windows show and how accesses to the
 * cartridge control page $D500-$D5FF (CCTL) switch them.
 *
 * The behaviour of each type follows the public cartridge type
 * descriptions (the AtariWin Plus help text as quoted on AtariAge, the
 * AtariWiki cartridge page) and the Altirra Hardware Reference Manual,
 * chapter 8 (Atarimax). Schemes keyed by address switch on any CCTL access,
 * read or write; schemes keyed by data switch on writes only.
 *
 * The ROM is the caller's buffer (the guest crate hands over the parsed CAR
 * payload); it must outlive the cartridge.
 */
#ifndef RELIFT_A8_CART_H
#define RELIFT_A8_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief A 4 KB slot of the windows that no ROM drives. */
#define RL_A8_CART_OPEN (-1)
/** @brief A 4 KB slot the cartridge drives as $FF (RD5 still asserted). */
#define RL_A8_CART_FF (-2)

/** @brief Everything a save state holds (the ROM pointer is not state). */
typedef struct rl_a8_cart_state {
    uint32_t type;
    /** @brief The ROM offset each 4 KB slot of $8000-$BFFF shows, or RL_A8_CART_OPEN / RL_A8_CART_FF. */
    int32_t slot[4];
    /** @brief The address mask within each slot (smaller ROMs repeat). */
    uint16_t mask[4];
    /** @brief The switchable bank, the second one (Bounty Bob), and whether the cartridge is enabled. */
    uint32_t bank;
    uint32_t bank2;
    bool on;
    /** @brief Type 3: $A000-$AFFF reads $FF. */
    bool low_ff;
} rl_a8_cart_state;

/** @brief The cartridge. */
typedef struct rl_a8_cart {
    rl_a8_cart_state s;
    const uint8_t *rom;
    size_t size;
} rl_a8_cart;

/**
 * @brief Inserts rom (size bytes) as CAR type; false (and an empty slot)
 * when the type is not one this runtime banks or size does not fit it. The
 * cartridge powers on in its first bank.
 */
bool rl_a8_cart_insert(rl_a8_cart *c, uint32_t type, const uint8_t *rom, size_t size);
/** @brief Empties the slot. */
void rl_a8_cart_eject(rl_a8_cart *c);
/** @brief Whether type is a type this runtime banks. */
bool rl_a8_cart_supported(uint32_t type);
/** @brief Power-on state of the inserted cartridge. */
void rl_a8_cart_power_on(rl_a8_cart *c);
/** @brief Whether the cartridge drives $8000-$9FFF (RD4). */
bool rl_a8_cart_rd4(const rl_a8_cart *c);
/** @brief Whether the cartridge drives $A000-$BFFF (RD5; XL/XE TRIG3). */
bool rl_a8_cart_rd5(const rl_a8_cart *c);
/** @brief Whether the cartridge drives addr ($8000-$BFFF). */
bool rl_a8_cart_drives(const rl_a8_cart *c, uint16_t addr);
/** @brief The byte at addr ($8000-$BFFF) with no side effect; open slots return bus. */
uint8_t rl_a8_cart_peek(const rl_a8_cart *c, uint16_t addr, uint8_t bus);
/** @brief A CPU read of addr ($8000-$BFFF): Bounty Bob switches on reads of its bank registers. */
uint8_t rl_a8_cart_read(rl_a8_cart *c, uint16_t addr, uint8_t bus);
/** @brief A CPU write to addr ($8000-$BFFF): ROM ignores it, Bounty Bob switches. */
void rl_a8_cart_write(rl_a8_cart *c, uint16_t addr, uint8_t data);
/** @brief A CPU read of CCTL offset addr (bits 0-7): address-keyed schemes switch; the result is bus. */
uint8_t rl_a8_cart_cctl_read(rl_a8_cart *c, uint8_t addr, uint8_t bus);
/** @brief A CPU write of data to CCTL offset addr (bits 0-7). */
void rl_a8_cart_cctl_write(rl_a8_cart *c, uint8_t addr, uint8_t data);

#endif
