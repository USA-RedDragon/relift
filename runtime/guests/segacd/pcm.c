/**
 * @file pcm.c
 * @brief The RF5C164 PCM chip, with catch-up timing.
 *
 * Ported from ares (md/mcd/pcm.cpp), with the per-sample thread step replaced
 * by a catch-up loop over the same 384-clock sample step. It carries this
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
#include "pcm.h"

#include <string.h>

/// coverage: segacd/modes pcm.channels pcm.loop pcm.sign pcm.limiter
static void make_sample(segacd_pcm *p)
{
    segacd_pcm_state *s = &p->s;
    int32_t left = 0;
    int32_t right = 0;
    if (s->enable) {
        for (unsigned i = 0; i < 8; i++) {
            segacd_pcm_channel *c = &s->ch[i];
            if (!c->enable) {
                continue;
            }
            int32_t data = s->ram[(c->address >> 11) & 0xFFFFu];
            if (data == 0xFF) {
                c->address = (uint32_t)c->loop << 11;
                data = s->ram[c->loop];
                if (data == 0xFF) {
                    continue;
                }
            } else {
                c->address = (c->address + c->step) & 0x7FFFFFFu;
            }
            data = (data & 0x80) ? (data & 0x7F) : -(data & 0x7F);
            left += (data * c->envelope * (int32_t)(c->pan & 15u)) >> 5;
            right += (data * c->envelope * (int32_t)(c->pan >> 4)) >> 5;
        }
    }
    left = left > 32767 ? 32767 : left < -32768 ? -32768 : left;
    right = right > 32767 ? 32767 : right < -32768 ? -32768 : right;
    left = (left >> 2) & ~15;
    right = (right >> 2) & ~15;

    segacd_pcm_sample out = {left / 32768.0, right / 32768.0};
    if (p->count == SEGACD_PCM_BUF) {
        p->head = (p->head + 1) % SEGACD_PCM_BUF;
        p->count--;
        p->dropped++;
    }
    p->buf[(p->head + p->count) % SEGACD_PCM_BUF] = out;
    p->count++;
    s->samples++;
}

void segacd_pcm_reset(segacd_pcm *p)
{
    memset(p, 0, sizeof *p);
    for (unsigned i = 0; i < 8; i++) {
        p->s.ch[i].pan = 0xFF;
    }
}

void segacd_pcm_catch_up(segacd_pcm *p, uint64_t until)
{
    while ((p->s.samples + 1) * SEGACD_PCM_DIV <= until) {
        make_sample(p);
    }
}

/// coverage: segacd/registers pcm:addr pcm:wave
/// coverage: segacd/modes pcm.bank
uint8_t segacd_pcm_read(segacd_pcm *p, uint32_t addr)
{
    if (!(addr & 1u)) {
        return 0xFF;
    }
    unsigned a = (addr & 0x3FFFu) >> 1;
    if (a >= 0x1000u) {
        return p->s.ram[((unsigned)p->s.bank << 12) | (a & 0xFFFu)];
    }
    if (a >= 0x10u && a <= 0x1Fu) {
        uint16_t off = (uint16_t)(p->s.ch[(a >> 1) & 7u].address >> 11);
        return (uint8_t)(off >> ((a & 1u) * 8u));
    }
    return 0xFF;
}

void segacd_pcm_write(segacd_pcm *p, uint32_t addr, uint8_t val)
{
    if (!(addr & 1u)) {
        return;
    }
    segacd_pcm_state *s = &p->s;
    unsigned a = (addr & 0x3FFFu) >> 1;
    if (a >= 0x1000u) {
        s->ram[((unsigned)s->bank << 12) | (a & 0xFFFu)] = val;
        return;
    }
    segacd_pcm_channel *c = &s->ch[s->channel];
    /// coverage:region segacd/registers kind=cases prefix=pcm:
    switch (a) {
    case 0:
        c->envelope = val;
        break;
    case 1:
        c->pan = val;
        break;
    case 2:
        c->step = (uint16_t)((c->step & 0xFF00u) | val);
        break;
    case 3:
        c->step = (uint16_t)((c->step & 0x00FFu) | ((unsigned)val << 8));
        break;
    case 4:
        c->loop = (uint16_t)((c->loop & 0xFF00u) | val);
        break;
    case 5:
        c->loop = (uint16_t)((c->loop & 0x00FFu) | ((unsigned)val << 8));
        break;
    case 6:
        c->start = val;
        if (!c->enable) {
            c->address = (uint32_t)val << 19;
        }
        break;
    case 7:
        if (val & 0x40u) {
            s->channel = val & 7u;
        } else {
            s->bank = val & 15u;
        }
        s->enable = (val >> 7) & 1u;
        break;
    case 8:
        for (unsigned i = 0; i < 8; i++) {
            s->ch[i].enable = !((val >> i) & 1u);
            if (!s->ch[i].enable) {
                s->ch[i].address = (uint32_t)s->ch[i].start << 19;
            }
        }
        break;
    default:
        break;
    }
    /// coverage:end
}

size_t segacd_pcm_drain(segacd_pcm *p, segacd_pcm_sample *out, size_t max)
{
    size_t n = p->count < max ? p->count : max;
    for (size_t i = 0; i < n; i++) {
        out[i] = p->buf[(p->head + i) % SEGACD_PCM_BUF];
    }
    p->head = (p->head + n) % SEGACD_PCM_BUF;
    p->count -= n;
    return n;
}

/// coverage: segacd/modes pcm.reset
void segacd_pcm_save(const segacd_pcm *p, segacd_pcm_state *out)
{
    *out = p->s;
}

void segacd_pcm_restore(segacd_pcm *p, const segacd_pcm_state *in)
{
    p->s = *in;
    p->head = 0;
    p->count = 0;
}
