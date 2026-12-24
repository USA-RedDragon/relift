/**
 * @file flash.c
 * @brief The cartridge flash chip's command set and block map.
 *
 * Ported from ares (ngp/cartridge/flash.cpp). It carries this notice:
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
#include "flash.h"

#include <string.h>

#define KIB 1024u

static void add_block(ngp_flash *f, uint32_t offset, uint32_t length)
{
    ngp_flash_sector *b = &f->blocks[f->count++];
    b->offset = offset;
    b->length = length;
    b->writable = true;
    b->dirty = false;
}

uint32_t ngp_flash_init(ngp_flash *f, uint8_t *rom, size_t len)
{
    memset(f, 0, sizeof *f);
    if (!len || !rom)
        return 0;
    uint32_t size = len <= 0x80000u ? 0x80000u : len <= 0x100000u ? 0x100000u : NGP_FLASH_MAX;
    f->rom = rom;
    f->size = size;
    f->vendor = 0x98;
    f->device = size == 0x80000u ? 0xAB : size == 0x100000u ? 0x2C : 0x2F;
    if (len < size)
        memset(rom + len, 0xFF, size - len);
    for (uint32_t i = 0; i < size / (64u * KIB) - 1u; i++)
        add_block(f, i * 64u * KIB, 64u * KIB);
    add_block(f, size - 64u * KIB, 32u * KIB);
    add_block(f, size - 32u * KIB, 8u * KIB);
    add_block(f, size - 24u * KIB, 8u * KIB);
    add_block(f, size - 16u * KIB, 16u * KIB);
    return size;
}

static void overlay(ngp_flash *f, bool on)
{
    if (on == f->overlay || !f->rom)
        return;
    if (on) {
        memcpy(f->saved, f->rom, 4);
        f->rom[0] = f->vendor;
        f->rom[1] = f->device;
        f->rom[2] = 0x02;
        f->rom[3] = 0x80;
    } else {
        memcpy(f->rom, f->saved, 4);
    }
    f->overlay = on;
}

static void status(ngp_flash *f, ngp_flash_mode mode)
{
    f->mode = mode;
    if (mode == NGP_FLASH_READ)
        f->index = 0;
    if (mode == NGP_FLASH_INDEX)
        f->index++;
    overlay(f, mode == NGP_FLASH_READ_ID);
}

void ngp_flash_reset(ngp_flash *f)
{
    f->index = 0;
    status(f, NGP_FLASH_READ);
}

int ngp_flash_block(const ngp_flash *f, uint32_t addr)
{
    for (unsigned i = 0; i < f->count; i++)
        if (addr >= f->blocks[i].offset && addr < f->blocks[i].offset + f->blocks[i].length)
            return (int)i;
    return -1;
}

static uint8_t *byte_at(ngp_flash *f, uint32_t addr)
{
    if (f->overlay && addr < 4)
        return &f->saved[addr];
    return &f->rom[addr];
}

bool ngp_flash_program(ngp_flash *f, uint32_t addr, uint8_t data)
{
    int b = ngp_flash_block(f, addr);
    if (b < 0 || !f->blocks[b].writable)
        return false;
    uint8_t *p = byte_at(f, addr);
    if (*p != (uint8_t)(*p & data)) {
        *p &= data;
        f->blocks[b].dirty = true;
        f->modified = true;
    }
    f->programs++;
    return true;
}

bool ngp_flash_erase(ngp_flash *f, unsigned b)
{
    if (b >= f->count || !f->blocks[b].writable)
        return false;
    for (uint32_t i = 0; i < f->blocks[b].length; i++)
        *byte_at(f, f->blocks[b].offset + i) = 0xFF;
    f->blocks[b].dirty = true;
    f->modified = true;
    f->erases++;
    return true;
}

bool ngp_flash_protect(ngp_flash *f, unsigned b)
{
    if (b >= f->count || !f->blocks[b].writable)
        return false;
    f->blocks[b].writable = false;
    f->blocks[b].dirty = true;
    f->modified = true;
    return true;
}

void ngp_flash_write(ngp_flash *f, uint32_t addr, uint8_t data)
{
    if (!f->rom)
        return;
    addr &= f->size - 1u;
    if (f->mode == NGP_FLASH_WRITE) {
        (void)ngp_flash_program(f, addr, data);
        status(f, NGP_FLASH_READ);
        return;
    }
    uint32_t command = addr & 0x7FFFu;
    unsigned i = f->index;
    bool at5555 = command == 0x5555, at2aaa = command == 0x2AAA;
    ngp_flash_mode next = NGP_FLASH_READ;
    if (data == 0xF0)
        next = NGP_FLASH_READ;
    else if ((i == 0 || i == 3) && at5555 && data == 0xAA)
        next = NGP_FLASH_INDEX;
    else if ((i == 1 || i == 4) && at2aaa && data == 0x55)
        next = NGP_FLASH_INDEX;
    else if (i == 2 && at5555 && (data == 0x80 || data == 0x9A))
        next = NGP_FLASH_INDEX;
    else if (i == 2 && at5555 && data == 0x90)
        next = NGP_FLASH_READ_ID;
    else if (i == 2 && at5555 && data == 0xA0)
        next = NGP_FLASH_WRITE;
    else if (i == 5 && at5555 && data == 0x10) {
        for (unsigned b = 0; b < f->count; b++)
            (void)ngp_flash_erase(f, b);
    } else if (i == 5 && (data == 0x30 || data == 0x9A)) {
        int b = ngp_flash_block(f, addr);
        if (b >= 0 && data == 0x30)
            (void)ngp_flash_erase(f, (unsigned)b);
        else if (b >= 0)
            (void)ngp_flash_protect(f, (unsigned)b);
    }
    status(f, next);
}

uint8_t ngp_flash_read(const ngp_flash *f, uint32_t addr)
{
    if (!f->rom)
        return 0;
    addr &= f->size - 1u;
    if (f->mode == NGP_FLASH_READ_ID) {
        switch (addr & 0x3FFFu) {
        case 0: return f->vendor;
        case 1: return f->device;
        case 2: return 0x02;
        case 3: return 0x80;
        default: return 0xFF;
        }
    }
    return f->rom[addr];
}
