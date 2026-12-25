/**
 * @file antic.c
 * @brief ANTIC stepped one machine cycle at a time. Each line's DMA plan is
 * made at cycles 0 and 1 from the registers then; the fetches happen at
 * their own cycles.
 */
#include "antic.h"

#include <string.h>

#include "gtia.h"

enum action {
    A_NONE, A_MISSILE, A_DL, A_PLAYER, A_LMS_LO, A_LMS_HI, A_NAME, A_CHAR, A_MAP
};

#define FIRST_LINE 8u
#define VBI_LINE 248u
#define VIRTUAL_FROM 106u
#define REFRESH_FIRST 25u
#define REFRESH_COUNT 9u
#define CODE_HIRES 0x08u
#define CODE_BLANK 0x80u
#define WIN_RIGHT_LIMIT 222u

static const uint8_t HEIGHT[16] = {1, 1, 8, 10, 8, 16, 8, 16, 8, 4, 4, 2, 1, 2, 1, 1};

static uint32_t lines_of(rl_atari_region r) { return r == RL_ATARI_PAL ? RL_ANTIC_LINES_PAL : RL_ANTIC_LINES_NTSC; }

static void beam_of(const rl_antic *a, uint64_t cycle, uint32_t *line, uint32_t *x)
{
    uint64_t l = cycle / RL_ANTIC_LINE;
    *x = (uint32_t)(cycle % RL_ANTIC_LINE);
    *line = (uint32_t)(l % lines_of(a->s.region));
}

static void halt(rl_antic_line *p, uint32_t x) { p->halted[x >> 6] |= 1ull << (x & 63u); }

static bool is_halted(const rl_antic_line *p, uint32_t x) { return (p->halted[x >> 6] >> (x & 63u)) & 1u; }

static uint8_t rd(rl_antic *a, uint16_t addr, uint64_t cycle) { return a->bus.read ? a->bus.read(a->bus.user, addr, cycle) : 0xFF; }

static uint16_t scan_addr(uint16_t memscan, unsigned i)
{
    return (uint16_t)((memscan & 0xF000u) | ((memscan + i) & 0x0FFFu));
}

static unsigned rate_of(uint8_t mode)
{
    if (mode >= 2 && mode <= 5)
        return 2;
    if (mode == 6 || mode == 7 || (mode >= 0xA && mode <= 0xC))
        return 4;
    if (mode == 8 || mode == 9)
        return 8;
    return 2;
}

static unsigned ccpb_of(uint8_t mode)
{
    switch (mode) {
    case 8: case 9:
        return 16;
    case 6: case 7: case 0xA: case 0xB: case 0xC:
        return 8;
    default:
        return 4;
    }
}

static bool char_mode(uint8_t mode) { return mode >= 2 && mode <= 7; }

static uint8_t char_row(uint8_t mode, uint8_t row, uint8_t name, uint8_t chactl, bool *blank)
{
    *blank = false;
    uint8_t r = row & 15u;
    switch (mode) {
    case 2: case 3: {
        bool desc = mode == 3 && (name & 0x60u) == 0x60u;
        if (r >= 10)
            r = (uint8_t)(r - 8);
        if (desc) {
            if (r < 2)
                *blank = true;
            else if (r >= 8)
                r = (uint8_t)(r - 8);
        } else if (r >= 8) {
            *blank = true;
        }
        break;
    }
    case 4: case 6:
        r &= 7u;
        break;
    default:
        r = (uint8_t)(r >> 1);
        break;
    }
    if (chactl & 4u)
        r = (uint8_t)(7u - r);
    return r;
}

static uint16_t char_addr(const rl_antic *a, uint8_t name, uint8_t row, bool *blank)
{
    uint8_t mode = a->s.cur.mode;
    uint8_t r = char_row(mode, row, name, a->s.chactl, blank);
    if (mode >= 6)
        return (uint16_t)(((a->s.chbase & 0xFEu) << 8) | ((name & 0x3Fu) << 3) | r);
    return (uint16_t)(((a->s.chbase & 0xFCu) << 8) | ((name & 0x7Fu) << 3) | r);
}

static void plan_refresh(rl_antic_line *p)
{
    unsigned slot = 0, pending = 0;
    for (uint32_t x = REFRESH_FIRST; x < RL_ANTIC_LINE; x++) {
        bool is_slot = slot < REFRESH_COUNT && x == REFRESH_FIRST + 4u * slot;
        bool busy = is_halted(p, x);
        if (is_slot) {
            slot++;
            if (busy) {
                pending = 1;
                continue;
            }
            halt(p, x);
            continue;
        }
        if (!busy && pending) {
            halt(p, x);
            pending = 0;
        }
    }
}

static void plan_playfield(rl_antic *a)
{
    rl_antic_state *s = &a->s;
    rl_antic_line *p = &s->cur;
    uint8_t mode = p->mode;
    unsigned w = s->dmactl & 3u;
    p->win_start = p->win_end = 0;
    if (mode < 2 || w == 0)
        return;
    bool hs = (s->ir & 0x10u) != 0;
    unsigned fw = hs && w < 3 ? w + 1 : w;
    static const uint8_t LEFT[4] = {0, 64, 48, 32};
    static const uint8_t WIDTH[4] = {0, 128, 160, 192};
    unsigned shift = hs ? s->hscrol & 15u : 0;
    p->win_start = LEFT[w];
    p->win_end = (uint8_t)(LEFT[w] + WIDTH[w] > WIN_RIGHT_LIMIT ? WIN_RIGHT_LIMIT : LEFT[w] + WIDTH[w]);
    p->pf_start = (uint8_t)(LEFT[fw] + shift);
    p->pf_bytes_cc = (uint8_t)ccpb_of(mode);
    unsigned r = rate_of(mode);
    unsigned nb = (64u + 16u * (fw - 1)) / r;
    unsigned delay = shift >> 1;
    bool chars = char_mode(mode);
    unsigned start = (chars ? 26u - 8u * (fw - 1) : 28u - 8u * (fw - 1)) + delay;
    for (unsigned i = 0; i < nb; i++) {
        uint32_t x = start + r * i;
        if (x >= RL_ANTIC_LINE)
            break;
        if (p->first) {
            p->action[x] = (uint8_t)(chars ? A_NAME : A_MAP);
            p->index[x] = (uint8_t)i;
            if (x < VIRTUAL_FROM)
                halt(p, x);
        }
        if (chars && x + 3 < RL_ANTIC_LINE) {
            p->action[x + 3] = A_CHAR;
            p->index[x + 3] = (uint8_t)i;
            if (x + 3 < VIRTUAL_FROM)
                halt(p, x + 3);
        }
    }
    a->s.memscan_advance = p->first && (mode >= 2) ? (uint8_t)nb : 0;
}

static void start_line(rl_antic *a, uint32_t line)
{
    rl_antic_state *s = &a->s;
    rl_antic_line *p = &s->cur;
    memset(p, 0, sizeof *p);
    s->memscan_advance = 0;
    if (line < FIRST_LINE || line >= VBI_LINE) {
        p->mode = 0;
        return;
    }
    if (s->dmactl & 0x0Cu) {
        p->action[0] = A_MISSILE;
        halt(p, 0);
    }
    if (s->dmactl & 0x08u) {
        for (uint32_t i = 0; i < 4; i++) {
            p->action[2 + i] = A_PLAYER;
            p->index[2 + i] = (uint8_t)i;
            halt(p, 2 + i);
        }
    }
    if (s->need_new && !s->wait_vbl && (s->dmactl & 0x20u)) {
        p->action[1] = A_DL;
        halt(p, 1);
    }
}

static void new_mode_line(rl_antic *a, bool fetched)
{
    rl_antic_state *s = &a->s;
    rl_antic_line *p = &s->cur;
    uint8_t mode = s->ir & 0x0Fu;
    bool vs = mode >= 2 && (s->ir & 0x20u);
    uint8_t h = mode == 0 ? (uint8_t)(((s->ir >> 4) & 7u) + 1u) : HEIGHT[mode];
    if (s->wait_vbl) {
        h = 1;
        vs = false;
    }
    s->row = vs && !s->vs_prev ? (uint8_t)(s->vscrol & 15u) : 0;
    s->end_row = !vs && s->vs_prev ? (uint8_t)(s->vscrol & 15u) : (uint8_t)((h - 1u) & 15u);
    s->vs_prev = vs;
    p->first = true;
    if (fetched && (mode == 1 || (mode >= 2 && (s->ir & 0x40u)))) {
        p->action[6] = A_LMS_LO;
        p->action[7] = A_LMS_HI;
        halt(p, 6);
        halt(p, 7);
    }
}

static void plan_rest(rl_antic *a, uint32_t line)
{
    rl_antic_state *s = &a->s;
    rl_antic_line *p = &s->cur;
    if (line < FIRST_LINE || line >= VBI_LINE) {
        plan_refresh(p);
        return;
    }
    if (s->need_new) {
        new_mode_line(a, p->action[1] == A_DL);
        s->need_new = false;
    } else {
        s->row = (uint8_t)((s->row + 1u) & 15u);
    }
    uint8_t mode = s->ir & 0x0Fu;
    p->mode = s->wait_vbl ? 1 : mode;
    p->row = s->row;
    bool last = s->row == s->end_row || s->wait_vbl;
    if (last && (s->ir & 0x80u))
        p->nmi |= RL_ANTIC_NMI_DLI;
    plan_playfield(a);
    plan_refresh(p);
}

static void do_action(rl_antic *a, uint32_t line, uint32_t x, uint64_t cycle)
{
    rl_antic_state *s = &a->s;
    rl_antic_line *p = &s->cur;
    switch (p->action[x]) {
    case A_MISSILE: {
        bool one = (s->dmactl & 0x10u) != 0;
        uint16_t base = one ? (uint16_t)(((s->pmbase & 0xF8u) << 8) + 0x300u + line)
                            : (uint16_t)(((s->pmbase & 0xFCu) << 8) + 0x180u + (line >> 1));
        uint8_t v = rd(a, base, cycle);
        if (a->gtia)
            rl_gtia_pm_dma(a->gtia, cycle, RL_GTIA_GRAFM, v);
        break;
    }
    case A_PLAYER: {
        unsigned n = p->index[x];
        bool one = (s->dmactl & 0x10u) != 0;
        uint16_t base = one ? (uint16_t)(((s->pmbase & 0xF8u) << 8) + 0x400u + 0x100u * n + line)
                            : (uint16_t)(((s->pmbase & 0xFCu) << 8) + 0x200u + 0x80u * n + (line >> 1));
        uint8_t v = rd(a, base, cycle);
        if (a->gtia)
            rl_gtia_pm_dma(a->gtia, cycle, (uint8_t)(RL_GTIA_GRAFP0 + n), v);
        break;
    }
    case A_DL:
        s->ir = rd(a, s->dlist, cycle);
        s->dlist = (uint16_t)((s->dlist & 0xFC00u) | ((s->dlist + 1u) & 0x03FFu));
        break;
    case A_LMS_LO:
        s->lms_lo = rd(a, s->dlist, cycle);
        s->dlist = (uint16_t)((s->dlist & 0xFC00u) | ((s->dlist + 1u) & 0x03FFu));
        break;
    case A_LMS_HI: {
        uint8_t hi = rd(a, s->dlist, cycle);
        s->dlist = (uint16_t)((s->dlist & 0xFC00u) | ((s->dlist + 1u) & 0x03FFu));
        uint16_t addr = (uint16_t)(s->lms_lo | (hi << 8));
        if ((s->ir & 0x0Fu) == 1) {
            s->dlist = addr;
            if (s->ir & 0x40u)
                s->wait_vbl = true;
        } else {
            s->memscan = addr;
        }
        break;
    }
    case A_NAME: case A_MAP: {
        unsigned i = p->index[x];
        s->line_data[i] = rd(a, scan_addr(s->memscan, i), cycle);
        break;
    }
    case A_CHAR: {
        unsigned i = p->index[x];
        bool blank;
        uint16_t addr = char_addr(a, s->line_data[i], s->row, &blank);
        uint8_t v = rd(a, addr, cycle);
        s->char_data[i] = blank ? 0 : v;
        break;
    }
    default:
        break;
    }
}

static uint8_t bits2(uint8_t d, unsigned px)
{
    return (uint8_t)((d >> (6u - 2u * px)) & 3u);
}

static uint8_t pixel(const rl_antic *a, uint32_t cc)
{
    const rl_antic_state *s = &a->s;
    const rl_antic_line *p = &s->cur;
    if (p->mode < 2 || cc < p->win_start || cc >= p->win_end || cc < p->pf_start || (s->dmactl & 3u) == 0)
        return 0;
    unsigned off = cc - p->pf_start;
    unsigned i = off / p->pf_bytes_cc;
    unsigned k = off % p->pf_bytes_cc;
    if (i >= 48)
        return 0;
    uint8_t mode = p->mode;
    uint8_t name = s->line_data[i];
    switch (mode) {
    case 2: case 3: {
        uint8_t d = s->char_data[i];
        if (name & 0x80u) {
            if (s->chactl & 1u)
                d = 0;
            if (s->chactl & 2u)
                d = (uint8_t)~d;
        }
        return (uint8_t)(CODE_HIRES | (bits2(d, k) << 4));
    }
    case 0xF:
        return (uint8_t)(CODE_HIRES | (bits2(name, k) << 4));
    case 4: case 5: {
        uint8_t v = bits2(s->char_data[i], k >> 1);
        if (v == 3 && (name & 0x80u))
            return 4;
        return v;
    }
    case 6: case 7: {
        uint8_t d = s->char_data[i];
        return (d >> (7u - k)) & 1u ? (uint8_t)(1u + (name >> 6)) : 0;
    }
    case 8:
        return bits2(name, k >> 2);
    case 9:
        return (name >> (7u - (k >> 1))) & 1u;
    case 0xA:
        return bits2(name, k >> 1);
    case 0xB: case 0xC:
        return (name >> (7u - k)) & 1u;
    default:
        return bits2(name, k);
    }
}

static void step(rl_antic *a)
{
    rl_antic_state *s = &a->s;
    uint64_t cycle = s->cycle;
    uint32_t line, x;
    beam_of(a, cycle, &line, &x);
    if (x == 0)
        start_line(a, line);
    do_action(a, line, x, cycle);
    if (x == 1)
        plan_rest(a, line);
    if (x == 7) {
        if (line == VBI_LINE) {
            s->nmist = (uint8_t)((s->nmist & ~RL_ANTIC_NMI_DLI) | RL_ANTIC_NMI_VBI);
            if (s->rnmi_pending)
                s->nmist |= RL_ANTIC_NMI_RESET;
            s->wait_vbl = false;
            s->need_new = true;
            s->ir &= (uint8_t)~0x40u;
        } else if (s->cur.nmi & RL_ANTIC_NMI_DLI) {
            s->nmist = (uint8_t)((s->nmist & ~RL_ANTIC_NMI_VBI) | RL_ANTIC_NMI_DLI);
        }
    }
    if (x == 8) {
        bool fire = false;
        if (line == VBI_LINE) {
            fire = (s->nmien & RL_ANTIC_NMI_VBI) || s->rnmi_pending;
            s->rnmi_pending = false;
        } else if (s->cur.nmi & RL_ANTIC_NMI_DLI) {
            fire = (s->nmien & RL_ANTIC_NMI_DLI) != 0;
        }
        if (fire && a->bus.nmi)
            a->bus.nmi(a->bus.user, cycle);
    }
    bool display = line >= FIRST_LINE && line < VBI_LINE;
    for (uint32_t h = 0; h < 2; h++)
        a->codes[2 * x + h] = display ? pixel(a, 2 * x + h) : CODE_BLANK;
    if (a->gtia)
        rl_gtia_render(a->gtia, line, x);
    if (x == RL_ANTIC_LINE - 1) {
        if (s->memscan_advance)
            s->memscan = scan_addr(s->memscan, s->memscan_advance);
        if (display && (s->row == s->end_row || s->wait_vbl))
            s->need_new = true;
        if (line == lines_of(s->region) - 1)
            s->frames++;
    }
    s->cycle = cycle + 1;
}

void rl_antic_reset(rl_antic *a, rl_atari_region region, const rl_antic_bus *bus, struct rl_gtia *gtia)
{
    memset(a, 0, sizeof *a);
    a->s.region = region;
    a->s.nmist = 0x1F;
    a->s.penv = 0xFF;
    a->s.need_new = true;
    if (bus)
        a->bus = *bus;
    a->gtia = gtia;
}

void rl_antic_catch_up(rl_antic *a, uint64_t until)
{
    while (a->s.cycle < until)
        step(a);
}

static rl_antic probe_of(const rl_antic *a)
{
    rl_antic p = *a;
    p.gtia = NULL;
    p.bus.nmi = NULL;
    return p;
}

static bool halted_at(rl_antic *p, uint64_t c)
{
    rl_antic_catch_up(p, c + 1);
    uint32_t line, x;
    beam_of(p, c, &line, &x);
    return is_halted(&p->s.cur, x);
}

uint64_t rl_antic_cpu_after(rl_antic *a, uint64_t cycle, uint32_t n)
{
    rl_antic_catch_up(a, cycle);
    rl_antic p = probe_of(a);
    uint64_t c = cycle;
    while (n) {
        if (!halted_at(&p, c))
            n--;
        c++;
    }
    return c;
}

uint64_t rl_antic_cpu_free(rl_antic *a, uint64_t cycle)
{
    rl_antic_catch_up(a, cycle);
    rl_antic p = probe_of(a);
    uint64_t c = cycle;
    while (halted_at(&p, c))
        c++;
    return c;
}

uint64_t rl_antic_cpu_count(rl_antic *a, uint64_t from, uint64_t to)
{
    rl_antic_catch_up(a, from);
    rl_antic p = probe_of(a);
    uint64_t n = 0;
    for (uint64_t c = from; c < to; c++)
        if (!halted_at(&p, c))
            n++;
    return n;
}

uint32_t rl_antic_write(rl_antic *a, uint64_t cycle, uint8_t addr, uint8_t data)
{
    rl_antic_catch_up(a, cycle);
    rl_antic_state *s = &a->s;
    switch (addr & 0x0Fu) {
    case RL_ANTIC_DMACTL:
        s->dmactl = data;
        break;
    case RL_ANTIC_CHACTL:
        s->chactl = data;
        break;
    case RL_ANTIC_DLISTL:
        s->dlist = (uint16_t)((s->dlist & 0xFF00u) | data);
        break;
    case RL_ANTIC_DLISTH:
        s->dlist = (uint16_t)((s->dlist & 0x00FFu) | (data << 8));
        break;
    case RL_ANTIC_HSCROL:
        s->hscrol = data;
        break;
    case RL_ANTIC_VSCROL:
        s->vscrol = data;
        break;
    case RL_ANTIC_PMBASE:
        s->pmbase = data;
        break;
    case RL_ANTIC_CHBASE:
        s->chbase = data;
        break;
    case RL_ANTIC_WSYNC: {
        uint32_t line, x;
        beam_of(a, cycle, &line, &x);
        uint64_t line_start = cycle - x;
        rl_antic p = probe_of(a);
        bool next_busy = halted_at(&p, cycle + 1);
        uint64_t target = line_start + (x <= RL_ANTIC_WSYNC_END - 2u ? 0 : RL_ANTIC_LINE) + RL_ANTIC_WSYNC_END -
                          (next_busy ? 0u : 1u);
        while (halted_at(&p, target))
            target++;
        return (uint32_t)(target - (cycle + 1));
    }
    case RL_ANTIC_NMIEN:
        s->nmien = data;
        break;
    case RL_ANTIC_NMIRES:
        s->nmist &= 0x1Fu;
        break;
    default:
        break;
    }
    return 0;
}

uint8_t rl_antic_read(rl_antic *a, uint64_t cycle, uint8_t addr, uint8_t bus)
{
    (void)bus;
    rl_antic_catch_up(a, cycle);
    const rl_antic_state *s = &a->s;
    switch (addr & 0x0Fu) {
    case RL_ANTIC_VCOUNT: {
        uint32_t line, x;
        beam_of(a, cycle, &line, &x);
        uint32_t n = lines_of(s->region);
        uint32_t l = x >= 111u ? line + 1u : line;
        if (l == n && x >= 112u)
            l = 0;
        return (uint8_t)(l >> 1);
    }
    case RL_ANTIC_PENH:
        return s->penh;
    case RL_ANTIC_PENV:
        return s->penv;
    case RL_ANTIC_NMIST:
        return (uint8_t)(s->nmist | 0x1Fu);
    default:
        return 0xFF;
    }
}

uint64_t rl_antic_next_nmi(rl_antic *a, uint64_t cycle)
{
    rl_antic_catch_up(a, cycle);
    const rl_antic_state *s = &a->s;
    uint32_t line, x;
    beam_of(a, cycle, &line, &x);
    uint32_t n = lines_of(s->region);
    uint64_t line_start = cycle - x;
    uint64_t vbi = UINT64_MAX;
    if ((s->nmien & RL_ANTIC_NMI_VBI) || s->rnmi_pending) {
        uint32_t ahead = line < VBI_LINE || (line == VBI_LINE && x <= 8) ? VBI_LINE - line : n - line + VBI_LINE;
        vbi = line_start + (uint64_t)ahead * RL_ANTIC_LINE + 8u;
    }
    if (!(s->nmien & RL_ANTIC_NMI_DLI))
        return vbi;
    uint64_t dli;
    if (line < FIRST_LINE)
        dli = line_start + (uint64_t)(FIRST_LINE - line) * RL_ANTIC_LINE + 8u;
    else if (line >= VBI_LINE)
        dli = line_start + (uint64_t)(n - line + FIRST_LINE) * RL_ANTIC_LINE + 8u;
    else if (x <= 8)
        dli = line_start + 8u;
    else
        dli = line + 1u < VBI_LINE ? line_start + RL_ANTIC_LINE + 8u : UINT64_MAX;
    return dli < vbi ? dli : vbi;
}

void rl_antic_reset_key(rl_antic *a, uint64_t cycle)
{
    rl_antic_catch_up(a, cycle);
    a->s.rnmi_pending = true;
}

void rl_antic_light_pen(rl_antic *a, uint64_t cycle)
{
    rl_antic_catch_up(a, cycle);
    uint32_t line, x;
    beam_of(a, cycle, &line, &x);
    a->s.penh = (uint8_t)(2u * x);
    a->s.penv = (uint8_t)(line >> 1);
}

void rl_antic_beam(const rl_antic *a, uint64_t cycle, uint32_t *line, uint32_t *x) { beam_of(a, cycle, line, x); }
