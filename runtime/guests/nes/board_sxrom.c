/**
 * @file board_sxrom.c
 * @brief SxROM (iNES mapper 1, MMC1 as ares builds it for iNES: the SXROM board with an MMC1B2): the five-write serial shift register, writes on consecutive CPU cycles ignored, PRG modes 0 to 3, 4 KiB and 8 KiB CHR banking, the four mirroring modes, the PRG RAM enable, and the 512 KiB PRG and 32 KiB PRG RAM banking through the CHR bank bits.
 *
 * Ported from ares (fc/cartridge/board/hvc-sxrom.cpp), with the pak files replaced by the descriptor's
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

typedef struct sxrom {
    uint64_t last_write;
    bool written;
    uint8_t shift_count, shift_value, mirror_mode, program_mode, program_size, character_mode;
    uint8_t character_bank[2];
    uint8_t program_bank;
    uint8_t ram_disable;
} sxrom;

static uint32_t program_rom_address(const sxrom *b, uint16_t address)
{
    unsigned region = (address & 0x4000) != 0;
    unsigned bank = ((unsigned)(b->program_bank & ~1u) | region) & 31u;
    if (b->program_size == 1) {
        bank = region == 0 ? 0x0u : 0xfu;
        if (region != b->program_mode)
            bank = b->program_bank;
    }
    bank = (bank & ~16u) | ((unsigned)(b->character_bank[0] >> 4 & 1u) << 4);
    return (uint32_t)bank << 14 | (address & 0x3fffu);
}

static uint32_t program_ram_address(const sxrom *b, uint16_t address)
{
    uint32_t bank = b->character_bank[0] >> 2 & 3u;
    return bank << 13 | (address & 0x1fffu);
}

static uint32_t character_address(const sxrom *b, uint16_t address)
{
    unsigned region = (address & 0x1000) != 0;
    unsigned bank = b->character_bank[region] & 31u;
    if (b->character_mode == 0)
        bank = ((unsigned)(b->character_bank[0] & ~1u) | region) & 31u;
    return (uint32_t)bank << 12 | (address & 0xfffu);
}

static uint8_t read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    sxrom *b = c->mapper;
    if ((address & 0xe000) == 0x6000) {
        if (!c->desc.prg_ram_size || b->ram_disable)
            return 0x00;
        return c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, program_ram_address(b, address))];
    }
    if (address & 0x8000)
        return rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, program_rom_address(b, address));
    return open_bus;
}

static void write_register(sxrom *b, uint16_t address, uint8_t value, uint64_t cycle)
{
    if (b->written && cycle < b->last_write + 2)
        return;
    b->written = true;
    b->last_write = cycle;
    if (value & 0x80) {
        b->shift_count = 0;
        b->program_size = 1;
        b->program_mode = 1;
        return;
    }
    b->shift_value = (uint8_t)(((value & 1u) << 4 | b->shift_value >> 1) & 31u);
    if (++b->shift_count != 5)
        return;
    b->shift_count = 0;
    switch (address >> 13 & 3) {
    case 0:
        b->mirror_mode = b->shift_value & 3u;
        b->program_mode = b->shift_value >> 2 & 1u;
        b->program_size = b->shift_value >> 3 & 1u;
        b->character_mode = b->shift_value >> 4 & 1u;
        break;
    case 1:
        b->character_bank[0] = b->shift_value & 31u;
        break;
    case 2:
        b->character_bank[1] = b->shift_value & 31u;
        break;
    case 3:
        b->program_bank = b->shift_value & 15u;
        b->ram_disable = b->shift_value >> 4 & 1u;
        break;
    }
}

static void write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    sxrom *b = c->mapper;
    if ((address & 0xe000) == 0x6000) {
        if (!c->desc.prg_ram_size || b->ram_disable)
            return;
        c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, program_ram_address(b, address))] = value;
        return;
    }
    if (address & 0x8000)
        write_register(b, address, value, c->cycle);
}

static uint8_t read_chr(rl_nes_cart *c, uint16_t address)
{
    sxrom *b = c->mapper;
    if (address & 0x2000)
        return 0;
    if (c->desc.chr_rom_size)
        return rl_nes_board_rom_read(c->desc.chr_rom, c->desc.chr_rom_size, character_address(b, address));
    if (c->desc.chr_ram_size)
        return c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, character_address(b, address))];
    return 0xa5;
}

static void write_chr(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    sxrom *b = c->mapper;
    if (address & 0x2000)
        return;
    if (c->desc.chr_ram_size)
        c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, character_address(b, address))] = value;
}

static int nametable(rl_nes_cart *c, unsigned nt)
{
    switch (((sxrom *)c->mapper)->mirror_mode) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return (int)(nt & 1);
    default:
        return (int)(nt >> 1);
    }
}

static void power(rl_nes_cart *c)
{
    sxrom *b = c->mapper;
    b->program_mode = 1;
    b->program_size = 1;
    b->character_bank[1] = 1;
}

static const rl_nes_cart_ops ops = {
    .name = "SxROM",
    .read_prg = read_prg,
    .write_prg = write_prg,
    .read_chr = read_chr,
    .write_chr = write_chr,
    .nametable = nametable,
    .power = power,
};

bool rl_nes_board_sxrom_make(rl_nes_cart *c)
{
    if ((c->desc.prg_ram_size && !rl_nes_board_pow2(c->desc.prg_ram_size)) ||
        (c->desc.chr_ram_size && !rl_nes_board_pow2(c->desc.chr_ram_size)) ||
        c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN)
        return false;
    sxrom *b = calloc(1, sizeof *b);
    if (!b)
        return false;
    c->mapper = b;
    c->ops = &ops;
    return true;
}
