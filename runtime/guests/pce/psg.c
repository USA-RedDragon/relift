/**
 * @file psg.c
 * @brief The HuC6280 PSG. Registers, channel stepping and the volume mix
 * are ported from ares pce/psg (ISC, see NOTICE). The noise generator (a
 * 15-bit LFSR in place of ares' host random numbers), the LFO and the
 * resampler are relift's own code.
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "psg.h"

#include <relift/abi_core.h>

#include <string.h>

#include "timing.h"

#define DC_KEEP 32604

static const uint8_t volume_scale[16] = {
    0x00, 0x03, 0x05, 0x07, 0x09, 0x0b, 0x0d, 0x0f, 0x10, 0x13, 0x15, 0x17, 0x19, 0x1b, 0x1d, 0x1f,
};

static const uint16_t level16[32] = {
    2731, 2298, 1933, 1627, 1369, 1152, 969, 815, 686, 577, 486, 409, 344, 289, 243, 205,
    172,  145,  122,  103,  86,   73,   61,  51,  43,  36,  31,  26,  22,  18,  15,  0,
};

void pce_psg_reset(pce_psg *p, uint32_t rate)
{
    memset(p, 0, sizeof *p);
    for (unsigned i = 0; i < 6; i++)
        p->ch[i].lfsr = 1;
    p->rate = rate ? rate : PCE_PSG_RATE;
}

static int lfo_on(const pce_psg *p) { return (p->lfo_ctrl & 3) != 0; }

static uint16_t ch0_period(const pce_psg *p)
{
    int32_t f = p->ch[0].freq;
    if (lfo_on(p)) {
        int32_t m = (int32_t)p->ch[1].sample - 16;
        f += m * (1 << (2 * ((p->lfo_ctrl & 3) - 1)));
    }
    return (uint16_t)(f & 0xfff);
}

static void step_wave(pce_psg *p, unsigned i)
{
    pce_psg_channel *c = &p->ch[i];
    if (c->direct)
        return;
    if (i == 1 && lfo_on(p)) {
        if (p->lfo_ctrl & 0x80)
            return;
        if (--p->lfo_count)
            return;
        p->lfo_count = p->lfo_freq ? p->lfo_freq : 256;
    }
    c->period = (c->period - 1) & 0xfff;
    if (c->period == 0) {
        c->period = i == 0 ? ch0_period(p) : c->freq;
        c->offset = (c->offset + 1) & 31;
        c->sample = c->wave[c->offset];
    }
}

static void step_noise(pce_psg_channel *c)
{
    c->noise_period = (c->noise_period - 1) & 0xfff;
    if (c->noise_period == 0) {
        c->noise_period = (uint16_t)(((~c->noise_freq & 31u) << 7) & 0xfff);
        unsigned bit = (c->lfsr ^ (c->lfsr >> 1)) & 1u;
        c->lfsr = (uint16_t)((c->lfsr >> 1) | bit << 14);
        c->noise_sample = (c->lfsr & 1) ? 0x1f : 0;
    }
}

static uint8_t channel_out(const pce_psg *p, unsigned i)
{
    const pce_psg_channel *c = &p->ch[i];
    if (!c->enable)
        return 0;
    if (i >= 4 && c->noise_enable)
        return c->noise_sample;
    return c->sample;
}

void pce_psg_mix(const pce_psg *p, int32_t *left, int32_t *right)
{
    int32_t l = 0, r = 0;
    unsigned lmal = volume_scale[p->main_l], rmal = volume_scale[p->main_r];
    for (unsigned i = 0; i < 6; i++) {
        if (i == 1 && lfo_on(p))
            continue;
        const pce_psg_channel *c = &p->ch[i];
        unsigned al = c->volume, lal = volume_scale[c->vol_l], ral = volume_scale[c->vol_r];
        unsigned vl = (0x1f - lmal) + (0x1f - lal) + (0x1f - al);
        unsigned vr = (0x1f - rmal) + (0x1f - ral) + (0x1f - al);
        int32_t s = channel_out(p, i);
        l += s * level16[vl > 0x1f ? 0x1f : vl];
        r += s * level16[vr > 0x1f ? 0x1f : vr];
    }
    *left = l / 16;
    *right = r / 16;
}

static void push(pce_psg *p)
{
    if (p->len == PCE_PSG_HELD) {
        p->dropped++;
        p->head = (p->head + 1) % PCE_PSG_HELD;
        p->len--;
        p->taken++;
    }
    size_t at = (p->head + p->len) % PCE_PSG_HELD;
    p->held[at][0] = (int32_t)(p->span_l / PCE_PSG_SPAN);
    p->held[at][1] = (int32_t)(p->span_r / PCE_PSG_SPAN);
    p->len++;
    p->span_l = p->span_r = 0;
    p->span_n = 0;
}

void pce_psg_run(pce_psg *p, uint64_t now)
{
    while (p->time + PCE_PSG_DIVIDER <= now) {
        for (unsigned i = 0; i < 6; i++) {
            pce_psg_channel *c = &p->ch[i];
            if (!c->enable)
                continue;
            step_wave(p, i);
            if (i >= 4 && c->noise_enable)
                step_noise(c);
        }
        int32_t l, r;
        pce_psg_mix(p, &l, &r);
        p->span_l += l;
        p->span_r += r;
        if (++p->span_n == PCE_PSG_SPAN)
            push(p);
        p->time += PCE_PSG_DIVIDER;
        p->steps++;
    }
}

static void channel_write(pce_psg *p, unsigned i, uint8_t a, uint8_t d)
{
    pce_psg_channel *c = &p->ch[i];
    switch (a) {
    case 2:
        c->freq = (uint16_t)((c->freq & 0xf00u) | d);
        c->period = c->freq;
        return;
    case 3:
        c->freq = (uint16_t)((c->freq & 0xffu) | (d & 15u) << 8);
        c->period = c->freq;
        return;
    case 4:
        if (c->direct && !(d & 0x40)) {
            c->offset = 0;
            c->sample = c->wave[0];
        }
        if (!c->enable && (d & 0x80) && !(d & 0x40)) {
            c->offset = (c->offset + 1) & 31;
            c->sample = c->wave[c->offset];
        }
        c->volume = d & 0x1f;
        c->direct = (d >> 6) & 1;
        c->enable = (d >> 7) & 1;
        return;
    case 5:
        c->vol_r = d & 15;
        c->vol_l = d >> 4;
        return;
    case 6:
        if (!c->direct) {
            c->wave[c->offset] = d & 0x1f;
            if (!c->enable)
                c->offset = (c->offset + 1) & 31;
        }
        if (c->enable)
            c->sample = d & 0x1f;
        return;
    case 7:
        if (!c->noise_enable && (d & 0x80)) {
            c->noise_period = (uint16_t)(((~d & 31u) << 7) & 0xfff);
            c->noise_sample = 0;
        }
        c->noise_freq = d & 0x1f;
        c->noise_enable = (d >> 7) & 1;
        return;
    default:
        return;
    }
}

void pce_psg_write(pce_psg *p, uint64_t now, uint8_t a, uint8_t d)
{
    pce_psg_run(p, now);
    a &= 15;
    if (a == 0)
        p->select = d & 7;
    else if (a == 1) {
        p->main_r = d & 15;
        p->main_l = d >> 4;
    } else if (a >= 2 && a <= 6 && p->select <= 5)
        channel_write(p, p->select, a, d);
    else if (a == 7 && p->select >= 4 && p->select <= 5)
        channel_write(p, p->select, a, d);
    else if (a == 8) {
        p->lfo_freq = d;
        p->lfo_count = d ? d : 256;
    } else if (a == 9) {
        p->lfo_ctrl = d & 0x83;
        if (d & 0x80) {
            p->ch[1].offset = 0;
            p->ch[1].sample = p->ch[1].wave[0];
            p->lfo_count = p->lfo_freq ? p->lfo_freq : 256;
        }
    }
}

static uint64_t frame_end(const pce_psg *p, uint64_t k)
{
    return rl_muldiv64(k + 1, PCE_MASTER_HZ_NUM, (uint64_t)p->rate * PCE_MASTER_HZ_DEN);
}

static int16_t clamp16(int64_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static void emit(pce_psg *p, int16_t *out)
{
    int64_t x[2] = { p->count ? p->sum_l / (int64_t)p->count : p->last_l,
                     p->count ? p->sum_r / (int64_t)p->count : p->last_r };
    for (unsigned s = 0; s < 2; s++) {
        int64_t y = x[s] - p->dc_in[s] + p->dc_out[s] * DC_KEEP / 32768;
        p->dc_in[s] = x[s];
        p->dc_out[s] = y;
        out[s] = clamp16(y);
    }
    p->sum_l = p->sum_r = 0;
    p->count = 0;
    p->frames++;
}

size_t pce_psg_take(pce_psg *p, uint64_t now, int16_t *out, size_t max)
{
    pce_psg_run(p, now);
    size_t made = 0;
    for (;;) {
        uint64_t ts = p->len ? (p->taken + 1) * (uint64_t)(PCE_PSG_SPAN * PCE_PSG_DIVIDER) : UINT64_MAX;
        uint64_t end = frame_end(p, p->frames);
        if (end < ts && end <= now) {
            if (made == max)
                break;
            emit(p, out + 2 * made);
            made++;
            continue;
        }
        if (ts == UINT64_MAX)
            break;
        p->last_l = p->held[p->head][0];
        p->last_r = p->held[p->head][1];
        p->sum_l += p->last_l;
        p->sum_r += p->last_r;
        p->count++;
        p->head = (p->head + 1) % PCE_PSG_HELD;
        p->len--;
        p->taken++;
    }
    return made;
}
