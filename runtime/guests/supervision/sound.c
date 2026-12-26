/**
 * @file sound.c
 * @brief The Supervision sound unit (sound.h). Relift's own code from the
 * public hardware notes.
 */
#include "sound.h"

#include <relift/abi_core.h>

#include <string.h>

static const uint8_t g_duty_eighths[4] = {1, 2, 4, 6};

void sv_sound_init(sv_sound *s, uint32_t rate, sv_sound_fetch *fetch, void *opaque)
{
    memset(s, 0, sizeof *s);
    s->rate = rate ? rate : SV_AUDIO_RATE;
    s->fetch = fetch;
    s->opaque = opaque;
    s->lfsr = 0x7FFFu;
    s->dma_fetched = -1;
}

uint32_t sv_square_period(const sv_square *q)
{
    uint32_t f = (uint32_t)(q->fhi & 7u) << 8 | q->flo;
    return 32u * (f + 1u);
}

uint32_t sv_noise_divisor(uint8_t f)
{
    f &= 15u;
    if (f >= 14u)
        return f == 14u ? 32768u : 65536u;
    return 8u << f;
}

uint8_t sv_lfsr_out(uint16_t lfsr, bool long_mode)
{
    return long_mode ? (uint8_t)((lfsr >> 14 ^ lfsr >> 13) & 1u) : (uint8_t)((lfsr >> 6 ^ lfsr >> 5) & 1u);
}

uint16_t sv_lfsr_step(uint16_t lfsr, bool long_mode)
{
    return (uint16_t)((lfsr << 1 | sv_lfsr_out(lfsr, long_mode)) & 0x7FFFu);
}

static uint64_t tick_after(uint64_t w) { return (w / SV_PRESCALER + 1u) * SV_PRESCALER; }

static uint64_t length_write(uint64_t stop_at, uint64_t w, uint8_t len)
{
    if (len)
        return tick_after(w) + (uint64_t)len * SV_PRESCALER;
    return w < stop_at ? tick_after(w) : stop_at;
}

static uint32_t half_period(const sv_square *q) { return sv_square_period(q) / 16u; }

static void square_reload(sv_square *q, uint64_t now)
{
    q->steps += (now - q->div_at) / half_period(q);
    q->div_at = now;
}

static uint8_t square_level(const sv_square *q, uint64_t now)
{
    bool on = (q->vol_duty & 0x40u) || now < q->stop_at;
    if (!on)
        return 0;
    uint64_t u = q->steps + (now - q->div_at) / half_period(q);
    uint32_t step = (uint32_t)(u >> 1) & 7u;
    return step < g_duty_eighths[q->vol_duty >> 4 & 3u] ? (uint8_t)(q->vol_duty & 15u) : 0u;
}

static void lfsr_to(sv_sound *s, uint64_t now)
{
    if (now <= s->lfsr_at)
        return;
    uint64_t div = sv_noise_divisor(s->noise_fv >> 4);
    uint64_t first = (s->lfsr_at / div + 1u) * div;
    bool long_mode = s->noise_ctl & 1u;
    if (first <= now) {
        uint64_t steps = (now - first) / div + 1u;
        uint64_t cycle = long_mode ? 32767u : 127u;
        if (steps > cycle)
            steps = steps % cycle + cycle;
        for (uint64_t i = 0; i < steps; i++)
            s->lfsr = sv_lfsr_step(s->lfsr, long_mode);
    }
    s->lfsr_at = now;
}

static uint8_t noise_level(sv_sound *s, uint64_t now)
{
    lfsr_to(s, now);
    bool on = (s->noise_ctl & 0x10u) && ((s->noise_ctl & 2u) || now < s->noise_stop_at);
    if (!on)
        return 0;
    return sv_lfsr_out(s->lfsr, s->noise_ctl & 1u) ? (uint8_t)(s->noise_fv & 15u) : 0u;
}

uint64_t sv_sound_dma_end(const sv_sound *s)
{
    if (!s->dma_on)
        return UINT64_MAX;
    return s->dma_start + (2u * (uint64_t)s->dma_bytes + 1u) * s->dma_period;
}

void sv_sound_dma_update(sv_sound *s, uint64_t now)
{
    uint64_t end = sv_sound_dma_end(s);
    if (end > now)
        return;
    s->dma_on = false;
    s->dma_irq = true;
    uint16_t addr = (uint16_t)(s->dma_addr + s->dma_bytes);
    s->dma_lo = (uint8_t)addr;
    s->dma_hi = (uint8_t)(addr >> 8);
    s->dma_len = 0;
}

static uint8_t dma_level(sv_sound *s, uint64_t now)
{
    if (!s->dma_on || now < s->dma_start + s->dma_period || now >= sv_sound_dma_end(s))
        return 0;
    uint64_t k = (now - s->dma_start) / s->dma_period - 1u;
    int64_t i = (int64_t)(k / 2u);
    if (i != s->dma_fetched) {
        s->dma_byte = s->fetch ? s->fetch(s->opaque, (uint16_t)(s->dma_addr + i), s->dma_ctl >> 4 & 7u) : 0;
        s->dma_fetched = i;
    }
    return k & 1u ? (uint8_t)(s->dma_byte & 15u) : (uint8_t)(s->dma_byte >> 4);
}

static void dma_halt(sv_sound *s, uint64_t now)
{
    uint64_t p = s->dma_period;
    uint64_t got = now >= s->dma_start + p ? (now - s->dma_start - p) / (2u * p) + 1u : 0u;
    if (got > s->dma_bytes)
        got = s->dma_bytes;
    uint16_t addr = (uint16_t)(s->dma_addr + got);
    s->dma_lo = (uint8_t)addr;
    s->dma_hi = (uint8_t)(addr >> 8);
    s->dma_len = (uint8_t)((s->dma_bytes - got + 15u) / 16u);
    s->dma_on = false;
}

void sv_sound_level(sv_sound *s, uint64_t now, uint8_t *left, uint8_t *right)
{
    uint32_t l = square_level(&s->sq[1], now);
    uint32_t r = square_level(&s->sq[0], now);
    uint8_t n = noise_level(s, now);
    if (s->noise_ctl & 8u)
        l += n;
    if (s->noise_ctl & 4u)
        r += n;
    uint8_t d = dma_level(s, now);
    if (s->dma_ctl & 8u)
        l += d;
    if (s->dma_ctl & 4u)
        r += d;
    *left = (uint8_t)(l > 15u ? 15u : l);
    *right = (uint8_t)(r > 15u ? 15u : r);
}

static uint64_t frame_clock(const sv_sound *s, uint64_t k) { return rl_muldiv64(k, SV_CLOCK_HZ, s->rate); }

static void push(sv_sound *s, int16_t l, int16_t r)
{
    if (s->len == SV_SOUND_HELD) {
        s->at = (s->at + 1u) % SV_SOUND_HELD;
        s->len--;
        s->dropped++;
    }
    size_t i = (s->at + s->len) % SV_SOUND_HELD;
    s->held[2 * i] = l;
    s->held[2 * i + 1] = r;
    s->len++;
}

void sv_sound_catch_up(sv_sound *s, uint64_t now)
{
    for (;;) {
        uint64_t c = frame_clock(s, s->frames);
        if (c >= now)
            break;
        uint8_t l, r;
        sv_sound_level(s, c, &l, &r);
        push(s, (int16_t)(l * SV_SOUND_SCALE), (int16_t)(r * SV_SOUND_SCALE));
        s->frames++;
    }
}

void sv_sound_write(sv_sound *s, uint64_t now, uint16_t reg, uint8_t v)
{
    sv_sound_catch_up(s, now);
    lfsr_to(s, now);
    sv_sound_dma_update(s, now);
    if (reg >= 0x202Cu && reg <= 0x202Eu)
        reg = (uint16_t)(reg - 4u);
    if (reg >= 0x2010u && reg <= 0x2017u) {
        sv_square *q = &s->sq[(reg - 0x2010u) >> 2];
        switch (reg & 3u) {
        case 0:
            square_reload(q, now);
            q->flo = v;
            break;
        case 1:
            square_reload(q, now);
            q->fhi = v;
            break;
        case 2:
            if ((v & 0x40u) && !(now + SV_PRESCALER < q->stop_at))
                square_reload(q, now);
            q->vol_duty = v;
            break;
        default:
            q->len = v;
            q->stop_at = length_write(q->stop_at, now, v);
            break;
        }
        return;
    }
    switch (reg) {
    case 0x2018u:
        s->dma_lo = v;
        break;
    case 0x2019u:
        s->dma_hi = v;
        break;
    case 0x201Au:
        s->dma_len = v;
        break;
    case 0x201Bu:
        s->dma_ctl = v;
        if (s->dma_on)
            s->dma_period = 256u << (v & 3u);
        break;
    case 0x201Cu:
        if (v & 0x80u) {
            s->dma_on = true;
            s->dma_start = now;
            s->dma_addr = (uint16_t)(s->dma_hi << 8 | s->dma_lo);
            s->dma_bytes = s->dma_len ? 16u * s->dma_len : 4096u;
            s->dma_period = 256u << (s->dma_ctl & 3u);
            s->dma_fetched = -1;
        } else if (s->dma_on) {
            dma_halt(s, now);
        }
        break;
    case 0x2028u:
        s->noise_fv = v;
        break;
    case 0x2029u:
        s->noise_len = v;
        s->noise_stop_at = length_write(s->noise_stop_at, now, v);
        break;
    case 0x202Au:
        s->noise_ctl = v;
        s->lfsr = 0x7FFFu;
        break;
    default:
        break;
    }
}

size_t sv_sound_take(sv_sound *s, uint64_t now, int16_t *out, size_t max)
{
    sv_sound_catch_up(s, now);
    size_t n = 0;
    while (n < max && s->len) {
        out[2 * n] = s->held[2 * s->at];
        out[2 * n + 1] = s->held[2 * s->at + 1];
        s->at = (s->at + 1u) % SV_SOUND_HELD;
        s->len--;
        n++;
    }
    return n;
}
