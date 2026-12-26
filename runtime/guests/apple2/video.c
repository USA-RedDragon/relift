/**
 * @file video.c
 * @brief The Apple II family video (video.h): scanner addresses, the display
 * modes as 560-dot lines and the three color renderers.
 */
#include "video.h"

#include "font.h"

#include <string.h>

const uint32_t a2_palette[16] = {0x000000u, 0xDD0033u, 0x000099u, 0xDD22DDu, 0x007722u, 0x555555u,
                                 0x2222FFu, 0x66AAFFu, 0x885500u, 0xFF6600u, 0xAAAAAAu, 0xFF9988u,
                                 0x11DD00u, 0xFFFF00u, 0x44FF99u, 0xFFFFFFu};

#define HIRES_BLACK 0u
#define HIRES_VIOLET 3u
#define HIRES_BLUE 6u
#define HIRES_ORANGE 9u
#define HIRES_GREEN 12u
#define HIRES_WHITE 15u
#define MIXED_FIRST_LINE 160u

static uint32_t pack(uint32_t rgb)
{
    return 0xFF000000u | ((rgb & 0xFFu) << 16) | (rgb & 0xFF00u) | ((rgb >> 16) & 0xFFu);
}

static void set_glyph(uint8_t *row8, const uint8_t *src5)
{
    for (unsigned r = 0; r < 8; r++) {
        unsigned bits = 0;
        for (unsigned k = 0; k < 5; k++)
            if ((src5[r] >> (4u - k)) & 1u)
                bits |= 1u << (k + 1u);
        row8[r] = (uint8_t)bits;
    }
}

void a2_video_init(a2_video *v, a2_model model)
{
    memset(v, 0, sizeof *v);
    v->color = A2_COLOR_IDEAL;
    bool e = model >= A2_IIE;
    bool enh = model == A2_IIE_ENH || model == A2_IIC;
    for (unsigned c = 0; c < 256; c++) {
        unsigned a = c & 0x3Fu;
        unsigned ascii = a < 0x20u ? a + 0x40u : a;
        set_glyph(v->chars[0][c], a2_font[ascii - 0x20u]);
        v->attr[0][c] = c < 0x40u ? A2_ATTR_INVERSE : c < 0x80u ? A2_ATTR_FLASH : A2_ATTR_NORMAL;
        if (!e) {
            memcpy(v->chars[1][c], v->chars[0][c], 8);
            v->attr[1][c] = v->attr[0][c];
            continue;
        }
        unsigned low = c & 0x7Fu;
        unsigned alt = low < 0x20u ? low + 0x40u : low;
        if (enh && c >= 0x40u && c < 0x60u) {
            set_glyph(v->chars[1][c], a2_mousetext[c - 0x40u]);
            v->attr[1][c] = A2_ATTR_NORMAL;
        } else {
            set_glyph(v->chars[1][c], a2_font[alt - 0x20u]);
            v->attr[1][c] = c < 0x80u ? A2_ATTR_INVERSE : A2_ATTR_NORMAL;
        }
    }
}

static uint8_t vram(const a2_machine *m, bool aux, uint16_t addr)
{
    unsigned p = (unsigned)addr >> A2_PAGE_SHIFT;
    const uint8_t *store = (aux && m->cfg.aux) ? m->s.aux : m->s.ram;
    if (m->page[p].direct && m->page[p].wr == store + (p << A2_PAGE_SHIFT))
        return m->win[addr];
    return store[addr];
}

uint16_t a2_scan_address(const a2_state *s, unsigned line, unsigned cycle)
{
    unsigned v = line < 256u ? 256u + line : 0xFAu + (line - 256u);
    unsigned h = cycle ? 0x40u + cycle - 1u : 0u;
    unsigned sum = (40u * ((v >> 6) & 3u) + h - 0x58u) & 0x7Fu;
    bool p2 = s->page2 && !s->store80;
    bool hires = s->hires && !s->text && !(s->mixed && (v & 0x20u) && (v & 0x80u));
    unsigned a = sum + (((v >> 3) & 7u) << 7);
    if (hires)
        return (uint16_t)((p2 ? 0x4000u : 0x2000u) + ((v & 7u) << 10) + a);
    return (uint16_t)((p2 ? 0x800u : 0x400u) + a);
}

uint8_t a2_scan_byte(const a2_machine *m, uint64_t now)
{
    unsigned pos = (unsigned)(now % A2_FRAME_CYCLES);
    return vram(m, false, a2_scan_address(&m->s, pos / A2_LINE_CYCLES, pos % A2_LINE_CYCLES));
}

uint8_t a2_video_float_bus(void *user, uint64_t now) { return a2_scan_byte((const a2_machine *)user, now); }

void a2_video_attach(a2_machine *m) { a2_set_float_bus(m, a2_video_float_bus, m); }

static bool dhr_on(const a2_machine *m)
{
    const a2_state *s = &m->s;
    if (m->cfg.model < A2_IIE || !s->col80)
        return false;
    return s->ioudis ? s->dhires : !s->an[3];
}

static unsigned glyph_bits(const a2_video *v, unsigned set, uint8_t ch, unsigned sub)
{
    unsigned b = v->chars[set][ch][sub];
    unsigned a = v->attr[set][ch];
    if (a == A2_ATTR_INVERSE || (a == A2_ATTR_FLASH && v->flash))
        b ^= 0x7Fu;
    return b;
}

static void text_line(const a2_video *v, const a2_machine *m, unsigned line, bool p2, uint8_t *dots, uint32_t *ideal)
{
    const a2_state *s = &m->s;
    bool e = m->cfg.model >= A2_IIE;
    unsigned set = (e && s->altcharset) ? 1u : 0u;
    unsigned row = line >> 3, sub = line & 7u;
    unsigned base = (p2 ? 0x800u : 0x400u) + ((row & 7u) << 7) + (row >> 3) * 40u;
    bool col80 = e && s->col80;
    for (unsigned c = 0; c < 40; c++) {
        uint16_t addr = (uint16_t)(base + c);
        if (col80) {
            for (unsigned k = 0; k < 2; k++) {
                unsigned b = glyph_bits(v, set, vram(m, k == 0, addr), sub);
                for (unsigned px = 0; px < 7; px++)
                    dots[14u * c + 7u * k + px] = (uint8_t)((b >> px) & 1u);
            }
        } else {
            unsigned b = glyph_bits(v, set, vram(m, false, addr), sub);
            for (unsigned px = 0; px < 7; px++)
                dots[14u * c + 2u * px] = dots[14u * c + 2u * px + 1u] = (uint8_t)((b >> px) & 1u);
        }
    }
    for (unsigned d = 0; d < A2_DOTS; d++)
        ideal[d] = dots[d] ? 0xFFFFFFu : 0u;
}

static void lores_line(const a2_machine *m, unsigned line, bool p2, bool dbl, uint8_t *dots, uint32_t *ideal)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x800u : 0x400u) + ((row & 7u) << 7) + (row >> 3) * 40u;
    for (unsigned c = 0; c < 40; c++) {
        uint16_t addr = (uint16_t)(base + c);
        unsigned cells = dbl ? 2u : 1u;
        unsigned width = dbl ? 7u : 14u;
        for (unsigned k = 0; k < cells; k++) {
            uint8_t b = vram(m, dbl && k == 0, addr);
            unsigned n = (line & 4u) ? (unsigned)(b >> 4) : (unsigned)(b & 15u);
            for (unsigned i = 0; i < width; i++) {
                unsigned d = 14u * c + width * k + i;
                dots[d] = (uint8_t)((n >> (d & 3u)) & 1u);
                ideal[d] = a2_palette[n];
            }
        }
    }
}

static void hires_line(const a2_machine *m, unsigned line, bool p2, uint8_t *dots, uint32_t *ideal)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x4000u : 0x2000u) + ((line & 7u) << 10) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint8_t b[40];
    for (unsigned c = 0; c < 40; c++)
        b[c] = vram(m, false, (uint16_t)(base + c));
#define PIX(x) ((b[(x) / 7u] >> ((x) % 7u)) & 1u)
    for (unsigned d = 0; d < A2_DOTS; d++) {
        unsigned x = d >> 1;
        bool delayed = (b[x / 7u] & 0x80u) != 0;
        unsigned src = delayed ? d - 1u : d;
        dots[d] = (delayed && d == 0) ? 0u : (uint8_t)PIX(src >> 1);
    }
    for (unsigned x = 0; x < 280; x++) {
        unsigned idx = HIRES_BLACK;
        if (PIX(x)) {
            bool neighbor = (x > 0 && PIX(x - 1u)) || (x < 279 && PIX(x + 1u));
            bool delayed = (b[x / 7u] & 0x80u) != 0;
            if (neighbor)
                idx = HIRES_WHITE;
            else if (x & 1u)
                idx = delayed ? HIRES_ORANGE : HIRES_GREEN;
            else
                idx = delayed ? HIRES_BLUE : HIRES_VIOLET;
        }
        ideal[2u * x] = ideal[2u * x + 1u] = a2_palette[idx];
    }
#undef PIX
}

static void dhires_line(const a2_machine *m, unsigned line, bool p2, uint8_t *dots, uint32_t *ideal)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x4000u : 0x2000u) + ((line & 7u) << 10) + ((row & 7u) << 7) + (row >> 3) * 40u;
    for (unsigned c = 0; c < 40; c++) {
        uint8_t a = vram(m, true, (uint16_t)(base + c));
        uint8_t mn = vram(m, false, (uint16_t)(base + c));
        for (unsigned k = 0; k < 7; k++) {
            dots[14u * c + k] = (uint8_t)((a >> k) & 1u);
            dots[14u * c + 7u + k] = (uint8_t)((mn >> k) & 1u);
        }
    }
    for (unsigned g = 0; g < 140; g++) {
        unsigned n = 0;
        for (unsigned p = 0; p < 4; p++)
            n |= (unsigned)dots[4u * g + p] << p;
        for (unsigned p = 0; p < 4; p++)
            ideal[4u * g + p] = a2_palette[n];
    }
}

static unsigned clamp8(int v1024)
{
    if (v1024 < 0)
        v1024 = 0;
    if (v1024 > 1024)
        v1024 = 1024;
    return (unsigned)(v1024 * 255 / 1024);
}

static uint32_t ntsc_pixel(const uint8_t *dots, int d, bool burst)
{
    int y = 0, i = 0, q = 0;
    for (int k = -1; k <= 2; k++) {
        int j = d + k;
        if (j < 0 || j >= (int)A2_DOTS || !dots[j])
            continue;
        y++;
        switch (j & 3) {
        case 0: i++; break;
        case 1: q++; break;
        case 2: i--; break;
        default: q--; break;
        }
    }
    int luma = y * 256;
    int ci = 0, cq = 0;
    if (burst) {
        ci = 308 * i - 112 * q;
        cq = 112 * i + 308 * q;
    }
    unsigned r = clamp8(luma + (979 * ci + 636 * cq) / 1024);
    unsigned g = clamp8(luma - (279 * ci + 663 * cq) / 1024);
    unsigned b = clamp8(luma + (-1133 * ci + 1744 * cq) / 1024);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

void a2_video_line(const a2_video *v, const a2_machine *m, unsigned line, uint8_t *dots_out, uint32_t *rgba)
{
    const a2_state *s = &m->s;
    uint8_t dots[A2_DOTS];
    uint32_t ideal[A2_DOTS];
    memset(dots, 0, sizeof dots);
    memset(ideal, 0, sizeof ideal);
    bool e = m->cfg.model >= A2_IIE;
    bool p2 = s->page2 && !(e && s->store80);
    bool text = s->text || (s->mixed && line >= MIXED_FIRST_LINE);
    bool dbl = dhr_on(m);
    if (text)
        text_line(v, m, line, p2, dots, ideal);
    else if (s->hires && dbl)
        dhires_line(m, line, p2, dots, ideal);
    else if (s->hires)
        hires_line(m, line, p2, dots, ideal);
    else
        lores_line(m, line, p2, dbl, dots, ideal);
    if (dots_out)
        memcpy(dots_out, dots, sizeof dots);
    if (!rgba)
        return;
    bool burst = !s->text;
    for (unsigned d = 0; d < A2_DOTS; d++) {
        switch (v->color) {
        case A2_COLOR_MONO: rgba[d] = dots[d] ? 0xFFFFFFFFu : 0xFF000000u; break;
        case A2_COLOR_IDEAL: rgba[d] = pack(ideal[d]); break;
        default: rgba[d] = ntsc_pixel(dots, (int)d, burst); break;
        }
    }
}

void a2_video_frame(const a2_video *v, const a2_machine *m, uint8_t *dots, uint32_t *rgba)
{
    for (unsigned l = 0; l < A2_VISIBLE_LINES; l++)
        a2_video_line(v, m, l, dots ? dots + (size_t)l * A2_DOTS : NULL, rgba ? rgba + (size_t)l * A2_DOTS : NULL);
}

void a2_video_double(const uint32_t *src, uint32_t *dst)
{
    for (unsigned l = 0; l < A2_VISIBLE_LINES; l++) {
        memcpy(dst + (size_t)(2u * l) * A2_DOTS, src + (size_t)l * A2_DOTS, A2_DOTS * sizeof *src);
        memcpy(dst + (size_t)(2u * l + 1u) * A2_DOTS, src + (size_t)l * A2_DOTS, A2_DOTS * sizeof *src);
    }
}

void a2_display_init(a2_display *d, a2_machine *m)
{
    memset(d, 0, sizeof *d);
    a2_video_init(&d->video, m->cfg.model);
    d->m = m;
    a2_video_attach(m);
}

static void render_to(a2_display *d, unsigned limit)
{
    d->video.flash = ((d->frame / A2_FLASH_FRAMES) & 1u) != 0;
    while (d->next_line < limit) {
        a2_video_line(&d->video, d->m, d->next_line, d->dots[d->next_line], d->rgba[d->next_line]);
        d->next_line++;
    }
}

void a2_display_run(a2_display *d, uint64_t now)
{
    uint64_t frame = now / A2_FRAME_CYCLES;
    unsigned pos = (unsigned)(now % A2_FRAME_CYCLES);
    if (frame != d->frame) {
        render_to(d, A2_VISIBLE_LINES);
        d->frames += frame - d->frame;
        d->frame = frame;
        d->next_line = 0;
    }
    unsigned done = pos / A2_LINE_CYCLES;
    render_to(d, done > A2_VISIBLE_LINES ? A2_VISIBLE_LINES : done);
}
