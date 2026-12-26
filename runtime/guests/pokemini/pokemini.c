/**
 * @file pokemini.c
 * @brief The Pokémon Mini machine: memory map, register dispatch, power-on
 * state, the PRC's bus, the sound device's timer feed and the S1C88 hooks. Relift's own code from the
 * pokemon-mini.net hardware documentation; the power-on values of the
 * registers follow PokeMini, checked by check/oracle/pokemini.
 */
#include "pokemini.h"

#include <string.h>

static const uint8_t power_on[POKEMINI_IO_SIZE] = {
    [0x00] = 0x7Fu, [0x01] = 0x20u, [0x02] = 0x5Cu, [0x10] = 0x08u, [0x50] = 0xFFu, [0x52] = 0xFFu,
    [0x54] = 0x01u, [0x55] = 0x01u, [0x60] = 0x32u, [0x61] = 0x64u, [0x81] = 0x07u, [0xFE] = 0x40u,
    [0xFF] = 0xFFu,
};

pokemini_io pokemini_io_class(uint8_t reg)
{
    if (reg <= 0x02u)
        return POKEMINI_IO_SYSTEM;
    if (pm_timers_owns(reg))
        return POKEMINI_IO_TIMERS;
    if (pm_irq_owns(reg))
        return POKEMINI_IO_IRQ;
    if (pm_prc_owns(reg))
        return POKEMINI_IO_PRC;
    if (reg >= 0xFEu)
        return POKEMINI_IO_LCD;
    if (pm_audio_owns(reg))
        return POKEMINI_IO_AUDIO;
    if (reg == 0x10u || (reg >= 0x44u && reg <= 0x47u) || (reg >= 0x50u && reg <= 0x55u) ||
        (reg >= 0x60u && reg <= 0x62u) || (reg >= 0xF0u && reg <= 0xF7u))
        return POKEMINI_IO_LATER;
    return POKEMINI_IO_OPEN;
}

static void timer_irq(void *opaque, uint8_t irq, uint64_t when)
{
    pokemini *m = opaque;
    (void)when;
    pm_irq_raise(&m->irq, irq);
}

static void prc_irq(void *opaque, uint8_t irq, uint64_t when)
{
    pokemini *m = opaque;
    (void)when;
    pm_irq_raise(&m->irq, irq);
}

static uint8_t prc_bus(void *opaque, uint32_t addr)
{
    pokemini *m = opaque;
    if (addr >= POKEMINI_MEM_SIZE)
        return m->open_bus;
    if (addr >= POKEMINI_IO_BASE && addr < POKEMINI_CART_BASE)
        return pokemini_io_peek(m, (uint8_t)addr);
    return m->mem[addr];
}

static uint8_t bus_read(void *opaque, uint32_t addr, uint64_t now)
{
    return pokemini_io_read(opaque, (uint8_t)addr, now);
}

static void bus_write(void *opaque, uint32_t addr, uint8_t value, uint64_t now)
{
    pokemini_io_write(opaque, (uint8_t)addr, value, now);
}

static uint8_t ints_pending(void *opaque, uint8_t *entry)
{
    const pokemini *m = opaque;
    return pm_irq_pending(&m->irq, entry);
}

static size_t mirror_size(size_t len)
{
    size_t size = 1;
    while (size < len)
        size <<= 1;
    return size;
}

int pokemini_init(pokemini *m, uint8_t *mem, const uint8_t *rom, size_t rom_len)
{
    if (!mem || (!rom && rom_len) || rom_len > POKEMINI_MEM_SIZE)
        return -1;
    memset(m, 0, sizeof *m);
    m->mem = mem;
    memset(mem, 0xFF, POKEMINI_MEM_SIZE);
    size_t size = mirror_size(rom_len ? rom_len : 1u);
    for (uint32_t a = POKEMINI_CART_BASE; a < POKEMINI_MEM_SIZE; a++) {
        size_t off = a & (size - 1u);
        mem[a] = off < rom_len ? rom[off] : 0xFFu;
    }
    memset(mem + POKEMINI_IO_BASE, 0, POKEMINI_IO_SIZE);
    memcpy(m->sys, power_on, sizeof m->sys);
    memcpy(m->latch, power_on, sizeof m->latch);
    pm_irq_reset(&m->irq);
    pm_timers_reset(&m->timers, timer_irq, m);
    pm_lcd_reset(&m->lcd, 0);
    pm_audio_reset(&m->audio, &m->timers, 0);
    pm_prc_reset(&m->prc, mem + POKEMINI_RAM_BASE, prc_bus, m, &m->lcd, prc_irq, m);
    m->bus.opaque = m;
    m->bus.read = bus_read;
    m->bus.write = bus_write;
    m->ints.opaque = m;
    m->ints.pending = ints_pending;
    return 0;
}

static void run_timers(pokemini *m, uint64_t now)
{
    while (m->timers.now < now) {
        uint64_t t = pm_timers_next_event(&m->timers);
        if (t > now)
            t = now;
        pm_timers_catch_up(&m->timers, t);
        pm_audio_run(&m->audio, t);
    }
    pm_audio_run(&m->audio, now);
}

void pokemini_catch_up(pokemini *m, uint64_t now)
{
    run_timers(m, now);
    pm_prc_catch_up(&m->prc, now);
}

uint64_t pokemini_next_event(const pokemini *m)
{
    uint64_t t = pm_timers_next_event(&m->timers);
    uint64_t p = pm_prc_next_event(&m->prc);
    return p < t ? p : t;
}

uint64_t pokemini_stall_end(pokemini *m, uint64_t now)
{
    run_timers(m, now);
    return pm_prc_stall_end(&m->prc, now);
}

const uint8_t *pokemini_frame(const pokemini *m) { return m->lcd.frame; }

uint8_t pokemini_io_peek(pokemini *m, uint8_t reg)
{
    switch (pokemini_io_class(reg)) {
    case POKEMINI_IO_SYSTEM:
        return m->sys[reg];
    case POKEMINI_IO_IRQ:
        return pm_irq_read(&m->irq, reg);
    case POKEMINI_IO_PRC:
        return pm_prc_peek(&m->prc, reg);
    case POKEMINI_IO_LCD:
        return pm_lcd_peek(&m->lcd, reg);
    case POKEMINI_IO_LATER:
        return m->latch[reg];
    case POKEMINI_IO_AUDIO:
        return pm_audio_read(&m->audio, reg);
    case POKEMINI_IO_TIMERS:
        return pm_timers_read(&m->timers, m->timers.now, reg);
    default:
        return m->open_bus;
    }
}

uint8_t pokemini_io_read(pokemini *m, uint8_t reg, uint64_t now)
{
    pokemini_catch_up(m, now);
    switch (pokemini_io_class(reg)) {
    case POKEMINI_IO_SYSTEM:
        return m->sys[reg];
    case POKEMINI_IO_TIMERS:
        return pm_timers_read(&m->timers, now, reg);
    case POKEMINI_IO_IRQ:
        return pm_irq_read(&m->irq, reg);
    case POKEMINI_IO_PRC:
        return pm_prc_read_reg(&m->prc, now, reg);
    case POKEMINI_IO_LCD:
        return reg == 0xFEu ? pm_lcd_status(&m->lcd) : pm_lcd_read(&m->lcd);
    case POKEMINI_IO_AUDIO:
        return pm_audio_read(&m->audio, reg);
    case POKEMINI_IO_LATER:
        m->unhandled[reg]++;
        return m->latch[reg];
    default:
        return m->open_bus;
    }
}

void pokemini_io_write(pokemini *m, uint8_t reg, uint8_t value, uint64_t now)
{
    pokemini_catch_up(m, now);
    switch (pokemini_io_class(reg)) {
    case POKEMINI_IO_SYSTEM:
        m->sys[reg] = value;
        return;
    case POKEMINI_IO_TIMERS:
        pm_timers_write(&m->timers, now, reg, value);
        pm_audio_run(&m->audio, now);
        return;
    case POKEMINI_IO_IRQ:
        pm_irq_write(&m->irq, reg, value);
        return;
    case POKEMINI_IO_PRC:
        pm_prc_write(&m->prc, now, reg, value);
        return;
    case POKEMINI_IO_LCD:
        if (reg == 0xFEu)
            pm_lcd_command(&m->lcd, value);
        else
            pm_lcd_write(&m->lcd, value);
        return;
    case POKEMINI_IO_AUDIO:
        pm_audio_write(&m->audio, now, reg, value);
        return;
    case POKEMINI_IO_LATER:
        m->unhandled[reg]++;
        m->latch[reg] = value;
        return;
    default:
        return;
    }
}

void pokemini_raise(pokemini *m, uint8_t irq, uint64_t now)
{
    pokemini_catch_up(m, now);
    pm_irq_raise(&m->irq, irq);
}

const rl_s1c88_bus *pokemini_bus(const pokemini *m) { return &m->bus; }

const rl_s1c88_ints *pokemini_ints(const pokemini *m) { return &m->ints; }
