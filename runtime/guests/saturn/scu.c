/**
 * @file scu.c
 * @brief The SCU: interrupt status and mask with the fixed levels and vectors
 * of its 30 sources, delivered to the master SH-2's IRL inputs with the
 * vector answered in the SH7604's external vector mode; timer 0 (H-blank-in
 * count against T0C, cleared at V-blank-out) and timer 1 (T1S dots after
 * H-blank-in, every line or only timer 0's line), both gated by TENB; the
 * three DMA levels with their start factors in direct and indirect mode; the
 * DSP's program and data RAM ports, stored only (the DSP is lifted in a later
 * stage); the A-bus, SDRAM select and version registers.
 *
 * Fresh C from the SCU User's Manual ST-097-R5 (chapter 1 register map,
 * chapter 2 DMA and interrupt control, chapter 3 register details). A source
 * stays in IST until software writes 0 to it or the master acknowledges it;
 * the acknowledge drops the source presented (the request the SCU withdraws
 * once the CPU takes it). DMA moves its data at the tick it starts and
 * raises its end interrupt then: bus arbitration and transfer time are not
 * modelled yet.
 */
#include "saturn_int.h"

static const uint8_t level_of[32] = {
    0xF, 0xE, 0xD, 0xC, 0xB, 0xA, 0x9, 0x8, 0x8, 0x6, 0x6, 0x5, 0x3, 0x2, 0x0, 0x0,
    0x7, 0x7, 0x7, 0x7, 0x4, 0x4, 0x4, 0x4, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1,
};

void sat_scu_reset(rl_saturn *m)
{
    sat_scu *u = &m->scu;
    sat_event ev = u->t1_ev;
    *u = (sat_scu){0};
    u->t1_ev = ev;
    u->ims = 0xBFFFu;
    for (unsigned l = 0; l < 3; l++)
        u->dma[l] = (scu_dma){.ad = 0x101u, .md = 7u};
}

/** @brief Sources pending and not masked; A-bus sources (16-31) share IMS bit 15. */
static uint32_t live(const sat_scu *u)
{
    uint32_t mask = (u->ims & 0x3FFFu) | (u->ims & 0x8000u ? 0xFFFF0000u : 0);
    return u->ist & ~mask & 0xFFFF3FFFu;
}

int sat_scu_top(const rl_saturn *m)
{
    uint32_t p = live(&m->scu);
    int best = -1;
    for (int b = 0; b < 32; b++)
        if (p & 1u << b && (best < 0 || level_of[b] > level_of[best]))
            best = b;
    return best;
}

static void update(rl_saturn *m, uint64_t now)
{
    int top = sat_scu_top(m);
    uint32_t lv = top < 0 ? 0 : level_of[top];
    if (m->sched)
        rl_sh7604_irl(&m->sh[RL_SATURN_MASTER], lv, now);
}

uint32_t sat_scu_vector(rl_saturn *m, uint32_t level)
{
    int top = sat_scu_top(m);
    if (top < 0 || level_of[top] != level)
        return 64u + level / 2u;
    m->scu.ist &= ~(1u << top);
    update(m, sat_now(m, RL_SATURN_MASTER));
    return 0x40u + (uint32_t)top;
}

void sat_scu_ack(rl_saturn *m, uint64_t now) { update(m, now); }

static uint32_t write_add(uint32_t ad) { return (ad & 7u) ? 1u << (ad & 7u) : 0; }

static bool b_bus(uint32_t p) { return p >= 0x05A00000u && p <= 0x05FDFFFFu; }

/** @brief One direct transfer of count bytes from *r to *w with the level's add values. */
static void move(rl_saturn *m, uint32_t *r, uint32_t *w, uint32_t count, uint32_t ad, uint64_t now)
{
    uint32_t radd = ad & 0x100u ? 4u : 0, wadd = write_add(ad);
    uint32_t rp = *r & 0x07FFFFFFu, wp = *w & 0x07FFFFFFu;
    while (count) {
        uint32_t n = count < 4u ? count : 4u;
        uint32_t v = n == 4u ? sat_bus_read(m, rp, 4, now) : sat_bus_read(m, rp, 1, now) << 24;
        if (n == 4u && b_bus(wp)) {
            sat_bus_write(m, wp, 2, v >> 16, now);
            wp += wadd;
            sat_bus_write(m, wp, 2, v & 0xFFFFu, now);
            wp += wadd;
        } else if (n == 4u) {
            sat_bus_write(m, wp, 4, v, now);
            wp += wadd;
        } else {
            sat_bus_write(m, wp, 1, v >> 24, now);
            wp += 1u;
            rp += 1u;
            count -= 1u;
            continue;
        }
        rp += radd;
        count -= n;
    }
    *r = rp;
    *w = wp;
}

static void run_dma(rl_saturn *m, unsigned l, uint64_t now)
{
    scu_dma *d = &m->scu.dma[l];
    uint32_t max = l == 0 ? 0x100000u : 0x1000u;
    if (d->md & 0x01000000u) {
        uint32_t tab = d->w & 0x07FFFFFCu;
        for (unsigned guard = 0; guard < 4096u; guard++) {
            uint32_t cnt = sat_bus_read(m, tab, 4, now) & (max - 1u);
            uint32_t dst = sat_bus_read(m, tab + 4u, 4, now);
            uint32_t src = sat_bus_read(m, tab + 8u, 4, now);
            bool last = src & 0x80000000u;
            move(m, &src, &dst, cnt ? cnt : max, d->ad, now);
            tab += 12u;
            if (last)
                break;
        }
        if (d->md & 0x100u)
            d->w = tab;
    } else {
        uint32_t r = d->r, w = d->w;
        uint32_t c = d->c & (max - 1u);
        move(m, &r, &w, c ? c : max, d->ad, now);
        if (d->md & 0x10000u)
            d->r = r;
        if (d->md & 0x100u)
            d->w = w;
    }
    sat_scu_raise(m, l == 0 ? SCU_DMA0 : l == 1 ? SCU_DMA1 : SCU_DMA2, now);
}

static int factor_of(unsigned bit)
{
    switch (bit) {
    case SCU_VBLANK_IN:
        return SCU_FT_VBLANK_IN;
    case SCU_VBLANK_OUT:
        return SCU_FT_VBLANK_OUT;
    case SCU_HBLANK_IN:
        return SCU_FT_HBLANK_IN;
    case SCU_TIMER0:
        return SCU_FT_TIMER0;
    case SCU_TIMER1:
        return SCU_FT_TIMER1;
    case SCU_SOUND:
        return SCU_FT_SOUND;
    case SCU_SPRITE_END:
        return SCU_FT_SPRITE;
    default:
        return -1;
    }
}

void sat_scu_raise(rl_saturn *m, unsigned bit, uint64_t now)
{
    m->scu.ist |= 1u << bit;
    update(m, now);
    int ft = factor_of(bit);
    if (ft < 0)
        return;
    for (unsigned l = 0; l < 3; l++)
        if (m->scu.dma[l].en & 0x100u && (m->scu.dma[l].md & 7u) == (uint32_t)ft)
            run_dma(m, l, now);
}

static bool timers_on(const sat_scu *u) { return u->t1md & 1u; }

static void t1_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_saturn *m = ((sat_event *)e->opaque)->m;
    if (timers_on(&m->scu))
        sat_scu_raise(m, SCU_TIMER1, when);
}

void sat_scu_hblank(rl_saturn *m, uint64_t now)
{
    sat_scu *u = &m->scu;
    if (!timers_on(u))
        return;
    u->t0_line = u->t0 == (u->t0c & 0x3FFu);
    if (u->t0_line)
        sat_scu_raise(m, SCU_TIMER0, now);
    u->t0++;
    if (!(u->t1md & 0x100u) || u->t0_line)
        rl_sched_post(m->sched, &u->t1_ev.ev, now + (uint64_t)(u->t1s & 0x1FFu) * RL_SATURN_CLOCKS_PER_DOT);
}

void sat_scu_vblank_out(rl_saturn *m, uint64_t now)
{
    (void)now;
    m->scu.t0 = 0;
}

static uint32_t reg_read(rl_saturn *m, uint32_t off)
{
    sat_scu *u = &m->scu;
    if (off < 0x60u) {
        scu_dma *d = &u->dma[off >> 5];
        switch (off & 0x1Fu) {
        case 0x00:
            return d->r;
        case 0x04:
            return d->w;
        case 0x08:
            return d->c;
        default:
            return 0;
        }
    }
    switch (off) {
    case 0x7C:
        return 0;
    case 0x80:
        return u->ppaf & 0xFFu;
    case 0x8C: {
        uint32_t v = u->data[(u->pda >> 6) & 3u][u->pda & 63u];
        u->pda = (u->pda & ~0xFFu) | ((u->pda + 1u) & 0xFFu);
        return v;
    }
    case 0xA0:
        return u->ims;
    case 0xA4:
        return u->ist;
    case 0xA8:
        return u->aiack;
    case 0xB0:
        return u->asr0;
    case 0xB4:
        return u->asr1;
    case 0xB8:
        return u->aref;
    case 0xC4:
        return u->rsel;
    case 0xC8:
        return 4;
    default:
        return 0;
    }
}

static void reg_write(rl_saturn *m, uint32_t off, uint32_t v, uint64_t now)
{
    sat_scu *u = &m->scu;
    if (off < 0x60u) {
        unsigned l = off >> 5;
        scu_dma *d = &u->dma[l];
        switch (off & 0x1Fu) {
        case 0x00:
            d->r = v & 0x07FFFFFFu;
            break;
        case 0x04:
            d->w = v & 0x07FFFFFFu;
            break;
        case 0x08:
            d->c = v & (l == 0 ? 0xFFFFFu : 0xFFFu);
            break;
        case 0x0C:
            d->ad = v & 0x107u;
            break;
        case 0x10:
            d->en = v & 0x101u;
            if ((d->en & 0x101u) == 0x101u && (d->md & 7u) == SCU_FT_GO)
                run_dma(m, l, now);
            d->en &= ~1u;
            break;
        case 0x14:
            d->md = v & 0x01010107u;
            break;
        default:
            break;
        }
        return;
    }
    switch (off) {
    case 0x80:
        u->ppaf = v;
        break;
    case 0x84:
        u->prog[u->ppaf & 0xFFu] = v;
        u->ppaf = (u->ppaf & ~0xFFu) | ((u->ppaf + 1u) & 0xFFu);
        break;
    case 0x88:
        u->pda = v & 0xFFu;
        break;
    case 0x8C:
        u->data[(u->pda >> 6) & 3u][u->pda & 63u] = v;
        u->pda = (u->pda + 1u) & 0xFFu;
        break;
    case 0x90:
        u->t0c = v & 0x3FFu;
        break;
    case 0x94:
        u->t1s = v & 0x1FFu;
        break;
    case 0x98:
        u->t1md = v & 0x101u;
        break;
    case 0xA0:
        u->ims = v & 0xBFFFu;
        update(m, now);
        break;
    case 0xA4:
        u->ist &= v;
        update(m, now);
        break;
    case 0xA8:
        u->aiack = v & 1u;
        break;
    case 0xB0:
        u->asr0 = v;
        break;
    case 0xB4:
        u->asr1 = v;
        break;
    case 0xB8:
        u->aref = v & 0x1Fu;
        break;
    case 0xC4:
        u->rsel = v & 1u;
        break;
    default:
        break;
    }
}

uint32_t sat_scu_read(rl_saturn *m, uint32_t off, uint32_t size, uint64_t now)
{
    (void)now;
    uint32_t v = reg_read(m, off & 0xFCu);
    uint32_t shift = 8u * (4u - size - (off & 3u));
    return size == 4 ? v : (v >> shift) & ((1u << (8u * size)) - 1u);
}

void sat_scu_write(rl_saturn *m, uint32_t off, uint32_t size, uint32_t v, uint64_t now)
{
    if (size == 1) {
        m->width_drops++;
        return;
    }
    if (size == 2) {
        uint32_t base = off & 0xFCu, shift = off & 2u ? 0 : 16u;
        uint32_t old = base == 0xA4u ? 0xFFFFFFFFu : reg_read(m, base);
        if (base == 0x8Cu || base == 0x84u)
            old = 0;
        v = (old & ~(0xFFFFu << shift)) | (v & 0xFFFFu) << shift;
        off = base;
    }
    reg_write(m, off & 0xFCu, v, now);
}

int sat_scu_attach(rl_saturn *m)
{
    m->scu.t1_ev = (sat_event){.ev = {.fire = t1_fire}, .m = m};
    m->scu.t1_ev.ev.opaque = &m->scu.t1_ev;
    return 0;
}
