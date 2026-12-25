#include "pit.h"

#include <string.h>

#define NS_PER_SEC 1000000000ull

typedef struct change {
    uint64_t tick;
    bool level;
    bool valid;
} change;

static uint64_t ns_to_tick(uint32_t hz, uint64_t ns)
{
    return (ns / NS_PER_SEC) * hz + ((ns % NS_PER_SEC) * hz) / NS_PER_SEC;
}

static uint64_t tick_to_ns(uint32_t hz, uint64_t t)
{
    return (t / hz) * NS_PER_SEC + ((t % hz) * NS_PER_SEC + hz - 1) / hz;
}

static uint32_t period_of(uint16_t raw, bool bcd)
{
    if (!bcd)
        return raw ? raw : 65536u;
    uint32_t v = ((raw >> 12) & 15u) * 1000u + ((raw >> 8) & 15u) * 100u + ((raw >> 4) & 15u) * 10u + (raw & 15u);
    return v ? v : 10000u;
}

static uint16_t to_bcd(uint32_t v)
{
    return (uint16_t)(((v / 1000u % 10u) << 12) | ((v / 100u % 10u) << 8) | ((v / 10u % 10u) << 4) | (v % 10u));
}

static void settle(rl_pc98_pit_ch *c, uint64_t t)
{
    if (c->pending && t >= c->pending_at) {
        c->load_tick = c->pending_at;
        c->n = c->pending_n;
        c->pending = false;
    }
}

static uint64_t effective_tick(const rl_pc98_pit_ch *c, uint64_t t)
{
    return c->paused ? c->load_tick + c->paused_elapsed : t;
}

static bool out_at(const rl_pc98_pit_ch *c, uint64_t t)
{
    uint64_t te = effective_tick(c, t);
    uint64_t n = c->n;
    switch (c->mode) {
    case 0:
        return c->armed && te >= c->load_tick + n;
    case 1:
        return !(c->armed && te >= c->load_tick && te < c->load_tick + n);
    case 2:
        if (!c->armed || te < c->load_tick || n < 2)
            return true;
        return (te - c->load_tick) % n != n - 1;
    case 3:
        if (!c->armed || te < c->load_tick || n < 2)
            return true;
        return (te - c->load_tick) % n < (n + 1) / 2;
    default:
        return !(c->armed && te == c->load_tick + n);
    }
}

static bool eval_out(const rl_pc98_pit_ch *c, uint64_t t)
{
    rl_pc98_pit_ch tmp = *c;
    settle(&tmp, t);
    return out_at(&tmp, t);
}

static uint16_t count_at(const rl_pc98_pit_ch *c, uint64_t t)
{
    if (!c->armed || effective_tick(c, t) < c->load_tick)
        return c->value;
    uint64_t e = effective_tick(c, t) - c->load_tick;
    uint64_t n = c->n;
    uint64_t m = c->bcd ? 10000u : 65536u;
    uint64_t v;
    switch (c->mode) {
    case 2: {
        v = (n - e % n) % m;
        break;
    }
    case 3: {
        uint64_t pos = e % n;
        uint64_t h = (n + 1) / 2;
        v = (pos < h ? n - 2 * pos : (n & ~1ull) - 2 * (pos - h)) % m;
        break;
    }
    default:
        v = (n % m + m - e % m) % m;
        break;
    }
    return c->bcd ? to_bcd((uint32_t)v) : (uint16_t)v;
}

static uint64_t periodic(uint64_t base, uint64_t off, uint64_t k0, uint64_t n, uint64_t after)
{
    uint64_t first = base + off + k0 * n;
    if (first > after)
        return first;
    return first + ((after - first) / n + 1) * n;
}

static change pick(change a, change b)
{
    if (!a.valid)
        return b;
    if (!b.valid)
        return a;
    return b.tick < a.tick ? b : a;
}

static change raw_change(const rl_pc98_pit_ch *c, uint64_t after)
{
    change none = { 0, false, false };
    if (!c->armed || c->paused)
        return none;
    uint64_t n = c->n;
    uint64_t l = c->load_tick;
    change a = none;
    change b = none;
    switch (c->mode) {
    case 0:
        if (l + n > after)
            a = (change){ l + n, true, true };
        break;
    case 1:
        if (l > after)
            a = (change){ l, false, true };
        if (l + n > after)
            b = (change){ l + n, true, true };
        break;
    case 2:
        if (n < 2)
            break;
        a = (change){ periodic(l, n - 1, 0, n, after), false, true };
        b = (change){ periodic(l, 0, 1, n, after), true, true };
        break;
    case 3:
        if (n < 2)
            break;
        a = (change){ periodic(l, (n + 1) / 2, 0, n, after), false, true };
        b = (change){ periodic(l, 0, 1, n, after), true, true };
        break;
    default:
        if (l + n > after)
            a = (change){ l + n, false, true };
        if (l + n + 1 > after)
            b = (change){ l + n + 1, true, true };
        break;
    }
    return pick(a, b);
}

static change next_change(const rl_pc98_pit_ch *c, uint64_t after)
{
    rl_pc98_pit_ch tmp = *c;
    for (;;) {
        if (tmp.pending && after >= tmp.pending_at)
            settle(&tmp, after);
        change nc = raw_change(&tmp, after);
        if (tmp.pending && tmp.pending_at != UINT64_MAX && (!nc.valid || nc.tick > tmp.pending_at)) {
            settle(&tmp, tmp.pending_at);
            continue;
        }
        return nc;
    }
}

static void emit(rl_pc98_pit *p, unsigned ch, bool level, uint64_t ns)
{
    p->ch[ch].reported = level;
    if ((p->report_mask & (1u << ch)) && p->bus.out)
        p->bus.out(p->bus.user, ch, level, ns);
}

static void sync_out(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    bool lvl = eval_out(&p->ch[ch], ns_to_tick(p->hz, ns));
    if (lvl != p->ch[ch].reported)
        emit(p, ch, lvl, ns);
}

void rl_pc98_pit_reset(rl_pc98_pit *p, uint32_t hz, const rl_pc98_pit_bus *bus)
{
    memset(p, 0, sizeof *p);
    p->hz = hz;
    p->report_mask = 1;
    if (bus)
        p->bus = *bus;
    for (unsigned i = 0; i < 3; i++) {
        p->ch[i].rw = 3;
        p->ch[i].gate = true;
    }
}

void rl_pc98_pit_run(rl_pc98_pit *p, uint64_t ns)
{
    uint64_t t = ns_to_tick(p->hz, ns);
    if (t <= p->run_tick)
        return;
    for (unsigned i = 0; i < 3; i++) {
        rl_pc98_pit_ch *c = &p->ch[i];
        uint64_t after = p->run_tick;
        for (;;) {
            change nc = next_change(c, after);
            if (!nc.valid || nc.tick > t)
                break;
            settle(c, nc.tick);
            emit(p, i, nc.level, tick_to_ns(p->hz, nc.tick));
            after = nc.tick;
        }
        settle(c, t);
    }
    p->run_tick = t;
}

static void latch_count(rl_pc98_pit *p, unsigned ch, uint64_t t)
{
    rl_pc98_pit_ch *c = &p->ch[ch];
    if (c->latched)
        return;
    rl_pc98_pit_ch tmp = *c;
    settle(&tmp, t);
    c->latch = count_at(&tmp, t);
    c->latched = true;
}

static bool null_count(const rl_pc98_pit_ch *c, uint64_t t)
{
    return !c->armed || t < c->load_tick || c->pending;
}

void rl_pc98_pit_write_control(rl_pc98_pit *p, uint8_t v, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    uint64_t t = ns_to_tick(p->hz, ns);
    unsigned sc = v >> 6;
    if (sc == 3) {
        if (!p->readback)
            return;
        for (unsigned i = 0; i < 3; i++) {
            if (!(v & (2u << i)))
                continue;
            rl_pc98_pit_ch *c = &p->ch[i];
            if (!(v & 0x20))
                latch_count(p, i, t);
            if (!(v & 0x10) && !c->status_latched) {
                bool out = eval_out(c, t);
                c->status = (uint8_t)(((unsigned)out << 7) | ((unsigned)null_count(c, t) << 6) | (c->rw << 4) | (c->mode << 1) | c->bcd);
                c->status_latched = true;
            }
        }
        return;
    }
    rl_pc98_pit_ch *c = &p->ch[sc];
    unsigned rw = (v >> 4) & 3;
    if (rw == 0) {
        latch_count(p, sc, t);
        return;
    }
    unsigned mode = (v >> 1) & 7;
    if (mode >= 6)
        mode &= 3;
    bool gate = c->gate;
    bool reported = c->reported;
    memset(c, 0, sizeof *c);
    c->gate = gate;
    c->reported = reported;
    c->rw = (uint8_t)rw;
    c->mode = (uint8_t)mode;
    c->bcd = v & 1;
    sync_out(p, sc, ns);
}

static void complete(rl_pc98_pit *p, unsigned ch, uint64_t t)
{
    rl_pc98_pit_ch *c = &p->ch[ch];
    uint32_t nn = period_of(c->value, c->bcd);
    switch (c->mode) {
    case 0:
    case 4:
        c->n = nn;
        c->armed = true;
        c->load_tick = t + 1;
        c->paused = !c->gate;
        c->paused_elapsed = 0;
        break;
    case 1:
    case 5:
        if (c->armed) {
            c->pending = true;
            c->pending_n = nn;
            c->pending_at = UINT64_MAX;
        } else {
            c->n = nn;
        }
        break;
    default:
        if (!c->armed) {
            c->n = nn;
            if (c->gate) {
                c->armed = true;
                c->load_tick = t + 1;
            }
        } else if (t < c->load_tick) {
            c->n = nn;
        } else {
            uint64_t e = t - c->load_tick;
            c->pending = true;
            c->pending_n = nn;
            c->pending_at = c->load_tick + (e / c->n + 1) * c->n;
        }
        break;
    }
}

void rl_pc98_pit_write_data(rl_pc98_pit *p, unsigned ch, uint8_t v, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    uint64_t t = ns_to_tick(p->hz, ns);
    rl_pc98_pit_ch *c = &p->ch[ch];
    settle(c, t);
    if (c->rw == 1) {
        c->value = v;
    } else if (c->rw == 2) {
        c->value = (uint16_t)(v << 8);
    } else if (!c->write_high) {
        c->value = (uint16_t)((c->value & 0xFF00u) | v);
        c->write_high = true;
        if (c->mode == 0) {
            c->armed = false;
            c->paused = false;
        }
        sync_out(p, ch, ns);
        return;
    } else {
        c->value = (uint16_t)((c->value & 0x00FFu) | (v << 8));
        c->write_high = false;
    }
    complete(p, ch, t);
    sync_out(p, ch, ns);
}

uint8_t rl_pc98_pit_read_data(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    uint64_t t = ns_to_tick(p->hz, ns);
    rl_pc98_pit_ch *c = &p->ch[ch];
    if (c->status_latched) {
        c->status_latched = false;
        return c->status;
    }
    uint16_t w;
    if (c->latched) {
        w = c->latch;
    } else {
        rl_pc98_pit_ch tmp = *c;
        settle(&tmp, t);
        w = count_at(&tmp, t);
    }
    uint8_t r;
    if (c->rw == 1) {
        r = (uint8_t)w;
        c->latched = false;
    } else if (c->rw == 2) {
        r = (uint8_t)(w >> 8);
        c->latched = false;
    } else if (!c->read_high) {
        r = (uint8_t)w;
        c->read_high = true;
    } else {
        r = (uint8_t)(w >> 8);
        c->read_high = false;
        c->latched = false;
    }
    return r;
}

void rl_pc98_pit_set_gate(rl_pc98_pit *p, unsigned ch, bool level, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    uint64_t t = ns_to_tick(p->hz, ns);
    rl_pc98_pit_ch *c = &p->ch[ch];
    if (c->gate == level)
        return;
    settle(c, t);
    c->gate = level;
    if (level) {
        switch (c->mode) {
        case 0:
        case 4:
            if (c->paused) {
                c->paused = false;
                c->load_tick = t - c->paused_elapsed;
            }
            break;
        case 1:
        case 5:
            if (c->pending && c->pending_at == UINT64_MAX) {
                c->n = c->pending_n;
                c->pending = false;
            }
            if (c->n) {
                c->armed = true;
                c->load_tick = t + 1;
            }
            break;
        default:
            if (c->n) {
                c->armed = true;
                c->pending = false;
                c->load_tick = t + 1;
            }
            break;
        }
    } else {
        switch (c->mode) {
        case 0:
        case 4:
            if (c->armed && !c->paused) {
                c->paused = true;
                c->paused_elapsed = t > c->load_tick ? t - c->load_tick : 0;
            }
            break;
        case 2:
        case 3:
            c->armed = false;
            c->pending = false;
            break;
        default:
            break;
        }
    }
    sync_out(p, ch, ns);
}

bool rl_pc98_pit_output(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    return eval_out(&p->ch[ch], ns_to_tick(p->hz, ns));
}

uint16_t rl_pc98_pit_count(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    rl_pc98_pit_run(p, ns);
    uint64_t t = ns_to_tick(p->hz, ns);
    rl_pc98_pit_ch tmp = p->ch[ch];
    settle(&tmp, t);
    return count_at(&tmp, t);
}

bool rl_pc98_pit_ch_output(const rl_pc98_pit_ch *c, uint32_t hz, uint64_t ns)
{
    return eval_out(c, ns_to_tick(hz, ns));
}

uint64_t rl_pc98_pit_next_event(const rl_pc98_pit *p)
{
    uint64_t best = UINT64_MAX;
    for (unsigned i = 0; i < 3; i++) {
        if (!(p->report_mask & (1u << i)))
            continue;
        change nc = next_change(&p->ch[i], p->run_tick);
        if (!nc.valid)
            continue;
        uint64_t ns = tick_to_ns(p->hz, nc.tick);
        if (ns < best)
            best = ns;
    }
    return best;
}
