/**
 * @file ticalc68_lcd.c
 * @brief The 68000 LCD controller; see ticalc68_lcd.h.
 */
#include "ticalc68_lcd.h"

void ticalc68_lcd_init(ticalc68_lcd *l, ticalc68_model model, unsigned hw)
{
    l->model = model;
    l->hw = hw;
    l->s = (ticalc68_lcd_state){0};
    l->s.base = 0x0980;
    l->s.size = 0x3180;
    l->s.rs = 0x21;
    l->s.power = 0x80;
    l->s.ctl2 = 0x06;
    l->s.dma = true;
}

static uint64_t frame_ticks(const ticalc68_lcd_state *s)
{
    unsigned rs = (s->rs >> 2) & 15;
    if (rs == 15)
        return 0;
    uint64_t rows = 256u - (s->size & 0xFF);
    return rows * (16u - rs) * 8u;
}

void ticalc68_lcd_advance(ticalc68_lcd *l, uint64_t osc2_ticks)
{
    uint64_t len = frame_ticks(&l->s);
    if (!len)
        return;
    l->s.fs_acc += osc2_ticks;
    uint64_t n = l->s.fs_acc / len;
    l->s.fs_acc %= len;
    if (n & 1)
        l->s.fs = !l->s.fs;
}

/// coverage: ticalc/m68k-registers 0x600010 0x600012 0x600013
uint8_t ticalc68_lcd_read(const ticalc68_lcd *l, uint32_t addr)
{
    switch (addr) {
    case 0x600010:
        return (uint8_t)(l->s.base >> 8);
    case 0x600011:
        return (uint8_t)l->s.base;
    case 0x600012:
        return (uint8_t)(l->s.size >> 8);
    case 0x600013:
        return (uint8_t)l->s.size;
    case 0x60001C:
        return l->s.rs;
    case 0x60001D:
        return l->s.power;
    default:
        return 0;
    }
}

/// coverage: ticalc/m68k-registers 0x60001C 0x60001D
void ticalc68_lcd_write(ticalc68_lcd *l, uint32_t addr, uint8_t value)
{
    ticalc68_lcd_state *s = &l->s;
    switch (addr) {
    case 0x600010:
        s->base = (uint16_t)((s->base & 0x00FF) | (uint16_t)(value << 8));
        break;
    case 0x600011:
        s->base = (uint16_t)((s->base & 0xFF00) | value);
        break;
    case 0x600012:
        s->size = (uint16_t)((s->size & 0x00FF) | (uint16_t)((value & 0x3F) << 8));
        s->fs_acc = 0;
        break;
    case 0x600013:
        s->size = (uint16_t)((s->size & 0xFF00) | value);
        s->fs_acc = 0;
        break;
    case 0x60001C:
        s->rs = value;
        break;
    case 0x60001D:
        s->power = value;
        break;
    default:
        break;
    }
}

void ticalc68_lcd_set_dma(ticalc68_lcd *l, bool on)
{
    l->s.dma = on;
}

uint8_t ticalc68_lcd_snoop_read(const ticalc68_lcd *l)
{
    return l->s.snoop;
}

/// coverage: ticalc/m68k-registers 0x700017
void ticalc68_lcd_snoop_write(ticalc68_lcd *l, uint8_t value)
{
    l->s.snoop = value & 3;
}

uint8_t ticalc68_lcd_ctl2_read(const ticalc68_lcd *l)
{
    return (uint8_t)((l->s.ctl2 & 0x7F) | (l->s.fs ? 0x80 : 0));
}

/// coverage: ticalc/m68k-registers 0x70001D
void ticalc68_lcd_ctl2_write(ticalc68_lcd *l, uint8_t value)
{
    l->s.ctl2 = value & 0x7F;
}

void ticalc68_lcd_snoop(ticalc68_lcd *l, uint32_t addr, uint8_t value)
{
    if (l->hw < 2)
        return;
    uint32_t base = 0x4C00u + 0x1000u * l->s.snoop;
    if (addr >= base && addr < base + 0x1000)
        l->s.disp[addr - base] = value;
}

unsigned ticalc68_lcd_contrast(const ticalc68_lcd *l, uint8_t misc)
{
    if (l->hw >= 2 && (misc & 1))
        return l->s.power & 0x1Fu;
    return l->s.power & 0x0Fu;
}

bool ticalc68_lcd_on(const ticalc68_lcd *l, bool screen_power)
{
    const ticalc68_lcd_state *s = &l->s;
    if (!s->dma || !screen_power || ((s->rs >> 2) & 15) == 15)
        return false;
    if (l->hw == 1)
        return !(s->power & 0x10);
    return (s->ctl2 & 2) != 0;
}

unsigned ticalc68_lcd_stride(const ticalc68_lcd *l)
{
    return ticalc68_lcd_width(l->model) / 8;
}

void ticalc68_lcd_frame(const ticalc68_lcd *l, const uint8_t *ram, bool screen_power, uint8_t *out)
{
    unsigned stride = ticalc68_lcd_stride(l);
    unsigned rows = ticalc68_lcd_height(l->model);
    if (!ticalc68_lcd_on(l, screen_power)) {
        for (unsigned i = 0; i < stride * rows; i++)
            out[i] = 0;
        return;
    }
    unsigned pitch = (64u - ((l->s.size >> 8) & 0x3Fu)) * 2u;
    uint32_t base = (uint32_t)l->s.base * 8u;
    for (unsigned r = 0; r < rows; r++)
        for (unsigned c = 0; c < stride; c++) {
            uint32_t at = r * pitch + c;
            if (c >= pitch)
                out[r * stride + c] = 0;
            else if (l->hw == 1)
                out[r * stride + c] = ram[(base + at) & 0x3FFFF];
            else
                out[r * stride + c] = l->s.disp[at & 0xFFF];
        }
}
