/**
 * @file cart.c
 * @brief The cartridge boards (cart.h) and their registry by mapper number.
 *
 * Ported from ares (fc/cartridge/board/board.cpp and hvc-nrom.cpp), with the
 * pak files replaced by the descriptor's memories and the board dispatch by an
 * iNES mapper number table. It carries this notice:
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
#include "cart.h"

#include "boards.h"

#include <stdlib.h>
#include <string.h>

static uint8_t nrom_read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    if (address < 0x6000)
        return open_bus;
    if (address < 0x8000) {
        if (!c->desc.prg_ram_size)
            return open_bus;
        return c->prg_ram[(address - 0x6000u) % c->desc.prg_ram_size];
    }
    return c->desc.prg_rom[(address - 0x8000u) % c->desc.prg_rom_size];
}

static void nrom_write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    if (address < 0x6000 || address >= 0x8000 || !c->desc.prg_ram_size)
        return;
    c->prg_ram[(address - 0x6000u) % c->desc.prg_ram_size] = value;
}

static uint8_t nrom_read_chr(rl_nes_cart *c, uint16_t address)
{
    if (address & 0x2000)
        return c->vram4 ? c->vram4[address & 0xfff] : 0;
    if (c->desc.chr_rom_size)
        return c->desc.chr_rom[address % c->desc.chr_rom_size];
    if (c->desc.chr_ram_size)
        return c->chr_ram[address % c->desc.chr_ram_size];
    return 0;
}

static void nrom_write_chr(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    if (address & 0x2000) {
        if (c->vram4)
            c->vram4[address & 0xfff] = value;
        return;
    }
    if (!c->desc.chr_rom_size && c->desc.chr_ram_size)
        c->chr_ram[address % c->desc.chr_ram_size] = value;
}

static int nrom_nametable(rl_nes_cart *c, unsigned nt)
{
    switch (c->desc.mirroring) {
    case RL_NES_CART_MIRROR_VERTICAL:
        return (int)(nt & 1);
    case RL_NES_CART_MIRROR_FOUR_SCREEN:
        return -1;
    default:
        return (int)(nt >> 1);
    }
}

static const rl_nes_cart_ops nrom_ops = {
    .name = "NROM",
    .read_prg = nrom_read_prg,
    .write_prg = nrom_write_prg,
    .read_chr = nrom_read_chr,
    .write_chr = nrom_write_chr,
    .nametable = nrom_nametable,
};

static bool nrom_make(rl_nes_cart *c)
{
    if (c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN) {
        c->vram4 = malloc(4096);
        if (!c->vram4)
            return false;
        memset(c->vram4, 0xff, 4096);
    }
    c->ops = &nrom_ops;
    return true;
}

typedef struct board_entry {
    unsigned mapper;
    bool (*make)(rl_nes_cart *c);
} board_entry;

static const board_entry boards[] = {
    {0, nrom_make},
    {2, rl_nes_board_uxrom_make},
    {94, rl_nes_board_uxrom_make},
    {180, rl_nes_board_uxrom_make},
    {3, rl_nes_board_cnrom_make},
    {185, rl_nes_board_cnrom_make},
    {7, rl_nes_board_axrom_make},
    {1, rl_nes_board_sxrom_make},
    {4, rl_nes_board_txrom_make},
};

static const board_entry *find_board(unsigned mapper)
{
    for (size_t i = 0; i < sizeof boards / sizeof boards[0]; i++)
        if (boards[i].mapper == mapper)
            return &boards[i];
    return NULL;
}

bool rl_nes_cart_supported(unsigned mapper) { return find_board(mapper) != NULL; }

rl_nes_cart *rl_nes_cart_create(const rl_nes_cart_desc *desc)
{
    const board_entry *b = find_board(desc->mapper);
    if (!b || !desc->prg_rom || !desc->prg_rom_size || (desc->chr_rom_size && !desc->chr_rom))
        return NULL;
    rl_nes_cart *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->desc = *desc;
    if (desc->prg_ram_size) {
        c->prg_ram = malloc(desc->prg_ram_size);
        if (!c->prg_ram)
            goto fail;
        memset(c->prg_ram, 0xff, desc->prg_ram_size);
    }
    if (desc->chr_ram_size) {
        c->chr_ram = malloc(desc->chr_ram_size);
        if (!c->chr_ram)
            goto fail;
        memset(c->chr_ram, 0xff, desc->chr_ram_size);
    }
    if (!b->make(c))
        goto fail;
    return c;
fail:
    rl_nes_cart_free(c);
    return NULL;
}

void rl_nes_cart_free(rl_nes_cart *c)
{
    if (!c)
        return;
    if (c->ops && c->ops->destroy)
        c->ops->destroy(c);
    free(c->prg_ram);
    free(c->chr_ram);
    free(c->vram4);
    free(c);
}

static uint8_t ppu_read(void *ctx, uint16_t address)
{
    rl_nes_cart *c = ctx;
    return c->ops->read_chr ? c->ops->read_chr(c, address) : 0;
}

static void ppu_write(void *ctx, uint16_t address, uint8_t value)
{
    rl_nes_cart *c = ctx;
    if (c->ops->write_chr)
        c->ops->write_chr(c, address, value);
}

static int ppu_nametable(void *ctx, unsigned nt)
{
    rl_nes_cart *c = ctx;
    return c->ops->nametable ? c->ops->nametable(c, nt) : (int)((nt >> 1) & 1);
}

static void ppu_bus(void *ctx, uint16_t address)
{
    rl_nes_cart *c = ctx;
    if (c->ops->address_bus)
        c->ops->address_bus(c, address);
}

void rl_nes_cart_ppu(rl_nes_cart *c, rl_nes_ppu_cart *out)
{
    out->ctx = c;
    out->read_chr = ppu_read;
    out->write_chr = ppu_write;
    out->nametable = ppu_nametable;
    out->address_bus = ppu_bus;
}

uint8_t *rl_nes_cart_save_ram(rl_nes_cart *c, size_t *size)
{
    if (!c->desc.battery || !c->prg_ram) {
        *size = 0;
        return NULL;
    }
    *size = c->desc.prg_ram_size;
    return c->prg_ram;
}

void rl_nes_cart_power(rl_nes_cart *c)
{
    if (c->ops->power)
        c->ops->power(c);
}

void rl_nes_cart_reset(rl_nes_cart *c)
{
    if (c->ops->reset)
        c->ops->reset(c);
}
