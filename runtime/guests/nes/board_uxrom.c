/**
 * @file board_uxrom.c
 * @brief UxROM (iNES mappers 2, 94 and 180): a 16 KiB PRG bank switched by any write to 0x8000 to 0xFFFF and the other half fixed; no bus conflicts, as ares models it.
 *
 * Ported from ares (fc/cartridge/board/hvc-uxrom.cpp), with the pak files replaced by the descriptor's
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

typedef enum uxrom_revision { UNROM, UNROMA, UN1ROM } uxrom_revision;

typedef struct uxrom {
    uxrom_revision revision;
    uint8_t program_bank;
} uxrom;

static uint8_t read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    uxrom *b = c->mapper;
    if (address < 0x6000)
        return open_bus;
    if (address < 0x8000) {
        if (!c->desc.prg_ram_size)
            return open_bus;
        return c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address)];
    }
    uint8_t bank;
    if ((address >> 14 & 1) == 0)
        bank = b->revision == UNROMA ? 0x00 : b->program_bank;
    else
        bank = b->revision == UNROMA ? b->program_bank : 0xff;
    return rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, (uint32_t)bank << 14 | (address & 0x3fffu));
}

static void write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    uxrom *b = c->mapper;
    if (address < 0x6000)
        return;
    if (address < 0x8000) {
        if (c->desc.prg_ram_size)
            c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address)] = value;
        return;
    }
    b->program_bank = value;
    if (b->revision == UN1ROM)
        b->program_bank >>= 2;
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
    return c->desc.mirroring == RL_NES_CART_MIRROR_VERTICAL ? (int)(nt & 1) : (int)(nt >> 1);
}

static const rl_nes_cart_ops ops = {
    .name = "UxROM",
    .read_prg = read_prg,
    .write_prg = write_prg,
    .read_chr = read_chr,
    .write_chr = write_chr,
    .nametable = nametable,
};

bool rl_nes_board_uxrom_make(rl_nes_cart *c)
{
    if ((c->desc.prg_ram_size && !rl_nes_board_pow2(c->desc.prg_ram_size)) ||
        (c->desc.chr_ram_size && !rl_nes_board_pow2(c->desc.chr_ram_size)) ||
        c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN)
        return false;
    uxrom *b = calloc(1, sizeof *b);
    if (!b)
        return false;
    b->revision = c->desc.mapper == 180 ? UNROMA : c->desc.mapper == 94 ? UN1ROM : UNROM;
    c->mapper = b;
    c->ops = &ops;
    return true;
}
