/**
 * @file video.c
 * @brief The Apple II family video (video.h): scanner addresses, the display
 * modes as 560-dot lines rendered a column at a time, and the three color
 * renderers.
 */
#include "video.h"

#include "font.h"

#include <string.h>

const uint32_t a2_palette[16] = {0x000000u, 0xA70B40u, 0x401CF7u, 0xE628FFu, 0x007440u, 0x808080u,
                                 0x1990FFu, 0xBF9CFFu, 0x406300u, 0xE66F00u, 0x808080u, 0xFF8BBFu,
                                 0x19D700u, 0xBFE308u, 0x58F4BFu, 0xFFFFFFu};

#define HIRES_BLACK 0u
#define HIRES_VIOLET 3u
#define HIRES_BLUE 6u
#define HIRES_ORANGE 9u
#define HIRES_GREEN 12u
#define HIRES_WHITE 15u
#define MIXED_FIRST_LINE 160u
#define COLUMNS 40u
#define COLUMN_DOTS 14u

enum { CF_BURST = 1, CF_PHASE80 = 2, CF_HIRES = 4, CF_DELAY = 8, CF_DHIRES = 16 };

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
    bool has = aux && m->cfg.aux && (m->cfg.auxcard == A2_AUXCARD_EXTENDED_64K || (addr >= 0x400u && addr < 0x800u));
    const uint8_t *store = has ? m->s.aux : m->s.ram;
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

static bool an3_clear(const a2_machine *m)
{
    const a2_state *s = &m->s;
    if (m->cfg.model < A2_IIE || m->cfg.auxcard != A2_AUXCARD_EXTENDED_64K)
        return false;
    if (s->reset_held)
        return true;
    return s->ioudis ? s->dhires : !s->an[3];
}

static bool dhr_on(const a2_machine *m) { return m->s.col80 && an3_clear(m); }

static unsigned glyph_bits(const a2_video *v, unsigned set, uint8_t ch, unsigned sub)
{
    unsigned b = v->chars[set][ch][sub];
    unsigned a = v->attr[set][ch];
    if (a == A2_ATTR_INVERSE || (a == A2_ATTR_FLASH && v->flash))
        b ^= 0x7Fu;
    return b;
}

static unsigned rotl4(unsigned n, unsigned count) { return ((n << count) | (n >> (4u - count))) & 15u; }

static unsigned text_column(const a2_video *v, const a2_machine *m, unsigned line, bool p2, unsigned c, uint8_t *dots,
                            uint32_t *ideal)
{
    const a2_state *s = &m->s;
    bool e = m->cfg.model >= A2_IIE;
    unsigned set = (e && s->altcharset) ? 1u : 0u;
    unsigned row = line >> 3, sub = line & 7u;
    unsigned base = (p2 ? 0x800u : 0x400u) + ((row & 7u) << 7) + (row >> 3) * 40u;
    bool col80 = e && s->col80;
    uint16_t addr = (uint16_t)(base + c);
    uint8_t *d = dots + COLUMN_DOTS * c;
    if (col80) {
        for (unsigned k = 0; k < 2; k++) {
            unsigned b = glyph_bits(v, set, vram(m, k == 0, addr), sub);
            for (unsigned px = 0; px < 7; px++)
                d[7u * k + px] = (uint8_t)((b >> px) & 1u);
        }
    } else {
        unsigned b = glyph_bits(v, set, vram(m, false, addr), sub);
        for (unsigned px = 0; px < 7; px++)
            d[2u * px] = d[2u * px + 1u] = (uint8_t)((b >> px) & 1u);
    }
    for (unsigned i = 0; i < COLUMN_DOTS; i++)
        ideal[COLUMN_DOTS * c + i] = d[i] ? 0xFFFFFFu : 0u;
    return col80 ? CF_PHASE80 : 0u;
}

static unsigned lores_column(const a2_machine *m, unsigned line, bool p2, bool dbl, unsigned c, uint8_t *dots,
                             uint32_t *ideal)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x800u : 0x400u) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint16_t addr = (uint16_t)(base + c);
    unsigned cells = dbl ? 2u : 1u;
    unsigned width = dbl ? 7u : 14u;
    for (unsigned k = 0; k < cells; k++) {
        bool aux = dbl && k == 0;
        uint8_t b = vram(m, aux, addr);
        unsigned n = (line & 4u) ? (unsigned)(b >> 4) : (unsigned)(b & 15u);
        unsigned color = dbl && aux ? rotl4(n, 1) : n;
        for (unsigned i = 0; i < width; i++) {
            unsigned d = COLUMN_DOTS * c + width * k + i;
            unsigned bit = (dbl && !aux) ? (d + 1u) & 3u : d & 3u;
            dots[d] = (uint8_t)((n >> bit) & 1u);
            ideal[d] = a2_palette[color];
        }
    }
    return dbl ? CF_PHASE80 : 0u;
}

static unsigned lores7m_column(const a2_machine *m, unsigned line, bool p2, unsigned c, uint8_t *dots)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x800u : 0x400u) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint8_t b = vram(m, false, (uint16_t)(base + c));
    unsigned n = (line & 4u) ? (unsigned)(b >> 4) : (unsigned)(b & 15u);
    for (unsigned i = 0; i < COLUMN_DOTS; i++) {
        unsigned bit = ((i >> 1) + ((c & 1u) ? 2u : 0u)) & 3u;
        dots[COLUMN_DOTS * c + i] = (uint8_t)((n >> bit) & 1u);
    }
    return CF_HIRES;
}

static unsigned hires_column(const a2_machine *m, unsigned line, bool p2, unsigned c, uint8_t *dots)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x4000u : 0x2000u) + ((line & 7u) << 10) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint8_t b = vram(m, false, (uint16_t)(base + c));
    unsigned carry = c ? (unsigned)(vram(m, false, (uint16_t)(base + c - 1u)) >> 6) & 1u : 0u;
    bool delayed = (b & 0x80u) != 0 && !an3_clear(m);
    unsigned word = 0;
    for (unsigned px = 0; px < 7; px++)
        if ((b >> px) & 1u)
            word |= 3u << (2u * px);
    if (delayed)
        word = ((word << 1) | carry) & 0x3FFFu;
    for (unsigned i = 0; i < COLUMN_DOTS; i++)
        dots[COLUMN_DOTS * c + i] = (uint8_t)((word >> i) & 1u);
    return CF_HIRES | (delayed ? CF_DELAY : 0u);
}

static unsigned dhires_column(const a2_machine *m, unsigned line, bool p2, unsigned c, uint8_t *dots)
{
    unsigned row = line >> 3;
    unsigned base = (p2 ? 0x4000u : 0x2000u) + ((line & 7u) << 10) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint8_t a = vram(m, true, (uint16_t)(base + c));
    uint8_t mn = vram(m, false, (uint16_t)(base + c));
    for (unsigned k = 0; k < 7; k++) {
        dots[COLUMN_DOTS * c + k] = (uint8_t)((a >> k) & 1u);
        dots[COLUMN_DOTS * c + 7u + k] = (uint8_t)((mn >> k) & 1u);
    }
    return CF_PHASE80 | CF_DHIRES;
}

static void dhires_ideal(const uint8_t *dots, uint32_t *ideal, const uint8_t *cf)
{
    for (unsigned g = 0; g < 140; g++) {
        unsigned first = 4u * g;
        unsigned c0 = first / COLUMN_DOTS, c1 = (first + 3u) / COLUMN_DOTS;
        if (!(cf[c0] & CF_DHIRES) || !(cf[c1] & CF_DHIRES))
            continue;
        unsigned n = 0;
        for (unsigned p = 0; p < 4; p++)
            n |= (unsigned)dots[first + p] << p;
        for (unsigned p = 0; p < 4; p++)
            ideal[first + p] = a2_palette[rotl4(n, 1)];
    }
}

static bool hires_lit(const uint8_t *dots, const uint8_t *cf, int x)
{
    if (x < 0 || x >= 280)
        return false;
    unsigned col = (unsigned)x / 7u, px = (unsigned)x % 7u;
    if (!(cf[col] & CF_HIRES))
        return false;
    return dots[COLUMN_DOTS * col + 2u * px + ((cf[col] & CF_DELAY) ? 1u : 0u)] != 0;
}

static void hires_ideal(const uint8_t *dots, uint32_t *ideal, const uint8_t *cf)
{
    for (unsigned x = 0; x < 280; x++) {
        unsigned col = x / 7u;
        if (!(cf[col] & CF_HIRES))
            continue;
        unsigned idx = HIRES_BLACK;
        if (hires_lit(dots, cf, (int)x)) {
            bool neighbor = hires_lit(dots, cf, (int)x - 1) || hires_lit(dots, cf, (int)x + 1);
            bool delayed = (cf[col] & CF_DELAY) != 0;
            if (neighbor)
                idx = HIRES_WHITE;
            else if (x & 1u)
                idx = delayed ? HIRES_ORANGE : HIRES_GREEN;
            else
                idx = delayed ? HIRES_BLUE : HIRES_VIOLET;
        }
        ideal[2u * x] = ideal[2u * x + 1u] = a2_palette[idx];
    }
}

static unsigned column(const a2_video *v, const a2_machine *m, unsigned line, unsigned c, uint8_t *dots,
                       uint32_t *ideal)
{
    const a2_state *s = &m->s;
    bool e = m->cfg.model >= A2_IIE;
    bool p2 = s->page2 && !(e && s->store80);
    bool text = s->text || (s->mixed && line >= MIXED_FIRST_LINE);
    bool dbl = dhr_on(m);
    unsigned f;
    if (text)
        f = text_column(v, m, line, p2, c, dots, ideal);
    else if (s->hires && dbl)
        f = dhires_column(m, line, p2, c, dots);
    else if (s->hires)
        f = hires_column(m, line, p2, c, dots);
    else if (e && !s->col80 && an3_clear(m))
        f = lores7m_column(m, line, p2, c, dots);
    else
        f = lores_column(m, line, p2, dbl, c, dots, ideal);
    if (!s->text)
        f |= CF_BURST;
    return f;
}

/**
 * Taps of the luma and chroma low-pass filter, in dots: a triangular (Bartlett)
 * window of 7 taps, the convolution of two 4-dot boxes, sum 16. One box spans
 * exactly one color subcarrier cycle (4 dots at 14.318 MHz = 3.579545 MHz x 4),
 * so each stage has a zero at the subcarrier and its harmonics; the weights of
 * every dot phase sum equal (4 each), so any pattern that repeats every 4 dots
 * decodes to its exact solid color.
 */
static const int ntsc_taps[7] = {1, 2, 3, 4, 3, 2, 1};

/** The subcarrier at dot phase 0-3 as the synchronous demodulator sees it: cosine and sine of 90 degrees x phase. */
static const int ntsc_cos[4] = {1, 0, -1, 0};
static const int ntsc_sin[4] = {0, 1, 0, -1};

/**
 * RGB of one chroma unit, in 1/65536 of 255, for the demodulator axes at 33
 * degrees (the I axis of the burst-referenced demodulation, Q at 123), with the
 * subcarrier's fundamental at 1/sqrt(2) of the dot swing. The rows are the FCC
 * 1953 YIQ to RGB matrix (R = Y + 0.956 I + 0.621 Q, G = Y - 0.272 I - 0.647 Q,
 * B = Y - 1.106 I + 1.703 Q) rotated by that angle and scaled; with luma
 * 255 x Y they reproduce all 16 published colors of the Apple II Video Display
 * Theory palette (a2_palette) to the integer for solid areas.
 */
static const int32_t ntsc_matrix[3][2] = {{13471195, 1649}, {-6859733, -4661524}, {-583, 23995799}};

static uint32_t ntsc_pixel(const uint8_t *dots, const uint8_t *cf, int d)
{
    int y = 0, u = 0, w = 0;
    for (int k = -3; k <= 3; k++) {
        int j = d + k;
        if (j < 0 || j >= (int)A2_DOTS || !dots[j])
            continue;
        unsigned ph = ((unsigned)j + ((cf[j / (int)COLUMN_DOTS] & CF_PHASE80) ? 1u : 0u)) & 3u;
        int t = ntsc_taps[k + 3];
        y += t;
        u += t * ntsc_cos[ph];
        w += t * ntsc_sin[ph];
    }
    int64_t cu = 0, cv = 0;
    if (cf[d / (int)COLUMN_DOTS] & CF_BURST) {
        cu = 2 * u;
        cv = 2 * w;
    }
    uint32_t out = 0xFF000000u;
    for (unsigned ch = 0; ch < 3; ch++) {
        int64_t acc = (int64_t)255 * 65536 * y + ntsc_matrix[ch][0] * cu + ntsc_matrix[ch][1] * cv;
        unsigned val = acc <= 0 ? 0u : (unsigned)((acc + 8 * 65536) >> 20);
        if (val > 255u)
            val = 255u;
        out |= val << (8u * ch);
    }
    return out;
}

static void finish_line(const a2_video *v, const uint8_t *dots, uint32_t *ideal, const uint8_t *cf, uint32_t *rgba)
{
    hires_ideal(dots, ideal, cf);
    dhires_ideal(dots, ideal, cf);
    if (!rgba)
        return;
    for (unsigned d = 0; d < A2_DOTS; d++) {
        switch (v->color) {
        case A2_COLOR_MONO: rgba[d] = dots[d] ? 0xFFFFFFFFu : 0xFF000000u; break;
        case A2_COLOR_IDEAL: rgba[d] = pack(ideal[d]); break;
        default: rgba[d] = ntsc_pixel(dots, cf, (int)d); break;
        }
    }
}

bool a2_video_edge_dot(const a2_machine *m, unsigned line)
{
    const a2_state *s = &m->s;
    if (m->cfg.model >= A2_IIE || s->text || (s->mixed && line >= MIXED_FIRST_LINE) || !s->hires)
        return false;
    unsigned row = line >> 3;
    unsigned base = (s->page2 ? 0x4000u : 0x2000u) + ((line & 7u) << 10) + ((row & 7u) << 7) + (row >> 3) * 40u;
    uint8_t last = vram(m, false, (uint16_t)(base + COLUMNS - 1u));
    uint8_t hbl = vram(m, false, a2_scan_address(s, (line + 1u) % A2_LINES, 0));
    return (last & 0x80u) != 0 && (hbl & 0x80u) != 0 && (last & 0x40u) != 0;
}

void a2_video_line(const a2_video *v, const a2_machine *m, unsigned line, uint8_t *dots_out, uint32_t *rgba)
{
    uint8_t dots[A2_DOTS];
    uint32_t ideal[A2_DOTS];
    uint8_t cf[COLUMNS];
    memset(dots, 0, sizeof dots);
    memset(ideal, 0, sizeof ideal);
    for (unsigned c = 0; c < COLUMNS; c++)
        cf[c] = (uint8_t)column(v, m, line, c, dots, ideal);
    if (dots_out)
        memcpy(dots_out, dots, sizeof dots);
    finish_line(v, dots, ideal, cf, rgba);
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

static void render_columns(a2_display *d, unsigned stop_line, unsigned stop_col)
{
    while (d->next_line < A2_VISIBLE_LINES && (d->next_line < stop_line || d->next_col < stop_col)) {
        unsigned line = d->next_line;
        unsigned end = line < stop_line ? COLUMNS : stop_col;
        for (unsigned c = d->next_col; c < end; c++)
            d->col_flags[c] = (uint8_t)column(&d->video, d->m, line, c, d->dots[line], d->ideal_line);
        d->next_col = end;
        if (end == COLUMNS) {
            finish_line(&d->video, d->dots[line], d->ideal_line, d->col_flags, d->rgba[line]);
            d->next_line++;
            d->next_col = 0;
        }
    }
}

void a2_display_run(a2_display *d, uint64_t now)
{
    uint64_t frame = now / A2_FRAME_CYCLES;
    unsigned pos = (unsigned)(now % A2_FRAME_CYCLES);
    d->video.flash = ((d->frame / A2_FLASH_FRAMES) & 1u) != 0;
    if (frame != d->frame) {
        render_columns(d, A2_VISIBLE_LINES, 0);
        d->frames += frame - d->frame;
        d->frame = frame;
        d->next_line = 0;
        d->next_col = 0;
        d->video.flash = ((d->frame / A2_FLASH_FRAMES) & 1u) != 0;
    }
    unsigned line = pos / A2_LINE_CYCLES;
    unsigned cycle = pos % A2_LINE_CYCLES;
    unsigned col = cycle > 24u ? cycle - 24u - 1u : 0u;
    if (col > COLUMNS)
        col = COLUMNS;
    if (line >= A2_VISIBLE_LINES) {
        line = A2_VISIBLE_LINES;
        col = 0;
    }
    render_columns(d, line, col);
}
