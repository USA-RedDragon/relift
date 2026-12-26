/**
 * @file boards.h
 * @brief What the boards share (cart.c registers them by iNES mapper number): ares'
 * ROM and RAM addressing, and the board clock that follows the CPU and the picture unit.
 */
#ifndef RELIFT_NES_BOARDS_H
#define RELIFT_NES_BOARDS_H

#include "cart.h"

/** @brief ares' Memory::mirror: where address lands in a memory of size bytes (not a power of two) that ares fills by mirroring. */
static inline uint32_t rl_nes_board_mirror(uint32_t address, uint32_t size)
{
    if (size == 0)
        return 0;
    uint32_t base = 0;
    uint32_t mask = 1u << 31;
    while (address >= size) {
        while (!(address & mask))
            mask >>= 1;
        address -= mask;
        if (size > mask) {
            size -= mask;
            base += mask;
        }
        mask >>= 1;
    }
    return base + address;
}

static inline uint32_t rl_nes_board_round(uint32_t size)
{
    uint32_t r = 1;
    while (r < size)
        r <<= 1;
    return r;
}

/** @brief Memory::Readable::read of ares: address is masked to the memory rounded up to a power of two, then mirrored into size. */
static inline uint8_t rl_nes_board_rom_read(const uint8_t *data, size_t size, uint32_t address)
{
    uint32_t a = address & (rl_nes_board_round((uint32_t)size) - 1u);
    if (a >= size)
        a = rl_nes_board_mirror(a, (uint32_t)size);
    return data[a];
}

/** @brief The index of address in a RAM of size bytes (a power of two, as the boards need). */
static inline uint32_t rl_nes_board_ram_index(size_t size, uint32_t address) { return address & ((uint32_t)size - 1u); }

static inline bool rl_nes_board_pow2(size_t size) { return size && !(size & (size - 1)); }

/** @brief The CPU cycle the picture unit is at, for a board clocked by CPU cycles: the one in which its current dot completes. */
static inline uint64_t rl_nes_board_ppu_cycle(const rl_nes_cart *c, uint64_t fallback)
{
    if (!c->ppu)
        return fallback;
    uint64_t d = c->ppu->dots * c->ppu->ppu_divider;
    return (d + c->ppu->cpu_divider - 1u) / c->ppu->cpu_divider;
}

bool rl_nes_board_uxrom_make(rl_nes_cart *c);
bool rl_nes_board_cnrom_make(rl_nes_cart *c);
bool rl_nes_board_axrom_make(rl_nes_cart *c);
bool rl_nes_board_sxrom_make(rl_nes_cart *c);
bool rl_nes_board_txrom_make(rl_nes_cart *c);

#endif
