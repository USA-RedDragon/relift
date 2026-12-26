/**
 * @file ticalcce_lcd.c
 * @brief The PL111 LCD controller of the TI-84 Plus CE; see ticalcce_lcd.h.
 */
#include "ticalcce_lcd.h"

#include "ticalcce_reg.h"

#include <string.h>

enum { CTRL_EN = 1, CTRL_BGR = 1u << 8, CTRL_BEBO = 1u << 9, CTRL_BEPO = 1u << 10, CTRL_PWR = 1u << 11 };

void ticalcce_lcd_init(ticalcce_lcd *l)
{
    memset(l, 0, sizeof *l);
    l->pixel_clock_hz = 24000000u;
}

void ticalcce_lcd_set_pixel_clock(ticalcce_lcd *l, uint32_t hz)
{
    l->pixel_clock_hz = hz;
}

static uint32_t ppl(const ticalcce_lcd *l)
{
    return 16u * (((l->timing[0] >> 2) & 0x3F) + 1u);
}

static uint32_t lpp(const ticalcce_lcd *l)
{
    return (l->timing[1] & 0x3FF) + 1u;
}

uint64_t ticalcce_lcd_frame_clocks(const ticalcce_lcd *l)
{
    uint64_t hsw = ((l->timing[0] >> 8) & 0xFF) + 1u, hfp = ((l->timing[0] >> 16) & 0xFF) + 1u, hbp = ((l->timing[0] >> 24) & 0xFF) + 1u;
    uint64_t vsw = ((l->timing[1] >> 10) & 0x3F) + 1u, vfp = (l->timing[1] >> 16) & 0xFF, vbp = (l->timing[1] >> 24) & 0xFF;
    uint64_t pcd = (l->timing[2] & 0x1F) + 2u;
    uint64_t line = (hsw + hbp + ppl(l) + hfp) * pcd;
    return line * (vsw + vbp + lpp(l) + vfp);
}

static uint64_t vcomp_offset(const ticalcce_lcd *l)
{
    uint64_t hsw = ((l->timing[0] >> 8) & 0xFF) + 1u, hfp = ((l->timing[0] >> 16) & 0xFF) + 1u, hbp = ((l->timing[0] >> 24) & 0xFF) + 1u;
    uint64_t vsw = ((l->timing[1] >> 10) & 0x3F) + 1u, vbp = (l->timing[1] >> 24) & 0xFF;
    uint64_t line = (hsw + hbp + ppl(l) + hfp) * ((l->timing[2] & 0x1F) + 2u);
    switch ((l->control >> 12) & 3) {
    case 0:
        return 0;
    case 1:
        return vsw * line;
    case 2:
        return (vsw + vbp) * line;
    default:
        return (vsw + vbp + lpp(l)) * line;
    }
}

uint32_t ticalcce_lcd_base(const ticalcce_lcd *l)
{
    return 0xD00000u | (l->upbase & 0x7FFF8u);
}

uint64_t ticalcce_lcd_advance(ticalcce_lcd *l, uint64_t cycles, uint32_t cpu_hz)
{
    if (!(l->control & CTRL_EN))
        return 0;
    uint64_t frame = ticalcce_lcd_frame_clocks(l);
    if (!frame)
        return 0;
    l->acc += cycles * l->pixel_clock_hz;
    uint64_t clocks = l->acc / cpu_hz;
    l->acc %= cpu_hz;
    uint64_t vc = vcomp_offset(l);
    uint64_t ends = l->frame_pos + clocks;
    uint64_t done = ends / frame;
    bool hit;
    if (l->frame_pos < vc)
        hit = ends >= vc;
    else
        hit = ends >= vc + frame;
    if (hit)
        l->ris |= TICALCCE_LCD_INT_VCOMP;
    l->frame_pos = ends % frame;
    l->frames += done;
    if (done) {
        uint32_t now = ticalcce_lcd_base(l);
        if (now != l->upcurr) {
            l->upcurr = now;
            l->ris |= TICALCCE_LCD_INT_LNBU;
        }
    }
    return done;
}

/// coverage: ticalc/ce-registers 0x4000
uint8_t ticalcce_lcd_read(const ticalcce_lcd *l, unsigned offset)
{
    offset &= 0xFFF;
    unsigned b = offset & 3;
    if (offset >= 0x200 && offset < 0x400)
        return ticalcce_get8(l->palette[(offset - 0x200) >> 1], offset & 1);
    if (offset >= 0x800 && offset < 0xC00)
        return ticalcce_get8(l->cursor_image[(offset - 0x800) >> 2], b);
    if (offset >= 0xC00 && offset < 0xC30) {
        unsigned i = (offset - 0xC00) >> 2;
        if (i == 0x28 >> 2 || i == 0x2C >> 2)
            return 0;
        return ticalcce_get8(l->cursor[i], b);
    }
    if (offset >= 0xFE0) {
        static const uint8_t ids[8] = {0x11, 0x11, 0x14, 0x00, 0x0D, 0xF0, 0x05, 0xB1};
        return (offset & 3) == 0 ? ids[(offset - 0xFE0) >> 2] : 0;
    }
    switch (offset & ~3u) {
    case 0x00:
    case 0x04:
    case 0x08:
    case 0x0C:
        return ticalcce_get8(l->timing[offset >> 2], b);
    case 0x10:
        return ticalcce_get8(l->upbase, b);
    case 0x14:
        return ticalcce_get8(l->lpbase, b);
    case 0x18:
        return ticalcce_get8(l->control, b);
    case 0x1C:
        return ticalcce_get8(l->imsc, b);
    case 0x20:
        return ticalcce_get8(l->ris, b);
    case 0x24:
        return ticalcce_get8(l->ris & l->imsc, b);
    case 0x2C:
        return ticalcce_get8(l->upcurr, b);
    default:
        return 0;
    }
}

void ticalcce_lcd_write(ticalcce_lcd *l, unsigned offset, uint8_t value)
{
    offset &= 0xFFF;
    unsigned b = offset & 3;
    if (offset >= 0x200 && offset < 0x400) {
        unsigned i = (offset - 0x200) >> 1;
        l->palette[i] = (uint16_t)ticalcce_put8(l->palette[i], offset & 1, value);
        return;
    }
    if (offset >= 0x800 && offset < 0xC00) {
        unsigned i = (offset - 0x800) >> 2;
        l->cursor_image[i] = ticalcce_put8(l->cursor_image[i], b, value);
        return;
    }
    if (offset >= 0xC00 && offset < 0xC30) {
        unsigned i = (offset - 0xC00) >> 2;
        l->cursor[i] = ticalcce_put8(l->cursor[i], b, value);
        return;
    }
    switch (offset & ~3u) {
    case 0x00:
    case 0x04:
    case 0x08:
    case 0x0C:
        l->timing[offset >> 2] = ticalcce_put8(l->timing[offset >> 2], b, value);
        break;
    case 0x10:
        l->upbase = ticalcce_put8(l->upbase, b, value);
        break;
    case 0x14:
        l->lpbase = ticalcce_put8(l->lpbase, b, value);
        break;
    case 0x18: {
        bool was = (l->control & CTRL_EN) != 0;
        l->control = ticalcce_put8(l->control, b, value) & 0x3FFF;
        if (!was && (l->control & CTRL_EN)) {
            l->frame_pos = 0;
            l->acc = 0;
            l->upcurr = ticalcce_lcd_base(l);
        }
        break;
    }
    case 0x1C:
        l->imsc = ticalcce_put8(l->imsc, b, value) & 0x1E;
        break;
    case 0x28:
        l->ris &= ~((uint32_t)value << (8 * b));
        break;
    default:
        break;
    }
}

bool ticalcce_lcd_line(const ticalcce_lcd *l)
{
    return (l->ris & l->imsc) != 0;
}

unsigned ticalcce_lcd_bpp(const ticalcce_lcd *l)
{
    static const unsigned table[8] = {1, 2, 4, 8, 16, 24, 16, 16};
    return table[(l->control >> 1) & 7];
}

static uint8_t dma_byte(const uint8_t *ram, size_t len, uint32_t addr)
{
    uint32_t off = (addr - 0xD00000u) & 0x7FFFFu;
    return off < len ? ram[off] : 0;
}

static uint16_t to565(unsigned r5, unsigned g6, unsigned b5, bool bgr)
{
    if (bgr) {
        unsigned t = r5;
        r5 = b5;
        b5 = t;
    }
    return (uint16_t)(r5 << 11 | g6 << 5 | b5);
}

void ticalcce_lcd_frame(const ticalcce_lcd *l, const uint8_t *ram, size_t len, uint16_t *out)
{
    size_t total = (size_t)TICALCCE_LCD_WIDTH * TICALCCE_LCD_HEIGHT;
    if (!(l->control & CTRL_EN)) {
        memset(out, 0, total * sizeof *out);
        return;
    }
    unsigned mode = (l->control >> 1) & 7;
    bool bgr = (l->control & CTRL_BGR) != 0;
    uint32_t base = ticalcce_lcd_base(l);
    unsigned bpp = ticalcce_lcd_bpp(l);
    for (size_t i = 0; i < total; i++) {
        uint16_t px;
        if (mode <= 3) {
            size_t bit = i * bpp;
            uint32_t byte = (uint32_t)(bit >> 3);
            if (l->control & CTRL_BEBO)
                byte = (byte & ~3u) | (3u - (byte & 3u));
            unsigned v = dma_byte(ram, len, base + byte);
            unsigned shift = (unsigned)(bit & 7);
            if (!(l->control & CTRL_BEPO))
                v >>= shift;
            else
                v >>= 8 - bpp - shift;
            v &= (1u << bpp) - 1u;
            uint16_t e = l->palette[v];
            px = to565(e & 0x1F, (unsigned)(((e >> 5) & 0x1F) << 1 | (e >> 15)), (e >> 10) & 0x1F, bgr);
        } else if (mode == 5) {
            uint32_t a = base + (uint32_t)(i * 3);
            if (l->control & CTRL_BEBO) {
                unsigned r = dma_byte(ram, len, (a & ~3u) + (3u - (a & 3u)));
                unsigned g = dma_byte(ram, len, ((a + 1) & ~3u) + (3u - ((a + 1) & 3u)));
                unsigned b = dma_byte(ram, len, ((a + 2) & ~3u) + (3u - ((a + 2) & 3u)));
                px = to565(r >> 3, g >> 2, b >> 3, bgr);
            } else {
                px = to565(dma_byte(ram, len, a) >> 3, dma_byte(ram, len, a + 1) >> 2, dma_byte(ram, len, a + 2) >> 3, bgr);
            }
        } else {
            uint32_t a = base + (uint32_t)(i * 2);
            unsigned lo, hi;
            if (l->control & CTRL_BEBO) {
                lo = dma_byte(ram, len, (a & ~3u) + (3u - (a & 3u)));
                hi = dma_byte(ram, len, ((a + 1) & ~3u) + (3u - ((a + 1) & 3u)));
            } else {
                lo = dma_byte(ram, len, a);
                hi = dma_byte(ram, len, a + 1);
            }
            unsigned v = lo | hi << 8;
            if (mode == 6) {
                px = to565(v & 0x1F, (v >> 5) & 0x3F, (v >> 11) & 0x1F, bgr);
            } else if (mode == 4) {
                px = to565(v & 0x1F, ((v >> 5) & 0x1F) << 1 | (v >> 15), (v >> 10) & 0x1F, bgr);
            } else {
                px = to565((v & 0xF) << 1, ((v >> 4) & 0xF) << 2, ((v >> 8) & 0xF) << 1, bgr);
            }
        }
        out[i] = px;
    }
}
