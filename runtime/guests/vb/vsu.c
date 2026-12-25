/**
 * @file vsu.c
 * @brief The Virtual Boy's sound unit: register writes, the wave and noise
 * generators, the envelope, interval and frequency modification timers, and
 * the mixer with the host stream's high-pass (see vsu.h).
 */
#include "vsu.h"

#include <string.h>

#define CH5 4u
#define CH6 5u
#define HP_ALPHA 65465

static const uint8_t g_taps[8] = {14, 10, 13, 4, 8, 6, 9, 11};

static bool any_active(const vb_vsu *u)
{
    for (unsigned i = 0; i < 6; i++)
        if (u->ch[i].active)
            return true;
    return false;
}

static uint32_t envelope_len(const vb_vsu_chan *c) { return ((c->ev0 & 7u) + 1u) * VB_VSU_ENVELOPE_TICKS; }

static uint32_t frame_len(uint8_t swp)
{
    uint32_t unit = swp & 0x80u ? VB_VSU_SWEEP_SLOW_TICKS : VB_VSU_SWEEP_FAST_TICKS;
    uint32_t iv = (swp >> 4) & 7u;
    return iv ? iv * unit : unit;
}

static uint32_t period(const vb_vsu_chan *c, unsigned i) { return (i == 5u ? 10u : 1u) * (2048u - c->cur); }

static bool mod_on(const vb_vsu *u) { return (u->ch[CH5].ev1 & 0x40u) && ((u->swp >> 4) & 7u); }

static bool modulating(const vb_vsu *u) { return (u->ch[CH5].ev1 & 0x10u) != 0; }

static void mod_frame(vb_vsu *u)
{
    u->mod_elapsed = 0;
    u->mod_len = frame_len(u->swp);
}

static void start(vb_vsu *u, unsigned i)
{
    vb_vsu_chan *c = &u->ch[i];
    c->active = (c->intv & 0x80u) != 0;
    c->delay = period(c, i);
    c->pos = 0;
    c->env_left = envelope_len(c);
    c->left = ((c->intv & 0x1Fu) + 1u) * VB_VSU_INTERVAL_TICKS;
    if (i == CH5) {
        u->mod_pos = 0;
        u->mod_done = false;
        mod_frame(u);
    }
    if (i == CH6 && c->active)
        c->lfsr = 1;
}

void vb_vsu_reset(vb_vsu *u)
{
    memset(u, 0, sizeof *u);
    u->latch_left = VB_VSU_SAMPLE_TICKS;
}

uint8_t vb_vsu_read(const vb_vsu *u, uint32_t off) { return u->mem[off & 0x7FFu]; }

void vb_vsu_write(vb_vsu *u, uint32_t off, uint8_t v)
{
    off &= 0x7FFu;
    if (off & 3u)
        return;
    if (off < VB_VSU_MOD) {
        if (!any_active(u))
            u->mem[off] = v;
        return;
    }
    if (off < 0x300u) {
        if (!u->ch[CH5].active)
            u->mem[off] = v;
        return;
    }
    if (off < 0x400u)
        return;
    u->mem[off] = v;
    if (off == VB_VSU_SSTOP) {
        if (v & 1u)
            for (unsigned i = 0; i < 6; i++)
                u->ch[i].active = false;
        return;
    }
    if (off > VB_VSU_SSTOP)
        return;
    unsigned i = (off - 0x400u) >> 6;
    vb_vsu_chan *c = &u->ch[i];
    switch (off & 0x3Fu) {
    case VB_VSU_INT:
        c->intv = v;
        start(u, i);
        break;
    case VB_VSU_LRV: c->lrv = v; break;
    case VB_VSU_FQL:
        c->freq = (uint16_t)((c->freq & 0x700u) | v);
        c->cur = (uint16_t)((c->cur & 0x700u) | v);
        break;
    case VB_VSU_FQH:
        c->freq = (uint16_t)((c->freq & 0xFFu) | (uint16_t)(v & 7u) << 8);
        c->cur = (uint16_t)((c->cur & 0xFFu) | (uint16_t)(v & 7u) << 8);
        break;
    case VB_VSU_EV0:
        c->ev0 = v;
        c->env = v >> 4;
        break;
    case VB_VSU_EV1:
        c->ev1 = v;
        if (i == CH6)
            c->lfsr = 1;
        break;
    case VB_VSU_RAM: c->ram = v; break;
    case VB_VSU_SWP:
        if (i == CH5) {
            u->swp = v;
            uint32_t len = frame_len(v);
            if (len > u->mod_elapsed)
                u->mod_len = len;
        }
        break;
    default: break;
    }
}

static uint8_t sample_of(const vb_vsu *u, unsigned i)
{
    const vb_vsu_chan *c = &u->ch[i];
    if (!c->active)
        return 0;
    if (i == CH6)
        return u->noise_latch;
    unsigned w = c->ram & 7u;
    if (w > 4u)
        return 0;
    return u->mem[w * 0x80u + 4u * c->pos] & 0x3Fu;
}

static void step(vb_vsu_chan *c, unsigned i)
{
    if (i == CH6) {
        uint16_t tap = g_taps[(c->ev1 >> 4) & 7u];
        uint8_t bit = (uint8_t)(~((c->lfsr >> 7) ^ (c->lfsr >> tap)) & 1u);
        c->lfsr = (uint16_t)(((c->lfsr << 1) | bit) & 0x7FFFu);
    } else {
        c->pos = (uint8_t)((c->pos + 1u) & 31u);
    }
}

static void envelope(vb_vsu_chan *c)
{
    c->env_left = envelope_len(c);
    if (!(c->ev1 & 1u))
        return;
    bool repeat = (c->ev1 & 2u) != 0;
    if (c->ev0 & 8u) {
        if (c->env != 15u || repeat)
            c->env = (uint8_t)((c->env + 1u) & 15u);
    } else if (c->env || repeat) {
        c->env = (uint8_t)((c->env - 1u) & 15u);
    }
}

static void modulation(vb_vsu *u)
{
    vb_vsu_chan *c = &u->ch[CH5];
    if (mod_on(u) && modulating(u)) {
        if (!u->mod_done) {
            int8_t d = (int8_t)u->mem[VB_VSU_MOD + 4u * u->mod_pos];
            c->cur = (uint16_t)(((int32_t)c->freq + d) & 0x7FF);
            if (++u->mod_pos == 32u) {
                u->mod_pos = 0;
                if (!(c->ev1 & 0x20u))
                    u->mod_done = true;
            }
        }
    } else if (mod_on(u)) {
        uint32_t delta = (uint32_t)c->cur >> (u->swp & 7u);
        uint32_t next = u->swp & 0x08u ? c->cur + delta : c->cur - delta;
        if (next > 0x7FFu)
            c->active = false;
        else
            c->cur = (uint16_t)next;
    }
    mod_frame(u);
}

static void spend(vb_vsu *u, vb_vsu_chan *c, unsigned i, uint32_t d)
{
    if (i == CH6)
        u->latch_left -= d;
    c->env_left -= d;
    if (c->intv & 0x20u)
        c->left -= d;
    if (i == CH5)
        u->mod_elapsed += d;
}

static void chan_run(vb_vsu *u, unsigned i, uint32_t n)
{
    vb_vsu_chan *c = &u->ch[i];
    while (n && c->active) {
        uint32_t other = c->env_left;
        if (c->intv & 0x20u && c->left < other)
            other = c->left;
        if (i == CH5 && u->mod_len - u->mod_elapsed < other)
            other = u->mod_len - u->mod_elapsed;
        if (i == CH6 && u->latch_left < other)
            other = u->latch_left;
        if (other > n) {
            if (c->delay > n) {
                c->delay -= n;
            } else if (i != CH6) {
                uint32_t p = period(c, i), past = n - c->delay;
                c->pos = (uint8_t)((c->pos + 1u + past / p) & 31u);
                c->delay = p - past % p;
            } else {
                uint32_t left = n;
                while (c->delay <= left) {
                    left -= c->delay;
                    step(c, i);
                    c->delay = period(c, i);
                }
                c->delay -= left;
            }
            spend(u, c, i, n);
            return;
        }
        uint32_t d = c->delay < other ? c->delay : other;
        c->delay -= d;
        spend(u, c, i, d);
        n -= d;
        if (!c->delay) {
            step(c, i);
            c->delay = period(c, i);
        }
        if (i == CH6 && !u->latch_left) {
            u->noise_latch = c->lfsr & 1u ? 63u : 0u;
            u->latch_left = VB_VSU_SAMPLE_TICKS;
        }
        if (c->intv & 0x20u && !c->left) {
            c->active = false;
            return;
        }
        if (!c->env_left)
            envelope(c);
        if (i == CH5 && u->mod_elapsed == u->mod_len)
            modulation(u);
    }
}

static void chans_run(vb_vsu *u, uint64_t ticks)
{
    while (ticks) {
        uint32_t n = ticks > 0x40000000u ? 0x40000000u : (uint32_t)ticks;
        for (unsigned i = 0; i < 6; i++)
            chan_run(u, i, n);
        ticks -= n;
    }
}

static int32_t scale_q16(int64_t v)
{
    v *= HP_ALPHA;
    return (int32_t)(v >= 0 ? v / 65536 : -((-v + 65535) / 65536));
}

static int16_t clamp16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static void emit(vb_vsu *u)
{
    uint32_t sum[2] = {0, 0};
    for (unsigned i = 0; i < 6; i++) {
        const vb_vsu_chan *c = &u->ch[i];
        uint32_t s = sample_of(u, i);
        if (!s)
            continue;
        uint32_t lv[2] = {c->lrv >> 4, c->lrv & 15u};
        for (unsigned side = 0; side < 2; side++) {
            uint32_t amp = (lv[side] * c->env) >> 3;
            if (lv[side] && c->env)
                amp++;
            sum[side] += s * amp;
        }
    }
    int16_t out[2];
    for (unsigned side = 0; side < 2; side++) {
        u->raw[side] = (uint16_t)(sum[side] >> 4);
        int32_t x = (int32_t)u->raw[side] * 32;
        int32_t y = scale_q16((int64_t)u->hp_out[side] + x - u->hp_in[side]);
        u->hp_in[side] = x;
        u->hp_out[side] = y;
        out[side] = clamp16(y);
    }
    u->samples++;
    if (u->count == VB_VSU_BUFFER) {
        u->dropped++;
        return;
    }
    uint32_t at = (u->head + u->count) % VB_VSU_BUFFER;
    u->buf[2u * at] = out[0];
    u->buf[2u * at + 1u] = out[1];
    u->sums[2u * at] = (uint16_t)sum[0];
    u->sums[2u * at + 1u] = (uint16_t)sum[1];
    u->count++;
}

void vb_vsu_run(vb_vsu *u, uint64_t clocks)
{
    uint64_t total = u->acc + clocks;
    uint64_t end = u->tick + total / VB_VSU_TICK_CLOCKS;
    u->acc = (uint32_t)(total % VB_VSU_TICK_CLOCKS);
    while (u->next_sample < end) {
        chans_run(u, u->next_sample - u->tick);
        u->tick = u->next_sample;
        emit(u);
        u->next_sample += VB_VSU_SAMPLE_TICKS;
    }
    chans_run(u, end - u->tick);
    u->tick = end;
}

void vb_vsu_sample(vb_vsu *u) { vb_vsu_run(u, VB_VSU_CLOCKS); }

size_t vb_vsu_take(vb_vsu *u, int16_t *pcm, uint16_t *sums, size_t max)
{
    size_t n = 0;
    while (n < max && u->count) {
        pcm[2u * n] = u->buf[2u * u->head];
        pcm[2u * n + 1u] = u->buf[2u * u->head + 1u];
        if (sums) {
            sums[2u * n] = u->sums[2u * u->head];
            sums[2u * n + 1u] = u->sums[2u * u->head + 1u];
        }
        u->head = (u->head + 1u) % VB_VSU_BUFFER;
        u->count--;
        n++;
    }
    return n;
}
