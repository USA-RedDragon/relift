/**
 * @file vdc.c
 * @brief The HuC6270 VDC: registers, VRAM, timing, background, sprites,
 * DMA and the IRQ flags. Ported from ares pce/vdp (ISC, see NOTICE).
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "vdc.h"

#include <string.h>

#define M10 0x3ffu

void pce_vdc_reset(pce_vdc *v)
{
    memset(v, 0, sizeof *v);
    v->increment = 1;
    v->hsw = 2;
    v->hds = 2;
    v->hdw = 31;
    v->hde = 4;
    v->vsw = 2;
    v->vds = 15;
    v->vdw = 239;
    v->vde = 4;
    v->hstate = PCE_VDC_HDS;
    v->vstate = PCE_VDC_VSW;
    v->coincidence = 64;
    v->l_burst = 1;
    v->bg_width = 32;
    v->bg_height = 32;
}

int pce_vdc_burst(const pce_vdc *v) { return v->l_burst || v->vstate != PCE_VDC_VDW; }

int pce_vdc_dma_busy(const pce_vdc *v) { return v->vram_active || v->satb_active; }

static uint16_t vram_read(const pce_vdc *v, uint16_t a) { return (a & 0x8000u) ? 0 : v->vram[a]; }

static void vram_write(pce_vdc *v, uint16_t a, uint16_t d)
{
    if (!(a & 0x8000u))
        v->vram[a] = d;
}

static void raise(pce_vdc *v, uint8_t bit) { v->irq_pending |= (uint8_t)(bit & v->irq_enable); }

static void finish_dma(pce_vdc *v)
{
    while (pce_vdc_dma_busy(v))
        pce_vdc_dma_step(v, 1);
}

static void set_byte(uint16_t *r, int hi, uint8_t d)
{
    *r = hi ? (uint16_t)((*r & 0x00ffu) | (uint16_t)d << 8) : (uint16_t)((*r & 0xff00u) | d);
}

uint8_t pce_vdc_read(pce_vdc *v, uint8_t a)
{
    a &= 3;
    if (a == 0) {
        uint8_t sr = v->irq_pending & 0x3f;
        v->irq_pending = 0;
        return sr;
    }
    if (a == 1 || v->reg != 0x02)
        return 0;
    int hi = a & 1;
    uint8_t d = (uint8_t)(hi ? v->data_read >> 8 : v->data_read);
    if (hi) {
        v->addr_read = (uint16_t)(v->addr_read + v->increment);
        finish_dma(v);
        v->data_read = vram_read(v, v->addr_read);
    }
    return d;
}

static const uint16_t increments[4] = { 0x01, 0x20, 0x40, 0x80 };

void pce_vdc_write(pce_vdc *v, uint8_t a, uint8_t d)
{
    a &= 3;
    if (a == 0) {
        v->reg = d & 0x1f;
        return;
    }
    if (a == 1)
        return;
    int hi = a & 1;
    switch (v->reg) {
    case 0x00:
        set_byte(&v->addr_write, hi, d);
        return;
    case 0x01:
        set_byte(&v->addr_read, hi, d);
        finish_dma(v);
        v->data_read = vram_read(v, v->addr_read);
        return;
    case 0x02:
        set_byte(&v->data_write, hi, d);
        if (hi) {
            finish_dma(v);
            vram_write(v, v->addr_write, v->data_write);
            v->addr_write = (uint16_t)(v->addr_write + v->increment);
        }
        return;
    case 0x05:
        if (!hi) {
            v->irq_enable = (uint8_t)((v->irq_enable & (PCE_VDC_SR_DS | PCE_VDC_SR_DV)) | (d & 1 ? PCE_VDC_SR_CR : 0) |
                                      (d & 2 ? PCE_VDC_SR_OR : 0) | (d & 4 ? PCE_VDC_SR_RR : 0) |
                                      (d & 8 ? PCE_VDC_SR_VD : 0));
            v->ext_sync = (d >> 4) & 3;
            v->sp_enable = (d >> 6) & 1;
            v->bg_enable = (d >> 7) & 1;
        } else {
            v->display_output = d & 3;
            v->dram_refresh = (d >> 2) & 1;
            v->increment = increments[(d >> 3) & 3];
        }
        return;
    case 0x06:
        v->raster = hi ? (uint16_t)((v->raster & 0xffu) | (d & 3u) << 8) : (uint16_t)((v->raster & 0x300u) | d);
        return;
    case 0x07:
        v->bg_hscroll = hi ? (uint16_t)((v->bg_hscroll & 0xffu) | (d & 3u) << 8) : (uint16_t)((v->bg_hscroll & 0x300u) | d);
        return;
    case 0x08:
        v->bg_vscroll = hi ? (uint16_t)((v->bg_vscroll & 0xffu) | (d & 1u) << 8) : (uint16_t)((v->bg_vscroll & 0x100u) | d);
        v->bg_vcounter = v->bg_vscroll;
        return;
    case 0x09:
        if (hi)
            return;
        v->bg_vram_mode = d & 3;
        v->sp_vram_mode = (d >> 2) & 3;
        v->bg_width = (uint8_t)((d >> 4 & 3) == 0 ? 32 : (d >> 4 & 3) == 1 ? 64 : 128);
        v->bg_height = (d & 0x40) ? 64 : 32;
        v->bg_char_mode = (d >> 7) & 1;
        return;
    case 0x0a:
        if (!hi)
            v->hsw = d & 0x1f;
        else
            v->hds = d & 0x7f;
        return;
    case 0x0b:
        if (!hi)
            v->hdw = d & 0x7f;
        else
            v->hde = d & 0x7f;
        return;
    case 0x0c:
        if (!hi)
            v->vsw = d & 0x1f;
        else
            v->vds = d;
        return;
    case 0x0d:
        v->vdw = hi ? (uint16_t)((v->vdw & 0xffu) | (d & 1u) << 8) : (uint16_t)((v->vdw & 0x100u) | d);
        return;
    case 0x0e:
        if (!hi)
            v->vde = d;
        return;
    case 0x0f:
        if (hi)
            return;
        v->irq_enable = (uint8_t)((v->irq_enable & ~(PCE_VDC_SR_DS | PCE_VDC_SR_DV)) | (d & 1 ? PCE_VDC_SR_DS : 0) |
                                  (d & 2 ? PCE_VDC_SR_DV : 0));
        v->dma_src_dec = (d >> 2) & 1;
        v->dma_dst_dec = (d >> 3) & 1;
        v->satb_repeat = (d >> 4) & 1;
        return;
    case 0x10:
        set_byte(&v->dma_src, hi, d);
        return;
    case 0x11:
        set_byte(&v->dma_dst, hi, d);
        return;
    case 0x12:
        set_byte(&v->dma_len, hi, d);
        if (hi && pce_vdc_burst(v))
            v->vram_active = 1;
        return;
    case 0x13:
        set_byte(&v->satb_src, hi, d);
        v->satb_pending = 1;
        return;
    default:
        return;
    }
}

void pce_vdc_dma_step(pce_vdc *v, uint32_t clocks)
{
    while (clocks--) {
        if (v->vram_active) {
            if (!pce_vdc_burst(v)) {
                v->vram_active = 0;
                raise(v, PCE_VDC_SR_DV);
                continue;
            }
            vram_write(v, v->dma_dst, vram_read(v, v->dma_src));
            v->dma_src = (uint16_t)(v->dma_src_dec ? v->dma_src - 1 : v->dma_src + 1);
            v->dma_dst = (uint16_t)(v->dma_dst_dec ? v->dma_dst - 1 : v->dma_dst + 1);
            if (!v->dma_len--) {
                v->vram_active = 0;
                raise(v, PCE_VDC_SR_DV);
            }
            continue;
        }
        if (v->satb_active) {
            v->satb[v->satb_offset] = vram_read(v, (uint16_t)(v->satb_src + v->satb_offset));
            if (!++v->satb_offset) {
                v->satb_active = 0;
                raise(v, PCE_VDC_SR_DS);
            }
            continue;
        }
        return;
    }
}

void pce_vdc_hsync(pce_vdc *v)
{
    v->hstate = PCE_VDC_HDS;
    v->hoffset = 0;
    v->l_hds = (uint16_t)(((v->hds > 2 ? v->hds : 2) + 1) << 3);
    v->l_hdw = (uint16_t)((v->hdw + 1) << 3);
    v->l_hde = (uint16_t)((v->hde + 1) << 3);
    v->l_hsw = (uint16_t)((v->hsw + 1) << 3);
    v->bg_l_char_mode = v->bg_char_mode;
}

void pce_vdc_vsync(pce_vdc *v)
{
    v->vstate = PCE_VDC_VSW;
    v->voffset = 0;
    v->l_vsw = (uint16_t)(v->vsw + 1);
    v->l_vds = (uint16_t)(v->vds + 2);
    v->l_vdw = (uint16_t)(v->vdw + 1);
    v->l_vde = v->vde;
    if (v->l_vsw + v->l_vds + v->l_vdw > 261)
        v->l_vdw = (uint16_t)(261 - v->l_vsw - v->l_vds);
    v->l_burst = !v->bg_enable && !v->sp_enable;
}

uint32_t pce_vdc_raster_dot(const pce_vdc *v) { return v->l_hds + v->l_hdw - 4u; }

static void bg_scanline(pce_vdc *v, uint32_t y)
{
    if (y == 0)
        v->bg_vcounter = v->bg_vscroll;
    else
        v->bg_vcounter = (uint16_t)((v->bg_vcounter + 1) & 0x1ffu);
    v->bg_hoffset = v->bg_hscroll;
    v->bg_voffset = v->bg_vcounter;
}

static void bg_run(pce_vdc *v, uint8_t *color, uint8_t *palette)
{
    *color = 0;
    *palette = 0;
    if (!v->bg_enable)
        return;
    uint32_t tx = (uint32_t)(v->bg_hoffset >> 3) & (v->bg_width - 1u);
    uint32_t ty = (uint32_t)(v->bg_voffset >> 3) & (v->bg_height - 1u);
    uint16_t attr = vram_read(v, (uint16_t)(ty * v->bg_width + tx));
    uint16_t pa = (uint16_t)((attr & 0xfffu) << 4 | (v->bg_voffset & 7u));
    uint16_t d0 = 0, d1 = 0;
    if (v->bg_l_vram_mode != 3) {
        d0 = vram_read(v, pa);
        d1 = vram_read(v, (uint16_t)(pa + 8));
    } else {
        d0 = vram_read(v, (uint16_t)(pa + (v->bg_l_char_mode ? 8 : 0)));
    }
    unsigned i = ~v->bg_hoffset & 7u;
    uint8_t c = (uint8_t)((d0 >> i & 1) | (d0 >> (8 + i) & 1) << 1 | (d1 >> i & 1) << 2 | (d1 >> (8 + i) & 1) << 3);
    if (c) {
        *color = c;
        *palette = (uint8_t)(attr >> 12);
    }
    v->bg_hoffset = (uint16_t)((v->bg_hoffset + 1) & M10);
}

static int sp_add(pce_vdc *v, const pce_vdc_object *o)
{
    if (v->object_count >= 16) {
        raise(v, PCE_VDC_SR_OR);
        return 0;
    }
    v->objects[v->object_count++] = *o;
    return 1;
}

static void sp_scanline(pce_vdc *v, uint32_t y)
{
    static const uint8_t widths[2] = { 15, 31 };
    static const uint8_t heights[4] = { 15, 31, 63, 63 };
    v->object_count = 0;
    if (!v->sp_enable)
        return;
    y += 64;
    for (unsigned index = 0; index < 64; index++) {
        uint16_t d0 = v->satb[index << 2 | 0];
        uint16_t d1 = v->satb[index << 2 | 1];
        uint16_t d2 = v->satb[index << 2 | 2];
        uint16_t d3 = v->satb[index << 2 | 3];
        pce_vdc_object o;
        o.y = d0 & M10;
        o.height = heights[(d3 >> 12) & 3];
        if (y < o.y || y > (uint32_t)o.y + o.height)
            continue;
        o.x = d1 & M10;
        o.mode = d2 & 1;
        o.pattern = (d2 >> 1) & M10;
        o.palette = d3 & 15;
        o.priority = (d3 >> 7) & 1;
        o.width = widths[(d3 >> 8) & 1];
        o.hflip = (d3 >> 11) & 1;
        o.vflip = (d3 >> 15) & 1;
        o.first = index == 0;
        if (o.width == 31)
            o.pattern &= (uint16_t)~1u;
        if (o.height == 31)
            o.pattern &= (uint16_t)~2u;
        if (o.height == 63)
            o.pattern &= (uint16_t)~6u;
        if (o.width == 15) {
            if (!sp_add(v, &o))
                return;
        } else {
            o.pattern ^= o.hflip;
            o.width = 15;
            if (!sp_add(v, &o))
                return;
            o.x = (o.x + 16) & M10;
            o.pattern ^= 1;
            if (!sp_add(v, &o))
                return;
        }
    }
}

static void sp_run(pce_vdc *v, uint32_t x, uint32_t y, uint8_t *color, uint8_t *palette, uint8_t *priority)
{
    *color = 0;
    *palette = 0;
    *priority = 0;
    if (!v->sp_enable)
        return;
    x += 32;
    y += 64;
    int first = 0;
    for (unsigned k = 0; k < v->object_count; k++) {
        const pce_vdc_object *o = &v->objects[k];
        if (x < o->x || x > (uint32_t)o->x + o->width)
            continue;
        uint32_t ho = (x - o->x) & M10;
        uint32_t vo = (y - o->y) & M10;
        if (o->hflip)
            ho ^= o->width;
        if (o->vflip)
            vo ^= o->height;
        uint16_t pa = o->pattern;
        pa = (uint16_t)(pa + ((vo >> 4) << 1));
        pa = (uint16_t)(pa + (ho >> 4));
        pa = (uint16_t)(pa << 6);
        pa = (uint16_t)(pa + (vo & 15));
        uint16_t d0 = 0, d1 = 0, d2 = 0, d3 = 0;
        if (v->sp_l_vram_mode != 1) {
            d0 = vram_read(v, pa);
            d1 = vram_read(v, (uint16_t)(pa + 16));
            d2 = vram_read(v, (uint16_t)(pa + 32));
            d3 = vram_read(v, (uint16_t)(pa + 48));
        } else {
            d0 = vram_read(v, (uint16_t)(pa + (o->mode ? 32 : 0)));
            d1 = vram_read(v, (uint16_t)(pa + (o->mode ? 48 : 16)));
        }
        unsigned i = 15 - (ho & 15);
        uint8_t c = (uint8_t)((d0 >> i & 1) | (d1 >> i & 1) << 1 | (d2 >> i & 1) << 2 | (d3 >> i & 1) << 3);
        if (!c)
            continue;
        if (*color) {
            if (first)
                raise(v, PCE_VDC_SR_CR);
            return;
        }
        if (o->first)
            first = 1;
        *color = c;
        *palette = o->palette;
        *priority = o->priority;
    }
}

uint16_t pce_vdc_hclock(pce_vdc *v)
{
    v->output = v->l_burst ? PCE_VDC_OUT_BURST : (uint16_t)(0x100u | PCE_VDC_OUT_BLANK);
    if (v->vstate == PCE_VDC_VDW && v->hstate == PCE_VDC_HDW && !pce_vdc_burst(v)) {
        uint8_t bc, bp, sc, spal, spri;
        bg_run(v, &bc, &bp);
        sp_run(v, v->hoffset, v->voffset, &sc, &spal, &spri);
        if (sc && spri)
            v->output = (uint16_t)(sc | spal << 4 | PCE_VDC_OUT_SPRITE | PCE_VDC_OUT_OPAQUE);
        else if (bc)
            v->output = (uint16_t)(bc | bp << 4 | PCE_VDC_OUT_OPAQUE);
        else if (sc)
            v->output = (uint16_t)(sc | spal << 4 | PCE_VDC_OUT_SPRITE | PCE_VDC_OUT_OPAQUE);
        else
            v->output = 0;
    }
    v->hoffset++;
    switch (v->hstate) {
    case PCE_VDC_HDS:
        if (v->hoffset >= v->l_hds) {
            v->hstate = PCE_VDC_HDW;
            v->hoffset = 0;
            bg_scanline(v, v->voffset);
            sp_scanline(v, v->voffset);
        }
        break;
    case PCE_VDC_HDW:
        if (v->hoffset == v->l_hdw - 4) {
            if ((v->coincidence & M10) == v->raster)
                raise(v, PCE_VDC_SR_RR);
            v->coincidence = (uint16_t)((v->coincidence + 1) & M10);
        }
        if (v->hoffset >= v->l_hdw) {
            v->hstate = PCE_VDC_HDE;
            v->hoffset = 0;
        }
        break;
    case PCE_VDC_HDE:
        if (v->hoffset >= v->l_hde) {
            v->hstate = PCE_VDC_HSW;
            v->hoffset = 0;
        }
        break;
    default:
        if (v->hoffset >= v->l_hsw) {
            v->hstate = PCE_VDC_HDS;
            v->hoffset = 0;
        }
        break;
    }
    return v->output;
}

void pce_vdc_vclock(pce_vdc *v)
{
    v->voffset++;
    switch (v->vstate) {
    case PCE_VDC_VSW:
        if (v->voffset >= v->l_vsw) {
            v->vstate = PCE_VDC_VDS;
            v->voffset = 0;
        }
        break;
    case PCE_VDC_VDS:
        if (v->voffset == v->l_vds - 1)
            v->coincidence = 64;
        if (v->voffset >= v->l_vds) {
            v->vstate = PCE_VDC_VDW;
            v->voffset = 0;
        }
        break;
    case PCE_VDC_VDW:
        if (v->voffset >= v->l_vdw) {
            v->vstate = PCE_VDC_VCR;
            v->voffset = 0;
            v->bg_l_vram_mode = v->bg_vram_mode;
            v->sp_l_vram_mode = v->sp_vram_mode;
            raise(v, PCE_VDC_SR_VD);
            if (v->satb_pending || v->satb_repeat) {
                v->satb_pending = 0;
                v->satb_active = 1;
                v->satb_offset = 0;
            }
        }
        break;
    default:
        if (v->voffset >= v->l_vde) {
            v->vstate = PCE_VDC_VSW;
            v->voffset = 0;
        }
        break;
    }
}
