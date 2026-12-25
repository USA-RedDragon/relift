/**
 * @file ticalc68_mem.c
 * @brief Memory map, protections and flash of the 68000 calculators; see ticalc68_mem.h.
 */
#include "ticalc68_mem.h"

enum { CLS_OTHER, CLS_AUTH, CLS_PORT, CLS_FORBID };
enum { AUTH_NONE, AUTH_DISABLE, AUTH_ENABLE };
enum { BOOT_END = 0x10000, SECTOR = 0x10000 };

void ticalc68_mem_init(ticalc68_mem *m, ticalc68_model model, unsigned hw, uint8_t *flash, uint8_t *ram)
{
    m->model = model;
    m->hw = hw;
    m->flash = flash;
    m->ram = ram;
    m->s = (ticalc68_mem_state){0};
    m->s.protect_on = true;
    m->s.ctl = 0x04;
    m->s.exec_ram[0] = 0xFFDF;
    m->s.exec_ram[1] = m->s.exec_ram[2] = m->s.exec_ram[3] = 0xFFFF;
    m->s.exec_flash = 0x18;
    m->s.misc = 0x07;
    m->s.archive_limit = 7;
    m->s.screen_power = true;
    m->s.flash_status = 0x80;
}

static bool in_flash(const ticalc68_mem *m, uint32_t addr)
{
    uint32_t base = ticalc68_flash_base(m->model);
    return addr >= base && addr - base < ticalc68_flash_size(m->model);
}

bool ticalc68_mem_owns(const ticalc68_mem *m, uint32_t addr)
{
    return addr < 0x200000 || in_flash(m, addr) || addr >= 0xE00000;
}

static bool auth_range(uint32_t off)
{
    return off < 0x10000 || (off >= 0x12000 && off < 0x18000) || (off >= 0x1A000 && off < 0x20000);
}

static bool cert_range(uint32_t off)
{
    return (off >= 0x10000 && off < 0x12000) || (off >= 0x18000 && off < 0x1A000);
}

static void touch(ticalc68_mem *m, uint8_t cls)
{
    ticalc68_mem_state *s = &m->s;
    s->prev_class = s->run_class;
    s->prev_len = s->run_len;
    if (cls == s->run_class) {
        if (s->run_len < 255)
            s->run_len++;
    } else {
        s->run_class = cls;
        s->run_len = 1;
    }
    if (m->hw == 1 && !s->fault) {
        if (cls == CLS_PORT && s->run_len >= 4)
            s->fault = TICALC68_FAULT_HW1_PROTECTION_PORT;
        if (cls == CLS_FORBID && s->run_len >= 3)
            s->fault = TICALC68_FAULT_HW1_ARCHIVE;
    }
    if (cls != CLS_PORT && s->auth != AUTH_NONE && m->hw != 1)
        s->auth = AUTH_NONE;
}

static uint32_t ram_index(const ticalc68_mem *m, uint32_t addr)
{
    uint32_t mask = (m->hw == 1 && (m->s.ctl & 1)) ? 0x1FFFF : 0x3FFFF;
    return addr & mask;
}

static void protection_access(ticalc68_mem *m, bool write)
{
    ticalc68_mem_state *s = &m->s;
    bool ok;
    if (m->hw == 1)
        ok = s->prev_class == CLS_AUTH && s->prev_len >= 3;
    else
        ok = write ? s->auth == AUTH_DISABLE : s->auth == AUTH_ENABLE;
    if (ok)
        s->protect_on = !write;
    s->auth = AUTH_NONE;
}

static void stealth(ticalc68_mem *m, uint32_t addr, bool write)
{
    ticalc68_mem_state *s = &m->s;
    if (m->hw == 1 && addr >= 0x040000 && addr < 0x100000) {
        if (!s->protect_on) {
            uint8_t bit = (uint8_t)(1u << ((addr >> 18) - 1));
            if (write)
                s->archive_limit |= bit;
            else
                s->archive_limit &= (uint8_t)~bit;
        }
    } else if (addr >= 0x180000 && addr < 0x1C0000) {
        s->screen_power = write;
    }
}

static uint16_t flash_word(const ticalc68_mem *m, uint32_t off)
{
    const ticalc68_mem_state *s = &m->s;
    if (s->flash_mode == TICALC68_FLASH_STATUS || s->flash_mode == TICALC68_FLASH_PROGRAM ||
        s->flash_mode == TICALC68_FLASH_ERASE)
        return s->flash_status;
    if (s->protect_on && cert_range(off))
        return 0xFFFF;
    return (uint16_t)(m->flash[off] << 8 | m->flash[off + 1]);
}

static void flash_track(ticalc68_mem *m, uint32_t off, uint32_t addr)
{
    if (m->hw == 1 && addr >= 0x390000u + 0x10000u * m->s.archive_limit && addr < 0x400000)
        touch(m, CLS_FORBID);
    else if (auth_range(off))
        touch(m, CLS_AUTH);
    else
        touch(m, CLS_OTHER);
}

static uint16_t read_word(ticalc68_mem *m, uint32_t addr)
{
    uint32_t base = ticalc68_flash_base(m->model);
    if (addr < 0x200000) {
        if (addr >= 0x180000 && addr < 0x1C0000) {
            touch(m, CLS_OTHER);
            stealth(m, addr, false);
        } else if (addr >= 0x1C0000) {
            touch(m, CLS_PORT);
            protection_access(m, false);
        } else if (addr >= 0x040000 && addr < 0x100000 && m->hw == 1) {
            touch(m, CLS_OTHER);
            stealth(m, addr, false);
        } else {
            touch(m, CLS_OTHER);
        }
        uint32_t i = ram_index(m, addr);
        return (uint16_t)(m->ram[i] << 8 | m->ram[i + 1]);
    }
    if (in_flash(m, addr)) {
        uint32_t off = addr - base;
        flash_track(m, off, addr);
        m->s.screen_power = true;
        return flash_word(m, off);
    }
    touch(m, CLS_OTHER);
    return 0;
}

uint16_t ticalc68_mem_read16(ticalc68_mem *m, uint32_t addr)
{
    return read_word(m, addr & ~1u);
}

uint8_t ticalc68_mem_read8(ticalc68_mem *m, uint32_t addr)
{
    uint16_t w = read_word(m, addr & ~1u);
    return (uint8_t)((addr & 1) ? w : w >> 8);
}

static bool vector_protected(const ticalc68_mem *m, uint32_t addr)
{
    return (m->s.ctl & 4) && (addr < 0x120 || addr >= 0xE00000);
}

static void write_ram(ticalc68_mem *m, uint32_t addr, uint16_t value, bool word)
{
    touch(m, addr >= 0x1C0000 ? CLS_PORT : CLS_OTHER);
    if (addr >= 0x180000 && addr < 0x1C0000) {
        stealth(m, addr, true);
    } else if (addr >= 0x1C0000) {
        protection_access(m, true);
    } else if (addr >= 0x040000 && addr < 0x100000 && m->hw == 1) {
        stealth(m, addr, true);
    }
    uint32_t i = ram_index(m, addr);
    if (word) {
        m->ram[i] = (uint8_t)(value >> 8);
        m->ram[i + 1] = (uint8_t)value;
    } else {
        m->ram[i] = (uint8_t)value;
    }
}

static void flash_command(ticalc68_mem *m, uint32_t off, uint16_t value)
{
    ticalc68_mem_state *s = &m->s;
    uint8_t cmd = (uint8_t)value;
    switch (s->flash_mode) {
    case TICALC68_FLASH_PROGRAM: {
        uint16_t old = (uint16_t)(m->flash[off] << 8 | m->flash[off + 1]);
        uint16_t now = old & value;
        if (now != value)
            s->flash_status |= 0x10;
        m->flash[off] = (uint8_t)(now >> 8);
        m->flash[off + 1] = (uint8_t)now;
        s->flash_mode = TICALC68_FLASH_STATUS;
        return;
    }
    case TICALC68_FLASH_ERASE:
        if (cmd == 0xD0 && off >= BOOT_END) {
            uint32_t start = off & ~(uint32_t)(SECTOR - 1);
            for (uint32_t i = 0; i < SECTOR; i++)
                m->flash[start + i] = 0xFF;
        } else if (cmd != 0xD0) {
            s->flash_status |= 0x30;
        }
        s->flash_mode = TICALC68_FLASH_STATUS;
        return;
    default:
        break;
    }
    switch (cmd) {
    case 0xFF:
        s->flash_mode = TICALC68_FLASH_READ;
        break;
    case 0x70:
        s->flash_mode = TICALC68_FLASH_STATUS;
        break;
    case 0x50:
        s->flash_status &= 0x80;
        break;
    case 0x40:
    case 0x10:
        s->flash_mode = TICALC68_FLASH_PROGRAM;
        break;
    case 0x20:
        s->flash_mode = TICALC68_FLASH_ERASE;
        break;
    default:
        break;
    }
}

void ticalc68_mem_write16(ticalc68_mem *m, uint32_t addr, uint16_t value)
{
    addr &= ~1u;
    if (vector_protected(m, addr)) {
        touch(m, CLS_OTHER);
        m->s.int7 = true;
        return;
    }
    if (addr < 0x200000) {
        write_ram(m, addr, value, true);
        return;
    }
    if (in_flash(m, addr)) {
        uint32_t off = addr - ticalc68_flash_base(m->model);
        flash_track(m, off, addr);
        if (off >= BOOT_END && !m->s.protect_on)
            flash_command(m, off, value);
        return;
    }
    touch(m, CLS_OTHER);
}

void ticalc68_mem_write8(ticalc68_mem *m, uint32_t addr, uint8_t value)
{
    if (vector_protected(m, addr)) {
        touch(m, CLS_OTHER);
        m->s.int7 = true;
        return;
    }
    if (addr < 0x200000) {
        write_ram(m, addr, value, false);
        return;
    }
    if (in_flash(m, addr))
        flash_track(m, addr - ticalc68_flash_base(m->model), addr);
    else
        touch(m, CLS_OTHER);
}

bool ticalc68_mem_can_execute(const ticalc68_mem *m, uint32_t addr)
{
    if (m->hw == 1)
        return true;
    if (addr < 0x200000) {
        uint32_t page = (m->hw == 2 && addr >= 0x040000) ? 63u : (addr & 0x3FFFF) >> 12;
        return !((m->s.exec_ram[page >> 4] >> (page & 15)) & 1);
    }
    if (in_flash(m, addr)) {
        uint32_t sector = (addr - ticalc68_flash_base(m->model)) >> 16;
        return sector <= (uint32_t)(m->s.exec_flash & 0x3F);
    }
    return true;
}

uint16_t ticalc68_mem_fetch(ticalc68_mem *m, uint32_t addr, bool supervisor)
{
    ticalc68_mem_state *s = &m->s;
    if (!s->fault && !ticalc68_mem_can_execute(m, addr))
        s->fault = addr < 0x200000 ? TICALC68_FAULT_EXEC_RAM : TICALC68_FAULT_EXEC_FLASH;
    uint16_t w = read_word(m, addr & ~1u);
    if (m->hw == 1)
        return w;
    uint32_t off = in_flash(m, addr) ? addr - ticalc68_flash_base(m->model) : 0xFFFFFFFFu;
    if (off == 0xFFFFFFFFu || !auth_range(off) || !supervisor) {
        s->hist_len = 0;
        s->auth = AUTH_NONE;
        return w;
    }
    if (s->hist_len == 7) {
        for (int i = 0; i < 6; i++)
            s->hist[i] = s->hist[i + 1];
        s->hist_len = 6;
    }
    s->hist[s->hist_len++] = w;
    s->auth = AUTH_NONE;
    if (s->hist_len == 7 && s->hist[0] == 0x4E71 && s->hist[1] == 0x4E71 && s->hist[2] == 0x4E71 &&
        s->hist[3] == 0x46FC && s->hist[4] == 0x2700) {
        if (s->hist[5] == 0x3080)
            s->auth = AUTH_DISABLE;
        else if (s->hist[5] == 0x3010)
            s->auth = AUTH_ENABLE;
    }
    return w;
}

/// coverage: ticalc/m68k-registers 0x600001
uint8_t ticalc68_mem_ctl_read(const ticalc68_mem *m)
{
    return m->s.ctl;
}

void ticalc68_mem_ctl_write(ticalc68_mem *m, uint8_t value)
{
    m->s.ctl = value & 0x05;
}

uint8_t ticalc68_mem_port_read(const ticalc68_mem *m, uint32_t off)
{
    const ticalc68_mem_state *s = &m->s;
    if (s->protect_on && off < 0x10)
        return 0;
    if (off < 0x08)
        return (uint8_t)((off & 1) ? s->exec_ram[off >> 1] : s->exec_ram[off >> 1] >> 8);
    if (off < 0x10)
        return ticalc68_mem_port_read(m, off - 8);
    if (off == 0x12)
        return 0;
    if (off == 0x13)
        return s->exec_flash;
    if (off == 0x1F)
        return s->misc;
    return 0;
}

/// coverage: ticalc/m68k-registers 0x700000 0x700012 0x70001F
void ticalc68_mem_port_write(ticalc68_mem *m, uint32_t off, uint8_t value)
{
    ticalc68_mem_state *s = &m->s;
    if (s->protect_on)
        return;
    if (off < 0x10) {
        uint32_t w = (off & 7) >> 1;
        if (off & 1)
            s->exec_ram[w] = (uint16_t)((s->exec_ram[w] & 0xFF00) | value);
        else
            s->exec_ram[w] = (uint16_t)((s->exec_ram[w] & 0x00FF) | (uint16_t)(value << 8));
    } else if (off == 0x13) {
        s->exec_flash = value & 0x3F;
    } else if (off == 0x1F) {
        s->misc = value & 0x07;
    }
}

bool ticalc68_mem_take_int7(ticalc68_mem *m)
{
    bool v = m->s.int7;
    m->s.int7 = false;
    return v;
}

bool ticalc68_mem_protected(const ticalc68_mem *m)
{
    return m->s.protect_on;
}
