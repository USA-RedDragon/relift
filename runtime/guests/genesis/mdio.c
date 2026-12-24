/**
 * @file mdio.c
 * @brief The I/O chip's registers and the pads.
 *
 * Ported from ares (md/cpu/io.cpp, md/controller/port.cpp, port.hpp,
 * control-pad/control-pad.cpp and fighting-pad/fighting-pad.cpp), with the
 * pad's microsecond thread replaced by a deadline on the master clock. It
 * carries this notice:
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
#include "mdio.h"

#include <string.h>

static void port_power(md_io_port *p)
{
    uint8_t device = p->device;
    uint16_t buttons = p->buttons;
    memset(p, 0, sizeof *p);
    p->device = device;
    p->buttons = buttons;
    p->data_latch = 0x7F;
    p->data_lines = 0x7F;
    p->serial_tx = 0xFF;
    p->select = true;
}

void md_io_reset(md_io *io, uint32_t mclk, bool overseas, bool pal, bool no_expansion, bool model)
{
    memset(io, 0, sizeof *io);
    io->mclk = mclk;
    io->overseas = overseas;
    io->pal = pal;
    io->no_expansion = no_expansion;
    io->model = model;
    for (unsigned i = 0; i < 3; i++)
        port_power(&io->port[i]);
}

void md_io_connect(md_io *io, unsigned port, md_io_device device)
{
    if (port >= 3)
        return;
    md_io_port *p = &io->port[port];
    p->device = (uint8_t)device;
    p->select = true;
    p->counter = 0;
    p->timeout_at = 0;
}

void md_io_set_buttons(md_io *io, unsigned port, uint16_t buttons)
{
    if (port < 3)
        io->port[port].buttons = buttons;
}

static void expire(md_io_port *p, uint64_t now)
{
    if (p->timeout_at && now >= p->timeout_at) {
        p->counter = 0;
        p->timeout_at = 0;
    }
}

static void poll(md_io_port *p)
{
    uint16_t b = p->buttons;
    bool up = b & MD_PAD_UP, down = b & MD_PAD_DOWN, left = b & MD_PAD_LEFT, right = b & MD_PAD_RIGHT;
    if (!(up && down)) {
        p->y_hold = false;
        p->up = up;
        p->down = down;
    } else if (!p->y_hold) {
        bool t = p->up;
        p->y_hold = true;
        p->up = p->down;
        p->down = t;
    }
    if (!(left && right)) {
        p->x_hold = false;
        p->left = left;
        p->right = right;
    } else if (!p->x_hold) {
        bool t = p->left;
        p->x_hold = true;
        p->left = p->right;
        p->right = t;
    }
}

static uint8_t pad_data(const md_io_port *p)
{
    uint16_t b = p->buttons;
    uint8_t d = 0;
    unsigned c = p->device == MD_IO_PAD6 ? p->counter : 0;
    if (!p->select) {
        if (c == 0 || c == 1 || c == 4)
            d = (uint8_t)(p->up | p->down << 1 | 3u << 2);
        else if (c == 2)
            d = 0x0F;
        d |= (uint8_t)(((b & MD_PAD_A) ? 1u : 0u) << 4 | ((b & MD_PAD_START) ? 1u : 0u) << 5);
    } else {
        if (c == 3) {
            d = (uint8_t)(((b & MD_PAD_Z) ? 1u : 0u) | ((b & MD_PAD_Y) ? 1u : 0u) << 1 | ((b & MD_PAD_X) ? 1u : 0u) << 2 |
                          ((b & MD_PAD_MODE) ? 1u : 0u) << 3);
        } else {
            d = (uint8_t)(p->up | p->down << 1 | p->left << 2 | p->right << 3);
        }
        d |= (uint8_t)(((b & MD_PAD_B) ? 1u : 0u) << 4 | ((b & MD_PAD_C) ? 1u : 0u) << 5);
    }
    return (uint8_t)(~d & 0x3Fu);
}

static void pad_write(md_io *io, md_io_port *p, uint64_t now, uint8_t lines)
{
    bool th = lines & 0x40u;
    if (p->device == MD_IO_PAD6 && !p->select && th) {
        if (p->counter < 4)
            p->counter++;
        p->timeout_at = now + (uint64_t)io->mclk * MD_IO_PAD6_TIMEOUT_US / 1000000u;
    }
    p->select = th;
}

static void update(md_io *io, md_io_port *p, uint64_t now)
{
    uint8_t in = 0x7F, mask = 0x7F;
    if (p->device != MD_IO_NONE) {
        in = pad_data(p);
        mask = 0x3F;
    }
    uint8_t out_mask = (uint8_t)(0x80u | p->control);
    uint8_t prev = p->data_lines;
    uint8_t lines = (uint8_t)((in & mask) | (prev & ~mask));
    lines = (uint8_t)((p->data_latch & out_mask) | (lines & ~out_mask));
    p->data_lines = lines;
    if (p->device != MD_IO_NONE && prev != lines)
        pad_write(io, p, now, lines);
}

static uint8_t version(const md_io *io)
{
    return (uint8_t)((io->model ? 1u : 0u) | (io->no_expansion ? 0x20u : 0u) | (io->pal ? 0x40u : 0u) |
                     (io->overseas ? 0x80u : 0u));
}

uint8_t md_io_read(md_io *io, uint64_t now, unsigned reg)
{
    reg &= 15u;
    if (reg == 0)
        return version(io);
    if (reg <= 3) {
        md_io_port *p = &io->port[reg - 1];
        expire(p, now);
        if (p->device != MD_IO_NONE)
            poll(p);
        update(io, p, now);
        return p->data_lines;
    }
    if (reg <= 6)
        return io->port[reg - 4].control;
    md_io_port *p = &io->port[(reg - 7) / 3];
    switch ((reg - 7) % 3) {
    case 0:
        return p->serial_tx;
    case 1:
        return p->serial_rx;
    default:
        return p->serial_control;
    }
}

void md_io_write(md_io *io, uint64_t now, unsigned reg, uint8_t data)
{
    reg &= 15u;
    if (reg == 0)
        return;
    if (reg <= 3) {
        md_io_port *p = &io->port[reg - 1];
        expire(p, now);
        p->data_latch = data;
        update(io, p, now);
        return;
    }
    if (reg <= 6) {
        md_io_port *p = &io->port[reg - 4];
        expire(p, now);
        p->control = data;
        update(io, p, now);
        return;
    }
    md_io_port *p = &io->port[(reg - 7) / 3];
    switch ((reg - 7) % 3) {
    case 0:
        p->serial_tx = data;
        break;
    case 1:
        break;
    default:
        p->serial_control = (uint8_t)((p->serial_control & 0x07u) | (data & 0xF8u));
        break;
    }
}
