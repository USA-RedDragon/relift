/**
 * @file kge.c
 * @brief The K1GE and K2GE: registers and memories, sprite caching, the two
 * scroll planes, the window, the DAC priority stack and the raster timing.
 *
 * Ported from ares (ngp/kge/kge.cpp, memory.cpp, window.cpp, plane.cpp,
 * sprite.cpp, dac.cpp, color.cpp), with the CPU-synchronised thread replaced
 * by a catch-up loop over the same steps. It carries this notice:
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
#include "kge.h"

#include <string.h>

enum {
    PHASE_PIXELS = 0,
    PHASE_HBLANK = 1,
    PHASE_END = 2,
};

static bool is_k2(const ngp_kge *k)
{
    return k->s.model == NGP_KGE_K2;
}

static void emit(ngp_kge *k, ngp_kge_line_id line, bool level, uint64_t time)
{
    if (k->line)
        k->line(k->user, line, level, time);
}

static void defaults_io(ngp_kge_state *s)
{
    s->vlines = 0xC6;
    s->vcounter = 0;
    s->hcounter = 0;
    s->hblank_enable = 1;
    s->vblank_enable = 1;
    s->hblank_active = 0;
    s->vblank_active = 0;
    s->character_over = 0;
    s->plane_priority = 0;
}

static void cache_sprites(ngp_kge *k, uint8_t y)
{
    ngp_kge_state *s = &k->s;
    for (unsigned i = 0; i < NGP_KGE_SPRITES; i++)
        s->tiles[i].priority = 0;
    uint8_t count = 0;
    uint8_t px = 0;
    uint8_t py = 0;
    for (unsigned i = 0; i < NGP_KGE_SPRITES; i++) {
        const ngp_kge_object *o = &s->objects[i];
        uint8_t ox = o->hoffset;
        uint8_t oy = o->voffset;
        if (o->hchain)
            ox = (uint8_t)(ox + px);
        if (o->vchain)
            oy = (uint8_t)(oy + py);
        px = ox;
        py = oy;
        if (!o->priority)
            continue;
        ox = (uint8_t)(ox + s->sprite.hscroll);
        oy = (uint8_t)(y - (oy + s->sprite.vscroll));
        if (oy >= 8)
            continue;
        if (o->vflip)
            oy ^= 7u;
        ngp_kge_tile *t = &s->tiles[count++];
        t->x = ox;
        t->y = oy & 7u;
        t->character = o->character;
        t->priority = o->priority;
        t->palette = o->palette;
        t->hflip = o->hflip;
        t->code = o->code;
    }
}

static bool plane_render(const ngp_kge *k, unsigned which, uint8_t x, uint8_t y, uint8_t *color, uint8_t *priority)
{
    const ngp_kge_state *s = &k->s;
    const ngp_kge_plane *p = &s->plane[which];
    x = (uint8_t)(x + p->hscroll);
    y = (uint8_t)(y + p->vscroll);
    unsigned address = ((x >> 3) & 31u) | (((y >> 3) & 31u) << 5) | (which << 10);
    x &= 7u;
    y &= 7u;
    const ngp_kge_attribute *a = &s->attributes[address];
    if (a->hflip)
        x ^= 7u;
    if (a->vflip)
        y ^= 7u;
    unsigned index = s->characters[a->character][y][x];
    if (!index)
        return false;
    *priority = (uint8_t)((s->plane_priority ^ (which == 0)) & 1u);
    if (!is_k2(k))
        *color = p->palette[a->palette][index];
    else if (s->color_mode == 0)
        *color = (uint8_t)((a->code * 4u + index) & 63u);
    else
        *color = (uint8_t)((a->palette * 8u + p->palette[a->palette][index]) & 63u);
    return true;
}

static bool sprite_render(const ngp_kge *k, uint8_t x, uint8_t *color, uint8_t *priority)
{
    const ngp_kge_state *s = &k->s;
    for (unsigned i = 0; i < NGP_KGE_SPRITES; i++) {
        const ngp_kge_tile *t = &s->tiles[i];
        if (!t->priority)
            continue;
        uint8_t tx = (uint8_t)(x - t->x);
        if (tx >= 8)
            continue;
        if (t->hflip)
            tx ^= 7u;
        unsigned index = s->characters[t->character][t->y & 7u][tx];
        if (!index)
            continue;
        *priority = t->priority;
        if (!is_k2(k))
            *color = s->sprite.palette[t->palette][index];
        else if (s->color_mode == 0)
            *color = (uint8_t)((t->code * 4u + index) & 63u);
        else
            *color = (uint8_t)((t->palette * 8u + s->sprite.palette[t->palette][index]) & 63u);
        return true;
    }
    return false;
}

static uint16_t lookup(const ngp_kge *k, unsigned native, unsigned compatible, unsigned color)
{
    return k->s.colors[(k->s.color_mode == 0 ? native : compatible) + color];
}

static void render_pixel(ngp_kge *k, uint8_t x, uint8_t y)
{
    const ngp_kge_state *s = &k->s;
    uint16_t color = 0;
    uint8_t c1 = 0, p1 = 0, c2 = 0, p2 = 0, cs = 0, ps = 0;
    bool plane1 = plane_render(k, 0, x, y, &c1, &p1);
    bool plane2 = plane_render(k, 1, x, y, &c2, &p2);
    bool sprite = sprite_render(k, x, &cs, &ps);
    bool outside = !(x >= s->window_hoffset && y >= s->window_voffset &&
                     (unsigned)x < (unsigned)s->window_hoffset + s->window_hlength &&
                     (unsigned)y < (unsigned)s->window_voffset + s->window_vlength);
    bool k2 = is_k2(k);

    if (!(s->background_mode & 1u)) {
        color = s->background_color;
        if (k2)
            color = s->colors[0xF0 + color];
    }
    if (sprite && ps == 1) {
        color = cs;
        if (k2)
            color = lookup(k, 0x00, 0xC0, color);
    }
    if (plane1 && p1 == 0) {
        color = c1;
        if (k2)
            color = lookup(k, 0x40, 0xD0, color);
    }
    if (plane2 && p2 == 0) {
        color = c2;
        if (k2)
            color = lookup(k, 0x80, 0xE0, color);
    }
    if (sprite && ps == 2) {
        color = cs;
        if (k2)
            color = lookup(k, 0x00, 0xC0, color);
    }
    if (plane1 && p1 == 1) {
        color = c1;
        if (k2)
            color = lookup(k, 0x40, 0xD0, color);
    }
    if (plane2 && p2 == 1) {
        color = c2;
        if (k2)
            color = lookup(k, 0x80, 0xE0, color);
    }
    if (sprite && ps == 3) {
        color = cs;
        if (k2)
            color = lookup(k, 0x00, 0xC0, color);
    }
    if (outside) {
        color = s->window_color;
        if (k2)
            color = s->colors[0xF8 + color];
    }
    if (!k2 && s->negate)
        color ^= 7u;
    k->fb[(unsigned)y * NGP_KGE_WIDTH + x] = color;
}

static void enter_line(ngp_kge *k)
{
    ngp_kge_state *s = &k->s;
    s->px = 0;
    if (s->vcounter < NGP_KGE_HEIGHT) {
        s->row = s->vcounter;
        s->phase = PHASE_PIXELS;
    } else {
        s->phase = PHASE_END;
        s->next += NGP_KGE_LINE_CLOCKS - s->hcounter;
    }
}

static void step_once(ngp_kge *k)
{
    ngp_kge_state *s = &k->s;
    uint64_t time = s->next;
    if (s->phase == PHASE_PIXELS) {
        if (s->px == 0)
            cache_sprites(k, s->row);
        render_pixel(k, (uint8_t)s->px, s->row);
        s->hcounter = (uint16_t)((s->hcounter + 3u) & 0x3FFu);
        s->px++;
        s->next += 3;
        if (s->px == NGP_KGE_WIDTH)
            s->phase = PHASE_HBLANK;
    } else if (s->phase == PHASE_HBLANK) {
        if (s->vcounter <= 150) {
            s->hblank_active = 1;
            emit(k, NGP_KGE_TI0, !s->hblank_enable, time);
        }
        s->next += NGP_KGE_LINE_CLOCKS - s->hcounter;
        s->phase = PHASE_END;
    } else {
        s->hcounter = 0;
        s->hblank_active = 0;
        emit(k, NGP_KGE_TI0, true, time);
        s->vcounter++;
        if (s->vcounter == NGP_KGE_HEIGHT) {
            s->vblank_active = 1;
            emit(k, NGP_KGE_INT4, !s->vblank_enable, time);
            s->frames++;
            emit(k, NGP_KGE_FRAME, true, time);
        }
        if (s->vcounter == s->vlines) {
            s->hblank_active = 1;
            emit(k, NGP_KGE_TI0, !s->hblank_enable, time);
        }
        if (s->vcounter > s->vlines) {
            s->vcounter = 0;
            s->vblank_active = 0;
            s->character_over = 0;
            emit(k, NGP_KGE_INT4, true, time);
        }
        s->line_start = time;
        enter_line(k);
    }
}

void ngp_kge_reset(ngp_kge *k, ngp_kge_model model, ngp_kge_line_fn line, void *user)
{
    memset(k, 0, sizeof *k);
    k->line = line;
    k->user = user;
    ngp_kge_state *s = &k->s;
    s->model = model;
    s->led_control = 0x07;
    s->led_frequency = 0x80;
    defaults_io(s);
    s->next = 0;
    s->line_start = 0;
    enter_line(k);
}

void ngp_kge_catch_up(ngp_kge *k, uint64_t until)
{
    while (k->s.next <= until)
        step_once(k);
}

uint64_t ngp_kge_next(const ngp_kge *k)
{
    return k->s.next;
}

static uint8_t read_character(const ngp_kge_state *s, unsigned address)
{
    const uint8_t(*row)[8] = s->characters[(address >> 4) & 511u];
    const uint8_t *c = row[(address >> 1) & 7u];
    if (!(address & 1u))
        return (uint8_t)(c[7] | (c[6] << 2) | (c[5] << 4) | (c[4] << 6));
    return (uint8_t)(c[3] | (c[2] << 2) | (c[1] << 4) | (c[0] << 6));
}

static void write_character(ngp_kge_state *s, unsigned address, uint8_t data)
{
    uint8_t *c = s->characters[(address >> 4) & 511u][(address >> 1) & 7u];
    if (!(address & 1u)) {
        c[7] = data & 3u;
        c[6] = (data >> 2) & 3u;
        c[5] = (data >> 4) & 3u;
        c[4] = (data >> 6) & 3u;
    } else {
        c[3] = data & 3u;
        c[2] = (data >> 2) & 3u;
        c[1] = (data >> 4) & 3u;
        c[0] = (data >> 6) & 3u;
    }
}

static uint8_t read_object(const ngp_kge_state *s, unsigned address)
{
    const ngp_kge_object *o = &s->objects[(address >> 2) & 63u];
    switch (address & 3u) {
    case 0:
        return (uint8_t)o->character;
    case 1:
        return (uint8_t)(((o->character >> 8) & 1u) | (o->vchain << 1) | (o->hchain << 2) | (o->priority << 3) |
                         (o->palette << 5) | (o->vflip << 6) | (o->hflip << 7));
    case 2:
        return o->hoffset;
    default:
        return o->voffset;
    }
}

static void write_object(ngp_kge_state *s, unsigned address, uint8_t data)
{
    ngp_kge_object *o = &s->objects[(address >> 2) & 63u];
    switch (address & 3u) {
    case 0:
        o->character = (uint16_t)((o->character & 0x100u) | data);
        break;
    case 1:
        o->character = (uint16_t)((o->character & 0x0FFu) | ((data & 1u) << 8));
        o->vchain = (data >> 1) & 1u;
        o->hchain = (data >> 2) & 1u;
        o->priority = (data >> 3) & 3u;
        o->palette = (data >> 5) & 1u;
        o->vflip = (data >> 6) & 1u;
        o->hflip = (data >> 7) & 1u;
        break;
    case 2:
        o->hoffset = data;
        break;
    default:
        o->voffset = data;
        break;
    }
}

static uint8_t read_attribute(const ngp_kge_state *s, unsigned address)
{
    const ngp_kge_attribute *a = &s->attributes[(address >> 1) & 2047u];
    if (!(address & 1u))
        return (uint8_t)a->character;
    return (uint8_t)(((a->character >> 8) & 1u) | (a->code << 1) | (a->palette << 5) | (a->vflip << 6) | (a->hflip << 7));
}

static void write_attribute(ngp_kge_state *s, unsigned address, uint8_t data)
{
    ngp_kge_attribute *a = &s->attributes[(address >> 1) & 2047u];
    if (!(address & 1u)) {
        a->character = (uint16_t)((a->character & 0x100u) | data);
    } else {
        a->character = (uint16_t)((a->character & 0x0FFu) | ((data & 1u) << 8));
        a->code = (data >> 1) & 15u;
        a->palette = (data >> 5) & 1u;
        a->vflip = (data >> 6) & 1u;
        a->hflip = (data >> 7) & 1u;
    }
}

static uint8_t *palette_slot(ngp_kge_state *s, unsigned address)
{
    unsigned group = (address - 0x8100u) >> 3;
    unsigned index = address & 7u;
    ngp_kge_plane *p = group == 0 ? &s->sprite : &s->plane[group - 1];
    return &p->palette[index >> 2][index & 3u];
}

uint8_t ngp_kge_read(ngp_kge *k, uint64_t time, uint32_t address)
{
    ngp_kge_catch_up(k, time);
    const ngp_kge_state *s = &k->s;
    bool k2 = is_k2(k);
    address = 0x8000u | (address & 0x3FFFu);
    if (address >= 0x8200 && address <= 0x83FF) {
        if (!k2)
            return 0;
        uint16_t c = s->colors[(address & 0x1FFu) >> 1];
        return (address & 1u) ? (uint8_t)(c >> 8) & 15u : (uint8_t)c;
    }
    if (address >= 0x8800 && address <= 0x88FF)
        return read_object(s, address & 0xFFu);
    if (address >= 0x8C00 && address <= 0x8C3F)
        return k2 ? s->objects[address & 63u].code : 0;
    if (address >= 0x9000 && address <= 0x9FFF)
        return read_attribute(s, address & 0xFFFu);
    if (address >= 0xA000 && address <= 0xBFFF)
        return read_character(s, address & 0x1FFFu);
    if (address >= 0x8100 && address <= 0x8117) {
        unsigned group = (address - 0x8100u) >> 3;
        const ngp_kge_plane *p = group == 0 ? &s->sprite : &s->plane[group - 1];
        unsigned index = address & 7u;
        return p->palette[index >> 2][index & 3u] & 7u;
    }
    switch (address) {
    case 0x8000:
        return (uint8_t)((s->hblank_enable << 6) | (s->vblank_enable << 7));
    case 0x8002:
        return s->window_hoffset;
    case 0x8003:
        return s->window_voffset;
    case 0x8004:
        return s->window_hlength;
    case 0x8005:
        return s->window_vlength;
    case 0x8006:
        return s->vlines;
    case 0x8008:
        return (uint8_t)((s->hcounter >> 2) & 0xFFu);
    case 0x8009:
        return s->vcounter;
    case 0x8010:
        return (uint8_t)((s->vblank_active << 6) | (s->character_over << 7));
    case 0x8012:
        return (uint8_t)((s->window_color & 7u) | (s->negate << 7));
    case 0x8020:
        return s->sprite.hscroll;
    case 0x8021:
        return s->sprite.vscroll;
    case 0x8030:
        return (uint8_t)(s->plane_priority << 7);
    case 0x8032:
        return s->plane[0].hscroll;
    case 0x8033:
        return s->plane[0].vscroll;
    case 0x8034:
        return s->plane[1].hscroll;
    case 0x8035:
        return s->plane[1].vscroll;
    case 0x8118:
        if (!k2)
            return 0;
        return (uint8_t)((s->background_color & 7u) | ((s->background_unused & 7u) << 3) | ((s->background_mode & 3u) << 6));
    case 0x8400:
        return s->led_control;
    case 0x8402:
        return s->led_frequency;
    case 0x87E2:
        return k2 ? (uint8_t)(s->color_mode << 7) : 0;
    case 0x87FE:
        return 0x3F;
    default:
        return 0;
    }
}

void ngp_kge_write(ngp_kge *k, uint64_t time, uint32_t address, uint8_t data, bool privileged)
{
    ngp_kge_catch_up(k, time);
    ngp_kge_state *s = &k->s;
    bool k2 = is_k2(k);
    address = 0x8000u | (address & 0x3FFFu);
    if (address >= 0x8200 && address <= 0x83FF) {
        if (!k2)
            return;
        uint16_t *c = &s->colors[(address & 0x1FFu) >> 1];
        if (!(address & 1u))
            *c = (uint16_t)((*c & 0xF00u) | data);
        else
            *c = (uint16_t)((*c & 0x0FFu) | ((data & 15u) << 8));
        return;
    }
    if (address >= 0x8800 && address <= 0x88FF) {
        write_object(s, address & 0xFFu, data);
        return;
    }
    if (address >= 0x8C00 && address <= 0x8CFF) {
        if (k2)
            s->objects[address & 63u].code = data & 15u;
        return;
    }
    if (address >= 0x9000 && address <= 0x9FFF) {
        write_attribute(s, address & 0xFFFu, data);
        return;
    }
    if (address >= 0xA000 && address <= 0xBFFF) {
        write_character(s, address & 0x1FFFu, data);
        return;
    }
    if (address >= 0x8100 && address <= 0x8117) {
        if ((address & 3u) != 0)
            *palette_slot(s, address) = data & 7u;
        return;
    }
    switch (address) {
    case 0x8000:
        s->hblank_enable = (data >> 6) & 1u;
        s->vblank_enable = (data >> 7) & 1u;
        break;
    case 0x8002:
        s->window_hoffset = data;
        break;
    case 0x8003:
        s->window_voffset = data;
        break;
    case 0x8004:
        s->window_hlength = data;
        break;
    case 0x8005:
        s->window_vlength = data;
        break;
    case 0x8006:
        s->vlines = data < NGP_KGE_HEIGHT ? NGP_KGE_HEIGHT : data;
        break;
    case 0x8012:
        s->window_color = data & 7u;
        s->negate = (data >> 7) & 1u;
        break;
    case 0x8020:
        s->sprite.hscroll = data;
        break;
    case 0x8021:
        s->sprite.vscroll = data;
        break;
    case 0x8030:
        s->plane_priority = (data >> 7) & 1u;
        break;
    case 0x8032:
        s->plane[0].hscroll = data;
        break;
    case 0x8033:
        s->plane[0].vscroll = data;
        break;
    case 0x8034:
        s->plane[1].hscroll = data;
        break;
    case 0x8035:
        s->plane[1].vscroll = data;
        break;
    case 0x8118:
        s->background_color = data & 7u;
        s->background_unused = (data >> 3) & 7u;
        s->background_mode = (data >> 6) & 3u;
        break;
    case 0x8400:
        s->led_control = (uint8_t)((s->led_control & 7u) | (data & 0xF8u));
        break;
    case 0x8402:
        s->led_frequency = data;
        break;
    case 0x87E0:
        if (data == 0x52)
            defaults_io(s);
        break;
    case 0x87E2:
        if (k2 && privileged)
            s->color_mode = (data >> 7) & 1u;
        break;
    default:
        break;
    }
}

static uint16_t normalize(uint16_t value, unsigned depth)
{
    uint64_t color = value;
    unsigned source = depth;
    while (source < 16) {
        color = (color << source) | color;
        source += source;
    }
    return (uint16_t)(color >> (source - 16));
}

uint32_t ngp_kge_rgb(ngp_kge_model model, uint16_t value)
{
    if (model == NGP_KGE_K1) {
        uint32_t l = normalize((uint16_t)(7u - (value & 7u)), 3) >> 8;
        return l << 16 | l << 8 | l;
    }
    uint32_t r = normalize(value & 15u, 4) >> 8;
    uint32_t g = normalize((value >> 4) & 15u, 4) >> 8;
    uint32_t b = normalize((value >> 8) & 15u, 4) >> 8;
    return r << 16 | g << 8 | b;
}

void ngp_kge_save(const ngp_kge *k, ngp_kge_state *out)
{
    *out = k->s;
}

void ngp_kge_restore(ngp_kge *k, const ngp_kge_state *in)
{
    k->s = *in;
}
