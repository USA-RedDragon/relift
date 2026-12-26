/**
 * @file board_txrom.c
 * @brief TxROM (iNES mapper 4: the MMC3 as ares builds it for iNES, a TLROM, and with submapper 1 the MMC6 of the HKROM board, which counts the scanline from the pattern reads and the $2006 writes it sees and has two 512-byte PRG RAM halves): the R0 to R7 bank registers with the PRG and CHR modes, mirroring, the PRG RAM enable and write protect, and the scanline counter clocked by filtered A12 rises on the PPU address bus with its six-cycle filter and the IRQ line the CPU sees one cycle later.
 *
 * Ported from ares (fc/cartridge/board/hvc-txrom.cpp), with the pak files replaced by the descriptor's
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

typedef struct txrom {
    uint64_t last_cycle;
    uint8_t character_mode, program_mode, bank_select;
    uint8_t program_bank[2];
    uint8_t character_bank[6];
    uint8_t mirror, ram_enable, ram_writable;
    uint8_t irq_latch, irq_counter, irq_enable, irq_delay, irq_line, irq_out;
    uint16_t character_address;
    bool mmc6;
    uint8_t ram_enable6, ram_readable[2], ram_writable6[2], character_latch;
} txrom;

static void run_to(rl_nes_cart *c, uint64_t cycle)
{
    txrom *b = c->mapper;
    if (cycle <= b->last_cycle)
        return;
    uint64_t steps = cycle - b->last_cycle;
    b->last_cycle = cycle;
    b->irq_delay = steps >= b->irq_delay ? 0 : (uint8_t)(b->irq_delay - steps);
    b->irq_out = b->irq_line;
}

static void irq_test(rl_nes_cart *c, uint16_t address);

static bool irq(const rl_nes_cart *c) { return ((const txrom *)c->mapper)->irq_out != 0; }

static uint8_t read_prg(rl_nes_cart *c, uint16_t address, uint8_t open_bus)
{
    txrom *b = c->mapper;
    if (b->mmc6 && address < 0x7000)
        return open_bus;
    if (address < 0x6000)
        return open_bus;
    if (b->mmc6 && address < 0x8000) {
        if (!b->ram_enable6 || (!b->ram_readable[0] && !b->ram_readable[1]))
            return open_bus;
        unsigned half = address >> 9 & 1u;
        if (!b->ram_readable[half])
            return 0x00;
        return c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, half << 9 | (address & 0x1ffu))];
    }
    if (address < 0x8000) {
        if (!b->ram_enable || !c->desc.prg_ram_size)
            return open_bus;
        return c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address & 0x1fffu)];
    }
    unsigned bank;
    switch (address >> 13 & 3) {
    case 0:
        bank = b->program_mode == 0 ? b->program_bank[0] : 0x3eu;
        break;
    case 1:
        bank = b->program_bank[1];
        break;
    case 2:
        bank = b->program_mode == 1 ? b->program_bank[0] : 0x3eu;
        break;
    default:
        bank = 0x3f;
        break;
    }
    return rl_nes_board_rom_read(c->desc.prg_rom, c->desc.prg_rom_size, bank << 13 | (address & 0x1fffu));
}

static void write_prg(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    txrom *b = c->mapper;
    run_to(c, c->cycle);
    if (b->mmc6 && address == 0x2006 && (b->character_latch ^= 1u))
        irq_test(c, (uint16_t)(value << 8));
    if (b->mmc6 && address < 0x7000)
        return;
    if (address < 0x6000)
        return;
    if (b->mmc6 && address < 0x8000) {
        if (!b->ram_enable6)
            return;
        unsigned half = address >> 9 & 1u;
        if (!b->ram_writable6[half])
            return;
        c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, half << 9 | (address & 0x1ffu))] = value;
        return;
    }
    if (address < 0x8000) {
        if (!b->ram_enable || !b->ram_writable)
            return;
        if (c->desc.prg_ram_size)
            c->prg_ram[rl_nes_board_ram_index(c->desc.prg_ram_size, address & 0x1fffu)] = value;
        return;
    }
    switch (address & 0xe001) {
    case 0x8000:
        b->bank_select = value & 7u;
        b->program_mode = value >> 6 & 1u;
        b->character_mode = value >> 7 & 1u;
        if (b->mmc6) {
            b->ram_enable6 = value >> 5 & 1u;
            if (!b->ram_enable6)
                b->ram_readable[0] = b->ram_readable[1] = b->ram_writable6[0] = b->ram_writable6[1] = 0;
        }
        break;
    case 0x8001:
        switch (b->bank_select) {
        case 0:
        case 1:
            b->character_bank[b->bank_select] = value & 0xfeu;
            break;
        case 2:
        case 3:
        case 4:
        case 5:
            b->character_bank[b->bank_select] = value;
            break;
        case 6:
            b->program_bank[0] = value & 0x3fu;
            break;
        default:
            b->program_bank[1] = value & 0x3fu;
            break;
        }
        break;
    case 0xa000:
        b->mirror = value & 1u;
        break;
    case 0xa001:
        if (b->mmc6) {
            if (!b->ram_enable6)
                break;
            b->ram_writable6[0] = value >> 4 & 1u;
            b->ram_readable[0] = value >> 5 & 1u;
            b->ram_writable6[1] = value >> 6 & 1u;
            b->ram_readable[1] = value >> 7 & 1u;
            break;
        }
        b->ram_writable = !(value >> 6 & 1u);
        b->ram_enable = value >> 7 & 1u;
        break;
    case 0xc000:
        b->irq_latch = value;
        break;
    case 0xc001:
        b->irq_counter = 0;
        break;
    case 0xe000:
        b->irq_enable = 0;
        b->irq_line = 0;
        break;
    default:
        b->irq_enable = 1;
        break;
    }
}

static uint32_t character_address(const txrom *b, uint16_t address)
{
    if (b->character_mode == 0) {
        if (address <= 0x07ff)
            return (uint32_t)b->character_bank[0] << 10 | (address & 0x7ffu);
        if (address <= 0x0fff)
            return (uint32_t)b->character_bank[1] << 10 | (address & 0x7ffu);
        if (address <= 0x13ff)
            return (uint32_t)b->character_bank[2] << 10 | (address & 0x3ffu);
        if (address <= 0x17ff)
            return (uint32_t)b->character_bank[3] << 10 | (address & 0x3ffu);
        if (address <= 0x1bff)
            return (uint32_t)b->character_bank[4] << 10 | (address & 0x3ffu);
        return (uint32_t)b->character_bank[5] << 10 | (address & 0x3ffu);
    }
    if (address <= 0x03ff)
        return (uint32_t)b->character_bank[2] << 10 | (address & 0x3ffu);
    if (address <= 0x07ff)
        return (uint32_t)b->character_bank[3] << 10 | (address & 0x3ffu);
    if (address <= 0x0bff)
        return (uint32_t)b->character_bank[4] << 10 | (address & 0x3ffu);
    if (address <= 0x0fff)
        return (uint32_t)b->character_bank[5] << 10 | (address & 0x3ffu);
    if (address <= 0x17ff)
        return (uint32_t)b->character_bank[0] << 10 | (address & 0x7ffu);
    return (uint32_t)b->character_bank[1] << 10 | (address & 0x7ffu);
}

static uint8_t read_chr(rl_nes_cart *c, uint16_t address)
{
    txrom *b = c->mapper;
    if (b->mmc6)
        irq_test(c, address);
    if (address & 0x2000)
        return 0;
    if (c->desc.chr_ram_size)
        return c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, character_address(b, address))];
    return rl_nes_board_rom_read(c->desc.chr_rom, c->desc.chr_rom_size, character_address(b, address));
}

static void write_chr(rl_nes_cart *c, uint16_t address, uint8_t value)
{
    txrom *b = c->mapper;
    if (b->mmc6)
        irq_test(c, address);
    if (address & 0x2000)
        return;
    if (c->desc.chr_ram_size)
        c->chr_ram[rl_nes_board_ram_index(c->desc.chr_ram_size, character_address(b, address))] = value;
}

static int nametable(rl_nes_cart *c, unsigned nt)
{
    return ((txrom *)c->mapper)->mirror ? (int)(nt >> 1) : (int)(nt & 1);
}

static void irq_test(rl_nes_cart *c, uint16_t address)
{
    txrom *b = c->mapper;
    if (!(b->character_address & 0x1000) && (address & 0x1000)) {
        bool clocking = b->irq_delay == 0;
        b->irq_delay = 6;
        if (clocking) {
            if (b->irq_counter == 0)
                b->irq_counter = (uint8_t)(b->irq_latch + 1u);
            if (--b->irq_counter == 0 && b->irq_enable)
                b->irq_line = 1;
        }
    }
    b->character_address = address;
}

static void address_bus(rl_nes_cart *c, uint16_t address)
{
    txrom *b = c->mapper;
    run_to(c, rl_nes_board_ppu_cycle(c, b->last_cycle));
    if (!b->mmc6)
        irq_test(c, address);
}

static void power(rl_nes_cart *c)
{
    txrom *b = c->mapper;
    if (!b->mmc6) {
        b->ram_enable = 1;
        b->ram_writable = 1;
    }
}

static const rl_nes_cart_ops ops = {
    .name = "TxROM",
    .read_prg = read_prg,
    .write_prg = write_prg,
    .read_chr = read_chr,
    .write_chr = write_chr,
    .nametable = nametable,
    .address_bus = address_bus,
    .run_to = run_to,
    .irq = irq,
    .power = power,
};

bool rl_nes_board_txrom_make(rl_nes_cart *c)
{
    if ((c->desc.prg_ram_size && !rl_nes_board_pow2(c->desc.prg_ram_size)) ||
        (c->desc.chr_ram_size && !rl_nes_board_pow2(c->desc.chr_ram_size)) ||
        (!c->desc.chr_ram_size && !c->desc.chr_rom_size) || c->desc.submapper == 3 ||
        (c->desc.submapper == 1 && c->desc.prg_ram_size != 1024) ||
        c->desc.mirroring == RL_NES_CART_MIRROR_FOUR_SCREEN)
        return false;
    txrom *b = calloc(1, sizeof *b);
    if (!b)
        return false;
    b->mmc6 = c->desc.submapper == 1;
    c->mapper = b;
    c->ops = &ops;
    return true;
}
