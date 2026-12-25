#include "i8253.h"

#include <string.h>

#define NS_PER_SEC 1000000000ull
#define NEVER UINT64_MAX
#define CYCLES_NEVER 0xFFFFFFFFu

static uint64_t period_attos(uint32_t hz, uint32_t den)
{
    return (uint64_t)(((unsigned __int128)1000000000000000000ull * den) / hz);
}

static uint64_t ns_to_tick(uint32_t hz, uint32_t den, uint64_t ns)
{
    return (uint64_t)(((unsigned __int128)ns * 1000000000ull) / period_attos(hz, den));
}

static bool past_edge(uint32_t hz, uint32_t den, uint64_t ns, uint64_t tick)
{
    return (unsigned __int128)ns * 1000000000ull > (unsigned __int128)tick * period_attos(hz, den);
}

static uint64_t tick_to_ns(uint32_t hz, uint32_t den, uint64_t t)
{
    unsigned __int128 a = (unsigned __int128)t * period_attos(hz, den);
    return (uint64_t)((a + 999999999u) / 1000000000u);
}

static uint32_t period_of(uint16_t raw, bool bcd)
{
    if (!bcd)
        return raw ? raw : 65536u;
    uint32_t v = ((raw >> 12) & 15u) * 1000u + ((raw >> 8) & 15u) * 100u + ((raw >> 4) & 15u) * 10u + (raw & 15u);
    return v ? v : 10000u;
}

static bool is_bcd(const rl_i8253_ch *c)
{
    return (c->control & 1) != 0;
}

static uint32_t adjusted_count(const rl_i8253_ch *c)
{
    return period_of(c->value, is_bcd(c));
}

static void decrease(rl_i8253_ch *c, uint64_t cycles_in)
{
    if (!is_bcd(c)) {
        c->value = (uint16_t)(c->value - (cycles_in & 0xFFFF));
        return;
    }
    int64_t cycles = (int64_t)cycles_in;
    int units = c->value & 0xF;
    int tens = (c->value >> 4) & 0xF;
    int hundreds = (c->value >> 8) & 0xF;
    int thousands = (c->value >> 12) & 0xF;
    if (cycles <= units) {
        units -= (int)cycles;
    } else {
        cycles -= units;
        units = (int)((10 - cycles % 10) % 10);
        cycles = (cycles + 9) / 10;
        if (cycles <= tens) {
            tens -= (int)cycles;
        } else {
            cycles -= tens;
            tens = (int)((10 - cycles % 10) % 10);
            cycles = (cycles + 9) / 10;
            if (cycles <= hundreds) {
                hundreds -= (int)cycles;
            } else {
                cycles -= hundreds;
                hundreds = (int)((10 - cycles % 10) % 10);
                cycles = (cycles + 9) / 10;
                thousands = (int)((10 + thousands - cycles % 10) % 10);
            }
        }
    }
    c->value = (uint16_t)((thousands << 12) | (hundreds << 8) | (tens << 4) | units);
}

static void load_counter_value(rl_i8253_ch *c)
{
    c->value = c->count;
    c->null_count = false;
}

typedef struct sim {
    rl_i8253 *p;
    unsigned ch;
    uint64_t ns;
} sim;

static void set_output(rl_i8253_ch *c, const sim *s, bool level)
{
    if (level == c->output)
        return;
    c->output = level;
    if (level != c->reported) {
        c->reported = level;
        if (s->p && (s->p->report_mask & (1u << s->ch)) && s->p->bus.out)
            s->p->bus.out(s->p->bus.user, s->ch, level, s->ns);
    }
}

static void simulate(rl_i8253_ch *c, const sim *s, int64_t elapsed)
{
    uint32_t adjusted = 0;
    uint32_t to_output = 0;
    switch (c->mode) {
    case 0:
        if (c->phase == 0) {
            to_output = CYCLES_NEVER;
            break;
        }
        if (elapsed >= 0 && c->phase == 1) {
            if (elapsed > 0) {
                --elapsed;
                c->phase = 2;
            }
            load_counter_value(c);
        }
        if (c->gate == 0) {
            to_output = CYCLES_NEVER;
            break;
        }
        if (c->phase == 2) {
            adjusted = adjusted_count(c);
            if (elapsed >= (int64_t)adjusted) {
                elapsed -= adjusted;
                c->phase = 3;
                c->value = 0;
                set_output(c, s, true);
            }
        }
        decrease(c, (uint64_t)elapsed);
        switch (c->phase) {
        case 1:
            to_output = 1;
            break;
        case 2:
        case 3:
            to_output = adjusted_count(c);
            break;
        default:
            break;
        }
        break;
    case 1:
        if (elapsed >= 0 && c->phase == 1) {
            if (elapsed > 0) {
                --elapsed;
                c->phase = 2;
            }
            load_counter_value(c);
            set_output(c, s, false);
        }
        if (c->phase == 2) {
            adjusted = adjusted_count(c);
            if (elapsed >= (int64_t)adjusted) {
                c->phase = 3;
                set_output(c, s, true);
            }
        }
        decrease(c, (uint64_t)elapsed);
        switch (c->phase) {
        case 1:
            to_output = 1;
            break;
        case 2:
            to_output = adjusted_count(c);
            break;
        default:
            to_output = CYCLES_NEVER;
            break;
        }
        break;
    case 2:
        if (c->gate == 0 || c->phase == 0) {
            set_output(c, s, true);
            to_output = CYCLES_NEVER;
            break;
        }
        if (elapsed >= 0 && c->phase == 1) {
            if (elapsed > 0) {
                --elapsed;
                c->phase = 2;
            }
            load_counter_value(c);
        }
        adjusted = adjusted_count(c);
        do {
            if (c->phase == 2 && elapsed + 1 >= (int64_t)adjusted) {
                c->phase = 3;
                set_output(c, s, false);
            }
            if (elapsed >= (int64_t)adjusted && c->phase == 3) {
                elapsed -= adjusted;
                c->phase = 2;
                load_counter_value(c);
                adjusted = adjusted_count(c);
                set_output(c, s, true);
            }
        } while (elapsed >= (int64_t)adjusted);
        decrease(c, (uint64_t)elapsed);
        to_output = c->phase == 1 ? 1 : (c->value == 1 ? 1 : adjusted_count(c) - 1);
        break;
    case 3:
        if (c->gate == 0 || c->phase == 0) {
            set_output(c, s, true);
            to_output = CYCLES_NEVER;
            break;
        }
        if (elapsed >= 0 && c->phase == 1) {
            if (elapsed > 0) {
                --elapsed;
                c->phase = 2;
            }
            load_counter_value(c);
        }
        if (elapsed > 0) {
            adjusted = adjusted_count(c);
            do {
                if (c->phase == 2 && elapsed >= (int64_t)((adjusted + 1) >> 1)) {
                    elapsed -= (adjusted + 1) >> 1;
                    c->phase = 3;
                    load_counter_value(c);
                    adjusted = adjusted_count(c);
                    set_output(c, s, false);
                }
                if (c->phase == 3 && elapsed >= (int64_t)(adjusted >> 1)) {
                    elapsed -= adjusted >> 1;
                    c->phase = 2;
                    load_counter_value(c);
                    adjusted = adjusted_count(c);
                    set_output(c, s, true);
                }
            } while ((c->phase == 2 && elapsed >= (int64_t)((adjusted + 1) >> 1)) ||
                     (c->phase == 3 && elapsed >= (int64_t)(adjusted >> 1)));
            decrease(c, (uint64_t)elapsed * 2);
            switch (c->phase) {
            case 1:
                to_output = 1;
                break;
            case 2:
                to_output = (adjusted_count(c) + 1) >> 1;
                break;
            case 3:
                to_output = adjusted_count(c) >> 1;
                break;
            default:
                break;
            }
        }
        break;
    default:
        if (c->gate == 0 && c->mode == 4) {
            to_output = CYCLES_NEVER;
            break;
        }
        if (elapsed >= 0 && c->phase == 1) {
            if (elapsed > 0) {
                --elapsed;
                c->phase = 2;
            }
            load_counter_value(c);
        }
        adjusted = (c->value == 0 && c->phase == 2) ? 0 : adjusted_count(c);
        if (c->phase == 2 && elapsed >= (int64_t)adjusted) {
            elapsed -= adjusted;
            c->phase = 3;
            c->value = 0;
            set_output(c, s, false);
        }
        if (elapsed > 0 && c->phase == 3) {
            --elapsed;
            c->phase = 0;
            decrease(c, 1);
            set_output(c, s, true);
        }
        decrease(c, (uint64_t)elapsed);
        switch (c->phase) {
        case 1:
            to_output = 1;
            break;
        case 2:
            to_output = adjusted_count(c);
            break;
        case 3:
            to_output = 1;
            break;
        default:
            break;
        }
        break;
    }
    c->next_update = to_output == CYCLES_NEVER ? NEVER : c->last_updated + to_output;
}

static void update(rl_i8253_ch *c, const sim *s, uint64_t t)
{
    int64_t elapsed = 0;
    if (t > c->last_updated) {
        elapsed = (int64_t)(t - c->last_updated);
        c->last_updated = t;
    }
    if (elapsed > 0)
        simulate(c, s, elapsed);
    else
        c->next_update = c->last_updated + 1;
}

static sim sim_of(rl_i8253 *p, unsigned ch, uint64_t ns)
{
    return (sim){ p, ch, ns };
}

static void catch_up(rl_i8253 *p, unsigned ch, uint64_t ns)
{
    sim s = sim_of(p, ch, ns);
    update(&p->ch[ch], &s, ns_to_tick(p->hz, p->den, ns));
}

void rl_i8253_reset(rl_i8253 *p, uint32_t hz, rl_i8253_variant variant, const rl_i8253_bus *bus)
{
    memset(p, 0, sizeof *p);
    p->hz = hz;
    p->den = 1;
    p->readback = variant == RL_I8253_VARIANT_8254;
    p->report_mask = 1;
    if (bus)
        p->bus = *bus;
    for (unsigned i = 0; i < 3; i++) {
        rl_i8253_ch *c = &p->ch[i];
        c->control = 0x30;
        c->rw = 3;
        c->gate = true;
        c->gate_input = true;
        c->null_count = true;
        c->next_update = NEVER;
    }
}

void rl_i8253_set_clock(rl_i8253 *p, uint32_t num, uint32_t den)
{
    p->hz = num;
    p->den = den ? den : 1;
}

void rl_i8253_run(rl_i8253 *p, uint64_t ns)
{
    uint64_t t = ns_to_tick(p->hz, p->den, ns);
    if (t <= p->run_tick)
        return;
    for (;;) {
        unsigned best = 3;
        uint64_t when = NEVER;
        for (unsigned i = 0; i < 3; i++) {
            if (p->ch[i].next_update <= t && p->ch[i].next_update < when) {
                when = p->ch[i].next_update;
                best = i;
            }
        }
        if (best == 3)
            break;
        sim s = sim_of(p, best, tick_to_ns(p->hz, p->den, when));
        update(&p->ch[best], &s, when);
    }
    p->run_tick = t;
}

static void latch_count(rl_i8253_ch *c)
{
    if (c->rmsb || c->latched_count)
        return;
    uint16_t v = c->value;
    if (c->mode == 3)
        v &= 0xFFFE;
    switch (c->rw) {
    case 1:
        c->latch = (uint16_t)(((v << 8) & 0xFF00) | (v & 0xFF));
        c->latched_count = 1;
        break;
    case 2:
        c->latch = (uint16_t)((v & 0xFF00) | ((v >> 8) & 0xFF));
        c->latched_count = 1;
        break;
    default:
        c->latch = v;
        c->latched_count = 2;
        break;
    }
}

void rl_i8253_write_control(rl_i8253 *p, uint8_t v, uint64_t ns)
{
    rl_i8253_run(p, ns);
    unsigned sc = v >> 6;
    if (sc == 3) {
        if (!p->readback)
            return;
        for (unsigned i = 0; i < 3; i++) {
            if (!(v & (2u << i)))
                continue;
            rl_i8253_ch *c = &p->ch[i];
            catch_up(p, i, ns);
            if (!(v & 0x10) && !c->status_latched) {
                c->status = (uint8_t)((c->control & 0x3F) | (c->output ? 0x80 : 0) | (c->null_count ? 0x40 : 0));
                c->status_latched = true;
            }
            if (!(v & 0x20))
                latch_count(c);
        }
        return;
    }
    rl_i8253_ch *c = &p->ch[sc];
    catch_up(p, sc, ns);
    unsigned rw = (v >> 4) & 3;
    if (rw == 0) {
        latch_count(c);
        return;
    }
    c->control = v & 0x3F;
    c->rw = (uint8_t)rw;
    c->mode = (uint8_t)((v >> 1) & ((v & 4) ? 3 : 7));
    c->null_count = true;
    c->wmsb = false;
    c->rmsb = false;
    c->phase = 0;
    sim s = sim_of(p, sc, ns);
    set_output(c, &s, c->mode != 0);
}

static void load_count(rl_i8253_ch *c, uint16_t newcount)
{
    if (newcount == 1) {
        if (c->mode == 2)
            newcount = 2;
        if (c->mode == 3)
            newcount = 0;
    }
    c->count = newcount;
    c->n = period_of(newcount, is_bcd(c));
    if (c->mode == 2 || c->mode == 3) {
        if (c->phase == 0)
            c->phase = 1;
    } else if (c->mode == 0 || c->mode == 4) {
        c->phase = 1;
    }
}

void rl_i8253_write_data(rl_i8253 *p, unsigned ch, uint8_t v, uint64_t ns)
{
    rl_i8253_run(p, ns);
    rl_i8253_ch *c = &p->ch[ch];
    catch_up(p, ch, ns);
    sim s = sim_of(p, ch, ns);
    bool middle = past_edge(p->hz, p->den, ns, c->last_updated);
    switch (c->rw) {
    case 1:
    case 2:
        if (middle)
            c->last_updated++;
        load_count(c, c->rw == 1 ? v : (uint16_t)(v << 8));
        simulate(c, &s, 0);
        if (c->mode == 0)
            set_output(c, &s, false);
        break;
    default:
        if (c->wmsb) {
            if (middle)
                c->last_updated++;
            load_count(c, (uint16_t)(c->lowcount | (v << 8)));
            simulate(c, &s, 0);
        } else {
            c->lowcount = v;
            if (c->mode == 0) {
                c->phase = 0;
                set_output(c, &s, false);
            }
        }
        c->wmsb = !c->wmsb;
        break;
    }
}

uint8_t rl_i8253_read_data(rl_i8253 *p, unsigned ch, uint64_t ns)
{
    rl_i8253_run(p, ns);
    rl_i8253_ch *c = &p->ch[ch];
    catch_up(p, ch, ns);
    if (c->status_latched) {
        c->status_latched = false;
        return c->status;
    }
    if (c->latched_count) {
        uint8_t d = (uint8_t)(c->latch >> (c->rmsb ? 8 : 0));
        c->rmsb = !c->rmsb;
        --c->latched_count;
        return d;
    }
    uint16_t value = c->mode == 3 ? (uint16_t)(c->value & 0xFFFE) : c->value;
    uint8_t d;
    switch (c->rw) {
    case 1:
        return (uint8_t)value;
    case 2:
        return (uint8_t)(value >> 8);
    default:
        d = c->wmsb ? (uint8_t)~c->lowcount : (uint8_t)(value >> (c->rmsb ? 8 : 0));
        c->rmsb = !c->rmsb;
        return d;
    }
}

void rl_i8253_set_gate(rl_i8253 *p, unsigned ch, bool level, uint64_t ns)
{
    rl_i8253_run(p, ns);
    rl_i8253_ch *c = &p->ch[ch];
    catch_up(p, ch, ns);
    if (level == c->gate_input)
        return;
    c->gate_input = level;
    c->gate = level;
    if (level && (c->mode == 1 || c->mode == 2 || c->mode == 5))
        c->phase = 1;
    catch_up(p, ch, ns);
}

bool rl_i8253_output(rl_i8253 *p, unsigned ch, uint64_t ns)
{
    rl_i8253_run(p, ns);
    catch_up(p, ch, ns);
    return p->ch[ch].output;
}

uint16_t rl_i8253_count(rl_i8253 *p, unsigned ch, uint64_t ns)
{
    rl_i8253_run(p, ns);
    catch_up(p, ch, ns);
    rl_i8253_ch *c = &p->ch[ch];
    return c->mode == 3 ? (uint16_t)(c->value & 0xFFFE) : c->value;
}

bool rl_i8253_ch_output(const rl_i8253_ch *c, uint32_t hz, uint64_t ns)
{
    rl_i8253_ch tmp = *c;
    sim s = { NULL, 0, ns };
    uint64_t t = ns_to_tick(hz, 1, ns);
    while (tmp.next_update <= t) {
        uint64_t when = tmp.next_update;
        update(&tmp, &s, when);
    }
    update(&tmp, &s, t);
    return tmp.output;
}

uint64_t rl_i8253_next_event(const rl_i8253 *p)
{
    uint64_t best = NEVER;
    for (unsigned i = 0; i < 3; i++) {
        if (!(p->report_mask & (1u << i)))
            continue;
        rl_i8253_ch tmp = p->ch[i];
        sim s = { NULL, 0, 0 };
        bool level = tmp.output;
        for (unsigned k = 0; k < 8 && tmp.next_update != NEVER; k++) {
            uint64_t when = tmp.next_update;
            if (when < p->run_tick)
                when = p->run_tick;
            update(&tmp, &s, when);
            if (tmp.output != level) {
                if (when < best)
                    best = when;
                break;
            }
        }
    }
    return best == NEVER ? NEVER : tick_to_ns(p->hz, p->den, best);
}

enum { CH_BYTES = 41, STATE_BYTES = 3 * CH_BYTES + 20 };

static uint8_t *put(uint8_t *o, const void *v, size_t n)
{
    memcpy(o, v, n);
    return o + n;
}

static const uint8_t *get(const uint8_t *i, void *v, size_t n)
{
    memcpy(v, i, n);
    return i + n;
}

size_t rl_i8253_state_size(void)
{
    return STATE_BYTES;
}

void rl_i8253_save(const rl_i8253 *p, uint8_t *out)
{
    uint8_t *o = out;
    for (unsigned i = 0; i < 3; i++) {
        const rl_i8253_ch *c = &p->ch[i];
        uint8_t b[14] = { c->control, c->mode, c->rw, c->status, c->phase, c->output, c->null_count,
                          c->gate, c->gate_input, c->status_latched, c->rmsb, c->wmsb, c->latched_count, c->lowcount };
        uint8_t r = c->reported;
        o = put(o, b, 14);
        o = put(o, &r, 1);
        o = put(o, &c->value, 2);
        o = put(o, &c->count, 2);
        o = put(o, &c->latch, 2);
        o = put(o, &c->n, 4);
        o = put(o, &c->last_updated, 8);
        o = put(o, &c->next_update, 8);
    }
    uint8_t flags[2] = { p->readback, p->report_mask };
    o = put(o, flags, 2);
    o = put(o, &p->hz, 4);
    o = put(o, &p->den, 4);
    o = put(o, &p->run_tick, 8);
    memset(o, 0, 2);
}

bool rl_i8253_load(rl_i8253 *p, const uint8_t *in, size_t len)
{
    if (len != STATE_BYTES)
        return false;
    const uint8_t *i = in;
    for (unsigned k = 0; k < 3; k++) {
        rl_i8253_ch *c = &p->ch[k];
        uint8_t b[14];
        uint8_t r;
        i = get(i, b, 14);
        i = get(i, &r, 1);
        c->control = b[0];
        c->mode = b[1];
        c->rw = b[2];
        c->status = b[3];
        c->phase = b[4];
        c->output = b[5];
        c->null_count = b[6];
        c->gate = b[7];
        c->gate_input = b[8];
        c->status_latched = b[9];
        c->rmsb = b[10];
        c->wmsb = b[11];
        c->latched_count = b[12];
        c->lowcount = b[13];
        c->reported = r;
        i = get(i, &c->value, 2);
        i = get(i, &c->count, 2);
        i = get(i, &c->latch, 2);
        i = get(i, &c->n, 4);
        i = get(i, &c->last_updated, 8);
        i = get(i, &c->next_update, 8);
    }
    uint8_t flags[2];
    i = get(i, flags, 2);
    p->readback = flags[0];
    p->report_mask = flags[1];
    i = get(i, &p->hz, 4);
    i = get(i, &p->den, 4);
    get(i, &p->run_tick, 8);
    return true;
}
