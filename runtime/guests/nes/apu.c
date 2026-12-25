/**
 * @file apu.c
 * @brief The 2A03's sound unit, with catch-up timing.
 *
 * Ported from ares (fc/apu/apu.cpp, length.cpp, envelope.cpp, sweep.cpp,
 * pulse.cpp, triangle.cpp, noise.cpp, dmc.cpp, framecounter.cpp and the DMC
 * DMA loop of fc/cpu/timing.cpp), with the per-cycle thread replaced by a
 * catch-up loop over the same cycle step. It carries this notice:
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
#include "apu.h"

#include <string.h>

static const uint8_t length_table[32] = {
    0x0a, 0xfe, 0x14, 0x02, 0x28, 0x04, 0x50, 0x06, 0xa0, 0x08, 0x3c, 0x0a, 0x0e, 0x0c, 0x1a, 0x0e,
    0x0c, 0x10, 0x18, 0x12, 0x30, 0x14, 0x60, 0x16, 0xc0, 0x18, 0x48, 0x1a, 0x10, 0x1c, 0x20, 0x1e,
};

static const uint16_t noise_period_ntsc[16] = {4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
static const uint16_t noise_period_pal[16] = {4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708, 944, 1890, 3778};
static const uint16_t dmc_period_ntsc[16] = {428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54};
static const uint16_t dmc_period_pal[16] = {398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50};

static const uint16_t frame_period_ntsc[2][6] = {
    {7457, 7456, 7458, 7457, 1, 1},
    {7457, 7456, 7458, 7458, 7452, 1},
};
static const uint16_t frame_period_pal[2][6] = {
    {8313, 8314, 8312, 8313, 1, 1},
    {8313, 8314, 8312, 8320, 8312, 1},
};

static const uint8_t duty_table[4][8] = {
    {0, 0, 0, 0, 0, 0, 0, 1},
    {0, 0, 0, 0, 0, 0, 1, 1},
    {0, 0, 0, 0, 1, 1, 1, 1},
    {1, 1, 1, 1, 1, 1, 0, 0},
};

static uint16_t pulse_dac[32];
static uint16_t tnd_dac[128][16][16];
static bool dac_ready;

static void build_dacs(void)
{
    if (dac_ready)
        return;
    for (uint32_t amp = 1; amp < 32; amp++)
        pulse_dac[amp] = (uint16_t)(32768.0 * 95.88 / (8128.0 / amp + 100.0));
    for (uint32_t d = 0; d < 128; d++)
        for (uint32_t t = 0; t < 16; t++)
            for (uint32_t n = 0; n < 16; n++) {
                if (d == 0 && t == 0 && n == 0)
                    tnd_dac[d][t][n] = 0;
                else
                    tnd_dac[d][t][n] = (uint16_t)(32768.0 * 159.79 / (100.0 + 1.0 / (t / 8227.0 + n / 12241.0 + d / 22638.0)));
            }
    dac_ready = true;
}

static void set_irq(rl_nes_apu *a)
{
    a->irq_line = (uint8_t)((a->frame.irq_pending & (a->frame.irq_inhibit ^ 1u)) | a->dmc.irq_pending);
}

static void dmc_request(rl_nes_apu *a)
{
    a->dmc_dma_pending = 1;
    a->dmc_dma_dummy_read = 0;
}

static void length_power(rl_nes_apu_length *l, bool reset, bool triangle)
{
    l->enable = 0;
    if (!reset || !triangle)
        memset(l, 0, sizeof *l);
}

static void length_main(rl_nes_apu_length *l)
{
    if (l->halt == 0 && l->counter)
        l->counter--;
    if (l->delay_halt) {
        l->delay_halt = 0;
        l->halt = l->new_halt;
    }
    if (l->delay_counter) {
        l->delay_counter = 0;
        if (l->counter == 0)
            l->counter = length_table[l->counter_index];
    }
}

static void length_set_enable(rl_nes_apu_length *l, uint8_t value)
{
    l->enable = value;
    if (!l->enable)
        l->counter = 0;
}

static void length_set_halt(rl_nes_apu_length *l, bool clocking, uint8_t value)
{
    if (!clocking) {
        l->halt = value;
    } else {
        l->delay_halt = 1;
        l->new_halt = value;
    }
}

static void length_set_counter(rl_nes_apu_length *l, bool clocking, uint8_t index)
{
    if (l->enable) {
        if (!clocking) {
            l->counter = length_table[index];
        } else {
            l->delay_counter = 1;
            l->counter_index = index;
        }
    }
}

static uint32_t envelope_volume(const rl_nes_apu_envelope *e)
{
    return e->use_speed_as_volume ? e->speed : e->decay_volume;
}

static void envelope_clock(rl_nes_apu_envelope *e)
{
    if (e->reload_decay) {
        e->reload_decay = 0;
        e->decay_volume = 0xf;
        e->decay_counter = (uint8_t)(e->speed + 1);
        return;
    }
    if ((uint8_t)(e->decay_counter - 1) == 0) {
        e->decay_counter = (uint8_t)(e->speed + 1);
        if (e->decay_volume || e->loop_mode)
            e->decay_volume = (uint8_t)((e->decay_volume - 1) & 0xf);
    } else {
        e->decay_counter--;
    }
}

static void sweep_power(rl_nes_apu_sweep *s)
{
    memset(s, 0, sizeof *s);
    s->counter = 1;
}

static bool sweep_check_period(const rl_nes_apu_sweep *s)
{
    if (s->pulse_period > 0x7ff)
        return false;
    if (s->decrement == 0) {
        if ((s->pulse_period + (s->pulse_period >> s->shift)) & 0x800)
            return false;
    }
    return true;
}

static void sweep_clock(rl_nes_apu_sweep *s, uint32_t channel)
{
    if ((uint8_t)(s->counter - 1) == 0) {
        s->counter = (uint8_t)(s->period + 1);
        if (s->enable && s->shift && s->pulse_period > 8) {
            int32_t delta = s->pulse_period >> s->shift;
            if (s->decrement) {
                s->pulse_period = (uint16_t)((s->pulse_period - delta) & 0x7ff);
                if (channel == 0)
                    s->pulse_period = (uint16_t)((s->pulse_period - 1) & 0x7ff);
            } else if ((s->pulse_period + delta) < 0x800) {
                s->pulse_period = (uint16_t)(s->pulse_period + delta);
            }
        }
    } else {
        s->counter--;
    }
    if (s->reload) {
        s->reload = 0;
        s->counter = (uint8_t)(s->period + 1);
    }
}

static uint8_t pulse_clock(rl_nes_apu_pulse *p)
{
    if (!sweep_check_period(&p->sweep))
        return 0;
    if (p->length.counter == 0)
        return 0;
    uint8_t result = duty_table[p->duty][p->duty_counter] ? (uint8_t)envelope_volume(&p->envelope) : 0;
    if (p->sweep.pulse_period < 0x008)
        result = 0;
    if ((uint16_t)(p->period_counter - 1) == 0) {
        p->period_counter = (uint16_t)((p->sweep.pulse_period + 1) * 2);
        p->duty_counter = (uint8_t)((p->duty_counter - 1) & 7);
    } else {
        p->period_counter--;
    }
    return result;
}

static void pulse_power(rl_nes_apu_pulse *p, bool reset)
{
    length_power(&p->length, reset, false);
    memset(&p->envelope, 0, sizeof p->envelope);
    sweep_power(&p->sweep);
    p->period_counter = 1;
    p->duty = 0;
    p->duty_counter = 0;
}

static void triangle_clock_linear(rl_nes_apu_triangle *t)
{
    if (t->reload_linear)
        t->linear_length_counter = t->linear_length;
    else if (t->linear_length_counter)
        t->linear_length_counter--;
    if (t->length.halt == 0)
        t->reload_linear = 0;
}

static uint8_t triangle_clock(rl_nes_apu_triangle *t)
{
    uint8_t result = t->step_counter & 0x0f;
    if ((t->step_counter & 0x10) == 0)
        result ^= 0x0f;
    if (t->length.counter == 0 || t->linear_length_counter == 0)
        return result;
    if ((uint16_t)(t->period_counter - 1) == 0) {
        t->step_counter = (uint8_t)((t->step_counter + 1) & 0x1f);
        t->period_counter = (uint16_t)(t->period + 1);
    } else {
        t->period_counter--;
    }
    return result;
}

static void triangle_power(rl_nes_apu_triangle *t, bool reset)
{
    length_power(&t->length, reset, true);
    t->period_counter = 1;
    t->linear_length = 0;
    t->period = 0;
    t->step_counter = 16;
    t->linear_length_counter = 0;
    t->reload_linear = 0;
}

static uint8_t noise_clock(rl_nes_apu *a)
{
    rl_nes_apu_noise *n = &a->noise;
    if (n->length.counter == 0)
        return 0;
    uint8_t result = (n->lfsr & 1) ? (uint8_t)envelope_volume(&n->envelope) : 0;
    if ((uint16_t)(n->period_counter - 1) == 0) {
        uint32_t feedback;
        if (n->short_mode)
            feedback = ((n->lfsr >> 0) & 1) ^ ((n->lfsr >> 6) & 1);
        else
            feedback = ((n->lfsr >> 0) & 1) ^ ((n->lfsr >> 1) & 1);
        n->lfsr = (uint16_t)(((n->lfsr >> 1) | (feedback << 14)) & 0x7fff);
        n->period_counter = a->pal ? noise_period_pal[n->period] : noise_period_ntsc[n->period];
    } else {
        n->period_counter--;
    }
    return result;
}

static void noise_power(rl_nes_apu_noise *n, bool reset)
{
    length_power(&n->length, reset, false);
    memset(&n->envelope, 0, sizeof n->envelope);
    n->period_counter = 1;
    n->period = 0;
    n->short_mode = 0;
    n->lfsr = 1;
}

static void dmc_start(rl_nes_apu *a)
{
    rl_nes_apu_dmc *d = &a->dmc;
    if (d->length_counter == 0) {
        d->read_address = (uint16_t)((0x4000 + (d->address_latch << 6)) & 0x7fff);
        d->length_counter = (uint16_t)((d->length_latch << 4) + 1);
        if (!d->dma_buffer_valid)
            d->dma_delay_counter = (d->period_counter & 1) ? 2 : 3;
    }
}

static uint8_t dmc_clock(rl_nes_apu *a)
{
    rl_nes_apu_dmc *d = &a->dmc;
    uint8_t result = d->dac_latch;
    if ((uint16_t)(d->period_counter - 1) == 0) {
        if (d->sample_valid) {
            int32_t delta = (int32_t)(((d->sample >> d->bit_counter) & 1) << 2) - 2;
            uint32_t data = (uint32_t)((int32_t)d->dac_latch + delta);
            if ((data & 0x80) == 0)
                d->dac_latch = (uint8_t)data;
        }
        d->bit_counter = (uint8_t)((d->bit_counter + 1) & 7);
        if (d->bit_counter == 0) {
            if (d->dma_buffer_valid) {
                d->sample_valid = 1;
                d->sample = d->dma_buffer;
                d->dma_buffer_valid = 0;
                if (d->length_counter > 0)
                    dmc_request(a);
            } else {
                d->sample_valid = 0;
            }
        }
        d->period_counter = a->pal ? dmc_period_pal[d->period] : dmc_period_ntsc[d->period];
    } else {
        d->period_counter--;
    }
    if (d->dma_delay_counter > 0 && --d->dma_delay_counter == 0)
        dmc_request(a);
    return result;
}

static void dmc_power(rl_nes_apu *a)
{
    rl_nes_apu_dmc *d = &a->dmc;
    d->length_counter = 0;
    d->period_counter = a->pal ? dmc_period_pal[0] : dmc_period_ntsc[0];
    d->irq_pending = 0;
    d->period = 0;
    d->irq_enable = 0;
    d->loop_mode = 0;
    d->dac_latch = 0;
    d->address_latch = 0;
    d->length_latch = 0;
    d->read_address = 0;
    d->bit_counter = 0;
    d->dma_buffer_valid = 0;
    d->dma_buffer = 0;
    d->sample_valid = 0;
    d->sample = 0;
}

static void dmc_set_dma_buffer(rl_nes_apu *a, uint8_t data)
{
    rl_nes_apu_dmc *d = &a->dmc;
    d->dma_buffer = data;
    d->dma_buffer_valid = 1;
    d->length_counter--;
    d->read_address = (uint16_t)((d->read_address + 1) & 0x7fff);
    if (d->length_counter == 0) {
        if (d->loop_mode) {
            d->read_address = (uint16_t)((0x4000 + (d->address_latch << 6)) & 0x7fff);
            d->length_counter = (uint16_t)((d->length_latch << 4) + 1);
        } else if (d->irq_enable) {
            d->irq_pending = 1;
            set_irq(a);
        }
    }
}

static void clock_quarter_frame(rl_nes_apu *a)
{
    envelope_clock(&a->pulse[0].envelope);
    envelope_clock(&a->pulse[1].envelope);
    triangle_clock_linear(&a->triangle);
    envelope_clock(&a->noise.envelope);
}

static void clock_half_frame(rl_nes_apu *a)
{
    length_main(&a->pulse[0].length);
    sweep_clock(&a->pulse[0].sweep, 0);
    length_main(&a->pulse[1].length);
    sweep_clock(&a->pulse[1].sweep, 1);
    length_main(&a->triangle.length);
    length_main(&a->noise.length);
    clock_quarter_frame(a);
}

static uint16_t frame_period(const rl_nes_apu *a)
{
    return a->pal ? frame_period_pal[a->frame.mode][a->frame.step] : frame_period_ntsc[a->frame.mode][a->frame.step];
}

static bool frame_length_clocking(const rl_nes_apu *a)
{
    return a->frame.counter == 1 && (a->frame.step == 1 || a->frame.step == 4);
}

static void frame_main(rl_nes_apu *a)
{
    rl_nes_apu_frame *f = &a->frame;
    f->counter = (uint16_t)(f->counter - 1);
    f->odd = !f->odd;
    if (!f->odd) {
        if (f->delay_irq) {
            f->delay_irq = 0;
            f->irq_pending = 0;
            set_irq(a);
        }
        if (f->delay_counter[0]) {
            f->step = 0;
            f->counter = frame_period(a);
            if (f->mode == 1)
                clock_half_frame(a);
        }
        f->delay_counter[0] = f->delay_counter[1];
        f->delay_counter[1] = 0;
    }
    if (f->counter != 0)
        return;
    switch (f->step) {
    case 0:
        f->step = 1;
        clock_quarter_frame(a);
        break;
    case 1:
        f->step = 2;
        clock_half_frame(a);
        break;
    case 2:
        f->step = 3;
        clock_quarter_frame(a);
        break;
    case 3:
        f->step = 4;
        if (f->mode == 0)
            f->irq_pending = 1;
        break;
    case 4:
        f->step = 5;
        clock_half_frame(a);
        if (f->mode == 0) {
            f->irq_pending = 1;
            set_irq(a);
        }
        break;
    case 5:
        f->step = 0;
        if (f->mode == 0) {
            f->irq_pending = (uint8_t)(f->irq_inhibit ^ 1u);
            set_irq(a);
        }
        break;
    }
    f->counter = frame_period(a);
}

static void frame_power(rl_nes_apu *a, bool reset)
{
    rl_nes_apu_frame *f = &a->frame;
    f->irq_inhibit = 0;
    if (!reset)
        f->mode = 0;
    f->irq_pending = 0;
    f->step = 0;
    f->counter = frame_period(a);
    f->odd = 1;
    f->delay_irq = 0;
    f->delay_counter[0] = 0;
    f->delay_counter[1] = 0;
}

static void power(rl_nes_apu *a, bool reset)
{
    build_dacs();
    pulse_power(&a->pulse[0], reset);
    pulse_power(&a->pulse[1], reset);
    triangle_power(&a->triangle, reset);
    noise_power(&a->noise, reset);
    dmc_power(a);
    frame_power(a, reset);
    set_irq(a);
}

void rl_nes_apu_init(rl_nes_apu *a, rl_nes_apu_region region)
{
    memset(a, 0, sizeof *a);
    a->pal = region == RL_NES_APU_PAL;
    power(a, false);
}

void rl_nes_apu_reset(rl_nes_apu *a)
{
    power(a, true);
}

void rl_nes_apu_set_sink(rl_nes_apu *a, rl_nes_apu_sink_fn sink, void *ctx)
{
    a->sink = sink;
    a->sink_ctx = ctx;
}

static void tick(rl_nes_apu *a)
{
    uint32_t pulse_out = (uint32_t)pulse_clock(&a->pulse[0]) + pulse_clock(&a->pulse[1]);
    uint32_t tri_out = triangle_clock(&a->triangle);
    uint32_t noise_out = noise_clock(a);
    uint32_t dmc_out = dmc_clock(a);
    frame_main(a);
    int32_t output = pulse_dac[pulse_out] + tnd_dac[dmc_out][tri_out][noise_out];
    if (output > 32767)
        output = 32767;
    a->cycle++;
    if (a->sink) {
        rl_nes_apu_sample s = {(uint8_t)pulse_out, (uint8_t)tri_out, (uint8_t)noise_out, (uint8_t)dmc_out, (int16_t)output};
        a->sink(a->sink_ctx, &s);
    }
}

void rl_nes_apu_run_to(rl_nes_apu *a, uint64_t cpu_cycle)
{
    while (a->cycle < cpu_cycle)
        tick(a);
}

void rl_nes_apu_write(rl_nes_apu *a, uint16_t address, uint8_t v, uint64_t cpu_cycle)
{
    rl_nes_apu_run_to(a, cpu_cycle);
    bool lc = frame_length_clocking(a);
    if (address >= 0x4000 && address <= 0x4007) {
        rl_nes_apu_pulse *p = &a->pulse[(address >> 2) & 1];
        switch (address & 3) {
        case 0:
            p->envelope.speed = v & 15;
            p->envelope.use_speed_as_volume = (v >> 4) & 1;
            p->envelope.loop_mode = (v >> 5) & 1;
            length_set_halt(&p->length, lc, (v >> 5) & 1);
            p->duty = v >> 6;
            break;
        case 1:
            p->sweep.shift = v & 7;
            p->sweep.decrement = (v >> 3) & 1;
            p->sweep.period = (v >> 4) & 7;
            p->sweep.enable = v >> 7;
            p->sweep.reload = 1;
            break;
        case 2:
            p->sweep.pulse_period = (uint16_t)((p->sweep.pulse_period & 0x700) | v);
            break;
        case 3:
            p->sweep.pulse_period = (uint16_t)((p->sweep.pulse_period & 0x0ff) | ((v & 7) << 8));
            p->duty_counter = 0;
            p->envelope.reload_decay = 1;
            length_set_counter(&p->length, lc, v >> 3);
            break;
        }
        return;
    }
    switch (address) {
    case 0x4008:
        a->triangle.linear_length = v & 0x7f;
        length_set_halt(&a->triangle.length, lc, v >> 7);
        break;
    case 0x400a:
        a->triangle.period = (uint16_t)((a->triangle.period & 0x700) | v);
        break;
    case 0x400b:
        a->triangle.period = (uint16_t)((a->triangle.period & 0x0ff) | ((v & 7) << 8));
        a->triangle.reload_linear = 1;
        length_set_counter(&a->triangle.length, lc, v >> 3);
        break;
    case 0x400c:
        a->noise.envelope.speed = v & 15;
        a->noise.envelope.use_speed_as_volume = (v >> 4) & 1;
        length_set_halt(&a->noise.length, lc, (v >> 5) & 1);
        a->noise.envelope.loop_mode = (v >> 5) & 1;
        break;
    case 0x400e:
        a->noise.period = v & 15;
        a->noise.short_mode = v >> 7;
        break;
    case 0x400f:
        a->noise.envelope.reload_decay = 1;
        length_set_counter(&a->noise.length, lc, v >> 3);
        break;
    case 0x4010:
        a->dmc.period = v & 15;
        a->dmc.loop_mode = (v >> 6) & 1;
        a->dmc.irq_enable = v >> 7;
        a->dmc.irq_pending = (uint8_t)(a->dmc.irq_pending && a->dmc.irq_enable && !a->dmc.loop_mode);
        set_irq(a);
        break;
    case 0x4011:
        a->dmc.dac_latch = v & 0x7f;
        break;
    case 0x4012:
        a->dmc.address_latch = v;
        break;
    case 0x4013:
        a->dmc.length_latch = v;
        break;
    case 0x4015:
        length_set_enable(&a->pulse[0].length, v & 1);
        length_set_enable(&a->pulse[1].length, (v >> 1) & 1);
        length_set_enable(&a->triangle.length, (v >> 2) & 1);
        length_set_enable(&a->noise.length, (v >> 3) & 1);
        if (((v >> 4) & 1) == 0)
            a->dmc.length_counter = 0;
        else
            dmc_start(a);
        a->dmc.irq_pending = 0;
        set_irq(a);
        break;
    case 0x4017:
        a->frame.mode = v >> 7;
        a->frame.delay_counter[1] = 1;
        a->frame.irq_inhibit = (v >> 6) & 1;
        if (a->frame.irq_inhibit) {
            a->frame.irq_pending = 0;
            set_irq(a);
        }
        break;
    }
}

uint8_t rl_nes_apu_read_status(rl_nes_apu *a, uint8_t open_bus, uint64_t cpu_cycle)
{
    rl_nes_apu_run_to(a, cpu_cycle);
    uint8_t d = open_bus & 0x20;
    d |= (uint8_t)((a->pulse[0].length.counter != 0) << 0);
    d |= (uint8_t)((a->pulse[1].length.counter != 0) << 1);
    d |= (uint8_t)((a->triangle.length.counter != 0) << 2);
    d |= (uint8_t)((a->noise.length.counter != 0) << 3);
    d |= (uint8_t)((a->dmc.length_counter != 0) << 4);
    d |= (uint8_t)(a->frame.irq_pending << 6);
    d |= (uint8_t)(a->dmc.irq_pending << 7);
    a->frame.delay_irq = 1;
    return d;
}

bool rl_nes_apu_irq_pending(const rl_nes_apu *a)
{
    return a->irq_line != 0;
}

bool rl_nes_apu_dmc_dma_pending(const rl_nes_apu *a)
{
    return a->dmc_dma_pending != 0;
}

uint16_t rl_nes_apu_dmc_dma_address(const rl_nes_apu *a)
{
    return (uint16_t)(0x8000 | a->dmc.read_address);
}

void rl_nes_apu_dmc_dma_fill(rl_nes_apu *a, uint8_t value)
{
    dmc_set_dma_buffer(a, value);
    a->dmc_dma_pending = 0;
}

uint32_t rl_nes_apu_dmc_dma(rl_nes_apu *a, uint64_t cpu_cycle, rl_nes_apu_fetch_fn fetch, void *ctx)
{
    rl_nes_apu_run_to(a, cpu_cycle);
    if (!a->dmc_dma_pending)
        return 0;
    uint64_t start = a->cycle;
    tick(a);
    while (a->dmc_dma_pending) {
        if (a->cycle & 1) {
            a->dmc_dma_dummy_read = 1;
            tick(a);
        } else if (a->dmc_dma_dummy_read) {
            uint8_t byte = fetch(ctx, rl_nes_apu_dmc_dma_address(a));
            tick(a);
            rl_nes_apu_dmc_dma_fill(a, byte);
        } else {
            a->dmc_dma_dummy_read = 1;
            tick(a);
        }
    }
    return (uint32_t)(a->cycle - start);
}
