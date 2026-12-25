/**
 * @file cart.c
 * @brief The Channel F boards' 2102 bit RAM and multicart bank layout.
 *
 * Ported from MAME src/devices/bus/chanf/rom.cpp, BSD-3-Clause,
 * copyright-holders Fabio Priuli. The license text is in NOTICE.
 */
#include "cart.h"

#include <string.h>

bool channelf_board_has_3853(channelf_board board)
{
    return board == CHANNELF_BOARD_RAM3853 || board == CHANNELF_BOARD_MULTI;
}

uint8_t channelf_board_2102_port(channelf_board board)
{
    if (board == CHANNELF_BOARD_RAM2102_20)
        return 0x20u;
    if (board == CHANNELF_BOARD_RAM2102_24)
        return 0x24u;
    return 0;
}

void channelf_2102_reset(channelf_2102 *r)
{
    r->latch[0] = r->latch[1] = 0;
    r->addr_latch = 0;
    r->addr = 0;
    r->read_write = 0;
    r->data0 = 0;
}

uint8_t channelf_2102_read(channelf_2102 *r, uint8_t offset)
{
    if (offset & 1u)
        return r->latch[1];
    if (r->read_write == 0) {
        r->addr = r->addr_latch;
        r->data0 = r->bits[r->addr] & 1u;
        return (uint8_t)((r->latch[0] & 0x7Fu) | r->data0 << 7);
    }
    return r->latch[0];
}

static uint16_t bit(uint16_t v, unsigned n) { return (uint16_t)(v >> n & 1u); }

void channelf_2102_write(channelf_2102 *r, uint8_t offset, uint8_t data)
{
    if (offset & 1u) {
        r->latch[1] = data;
        uint16_t d = data;
        uint16_t shuffled = (uint16_t)(bit(d, 0) | bit(d, 4) << 1 | bit(d, 1) << 4 | bit(d, 2) << 5 | bit(d, 3) << 6 |
                                       bit(d, 5) << 7 | bit(d, 6) << 8 | bit(d, 7) << 9);
        r->addr_latch = (uint16_t)((r->addr_latch & 0x0Cu) | shuffled);
        return;
    }
    r->latch[0] = data;
    r->read_write = (uint8_t)(data & 1u);
    r->addr_latch = (uint16_t)((r->addr_latch & 0x3F3u) | bit(data, 2) << 2 | bit(data, 1) << 3);
    r->addr = r->addr_latch;
    r->data0 = (uint8_t)bit(data, 3);
    if (r->read_write)
        r->bits[r->addr] = r->data0;
}

size_t channelf_multi_offset(uint8_t bank, uint16_t off)
{
    return (size_t)(off & (CHANNELF_MULTI_WINDOW - 1u)) + (size_t)(bank & 0x1Fu) * 0x2000u +
           (size_t)(bank >> 5 & 1u) * 0x1000u;
}
