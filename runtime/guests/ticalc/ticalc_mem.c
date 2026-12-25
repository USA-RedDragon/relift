/**
 * @file ticalc_mem.c
 * @brief Memory map, paging, execution limits and flash; see ticalc_mem.h.
 *
 * Portions follow z80e (libz80e/src/ti/memory.c, memorymapping.c, flash.c),
 * MIT license, Copyright (c) 2014-2020 The KnightOS Group; the notice is in
 * NOTICE.
 */
#include "ticalc_mem.h"

#include <string.h>

enum { SEQ_NONE, SEQ_PROGRAM, SEQ_ERASE };

static uint32_t chip_pages(const ticalc_mem *m)
{
    if (ticalc_basic(m->model))
        return 0x20;
    return 0x40u << (m->s.size_code & 3);
}

static uint32_t ram_bytes_visible(const ticalc_mem *m)
{
    return 0x8000u << ((m->s.size_code >> 4) & 3);
}

void ticalc_mem_init(ticalc_mem *m, ticalc_model model, uint8_t *flash, uint8_t *ram)
{
    memset(&m->s, 0, sizeof m->s);
    m->model = model;
    m->flash = flash;
    m->ram = ram;
    m->s.size_code = (uint8_t)(model == TICALC_84P ? 0x00 : 0x01);
    m->s.flash_lo = 0x08;
    m->s.ram_lo = 0x10;
    m->s.ram_hi = 0x20;
    m->s.excl[7] = 0x01;
}

void ticalc_mem_resolve(const ticalc_mem *m, uint16_t addr, bool *ram, uint32_t *page)
{
    const ticalc_mem_state *s = &m->s;
    bool basic = ticalc_basic(m->model);
    unsigned bank = addr >> 14;
    bool is_ram = false;
    uint32_t p = 0;
    if (bank == 1 || bank == 2 || bank == 3) {
        bool a = s->map_mode == 0 ? bank == 1 : bank != 3;
        if (s->map_mode == 0 && bank == 3) {
            is_ram = true;
            p = basic ? 0 : s->ram_page;
        } else if (a) {
            is_ram = s->bank_a_ram;
            p = s->bank_a;
            if (s->map_mode == 1)
                p = bank == 1 ? (p & ~1u) : basic ? p : (p | 1u);
        } else {
            is_ram = s->bank_b_ram;
            p = s->bank_b;
        }
    }
    if (!basic && s->map_mode == 0) {
        if (addr >= 0xC000 && s->block_c000 && addr >= 0x10000u - (uint32_t)s->block_c000 * 64) {
            is_ram = true;
            p = 0;
        } else if (bank == 2 && s->block_8000 && (uint32_t)(addr - 0x8000) < (uint32_t)s->block_8000 * 64) {
            is_ram = true;
            p = 1;
        }
    }
    if (is_ram)
        p &= ticalc_ram_pages(m->model) - 1;
    else
        p &= ticalc_flash_pages(m->model) - 1;
    *ram = is_ram;
    *page = p;
}

bool ticalc_mem_page_privileged(const ticalc_mem *m, uint32_t page)
{
    uint32_t top = chip_pages(m);
    return (page >= top - 0x14 && page <= top - 0x11) || page >= top - 4;
}

bool ticalc_mem_page_immutable(const ticalc_mem *m, uint32_t page)
{
    uint32_t top = chip_pages(m);
    return (page >= top - 0x14 && page <= top - 0x11) || page == top - 1;
}

static bool censored(const ticalc_mem *m, uint32_t page)
{
    return page == chip_pages(m) - 2 && !m->s.unlocked;
}

uint8_t ticalc_mem_read(const ticalc_mem *m, uint16_t addr)
{
    bool ram;
    uint32_t page;
    ticalc_mem_resolve(m, addr, &ram, &page);
    uint32_t off = addr & 0x3FFF;
    if (ram)
        return m->ram[page * 0x4000 + off];
    if (censored(m, page))
        return 0xFF;
    if (m->s.autoselect) {
        switch ((page * 0x4000 + off) & 3) {
        case 0:
            return 0x01;
        case 1:
            return 0xA4;
        default:
            return 0x00;
        }
    }
    return m->flash[page * 0x4000 + off];
}

static void erase_range(ticalc_mem *m, uint32_t from, uint32_t to)
{
    for (uint32_t a = from; a < to; a += 0x4000) {
        uint32_t page = a >> 14;
        uint32_t end = (a | 0x3FFF) + 1 < to ? (a | 0x3FFF) + 1 : to;
        if (!ticalc_mem_page_immutable(m, page))
            memset(m->flash + a, 0xFF, end - a);
    }
}

static void erase_sector(ticalc_mem *m, uint32_t addr)
{
    uint32_t total = ticalc_flash_pages(m->model) * 0x4000;
    uint32_t base = addr & ~0xFFFFu;
    uint32_t length = 0x10000;
    if (base + 0x10000 == total) {
        switch ((addr >> 13) & 7) {
        case 0:
        case 1:
        case 2:
        case 3:
            length = 0x8000;
            break;
        case 4:
        case 5:
            length = 0x2000;
            break;
        default:
            length = 0x4000;
            break;
        }
    }
    uint32_t start = addr & ~(length - 1);
    erase_range(m, start, start + length);
}

static void flash_cycle(ticalc_mem *m, uint16_t addr, uint32_t phys, uint8_t value)
{
    ticalc_mem_state *s = &m->s;
    uint16_t a = addr & 0xFFF;
    if (value == 0xF0 && !(s->seq_stage == 3 && s->seq_kind == SEQ_PROGRAM)) {
        s->autoselect = false;
        s->seq_stage = 0;
        s->seq_kind = SEQ_NONE;
        return;
    }
    switch (s->seq_stage) {
    case 0:
        s->seq_stage = a == 0xAAA && value == 0xAA ? 1 : 0;
        break;
    case 1:
        s->seq_stage = a == 0x555 && value == 0x55 ? 2 : 0;
        break;
    case 2:
        s->seq_stage = 0;
        if (a != 0xAAA)
            break;
        if (value == 0xA0) {
            s->seq_stage = 3;
            s->seq_kind = SEQ_PROGRAM;
        } else if (value == 0x80) {
            s->seq_stage = 3;
            s->seq_kind = SEQ_ERASE;
        } else if (value == 0x90) {
            s->autoselect = true;
        }
        break;
    case 3:
        if (s->seq_kind == SEQ_PROGRAM) {
            if (!ticalc_mem_page_immutable(m, phys >> 14))
                m->flash[phys] &= value;
            s->seq_stage = 0;
        } else {
            s->seq_stage = a == 0xAAA && value == 0xAA ? 4 : 0;
        }
        break;
    case 4:
        s->seq_stage = a == 0x555 && value == 0x55 ? 5 : 0;
        break;
    default:
        s->seq_stage = 0;
        if (value == 0x30)
            erase_sector(m, phys);
        else if (a == 0xAAA && value == 0x10)
            erase_range(m, 0, ticalc_flash_pages(m->model) * 0x4000);
        break;
    }
}

void ticalc_mem_write(ticalc_mem *m, uint16_t addr, uint8_t value)
{
    bool ram;
    uint32_t page;
    ticalc_mem_resolve(m, addr, &ram, &page);
    uint32_t phys = page * 0x4000 + (addr & 0x3FFF);
    if (ram)
        m->ram[phys] = value;
    else if (m->s.unlocked)
        flash_cycle(m, addr, phys, value);
}

bool ticalc_mem_can_execute(const ticalc_mem *m, uint16_t addr)
{
    const ticalc_mem_state *s = &m->s;
    bool ram;
    uint32_t page;
    ticalc_mem_resolve(m, addr, &ram, &page);
    if (ticalc_basic(m->model)) {
        if (ram)
            return !(s->excl[7] & (page ? 0x20 : 0x01));
        if (page >= 0x08 && page <= 0x1B) {
            uint32_t n = page - 0x08;
            return !(s->excl[n >> 3] & (1u << (n & 7)));
        }
        return true;
    }
    if (ram) {
        uint32_t abs = (page * 0x4000 + (addr & 0x3FFFu)) & (ram_bytes_visible(m) - 1);
        uint32_t block = abs >> 10;
        return block >= s->ram_lo && block <= s->ram_hi;
    }
    if (page == 0)
        return true;
    uint32_t lo = s->flash_lo | ((uint32_t)(s->flash_high_bits & 1) << 8);
    uint32_t hi = s->flash_hi | ((uint32_t)(s->flash_high_bits & 2) << 7);
    if (hi < lo)
        return true;
    return page < lo || page > hi;
}

static uint8_t bank_value(const ticalc_mem *m, uint8_t page, bool ram)
{
    uint8_t flag = ticalc_basic(m->model) ? 0x40 : 0x80;
    return (uint8_t)(page | (ram ? flag : 0));
}

static void bank_store(const ticalc_mem *m, uint8_t value, uint8_t *page, bool *ram)
{
    if (ticalc_basic(m->model)) {
        *ram = (value & 0x40) != 0;
        *page = (uint8_t)(*ram ? value & 1 : value & 0x1F);
    } else {
        *ram = (value & 0x80) != 0;
        *page = (uint8_t)(*ram ? value & 7 : value & (m->model == TICALC_84P ? 0x3F : 0x7F));
    }
}

/// coverage: ticalc/ports 0x05 0x06 0x07 0x0E 0x0F 0x16 0x21 0x22 0x23 0x24 0x25 0x26 0x27 0x28
bool ticalc_mem_port_read(const ticalc_mem *m, uint8_t port, uint8_t *value)
{
    const ticalc_mem_state *s = &m->s;
    bool basic = ticalc_basic(m->model);
    switch (port) {
    case 0x05:
        if (basic)
            return false;
        *value = s->ram_page;
        return true;
    case 0x06:
        *value = bank_value(m, s->bank_a, s->bank_a_ram);
        return true;
    case 0x07:
        *value = bank_value(m, s->bank_b, s->bank_b_ram);
        return true;
    case 0x0E:
    case 0x0F:
        if (basic)
            return false;
        *value = port == 0x0E ? s->high_a : s->high_b;
        return true;
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x27:
    case 0x28:
        if (basic)
            return false;
        *value = port == 0x21   ? s->size_code
                 : port == 0x22 ? s->flash_lo
                 : port == 0x23 ? s->flash_hi
                 : port == 0x24 ? s->flash_high_bits
                 : port == 0x25 ? s->ram_lo
                 : port == 0x26 ? s->ram_hi
                 : port == 0x27 ? s->block_c000
                                : s->block_8000;
        return true;
    default:
        return false;
    }
}

static bool privileged_pc(const ticalc_mem *m, uint16_t pc)
{
    bool ram;
    uint32_t page;
    ticalc_mem_resolve(m, pc, &ram, &page);
    return !ram && ticalc_mem_page_privileged(m, page);
}

/// coverage: ticalc/ports 0x14
bool ticalc_mem_port_write(ticalc_mem *m, uint8_t port, uint8_t value, uint16_t pc)
{
    ticalc_mem_state *s = &m->s;
    bool basic = ticalc_basic(m->model);
    switch (port) {
    case 0x04:
        s->map_mode = value & 1;
        return true;
    case 0x05:
        if (basic)
            s->excl_select = value & 7;
        else
            s->ram_page = value & 7;
        return true;
    case 0x06:
        bank_store(m, value, &s->bank_a, &s->bank_a_ram);
        return true;
    case 0x07:
        bank_store(m, value, &s->bank_b, &s->bank_b_ram);
        return true;
    case 0x0E:
    case 0x0F:
        if (basic)
            return false;
        if (port == 0x0E)
            s->high_a = value & 3;
        else
            s->high_b = value & 3;
        return true;
    case 0x14:
        if (!(value & 1))
            s->unlocked = false;
        else if (privileged_pc(m, pc))
            s->unlocked = true;
        return true;
    case 0x16:
        if (!basic)
            return false;
        if (s->unlocked) {
            switch (s->excl_select) {
            case 0:
            case 1:
                s->excl[s->excl_select] = value;
                break;
            case 2:
                s->excl[2] = value & 0x0F;
                break;
            case 7:
                s->excl[7] = value & 0x21;
                break;
            default:
                break;
            }
        }
        return true;
    case 0x21:
        if (basic)
            return false;
        s->size_code = value & 0x33;
        return true;
    case 0x22:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
        if (basic)
            return false;
        if (s->unlocked) {
            if (port == 0x22)
                s->flash_lo = value;
            else if (port == 0x23)
                s->flash_hi = value;
            else if (port == 0x24)
                s->flash_high_bits = value;
            else if (port == 0x25)
                s->ram_lo = value;
            else
                s->ram_hi = value;
        }
        return true;
    case 0x27:
    case 0x28:
        if (basic)
            return false;
        if (port == 0x27)
            s->block_c000 = value;
        else
            s->block_8000 = value;
        return true;
    default:
        return false;
    }
}
