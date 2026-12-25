/**
 * @file vdc.c
 * @brief The Intel 8244/8245: registers, beam, picture, collisions and sound.
 * Ported from MAME's src/devices/video/i8244.cpp (BSD-3-Clause, copyright
 * Peter Trauner, Wilbert Pol, hap; see NOTICE) into relift's lazy shape;
 * the palette is MAME's odyssey2.cpp RF palette.
 */
#include "vdc.h"

#include <relift/abi_core.h>

#include <string.h>

static const uint32_t g_palette[16] = {
    0x000000, 0x790000, 0x006D07, 0x77670B, 0x1A37BE, 0x94309F, 0x2AAABE, 0xCECECE,
    0x676767, 0xC75151, 0x56C469, 0xC6B86A, 0x5C80F6, 0xDC84E8, 0x77E6EB, 0xFFFFFF,
};

uint32_t o2_vdc_rgb(uint8_t index) { return g_palette[index & 15u]; }

void o2_vdc_init(o2_vdc *v, o2_vdc_kind kind, const uint8_t *charset, uint32_t audio_rate)
{
    memset(v, 0, sizeof *v);
    v->kind = kind;
    v->charset = charset;
    v->rate = audio_rate ? audio_rate : O2_VDC_AUDIO_RATE;
    v->vblank_start = 242;
    v->hblank_start = 366;
    if (kind == O2_VDC_8245) {
        v->htotal = 456;
        v->vtotal = 313;
        v->vblank_end = 312;
        v->hblank_end = 454;
        v->bgate_start = 414;
        v->px_num = 35468952u;
        v->px_den = 5u;
    } else {
        v->htotal = 455;
        v->vtotal = 263;
        v->vblank_end = 0;
        v->hblank_end = 453;
        v->bgate_start = 413;
        v->px_num = 7159090u;
        v->px_den = 1u;
    }
}

uint64_t o2_vdc_frame_pixels(const o2_vdc *v) { return (uint64_t)v->htotal * (uint64_t)v->vtotal; }

static bool is_ntsc(const o2_vdc *v) { return v->vtotal == 263; }

static void beam_at(const o2_vdc *v, uint64_t px, int *line, int *x)
{
    uint64_t in = px % o2_vdc_frame_pixels(v);
    *line = (int)(in / (uint64_t)v->htotal);
    *x = (int)(in % (uint64_t)v->htotal);
}

void o2_vdc_beam(const o2_vdc *v, int *line, int *x) { beam_at(v, v->px, line, x); }

static int y_beam(const o2_vdc *v)
{
    int vpos, h;
    beam_at(v, v->px, &vpos, &h);
    if (vpos == 0 && h < v->hblank_start)
        vpos = v->vtotal;
    if (h >= v->bgate_start)
        vpos++;
    return vpos > 263 ? 263 : vpos;
}

static int x_beam(const o2_vdc *v)
{
    int vpos, h;
    beam_at(v, v->px, &vpos, &h);
    return h >> 1;
}

bool o2_vdc_vblank(const o2_vdc *v)
{
    int vpos, h;
    beam_at(v, v->px, &vpos, &h);
    int start = v->vblank_start, end = v->vblank_end;
    if ((vpos == start && h >= v->hblank_start - 1) || (vpos == end && h <= v->hblank_start - 1))
        return true;
    if (end < start)
        return vpos > start || vpos < end;
    return vpos > start && vpos < end;
}

bool o2_vdc_hblank(const o2_vdc *v)
{
    int vpos, h;
    beam_at(v, v->px, &vpos, &h);
    int start = v->hblank_start, end = v->hblank_end;
    if (end < start)
        return h >= start || h < end;
    return h >= start && h < end;
}

static void plot(o2_vdc *v, int line, int px, uint8_t color) { v->fb[line][px] = (uint8_t)(color | v->lum); }

static void draw_grid(o2_vdc *v, int line, int x0, int x1)
{
    uint8_t c = v->reg[O2_VDC_COLOR];
    uint8_t color = (uint8_t)((c >> 6 & 1u) << 3 | (c & 1u) << 2 | (c >> 1 & 1u) << 1 | (c >> 2 & 1u));
    const int xo = 13, yo = 24, width = 16, height = 24;
    int w = (v->reg[O2_VDC_CONTROL] & O2_CTL_WIDE) ? width : 2;
    for (int y = 0; y < 9; y++) {
        if (!(yo + y * height <= line && line < yo + y * height + 3))
            continue;
        for (int i = 0; i < 9; i++) {
            unsigned bits = (unsigned)v->reg[O2_VDC_HGRID1 + i] << 8 | v->reg[O2_VDC_HGRID0 + i];
            if (!(bits >> y & 1u))
                continue;
            for (int k = 0; k < width + 2; k++) {
                int x = (xo + i * width + k) * 2;
                for (int px = x; px < x + 2; px++)
                    if (px >= x0 && px <= x1) {
                        v->collision_map[px] |= 0x20;
                        plot(v, line, px, color);
                    }
            }
        }
    }
    if (v->reg[O2_VDC_CONTROL] & O2_CTL_DOTS) {
        for (int y = 0; y < 9; y++) {
            if (!(yo + y * height <= line && line < yo + y * height + 3))
                continue;
            for (int i = 0; i < 10; i++)
                for (int k = 0; k < 2; k++) {
                    int x = (xo + i * width + k) * 2;
                    for (int px = x; px < x + 2; px++)
                        if (px >= x0 && px <= x1) {
                            v->collision_map[px] |= 0x20;
                            plot(v, line, px, color);
                        }
                }
        }
    }
    for (int j = 1, y = 0; y < 8; y++, j <<= 1) {
        if (!(yo + y * height <= line && line < yo + (y + 1) * height))
            continue;
        for (int i = 0; i < 10; i++) {
            if (!(v->reg[O2_VDC_VGRID + i] & j))
                continue;
            for (int k = 0; k < w; k++) {
                int x = (xo + i * width + k) * 2;
                for (int px = x; px < x + 2; px++)
                    if (px >= x0 && px <= x1) {
                        v->collision_map[px] |= 0x10;
                        plot(v, line, px, color);
                    }
            }
        }
    }
}

static void major_pixel(o2_vdc *v, uint8_t index, int x, int line, unsigned pixel, uint8_t color, int x0, int x1)
{
    uint8_t coll = v->reg[O2_VDC_COLLISION];
    for (int px = x; px < x + 2; px++) {
        if (px < x0 || px > x1)
            continue;
        uint8_t colx = (uint8_t)v->collision_map[px];
        if (index < v->priority_map[px]) {
            v->control_status |= 0x80;
            if (colx & 0x80)
                continue;
        } else {
            v->priority_map[px] = index;
        }
        if (pixel) {
            if (coll & colx)
                v->collision_status |= 0x80;
            if (coll & 0x80)
                v->collision_status |= colx;
            v->collision_map[px] |= 0x80;
            plot(v, line, px, color);
        }
    }
}

static void draw_char(o2_vdc *v, const uint8_t *obj, uint8_t index, int y, int x, int line, int x0, int x1)
{
    int offset = (obj[2] | (obj[3] & 1) << 8) + (y >> 1) + ((line - y) >> 1);
    uint8_t color = (uint8_t)(8u + ((obj[3] >> 1) & 7u));
    uint8_t row = v->charset ? v->charset[offset & 0x1FF] : 0;
    for (int cx = 0; cx < 8; cx++, x += 2)
        major_pixel(v, index, x, line, row >> (cx ^ 7) & 1u, color, x0, x1);
}

static int char_height(int y, uint8_t ptr)
{
    int height = 7 - (((y >> 1) + ptr) & 7);
    return height ? height : 8;
}

static void draw_major(o2_vdc *v, int line, int x0, int x1)
{
    for (int i = 3; i >= 0; i--) {
        const uint8_t *quad = &v->reg[0x40 + 16 * i];
        int y = quad[0];
        if (is_ntsc(v) && y < 0x0E)
            continue;
        int height = char_height(y, quad[12 + 2]);
        if (!(y <= line && line < y + height * 2))
            continue;
        int x = (quad[1] + 5) * 2;
        for (int j = 0; j < 4; j++, x += 16)
            draw_char(v, &quad[4 * j], (uint8_t)(4 * j + 16 * i + 0x40), y, x, line, x0, x1);
    }
    for (int i = 11; i >= 0; i--) {
        const uint8_t *obj = &v->reg[0x10 + 4 * i];
        int y = obj[0];
        if (is_ntsc(v) && y < 0x0E)
            continue;
        int height = char_height(y, obj[2]);
        if (y <= line && line < y + height * 2)
            draw_char(v, obj, (uint8_t)(4 * i + 0x10), y, (obj[1] + 5) * 2, line, x0, x1);
    }
}

static void draw_minor(o2_vdc *v, int line, int x0, int x1)
{
    uint8_t coll = v->reg[O2_VDC_COLLISION];
    for (int i = 3; i >= 0; i--) {
        const uint8_t *spr = &v->reg[4 * i];
        int y = spr[0];
        bool zoom = (spr[2] & 4u) != 0;
        int zpx = zoom ? 4 : 2;
        if (!(y <= line && line < y + 8 * zpx))
            continue;
        uint8_t color = (uint8_t)(8u + ((spr[2] >> 3) & 7u));
        int row = (line - y) / zpx;
        uint8_t chr = v->reg[0x80 + 8 * i + row];
        int x = (spr[1] + 5) * 2;
        int shift = 0;
        switch (spr[2] & 3u) {
        case 1: shift = 1; break;
        case 2: shift = (row & 1) ^ 1; break;
        case 3: shift = row & 1; break;
        default: break;
        }
        x += shift * (zpx / 2);
        for (unsigned m = 1; m < 0x100u; m <<= 1, x += zpx) {
            if (!(chr & m))
                continue;
            for (int px = x; px < x + zpx; px++) {
                if (px < x0 || px > x1)
                    continue;
                uint16_t mask = (uint16_t)((zoom ? 0x101u : 1u) << i);
                uint8_t colx = (uint8_t)v->collision_map[px];
                if (coll & colx)
                    v->collision_status |= (uint8_t)mask;
                if (coll & mask)
                    v->collision_status |= colx;
                v->collision_map[px] |= mask;
                plot(v, line, px, color);
            }
        }
    }
}

static void draw_segment(o2_vdc *v, int line, int x0, int x1)
{
    uint8_t c = v->reg[O2_VDC_COLOR];
    uint8_t bg = (uint8_t)((c >> 3 & 1u) << 2 | (c >> 4 & 1u) << 1 | (c >> 5 & 1u));
    for (int x = x0; x <= x1; x++)
        plot(v, line, x, bg);
    if (x0 == 0) {
        memset(v->collision_map, 0, sizeof v->collision_map);
        memset(v->priority_map, 0, sizeof v->priority_map);
    }
    uint8_t ctl = v->reg[O2_VDC_CONTROL];
    if ((ctl & O2_CTL_GRID) && line >= 24 && line <= 218)
        draw_grid(v, line, x0, x1);
    if ((ctl & O2_CTL_OBJECTS) && line <= 242) {
        draw_major(v, line, x0, x1);
        draw_minor(v, line, x0, x1);
    }
    uint8_t coll = v->reg[O2_VDC_COLLISION];
    for (int x = x0 > 0 ? x0 : 1; x <= x1; x++) {
        uint16_t colx0 = v->collision_map[x - 1];
        uint16_t colx1 = v->collision_map[x];
        if (colx1 & 0x80) {
            if (coll & colx0 & 0x3F)
                v->collision_status |= 0x80;
            if (coll & 0x80)
                v->collision_status |= (uint8_t)(colx0 & 0x3F);
        }
        uint8_t mask = (uint8_t)((colx1 & 0xF) & (~colx1 >> 8));
        if (coll & colx0 & 0x30)
            v->collision_status |= mask;
        if (coll & mask)
            v->collision_status |= (uint8_t)(colx0 & 0x30);
    }
}

static void draw_to(o2_vdc *v, uint64_t px)
{
    uint64_t fp = o2_vdc_frame_pixels(v);
    while (v->drawn < px) {
        uint64_t frame_end = (v->drawn / fp + 1u) * fp;
        uint64_t stop = px < frame_end ? px : frame_end;
        int line, x;
        beam_at(v, v->drawn, &line, &x);
        uint64_t line_end = v->drawn - (uint64_t)x + (uint64_t)v->htotal;
        if (line_end < stop)
            stop = line_end;
        int x_last = (int)(stop - v->drawn) + x - 1;
        if (line < (int)O2_VDC_HEIGHT && x < (int)O2_VDC_WIDTH) {
            if (x_last >= (int)O2_VDC_WIDTH)
                x_last = (int)O2_VDC_WIDTH - 1;
            draw_segment(v, line, x, x_last);
        }
        v->drawn = stop;
        if (stop == frame_end) {
            memcpy(v->shown, v->fb, sizeof v->shown);
            v->frames++;
        }
    }
}

static void sound_update(o2_vdc *v)
{
    v->sh_prescaler++;
    uint8_t pmask = (v->reg[O2_VDC_SOUND] & 0x20) ? 3u : 0xFu;
    if ((v->sh_prescaler & pmask) == 0)
        v->sh_pending = true;
    if (v->sh_pending && !v->sh_written) {
        v->sh_pending = false;
        uint32_t signal =
            v->reg[O2_VDC_SHIFT3] | (uint32_t)v->reg[O2_VDC_SHIFT2] << 8 | (uint32_t)v->reg[O2_VDC_SHIFT1] << 16;
        v->sh_output = (uint8_t)(signal & 1u);
        uint32_t feedback = v->sh_output;
        signal >>= 1;
        if (v->reg[O2_VDC_SOUND] & 0x10) {
            feedback ^= signal >> 4 & 1u;
            signal = (signal & ~0x8000u) | feedback << 15;
        }
        signal |= feedback << 23;
        v->reg[O2_VDC_SHIFT3] = (uint8_t)signal;
        v->reg[O2_VDC_SHIFT2] = (uint8_t)(signal >> 8);
        v->reg[O2_VDC_SHIFT1] = (uint8_t)(signal >> 16);
        if (++v->sh_count == 24) {
            v->sh_count = 0;
            if (v->reg[O2_VDC_CONTROL] & O2_CTL_SOUND_IRQ) {
                v->control_status |= 0x04;
                v->irq = 1;
            }
        }
    } else if (v->sh_written) {
        v->sh_count = 0;
        v->sh_written = false;
    }
}

static uint64_t sample_px(const o2_vdc *v, uint64_t k) { return rl_muldiv64(k, v->px_num, v->px_den * v->rate); }

static void push(o2_vdc *v, int16_t s)
{
    if (v->len == O2_VDC_HELD) {
        v->at = (v->at + 1u) % O2_VDC_HELD;
        v->len--;
        v->dropped++;
    }
    v->held[(v->at + v->len) % O2_VDC_HELD] = s;
    v->len++;
}

static void samples_to(o2_vdc *v, uint64_t px)
{
    uint8_t snd = v->reg[O2_VDC_SOUND];
    int32_t level = (v->sh_output & (snd >> 7)) ? O2_VDC_SOUND_LEVEL * (int32_t)(snd & 0xFu) / 16 : 0;
    while (sample_px(v, v->samples) < px) {
        push(v, (int16_t)level);
        v->samples++;
    }
}

static uint64_t next_at(const o2_vdc *v, uint64_t from, int line, int x)
{
    uint64_t fp = o2_vdc_frame_pixels(v);
    uint64_t in = (uint64_t)line * (uint64_t)v->htotal + (uint64_t)x;
    uint64_t base = from - from % fp;
    uint64_t t = base + in;
    return t > from ? t : t + fp;
}

static uint64_t next_hblank(const o2_vdc *v, uint64_t from)
{
    uint64_t h = (uint64_t)v->htotal;
    uint64_t base = from - from % h;
    uint64_t t = base + (uint64_t)v->hblank_start;
    return t > from ? t : t + h;
}

static uint64_t vblank_irq_at(const o2_vdc *v, uint64_t from)
{
    return next_at(v, from, v->vblank_start, v->hblank_start - 1);
}

void o2_vdc_advance(o2_vdc *v, uint64_t px)
{
    while (v->px < px) {
        uint64_t hb = next_hblank(v, v->px);
        uint64_t vb = vblank_irq_at(v, v->px);
        uint64_t stop = hb < vb ? hb : vb;
        if (stop > px) {
            samples_to(v, px);
            v->px = px;
            break;
        }
        samples_to(v, stop);
        v->px = stop;
        if (stop == vb) {
            v->control_status |= 0x08;
            v->irq = 1;
        }
        if (stop == hb)
            sound_update(v);
    }
    draw_to(v, v->px);
}

uint64_t o2_vdc_next_event(const o2_vdc *v)
{
    uint64_t fp = o2_vdc_frame_pixels(v);
    uint64_t next = (v->px / fp + 1u) * fp;
    uint64_t vb = vblank_irq_at(v, v->px);
    if (vb < next)
        next = vb;
    if (v->reg[O2_VDC_CONTROL] & O2_CTL_SOUND_IRQ) {
        uint64_t hb = next_hblank(v, v->px);
        if (hb < next)
            next = hb;
    }
    return next;
}

static uint8_t fix_mirrors(uint8_t offset)
{
    if ((offset & 0xC2) == 0x40)
        offset &= (uint8_t)~0x0C;
    if ((offset & 0xE0) == 0xA0)
        offset &= (uint8_t)~0x10;
    return offset;
}

uint8_t o2_vdc_read(o2_vdc *v, uint8_t offset)
{
    offset = fix_mirrors(offset);
    if (offset == O2_VDC_STATUS || offset == O2_VDC_COLLISION)
        draw_to(v, v->px);
    uint8_t ctl = v->reg[O2_VDC_CONTROL];
    switch (offset) {
    case O2_VDC_STATUS: {
        uint8_t data = v->control_status;
        int line, h;
        beam_at(v, v->px, &line, &h);
        data |= (h >= 225 && h < v->bgate_start && y_beam(v) <= v->vblank_start) ? 1u : 0u;
        data |= ctl & O2_CTL_STROBE;
        v->irq = 0;
        v->control_status &= (uint8_t)~0xCC;
        return data;
    }
    case O2_VDC_COLLISION: {
        uint8_t data = v->collision_status;
        v->collision_status = 0;
        return data;
    }
    case O2_VDC_BEAM_Y: return (ctl & O2_CTL_STROBE) ? (uint8_t)y_beam(v) : v->y_beam_pos;
    case O2_VDC_BEAM_X: return (ctl & O2_CTL_STROBE) ? (uint8_t)x_beam(v) : v->x_beam_pos;
    case 0x02:
    case 0x06:
    case 0x0A:
    case 0x0E:
    case 0xA3:
    case 0xA7:
    case 0xA8:
    case 0xA9: return 0;
    default: break;
    }
    if (offset < 0x80 && (ctl & O2_CTL_OBJECTS))
        return 0;
    if (offset >= 0xC0 && (ctl & O2_CTL_GRID))
        return 0;
    return v->reg[offset];
}

void o2_vdc_write(o2_vdc *v, uint8_t offset, uint8_t value)
{
    offset = fix_mirrors(offset);
    uint8_t ctl = v->reg[O2_VDC_CONTROL];
    if (offset < 0x80 && (ctl & O2_CTL_OBJECTS))
        return;
    if ((offset >= 0xC0 && (ctl & O2_CTL_GRID)) || offset >= 0xF0)
        return;
    draw_to(v, v->px);
    if ((offset & 0x83) == 0x03)
        value &= 0x0F;
    if (offset >= 0x10 && (offset & 0x83) == 0x00)
        value &= (uint8_t)~0x01;
    if ((offset & 0xF0) == 0xD0)
        value &= 0x01;
    switch (offset) {
    case O2_VDC_CONTROL:
        if ((ctl & O2_CTL_STROBE) && !(value & O2_CTL_STROBE)) {
            v->x_beam_pos = (uint8_t)x_beam(v);
            v->y_beam_pos = (uint8_t)y_beam(v);
        }
        break;
    case O2_VDC_SHIFT1:
    case O2_VDC_SHIFT2:
    case O2_VDC_SHIFT3: v->sh_written = true; break;
    case O2_VDC_SOUND:
        samples_to(v, v->px);
        value &= (uint8_t)~0x40;
        break;
    case O2_VDC_STATUS:
    case O2_VDC_BEAM_Y:
    case O2_VDC_BEAM_X:
    case 0x03:
    case 0x07:
    case 0x0B:
    case 0x0F:
    case 0xA6:
    case 0xAB:
    case 0xAC:
    case 0xAD:
    case 0xAE:
    case 0xAF: return;
    default:
        if ((offset >= 0xC9 && offset <= 0xCF) || (offset >= 0xD9 && offset <= 0xDF) ||
            (offset >= 0xEA && offset <= 0xEF))
            return;
        break;
    }
    v->reg[offset] = value;
}

void o2_vdc_set_lum(o2_vdc *v, uint8_t lum)
{
    draw_to(v, v->px);
    v->lum = (uint8_t)(lum & 8u);
}

void o2_vdc_render(const o2_vdc *v, uint32_t *out, uint32_t stride)
{
    for (uint32_t y = 0; y < O2_VDC_HEIGHT; y++)
        for (uint32_t x = 0; x < O2_VDC_WIDTH; x++)
            out[y * stride + x] = g_palette[v->shown[y][x] & 15u];
}

size_t o2_vdc_audio_take(o2_vdc *v, int16_t *out, size_t max)
{
    size_t n = 0;
    while (n < max && v->len) {
        int16_t s = v->held[v->at];
        v->at = (v->at + 1u) % O2_VDC_HELD;
        v->len--;
        out[2 * n] = s;
        out[2 * n + 1] = s;
        n++;
    }
    return n;
}
