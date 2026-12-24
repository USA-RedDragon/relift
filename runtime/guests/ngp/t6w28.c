/**
 * @file t6w28.c
 * @brief The T6W28 and the console's PSG/DAC output, with catch-up timing.
 *
 * Ported from ares (component/audio/t6w28/t6w28.cpp and ngp/psg/psg.cpp),
 * with the per-sample thread replaced by a catch-up loop over the same sample
 * step. It carries this notice:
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
#include "t6w28.h"

#include <math.h>
#include <string.h>

static void tone_clock(ngp_t6w28_tone *t)
{
    if (t->counter == 0) {
        t->counter = t->pitch;
        t->output ^= 1u;
    } else {
        t->counter--;
    }
}

static void noise_clock(ngp_t6w28_noise *n)
{
    if (n->counter == 0) {
        static const uint16_t fixed[3] = {0x10, 0x20, 0x40};
        n->counter = n->rate < 3 ? fixed[n->rate] : n->pitch;
        n->flip ^= 1u;
        if (n->flip) {
            n->output = !(n->lfsr & 1u);
            unsigned tap = ((n->lfsr >> 2) & 1u) & n->enable;
            n->lfsr = (uint16_t)((((n->lfsr & 1u) ^ tap) << 14) | (n->lfsr >> 1));
        }
    } else {
        n->counter--;
    }
}

static void push(ngp_t6w28 *d, const ngp_t6w28_sample *out)
{
    if (d->count == NGP_T6W28_BUF) {
        d->head = (d->head + 1) % NGP_T6W28_BUF;
        d->count--;
        d->dropped++;
    }
    d->buf[(d->head + d->count) % NGP_T6W28_BUF] = *out;
    d->count++;
}

static void make_sample(ngp_t6w28 *d)
{
    ngp_t6w28_state *s = &d->s;
    ngp_t6w28_sample out = {{15, 15, 15, 15, 15, 15, 15, 15}, 0.0, 0.0};
    if (s->psg) {
        for (unsigned i = 0; i < 3; i++)
            tone_clock(&s->tone[i]);
        noise_clock(&s->noise);
        for (unsigned i = 0; i < 3; i++) {
            if (s->tone[i].output) {
                out.att[i] = s->tone[i].volume_left;
                out.att[4 + i] = s->tone[i].volume_right;
            }
        }
        if (s->noise.output) {
            out.att[3] = s->noise.volume_left;
            out.att[7] = s->noise.volume_right;
        }
        double left = 0.0;
        double right = 0.0;
        left += d->level[out.att[0]];
        left += d->level[out.att[1]];
        left += d->level[out.att[2]];
        left += d->level[out.att[3]];
        left /= 4.0;
        right += d->level[out.att[4]];
        right += d->level[out.att[5]];
        right += d->level[out.att[6]];
        right += d->level[out.att[7]];
        right /= 4.0;
        out.left = left;
        out.right = right;
    } else {
        out.left = s->dac_left / 255.0;
        out.right = s->dac_right / 255.0;
    }
    s->samples++;
    push(d, &out);
}

void ngp_t6w28_reset(ngp_t6w28 *d)
{
    memset(&d->s, 0, sizeof d->s);
    for (unsigned i = 0; i < 3; i++) {
        d->s.tone[i].volume_left = 15;
        d->s.tone[i].volume_right = 15;
    }
    d->s.noise.volume_left = 15;
    d->s.noise.volume_right = 15;
    d->s.noise.lfsr = 0x4000;
    for (unsigned i = 0; i < 15; i++)
        d->level[i] = pow(2.0, (double)i * -2.0 / 6.0);
    d->level[15] = 0.0;
    d->head = 0;
    d->count = 0;
    d->dropped = 0;
}

void ngp_t6w28_catch_up(ngp_t6w28 *d, uint64_t until)
{
    while ((d->s.samples + 1) * NGP_T6W28_DIV <= until)
        make_sample(d);
}

void ngp_t6w28_write_left(ngp_t6w28 *d, uint64_t time, uint8_t data)
{
    ngp_t6w28_state *s = &d->s;
    ngp_t6w28_catch_up(d, time);
    if (data & 0x80u) {
        s->latch_type = (data >> 4) & 1u;
        s->latch_channel = (data >> 5) & 3u;
        if (s->latch_type) {
            if (s->latch_channel == 3)
                s->noise.volume_left = data & 15u;
            else
                s->tone[s->latch_channel].volume_left = data & 15u;
        } else if (s->latch_channel < 3) {
            ngp_t6w28_tone *t = &s->tone[s->latch_channel];
            t->pitch = (uint16_t)((t->pitch & 0x3F0u) | (data & 15u));
        }
    } else if (!s->latch_type && s->latch_channel < 3) {
        ngp_t6w28_tone *t = &s->tone[s->latch_channel];
        t->pitch = (uint16_t)((t->pitch & 0x00Fu) | ((data & 0x3Fu) << 4));
    }
}

void ngp_t6w28_write_right(ngp_t6w28 *d, uint64_t time, uint8_t data)
{
    ngp_t6w28_state *s = &d->s;
    ngp_t6w28_catch_up(d, time);
    if (data & 0x80u) {
        s->latch_type = (data >> 4) & 1u;
        s->latch_channel = (data >> 5) & 3u;
        if (s->latch_type) {
            if (s->latch_channel == 3)
                s->noise.volume_right = data & 15u;
            else
                s->tone[s->latch_channel].volume_right = data & 15u;
        } else if (s->latch_channel == 2) {
            s->noise.pitch = (uint16_t)((s->noise.pitch & 0x3F0u) | (data & 15u));
        } else if (s->latch_channel == 3) {
            s->noise.rate = data & 3u;
            s->noise.enable = (data >> 2) & 1u;
            s->noise.lfsr = 0x4000;
        }
    } else if (!s->latch_type && s->latch_channel == 2) {
        s->noise.pitch = (uint16_t)((s->noise.pitch & 0x00Fu) | ((data & 0x3Fu) << 4));
    }
}

void ngp_t6w28_write_dac_left(ngp_t6w28 *d, uint64_t time, uint8_t data)
{
    ngp_t6w28_catch_up(d, time);
    d->s.dac_left = data;
}

void ngp_t6w28_write_dac_right(ngp_t6w28 *d, uint64_t time, uint8_t data)
{
    ngp_t6w28_catch_up(d, time);
    d->s.dac_right = data;
}

void ngp_t6w28_enable_psg(ngp_t6w28 *d, uint64_t time)
{
    ngp_t6w28_catch_up(d, time);
    d->s.psg = true;
}

void ngp_t6w28_enable_dac(ngp_t6w28 *d, uint64_t time)
{
    ngp_t6w28_catch_up(d, time);
    d->s.psg = false;
}

void ngp_t6w28_select(ngp_t6w28 *d, uint64_t time, uint8_t data)
{
    if (data == 0x55)
        ngp_t6w28_enable_psg(d, time);
    else if (data == 0xAA)
        ngp_t6w28_enable_dac(d, time);
}

uint64_t ngp_t6w28_next(const ngp_t6w28 *d)
{
    return (d->s.samples + 1) * NGP_T6W28_DIV;
}

size_t ngp_t6w28_drain(ngp_t6w28 *d, ngp_t6w28_sample *out, size_t max)
{
    size_t n = d->count < max ? d->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = d->buf[(d->head + i) % NGP_T6W28_BUF];
    d->head = (d->head + n) % NGP_T6W28_BUF;
    d->count -= n;
    return n;
}

void ngp_t6w28_save(const ngp_t6w28 *d, ngp_t6w28_state *out)
{
    *out = d->s;
}

void ngp_t6w28_restore(ngp_t6w28 *d, const ngp_t6w28_state *in)
{
    d->s = *in;
    d->head = 0;
    d->count = 0;
}
