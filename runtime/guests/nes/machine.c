/**
 * @file machine.c
 * @brief The CPU bus of the NES and Famicom (machine.h).
 *
 * Ported from ares (fc/cpu/memory.cpp readBus, writeBus, readIO and writeIO,
 * fc/cpu/timing.cpp read, write and dma, fc/controller/gamepad/gamepad.cpp).
 * It carries this notice:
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

#include <stdbool.h>
#include <string.h>

void rl_nes_machine_init(rl_nes_machine *m, rl_nes_region region)
{
    memset(m, 0, sizeof *m);
    memset(m->wram, 0xff, sizeof m->wram);
    m->ram = m->wram;
    m->region = (uint8_t)region;
    rl_nes_ppu_init(&m->ppu, (rl_nes_ppu_region)region);
    rl_nes_apu_init(&m->apu, (rl_nes_apu_region)region);
}

void rl_nes_machine_set_cart(rl_nes_machine *m, rl_nes_cart *cart)
{
    m->cart = cart;
    rl_nes_ppu_cart pc = {0};
    if (cart) {
        cart->ppu = &m->ppu;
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
    m->oam_dma_pending = 0;
}

void rl_nes_machine_step(rl_nes_machine *m)
{
    m->odd_cycle ^= 1;
    m->cycle++;
}

static uint8_t pad_data(rl_nes_pad *p)
{
    if (p->latched)
        return p->held & RL_NES_PAD_A;
    switch (p->counter++) {
    case 0:
        return p->a;
    case 1:
        return p->b;
    case 2:
        return p->select;
    case 3:
        return p->start;
    case 4:
        return p->up;
    case 5:
        return p->down;
    case 6:
        return p->left;
    case 7:
        return p->right;
    }
    p->counter = 8;
    return 1;
}

static void pad_latch(rl_nes_pad *p, uint8_t level)
{
    if (p->latched == level)
        return;
    p->latched = level;
    p->counter = 0;
    if (level)
        return;
    uint8_t h = p->held;
    p->a = (h & RL_NES_PAD_A) != 0;
    p->b = (h & RL_NES_PAD_B) != 0;
    p->select = (h & RL_NES_PAD_SELECT) != 0;
    p->start = (h & RL_NES_PAD_START) != 0;
    uint8_t up = (h & RL_NES_PAD_UP) != 0, down = (h & RL_NES_PAD_DOWN) != 0;
    uint8_t left = (h & RL_NES_PAD_LEFT) != 0, right = (h & RL_NES_PAD_RIGHT) != 0;
    if (!(up & down)) {
        p->y_hold = 0;
        p->up = up;
        p->down = down;
    } else if (!p->y_hold) {
        p->y_hold = 1;
        uint8_t t = p->up;
        p->up = p->down;
        p->down = t;
    }
    if (!(left & right)) {
        p->x_hold = 0;
        p->left = left;
        p->right = right;
    } else if (!p->x_hold) {
        p->x_hold = 1;
        uint8_t t = p->left;
        p->left = p->right;
        p->right = t;
    }
}

void rl_nes_machine_set_pad(rl_nes_machine *m, unsigned port, uint8_t held)
{
    if (port < 2)
        m->pad[port].held = held;
}

static uint8_t io_read(rl_nes_machine *m, uint16_t address)
{
    if (address == 0x4015)
        return rl_nes_apu_read_status(&m->apu, m->open_bus, m->cycle);
    if (address == 0x4016) {
        uint8_t d = pad_data(&m->pad[0]);
        return (uint8_t)((m->open_bus & 0xe0) | (d & 1) | ((d & 2) << 2) | ((d & 4) << 2));
    }
    if (address == 0x4017) {
        uint8_t d = pad_data(&m->pad[1]);
        return (uint8_t)((m->open_bus & 0xe0) | (d & 1) | ((d & 2) << 2) | ((d & 4) << 2));
    }
    return m->open_bus;
}

uint8_t rl_nes_machine_read_bus(rl_nes_machine *m, uint16_t address)
{
    rl_nes_cart *c = m->cart;
    if (c)
        c->cycle = m->cycle;
    uint8_t data = c && c->ops->read_prg ? c->ops->read_prg(c, address, m->open_bus) : m->open_bus;
    if (address <= 0x1fff)
        return m->ram[address & 0x7ff];
    if (address <= 0x3fff)
        return rl_nes_ppu_read(&m->ppu, address, m->cycle);
    if (address <= 0x4017)
        return io_read(m, address);
    return data;
}

void rl_nes_machine_write_bus(rl_nes_machine *m, uint16_t address, uint8_t value)
{
    rl_nes_cart *c = m->cart;
    if (c)
        c->cycle = m->cycle;
    if (c && c->ops->write_prg)
        c->ops->write_prg(c, address, value);
    if (address <= 0x1fff) {
        m->ram[address & 0x7ff] = value;
    } else if (address <= 0x3fff) {
        rl_nes_ppu_write(&m->ppu, address, value, m->open_bus, m->cycle);
    } else if (address == 0x4014) {
        m->oam_dma_page = value;
        m->oam_dma_pending = 1;
    } else if (address == 0x4016) {
        pad_latch(&m->pad[0], value & 1);
        pad_latch(&m->pad[1], value & 1);
    } else if (address <= 0x4017) {
        rl_nes_apu_write(&m->apu, address, value, m->cycle);
    }
}

static void dma_step(rl_nes_machine *m)
{
    rl_nes_machine_step(m);
    rl_nes_apu_run_to(&m->apu, m->cycle);
}

static void dma(rl_nes_machine *m, uint16_t address)
{
    bool oam_write_ready = false;
    uint8_t oam_counter = 0;
    bool skip_dummy_reads = address == 0x4016 || address == 0x4017;

    m->open_bus = rl_nes_machine_read_bus(m, address);
    dma_step(m);

    while (m->apu.dmc_dma_pending || m->oam_dma_pending) {
        if (m->odd_cycle) {
            if (m->oam_dma_pending && oam_write_ready) {
                rl_nes_cart *c = m->cart;
                if (c)
                    c->cycle = m->cycle;
                if (c && c->ops->write_prg)
                    c->ops->write_prg(c, 0x2004, m->open_bus);
                rl_nes_ppu_oam_dma_write(&m->ppu, m->open_bus, m->cycle);
                dma_step(m);
                oam_write_ready = false;
                if (++oam_counter == 0)
                    m->oam_dma_pending = 0;
            } else {
                m->apu.dmc_dma_dummy_read = 1;
                if (!skip_dummy_reads)
                    m->open_bus = rl_nes_machine_read_bus(m, address);
                dma_step(m);
            }
        } else {
            if (m->apu.dmc_dma_pending && m->apu.dmc_dma_dummy_read) {
                m->open_bus = rl_nes_machine_read_bus(m, rl_nes_apu_dmc_dma_address(&m->apu));
                dma_step(m);
                rl_nes_apu_dmc_dma_fill(&m->apu, m->open_bus);
            } else if (m->oam_dma_pending) {
                if (m->apu.dmc_dma_pending)
                    m->apu.dmc_dma_dummy_read = 1;
                m->open_bus = rl_nes_machine_read_bus(m, (uint16_t)(m->oam_dma_page << 8 | oam_counter));
                dma_step(m);
                oam_write_ready = true;
            } else {
                m->apu.dmc_dma_dummy_read = 1;
                if (!skip_dummy_reads)
                    m->open_bus = rl_nes_machine_read_bus(m, address);
                dma_step(m);
            }
        }
    }
}

uint8_t rl_nes_machine_read(rl_nes_machine *m, uint16_t address)
{
    rl_nes_apu_run_to(&m->apu, m->cycle);
    if (m->oam_dma_pending || m->apu.dmc_dma_pending)
        dma(m, address);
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
        return m->ram[address & 0x7ff];
    if (address < 0x4020 || !m->cart || !m->cart->ops->read_prg)
        return 0;
    return m->cart->ops->read_prg(m->cart, address, 0);
}
