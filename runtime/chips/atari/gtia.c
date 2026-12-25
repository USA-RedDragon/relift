/**
 * @file gtia.c
 * @brief GTIA drawn two color clocks per machine cycle from ANTIC's codes:
 * players and missiles, the priority network, collisions and the GTIA
 * modes.
 */
#include "gtia.h"

#include <string.h>

#define CODE_HIRES 0x08u
#define CODE_BLANK 0x80u
#define VISIBLE_FROM 34u
#define VISIBLE_TO 222u

static const int16_t HUE_IQ[15][2] = {
    {545, -839}, {127, -992}, {-316, -949}, {-696, -718}, {-938, -345}, {-995, 96}, {-855, 518}, {-546, 838},
    {-129, 992}, {314, 949}, {695, 719}, {938, 347}, {996, -94}, {856, -517}, {548, -837},
};

static uint32_t lines_of(rl_atari_region r) { return r == RL_ATARI_PAL ? RL_ANTIC_LINES_PAL : RL_ANTIC_LINES_NTSC; }

void rl_gtia_reset(rl_gtia *g, rl_gtia_kind kind, rl_atari_region region, rl_antic *antic)
{
    memset(g, 0, sizeof *g);
    g->s.kind = kind;
    g->s.region = region;
    g->antic = antic;
    if (antic)
        antic->gtia = g;
}

void rl_gtia_catch_up(rl_gtia *g, uint64_t until)
{
    if (g->antic)
        rl_antic_catch_up(g->antic, until);
}

static unsigned wpb(uint8_t size) { return (size & 3u) == 1 ? 2u : (size & 3u) == 3 ? 4u : 1u; }

static unsigned players_at(const rl_gtia_state *s, uint32_t cc, unsigned *missiles)
{
    unsigned p = 0, m = 0;
    for (unsigned i = 0; i < 4; i++) {
        const rl_gtia_object *o = &s->player[i];
        unsigned w = wpb(o->size);
        uint32_t dx = cc - o->hpos;
        if (cc >= o->hpos && dx < 8u * w && ((o->graf >> (7u - dx / w)) & 1u))
            p |= 1u << i;
        uint8_t mb = (uint8_t)((s->missile[0].graf >> (2u * i)) & 3u);
        unsigned mw = wpb((uint8_t)(s->missile[0].size >> (2u * i)));
        uint32_t mx = cc - s->missile[i].hpos;
        if (cc >= s->missile[i].hpos && mx < 2u * mw && ((mb >> (1u - mx / mw)) & 1u))
            m |= 1u << i;
    }
    *missiles = m;
    return p;
}

static uint8_t pf_bits(uint8_t code)
{
    if (code & CODE_HIRES)
        return 4u;
    uint8_t c = code & 7u;
    return c ? (uint8_t)(1u << (c - 1u)) : 0;
}

static uint8_t priority(const rl_gtia_state *s, unsigned p, uint8_t pf, uint8_t *hires_player)
{
    unsigned pr = s->prior;
    bool pri0 = pr & 1u, pri1 = pr & 2u, pri2 = pr & 4u, pri3 = pr & 8u, multi = pr & 0x20u;
    bool p0 = p & 1u, p1 = p & 2u, p2 = p & 4u, p3 = p & 8u;
    bool pf0 = pf & 1u, pf1 = pf & 2u, pf2 = pf & 4u, pf3 = pf & 8u;
    bool p01 = p0 || p1, p23 = p2 || p3, pf01 = pf0 || pf1, pf23 = pf2 || pf3;
    bool pri01 = pri0 || pri1, pri12 = pri1 || pri2, pri23 = pri2 || pri3, pri03 = pri0 || pri3;
    bool sp0 = p0 && !(pf01 && pri23) && !(pri2 && pf23);
    bool sp1 = p1 && !(pf01 && pri23) && !(pri2 && pf23) && (!p0 || multi);
    bool sp2 = p2 && !p01 && !(pf23 && pri12) && !(pf01 && !pri0);
    bool sp3 = p3 && !p01 && !(pf23 && pri12) && !(pf01 && !pri0) && (!p2 || multi);
    bool sf3 = pf3 && !(p23 && pri03) && !(p01 && !pri2);
    bool sf0 = pf0 && !(p23 && pri0) && !(p01 && pri01) && !sf3;
    bool sf1 = pf1 && !(p23 && pri0) && !(p01 && pri01) && !sf3;
    bool sf2 = pf2 && !(p23 && pri03) && !(p01 && !pri2) && !sf3;
    bool sb = !p01 && !p23 && !pf01 && !pf23;
    uint8_t c = 0;
    if (sp0)
        c |= s->colpm[0];
    if (sp1)
        c |= s->colpm[1];
    if (sp2)
        c |= s->colpm[2];
    if (sp3)
        c |= s->colpm[3];
    if (sf0)
        c |= s->colpf[0];
    if (sf1)
        c |= s->colpf[1];
    if (sf2)
        c |= s->colpf[2];
    if (sf3)
        c |= s->colpf[3];
    if (sb)
        c |= s->colbk;
    *hires_player = (uint8_t)(sp0 || sp1 || sp2 || sp3);
    return c;
}

static void collide(rl_gtia_state *s, unsigned p, unsigned m, uint8_t pf)
{
    for (unsigned i = 0; i < 4; i++) {
        if (m & (1u << i)) {
            s->mpf[i] |= pf;
            s->mpl[i] |= (uint8_t)p;
        }
        if (p & (1u << i)) {
            s->ppf[i] |= pf;
            s->ppl[i] |= (uint8_t)(p & ~(1u << i));
        }
    }
}

static uint8_t gtia_mode_color(const rl_gtia_state *s, uint8_t nibble)
{
    switch (s->prior >> 6) {
    case 1:
        return (uint8_t)((s->colbk & 0xF0u) | nibble);
    case 2:
        if (nibble < 4)
            return s->colpm[nibble];
        if (nibble < 8)
            return s->colpf[nibble - 4];
        return s->colbk;
    default:
        return (uint8_t)((nibble << 4) | (s->colbk & 0x0Fu));
    }
}

void rl_gtia_render(rl_gtia *g, uint32_t line, uint32_t x)
{
    rl_gtia_state *s = &g->s;
    if (line >= RL_GTIA_MAX_LINES)
        return;
    const uint8_t *codes = g->antic ? g->antic->codes : NULL;
    uint8_t *row = g->frame[line];
    uint8_t c0 = codes ? codes[2 * x] : 0, c1 = codes ? codes[2 * x + 1] : 0;
    bool gmode = s->kind == RL_GTIA_KIND_GTIA && (s->prior & 0xC0u) && (c0 & CODE_HIRES);
    uint8_t nibble = (uint8_t)((((c0 >> 4) & 3u) << 2) | ((c1 >> 4) & 3u));
    for (uint32_t h = 0; h < 2; h++) {
        uint32_t cc = 2 * x + h;
        uint8_t code = h ? c1 : c0;
        if ((code & CODE_BLANK) || cc < VISIBLE_FROM || cc >= VISIBLE_TO) {
            row[2 * cc] = row[2 * cc + 1] = 0;
            continue;
        }
        unsigned m;
        unsigned p = players_at(s, cc, &m);
        uint8_t pf = gmode ? 0 : pf_bits(code);
        if (gmode && (s->prior >> 6) == 2 && nibble >= 4 && nibble < 8)
            pf = (uint8_t)(1u << (nibble - 4));
        collide(s, p, m, (code & CODE_HIRES) && !gmode && !(code & 0x30u) ? 0 : pf);
        unsigned pp = p;
        uint8_t pfp = pf;
        if (s->prior & 0x10u) {
            if (m)
                pfp |= 8u;
        } else {
            pp |= m;
        }
        uint8_t hp;
        uint8_t color;
        if (gmode && (s->prior >> 6) != 2) {
            color = pp ? priority(s, pp, 0, &hp) : gtia_mode_color(s, nibble);
            row[2 * cc] = row[2 * cc + 1] = color;
            continue;
        }
        if (gmode) {
            color = pp || pfp ? priority(s, pp, pfp, &hp) : gtia_mode_color(s, nibble);
            row[2 * cc] = row[2 * cc + 1] = color;
            continue;
        }
        color = priority(s, pp, pfp, &hp);
        if (code & CODE_HIRES) {
            for (uint32_t half = 0; half < 2; half++) {
                bool on = (code >> (5u - half)) & 1u;
                uint8_t c = color;
                if (on)
                    c = (uint8_t)((color & 0xF0u) | (s->colpf[1] & 0x0Eu));
                row[2 * cc + half] = c;
            }
        } else {
            row[2 * cc] = row[2 * cc + 1] = color;
        }
    }
    if (x == RL_ANTIC_LINE - 1 && line + 1 == lines_of(s->region)) {
        memcpy(g->done, g->frame, sizeof g->done);
        g->frame_lines = lines_of(s->region);
        s->frames++;
    }
    s->line = line;
}

void rl_gtia_pm_dma(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t data)
{
    (void)cycle;
    rl_gtia_state *s = &g->s;
    if (addr == RL_GTIA_GRAFM) {
        if (s->gractl & 1u)
            s->missile[0].graf = data;
    } else if (addr >= RL_GTIA_GRAFP0 && addr <= RL_GTIA_GRAFP3) {
        if (s->gractl & 2u)
            s->player[addr - RL_GTIA_GRAFP0].graf = data;
    }
}

void rl_gtia_write(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t data)
{
    rl_gtia_catch_up(g, cycle);
    rl_gtia_state *s = &g->s;
    addr &= 0x1Fu;
    if (addr <= RL_GTIA_HPOSP3) {
        s->player[addr].hpos = data;
        return;
    }
    if (addr <= RL_GTIA_HPOSM3) {
        s->missile[addr - RL_GTIA_HPOSM0].hpos = data;
        return;
    }
    if (addr <= RL_GTIA_SIZEP3) {
        s->player[addr - RL_GTIA_SIZEP0].size = data;
        return;
    }
    if (addr >= RL_GTIA_GRAFP0 && addr <= RL_GTIA_GRAFP3) {
        s->player[addr - RL_GTIA_GRAFP0].graf = data;
        return;
    }
    if (addr >= RL_GTIA_COLPM0 && addr <= RL_GTIA_COLPM3) {
        s->colpm[addr - RL_GTIA_COLPM0] = data & 0xFEu;
        return;
    }
    if (addr >= RL_GTIA_COLPF0 && addr <= RL_GTIA_COLPF3) {
        s->colpf[addr - RL_GTIA_COLPF0] = data & 0xFEu;
        return;
    }
    switch (addr) {
    case RL_GTIA_SIZEM:
        s->missile[0].size = data;
        break;
    case RL_GTIA_GRAFM:
        s->missile[0].graf = data;
        break;
    case RL_GTIA_COLBK:
        s->colbk = data & 0xFEu;
        break;
    case RL_GTIA_PRIOR:
        s->prior = s->kind == RL_GTIA_KIND_CTIA ? (uint8_t)(data & 0x3Fu) : data;
        break;
    case RL_GTIA_VDELAY:
        s->vdelay = data;
        break;
    case RL_GTIA_GRACTL:
        s->gractl = data;
        if (!(data & 4u))
            for (unsigned i = 0; i < 4; i++)
                s->trig_latch[i] = false;
        break;
    case RL_GTIA_HITCLR:
        memset(s->mpf, 0, sizeof s->mpf);
        memset(s->ppf, 0, sizeof s->ppf);
        memset(s->mpl, 0, sizeof s->mpl);
        memset(s->ppl, 0, sizeof s->ppl);
        break;
    case RL_GTIA_CONSOL:
        s->consol_out = data & 0x0Fu;
        break;
    default:
        break;
    }
}

uint8_t rl_gtia_read(rl_gtia *g, uint64_t cycle, uint8_t addr, uint8_t bus)
{
    rl_gtia_catch_up(g, cycle);
    const rl_gtia_state *s = &g->s;
    addr &= 0x1Fu;
    if (addr <= RL_GTIA_M3PF)
        return (uint8_t)((bus & 0xF0u) | s->mpf[addr]);
    if (addr <= RL_GTIA_P3PF)
        return (uint8_t)((bus & 0xF0u) | s->ppf[addr - RL_GTIA_P0PF]);
    if (addr <= RL_GTIA_M3PL)
        return (uint8_t)((bus & 0xF0u) | s->mpl[addr - RL_GTIA_M0PL]);
    if (addr <= RL_GTIA_P3PL)
        return (uint8_t)((bus & 0xF0u) | s->ppl[addr - RL_GTIA_P0PL]);
    if (addr <= RL_GTIA_TRIG3) {
        unsigned i = addr - RL_GTIA_TRIG0;
        bool low = s->trig_pin[i] || ((s->gractl & 4u) && s->trig_latch[i]);
        return (uint8_t)((bus & 0xFEu) | (low ? 0u : 1u));
    }
    if (addr == RL_GTIA_PAL)
        return (uint8_t)((bus & 0xF0u) | (s->region == RL_ATARI_PAL ? 0x01u : 0x0Fu));
    if (addr == RL_GTIA_CONSOL_R)
        return (uint8_t)((bus & 0xF0u) | 0x08u | (~(s->consol_keys | s->consol_out) & 0x07u));
    return bus;
}

void rl_gtia_set_trigger(rl_gtia *g, uint64_t cycle, unsigned index, bool pressed)
{
    rl_gtia_catch_up(g, cycle);
    if (index >= 4)
        return;
    g->s.trig_pin[index] = pressed;
    if (pressed)
        g->s.trig_latch[index] = true;
}

void rl_gtia_set_consol(rl_gtia *g, uint64_t cycle, uint8_t keys)
{
    rl_gtia_catch_up(g, cycle);
    g->s.consol_keys = keys & 7u;
}

uint8_t rl_gtia_consol_out(const rl_gtia *g) { return g->s.consol_out; }

static uint8_t clamp8(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

uint32_t rl_gtia_rgb(rl_atari_region region, uint8_t code)
{
    (void)region;
    unsigned hue = code >> 4, lum = (code >> 1) & 7u;
    int32_t y = (int32_t)(lum * 255u / 7u);
    int32_t i = 0, q = 0;
    if (hue) {
        i = HUE_IQ[hue - 1][0] * 60 / 1000;
        q = HUE_IQ[hue - 1][1] * 60 / 1000;
    }
    int32_t r = y + (956 * i + 621 * q) / 1000;
    int32_t gr = y - (272 * i + 647 * q) / 1000;
    int32_t b = y - (1106 * i - 1703 * q) / 1000;
    return ((uint32_t)clamp8(r) << 16) | ((uint32_t)clamp8(gr) << 8) | clamp8(b);
}
