/**
 * @file cart.c
 * @brief The cartridge boards. Ported from MAME's bus/odyssey2 rom.cpp,
 * ktaa.cpp, rally.cpp and 4in1.cpp (BSD-3-Clause, copyright Wilbert Pol,
 * Fabio Priuli, hap; see NOTICE).
 */
#include "cart.h"

#include <string.h>

static bool pow2(size_t n) { return n && !(n & (n - 1u)); }

bool o2_cart_takes(o2_board board, size_t len)
{
    switch (board) {
    case O2_BOARD_STANDARD: return pow2(len) && len >= 0x400u && len <= 0x2000u;
    case O2_BOARD_PAGE3K: return len == 0x3000u;
    case O2_BOARD_LATCH16K: return len == 0x4000u;
    case O2_BOARD_P2DATA: return len == 0x1000u;
    default: return false;
    }
}

int o2_cart_init(o2_cart *c, o2_board board, const uint8_t *rom, size_t len)
{
    if (!rom || !o2_cart_takes(board, len))
        return -1;
    memset(c, 0, sizeof *c);
    c->board = board;
    c->rom = rom;
    c->len = len;
    return 0;
}

static uint8_t window(const o2_cart *c, uint16_t off)
{
    switch (c->board) {
    case O2_BOARD_STANDARD: return c->rom[((size_t)off + (size_t)(c->p1 & 3u) * 0x800u) & (c->len - 1u)];
    case O2_BOARD_PAGE3K: return c->rom[(size_t)off + (size_t)(c->p1 & 3u) * 0xC00u];
    case O2_BOARD_LATCH16K: {
        unsigned bank = (c->p1 & 1u) ? 0xFFu : c->latch;
        return c->rom[((size_t)off + (size_t)bank * 0x800u) & (c->len - 1u)];
    }
    default: return 0xFF;
    }
}

uint8_t o2_cart_rom(const o2_cart *c, uint16_t addr)
{
    if (addr < 0x0400u || addr > 0x0FFFu)
        return 0xFF;
    if (c->board == O2_BOARD_P2DATA)
        return c->rom[addr];
    if (addr < 0x0C00u)
        return window(c, (uint16_t)(addr - 0x0400u));
    uint16_t off = (uint16_t)(addr - 0x0C00u);
    return window(c, (uint16_t)(off + (c->board == O2_BOARD_PAGE3K ? 0x800u : 0x400u)));
}

uint32_t o2_cart_page(const o2_cart *c)
{
    size_t size = c->board == O2_BOARD_PAGE3K ? 0xC00u : c->board == O2_BOARD_P2DATA ? 0x1000u : 0x800u;
    uint32_t n = (uint32_t)((c->len + size - 1u) / size);
    if (n <= 1u || c->board == O2_BOARD_P2DATA)
        return 0;
    switch (c->board) {
    case O2_BOARD_STANDARD: return (uint32_t)(c->p1 & 3u) & (n - 1u);
    case O2_BOARD_PAGE3K: return c->p1 & 3u;
    case O2_BOARD_LATCH16K: return (c->p1 & 1u) ? n - 1u : (uint32_t)c->latch & (n - 1u);
    default: return 0;
    }
}

void o2_cart_p1(o2_cart *c, uint8_t p1) { c->p1 = (uint8_t)(p1 & 0x13u); }

void o2_cart_p2(o2_cart *c, uint8_t p2) { c->p2 = (uint8_t)(p2 & 0x0Fu); }

uint8_t o2_cart_io_read(const o2_cart *c, uint8_t addr)
{
    if (c->board == O2_BOARD_P2DATA && (c->p1 & 2u))
        return c->rom[(size_t)c->p2 << 8 | addr];
    return 0xFF;
}

void o2_cart_io_write(o2_cart *c, uint8_t addr, uint8_t value)
{
    if (c->board == O2_BOARD_LATCH16K && (addr & 0x80u) && !(c->p1 & 0x10u))
        c->latch = value;
}
