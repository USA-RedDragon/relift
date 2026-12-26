/**
 * @file ay8910.c
 * @brief The AY-3-8910, AY-3-8912, AY-3-8913 and YM2149 with catch-up timing
 * around emu2149.
 */
#include "ay8910.h"

#include <string.h>

#define CORE_RATE 1000000u
#define CORE_CLOCK (CORE_RATE * 8u)
#define VOLUME_YM2149 1
#define VOLUME_AY3_8910 2
#define PERIOD_NS_PER_8_CLOCKS 8000000000ull

static const uint8_t ay_read_mask[16] = {0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF, 0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF};

static bool is_ym(const rl_ay_state *s)
{
    return s->cfg.variant == RL_AY_YM2149;
}

static void core_reset(rl_ay_state *s)
{
    memset(&s->psg, 0, sizeof s->psg);
    PSG_setVolumeMode(&s->psg, is_ym(s) ? VOLUME_YM2149 : VOLUME_AY3_8910);
    PSG_setRate(&s->psg, CORE_RATE);
    PSG_setClock(&s->psg, CORE_CLOCK);
    PSG_reset(&s->psg);
}

static uint64_t period_integer(const rl_ay_config *cfg)
{
    return PERIOD_NS_PER_8_CLOCKS * cfg->clock_den / cfg->clock_num;
}

static uint64_t period_remainder(const rl_ay_config *cfg)
{
    return PERIOD_NS_PER_8_CLOCKS * cfg->clock_den % cfg->clock_num;
}

uint64_t rl_ay_sample_time(const rl_ay_config *cfg, uint64_t k)
{
    uint64_t pq = period_integer(cfg);
    uint64_t pr = period_remainder(cfg);
    uint64_t kq = k / cfg->clock_num;
    uint64_t kr = k % cfg->clock_num;
    return k * pq + kq * pr + kr * pr / cfg->clock_num;
}

static void start_clock(rl_ay_state *s)
{
    s->samples = 0;
    s->frac = 0;
    s->next_ns = rl_ay_sample_time(&s->cfg, 1);
    s->frac = period_remainder(&s->cfg) % s->cfg.clock_num;
}

static void advance_clock(rl_ay_state *s)
{
    uint64_t pq = period_integer(&s->cfg);
    uint64_t pr = period_remainder(&s->cfg);
    uint64_t step = pq;
    s->frac += pr;
    if (s->frac >= s->cfg.clock_num) {
        s->frac -= s->cfg.clock_num;
        step++;
    }
    s->next_ns += step;
}

static void make_sample(rl_ay *a)
{
    rl_ay_state *s = &a->s;
    rl_ay_sample out;
    PSG_calc(&s->psg);
    for (unsigned i = 0; i < 3; i++)
        out.ch[i] = (uint16_t)s->psg.ch_out[i];
    out.mix = (uint16_t)(out.ch[0] + out.ch[1] + out.ch[2]);
    s->samples++;
    advance_clock(s);
    if (a->count == RL_AY_BUF) {
        a->head = (a->head + 1) % RL_AY_BUF;
        a->count--;
        a->dropped++;
    }
    a->buf[(a->head + a->count) % RL_AY_BUF] = out;
    a->count++;
}

static bool port_present(const rl_ay_state *s, unsigned port)
{
    return port < s->cfg.ports;
}

static uint8_t pin_level(const rl_ay_state *s, unsigned port)
{
    return (s->regs[7] & (0x40u << port)) ? s->regs[14 + port] : 0xFFu;
}

static void report_pins(rl_ay *a, uint64_t ns, bool force, unsigned only_port)
{
    rl_ay_state *s = &a->s;
    for (unsigned p = 0; p < 2; p++) {
        if (!port_present(s, p))
            continue;
        uint8_t v = pin_level(s, p);
        bool changed = v != s->pins[p];
        s->pins[p] = v;
        if ((changed || (force && p == only_port)) && a->write_port)
            a->write_port(a->user, ns, p, v);
    }
}

uint8_t rl_ay_default_ports(rl_ay_variant variant)
{
    switch (variant) {
    case RL_AY_AY3_8912:
        return 1;
    case RL_AY_AY3_8913:
        return 0;
    default:
        return 2;
    }
}

bool rl_ay_init(rl_ay *a, const rl_ay_config *cfg, rl_ay_read_fn read_port, rl_ay_write_fn write_port, void *user)
{
    if (cfg->clock_num == 0 || cfg->clock_den < 1 || cfg->clock_den > 1000 || cfg->ports > 2)
        return false;
    if ((unsigned)cfg->variant > (unsigned)RL_AY_YM2149)
        return false;
    memset(a, 0, sizeof *a);
    a->s.cfg = *cfg;
    a->read_port = read_port;
    a->write_port = write_port;
    a->user = user;
    rl_ay_reset(a);
    return true;
}

void rl_ay_reset(rl_ay *a)
{
    rl_ay_state *s = &a->s;
    rl_ay_config cfg = s->cfg;
    memset(s, 0, sizeof *s);
    s->cfg = cfg;
    core_reset(s);
    s->pins[0] = s->pins[1] = 0xFF;
    start_clock(s);
    a->head = 0;
    a->count = 0;
    a->dropped = 0;
}

void rl_ay_set_ports(rl_ay *a, rl_ay_read_fn read_port, rl_ay_write_fn write_port, void *user)
{
    a->read_port = read_port;
    a->write_port = write_port;
    a->user = user;
}

void rl_ay_catch_up(rl_ay *a, uint64_t ns)
{
    while (a->s.next_ns <= ns)
        make_sample(a);
}

void rl_ay_select(rl_ay *a, uint64_t ns, uint8_t value)
{
    rl_ay_catch_up(a, ns);
    a->s.reg = value & 15u;
}

void rl_ay_write(rl_ay *a, uint64_t ns, uint8_t value)
{
    rl_ay_state *s = &a->s;
    rl_ay_catch_up(a, ns);
    s->regs[s->reg] = value;
    if (s->reg >= 14) {
        report_pins(a, ns, true, s->reg - 14u);
        return;
    }
    PSG_writeReg(&s->psg, s->reg, value);
    if (s->reg == 7)
        report_pins(a, ns, false, 0);
}

uint8_t rl_ay_read(rl_ay *a, uint64_t ns)
{
    rl_ay_state *s = &a->s;
    rl_ay_catch_up(a, ns);
    if (s->reg >= 14) {
        unsigned p = s->reg - 14u;
        if (s->regs[7] & (0x40u << p))
            return s->regs[s->reg];
        if (port_present(s, p) && a->read_port)
            return a->read_port(a->user, p);
        return 0xFFu;
    }
    if (is_ym(s))
        return s->regs[s->reg];
    return s->regs[s->reg] & ay_read_mask[s->reg];
}

uint8_t rl_ay_bus(rl_ay *a, uint64_t ns, bool bdir, bool bc1, uint8_t data_in)
{
    if (bdir && bc1) {
        rl_ay_select(a, ns, data_in);
        return data_in;
    }
    if (bdir) {
        rl_ay_write(a, ns, data_in);
        return data_in;
    }
    if (bc1)
        return rl_ay_read(a, ns);
    rl_ay_catch_up(a, ns);
    return data_in;
}

void rl_ay_set_divider(rl_ay *a, uint64_t ns, bool divided)
{
    rl_ay_state *s = &a->s;
    rl_ay_catch_up(a, ns);
    if (!is_ym(s))
        return;
    s->divided = divided;
    PSG_setClockDivider(&s->psg, divided ? 1 : 0);
}

uint8_t rl_ay_pins(const rl_ay *a, unsigned port)
{
    return pin_level(&a->s, port & 1u);
}

uint64_t rl_ay_next_sample(const rl_ay *a)
{
    return a->s.next_ns;
}

size_t rl_ay_drain(rl_ay *a, rl_ay_sample *out, size_t max)
{
    size_t n = a->count < max ? a->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = a->buf[(a->head + i) % RL_AY_BUF];
    a->head = (a->head + n) % RL_AY_BUF;
    a->count -= n;
    return n;
}

void rl_ay_save(const rl_ay *a, rl_ay_state *out)
{
    *out = a->s;
    out->psg.voltbl = NULL;
}

void rl_ay_restore(rl_ay *a, const rl_ay_state *in)
{
    a->s = *in;
    PSG_setVolumeMode(&a->s.psg, is_ym(&a->s) ? VOLUME_YM2149 : VOLUME_AY3_8910);
    a->head = 0;
    a->count = 0;
}
