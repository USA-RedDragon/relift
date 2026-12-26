/**
 * @file board_cnrom.c
 * @brief CNROM (iNES mappers 3 and 185): 32 KiB of PRG and an 8 KiB CHR bank written to 0x8000 to 0xFFFF, ANDed with the PRG byte the ROM drives (the bus conflict); mapper 185 is the board with the security diode, which shows CHR only after the key write.
 *
 * Ported from ares (fc/cartridge/board/hvc-cnrom.cpp), with the pak files replaced by the descriptor's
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

#define SECURITY_KEY 0x11

typedef struct cnrom {
    bool security;
    uint8_t character_bank;
    bool character_enable;
} cnrom;

static uint8_t read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    if (address < 0x6000)
        return open_bus;
    if (address < 0x8000) {
        if (!c->desc.prg_ram_size)
            return open_bus;
        return c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address)];
    }
    return rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, address & 0x7fffu);
}

static void write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    cnrom *b = c->mapper;
    if (address < 0x6000)
        return;
    if (address < 0x8000) {
        if (c->desc.prg_ram_size)
            c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address)] = value;
        return;
    }
    b->character_bank = (uint8_t)((value & rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, address & 0x7fffu)) & 3u);
    b->character_enable = value == SECURITY_KEY;
}

static uint8_t read_chr(rl_nes_cart *c, uint16_t address)
{
    cnrom *b = c->mapper;
    if (address & 0x2000)
        return 0;
    if (b->security) {
        if (!b->character_enable)
            return 0xff;
        return rl_nes_board_rom_read(c->desc.chr_rom, c->desc.chr_rom_size, address & 0x1fffu);
    }
    return rl_nes_board_rom_read(c->desc.chr_rom, c->desc.chr_rom_size, (uint32_t)b->character_bank << 13 | (address & 0x1fffu));
}

static int nametable(rl_nes_cart *c, unsigned nt)
{
    return c->desc.mirroring == RL_NES_CART_MIRROR_VERTICAL ? (int)(nt & 1) : (int)(nt >> 1);
}

static const rl_nes_cart_ops ops = {
    .name = "CNROM",
    .read_prg = read_prg,
    .write_prg = write_prg,
    .read_chr = read_chr,
    .nametable = nametable,
};

bool rl_nes_board_cnrom_make(rl_nes_cart *c)
{
    if ((c->desc.prg_ram_size && !rl_nes_board_pow2(c->desc.prg_ram_size)) || !c->desc.chr_rom_size ||
        c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN)
        return false;
    cnrom *b = calloc(1, sizeof *b);
    if (!b)
        return false;
    b->security = c->desc.mapper == 185;
    c->mapper = b;
    c->ops = &ops;
    return true;
}
