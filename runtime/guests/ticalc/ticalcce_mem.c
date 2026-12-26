/**
 * @file ticalcce_mem.c
 * @brief The TI-84 Plus CE memory map; see ticalcce_mem.h.
 */
#include "ticalcce_mem.h"

#include <string.h>

void ticalcce_mem_init(ticalcce_mem *m, uint8_t *flash, uint8_t *ram, ticalcce_flash *ctl)
{
    m->flash = flash;
    m->ram = ram;
    m->ctl = ctl;
    memset(ram, 0, TICALCCE_RAM_SIZE);
}

static const uint16_t period[16] = {0x100, 0x1000, 0x100, 0x200, 0x1000, 0x100, 0x20, 0x100, 0x80, 0x1000, 0x80, 0x1000, 0x100, 0x80, 0x80, 0x100};

ticalcce_region ticalcce_mem_region(const ticalcce_mem *m, uint32_t addr)
{
    addr &= 0xFFFFFF;
    if (addr < 0xD00000) {
        return ticalcce_flash_map(m->ctl, addr) >= 0 ? TICALCCE_REGION_FLASH : TICALCCE_REGION_FLASH_UNMAPPED;
    }
    if (addr < 0xE00000) {
        uint32_t off = addr & 0x7FFFF;
        return off < TICALCCE_RAM_SIZE ? TICALCCE_REGION_RAM : TICALCCE_REGION_RAM_UNMAPPED;
    }
    return ticalcce_io_port(addr) >= 0 ? TICALCCE_REGION_IO : TICALCCE_REGION_IO_UNMAPPED;
}

uint8_t ticalcce_mem_read(ticalcce_mem *m, uint32_t addr, unsigned *wait)
{
    addr &= 0xFFFFFF;
    unsigned w;
    uint8_t v = 0;
    if (addr < 0xD00000) {
        w = ticalcce_flash_read_waits(m->ctl, addr);
        ticalcce_flash_note_read(m->ctl);
        int32_t phys = ticalcce_flash_map(m->ctl, addr);
        if (phys >= 0)
            v = m->flash[phys];
    } else if (addr < 0xE00000) {
        w = 3;
        uint32_t off = addr & 0x7FFFF;
        if (off < TICALCCE_RAM_SIZE)
            v = m->ram[off];
    } else {
        w = ticalcce_io_wait(addr);
    }
    if (wait)
        *wait = w;
    return v;
}

void ticalcce_mem_write(ticalcce_mem *m, uint32_t addr, uint8_t value, bool flash_unlocked, unsigned *wait)
{
    addr &= 0xFFFFFF;
    unsigned w;
    if (addr < 0xD00000) {
        w = ticalcce_flash_read_waits(m->ctl, addr);
        ticalcce_flash_cycle(m->ctl, m->flash, addr, value, flash_unlocked);
    } else if (addr < 0xE00000) {
        w = 1;
        uint32_t off = addr & 0x7FFFF;
        if (off < TICALCCE_RAM_SIZE)
            m->ram[off] = value;
    } else {
        w = ticalcce_io_wait(addr);
    }
    if (wait)
        *wait = w;
}

int32_t ticalcce_io_port(uint32_t addr)
{
    addr &= 0xFFFFFF;
    unsigned block;
    if (addr >= 0xE00000 && addr < 0xE40000)
        block = (addr >> 16) - 0xE0 + 1;
    else if (addr >= 0xF00000 && addr < 0xFB0000)
        block = (addr >> 16) - 0xF0 + 5;
    else
        return -1;
    unsigned off = addr & 0xFFFF & (period[block] - 1u);
    return (int32_t)(block << 12 | off);
}

unsigned ticalcce_io_wait(uint32_t addr)
{
    addr &= 0xFFFFFF;
    if (addr >= 0xFF0000)
        return 1;
    if (addr >= 0xF00000 && addr < 0xFB0000)
        return 2;
    if (addr >= 0xE20000 && addr < 0xE30000)
        return 3;
    if (addr >= 0xE30000 && addr < 0xE40000)
        return 2;
    return 1;
}

uint16_t ticalcce_port_fold(uint16_t port)
{
    unsigned block = port >> 12;
    if (block == 0)
        return port & 0xFF;
    return (uint16_t)(block << 12 | (port & (period[block] - 1u)));
}
