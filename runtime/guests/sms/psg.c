/**
 * @file psg.c
 * @brief The SN76489 and the console's mix of it, with catch-up timing.
 *
 * Ported from ares (component/audio/sn76489/sn76489.cpp and ms/psg/psg.cpp),
 * with the per-sample thread replaced by a catch-up loop over the same
 * sample step. It carries this notice:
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
#include "psg.h"

#include <math.h>
#include <string.h>

static void tone_clock(sms_psg_tone *t)
{
    if (t->counter == 0 || --t->counter == 0) {
        t->counter = t->pitch;
        t->output ^= 1u;
    }
}

static void noise_clock(sms_psg_noise *n, bool ti)
{
    if (n->counter == 0 || --n->counter == 0) {
        static const uint16_t fixed[3] = {0x10, 0x20, 0x40};
        n->counter = n->rate < 3 ? fixed[n->rate] : n->pitch;
        n->flip ^= 1u;
        if (n->flip && ti) {
            n->output = n->lfsr & 1u;
            unsigned tap = ((n->lfsr >> 1) & 1u) & n->enable;
            n->lfsr = (uint16_t)((((n->lfsr & 1u) ^ tap) << 14) | (n->lfsr >> 1));
        } else if (n->flip) {
            n->output = n->lfsr & 1u;
            unsigned tap = ((n->lfsr >> 3) & 1u) & n->enable;
            n->lfsr = (uint16_t)((((n->lfsr & 1u) ^ tap) << 15) | (n->lfsr >> 1));
        }
    }
}

/**
 * @brief Mix each channel's current attenuation, including changes used for sample playback.
 * coverage: sms/modes snd.psg snd.pwm.simple4bitpcm snd.pwm.1bitpcm snd.pwm.lookupfor8bitpcm
 */
static void make_sample(sms_psg *p)
{
    sms_psg_state *s = &p->s;
    tone_clock(&s->tone[0]);
    tone_clock(&s->tone[1]);
    tone_clock(&s->tone[2]);
    noise_clock(&s->noise, s->variant == SMS_PSG_TI);

    sms_psg_sample out = {{15, 15, 15, 15}, 0.0, 0.0};
    for (unsigned i = 0; i < 3; i++)
        if (s->tone[i].output)
            out.att[i] = s->tone[i].volume;
    if (s->noise.output)
        out.att[3] = s->noise.volume;

    if (s->force_volume) {
        unsigned channel = s->force_volume - 1u;
        uint8_t att = channel < 3 ? s->tone[channel].volume : s->noise.volume;
        memset(out.att, att, sizeof out.att);
    }
    if (s->game_gear) {
        double left = 0.0;
        double right = 0.0;
        for (unsigned i = 0; i < 4; i++) {
            /* coverage: sms/registers psg:gg.stereo */
            if (s->stereo & (0x10u << i))
                left += p->level[out.att[i]];
        }
        for (unsigned i = 0; i < 4; i++) {
            if (s->stereo & (1u << i))
                right += p->level[out.att[i]];
        }
        /* coverage: sms/modes snd.gg */
        out.left = left / 4.0;
        out.right = right / 4.0;
    } else {
        double mono = 0.0;
        for (unsigned i = 0; i < 4; i++)
            mono += p->level[out.att[i]];
        out.left = mono / 4.0;
        out.right = out.left;
    }

    s->samples++;
    if (p->count == SMS_PSG_BUF) {
        p->head = (p->head + 1) % SMS_PSG_BUF;
        p->count--;
        p->dropped++;
    }
    p->buf[(p->head + p->count) % SMS_PSG_BUF] = out;
    p->count++;
}

static uint16_t noise_seed(const sms_psg_state *s)
{
    return s->variant == SMS_PSG_TI ? 0x4000u : 0x8000u;
}

void sms_psg_reset(sms_psg *p, bool game_gear)
{
    sms_psg_reset_variant(p, game_gear, SMS_PSG_SEGA);
}

void sms_psg_reset_variant(sms_psg *p, bool game_gear, sms_psg_variant variant)
{
    memset(&p->s, 0, sizeof p->s);
    p->s.tone[0].volume = 15;
    p->s.tone[1].volume = 15;
    p->s.tone[2].volume = 15;
    p->s.noise.volume = 15;
    p->s.variant = (uint8_t)variant;
    p->s.noise.lfsr = noise_seed(&p->s);
    p->s.stereo = 0xFF;
    p->s.game_gear = game_gear;
    for (unsigned i = 0; i < 15; i++)
        /* coverage: sms/modes snd.pwm */
        p->level[i] = pow(2.0, (double)i * -2.0 / 6.0);
    p->level[15] = 0.0;
    p->head = 0;
    p->count = 0;
    p->dropped = 0;
}

void sms_psg_catch_up(sms_psg *p, uint64_t until)
{
    while ((p->s.samples + 1) * SMS_PSG_DIV <= until)
        make_sample(p);
}

static void noise_write(sms_psg_noise *n, uint8_t data, uint16_t seed)
{
    /* coverage: sms/registers psg:noise.ctrl */
    n->rate = data & 3u;
    n->enable = (data >> 2) & 1u;
    /* coverage: sms/registers psg:lfsr */
    n->lfsr = seed;
}

void sms_psg_write(sms_psg *p, uint64_t time, uint8_t data)
{
    sms_psg_state *s = &p->s;
    sms_psg_catch_up(p, time);
    if (data & 0x80u) {
        s->latch_type = (data >> 4) & 1u;
        s->latch_channel = (data >> 5) & 3u;
        if (s->latch_type) {
            if (s->latch_channel == 3)
                /* coverage: sms/registers psg:noise.vol */
                s->noise.volume = data & 15u;
            else
                /* coverage: sms/registers psg:tone0.vol psg:tone1.vol psg:tone2.vol */
                s->tone[s->latch_channel].volume = data & 15u;
        } else if (s->latch_channel == 3) {
            noise_write(&s->noise, data, noise_seed(s));
        } else {
            /* coverage: sms/registers psg:tone1.freq */
            sms_psg_tone *t = &s->tone[s->latch_channel];
            /* coverage: sms/registers psg:tone0.freq */
            t->pitch = (uint16_t)((t->pitch & 0x3F0u) | (data & 15u));
            if (s->latch_channel == 2)
                /* coverage: sms/registers psg:tone2.freq */
                s->noise.pitch = t->pitch;
        }
    } else if (s->latch_type) {
        if (s->latch_channel == 3)
            s->noise.volume = data & 15u;
        else
            s->tone[s->latch_channel].volume = data & 15u;
    } else {
        if (s->latch_channel == 3) {
            noise_write(&s->noise, data, noise_seed(s));
        } else {
            sms_psg_tone *t = &s->tone[s->latch_channel];
            t->pitch = (uint16_t)((t->pitch & 0x00Fu) | ((data & 0x3Fu) << 4));
            if (s->latch_channel == 2)
                s->noise.pitch = t->pitch;
        }
    }
}

void sms_psg_stereo(sms_psg *p, uint64_t time, uint8_t data)
{
    sms_psg_catch_up(p, time);
    if (p->s.game_gear)
        p->s.stereo = data;
}

uint64_t sms_psg_next(const sms_psg *p)
{
    return (p->s.samples + 1) * SMS_PSG_DIV;
}

size_t sms_psg_drain(sms_psg *p, sms_psg_sample *out, size_t max)
{
    size_t n = p->count < max ? p->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = p->buf[(p->head + i) % SMS_PSG_BUF];
    p->head = (p->head + n) % SMS_PSG_BUF;
    p->count -= n;
    return n;
}

void sms_psg_save(const sms_psg *p, sms_psg_state *out)
{
    *out = p->s;
}

void sms_psg_restore(sms_psg *p, const sms_psg_state *in)
{
    p->s = *in;
    p->head = 0;
    p->count = 0;
}
