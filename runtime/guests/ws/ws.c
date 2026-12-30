/**
 * @file ws.c
 * @brief The WonderSwan machine without the CPU (ws.h).
 *
 * The memory map and bank decoding (ws/memory/memory.cpp, ws/cartridge/
 * memory.cpp), the interrupt controller (ws/cpu/interrupt.cpp, ws/cpu/io.cpp),
 * the line counter and timers (ws/ppu/ppu.cpp PPU::main, ws/ppu/timer.cpp,
 * ws/ppu/io.cpp), the power-on state and the internal EEPROM defaults
 * (ws/system/system.cpp) follow ares at 0b928930af4cc59ed99e942996f0d3c815379388,
 * which carries this notice:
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
#include "ws.h"

#include <stdlib.h>
#include <string.h>

#define BANK 0x10000u

static size_t pow2_banks(size_t banks)
{
    size_t span = 1;
    while (span < banks)
        span <<= 1;
    return span;
}

long ws_rom_offset(const ws *m, uint32_t addr)
{
    if (!m->rom || m->rom_len < BANK)
        return -1;
    uint64_t off;
    switch ((addr >> 16) & 15u) {
    case 0:
    case 1: return -1;
    case 2: off = (uint64_t)m->rom_bank0 << 16 | (addr & 0xFFFFu); break;
    case 3: off = (uint64_t)m->rom_bank1 << 16 | (addr & 0xFFFFu); break;
    default: off = (uint64_t)m->rom_bank2 << 20 | (addr & 0xFFFFFu); break;
    }
    size_t banks = m->rom_len / BANK;
    size_t span = pow2_banks(banks);
    size_t j = (size_t)(off >> 16) & (span - 1u);
    size_t pad = span - banks;
    if (j < pad)
        return -1;
    return (long)((j - pad) * BANK + (off & 0xFFFFu));
}

int ws_rom_bank(const ws *m, uint32_t addr)
{
    long o = ws_rom_offset(m, addr & ~0xFFFFu);
    return o < 0 ? -1 : (int)(o >> 16);
}

bool ws_boot_covers(const ws *m, uint32_t addr)
{
    return m->boot && !m->lockout && addr >= WS_MEM_SIZE - m->boot_len && addr < WS_MEM_SIZE;
}

void ws_map_rom(ws *m)
{
    for (uint32_t r = 2; r < 16; r++) {
        uint32_t base = r << 16;
        long o = ws_rom_offset(m, base);
        if (o < 0)
            memset(m->mem + base, 0xFF, BANK);
        else
            memcpy(m->mem + base, m->rom + o, BANK);
    }
    if (m->boot && !m->lockout)
        memcpy(m->mem + WS_MEM_SIZE - m->boot_len, m->boot, m->boot_len);
}

static void map_sram(ws *m)
{
    uint8_t *w = m->mem + WS_SRAM_BASE;
    if (m->sram_len) {
        size_t n = m->sram_len < BANK ? m->sram_len : BANK;
        size_t old = ((size_t)m->sram_mapped << 16) % m->sram_len;
        memcpy(m->sram + old, w, n);
        size_t now = ((size_t)m->sram_bank << 16) % m->sram_len;
        for (size_t i = 0; i < BANK; i += n)
            memcpy(w + i, m->sram + now, n);
    } else {
        memset(w, 0, BANK);
    }
    m->sram_mapped = m->sram_bank;
}

static void remapped(ws *m)
{
    ws_map_rom(m);
    if (m->on_map)
        m->on_map(m->user);
}

static void irq_changed(ws *m)
{
    if (m->on_irq)
        m->on_irq(m->user);
}

static void eeprom_defaults(ws *m)
{
    memset(m->eeprom, 0, sizeof m->eeprom);
    const char *name = m->color ? "WONDERSWANCOLOR" : "WONDERSWAN";
    for (unsigned i = 0; name[i]; i++)
        m->eeprom[0x60 + i] = (uint8_t)(name[i] - 'A' + 0x0B);
    m->eeprom[0x76] = 0x01;
    m->eeprom[0x77] = m->color ? 0x01 : 0x00;
    m->eeprom[0x78] = m->color ? 0x27 : 0x24;
    m->eeprom[0x7C] = 0x01;
    if (m->color) {
        m->eeprom[0x80] = 0x01;
        m->eeprom[0x81] = 0x01;
        m->eeprom[0x82] = 0x27;
        m->eeprom[0x83] = 0x03;
    }
}

/**
 * coverage: ws/io boot.state
 * The state the boot ROM leaves at FFFF:0000 for a run without a boot ROM:
 * ares at 0b928930af has no separate skip-boot code; without boot.rom it
 * starts the cartridge at FFFF:0000 from its power-on state, and that state
 * is this table:
 *
 * - CPU: AW to IY 0, DS1 0, PS FFFF, SS 0, DS0 0, PC 0, PSW 8000
 *   (component/processor/v30mz/v30mz.cpp:41-54).
 * - HW_FLAGS (A0): lockout 0, ROM bus 8 bits, no ROM wait (ws/cpu/cpu.cpp:95,
 *   cpu.hpp:95-97); reads bit 1 set on Color and bit 7 set
 *   (ws/cpu/io.cpp:31-37).
 * - Interrupt base, enable and status 0 (ws/cpu/cpu.cpp:95).
 * - Bank registers FFFF, so ports C0-C3 read FF (ws/cartridge/cartridge.hpp:151-154).
 * - LCD_VTOTAL 158 and LCD_VSYNC 155, line counter, compare and timers 0
 *   (ws/ppu/ppu.hpp:216-217, ws/ppu/ppu.cpp:252-254).
 * - SND_OUTPUT (91) bit 7 headphones connected, the setting's default
 *   (ws/system/system.cpp:90, ws/apu/apu.cpp:159); SND_VOLUME (9E) 2 on
 *   mono, 3 on Color (ws/apu/apu.cpp:160).
 * - Internal RAM zero (ws/memory/memory.cpp:9).
 *
 * The same values for mono and Color but bit 1 of A0 and port 9E. They are
 * not yet checked against a lifted boot ROM's end state; a real boot ROM
 * also sets the lockout bit and leaves bytes in internal RAM.
 */
void ws_boot_state(ws *m)
{
    m->lockout = false;
    m->rom_word = false;
    m->rom_wait = false;
    m->int_base = m->int_enable = m->int_status = 0;
    m->rom_bank0 = m->rom_bank1 = m->rom_bank2 = m->sram_bank = 0xFFFFu;
    m->line = m->line_cmp = 0;
    m->vtotal = 158;
    m->vsync = 155;
    memset(&m->htimer, 0, sizeof m->htimer);
    memset(&m->vtimer, 0, sizeof m->vtimer);
    memset(m->port, 0, sizeof m->port);
    m->port[0x91] = 0x80;
    m->port[0x9E] = m->color ? 3 : 2;
}

void ws_boot_regs(const ws *m, ws_regs *out)
{
    (void)m;
    memset(out, 0, sizeof *out);
    out->cs = 0xFFFFu;
    out->psw = 0x8000u;
}

int ws_init(ws *m, uint8_t *mem, const ws_config *cfg)
{
    memset(m, 0, sizeof *m);
    if (!cfg->rom || cfg->rom_len < BANK || cfg->rom_len % BANK || cfg->rom_len > 256u * BANK)
        return -1;
    size_t boot_want = cfg->color ? WS_BOOT_COLOR : WS_BOOT_MONO;
    if (cfg->boot && cfg->boot_len != boot_want)
        return -1;
    size_t ee = cfg->color ? WS_EEPROM_COLOR : WS_EEPROM_MONO;
    if (cfg->eeprom && cfg->eeprom_len != ee)
        return -1;
    m->color = cfg->color;
    m->mem = mem;
    m->rom = cfg->rom;
    m->rom_len = cfg->rom_len;
    m->boot = cfg->boot;
    m->boot_len = cfg->boot ? cfg->boot_len : 0;
    m->eeprom_len = ee;
    if (cfg->sram_len && (cfg->sram_len & (cfg->sram_len - 1u)))
        return -1;
    if (cfg->sram_len) {
        m->sram = calloc(1, cfg->sram_len);
        if (!m->sram)
            return -1;
        m->sram_len = cfg->sram_len;
    }
    memset(mem, 0, WS_MEM_SIZE);
    if (!m->color)
        memset(mem + WS_IRAM_MONO, 0x90, WS_SRAM_BASE - WS_IRAM_MONO);
    ws_boot_state(m);
    if (cfg->eeprom)
        memcpy(m->eeprom, cfg->eeprom, ee);
    else
        eeprom_defaults(m);
    m->sram_mapped = m->sram_bank;
    map_sram(m);
    ws_map_rom(m);
    return 0;
}

void ws_free(ws *m)
{
    free(m->sram);
    m->sram = NULL;
}

static unsigned highest(uint8_t v)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 8; i++)
        if (v & (1u << i))
            n = i;
    return n;
}

int ws_request(const ws *m)
{
    if (!m->int_status)
        return -1;
    return (m->int_base & ~7u) | highest(m->int_status);
}

void ws_raise(ws *m, unsigned irq)
{
    irq &= 7u;
    if (!(m->int_enable & (1u << irq)))
        return;
    m->raised[irq]++;
    m->int_status = (uint8_t)(m->int_status | (1u << irq));
    irq_changed(m);
}

/**
 * At counter 1 each blank requests an interrupt even with countdown disabled (WSdev Timers, oldid 117; ares PPU::Timer::step).
 * coverage: ws/io port.timer_ctrl port.htimer_freq port.vtimer_freq port.htimer_ctr port.vtimer_ctr
 */
static bool timer_step(ws_timer *t)
{
    uint16_t next = (uint16_t)(t->counter - 1u);
    if (t->enable && t->counter) {
        t->counter = next;
        if (t->repeat && !t->counter)
            t->counter = t->frequency;
    }
    return next == 0;
}

static void line_start(ws *m)
{
    if (m->line == m->line_cmp)
        ws_raise(m, WS_IRQ_LINE);
    if (timer_step(&m->htimer))
        ws_raise(m, WS_IRQ_HBLANK_TIMER);
    if (m->line == 144) {
        ws_raise(m, WS_IRQ_VBLANK);
        if (timer_step(&m->vtimer))
            ws_raise(m, WS_IRQ_VBLANK_TIMER);
    }
}

static void line_end(ws *m)
{
    unsigned total = m->vtotal + 1u > 144u ? m->vtotal + 1u : 144u;
    if (m->line + 1u < total) {
        m->line++;
    } else {
        m->line = 0;
        uint64_t f = m->frames++;
        if (m->on_frame)
            m->on_frame(m->user, f);
    }
}

/**
 * coverage: ws/io port.line_cur port.line_cmp port.vtotal port.vsync
 */
void ws_catch_up(ws *m, uint64_t to)
{
    while (m->next_line <= to) {
        if (m->lines)
            line_end(m);
        line_start(m);
        m->lines++;
        m->next_line += WS_LINE_CLOCKS;
    }
}

uint64_t ws_next_event(const ws *m) { return m->next_line; }

void ws_rom_write(ws *m, uint32_t addr, uint8_t v)
{
    (void)m;
    (void)addr;
    (void)v;
}

static bool soc_port(uint16_t port) { return !(port & 0x100u) && (port < 0x100u || (port & 0xFFu) < 0xB8u); }

/**
 * coverage: ws/io port.hw_flags port.int_base port.int_enable port.int_status port.int_ack port.bank_rom2 port.bank_sram port.bank_rom0 port.bank_rom1
 */
uint8_t ws_port_read(ws *m, uint16_t port)
{
    if (!soc_port(port))
        return m->color ? 0x00 : 0x90;
    uint8_t p = (uint8_t)port;
    switch (p) {
    case WS_PORT_LINE_CUR: return m->line;
    case WS_PORT_LINE_CMP: return m->line_cmp;
    case WS_PORT_VTOTAL: return m->vtotal;
    case WS_PORT_VSYNC: return m->vsync;
    case WS_PORT_HW_FLAGS:
        return (uint8_t)(0x80u | (m->lockout ? 1u : 0u) | (m->color ? 2u : 0u) | (m->rom_word ? 4u : 0u) |
                         (m->rom_wait ? 8u : 0u));
    case WS_PORT_TMR_CTRL:
        return (uint8_t)(m->htimer.enable | m->htimer.repeat << 1 | m->vtimer.enable << 2 | m->vtimer.repeat << 3);
    case 0xA4: return (uint8_t)m->htimer.frequency;
    case 0xA5: return (uint8_t)(m->htimer.frequency >> 8);
    case 0xA6: return (uint8_t)m->vtimer.frequency;
    case 0xA7: return (uint8_t)(m->vtimer.frequency >> 8);
    case 0xA8: return (uint8_t)m->htimer.counter;
    case 0xA9: return (uint8_t)(m->htimer.counter >> 8);
    case 0xAA: return (uint8_t)m->vtimer.counter;
    case 0xAB: return (uint8_t)(m->vtimer.counter >> 8);
    case WS_PORT_INT_BASE: return (uint8_t)(m->int_base | highest(m->int_status));
    case WS_PORT_INT_ENABLE: return m->int_enable;
    case WS_PORT_INT_STATUS: return m->int_status;
    case WS_PORT_INT_ACK: return 0;
    case 0xC0:
    case 0xCF: return (uint8_t)m->rom_bank2;
    case 0xC1:
    case 0xD0: return (uint8_t)m->sram_bank;
    case 0xD1: return (uint8_t)(m->sram_bank >> 8);
    case 0xC2:
    case 0xD2: return (uint8_t)m->rom_bank0;
    case 0xD3: return (uint8_t)(m->rom_bank0 >> 8);
    case 0xC3:
    case 0xD4: return (uint8_t)m->rom_bank1;
    case 0xD5: return (uint8_t)(m->rom_bank1 >> 8);
    default: return m->port[p];
    }
}

static void set_lo(uint16_t *r, uint8_t v) { *r = (uint16_t)((*r & 0xFF00u) | v); }
static void set_hi(uint16_t *r, uint8_t v) { *r = (uint16_t)((*r & 0x00FFu) | (unsigned)v << 8); }

void ws_port_write(ws *m, uint16_t port, uint8_t v)
{
    if (!soc_port(port))
        return;
    uint8_t p = (uint8_t)port;
    m->port[p] = v;
    switch (p) {
    case WS_PORT_LINE_CMP: m->line_cmp = v; break;
    case WS_PORT_VTOTAL: m->vtotal = v; break;
    case WS_PORT_VSYNC: m->vsync = v; break;
    case WS_PORT_HW_FLAGS: {
        bool lock = m->lockout || (v & 1u);
        bool changed = lock != m->lockout || m->rom_word != ((v & 4u) != 0) || m->rom_wait != ((v & 8u) != 0);
        m->lockout = lock;
        m->rom_word = (v & 4u) != 0;
        m->rom_wait = (v & 8u) != 0;
        if (changed)
            remapped(m);
        break;
    }
    case WS_PORT_TMR_CTRL:
        m->htimer.enable = v & 1u;
        m->htimer.repeat = (v >> 1) & 1u;
        m->vtimer.enable = (v >> 2) & 1u;
        m->vtimer.repeat = (v >> 3) & 1u;
        break;
    case 0xA4: set_lo(&m->htimer.frequency, v); set_lo(&m->htimer.counter, v); break;
    case 0xA5: set_hi(&m->htimer.frequency, v); set_hi(&m->htimer.counter, v); break;
    case 0xA6: set_lo(&m->vtimer.frequency, v); set_lo(&m->vtimer.counter, v); break;
    case 0xA7: set_hi(&m->vtimer.frequency, v); set_hi(&m->vtimer.counter, v); break;
    case WS_PORT_INT_BASE: m->int_base = (uint8_t)(v & ~7u); irq_changed(m); break;
    case WS_PORT_INT_ENABLE: m->int_enable = v; irq_changed(m); break;
    case WS_PORT_INT_ACK: m->int_status = (uint8_t)(m->int_status & ~v); irq_changed(m); break;
    case 0xC0:
    case 0xCF: set_lo(&m->rom_bank2, v); remapped(m); break;
    case 0xC2:
    case 0xD2: set_lo(&m->rom_bank0, v); remapped(m); break;
    case 0xD3: set_hi(&m->rom_bank0, v); remapped(m); break;
    case 0xC3:
    case 0xD4: set_lo(&m->rom_bank1, v); remapped(m); break;
    case 0xD5: set_hi(&m->rom_bank1, v); remapped(m); break;
    case 0xC1:
    case 0xD0: set_lo(&m->sram_bank, v); map_sram(m); break;
    case 0xD1: set_hi(&m->sram_bank, v); map_sram(m); break;
    default: break;
    }
}
