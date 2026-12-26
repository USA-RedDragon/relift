/**
 * @file machine.c
 * @brief The CPU bus of the NES and Famicom (machine.h).
 *
 * Ported from ares (fc/cpu/memory.cpp readBus and writeBus, fc/cpu/timing.cpp
 * read and write). It carries this notice:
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
#include "machine.h"

#include <string.h>

void rl_nes_machine_init(rl_nes_machine *m, rl_nes_region region)
{
    memset(m, 0, sizeof *m);
    memset(m->wram, 0xff, sizeof m->wram);
    m->region = (uint8_t)region;
    rl_nes_ppu_init(&m->ppu, (rl_nes_ppu_region)region);
    rl_nes_apu_init(&m->apu, (rl_nes_apu_region)region);
}

void rl_nes_machine_set_cart(rl_nes_machine *m, rl_nes_cart *cart)
{
    m->cart = cart;
    rl_nes_ppu_cart pc = {0};
    if (cart) {
        rl_nes_cart_ppu(cart, &pc);
        rl_nes_cart_power(cart);
    }
    rl_nes_ppu_set_cart(&m->ppu, &pc);
}

void rl_nes_machine_reset(rl_nes_machine *m)
{
    rl_nes_ppu_run_to(&m->ppu, m->cycle);
    rl_nes_apu_run_to(&m->apu, m->cycle);
    rl_nes_ppu_reset(&m->ppu);
    rl_nes_apu_reset(&m->apu);
    if (m->cart)
        rl_nes_cart_reset(m->cart);
    m->odd_cycle = 0;
}

void rl_nes_machine_step(rl_nes_machine *m)
{
    m->odd_cycle ^= 1;
    m->cycle++;
}

static uint8_t io_read(rl_nes_machine *m, uint16_t address)
{
    if (address == 0x4015)
        return rl_nes_apu_read_status(&m->apu, m->open_bus, m->cycle);
    return m->open_bus;
}

uint8_t rl_nes_machine_read_bus(rl_nes_machine *m, uint16_t address)
{
    rl_nes_cart *c = m->cart;
    uint8_t data = c && c->ops->read_prg ? c->ops->read_prg(c, address, m->open_bus) : m->open_bus;
    if (address <= 0x1fff)
        return m->wram[address & 0x7ff];
    if (address <= 0x3fff)
        return rl_nes_ppu_read(&m->ppu, address, m->cycle);
    if (address <= 0x4017)
        return io_read(m, address);
    return data;
}

void rl_nes_machine_write_bus(rl_nes_machine *m, uint16_t address, uint8_t value)
{
    rl_nes_cart *c = m->cart;
    if (c && c->ops->write_prg)
        c->ops->write_prg(c, address, value);
    if (address <= 0x1fff) {
        m->wram[address & 0x7ff] = value;
    } else if (address <= 0x3fff) {
        rl_nes_ppu_write(&m->ppu, address, value, m->open_bus, m->cycle);
    } else if (address <= 0x4017) {
        rl_nes_apu_write(&m->apu, address, value, m->cycle);
    }
}

uint8_t rl_nes_machine_read(rl_nes_machine *m, uint16_t address)
{
    uint8_t data = rl_nes_machine_read_bus(m, address);
    if (address != 0x4015)
        m->open_bus = data;
    rl_nes_machine_step(m);
    return data;
}

void rl_nes_machine_write(rl_nes_machine *m, uint16_t address, uint8_t value)
{
    rl_nes_machine_write_bus(m, address, value);
    m->open_bus = value;
    rl_nes_machine_step(m);
}

uint8_t rl_nes_machine_peek(rl_nes_machine *m, uint16_t address)
{
    if (address <= 0x1fff)
        return m->wram[address & 0x7ff];
    if (address < 0x4020 || !m->cart || !m->cart->ops->read_prg)
        return 0;
    return m->cart->ops->read_prg(m->cart, address, 0);
}
