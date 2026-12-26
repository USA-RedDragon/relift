/**
 * @file board_axrom.c
 * @brief AxROM (iNES mapper 7): a 32 KiB PRG bank and the single-screen nametable page, both set by any write to 0x8000 to 0xFFFF; no bus conflicts, as ares models it.
 *
 * Ported from ares (fc/cartridge/board/hvc-axrom.cpp), with the pak files replaced by the descriptor's
 * memories. It carries this notice:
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
#include "boards.h"

#include <stdlib.h>

typedef struct axrom {
    uint8_t program_bank;
    uint8_t mirror;
} axrom;

static uint8_t read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    axrom *b = c->mapper;
    if (address < 0x8000)
        return open_bus;
    return rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, (uint32_t)b->program_bank << 15 | (address & 0x7fffu));
}

static void write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    axrom *b = c->mapper;
    if (address < 0x8000)
        return;
    b->program_bank = value & 15u;
    b->mirror = (value >> 4) & 1u;
}

static uint8_t read_chr(rl_nes_cart *c, uint16_t address)
{
    if (address & 0x2000)
        return 0;
    if (c->desc.chr_rom_size)
        return rl_nes_board_rom_read(c->desc.chr_rom, c->desc.chr_rom_size, address);
    if (c->desc.chr_ram_size)
        return c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, address)];
    return 0xa5;
}

static void write_chr(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    if (address & 0x2000)
        return;
    if (c->desc.chr_ram_size)
        c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, address)] = value;
}

static int nametable(rl_nes_cart *c, unsigned nt)
{
    (void)nt;
    return ((axrom *)c->mapper)->mirror;
}

static void power(rl_nes_cart *c) { ((axrom *)c->mapper)->program_bank = 0x0f; }

static const rl_nes_cart_ops ops = {
    .name = "AxROM",
    .read_prg = read_prg,
    .write_prg = write_prg,
    .read_chr = read_chr,
    .write_chr = write_chr,
    .nametable = nametable,
    .power = power,
};

bool rl_nes_board_axrom_make(rl_nes_cart *c)
{
    if ((c->desc.chr_ram_size && !rl_nes_board_pow2(c->desc.chr_ram_size)) || c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN)
        return false;
    axrom *b = calloc(1, sizeof *b);
    if (!b)
        return false;
    c->mapper = b;
    c->ops = &ops;
    return true;
}
