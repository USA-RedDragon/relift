/**
 * @file machine.c
 * @brief The PC Engine bus, HuCard mappers and I/O dispatch. The dispatch
 * and the I/O buffer follow ares pce/cpu/io.cpp, the SF2 mapper ares
 * pce/cartridge/board/banked.cpp (ISC, see NOTICE); the mirroring is the
 * formats crate's.
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "machine.h"

#include <relift/mos6502/abi.h>

#include <string.h>

void pce_machine_power(pce_machine *m, const uint8_t *rom, size_t banks, pce_mapper mapper, pce_system system,
                       uint32_t rate)
{
    memset(m, 0, sizeof *m);
    m->rom = rom;
    m->rom_banks = banks;
    m->mapper = mapper;
    m->system = system;
    m->ram_size = system == PCE_SYSTEM_SUPERGRAFX ? 0x8000 : 0x2000;
    pce_video_reset(&m->video, &m->vdc0);
    if (system == PCE_SYSTEM_SUPERGRAFX) {
        pce_vpc_reset(&m->vpc, &m->vdc0, &m->vdc1);
        pce_video_attach_second(&m->video, &m->vdc1, pce_vpc_mix, &m->vpc);
    }
    pce_psg_reset(&m->psg, rate);
    pce_timer_reset(&m->timer);
    pce_pad_reset(&m->pad, 0);
}

void pce_machine_reset(pce_machine *m, const uint8_t *rom, size_t banks, pce_mapper mapper, uint32_t rate)
{
    pce_machine_power(m, rom, banks, mapper, PCE_SYSTEM_PCE, rate);
}

size_t pce_rom_bank(const pce_machine *m, uint8_t logical)
{
    logical &= 0x7f;
    if (m->mapper == PCE_MAPPER_SF2)
        return logical < 0x40 ? logical : 0x40u + (size_t)m->sf2_window * 0x40u + (logical - 0x40u);
    size_t n = m->rom_banks;
    if (!n)
        return 0;
    size_t size = 1;
    while (size < n)
        size <<= 1;
    size_t b = logical % size;
    return b >= n ? b - (size - n) : b;
}

void pce_machine_run(pce_machine *m, uint64_t now)
{
    pce_video_run(&m->video, now);
    pce_psg_run(&m->psg, now);
    pce_timer_run(&m->timer, now);
}

static uint8_t rom_read(const pce_machine *m, uint8_t bank, uint32_t off)
{
    size_t b = pce_rom_bank(m, bank);
    if (b >= m->rom_banks)
        return 0xff;
    return m->rom[b * 0x2000u + off];
}

static int supergrafx(const pce_machine *m) { return m->system == PCE_SYSTEM_SUPERGRAFX; }

static void vdc_access(pce_machine *m, uint64_t now, const pce_vdc *v)
{
    pce_video_run(&m->video, now);
    if (!pce_vdc_burst(v))
        m->stall += 1;
}

static const pce_vdc *page_vdc(const pce_machine *m, uint32_t off)
{
    if (!supergrafx(m))
        return &m->vdc0;
    const pce_vdc *v = pce_vpc_target(&m->vpc, off);
    return v ? v : &m->vdc0;
}

uint8_t pce_read(pce_machine *m, uint64_t now, uint32_t addr)
{
    uint8_t bank = (uint8_t)(addr >> 13);
    uint32_t off = addr & 0x1fffu;
    m->stall = 0;
    if (bank < 0x80)
        return rom_read(m, bank, off);
    if (bank >= 0xf8 && bank <= 0xfb)
        return m->ram[(((uint32_t)(bank - 0xf8) << 13) | off) & (m->ram_size - 1)];
    if (bank != 0xff)
        return 0xff;
    switch (off & 0x1c00u) {
    case 0x0000:
        vdc_access(m, now, page_vdc(m, off));
        if (supergrafx(m))
            return pce_vpc_read(&m->vpc, off);
        return pce_vdc_read(&m->vdc0, (uint8_t)off);
    case 0x0400:
        pce_video_run(&m->video, now);
        m->stall += 1;
        return pce_vce_read(&m->video.vce, (uint8_t)off);
    case 0x0800:
        return m->io_buffer;
    case 0x0c00:
        return pce_timer_read(&m->timer, now, m->io_buffer);
    case 0x1000:
        return pce_pad_read(&m->pad);
    case 0x1400:
        switch (off & 3) {
        case 2:
            return (uint8_t)((m->irq_disable & 7) | (m->io_buffer & 0xf8));
        case 3:
            pce_machine_run(m, now);
            return (uint8_t)((m->irq2_line ? PCE_IRQ_IRQ2 : 0) | (pce_video_irq(&m->video) ? PCE_IRQ_IRQ1 : 0) |
                             (m->timer.line ? PCE_IRQ_TIMER : 0) | (m->io_buffer & 0xf8));
        default:
            return m->io_buffer;
        }
    default:
        return 0xff;
    }
}

void pce_write(pce_machine *m, uint64_t now, uint32_t addr, uint8_t d)
{
    uint8_t bank = (uint8_t)(addr >> 13);
    uint32_t off = addr & 0x1fffu;
    m->stall = 0;
    if (bank < 0x80) {
        if (m->mapper == PCE_MAPPER_SF2 && bank == 0 && off >= 0x1ff0 && off <= 0x1ff3)
            m->sf2_window = off & 3;
        return;
    }
    if (bank >= 0xf8 && bank <= 0xfb) {
        m->ram[(((uint32_t)(bank - 0xf8) << 13) | off) & (m->ram_size - 1)] = d;
        return;
    }
    if (bank != 0xff)
        return;
    switch (off & 0x1c00u) {
    case 0x0000:
        vdc_access(m, now, page_vdc(m, off));
        if (supergrafx(m))
            pce_vpc_write(&m->vpc, off, d);
        else
            pce_vdc_write(&m->vdc0, (uint8_t)off, d);
        return;
    case 0x0400:
        pce_video_run(&m->video, now);
        m->stall += 1;
        pce_vce_write(&m->video.vce, (uint8_t)off, d);
        return;
    case 0x0800:
        m->io_buffer = d;
        pce_psg_write(&m->psg, now, (uint8_t)off, d);
        return;
    case 0x0c00:
        m->io_buffer = d;
        pce_timer_write(&m->timer, now, (uint8_t)off, d);
        return;
    case 0x1000:
        m->io_buffer = d;
        pce_pad_write(&m->pad, d);
        return;
    case 0x1400:
        m->io_buffer = d;
        if ((off & 3) == 2)
            m->irq_disable = d & 7;
        else if ((off & 3) == 3) {
            pce_timer_run(&m->timer, now);
            m->timer.line = 0;
        }
        return;
    default:
        return;
    }
}

void pce_store(pce_machine *m, uint64_t now, uint8_t port, uint8_t d)
{
    static const uint8_t ports[3] = { 0, 2, 3 };
    m->stall = 0;
    if (supergrafx(m)) {
        vdc_access(m, now, m->vpc.vdc[m->vpc.select & 1]);
        pce_vpc_store(&m->vpc, ports[port % 3], d);
        return;
    }
    vdc_access(m, now, &m->vdc0);
    pce_vdc_write(&m->vdc0, ports[port % 3], d);
}

uint8_t pce_pending(pce_machine *m, uint64_t now)
{
    pce_machine_run(m, now);
    uint8_t p = 0;
    if (m->timer.line && !(m->irq_disable & PCE_IRQ_TIMER))
        p |= RL_MOS6502_PEND_TIMER;
    if (pce_video_irq(&m->video) && !(m->irq_disable & PCE_IRQ_IRQ1))
        p |= RL_MOS6502_PEND_IRQ;
    if (m->irq2_line && !(m->irq_disable & PCE_IRQ_IRQ2))
        p |= RL_MOS6502_PEND_IRQ2;
    return p;
}

uint64_t pce_next_event(const pce_machine *m)
{
    uint64_t v = pce_video_next_event(&m->video);
    uint64_t t = pce_timer_next_irq(&m->timer);
    return v < t ? v : t;
}
