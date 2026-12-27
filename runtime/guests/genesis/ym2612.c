/**
 * @file ym2612.c
 * @brief The YM2612, one sample per 144 68000 clocks, in catch-up form.
 *
 * Ported from ares (component/audio/ym2612/ym2612.cpp, io.cpp, channel.cpp,
 * timer.cpp, constants.cpp and md/opn2/opn2.cpp), with the sample thread
 * replaced by a catch-up loop over the same step. One addition: ares does
 * not model the busy flag; here a data write sets status bit 7 for
 * MD_YM_BUSY_MCLK master clocks. It carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "ym2612.h"

#include <math.h>
#include <string.h>

enum { ATTACK, DECAY, SUSTAIN, RELEASE };

static const uint8_t lfo_dividers[8] = {108, 77, 71, 67, 62, 44, 8, 5};
static const uint8_t vibratos[8][16] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
    {0, 0, 0, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 0, 0, 0},
    {0, 0, 1, 1, 2, 2, 3, 3, 3, 3, 2, 2, 1, 1, 0, 0},
    {0, 0, 1, 2, 2, 2, 3, 4, 4, 3, 2, 2, 2, 1, 0, 0},
    {0, 0, 2, 3, 4, 4, 5, 6, 6, 5, 4, 4, 3, 2, 0, 0},
    {0, 0, 4, 6, 8, 8, 10, 12, 12, 10, 8, 8, 6, 4, 0, 0},
    {0, 0, 8, 12, 16, 16, 20, 24, 24, 20, 16, 16, 12, 8, 0, 0},
};
static const uint8_t tremolos[4] = {7, 3, 1, 0};
static const uint8_t detunes[3][8] = {
    {5, 6, 6, 7, 8, 8, 9, 10},
    {11, 12, 13, 14, 16, 17, 18, 20},
    {16, 17, 19, 20, 22, 24, 26, 28},
};
static const struct {
    uint32_t divider;
    uint32_t steps[4];
} envelope_rates[16] = {
    {11, {0x00000000, 0x00000000, 0x01010101, 0x01010101}},
    {10, {0x01010101, 0x01010101, 0x01110111, 0x01110111}},
    {9, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {8, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {7, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {6, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {5, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {4, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {3, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {2, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {1, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {0, {0x01010101, 0x01011101, 0x01110111, 0x01111111}},
    {0, {0x11111111, 0x11121112, 0x12121212, 0x12221222}},
    {0, {0x22222222, 0x22242224, 0x24242424, 0x24442444}},
    {0, {0x44444444, 0x44484448, 0x48484848, 0x48884888}},
    {0, {0x88888888, 0x88888888, 0x88888888, 0x88888888}},
};

static void update_envelope(md_ym_op *op)
{
    uint32_t rate = 0;
    if (op->env_state == ATTACK)
        rate += (uint32_t)op->attack_rate << 1;
    if (op->env_state == DECAY)
        rate += (uint32_t)op->decay_rate << 1;
    if (op->env_state == SUSTAIN)
        rate += (uint32_t)op->sustain_rate << 1;
    if (op->env_state == RELEASE)
        rate += (uint32_t)op->release_rate << 1;
    rate += (uint32_t)(op->key_scale >> (3 - op->rate_scaling)) * (rate > 0);
    if (rate > 63)
        rate = 63;
    op->env_rate = (int32_t)rate;
    op->env_divider = (int32_t)envelope_rates[rate >> 2].divider;
    op->env_steps = envelope_rates[rate >> 2].steps[rate & 3];
}

static void update_phase(const md_ym2612 *y, const md_ym_channel *ch, md_ym_op *op)
{
    uint32_t tuning = (op->detune & 3u) ? (uint32_t)(detunes[(op->detune & 3u) - 1u][op->key_scale & 7u] >> (3 - (op->key_scale >> 3))) : 0u;
    uint32_t lfo = (y->s.lfo_clock >> 2) & 0x1Fu;
    int32_t pm = (int32_t)((op->pitch_value * vibratos[ch->vibrato][lfo & 15u]) >> 9) * (lfo > 15 ? -1 : 1);
    int64_t base = (int64_t)op->pitch_value + pm;
    uint32_t delta = (uint32_t)((base * 64) >> (7 - op->octave_value)) & 0xFFFFFu;
    delta = ((op->detune & 4u) ? delta - tuning : delta + tuning) & 0x1FFFFu;
    delta = (op->multiple ? delta * op->multiple : delta >> 1) & 0xFFFFFu;
    op->phase_delta = delta;
}

static void update_level(const md_ym2612 *y, const md_ym_channel *ch, md_ym_op *op)
{
    uint32_t c = y->s.lfo_clock;
    uint32_t lfo = (c & 0x40u) ? c & 0x3Fu : ~c & 0x3Fu;
    uint32_t depth = tremolos[op->tremolo_enable * ch->tremolo];
    bool invert = op->ssg_attack != op->ssg_invert && op->env_state != RELEASE;
    uint32_t value = (op->ssg_enable && invert ? 0x200u - op->env_value : op->env_value) & 0x3FFu;
    uint32_t total = ch->mode == 2 ? 0u : (uint32_t)op->total_level << 3;
    op->output_level = (uint16_t)((total + value + ((lfo << 1) >> depth)) << 3);
}

static void update_pitch(const md_ym2612 *y, const md_ym_channel *ch, md_ym_op *op)
{
    op->pitch_value = ch->mode ? op->pitch_reload : ch->op[3].pitch_reload;
    op->octave_value = ch->mode ? op->octave_reload : ch->op[3].octave_reload;
    uint32_t key = op->pitch_value < 0x300 ? 0x300u : op->pitch_value > 0x4FF ? 0x4FFu : op->pitch_value;
    op->key_scale = (uint8_t)(((uint32_t)op->octave_value << 2) + ((key - 0x300u) >> 7)) & 31u;
    update_phase(y, ch, op);
    update_envelope(op);
}

static void update_key_state(md_ym2612 *y, md_ym_channel *ch, md_ym_op *op, bool csm_key)
{
    bool key = op->key_line || csm_key;
    if (op->key_on == key)
        return;
    op->key_on = key;
    if (op->key_on) {
        op->phase_value = 0;
        op->ssg_invert = false;
        op->env_state = ATTACK;
        update_envelope(op);
        if (op->env_rate >= 62)
            op->env_value = 0;
    } else {
        op->env_state = RELEASE;
        update_envelope(op);
        if (op->ssg_enable && op->ssg_attack != op->ssg_invert)
            op->env_value = (uint16_t)((0x200u - op->env_value) & 0x3FFu);
    }
    update_level(y, ch, op);
}

static void run_envelope(md_ym2612 *y, md_ym_channel *ch, md_ym_op *op)
{
    uint32_t clock = y->s.env_clock;
    if (clock & ((1u << op->env_divider) - 1u))
        return;
    if (op->env_state == ATTACK && op->env_value == 0) {
        op->env_state = DECAY;
        update_envelope(op);
    }
    uint32_t sustain = op->sustain_level < 15 ? (uint32_t)op->sustain_level << 5 : 0x1Fu << 5;
    if (op->env_state == DECAY && op->env_value >= sustain) {
        op->env_state = SUSTAIN;
        update_envelope(op);
    }
    uint32_t value = clock >> op->env_divider;
    uint32_t step = (op->env_steps >> ((~value & 7u) << 2)) & 0xFu;
    if (op->env_state == ATTACK) {
        if (op->env_rate < 62)
            op->env_value = (uint16_t)((op->env_value + ((~(int32_t)op->env_value * (int32_t)step) >> 4)) & 0x3FF);
    } else {
        if (op->ssg_enable)
            step = op->env_value < 0x200 ? step << 2 : 0;
        uint32_t v = op->env_value + step;
        op->env_value = (uint16_t)(v > 0x3FF ? 0x3FF : v);
    }
    update_level(y, ch, op);
}

static void run_phase(md_ym2612 *y, md_ym_channel *ch, md_ym_op *op, bool csm_key)
{
    update_key_state(y, ch, op, csm_key);
    if (csm_key) {
        op->env_value |= (uint16_t)((uint32_t)op->total_level << 3);
        update_level(y, ch, op);
    }
    op->phase_value = (op->phase_value + op->phase_delta) & 0xFFFFFu;
    if (!(op->ssg_enable && op->env_value >= 0x200))
        return;
    if (!op->ssg_hold && !op->ssg_alternate)
        op->phase_value = 0;
    if (!(op->ssg_hold && op->ssg_invert))
        op->ssg_invert ^= op->ssg_alternate;
    if (op->env_state == ATTACK)
        ;
    else if (op->env_state != RELEASE && !op->ssg_hold) {
        op->env_state = ATTACK;
        update_envelope(op);
        if (op->env_rate >= 62)
            op->env_value = 0;
    } else if (op->env_state == RELEASE || (op->ssg_hold && op->ssg_attack == op->ssg_invert)) {
        op->env_value = 0x3FF;
    }
    update_level(y, ch, op);
}

static void op_power(md_ym_op *op)
{
    memset(op, 0, sizeof *op);
    op->output_level = 0x1FFF;
    op->env_state = RELEASE;
    op->env_divider = 11;
    op->env_value = 0x3FF;
    op->release_rate = 1;
}

static void chip_power(md_ym2612 *y)
{
    uint64_t samples = y->s.samples;
    memset(&y->s, 0, sizeof y->s);
    y->s.samples = samples;
    y->s.dac_sample = 0x80;
    for (unsigned c = 0; c < 6; c++) {
        md_ym_channel *ch = &y->s.ch[c];
        ch->left = ch->right = true;
        for (unsigned i = 0; i < 4; i++)
            op_power(&ch->op[i]);
        for (unsigned i = 0; i < 4; i++) {
            update_pitch(y, ch, &ch->op[i]);
            update_level(y, ch, &ch->op[i]);
        }
    }
    for (int x = 0; x <= 0xFF; x++) {
        int v = (int)(-256 * log(sin((2 * x + 1) * 3.14159265358979323846 / 1024)) / log(2) + 0.5);
        y->sine[0x000 + x] = (uint16_t)(v << 1);
        y->sine[0x1FF - x] = (uint16_t)(v << 1);
        y->sine[0x200 + x] = (uint16_t)(1 + (v << 1));
        y->sine[0x3FF - x] = (uint16_t)(1 + (v << 1));
    }
    for (int v = 0; v <= 0xFF; v++) {
        int z = (int)(1024 * pow(2, (0xFF - v) / 256.0) + 0.5);
        y->pow2[v << 1] = (int16_t)z;
        y->pow2[1 + (v << 1)] = (int16_t)~z;
    }
}

void md_ym_reset(md_ym2612 *y)
{
    memset(y, 0, sizeof *y);
    chip_power(y);
}

void md_ym_restart(md_ym2612 *y) { chip_power(y); }

static int32_t wave(const md_ym2612 *y, const md_ym_op *op, uint32_t modulation)
{
    int32_t x = (int32_t)((modulation >> 1) + (op->phase_value >> 10));
    int32_t v = y->sine[x & 0x3FF] + op->output_level;
    if (v >= 0x1A00)
        return 0;
    return (y->pow2[v & 0x1FF] * 4) >> (v >> 9);
}

static int32_t sclamp(int32_t v, int bits)
{
    int32_t hi = (1 << (bits - 1)) - 1, lo = -(1 << (bits - 1));
    return v > hi ? hi : v < lo ? lo : v;
}

static bool timer_a(md_ym2612 *y)
{
    md_ym_timer *t = &y->s.timer_a;
    t->counter = (t->counter + 1u) & 0x3FFu;
    bool overflow = !t->counter && t->enable_latch;
    bool start = t->enable && !t->enable_latch;
    if (overflow)
        t->line |= t->irq;
    if (start || !t->counter)
        t->counter = t->period;
    t->enable_latch = t->enable;
    return start || overflow;
}

static void timer_b(md_ym2612 *y)
{
    md_ym_timer *t = &y->s.timer_b;
    t->divider = (t->divider + 1u) & 15u;
    if (!t->divider) {
        t->counter = (t->counter + 1u) & 0xFFu;
        if (!t->counter)
            t->line |= t->irq & t->enable_latch;
    }
    if (t->enable_latch < t->enable || (!t->counter && !t->divider))
        t->counter = t->period;
    t->enable_latch = t->enable;
}

static void make_sample(md_ym2612 *y)
{
    md_ym_state *s = &y->s;
    int32_t left = 0, right = 0;
    bool csm_key = timer_a(y) && s->ch[2].mode == 2;
    timer_b(y);
    if (++s->env_divider == 3) {
        s->env_divider = 0;
        s->env_clock = (s->env_clock + 1u) & 0xFFFu;
        if (!s->env_clock)
            s->env_clock = 1;
    }
    if (s->lfo_enable && ++s->lfo_divider >= lfo_dividers[s->lfo_rate]) {
        s->lfo_divider = 0;
        s->lfo_clock++;
        for (unsigned c = 0; c < 6; c++)
            for (unsigned i = 0; i < 4; i++) {
                update_phase(y, &s->ch[c], &s->ch[c].op[i]);
                update_level(y, &s->ch[c], &s->ch[c].op[i]);
            }
    }
    for (unsigned c = 0; c < 6; c++) {
        md_ym_channel *ch = &s->ch[c];
        md_ym_op *op = ch->op;
        op[0].prior_buffer = op[0].prior;
        for (unsigned n = 0; n < 4; n++)
            op[n].prior = op[n].output;
        for (unsigned n = 0; n < 4; n++) {
            run_phase(y, ch, &op[n], c == 2 && csm_key);
            if (s->env_divider)
                continue;
            run_envelope(y, ch, &op[n]);
        }
#define OLD(n) (op[n].prior & -2)
#define MOD(n) (op[n].output & -2)
#define OUT(n) (op[n].output & -32)
#define WAVE(n, m) (int16_t)wave(y, &op[n], (uint32_t)(int32_t)(m))
        int32_t feedback = -2 & ((op[0].prior + op[0].prior_buffer) >> (9 - ch->feedback));
        int32_t acc = 0;
        op[0].output = WAVE(0, feedback * (ch->feedback > 0));
        switch (ch->algorithm) {
        case 0:
            op[1].output = WAVE(1, MOD(0));
            op[2].output = WAVE(2, OLD(1));
            op[3].output = WAVE(3, MOD(2));
            acc += OUT(3);
            break;
        case 1:
            op[1].output = WAVE(1, 0);
            op[2].output = WAVE(2, OLD(0) + OLD(1));
            op[3].output = WAVE(3, MOD(2));
            acc += OUT(3);
            break;
        case 2:
            op[1].output = WAVE(1, 0);
            op[2].output = WAVE(2, OLD(1));
            op[3].output = WAVE(3, MOD(0) + MOD(2));
            acc += OUT(3);
            break;
        case 3:
            op[1].output = WAVE(1, MOD(0));
            op[2].output = WAVE(2, 0);
            op[3].output = WAVE(3, OLD(1) + MOD(2));
            acc += OUT(3);
            break;
        case 4:
            op[1].output = WAVE(1, MOD(0));
            op[2].output = WAVE(2, 0);
            op[3].output = WAVE(3, MOD(2));
            acc += OUT(1) + OUT(3);
            break;
        case 5:
            op[1].output = WAVE(1, MOD(0));
            op[2].output = WAVE(2, OLD(0));
            op[3].output = WAVE(3, MOD(0));
            acc += OUT(1) + OUT(2) + OUT(3);
            break;
        case 6:
            op[1].output = WAVE(1, MOD(0));
            op[2].output = WAVE(2, 0);
            op[3].output = WAVE(3, 0);
            acc += OUT(1) + OUT(2) + OUT(3);
            break;
        default:
            op[1].output = WAVE(1, 0);
            op[2].output = WAVE(2, 0);
            op[3].output = WAVE(3, 0);
            acc += OUT(0) + OUT(1) + OUT(2) + OUT(3);
            break;
        }
#undef OLD
#undef MOD
#undef OUT
#undef WAVE
        int32_t voice = sclamp(acc, 14) & -32;
        if (s->dac_enable && c == 5)
            voice = ((int32_t)s->dac_sample - 0x80) * 64;
        if (voice < 0) {
            left += (int32_t)ch->left * (voice + 32) - 128;
            right += (int32_t)ch->right * (voice + 32) - 128;
        } else {
            left += (int32_t)ch->left * voice + 128;
            right += (int32_t)ch->right * voice + 128;
        }
    }
    s->samples++;
    if (y->count == MD_YM_BUF) {
        y->head = (y->head + 1u) % MD_YM_BUF;
        y->count--;
        y->dropped++;
    }
    size_t at = (y->head + y->count) % MD_YM_BUF;
    y->buf[at * 2] = (int16_t)sclamp(left, 16);
    y->buf[at * 2 + 1] = (int16_t)sclamp(right, 16);
    y->count++;
}

uint64_t md_ym_next(const md_ym2612 *y) { return (y->s.samples + 1u) * MD_YM_SAMPLE_MCLK; }

void md_ym_catch_up(md_ym2612 *y, uint64_t now)
{
    while ((y->s.samples + 1u) * MD_YM_SAMPLE_MCLK <= now)
        make_sample(y);
}

uint8_t md_ym_read(md_ym2612 *y, uint64_t now, uint32_t port)
{
    (void)port;
    md_ym_catch_up(y, now);
    return (uint8_t)((now < y->s.busy_until ? 0x80u : 0u) | (y->s.timer_b.line ? 2u : 0u) | (y->s.timer_a.line ? 1u : 0u));
}

static void write_data(md_ym2612 *y, uint8_t data)
{
    md_ym_state *s = &y->s;
    uint16_t address = s->address;
    switch (address) {
    case 0x022:
        s->lfo_rate = data & 7u;
        s->lfo_enable = (data >> 3) & 1u;
        if (!s->lfo_enable) {
            s->lfo_clock = 0;
            s->lfo_divider = 0;
        }
        break;
    case 0x024:
        s->timer_a.period = (uint16_t)((s->timer_a.period & 3u) | (uint16_t)data << 2);
        break;
    case 0x025:
        s->timer_a.period = (uint16_t)((s->timer_a.period & 0x3FCu) | (data & 3u));
        break;
    case 0x026:
        s->timer_b.period = data;
        if (!s->timer_b.enable)
            s->timer_b.divider = 0;
        break;
    case 0x027:
        s->timer_a.enable = data & 1u;
        s->timer_b.enable = (data >> 1) & 1u;
        s->timer_a.irq = (data >> 2) & 1u;
        s->timer_b.irq = (data >> 3) & 1u;
        if (data & 0x10u)
            s->timer_a.line = false;
        if (data & 0x20u)
            s->timer_b.line = false;
        s->ch[2].mode = (data >> 6) & 3u;
        for (unsigned i = 0; i < 4; i++) {
            md_ym_op *channel_three_op = &s->ch[2].op[i];
            update_pitch(y, &s->ch[2], channel_three_op);
            update_level(y, &s->ch[2], channel_three_op);
        }
        break;
    case 0x028: {
        unsigned index = data & 7u;
        if (index == 3 || index == 7)
            break;
        if (index >= 4)
            index--;
        for (unsigned i = 0; i < 4; i++)
            s->ch[index].op[i].key_line = (data >> (4 + i)) & 1u;
        break;
    }
    case 0x02A:
        s->dac_sample = data;
        break;
    case 0x02B:
        s->dac_enable = (data >> 7) & 1u;
        break;
    default:
        break;
    }
    if ((address & 3u) == 3u)
        return;
    unsigned voice = ((address >> 8) & 1u) * 3u + (address & 3u);
    unsigned b = (address >> 2) & 3u;
    unsigned index = ((b >> 1) | (b << 1)) & 3u;
    md_ym_channel *ch = &s->ch[voice];
    md_ym_op *op = &ch->op[index];
    switch (address & 0x0F0u) {
    case 0x030:
        op->multiple = data & 15u;
        op->detune = (data >> 4) & 7u;
        update_phase(y, ch, op);
        break;
    case 0x040:
        op->total_level = data & 0x7Fu;
        update_level(y, ch, op);
        break;
    case 0x050:
        op->attack_rate = data & 31u;
        op->rate_scaling = (data >> 6) & 3u;
        update_envelope(op);
        update_phase(y, ch, op);
        break;
    case 0x060:
        op->decay_rate = data & 31u;
        op->tremolo_enable = (data >> 7) & 1u;
        update_envelope(op);
        update_level(y, ch, op);
        break;
    case 0x070:
        op->sustain_rate = data & 31u;
        update_envelope(op);
        break;
    case 0x080:
        op->release_rate = (uint8_t)((data & 15u) << 1 | 1u);
        op->sustain_level = (data >> 4) & 15u;
        update_envelope(op);
        break;
    case 0x090:
        op->ssg_enable = (data >> 3) & 1u;
        op->ssg_hold = op->ssg_enable ? data & 1u : 0;
        op->ssg_alternate = op->ssg_enable ? (data >> 1) & 1u : 0;
        op->ssg_attack = op->ssg_enable ? (data >> 2) & 1u : 0;
        update_level(y, ch, op);
        break;
    default:
        break;
    }
    switch (address & 0x0FCu) {
    case 0x0A0:
        ch->op[3].pitch_reload = (uint16_t)((ch->op[3].pitch_latch | data) & 0x7FFu);
        ch->op[3].octave_reload = ch->op[3].octave_latch;
        for (unsigned i = 0; i < 4; i++)
            update_pitch(y, ch, &ch->op[i]);
        break;
    case 0x0A4:
        ch->op[3].pitch_latch = (uint16_t)((data << 8) & 0x7FFu);
        ch->op[3].octave_latch = (data >> 3) & 7u;
        break;
    case 0x0A8: {
        if (address == 0x0A9)
            index = 0;
        if (address == 0x0AA)
            index = 1;
        if (address == 0x0A8)
            index = 2;
        md_ym_op *o = &s->ch[2].op[index];
        o->pitch_reload = (uint16_t)((o->pitch_latch | data) & 0x7FFu);
        o->octave_reload = o->octave_latch;
        update_pitch(y, &s->ch[2], o);
        break;
    }
    case 0x0AC: {
        if (address == 0x0AD)
            index = 0;
        if (address == 0x0AE)
            index = 1;
        if (address == 0x0AC)
            index = 2;
        md_ym_op *o = &s->ch[2].op[index];
        o->pitch_latch = (uint16_t)((data << 8) & 0x7FFu);
        o->octave_latch = (data >> 3) & 7u;
        break;
    }
    case 0x0B0:
        ch->algorithm = data & 7u;
        ch->feedback = (data >> 3) & 7u;
        break;
    case 0x0B4:
        ch->vibrato = data & 7u;
        ch->tremolo = (data >> 4) & 3u;
        ch->right = (data >> 6) & 1u;
        ch->left = (data >> 7) & 1u;
        for (unsigned i = 0; i < 4; i++) {
            update_level(y, ch, &ch->op[i]);
            update_phase(y, ch, &ch->op[i]);
        }
        break;
    default:
        break;
    }
}

void md_ym_write(md_ym2612 *y, uint64_t now, uint32_t port, uint8_t data)
{
    md_ym_catch_up(y, now);
    switch (port & 3u) {
    case 0:
        y->s.address = data;
        break;
    case 2:
        y->s.address = (uint16_t)(0x100u | data);
        break;
    default:
        write_data(y, data);
        y->s.busy_until = now + MD_YM_BUSY_MCLK;
        break;
    }
}

static uint64_t timer_due(md_ym_timer t, bool b)
{
    if (!t.enable || !t.irq || t.line)
        return UINT64_MAX;
    uint64_t limit = b ? 16u * 257u + 16u : 1026u;
    for (uint64_t n = 1; n <= limit; n++) {
        bool hit = false;
        if (b) {
            t.divider = (t.divider + 1u) & 15u;
            if (!t.divider) {
                t.counter = (t.counter + 1u) & 0xFFu;
                hit = !t.counter;
            }
            if (t.enable_latch < t.enable || (!t.counter && !t.divider))
                t.counter = t.period;
        } else {
            t.counter = (t.counter + 1u) & 0x3FFu;
            hit = !t.counter;
            if (t.enable_latch < t.enable || !t.counter)
                t.counter = t.period;
        }
        if (hit && t.enable_latch)
            return n;
        t.enable_latch = t.enable;
    }
    return UINT64_MAX;
}

uint64_t md_ym_next_timer(const md_ym2612 *y)
{
    uint64_t a = timer_due(y->s.timer_a, false);
    uint64_t b = timer_due(y->s.timer_b, true);
    uint64_t n = a < b ? a : b;
    return n == UINT64_MAX ? n : (y->s.samples + n) * MD_YM_SAMPLE_MCLK;
}

size_t md_ym_drain(md_ym2612 *y, int16_t *out, size_t max)
{
    size_t n = y->count < max ? y->count : max;
    for (size_t i = 0; i < n; i++) {
        size_t at = (y->head + i) % MD_YM_BUF;
        out[i * 2] = y->buf[at * 2];
        out[i * 2 + 1] = y->buf[at * 2 + 1];
    }
    y->head = (y->head + n) % MD_YM_BUF;
    y->count -= n;
    return n;
}
