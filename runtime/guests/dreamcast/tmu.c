/**
 * @file tmu.c
 * @brief The SH-4 timer unit (dc.h): TOCR, TSTR and channels 0 to 2, each
 * a 32-bit down-counter on Pphi / 4, 16, 64, 256 or 1024 that reloads from
 * TCOR on underflow, sets TCR.UNF and requests TUNIn while TCR.UNIE is set.
 *
 * Facts: SH7750 manual section 12. A started channel decrements once per
 * prescaled clock; the clock after the one that reaches 0 loads TCOR and
 * sets UNF, so a count of n underflows after n + 1 clocks. The count is
 * kept as a start tick and value and brought up to date on access and on
 * the underflow event, so it is exact to the SH-4 cycle. The RTC and
 * external clock inputs (TPSC 6 and 7) and channel 2's input capture are
 * not implemented and stop when used.
 */
#include "dc_int.h"

static const uint32_t prescale[5] = { 4, 16, 64, 256, 1024 };

static uint32_t ch_of(uint32_t addr) { return (addr - RL_DC_TCOR0) / 12u; }

/// coverage: dreamcast/registers 0xFFD80000 0xFFD80004 0xFFD80008 0xFFD8000C 0xFFD80010 0xFFD80014 0xFFD80018 0xFFD8001C 0xFFD80020 0xFFD80024 0xFFD80028
uint8_t dc_tmu_sizes(uint32_t addr)
{
    if (addr == RL_DC_TOCR || addr == RL_DC_TSTR)
        return 1u;
    if (addr == RL_DC_TCPR2)
        return 4u;
    if (addr < RL_DC_TCOR0 || addr >= RL_DC_TCOR0 + 36u || (addr & 3u))
        return 0;
    return (addr - RL_DC_TCOR0) % 12u == 8u ? 2u : 4u;
}

static void update_irq(dc_tmu_ch *c)
{
    rl_dc_intc_set(c->m, (rl_dc_irq)(RL_DC_IRQ_TUNI0 + c->index), (c->tcr & 0x100u) && (c->tcr & 0x20u));
}

static void sync(dc_tmu_ch *c, uint64_t now)
{
    if (!c->running || now < c->next_unf)
        return;
    uint64_t period = ((uint64_t)c->tcor + 1u) * c->tpc;
    uint64_t extra = (now - c->next_unf) / period;
    c->base_tick = c->next_unf + extra * period;
    c->base_count = c->tcor;
    c->next_unf = c->base_tick + period;
    c->tcr |= 0x100u;
    update_irq(c);
}

static uint32_t count_now(const dc_tmu_ch *c, uint64_t now)
{
    if (!c->running)
        return c->tcnt;
    return c->base_count - (uint32_t)((now - c->base_tick) / c->tpc);
}

static void post(dc_tmu_ch *c)
{
    if (c->m->s && c->running)
        rl_sched_post(c->m->s, &c->ev, c->next_unf);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    dc_tmu_ch *c = e->opaque;
    sync(c, when);
    post(c);
}

static void start(dc_tmu_ch *c, uint64_t now)
{
    uint32_t tpsc = c->tcr & 7u;
    if (tpsc > 4u) {
        dc_stop(c->m, "dreamcast-unimplemented", "TMU channel %u started with TCR.TPSC %u: RTC or external clock input",
                c->index, tpsc);
        c->running = false;
        return;
    }
    c->tpc = (uint64_t)prescale[tpsc] * RL_DC_PPHI_DIV;
    c->base_tick = now;
    c->base_count = c->tcnt;
    c->next_unf = now + ((uint64_t)c->tcnt + 1u) * c->tpc;
    c->running = true;
    post(c);
}

static void halt(dc_tmu_ch *c, uint64_t now)
{
    if (!c->running)
        return;
    sync(c, now);
    c->tcnt = count_now(c, now);
    c->running = false;
    if (c->m->s)
        rl_sched_cancel(c->m->s, &c->ev);
}

void dc_tmu_reset(rl_dc *m)
{
    m->tocr = 0;
    m->tstr = 0;
    for (uint32_t i = 0; i < 3; i++) {
        dc_tmu_ch *c = &m->tmu[i];
        if (m->s)
            rl_sched_cancel(m->s, &c->ev);
        *c = (dc_tmu_ch){ .tcor = 0xFFFFFFFFu, .tcnt = 0xFFFFFFFFu, .m = m, .index = i };
        c->ev.fire = fire;
        c->ev.opaque = c;
    }
}

void dc_tmu_attach(rl_dc *m)
{
    uint64_t now = dc_now(m);
    for (uint32_t i = 0; i < 3; i++) {
        dc_tmu_ch *c = &m->tmu[i];
        if (c->running) {
            c->running = false;
            start(c, now);
        }
    }
}

uint32_t dc_tmu_read(rl_dc *m, uint32_t addr)
{
    uint64_t now = dc_now(m);
    if (addr == RL_DC_TOCR)
        return m->tocr;
    if (addr == RL_DC_TSTR)
        return m->tstr;
    if (addr == RL_DC_TCPR2)
        return 0;
    dc_tmu_ch *c = &m->tmu[ch_of(addr)];
    sync(c, now);
    switch ((addr - RL_DC_TCOR0) % 12u) {
    case 0:
        return c->tcor;
    case 4:
        return count_now(c, now);
    default:
        return c->tcr;
    }
}

void dc_tmu_write(rl_dc *m, uint32_t addr, uint32_t v)
{
    uint64_t now = dc_now(m);
    if (addr == RL_DC_TOCR) {
        m->tocr = (uint8_t)(v & 1u);
        return;
    }
    if (addr == RL_DC_TSTR) {
        uint8_t was = m->tstr;
        m->tstr = (uint8_t)(v & 7u);
        for (uint32_t i = 0; i < 3; i++) {
            bool on = m->tstr >> i & 1u;
            if (on && !(was >> i & 1u))
                start(&m->tmu[i], now);
            else if (!on)
                halt(&m->tmu[i], now);
        }
        return;
    }
    if (addr == RL_DC_TCPR2)
        return;
    dc_tmu_ch *c = &m->tmu[ch_of(addr)];
    sync(c, now);
    uint32_t reg = (addr - RL_DC_TCOR0) % 12u;
    if (reg == 0) {
        c->tcor = v;
        return;
    }
    if (reg == 4) {
        bool run = c->running;
        halt(c, now);
        c->tcnt = v;
        if (run)
            start(c, now);
        return;
    }
    uint32_t wmask = c->index == 2 ? 0x00FFu : 0x003Fu;
    uint32_t flags = c->tcr & 0x300u & v;
    uint32_t tcr = (v & wmask) | flags;
    if (c->index == 2 && (v & 0xC0u))
        dc_stop(m, "dreamcast-unimplemented", "TMU channel 2 input capture (TCR2.ICPE)");
    if ((tcr & 7u) != (c->tcr & 7u) && c->running) {
        halt(c, now);
        c->tcr = tcr;
        start(c, now);
    } else {
        c->tcr = tcr;
    }
    update_irq(c);
}
