/**
 * @file pokey.c
 * @brief POKEY stepped one machine cycle at a time.
 */
#include "pokey.h"

#include <string.h>

#define FAST_FIRE 3u
#define FAST_RELOAD 4u
#define SLOW_FIRE 1u
#define SLOW_RELOAD 2u
#define LINK_FIRE 5u
#define LINK_RELOAD 6u
#define SLOW_LINK_FIRE 4u
#define SLOW_LINK_RELOAD 5u
#define STIMER_RELOAD 4u
#define C64_PERIOD 28u
#define C15_PERIOD 114u
#define C64_FIRST 23u
#define C15_FIRST 82u
#define PROBE_HORIZON RL_POKEY_IRQ_HORIZON
#define POT_END 228u
#define POT_END_FAST 229u
#define LEVEL_MAX 75u
#define SPEAKER_LEVEL 15u

static const char POLY4[] = "000011101100101";
static const char POLY5[] = "0000011100100010101111011010011";

static bool init_mode(const rl_pokey_state *s) { return (s->skctl & 3u) == 0; }

static bool output_idle(const rl_pokey_state *s) { return s->shift_bits == 0 && !s->serout_full; }

static void update_irq(rl_pokey *p, uint64_t cycle)
{
    rl_pokey_state *s = &p->s;
    bool line = (s->pending & s->irqen) != 0 || ((s->irqen & RL_POKEY_IRQ_SEROC) && output_idle(s));
    if (line != s->irq_line) {
        s->irq_line = line;
        if (p->bus.irq)
            p->bus.irq(p->bus.user, line, cycle);
    }
}

static void raise(rl_pokey *p, uint8_t bit, uint64_t cycle)
{
    if (p->s.irqen & bit) {
        p->s.pending |= bit;
        update_irq(p, cycle);
    }
}

static bool noise_bit(uint8_t hist, unsigned ch) { return (hist >> ch) & 1u; }

static void audio_clock(rl_pokey_state *s, unsigned i)
{
    rl_pokey_channel *c = &s->ch[i];
    if (!(c->audc & 0x80u) && !noise_bit(s->hist5, i))
        return;
    if (c->audc & 0x20u)
        c->output = !c->output;
    else if (c->audc & 0x40u)
        c->output = noise_bit(s->hist4, i);
    else
        c->output = noise_bit(s->hist17, i);
}

static void serial_out_clock(rl_pokey *p, uint64_t cycle)
{
    rl_pokey_state *s = &p->s;
    s->out_phase = !s->out_phase;
    if (!s->out_phase)
        return;
    bool was_idle = output_idle(s);
    if (s->shift_bits) {
        s->shift_bits--;
        if (s->shift_bits == 0 && p->bus.serial)
            p->bus.serial(p->bus.user, s->shift_byte, cycle);
    }
    if (s->shift_bits == 0 && s->serout_full) {
        s->shift_byte = s->serout;
        s->serout_full = false;
        s->shift_bits = 10;
        raise(p, RL_POKEY_IRQ_SEROR, cycle);
    }
    if (was_idle != output_idle(s))
        update_irq(p, cycle);
}

static unsigned out_clock_channel(uint8_t skctl)
{
    switch ((skctl >> 4) & 7u) {
    case 2: case 3: case 4: case 5:
        return 3;
    case 6: case 7:
        return 1;
    default:
        return 4;
    }
}

static void fire(rl_pokey *p, unsigned i, uint64_t cycle)
{
    rl_pokey_state *s = &p->s;
    static const uint8_t bits[4] = {RL_POKEY_IRQ_TIMER1, RL_POKEY_IRQ_TIMER2, 0, RL_POKEY_IRQ_TIMER4};
    audio_clock(s, i);
    if (i == 2 && (s->audctl & 0x04u))
        s->highpass[0] = s->ch[0].output;
    if (i == 3 && (s->audctl & 0x02u))
        s->highpass[1] = s->ch[1].output;
    if (bits[i])
        raise(p, bits[i], cycle);
    if (out_clock_channel(s->skctl) == i)
        serial_out_clock(p, cycle);
}

static bool async_hold(const rl_pokey_state *s, unsigned i) { return i >= 2 && (s->skctl & 0x10u); }

static bool linked_low(const rl_pokey_state *s, unsigned i)
{
    return (i == 0 && (s->audctl & 0x10u)) || (i == 2 && (s->audctl & 0x08u));
}

static bool linked_high(const rl_pokey_state *s, unsigned i)
{
    return (i == 1 && (s->audctl & 0x10u)) || (i == 3 && (s->audctl & 0x08u));
}

static bool fast(const rl_pokey_state *s, unsigned i)
{
    return (i == 0 && (s->audctl & 0x40u)) || (i == 2 && (s->audctl & 0x20u));
}

static bool tick(rl_pokey_state *s, unsigned i, bool quick)
{
    rl_pokey_channel *c = &s->ch[i];
    if (c->reload_in || async_hold(s, i))
        return false;
    if (c->counter) {
        c->counter--;
        return false;
    }
    if (linked_low(s, i)) {
        c->counter = 0xFF;
        c->firing = true;
        c->fire_in = 0;
        return true;
    }
    if (linked_high(s, i)) {
        c->firing = true;
        c->fire_in = (uint8_t)(quick ? LINK_FIRE : SLOW_LINK_FIRE);
        c->reload_in = (uint8_t)(quick ? LINK_RELOAD : SLOW_LINK_RELOAD);
        s->ch[i - 1].reload_in = (uint8_t)(c->reload_in + (quick ? 1u : 0u));
        return true;
    }
    c->firing = true;
    c->fire_in = (uint8_t)(quick ? FAST_FIRE : SLOW_FIRE);
    c->reload_in = (uint8_t)(quick ? FAST_RELOAD : SLOW_RELOAD);
    return true;
}

static void key_scan(rl_pokey *p, uint64_t cycle)
{
    rl_pokey_state *s = &p->s;
    uint8_t code = s->kscan;
    bool kr2 = false;
    bool down = p->bus.key ? p->bus.key(p->bus.user, code, &kr2, cycle) : false;
    if (code == 0x00)
        s->control = kr2;
    else if (code == 0x10)
        s->shift = kr2;
    else if (code == 0x30) {
        if (kr2 && !s->brk)
            raise(p, RL_POKEY_IRQ_BREAK, cycle);
        s->brk = kr2;
    }
    bool match = code == s->kcompare || !(s->skctl & 1u);
    switch (s->kstate) {
    case 0:
        if (down) {
            s->kcompare = code;
            s->kstate = 1;
        }
        break;
    case 1:
        if (match && down) {
            s->kbcode = (uint8_t)(code | (s->shift ? 0x40u : 0) | (s->control ? 0x80u : 0));
            s->key_down = true;
            if ((s->irqen & RL_POKEY_IRQ_KEY) && (s->pending & RL_POKEY_IRQ_KEY))
                s->errors &= (uint8_t)~0x40u;
            raise(p, RL_POKEY_IRQ_KEY, cycle);
            s->kcompare = code;
            s->kstate = 3;
        } else if (match || down) {
            s->kstate = 0;
        }
        break;
    case 3:
        if (match && !down)
            s->kstate = 2;
        break;
    default:
        if (match && !down) {
            s->key_down = false;
            s->kstate = 0;
        } else if (match) {
            s->kstate = 3;
        }
        break;
    }
    s->kscan = (uint8_t)((code + 1u) & 0x3Fu);
}

static void pot_count(rl_pokey_state *s, unsigned end)
{
    if (!s->pot_scan)
        return;
    if (s->pot_count < end)
        s->pot_count++;
    for (unsigned i = 0; i < 8; i++) {
        if (!(s->allpot & (1u << i)))
            continue;
        s->pot[i] = s->pot_count;
        if (s->pot_count >= s->pot_target[i])
            s->allpot &= (uint8_t)~(1u << i);
    }
    if (s->pot_count >= end) {
        s->allpot = 0;
        s->pot_scan = false;
    }
}

static void step_polys(rl_pokey_state *s)
{
    if (init_mode(s)) {
        s->poly17 >>= 1;
        s->poly4 = 0;
        s->poly5 = 0;
        s->hist4 = (uint8_t)((s->hist4 << 1) & 0xFu);
        s->hist5 = (uint8_t)(((s->hist5 << 1) | 1u) & 0xFu);
        s->hist17 = (uint8_t)((s->hist17 << 1) & 0xFu);
        return;
    }
    bool nine = (s->audctl & 0x80u) != 0;
    uint32_t r = s->poly17;
    uint32_t in = 1u ^ ((r & 1u) ^ ((r >> 5) & 1u));
    r >>= 1;
    if (nine)
        r = (r & ~(1u << 8)) | (in << 8);
    else
        r |= in << 16;
    s->poly17 = r & 0x1FFFFu;
    s->hist4 = (uint8_t)(((s->hist4 << 1) | (uint8_t)(POLY4[s->poly4] - '0')) & 0xFu);
    s->hist5 = (uint8_t)(((s->hist5 << 1) | (uint8_t)(POLY5[s->poly5] - '0')) & 0xFu);
    s->hist17 = (uint8_t)(((s->hist17 << 1) | (s->poly17 & 1u)) & 0xFu);
    s->poly4 = (uint8_t)((s->poly4 + 1u) % 15u);
    s->poly5 = (uint8_t)((s->poly5 + 1u) % 31u);
}

static unsigned level(const rl_pokey_state *s)
{
    unsigned sum = s->speaker ? SPEAKER_LEVEL : 0;
    for (unsigned i = 0; i < 4; i++) {
        const rl_pokey_channel *c = &s->ch[i];
        bool d = c->output;
        if (i < 2)
            d = d != (((s->audctl & (i == 0 ? 0x04u : 0x02u)) == 0) || s->highpass[i]);
        if (c->audc & 0x10u)
            d = true;
        if (d)
            sum += c->audc & 0x0Fu;
    }
    return sum;
}

static void push_sample(rl_pokey *p, uint16_t v)
{
    if (p->count == RL_POKEY_AUDIO_BUF) {
        p->head = (p->head + 1) % RL_POKEY_AUDIO_BUF;
        p->count--;
        p->dropped++;
    }
    p->audio[(p->head + p->count) % RL_POKEY_AUDIO_BUF] = v;
    p->count++;
}

static void step(rl_pokey *p)
{
    rl_pokey_state *s = &p->s;
    uint64_t now = s->cycle;
    step_polys(s);
    for (unsigned i = 0; i < 4; i++) {
        rl_pokey_channel *c = &s->ch[i];
        if (c->firing) {
            if (c->fire_in)
                c->fire_in--;
            if (c->fire_in == 0) {
                c->firing = false;
                fire(p, i, now + 1);
            }
        }
    }
    bool p64 = false, p15 = false;
    if (!init_mode(s)) {
        if (s->c64 == 0) {
            p64 = true;
            s->c64 = C64_PERIOD - 1;
        } else {
            s->c64--;
        }
        if (s->c15 == 0) {
            p15 = true;
            s->c15 = C15_PERIOD - 1;
        } else {
            s->c15--;
        }
    }
    bool slow = (s->audctl & 1u) ? p15 : p64;
    bool under[4] = {false, false, false, false};
    for (unsigned i = 0; i < 4; i++) {
        bool t, quick;
        if (linked_high(s, i)) {
            t = under[i - 1];
            quick = fast(s, i - 1);
        } else {
            quick = fast(s, i);
            t = quick || slow;
        }
        if (t)
            under[i] = tick(s, i, quick);
    }
    for (unsigned i = 0; i < 4; i++) {
        rl_pokey_channel *c = &s->ch[i];
        if (c->reload_in && --c->reload_in == 0)
            c->counter = c->audf;
    }
    for (unsigned i = 0; i < 4; i++) {
        rl_pokey_channel *c = &s->ch[i];
        if (under[i] && c->firing && c->fire_in == 0) {
            c->firing = false;
            fire(p, i, now + 1);
        }
    }
    if (s->pot_step) {
        s->pot_step = false;
        if (!(s->skctl & 4u))
            pot_count(s, POT_END);
    }
    if (p15) {
        s->pot_step = true;
        if (s->skctl & 2u)
            key_scan(p, now);
    }
    if (s->skctl & 4u)
        pot_count(s, POT_END_FAST);
    s->audio_sum += level(s);
    if (++s->audio_clocks == RL_POKEY_SAMPLE_CYCLES) {
        push_sample(p, (uint16_t)((uint64_t)s->audio_sum * 65535u / (RL_POKEY_SAMPLE_CYCLES * LEVEL_MAX)));
        s->audio_sum = 0;
        s->audio_clocks = 0;
        s->samples++;
    }
    s->cycle = now + 1;
}

void rl_pokey_reset(rl_pokey *p, const rl_pokey_bus *bus)
{
    memset(p, 0, sizeof *p);
    if (bus)
        p->bus = *bus;
    p->s.errors = 0xE0u;
    p->s.data_in = true;
    p->s.hist5 = 0xFu;
    for (unsigned i = 0; i < 8; i++)
        p->s.pot[i] = POT_END;
}

void rl_pokey_catch_up(rl_pokey *p, uint64_t until)
{
    while (p->s.cycle < until)
        step(p);
}

void rl_pokey_write(rl_pokey *p, uint64_t cycle, uint8_t addr, uint8_t data)
{
    rl_pokey_catch_up(p, cycle);
    rl_pokey_state *s = &p->s;
    addr &= 0x0Fu;
    switch (addr) {
    case RL_POKEY_AUDF1: case RL_POKEY_AUDF2: case RL_POKEY_AUDF3: case RL_POKEY_AUDF4:
        s->ch[addr >> 1].audf = data;
        break;
    case RL_POKEY_AUDC1: case RL_POKEY_AUDC2: case RL_POKEY_AUDC3: case RL_POKEY_AUDC4:
        s->ch[addr >> 1].audc = data;
        break;
    case RL_POKEY_AUDCTL:
        s->audctl = data;
        if (!(data & 0x04u))
            s->highpass[0] = true;
        if (!(data & 0x02u))
            s->highpass[1] = true;
        break;
    case RL_POKEY_STIMER:
        for (unsigned i = 0; i < 4; i++) {
            s->ch[i].reload_in = STIMER_RELOAD;
            s->ch[i].firing = false;
            s->ch[i].fire_in = 0;
            s->ch[i].output = true;
        }
        break;
    case RL_POKEY_SKRES:
        s->errors = 0xE0u;
        break;
    case RL_POKEY_POTGO:
        s->pot_count = 0;
        s->allpot = 0xFFu;
        s->pot_scan = true;
        for (unsigned i = 0; i < 8; i++) {
            uint8_t t = p->bus.pot ? p->bus.pot(p->bus.user, i, cycle) : RL_POKEY_POT_OPEN;
            s->pot_target[i] = t > POT_END ? POT_END : t;
            s->pot[i] = 0;
        }
        break;
    case RL_POKEY_SEROUT:
        s->serout = data;
        s->serout_full = true;
        update_irq(p, cycle);
        break;
    case RL_POKEY_IRQEN:
        s->irqen = data;
        s->pending &= data;
        update_irq(p, cycle);
        break;
    case RL_POKEY_SKCTL: {
        bool was_init = init_mode(s);
        s->skctl = data;
        if (init_mode(s)) {
            s->kscan = 0;
            s->kstate = 0;
            s->key_down = false;
            s->shift_bits = 0;
            s->serout_full = false;
            s->out_phase = false;
            update_irq(p, cycle);
        } else if (was_init) {
            s->c64 = C64_FIRST - 1;
            s->c15 = C15_FIRST - 1;
            s->poly17 = 0;
            s->poly4 = 0;
            s->poly5 = 0;
        }
        break;
    }
    default:
        break;
    }
}

uint8_t rl_pokey_read(rl_pokey *p, uint64_t cycle, uint8_t addr)
{
    rl_pokey_catch_up(p, cycle);
    const rl_pokey_state *s = &p->s;
    addr &= 0x0Fu;
    if (addr < 8)
        return s->pot[addr];
    switch (addr) {
    case RL_POKEY_ALLPOT:
        return s->allpot;
    case RL_POKEY_KBCODE:
        return s->kbcode;
    case RL_POKEY_RANDOM:
        return init_mode(s) && s->poly17 == 0 ? 0xFFu : (uint8_t)~s->poly17;
    case RL_POKEY_SERIN:
        return s->serin;
    case RL_POKEY_IRQST:
        return (uint8_t)(~s->pending & ~(output_idle(s) ? RL_POKEY_IRQ_SEROC : 0u));
    case RL_POKEY_SKSTAT:
        return (uint8_t)(s->errors | (s->data_in ? 0x10u : 0) | (s->shift ? 0 : 0x08u) | (s->key_down ? 0 : 0x04u) |
                         0x02u | 0x01u);
    default:
        return 0xFFu;
    }
}

void rl_pokey_break_key(rl_pokey *p, uint64_t cycle)
{
    rl_pokey_catch_up(p, cycle);
    raise(p, RL_POKEY_IRQ_BREAK, cycle);
}

void rl_pokey_receive(rl_pokey *p, uint64_t cycle, uint8_t byte)
{
    rl_pokey_catch_up(p, cycle);
    rl_pokey_state *s = &p->s;
    s->serin = byte;
    if ((s->irqen & RL_POKEY_IRQ_SERIR) && (s->pending & RL_POKEY_IRQ_SERIR))
        s->errors &= (uint8_t)~0x20u;
    raise(p, RL_POKEY_IRQ_SERIR, cycle);
}

void rl_pokey_set_data_in(rl_pokey *p, uint64_t cycle, bool level_in)
{
    rl_pokey_catch_up(p, cycle);
    p->s.data_in = level_in;
}

void rl_pokey_set_speaker(rl_pokey *p, uint64_t cycle, bool level_in)
{
    rl_pokey_catch_up(p, cycle);
    p->s.speaker = level_in;
}

uint64_t rl_pokey_sample_end(uint64_t n) { return (n + 1) * RL_POKEY_SAMPLE_CYCLES; }

size_t rl_pokey_drain(rl_pokey *p, uint16_t *out, size_t max)
{
    size_t n = p->count < max ? p->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = p->audio[(p->head + i) % RL_POKEY_AUDIO_BUF];
    p->head = (p->head + n) % RL_POKEY_AUDIO_BUF;
    p->count -= n;
    return n;
}

uint64_t rl_pokey_next_irq(rl_pokey *p, uint64_t cycle)
{
    rl_pokey_catch_up(p, cycle);
    if (p->s.irqen == 0)
        return UINT64_MAX;
    rl_pokey probe;
    probe.s = p->s;
    memset(&probe.bus, 0, sizeof probe.bus);
    probe.head = 0;
    probe.count = 0;
    uint64_t limit = cycle + PROBE_HORIZON;
    while (probe.s.cycle < limit) {
        uint8_t before = probe.s.pending;
        bool idle = output_idle(&probe.s);
        step(&probe);
        if ((probe.s.pending & ~before & probe.s.irqen) ||
            ((probe.s.irqen & RL_POKEY_IRQ_SEROC) && !idle && output_idle(&probe.s)))
            return probe.s.cycle;
        probe.count = 0;
    }
    return limit;
}
