/**
 * @file nick.c
 * @brief Nick's line parameter table walk and scanline drawing (nick.h).
 */
#include "nick.h"

#include <string.h>

static uint8_t vr(const rl_nick *n, uint16_t a)
{
    return n->vram[a];
}

void rl_nick_init(rl_nick *n, const uint8_t *vram, uint8_t *frame)
{
    memset(n, 0, sizeof *n);
    n->vram = vram;
    n->frame = frame;
    n->lph = 0xF0u;
    rl_nick_reset(n);
}

void rl_nick_reset(rl_nick *n)
{
    n->lines_remaining = 0;
    n->lpt_flags = 0;
    n->lpt_addr = 0;
    n->render_line = 0;
    n->vsync = false;
    n->virq = false;
}

void rl_nick_write(rl_nick *n, unsigned reg, uint8_t value)
{
    switch (reg & 3u) {
    case 0:
        n->fixbias = value;
        break;
    case 1:
        n->border = value;
        break;
    case 2:
        n->lpl = value;
        break;
    default: {
        uint8_t changed = (uint8_t)((value ^ n->lph) & 0xC0u);
        n->lph = value;
        if (changed) {
            if (!(value & 0x40u)) {
                n->lpt_flags = 0;
            } else {
                if (changed & 0x40u)
                    n->lpt_flags |= 0x80u;
                if (!(value & 0x80u))
                    n->lpt_flags |= 0x40u;
            }
        }
        break;
    }
    }
}

void rl_nick_colour(uint8_t c, uint8_t rgb[3])
{
    unsigned r = ((c >> 0) & 1u) * 4u + ((c >> 3) & 1u) * 2u + ((c >> 6) & 1u);
    unsigned g = ((c >> 1) & 1u) * 4u + ((c >> 4) & 1u) * 2u + ((c >> 7) & 1u);
    unsigned b = ((c >> 2) & 1u) * 2u + ((c >> 5) & 1u);
    rgb[0] = (uint8_t)((r * 255u + 3u) / 7u);
    rgb[1] = (uint8_t)((g * 255u + 3u) / 7u);
    rgb[2] = (uint8_t)((b * 255u + 1u) / 3u);
}

typedef struct {
    uint8_t *row;
    int x;
} rl_nick_pen;

static void put(rl_nick_pen *p, uint8_t c, unsigned count)
{
    for (unsigned i = 0; i < count; i++, p->x++)
        if (p->row && p->x >= 0 && p->x < (int)RL_NICK_FRAME_W)
            p->row[p->x] = c;
}

static uint8_t colour_index(const rl_nick *n, unsigned pen)
{
    if (pen & 8u)
        return (uint8_t)(((n->fixbias & 0x1Fu) << 3) | (pen & 7u));
    return n->lpb.col[pen & 7u];
}

static unsigned pen4(uint8_t d)
{
    return ((d >> 7) & 1u) | (((d >> 3) & 1u) << 1);
}

static unsigned pen16(uint8_t d)
{
    return ((d >> 7) & 1u) | (((d >> 3) & 1u) << 1) | (((d >> 5) & 1u) << 2) | (((d >> 1) & 1u) << 3);
}

static void two_colour(const rl_nick *n, rl_nick_pen *p, unsigned pen0, unsigned pen1, uint8_t data, unsigned w)
{
    uint8_t c0 = colour_index(n, pen0), c1 = colour_index(n, pen1);
    for (unsigned i = 0; i < 8; i++, data = (uint8_t)(data << 1))
        put(p, (data & 0x80u) ? c1 : c0, w);
}

static void pixels(const rl_nick *n, rl_nick_pen *p, uint8_t data, uint8_t code, unsigned scale)
{
    unsigned offs = 0;
    if ((n->lpb.rm & 0x80u) && (code & 0x40u))
        offs |= 4u;
    if ((n->lpb.rm & 0x40u) && (code & 0x80u))
        offs |= 2u;
    if ((n->lpb.lm & 0x40u) && (data & 0x01u)) {
        data &= 0xFEu;
        offs |= 4u;
    }
    if ((n->lpb.lm & 0x80u) && (data & 0x80u)) {
        data &= 0x7Fu;
        offs |= 2u;
    }
    switch ((n->lpb.mb >> 5) & 3u) {
    case RL_NICK_2_COLOUR:
        two_colour(n, p, offs, offs | 1u, data, scale);
        break;
    case RL_NICK_4_COLOUR:
        for (unsigned i = 0; i < 4; i++, data = (uint8_t)(data << 1))
            put(p, colour_index(n, pen4(data) | offs), 2u * scale);
        break;
    case RL_NICK_16_COLOUR:
        for (unsigned i = 0; i < 2; i++, data = (uint8_t)(data << 1))
            put(p, colour_index(n, pen16(data) | offs), 4u * scale);
        break;
    default:
        put(p, data, 8u * scale);
        break;
    }
}

static void attribute(const rl_nick *n, rl_nick_pen *p, uint8_t attr, uint8_t data)
{
    if (n->lpb.lm & 0x40u)
        data &= 0xFEu;
    if (n->lpb.lm & 0x80u)
        data &= 0x7Fu;
    uint8_t c[2] = {colour_index(n, attr >> 4), colour_index(n, attr & 0x0Fu)};
    switch ((n->lpb.mb >> 5) & 3u) {
    case RL_NICK_2_COLOUR:
        two_colour(n, p, attr >> 4, attr & 0x0Fu, data, 2);
        break;
    case RL_NICK_4_COLOUR:
        for (unsigned i = 0; i < 4; i++)
            put(p, c[(data >> (7u - i)) & 1u], 4);
        break;
    case RL_NICK_16_COLOUR:
        for (unsigned i = 0; i < 2; i++)
            put(p, c[(data >> (7u - i)) & 1u], 8);
        break;
    default:
        put(p, data, RL_NICK_SLOT_PIXELS);
        break;
    }
}

static void display(rl_nick *n, rl_nick_pen *p, int slots)
{
    unsigned vmode = (n->lpb.mb >> 1) & 7u;
    for (int i = 0; i < slots; i++) {
        uint8_t a, b;
        switch (vmode) {
        case RL_NICK_PIXEL:
            a = vr(n, n->ld1++);
            b = vr(n, n->ld1++);
            pixels(n, p, a, a, 1);
            pixels(n, p, b, b, 1);
            break;
        case RL_NICK_LPIXEL:
            a = vr(n, n->ld1++);
            pixels(n, p, a, a, 2);
            break;
        case RL_NICK_ATTRIBUTE:
            a = vr(n, n->ld1++);
            b = vr(n, n->ld2++);
            attribute(n, p, a, b);
            break;
        case RL_NICK_CH256:
            a = vr(n, n->ld1++);
            b = vr(n, (uint16_t)(((n->ld2 & 0xFFu) << 8) | a));
            pixels(n, p, b, a, 2);
            break;
        case RL_NICK_CH128:
            a = vr(n, n->ld1++);
            b = vr(n, (uint16_t)(((n->ld2 & 0x1FFu) << 7) | (a & 0x7Fu)));
            pixels(n, p, b, a, 2);
            break;
        case RL_NICK_CH64:
            a = vr(n, n->ld1++);
            b = vr(n, (uint16_t)(((n->ld2 & 0x3FFu) << 6) | (a & 0x3Fu)));
            pixels(n, p, b, a, 2);
            break;
        default:
            put(p, n->border, RL_NICK_SLOT_PIXELS);
            break;
        }
    }
}

static void load_lpb(rl_nick *n)
{
    uint16_t a = n->lpt_addr;
    rl_nick_lpb *l = &n->lpb;
    l->sc = vr(n, a);
    l->mb = vr(n, (uint16_t)(a + 1u));
    l->lm = vr(n, (uint16_t)(a + 2u));
    l->rm = vr(n, (uint16_t)(a + 3u));
    l->ld1 = (uint16_t)(vr(n, (uint16_t)(a + 4u)) | (vr(n, (uint16_t)(a + 5u)) << 8));
    l->ld2 = (uint16_t)(vr(n, (uint16_t)(a + 6u)) | (vr(n, (uint16_t)(a + 7u)) << 8));
    for (unsigned i = 0; i < 8; i++)
        l->col[i] = vr(n, (uint16_t)(a + 8u + i));
}

bool rl_nick_line(rl_nick *n)
{
    load_lpb(n);
    n->virq = (n->lpb.mb & RL_NICK_MB_VINT) != 0;
    unsigned vmode = (n->lpb.mb >> 1) & 7u;
    bool vsync = vmode == RL_NICK_VSYNC;
    if (vsync && !n->vsync)
        n->render_line = 0;
    else if (n->render_line < RL_NICK_FRAME_H)
        n->render_line++;
    n->vsync = vsync;

    rl_nick_pen p = {NULL, 0};
    if (n->frame && n->render_line < RL_NICK_FRAME_H)
        p.row = n->frame + (size_t)n->render_line * RL_NICK_FRAME_W;

    if (n->lines_remaining <= 0 || !(n->lpb.mb & RL_NICK_MB_VRES))
        n->ld1 = n->lpb.ld1;
    if (vmode >= RL_NICK_CH256 && vmode <= RL_NICK_CH64)
        n->ld2++;
    if (n->lines_remaining <= 0) {
        n->ld2 = n->lpb.ld2;
        n->lines_remaining = 0x100 - n->lpb.sc;
    }

    if (vsync) {
        put(&p, 0, RL_NICK_FRAME_W);
    } else {
        int lm = n->lpb.lm & 0x3F, rm = n->lpb.rm & 0x3F;
        int first = (int)RL_NICK_FIRST_SLOT, end = (int)(RL_NICK_FIRST_SLOT + RL_NICK_DISPLAY_SLOTS);
        if (rm <= lm) {
            put(&p, n->border, RL_NICK_FRAME_W);
        } else {
            p.x = (lm - first) * (int)RL_NICK_SLOT_PIXELS;
            if (lm > first) {
                p.x = 0;
                put(&p, n->border, (unsigned)(lm - first) * RL_NICK_SLOT_PIXELS);
            }
            display(n, &p, rm - lm);
            if (rm < end) {
                p.x = (rm - first) * (int)RL_NICK_SLOT_PIXELS;
                put(&p, n->border, (unsigned)(end - rm) * RL_NICK_SLOT_PIXELS);
            }
        }
    }

    n->lines_remaining--;
    if (n->lines_remaining == 0 || (n->lpt_flags & 0x80u)) {
        if (n->lph & 0x40u) {
            if (!((n->lpb.mb & RL_NICK_MB_RELOAD) || (n->lpt_flags & 0x40u)))
                n->lpt_addr = (uint16_t)((n->lpt_addr + 0x10u) & 0xFFF0u);
            else
                n->lpt_addr = (uint16_t)((n->lpl << 4) | ((n->lph & 0x0Fu) << 12));
        }
        if (n->lpt_flags & 0x80u)
            n->lines_remaining = 0;
    }
    n->lpt_flags = (uint8_t)((n->lph & ((uint8_t)~n->lph >> 1)) & 0x40u);
    n->lines++;
    return n->virq;
}
