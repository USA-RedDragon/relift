/**
 * @file bus.c
 * @brief The 68000 and Z80 memory maps and their arbitration.
 *
 * Ported from ares (md/bus/inline.hpp, md/cpu/io.cpp, md/apu/apu.cpp,
 * md/apu/apu.hpp, md/apu/bus.cpp, md/cartridge/board/standard.cpp and
 * md/cartridge/board/banked.cpp), with the per-access address decode
 * replaced by a 64 KiB page table and the scheduler's waits by counters
 * the machine charges. It carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "bus.h"

#include <string.h>

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static bool expansion_boots(const md_bus *b)
{
    return b->cart.ssf_extended ? b->cart_swapped : b->exp && b->exp->boot;
}

typedef struct eeprom_wires {
    uint32_t read_start, write_start, window_size;
    uint8_t clock, input, output;
} eeprom_wires;

static const eeprom_wires eeprom_boards[] = {
    [MD_EEPROM_WIRE_01] = {0x200000, 0x200000, 0x200000, 1, 0, 0},
    [MD_EEPROM_WIRE_67] = {0x200000, 0x200000, 0x200000, 6, 7, 7},
    [MD_EEPROM_WIRE_READ1] = {0x200000, 0x200000, 0x200000, 1, 0, 1},
    [MD_EEPROM_WIRE_SPLIT] = {0x200000, 0x200000, 0x100000, 8, 0, 0},
    [MD_EEPROM_WIRE_SEPARATE] = {0x380000, 0x300000, 0x080000, 1, 0, 7},
};

static const eeprom_wires *eeprom_wiring(const md_bus *b)
{
    if (!b->eeprom.data)
        return NULL;
    return &eeprom_boards[b->cart.eeprom->wiring];
}

static bool sram_overlaps(const md_bus *b, uint32_t lo, uint32_t hi)
{
    const md_cart *c = &b->cart;
    return !c->eeprom && !c->spi_eeprom && c->sram && c->sram_size && c->sram_lanes != MD_SRAM_NONE &&
           c->sram_start <= hi && c->sram_end >= lo;
}

static md_page cart_page(const md_bus *b, unsigned p)
{
    md_page pg = {MD_PAGE_CART, NULL};
    uint32_t lo = (uint32_t)p << 16;
    if (b->tmss && !b->tmss_rom_enable && b->tmss_rom)
        return pg;
    const eeprom_wires *wires = eeprom_wiring(b);
    if (b->cart.ssf_extended || sram_overlaps(b, lo, lo + 0xFFFFu) ||
        (wires && ((lo >= wires->read_start && lo - wires->read_start < wires->window_size) ||
                   (lo >= wires->write_start && lo - wires->write_start < wires->window_size))))
        return pg;
    uint16_t bank = b->bank[p >> 3];
    if (bank == MD_BANK_NONE)
        return b->cart.ssf2 ? pg : (md_page){MD_PAGE_OPEN, NULL};
    uint32_t off = (uint32_t)bank << 19 | (lo & 0x7FFFFu);
    if (b->cart.rom && off + 0x10000u <= b->cart.rom_size)
        return (md_page){MD_PAGE_ROM, b->cart.rom + off};
    return pg;
}

static void map_pages(md_bus *b)
{
    bool boot = expansion_boots(b);
    for (unsigned p = 0; p < 256; p++) {
        md_page pg = {MD_PAGE_OPEN, NULL};
        if (p < 0x40)
            pg = boot ? (md_page){MD_PAGE_EXP, NULL} : cart_page(b, p);
        else if (p < 0x80)
            pg.kind = b->exp && !boot ? MD_PAGE_EXP : MD_PAGE_CART;
        else if (p < 0xA0)
            pg.kind = MD_PAGE_CART;
        else if (p == 0xA0)
            pg.kind = MD_PAGE_Z80;
        else if (p < 0xC0)
            pg.kind = MD_PAGE_IO;
        else if (p < 0xE0)
            pg.kind = MD_PAGE_VDP;
        else
            pg.kind = MD_PAGE_RAM;
        b->page[p] = pg;
    }
}

void md_bus_reset(md_bus *b, const md_cart *cart, bool tmss)
{
    const rl_md_expansion *exp = b->exp;
    md_bus_ports ports = b->ports;
    const uint8_t *tmss_rom = b->tmss_rom;
    uint32_t tmss_rom_size = b->tmss_rom_size;
    memset(b, 0, sizeof *b);
    b->exp = exp;
    if (exp && exp->wram_written)
        exp->wram_written(exp->opaque, 0, sizeof b->ram);
    b->ports = ports;
    b->z80_div = MD_Z80_DIV;
    b->tmss_rom = tmss_rom;
    b->tmss_rom_size = tmss_rom_size;
    if (cart)
        b->cart = *cart;
    const md_eeprom_config *eeprom = b->cart.eeprom;
    if (eeprom && !b->cart.spi_eeprom && !b->cart.ssf_extended && (unsigned)eeprom->wiring < sizeof eeprom_boards / sizeof eeprom_boards[0] &&
        md_eeprom_init(&b->eeprom, eeprom->model, b->cart.sram, b->cart.sram_size)) {
        b->cart.sram_size = (uint32_t)(b->eeprom.capacity_mask + 1u);
        b->eeprom_active = eeprom->wiring != MD_EEPROM_WIRE_SPLIT;
    }
    if (b->cart.spi_eeprom && !eeprom && !b->cart.ssf_extended &&
        md_spi_eeprom_init(&b->spi, b->cart.sram, b->cart.sram_size))
        b->cart.sram_size = 0x10000u;
    for (unsigned i = 0; i < 8; i++)
        b->bank[i] = b->cart.ssf2 || b->cart.ssf_extended || b->cart.rainbow || b->cart.rom_size > (uint32_t)i << 19 ? (uint8_t)i : MD_BANK_NONE;
    b->sram_enable = false;
    b->sram_writable = !b->cart.ssf_extended;
    b->tmss = tmss;
    b->tmss_rom_enable = !tmss;
    b->tmss_vdp[0] = b->tmss_vdp[1] = !tmss;
    map_pages(b);
}

void md_bus_set_expansion(md_bus *b, const rl_md_expansion *exp)
{
    b->exp = exp;
    map_pages(b);
}

md_page_kind md_bus_page_kind(const md_bus *b, uint32_t addr) { return (md_page_kind)b->page[(addr >> 16) & 0xFFu].kind; }

bool md_bus_z80_granted(const md_bus *b) { return b->z80_res && b->z80_busreq_latch; }

bool md_bus_z80_runs(const md_bus *b) { return b->z80_res && !b->z80_busreq_latch; }

void md_bus_z80_step(md_bus *b) { b->z80_busreq_latch = b->z80_res && b->z80_busreq; }

static bool sram_visible(const md_bus *b, uint32_t addr)
{
    const md_cart *c = &b->cart;
    if (!sram_overlaps(b, addr, addr + 1u))
        return false;
    if (c->ssf2)
        return b->sram_enable;
    return b->sram_enable || b->bank[(addr >> 19) & 7u] == MD_BANK_NONE;
}

static uint32_t sram_index(const md_bus *b, uint32_t addr)
{
    const md_cart *c = &b->cart;
    uint32_t rel = addr - (c->sram_start & ~1u);
    if (c->sram_lanes == MD_SRAM_WORD)
        return (rel & ~1u) % (c->sram_size & ~1u ? c->sram_size & ~1u : 2u);
    return (rel >> 1) % c->sram_size;
}

static uint16_t rom_word(const md_bus *b, uint32_t off, uint16_t open)
{
    if (!b->cart.rom || off >= b->cart.rom_size)
        return open;
    if (b->cart.rom_size - off == 1u)
        return (uint16_t)((uint16_t)b->cart.rom[off] << 8 | (open & 0xffu));
    return be16(b->cart.rom + off);
}

static uint16_t cart_read(md_bus *b, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    const md_cart *c = &b->cart;
    if (addr < 0x400000u && b->tmss && !b->tmss_rom_enable && b->tmss_rom && b->tmss_rom_size >= 2u)
        return be16(b->tmss_rom + (addr % (b->tmss_rom_size & ~1u)));
    const eeprom_wires *wires = eeprom_wiring(b);
    if (b->eeprom_active && wires && addr >= wires->read_start && addr - wires->read_start < wires->window_size) {
        if (wires->output < 8u ? lower : upper) {
            uint16_t mask = (uint16_t)(1u << wires->output);
            return (uint16_t)((open & ~mask) | (md_eeprom_read(&b->eeprom) ? mask : 0u));
        }
        return open;
    }
    if (c->ssf_extended) {
        if (addr >= 0x800000u)
            return open;
        uint32_t slot = (addr >> 19) & 7u;
        uint32_t off = addr & 0x7FFFFu;
        if (b->bank[slot] == 31u)
            return c->sram && off < c->sram_size && c->sram_size - off >= 2u ? be16(c->sram + off) : open;
        return rom_word(b, (uint32_t)b->bank[slot] << 19 | off, open);
    }
    if (addr >= 0x400000u) {
        uint32_t off = expansion_boots(b) && addr < 0x800000u ? addr - 0x400000u : addr;
        return rom_word(b, off, open);
    }
    if (sram_visible(b, addr)) {
        uint32_t i = sram_index(b, addr);
        if (c->sram_lanes == MD_SRAM_WORD)
            return be16(c->sram + i);
        return (uint16_t)(c->sram[i] * 0x0101u);
    }
    uint16_t bank = b->bank[(addr >> 19) & 7u];
    if (bank == MD_BANK_NONE)
        return open;
    uint32_t off = (uint32_t)bank << 19 | (addr & 0x7FFFFu);
    return rom_word(b, off, c->ssf2 ? 0xFFFFu : open);
}

static void sram_write(md_bus *b, uint32_t i, uint8_t value)
{
    if (b->cart.sram[i] != value) {
        b->cart.sram[i] = value;
        b->save_dirty = true;
    }
}

static bool eeprom_write(md_bus *b, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    const eeprom_wires *wires = eeprom_wiring(b);
    if (!wires || addr < wires->write_start || addr - wires->write_start >= wires->window_size)
        return false;
    md_eeprom_wiring wiring = b->cart.eeprom->wiring;
    if (wiring == MD_EEPROM_WIRE_SPLIT && upper && lower) {
        b->eeprom_active = !(data & 1u);
        return true;
    }
    if (!b->eeprom_active || (wiring == MD_EEPROM_WIRE_SEPARATE && !(upper && lower)))
        return true;
    bool clock = b->eeprom.scl;
    bool input = b->eeprom.sda;
    if (wiring == MD_EEPROM_WIRE_READ1 || (wires->clock < 8u ? lower : upper))
        clock = ((data >> wires->clock) & 1u) != 0;
    if (wiring == MD_EEPROM_WIRE_READ1 || (wires->input < 8u ? lower : upper))
        input = ((data >> wires->input) & 1u) != 0;
    md_eeprom_lines(&b->eeprom, clock, input);
    b->save_dirty |= b->eeprom.dirty;
    b->eeprom.dirty = false;
    return true;
}

static void cart_write(md_bus *b, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    const md_cart *c = &b->cart;
    if (eeprom_write(b, addr, upper, lower, data))
        return;
    if (c->ssf_extended) {
        uint32_t base = b->cart_swapped ? 0x400000u : 0;
        if (addr < base || addr - base >= 0x400000u)
            return;
        uint32_t off = addr & 0x7FFFFu;
        if (b->bank[(addr >> 19) & 7u] == 31u && b->sram_writable && c->sram &&
            off < c->sram_size && c->sram_size - off >= 2u) {
            if (upper)
                sram_write(b, off, (uint8_t)(data >> 8));
            if (lower)
                sram_write(b, off + 1u, (uint8_t)data);
        }
        return;
    }
    if (addr >= 0x400000u || !sram_overlaps(b, addr, addr + 1u))
        return;
    if (c->ssf2 ? !b->sram_enable : !b->sram_writable)
        return;
    uint32_t i = sram_index(b, addr);
    switch (c->sram_lanes) {
    case MD_SRAM_WORD:
        if (upper)
            sram_write(b, i, (uint8_t)(data >> 8));
        if (lower)
            sram_write(b, i + 1u, (uint8_t)data);
        break;
    case MD_SRAM_EVEN:
        if (upper)
            sram_write(b, i, (uint8_t)(data >> 8));
        break;
    case MD_SRAM_ODD:
        if (lower)
            sram_write(b, i, (uint8_t)data);
        break;
    default:
        break;
    }
}

static uint8_t z80_external_read(md_bus *b, uint64_t now, uint32_t addr);
static void z80_external_write(md_bus *b, uint64_t now, uint32_t addr, uint8_t data);

static uint8_t z80_space_read(md_bus *b, uint64_t now, uint16_t addr)
{
    if (addr < 0x4000u)
        return b->zram[addr & 0x1FFFu];
    if (addr < 0x6000u)
        return b->ports.ym_read ? b->ports.ym_read(b->ports.opaque, now, addr & 3u) : 0x00u;
    if (addr >= 0x7F00u && addr < 0x8000u)
        return z80_external_read(b, now, 0xC00000u | (addr & 0xFFu));
    if (addr >= 0x8000u)
        return z80_external_read(b, now, (uint32_t)b->z80_bank << 15 | (addr & 0x7FFFu));
    return 0x00u;
}

static void z80_space_write(md_bus *b, uint64_t now, uint16_t addr, uint8_t data)
{
    if (addr < 0x4000u) {
        b->zram[addr & 0x1FFFu] = data;
    } else if (addr < 0x6000u) {
        if (b->ports.ym_write)
            b->ports.ym_write(b->ports.opaque, now, addr & 3u, data);
    } else if (addr < 0x6100u) {
        b->z80_bank = (uint16_t)(((data & 1u) << 8 | b->z80_bank >> 1) & 0x1FFu);
    } else if (addr >= 0x7F00u && addr < 0x8000u) {
        z80_external_write(b, now, 0xC00000u | (addr & 0xFFu), data);
    } else if (addr >= 0x8000u) {
        z80_external_write(b, now, (uint32_t)b->z80_bank << 15 | (addr & 0x7FFFu), data);
    }
}

static void z80_external_wait(md_bus *b, uint64_t now)
{
    uint32_t wait = MD_BUS_Z80_EXTERNAL;
    uint64_t at = now + (uint64_t)wait * b->z80_div;
    if (at < b->dma_until)
        wait += (uint32_t)((b->dma_until - at + b->z80_div - 1u) / b->z80_div);
    b->z80_wait += wait;
    b->m68k_wait += MD_BUS_Z80_STEAL;
}

static uint8_t z80_external_read(md_bus *b, uint64_t now, uint32_t addr)
{
    z80_external_wait(b, now);
    uint64_t at = now + (uint64_t)b->z80_wait * b->z80_div;
    addr &= 0xFFFFFFu;
    if (addr <= 0x9FFFFFu || (addr >= 0xA10000u && addr <= 0xA1FFFFu) || (addr >= 0xC00000u && addr <= 0xC000FFu)) {
        bool odd = addr & 1u;
        uint16_t w = md_bus_read(b, at, addr & ~1u, !odd, odd);
        return odd ? (uint8_t)w : (uint8_t)(w >> 8);
    }
    return 0xFFu;
}

static void z80_external_write(md_bus *b, uint64_t now, uint32_t addr, uint8_t data)
{
    z80_external_wait(b, now);
    uint64_t at = now + (uint64_t)b->z80_wait * b->z80_div;
    addr &= 0xFFFFFFu;
    if (addr <= 0x9FFFFFu || (addr >= 0xA10000u && addr <= 0xA1FFFFu) || (addr >= 0xC00000u && addr <= 0xC000FFu) ||
        addr >= 0xE00000u) {
        bool odd = addr & 1u;
        md_bus_write(b, at, addr & ~1u, !odd, odd, (uint16_t)(data * 0x0101u));
    }
}

uint8_t md_bus_z80_read(md_bus *b, uint64_t now, uint16_t addr)
{
    b->z80_wait = 0;
    return z80_space_read(b, now, addr);
}

void md_bus_z80_write(md_bus *b, uint64_t now, uint16_t addr, uint8_t data)
{
    b->z80_wait = 0;
    z80_space_write(b, now, addr, data);
}

static uint16_t io_read(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    const md_cart_time *time = b->cart.time;
    if (addr >= 0xA13000u && addr <= 0xA130FFu && time && time->read)
        return time->read(time->opaque, now, addr, upper, lower, data);
    if (addr == 0xA13008u && lower && b->spi.data)
        return (uint16_t)((data & ~1u) | (md_spi_eeprom_read(&b->spi) ? 1u : 0u));
    if (addr >= 0xA12000u && addr <= 0xA120FFu && b->exp && b->exp->read_io)
        data = b->exp->read_io(b->exp->opaque, now, addr, upper, lower, data);
    if (addr >= 0xA10000u && addr <= 0xA100FFu) {
        if (!lower)
            return (uint16_t)((data & 0xFFu) << 8);
        uint32_t reg = (addr & 0x1Fu) >> 1;
        uint8_t v = b->ports.io_read ? b->ports.io_read(b->ports.opaque, now, reg) : (uint8_t)data;
        return (uint16_t)(v * 0x0101u);
    }
    if (addr >= 0xA11100u && addr <= 0xA111FFu) {
        data = (uint16_t)((data & ~0x0100u) | (md_bus_z80_granted(b) ? 0u : 0x0100u));
        return data;
    }
    return data;
}

static void io_write(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    const md_cart_time *time = b->cart.time;
    if (addr >= 0xA13000u && addr <= 0xA130FFu && time && time->write &&
        time->write(time->opaque, now, addr, upper, lower, data))
        return;
    if (b->cart.spi_eeprom && addr >= 0xA13000u && addr <= 0xA130FFu) {
        if (lower && (addr == 0xA13002u || addr == 0xA13004u || addr == 0xA13006u)) {
            b->bank[4u + ((addr & 0xFu) >> 1)] = (uint8_t)(data & 0x0Fu);
            map_pages(b);
        } else if (lower && addr == 0xA13008u && b->spi.data) {
            md_spi_eeprom_lines(&b->spi, (uint8_t)data);
            b->save_dirty |= b->spi.dirty;
            b->spi.dirty = false;
        }
        return;
    }
    if (b->cart.rainbow && addr == 0xA13000u && lower) {
        b->rainbow_mode = (data & 1u) != 0;
        return;
    }
    if (addr >= 0xA130F0u && addr <= 0xA130FFu) {
        if (b->cart.ssf_extended) {
            unsigned slot = (addr & 0xFu) >> 1;
            if (!upper || !lower || (!slot && !(data & 0x8000u)))
                return;
            b->bank[slot] = (uint8_t)(data & 0x1Fu);
            if (!slot) {
                b->sram_writable = (data & 0x2000u) != 0;
                b->cart_swapped = (data & 0x0800u) != 0;
                map_pages(b);
            }
            return;
        }
        if (!lower)
            return;
        if (addr == 0xA130F0u) {
            b->sram_enable = data & 1u;
            b->sram_writable = b->cart.ssf2 ? (data & 2u) != 0 : (data & 2u) == 0;
        } else if (b->cart.rainbow || b->cart.ssf2) {
            b->bank[(addr & 0xFu) >> 1] = (uint16_t)(data & (b->rainbow_mode ? 0xFFu : 0x3Fu));
        } else {
            return;
        }
        map_pages(b);
        return;
    }
    if (addr >= 0xA12000u && addr <= 0xA120FFu) {
        if (b->exp && b->exp->write_io)
            b->exp->write_io(b->exp->opaque, now, addr, upper, lower, data);
        return;
    }
    if (addr >= 0xA10000u && addr <= 0xA100FFu) {
        if (!lower)
            return;
        if (b->ports.io_write)
            b->ports.io_write(b->ports.opaque, now, (addr & 0x1Fu) >> 1, (uint8_t)data);
        return;
    }
    if (addr >= 0xA11100u && addr <= 0xA111FFu) {
        if (upper)
            b->z80_busreq = (data & 0x0100u) != 0;
        return;
    }
    if (addr >= 0xA11200u && addr <= 0xA112FFu) {
        if (!upper)
            return;
        bool line = (data & 0x0100u) != 0;
        bool rise = !b->z80_res && line;
        b->z80_res = line;
        if (rise) {
            b->z80_busreq_latch = b->z80_busreq;
            if (b->ports.z80_restart)
                b->ports.z80_restart(b->ports.opaque, now);
        }
        return;
    }
    if (addr == 0xA14000u || addr == 0xA14002u) {
        if (!b->tmss || !upper || !lower)
            return;
        if (addr == 0xA14000u)
            b->tmss_vdp[0] = data == 0x5345u;
        else
            b->tmss_vdp[1] = data == 0x4741u;
        return;
    }
    if (addr == 0xA14100u) {
        if (!b->tmss || !lower)
            return;
        b->tmss_rom_enable = data & 1u;
        map_pages(b);
    }
}

static bool vdp_decodes(uint32_t addr) { return !(addr & 0xE0u) && !(addr & 0x70000u); }

uint16_t md_bus_read(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower)
{
    addr &= 0xFFFFFEu;
    const md_page *pg = &b->page[addr >> 16];
    uint16_t open = b->open_bus;
    switch (pg->kind) {
    case MD_PAGE_ROM:
        return be16(pg->ptr + (addr & 0xFFFFu));
    case MD_PAGE_CART:
        return cart_read(b, addr, upper, lower, open);
    case MD_PAGE_EXP:
        if (b->exp && b->exp->read)
            return b->exp->read(b->exp->opaque, now, addr, upper, lower, open);
        return open;
    case MD_PAGE_Z80: {
        if (!md_bus_z80_granted(b))
            return open;
        b->m68k_wait += MD_BUS_Z80_WAIT;
        uint8_t v = z80_space_read(b, now, (uint16_t)((addr & 0x7FFFu) | (upper ? 0u : 1u)));
        return (uint16_t)(v * 0x0101u);
    }
    case MD_PAGE_IO:
        return io_read(b, now, addr, upper, lower, open);
    case MD_PAGE_VDP:
        if (!vdp_decodes(addr) || (addr & 0xCu) == 0xCu || !b->ports.vdp_read)
            return open;
        return b->ports.vdp_read(b->ports.opaque, now, addr & 0x1Fu, upper, lower, open);
    case MD_PAGE_RAM:
        return be16(b->ram + (addr & 0xFFFFu));
    default:
        return open;
    }
}

void md_bus_write(md_bus *b, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    addr &= 0xFFFFFEu;
    const md_page *pg = &b->page[addr >> 16];
    switch (pg->kind) {
    case MD_PAGE_ROM:
    case MD_PAGE_CART:
        cart_write(b, addr, upper, lower, data);
        return;
    case MD_PAGE_EXP:
        if (b->exp && b->exp->write)
            b->exp->write(b->exp->opaque, now, addr, upper, lower, data);
        return;
    case MD_PAGE_Z80:
        if (!md_bus_z80_granted(b))
            return;
        b->m68k_wait += MD_BUS_Z80_WAIT;
        z80_space_write(b, now, (uint16_t)((addr & 0x7FFFu) | (upper ? 0u : 1u)), upper ? (uint8_t)(data >> 8) : (uint8_t)data);
        return;
    case MD_PAGE_IO:
        io_write(b, now, addr, upper, lower, data);
        return;
    case MD_PAGE_VDP:
        if (vdp_decodes(addr) && b->ports.vdp_write)
            b->ports.vdp_write(b->ports.opaque, now, addr & 0x1Fu, upper, lower, data);
        return;
    case MD_PAGE_RAM: {
        uint32_t off = addr & 0xFFFFu;
        uint8_t *p = b->ram + off;
        if (upper)
            p[0] = (uint8_t)(data >> 8);
        if (lower)
            p[1] = (uint8_t)data;
        if ((upper || lower) && b->exp && b->exp->wram_written)
            b->exp->wram_written(b->exp->opaque, off + !upper, upper && lower ? 2u : 1u);
        return;
    }
    default:
        return;
    }
}

uint16_t md_bus_read16(md_bus *b, uint64_t now, uint32_t addr) { return md_bus_read(b, now, addr, true, true); }

uint8_t md_bus_read8(md_bus *b, uint64_t now, uint32_t addr)
{
    bool odd = addr & 1u;
    uint16_t w = md_bus_read(b, now, addr, !odd, odd);
    return odd ? (uint8_t)w : (uint8_t)(w >> 8);
}

void md_bus_write16(md_bus *b, uint64_t now, uint32_t addr, uint16_t data) { md_bus_write(b, now, addr, true, true, data); }

void md_bus_write8(md_bus *b, uint64_t now, uint32_t addr, uint8_t data)
{
    bool odd = addr & 1u;
    md_bus_write(b, now, addr, !odd, odd, (uint16_t)(data * 0x0101u));
}

uint8_t md_bus_tas(md_bus *b, uint64_t now, uint32_t addr, bool write_back)
{
    uint8_t value = md_bus_read8(b, now, addr);
    if (write_back)
        md_bus_write8(b, now, addr, (uint8_t)(value | 0x80u));
    return value;
}
