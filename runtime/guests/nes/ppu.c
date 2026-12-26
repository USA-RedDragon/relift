/**
 * @file ppu.c
 * @brief The 2C02, 2C07 and Dendy picture unit, with catch-up timing.
 *
 * Ported from ares (fc/ppu/ppu.cpp, render.cpp, scroll.cpp, sprite.cpp,
 * memory.cpp and model.cpp), with the per-scanline coroutine replaced by a
 * state machine that runs the same work one dot at a time. It carries this
 * notice:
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
#include "ppu.h"

#include <string.h>

static const uint8_t cgram_boot[32] = {
    0x09, 0x01, 0x00, 0x01, 0x00, 0x02, 0x02, 0x0D, 0x08, 0x10, 0x08, 0x24, 0x00, 0x00, 0x04, 0x2C,
    0x09, 0x01, 0x34, 0x03, 0x00, 0x04, 0x00, 0x14, 0x08, 0x3A, 0x00, 0x02, 0x00, 0x20, 0x2C, 0x08,
};

static inline unsigned bits(unsigned value, unsigned shift, unsigned width)
{
    return (value >> shift) & ((1u << width) - 1);
}

static inline uint16_t set_bits(uint16_t word, unsigned shift, unsigned width, unsigned value)
{
    uint16_t mask = (uint16_t)(((1u << width) - 1) << shift);
    return (uint16_t)((word & ~mask) | ((value << shift) & mask));
}

static inline unsigned tile_x(uint16_t a) { return bits(a, 0, 5); }
static inline unsigned tile_y(uint16_t a) { return bits(a, 5, 5); }
static inline unsigned nametable_x(uint16_t a) { return bits(a, 10, 1); }
static inline unsigned nametable_y(uint16_t a) { return bits(a, 11, 1); }
static inline unsigned fine_y(uint16_t a) { return bits(a, 12, 3); }
static inline unsigned nametable_bits(uint16_t a) { return bits(a, 10, 2); }
static inline unsigned attr_x(uint16_t a) { return bits(a, 2, 3); }
static inline unsigned attr_y(uint16_t a) { return bits(a, 7, 3); }

static inline bool enable(const rl_nes_ppu *p) { return p->bg_enable || p->sprite_enable; }

static inline bool rendering(const rl_nes_ppu *p)
{
    return enable(p) && (p->ly < 240 || p->ly == p->scanlines - 1u);
}

static inline bool evaluates_sprites(const rl_nes_ppu *p, unsigned y)
{
    return y < 240 || (y >= p->eval_start && y <= p->eval_end);
}

static inline bool restricts_oam(const rl_nes_ppu *p, unsigned y)
{
    return evaluates_sprites(p, y) || y == p->scanlines - 1u;
}

static void bus(rl_nes_ppu *p, uint16_t address)
{
    if (p->cart.address_bus)
        p->cart.address_bus(p->cart.ctx, address & 0x3fff);
}

static int nametable_page(const rl_nes_ppu *p, unsigned nt)
{
    if (p->cart.nametable)
        return p->cart.nametable(p->cart.ctx, nt);
    switch (p->mirroring) {
    case RL_NES_PPU_MIRROR_HORIZONTAL:
        return (int)(nt >> 1);
    case RL_NES_PPU_MIRROR_VERTICAL:
        return (int)(nt & 1);
    case RL_NES_PPU_MIRROR_SINGLE0:
        return 0;
    case RL_NES_PPU_MIRROR_SINGLE1:
        return 1;
    default:
        return -1;
    }
}

static uint8_t chr_read(rl_nes_ppu *p, uint16_t address)
{
    if (address & 0x2000) {
        int page = nametable_page(p, (address >> 10) & 3);
        if (page >= 0)
            return p->ciram[((unsigned)page << 10) | (address & 0x3ff)];
    }
    return p->cart.read_chr ? p->cart.read_chr(p->cart.ctx, address) : 0;
}

static void chr_write(rl_nes_ppu *p, uint16_t address, uint8_t value)
{
    if (address & 0x2000) {
        int page = nametable_page(p, (address >> 10) & 3);
        if (page >= 0) {
            p->ciram[((unsigned)page << 10) | (address & 0x3ff)] = value;
            return;
        }
    }
    if (p->cart.write_chr)
        p->cart.write_chr(p->cart.ctx, address, value);
}

static uint8_t read_cgram(const rl_nes_ppu *p, unsigned address)
{
    address &= 31;
    if ((address & 3) == 0)
        address &= ~0x10u;
    uint8_t data = p->cgram[address];
    if (p->grayscale)
        data &= 0x30;
    return data & 0x3f;
}

static void write_cgram(rl_nes_ppu *p, unsigned address, uint8_t data)
{
    address &= 31;
    data &= 0x3f;
    p->cgram[address] = data;
    if ((address & 3) == 0)
        p->cgram[address ^ 0x10] = data;
}

static uint8_t load_chr(rl_nes_ppu *p, uint16_t address)
{
    if (!enable(p))
        return 0;
    p->bus_address = address & 0x3fff;
    bus(p, address);
    return chr_read(p, address);
}

static void increment_x(rl_nes_ppu *p)
{
    unsigned tx = (tile_x(p->vram) + 1) & 31;
    p->vram = set_bits(p->vram, 0, 5, tx);
    if (tx == 0)
        p->vram = set_bits(p->vram, 10, 1, nametable_x(p->vram) + 1);
}

static void increment_y(rl_nes_ppu *p)
{
    unsigned fy = (fine_y(p->vram) + 1) & 7;
    p->vram = set_bits(p->vram, 12, 3, fy);
    if (fy != 0)
        return;
    unsigned ty = (tile_y(p->vram) + 1) & 31;
    p->vram = set_bits(p->vram, 5, 5, ty);
    if (ty == 30) {
        p->vram = set_bits(p->vram, 11, 1, nametable_y(p->vram) + 1);
        p->vram = set_bits(p->vram, 5, 5, 0);
    }
}

static void transfer_x(rl_nes_ppu *p)
{
    p->vram = set_bits(p->vram, 0, 5, tile_x(p->scroll));
    p->vram = set_bits(p->vram, 10, 1, nametable_x(p->scroll));
}

static void transfer_y(rl_nes_ppu *p)
{
    p->vram = set_bits(p->vram, 5, 5, tile_y(p->scroll));
    p->vram = set_bits(p->vram, 11, 1, nametable_y(p->scroll));
    p->vram = set_bits(p->vram, 12, 3, fine_y(p->scroll));
}

static void cycle_scroll(rl_nes_ppu *p)
{
    unsigned lx = p->lx;
    if (lx == 0)
        return;
    if (lx <= 256) {
        if (lx & 7)
            return;
        increment_x(p);
        if (lx == 256)
            increment_y(p);
        return;
    }
    if (lx == 257) {
        transfer_x(p);
        return;
    }
    if (p->ly == p->scanlines - 1u && lx >= 280 && lx <= 304) {
        transfer_y(p);
        return;
    }
    if (lx > 320 && lx <= 336) {
        if (lx & 7)
            return;
        increment_x(p);
    }
}

static void scroll_transfer_delay(rl_nes_ppu *p)
{
    if (!p->scroll_transfer_delay || --p->scroll_transfer_delay)
        return;
    bool is_rendering = rendering(p);
    bool is_x = is_rendering && p->lx != 0 && (p->lx & 7) == 0 && (p->lx <= 256 || p->lx > 320);
    bool is_y = is_rendering && p->lx == 256;
    if (is_x) {
        p->scroll = set_bits(p->scroll, 0, 5, tile_x(p->vram) & tile_x(p->scroll));
        p->scroll = set_bits(p->scroll, 10, 1, nametable_x(p->vram) & nametable_x(p->scroll));
    }
    if (is_y) {
        p->scroll = set_bits(p->scroll, 5, 5, tile_y(p->vram) & tile_y(p->scroll));
        p->scroll = set_bits(p->scroll, 11, 1, nametable_y(p->vram) & nametable_y(p->scroll));
        p->scroll = set_bits(p->scroll, 12, 3, fine_y(p->vram) & fine_y(p->scroll));
    }
    transfer_x(p);
    transfer_y(p);
    if (!is_rendering) {
        p->bus_address = p->vram & 0x3fff;
        bus(p, p->bus_address);
    }
}

static inline unsigned main_counter_index(const rl_nes_ppu *p) { return p->oam_address >> 2; }
static inline void main_counter_index_inc(rl_nes_ppu *p)
{
    p->oam_address = (uint8_t)((p->oam_address & 3) | (((p->oam_address >> 2) + 1) & 63) << 2);
}
static inline void main_counter_timing_inc(rl_nes_ppu *p)
{
    p->oam_address = (uint8_t)((p->oam_address & ~3) | ((p->oam_address + 1) & 3));
}
static inline unsigned main_counter_timing(const rl_nes_ppu *p) { return p->oam_address & 3; }

static void cycle_sprite_evaluation(rl_nes_ppu *p)
{
    unsigned lx = p->lx;
    if (lx == 0)
        return;
    if (lx <= 64) {
        if (lx & 1) {
            p->oam_data = 0xff;
        } else {
            p->soam[p->oam_temp_counter] = p->oam_data;
            p->oam_temp_counter = (p->oam_temp_counter + 1) & 31;
        }
        if (lx == 64)
            p->oam_temp_counter = 0;
        return;
    }
    if (lx <= 256) {
        if (lx & 1) {
            p->oam_data = p->oam[p->oam_address];
            return;
        }
        if (p->oam_main_overflow) {
            main_counter_index_inc(p);
            if (p->oam_temp_overflow)
                p->oam_data = p->soam[p->oam_temp_counter];
            return;
        }
        int32_t ly = p->ly == p->scanlines - 1u ? -1 : (int32_t)p->ly;
        uint32_t y = (uint32_t)ly - p->oam_data;
        if (p->oam_temp_overflow)
            p->oam_data = p->soam[p->oam_temp_counter];
        else
            p->soam[p->oam_temp_counter] = p->oam_data;
        unsigned temp_timing = p->oam_temp_counter & 3;
        if (temp_timing == 0) {
            if (p->oam_temp_overflow) {
                if (y >= p->sprite_height) {
                    main_counter_index_inc(p);
                    if (main_counter_index(p) == 0)
                        p->oam_main_overflow = 1;
                    main_counter_timing_inc(p);
                    return;
                }
                p->sprite_overflow = 1;
            } else {
                if (y >= p->sprite_height) {
                    p->oam_address &= ~3;
                    main_counter_index_inc(p);
                    if (main_counter_index(p) == 0)
                        p->oam_main_overflow = 1;
                    return;
                }
                p->oam_id[p->oam_temp_counter >> 2] = lx == 66 ? 0 : 1;
            }
            p->oam_temp_counter = (p->oam_temp_counter + 1) & 31;
            p->oam_address++;
            if (p->oam_address == 0)
                p->oam_main_overflow = 1;
        } else {
            p->oam_temp_counter = (p->oam_temp_counter + 1) & 31;
            p->oam_address++;
            if (p->oam_address == 0)
                p->oam_main_overflow = 1;
            if (p->oam_temp_counter == 0)
                p->oam_temp_overflow = 1;
            if ((p->oam_temp_counter & 3) == 0 && y >= p->sprite_height)
                p->oam_address &= ~3;
        }
        return;
    }
    if (lx <= 320) {
        unsigned m = (lx - 257) & 7;
        unsigned index = (((lx - 257) >> 3) << 2) + (m < 3 ? m : 3);
        p->oam_address = 0;
        p->oam_temp_counter = 0;
        p->oam_main_overflow = 0;
        p->oam_temp_overflow = 0;
        p->oam_data = p->soam[index];
        return;
    }
    if (lx <= 340)
        p->oam_data = p->soam[0];
}

static void cycle_prepare_sprite_evaluation(rl_nes_ppu *p)
{
    if (p->lx > 0 && p->lx <= 8 && main_counter_index(p) >= 2)
        p->oam[p->lx - 1] = p->oam[(p->oam_address & 0xf8) + p->lx - 1];
}

static unsigned bg_shift(rl_nes_ppu *p)
{
    if (!enable(p))
        return 0;
    unsigned mask = 0x8000u >> p->scroll_fine_x;
    unsigned palette = 0;
    palette |= p->tiledata_lo & mask ? 1 : 0;
    palette |= p->tiledata_hi & mask ? 2 : 0;
    palette |= p->attribute_lo & mask ? 4 : 0;
    palette |= p->attribute_hi & mask ? 8 : 0;
    p->tiledata_lo = (uint16_t)(p->tiledata_lo << 1);
    p->tiledata_hi = (uint16_t)(p->tiledata_hi << 1);
    p->tiledata_hi |= 1;
    p->attribute_lo = (uint16_t)(p->attribute_lo << 1);
    p->attribute_hi = (uint16_t)(p->attribute_hi << 1);
    return palette;
}

static void render_pixel(rl_nes_ppu *p)
{
    if (p->ly >= p->canvas_height)
        return;
    unsigned x = p->lx - 1u;
    unsigned object_palette = 0;
    bool object_priority = false;

    unsigned palette = bg_shift(p);
    if (!(palette & 3))
        palette = 0;
    if (!p->bg_enable)
        palette = 0;
    if (!p->bg_edge_enable && x < 8)
        palette = 0;

    if (!(p->ly >= p->visible_top && x >= p->visible_left && x <= p->visible_right))
        return;

    for (int s = 7; s >= 0; s--) {
        rl_nes_ppu_sprite *sp = &p->sprites[s];
        if (sp->id == 64)
            continue;
        if (!sp->x)
            sp->counting = 0;
        if (sp->counting) {
            sp->x--;
            continue;
        }
        if (!enable(p))
            continue;
        unsigned sprite_palette = 0;
        sprite_palette |= sp->tiledata_lo & 0x80 ? 1 : 0;
        sprite_palette |= sp->tiledata_hi & 0x80 ? 2 : 0;
        sp->tiledata_lo = (uint8_t)(sp->tiledata_lo << 1);
        sp->tiledata_hi = (uint8_t)(sp->tiledata_hi << 1);

        if (!p->sprite_enable)
            continue;
        if (!p->sprite_edge_enable && x < 8)
            continue;
        if (sprite_palette == 0)
            continue;
        if (sp->id == 0 && palette && x != 255)
            p->sprite_zero_hit = 1;
        sprite_palette |= (unsigned)(sp->attr & 3) << 2;
        object_priority = (sp->attr & 0x20) != 0;
        object_palette = 16 + sprite_palette;
    }
    if (object_palette && (palette == 0 || !object_priority))
        palette = object_palette;

    unsigned color;
    if (enable(p) || (p->vram & 0x3fff) < 0x3f00)
        color = (unsigned)p->emphasis << 6 | read_cgram(p, palette);
    else
        color = (unsigned)p->emphasis << 6 | read_cgram(p, p->vram);
    if (x < 256 && p->ly < 240)
        p->frame[p->ly * 256 + x] = (uint16_t)color;
}

static void apply_latch(rl_nes_ppu *p)
{
    p->attribute_lo = (uint16_t)((p->attribute_lo & 0xff00) | ((p->fetch_attribute & 1) ? 0xff : 0x00));
    p->attribute_hi = (uint16_t)((p->attribute_hi & 0xff00) | ((p->fetch_attribute & 2) ? 0xff : 0x00));
    p->tiledata_lo = (uint16_t)((p->tiledata_lo & 0xff00) | (p->fetch_lo & 0xff));
    p->tiledata_hi = (uint16_t)((p->tiledata_hi & 0xff00) | (p->fetch_hi & 0xff));
}

static uint8_t reverse8(uint8_t v)
{
    v = (uint8_t)((v & 0xf0) >> 4 | (v & 0x0f) << 4);
    v = (uint8_t)((v & 0xcc) >> 2 | (v & 0x33) << 2);
    v = (uint8_t)((v & 0xaa) >> 1 | (v & 0x55) << 1);
    return v;
}

static void fetch_background(rl_nes_ppu *p, unsigned sub, bool visible)
{
    switch (sub) {
    case 0:
        p->fetch_nametable = load_chr(p, (uint16_t)(0x2000 | (p->vram & 0xfff)));
        p->fetch_tileaddr = p->bg_address | p->fetch_nametable << 4 | fine_y(p->vram);
        break;
    case 2: {
        unsigned a = visible ? (0x23c0u | nametable_bits(p->vram) << 10 | attr_y(p->vram) << 3 | attr_x(p->vram))
                             : (0x23c0u | nametable_bits(p->vram) << 10 | (tile_y(p->vram) >> 2) << 3 | tile_x(p->vram) >> 2);
        unsigned attribute = load_chr(p, (uint16_t)a);
        if (tile_y(p->vram) & 2)
            attribute >>= 4;
        if (tile_x(p->vram) & 2)
            attribute >>= 2;
        p->fetch_attribute = attribute;
        break;
    }
    case 4:
        p->fetch_lo = load_chr(p, (uint16_t)(p->fetch_tileaddr + 0));
        break;
    case 6:
        p->fetch_hi = load_chr(p, (uint16_t)(p->fetch_tileaddr + 8));
        break;
    default:
        break;
    }
}

static void fetch_sprite(rl_nes_ppu *p, unsigned s, unsigned sub)
{
    rl_nes_ppu_sprite *sp = &p->sprites[s];
    switch (sub) {
    case 0:
        load_chr(p, (uint16_t)(0x2000 | (p->vram & 0xfff)));
        break;
    case 2:
        load_chr(p, (uint16_t)(0x23c0u | nametable_bits(p->vram) << 10 | (tile_y(p->vram) >> 2) << 3 | tile_x(p->vram) >> 2));
        p->fetch_tileaddr = p->sprite_height == 8
                                ? p->sprite_address + sp->tile * 16u
                                : (unsigned)(sp->tile & ~1) * 16u + (unsigned)(sp->tile & 1) * 0x1000u;
        break;
    case 4: {
        unsigned sy = (p->ly - sp->y) & (p->sprite_height - 1u);
        if (sp->attr & 0x80)
            sy ^= p->sprite_height - 1u;
        p->fetch_tileaddr += sy + (sy & 8);
        sp->tiledata_lo = load_chr(p, (uint16_t)(p->fetch_tileaddr + 0));
        if (sp->attr & 0x40)
            sp->tiledata_lo = reverse8(sp->tiledata_lo);
        break;
    }
    case 6:
        sp->tiledata_hi = load_chr(p, (uint16_t)(p->fetch_tileaddr + 8));
        if (sp->attr & 0x40)
            sp->tiledata_hi = reverse8(sp->tiledata_hi);
        break;
    default:
        break;
    }
}

static unsigned backdrop_value(const rl_nes_ppu *p)
{
    return p->fixed_backdrop ? p->backdrop_color : ((unsigned)p->emphasis << 6 | read_cgram(p, 0));
}

static void precode(rl_nes_ppu *p)
{
    unsigned lx = p->lx;
    unsigned L = p->scanlines;
    if (p->ly >= 240 && p->ly <= L - 2u) {
        if (lx == 340)
            p->end_of_line = 1;
        return;
    }
    if (lx == 0) {
        if (p->ly < p->canvas_height && p->ly < 240) {
            uint16_t b = (uint16_t)backdrop_value(p);
            for (unsigned i = 0; i < 256; i++)
                p->frame[p->ly * 256 + i] = b;
        }
        return;
    }
    if (lx <= 256) {
        unsigned sub = (lx - 1) & 7;
        if (lx == 1) {
            for (unsigned i = 0; i < 8; i++)
                p->oam_id[i] = 64;
        } else if (sub == 0) {
            apply_latch(p);
        }
        fetch_background(p, sub, true);
        render_pixel(p);
        return;
    }
    if (lx <= 320) {
        unsigned sub = (lx - 257) & 7;
        unsigned s = (lx - 257) >> 3;
        if (lx == 257) {
            apply_latch(p);
            for (unsigned n = 0; n < 8; n++) {
                p->sprites[n].id = p->oam_id[n];
                p->sprites[n].y = p->soam[4 * n + 0];
                p->sprites[n].tile = p->soam[4 * n + 1];
                p->sprites[n].attr = p->soam[4 * n + 2];
                p->sprites[n].x = p->soam[4 * n + 3];
            }
        }
        fetch_sprite(p, s, sub);
        return;
    }
    if (lx <= 336) {
        unsigned sub = (lx - 321) & 7;
        if (lx == 329)
            apply_latch(p);
        fetch_background(p, sub, false);
        bg_shift(p);
        return;
    }
    if (lx == 337) {
        apply_latch(p);
        load_chr(p, (uint16_t)(0x2000 | (p->vram & 0xfff)));
        p->skip = p->odd_skip && enable(p) && p->field == 1 && p->ly == L - 1u;
        return;
    }
    if (lx == 339) {
        load_chr(p, (uint16_t)(0x2000 | (p->vram & 0xfff)));
        if (enable(p)) {
            for (unsigned i = 0; i < 8; i++)
                p->sprites[i].counting = 1;
        }
        if (p->skip)
            p->end_of_line = 1;
        return;
    }
    if (lx == 340)
        p->end_of_line = 1;
}

static void nmi_set(rl_nes_ppu *p, bool level) { p->nmi_line = level ? 1 : 0; }

static void step_logic(rl_nes_ppu *p)
{
    unsigned L = p->scanlines;
    if (p->blocking_read)
        --p->blocking_read;
    scroll_transfer_delay(p);

    if (enable(p) && p->ly == L - 1u)
        cycle_prepare_sprite_evaluation(p);
    if (enable(p) && evaluates_sprites(p, p->ly))
        cycle_sprite_evaluation(p);
    if (enable(p) && (p->ly < 240 || p->ly == L - 1u))
        cycle_scroll(p);

    unsigned vbs = p->vblank_scanline;
    if (p->ly == vbs - 1u && p->lx == 1) {
        p->bus_address = p->vram & 0x3fff;
        bus(p, p->bus_address);
    }
    if (p->ly == vbs - 1u && p->lx == 340)
        p->nmi_hold = 1;
    if (p->ly == vbs && p->lx == 0)
        p->nmi_flag = p->nmi_hold;
    if (p->ly == vbs && p->lx == 2)
        nmi_set(p, p->nmi_enable && p->nmi_flag);

    if (p->ly == L - 2u && p->lx == 340) {
        p->sprite_zero_hit = 0;
        p->sprite_overflow = 0;
    }
    if (p->ly == L - 2u && p->lx == 340)
        p->nmi_hold = 0;
    if (p->ly == L - 1u && p->lx == 0)
        p->nmi_flag = p->nmi_hold;
    if (p->ly == L - 1u && p->lx == 2)
        nmi_set(p, p->nmi_enable && p->nmi_flag);
}

static void finish_frame(rl_nes_ppu *p)
{
    p->field = (p->field + 1) & 1;
    p->frames++;
    if (p->on_frame)
        p->on_frame(p->on_frame_ctx, p->frame);
}

static void scanline(rl_nes_ppu *p)
{
    p->lx = 0;
    if (++p->ly == p->scanlines) {
        p->ly = 0;
        finish_frame(p);
        p->mdr = 0;
    }
}

void rl_nes_ppu_dot(rl_nes_ppu *p)
{
    if (p->advance) {
        p->lx++;
        p->advance = 0;
        if (p->end_of_line) {
            p->end_of_line = 0;
            scanline(p);
        }
    }
    precode(p);
    step_logic(p);
    p->dots++;
    p->advance = 1;
}

uint64_t rl_nes_ppu_dots_for(const rl_nes_ppu *p, uint64_t cpu_cycle)
{
    return cpu_cycle * p->cpu_divider / p->ppu_divider + 1;
}

void rl_nes_ppu_run_to(rl_nes_ppu *p, uint64_t cpu_cycle)
{
    uint64_t target = rl_nes_ppu_dots_for(p, cpu_cycle);
    while (p->dots < target)
        rl_nes_ppu_dot(p);
}

static void clear_registers(rl_nes_ppu *p)
{
    p->scroll = 0;
    p->scroll_latch = 0;
    p->scroll_fine_x = 0;
    p->scroll_transfer_delay = 0;
    p->vram = 0;
    p->latch_data = 0;
    p->blocking_read = 0;
    p->bus_address = 0;
    p->mdr = 0;
    p->field = 0;
    p->lx = 0;
    p->ly = 0;
    p->nmi_hold = 0;
    p->nmi_flag = 0;
    p->rendering_read = 0;
    p->vram_increment = 1;
    p->sprite_address = 0;
    p->bg_address = 0;
    p->sprite_height = 8;
    p->master_select = 0;
    p->nmi_enable = 0;
    p->grayscale = 0;
    p->bg_edge_enable = 0;
    p->sprite_edge_enable = 0;
    p->bg_enable = 0;
    p->sprite_enable = 0;
    p->emphasis = 0;
    p->sprite_zero_hit = 0;
    p->attribute_lo = p->attribute_hi = p->tiledata_lo = p->tiledata_hi = 0;
    memset(p->oam_id, 0, sizeof p->oam_id);
    for (unsigned i = 0; i < 8; i++) {
        rl_nes_ppu_sprite s = {64, 0xff, 0xff, 0xff, 0xff, 0, 0, 0};
        p->sprites[i] = s;
    }
    p->sprite_overflow = 0;
    p->oam_address = 0;
    p->oam_data = 0;
    p->oam_main_overflow = 0;
    p->oam_temp_counter = 0;
    p->oam_temp_overflow = 0;
    p->fetch_nametable = p->fetch_tileaddr = p->fetch_attribute = p->fetch_lo = p->fetch_hi = 0;
    p->advance = 0;
    p->end_of_line = 0;
    p->skip = 0;
    p->nmi_line = 0;
    p->dots = 0;
    p->frames = 0;
}

void rl_nes_ppu_init(rl_nes_ppu *p, rl_nes_ppu_region region)
{
    rl_nes_ppu_cart cart = p->cart;
    rl_nes_ppu_frame_fn on_frame = p->on_frame;
    void *on_frame_ctx = p->on_frame_ctx;
    memset(p, 0, sizeof *p);
    p->cart = cart;
    p->on_frame = on_frame;
    p->on_frame_ctx = on_frame_ctx;
    memset(p->ciram, 0xff, sizeof p->ciram);
    memset(p->oam, 0xff, sizeof p->oam);
    memset(p->soam, 0xff, sizeof p->soam);
    memcpy(p->cgram, cgram_boot, sizeof p->cgram);
    p->mirroring = RL_NES_PPU_MIRROR_VERTICAL;
    p->region = (uint8_t)region;
    switch (region) {
    case RL_NES_PPU_PAL:
        p->cpu_divider = 16;
        p->ppu_divider = 5;
        p->scanlines = 312;
        p->vblank_scanline = 241;
        p->canvas_height = 288;
        p->eval_start = 264;
        p->eval_end = 310;
        p->visible_top = 1;
        p->visible_left = 2;
        p->visible_right = 253;
        p->odd_skip = 0;
        p->fixed_backdrop = 1;
        p->backdrop_color = 0x3f;
        break;
    case RL_NES_PPU_DENDY:
        p->cpu_divider = 15;
        p->ppu_divider = 5;
        p->scanlines = 312;
        p->vblank_scanline = 291;
        p->canvas_height = 242;
        p->eval_start = 1;
        p->eval_end = 0;
        p->visible_top = 0;
        p->visible_left = 0;
        p->visible_right = 255;
        break;
    default:
        p->cpu_divider = 12;
        p->ppu_divider = 4;
        p->scanlines = 262;
        p->vblank_scanline = 241;
        p->canvas_height = 242;
        p->eval_start = 1;
        p->eval_end = 0;
        p->visible_top = 0;
        p->visible_left = 0;
        p->visible_right = 255;
        p->odd_skip = 1;
        break;
    }
    clear_registers(p);
}

void rl_nes_ppu_reset(rl_nes_ppu *p)
{
    clear_registers(p);
}

void rl_nes_ppu_set_cart(rl_nes_ppu *p, const rl_nes_ppu_cart *cart)
{
    if (cart)
        p->cart = *cart;
    else
        memset(&p->cart, 0, sizeof p->cart);
}

void rl_nes_ppu_set_mirroring(rl_nes_ppu *p, rl_nes_ppu_mirroring mirroring)
{
    p->mirroring = (uint8_t)mirroring;
}

void rl_nes_ppu_set_frame_sink(rl_nes_ppu *p, rl_nes_ppu_frame_fn fn, void *ctx)
{
    p->on_frame = fn;
    p->on_frame_ctx = ctx;
}

bool rl_nes_ppu_nmi_line(const rl_nes_ppu *p)
{
    return p->nmi_line != 0;
}

void rl_nes_ppu_position(const rl_nes_ppu *p, unsigned *scanline_out, unsigned *dot)
{
    if (scanline_out)
        *scanline_out = p->ly;
    if (dot)
        *dot = p->lx;
}

uint16_t rl_nes_ppu_pixel(const rl_nes_ppu *p, unsigned x, unsigned y)
{
    return p->frame[y * 256 + x];
}

static uint8_t read_register(rl_nes_ppu *p, unsigned reg)
{
    uint8_t result = p->mdr;
    switch (reg) {
    case 2:
        result = (uint8_t)((result & ~0xe0) | p->sprite_overflow << 5 | p->sprite_zero_hit << 6 | p->nmi_flag << 7);
        p->scroll_latch = 0;
        p->nmi_hold = 0;
        p->nmi_flag = 0;
        nmi_set(p, false);
        break;
    case 4:
        result = p->oam[p->oam_address];
        if (restricts_oam(p, p->ly) && enable(p))
            result = p->oam_data;
        break;
    case 7: {
        if (p->blocking_read) {
            result = p->mdr;
            break;
        }
        uint16_t address = p->bus_address;
        result = p->latch_data;
        p->rendering_read = 0;
        p->latch_data = chr_read(p, address);
        p->rendering_read = 1;
        if (address >= 0x3f00)
            result = (uint8_t)(read_cgram(p, address) | (p->mdr & 0xc0));
        if (rendering(p)) {
            increment_x(p);
            increment_y(p);
        } else {
            p->vram = (uint16_t)((p->vram + p->vram_increment) & 0x7fff);
            p->bus_address = p->vram & 0x3fff;
            bus(p, p->bus_address);
        }
        p->blocking_read = 6;
        break;
    }
    default:
        break;
    }
    return p->mdr = result;
}

uint8_t rl_nes_ppu_read(rl_nes_ppu *p, uint16_t address, uint64_t cpu_cycle)
{
    rl_nes_ppu_run_to(p, cpu_cycle);
    return read_register(p, address & 7);
}

static void write_register(rl_nes_ppu *p, unsigned reg, uint8_t data, uint8_t open_bus)
{
    p->mdr = data;
    switch (reg) {
    case 0:
        p->scroll = set_bits(p->scroll, 10, 2, data & 3);
        if (p->lx == 257 && rendering(p))
            p->vram = set_bits(p->vram, 10, 1, open_bus & 1);
        p->vram_increment = (data & 4) ? 32 : 1;
        p->sprite_address = (data & 8) ? 0x1000 : 0x0000;
        p->bg_address = (data & 0x10) ? 0x1000 : 0x0000;
        p->sprite_height = (data & 0x20) ? 16 : 8;
        p->master_select = (data >> 6) & 1;
        p->nmi_enable = (data >> 7) & 1;
        nmi_set(p, p->nmi_enable && p->nmi_hold && p->nmi_flag);
        break;
    case 1:
        p->grayscale = data & 1;
        p->bg_edge_enable = (data >> 1) & 1;
        p->sprite_edge_enable = (data >> 2) & 1;
        p->bg_enable = (data >> 3) & 1;
        p->sprite_enable = (data >> 4) & 1;
        p->emphasis = (data >> 5) & 7;
        break;
    case 3:
        p->oam_address = data;
        break;
    case 4:
        if (restricts_oam(p, p->ly) && enable(p)) {
            main_counter_index_inc(p);
            p->oam_address &= ~3;
            return;
        }
        if (main_counter_timing(p) == 2)
            data &= ~0x1c;
        p->oam[p->oam_address] = data;
        p->oam_address++;
        break;
    case 5:
        if (p->scroll_latch++ == 0) {
            p->scroll_fine_x = data & 7;
            p->scroll = set_bits(p->scroll, 0, 5, data >> 3);
            if (p->lx == 257 && rendering(p))
                p->vram = set_bits(p->vram, 0, 5, open_bus >> 3);
        } else {
            p->scroll = set_bits(p->scroll, 12, 3, data & 7);
            p->scroll = set_bits(p->scroll, 5, 5, data >> 3);
        }
        p->scroll_latch &= 1;
        break;
    case 6:
        if (p->scroll_latch++ == 0) {
            p->scroll = set_bits(p->scroll, 8, 7, data & 0x3f);
            if (p->lx == 257 && rendering(p))
                p->vram = set_bits(p->vram, 10, 2, (open_bus >> 2) & 3);
        } else {
            p->scroll = set_bits(p->scroll, 0, 8, data);
            p->scroll_transfer_delay = 3;
        }
        p->scroll_latch &= 1;
        break;
    case 7: {
        uint16_t address = p->bus_address;
        if (address >= 0x3f00)
            write_cgram(p, address, data);
        else
            chr_write(p, address, data);
        if (rendering(p)) {
            increment_x(p);
            increment_y(p);
        } else {
            p->vram = (uint16_t)((p->vram + p->vram_increment) & 0x7fff);
            p->bus_address = p->vram & 0x3fff;
            bus(p, p->bus_address);
        }
        break;
    }
    default:
        break;
    }
}

void rl_nes_ppu_write(rl_nes_ppu *p, uint16_t address, uint8_t value, uint8_t cpu_open_bus, uint64_t cpu_cycle)
{
    rl_nes_ppu_run_to(p, cpu_cycle);
    write_register(p, address & 7, value, cpu_open_bus);
}

void rl_nes_ppu_oam_dma_write(rl_nes_ppu *p, uint8_t value, uint64_t cpu_cycle)
{
    rl_nes_ppu_run_to(p, cpu_cycle);
    write_register(p, 4, value, value);
}
