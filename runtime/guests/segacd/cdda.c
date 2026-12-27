/**
 * @file cdda.c
 * @brief The CD-DA DAC: fader, ramp and output queue.
 *
 * Ported from ares (md/mcd/cdd-dac.cpp, io-internal.cpp). It carries this
 * notice:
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
#include "cdda.h"

#include <string.h>

void segacd_cdda_reset(segacd_cdda *d)
{
    memset(d, 0, sizeof *d);
    d->attenuator = 0x4000;
    d->attenuated = 0x4000;
}

/// coverage: segacd/modes cdda.fader cdda.deemphasis cdda.rate
void segacd_cdda_write_fader(segacd_cdda *d, uint16_t v)
{
    d->rate = v >> 1 & 1;
    uint8_t def = v >> 2 & 3;
    if (d->deemphasis != def) {
        memset(d->filter_state, 0, sizeof d->filter_state);
        memset(d->filter_input, 0, sizeof d->filter_input);
        d->deemphasis = def;
    }
    d->attenuator = (uint16_t)((d->attenuator & 0x3Fu) | (v & 0xFFC0u));
}

static int16_t scale(int16_t s, uint16_t k)
{
    int32_t v = (int32_t)s * (int32_t)k / 0x4000;
    v >>= 1;
    if (v > 32767)
        v = 32767;
    if (v < -32768)
        v = -32768;
    return (int16_t)v;
}

/** @brief Bilinear transform of the nominal IEC 60908 figure 1 playback response. */
static int16_t deemphasize(segacd_cdda *d, unsigned channel, int16_t x)
{
    static const unsigned rates[] = {0, 44100, 32000, 48000};
    double k = 0.0001 * rates[d->deemphasis];
    double y = ((k - 1) * d->filter_state[channel] + x + d->filter_input[channel]) / (k + 1);
    d->filter_input[channel] = x;
    d->filter_state[channel] = y;
    return (int16_t)(0.3 * x + 0.7 * y);
}

void segacd_cdda_frame(segacd_cdda *d, int16_t left, int16_t right)
{
    int16_t l = scale(left, d->attenuated);
    int16_t r = scale(right, d->attenuated);
    if (d->deemphasis) {
        l = deemphasize(d, 0, l);
        r = deemphasize(d, 1, r);
    }
    if (d->attenuated < d->attenuator)
        d->attenuated++;
    else if (d->attenuated > d->attenuator)
        d->attenuated--;
    if (d->count == SEGACD_CDDA_QUEUE) {
        d->dropped++;
        return;
    }
    uint32_t i = (d->head + d->count) % SEGACD_CDDA_QUEUE;
    d->queue[i * 2] = l;
    d->queue[i * 2 + 1] = r;
    d->count++;
}

/// coverage: segacd/modes cdda.output
size_t segacd_cdda_drain(segacd_cdda *d, int16_t *out, size_t max)
{
    size_t n = 0;
    while (n < max && d->count) {
        out[n * 2] = d->queue[d->head * 2];
        out[n * 2 + 1] = d->queue[d->head * 2 + 1];
        d->head = (d->head + 1) % SEGACD_CDDA_QUEUE;
        d->count--;
        n++;
    }
    return n;
}
