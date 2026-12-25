/**
 * @file via6522.c
 * @brief The 6522 VIA, ported from MAME src/devices/machine/6522via.cpp
 * at commit a8572262e93dbc7125d34ba01ce05440044c5beb.
 *
 * MAME's timers become expiry times held in the state; the catch-up loop
 * fires them in time order, each at its own expiry, which is where MAME's
 * timer callbacks run. It carries this notice:
 *
 * Copyright (c) Peter Trauner, Mathis Rosenhauer
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#include "via6522.h"

#include <string.h>

#define CA1_LOW_TO_HIGH(c) ((c) & 0x01)
#define CB1_LOW_TO_HIGH(c) ((c) & 0x10)
#define CA2_INPUT(c) (!((c) & 0x08))
#define CA2_LOW_TO_HIGH(c) (((c) & 0x0c) == 0x04)
#define CA2_HIGH_TO_LOW(c) (((c) & 0x0c) == 0x00)
#define CA2_IND_IRQ(c) (((c) & 0x0a) == 0x02)
#define CA2_AUTO_HS(c) (((c) & 0x0c) == 0x08)
#define CA2_PULSE_OUTPUT(c) (((c) & 0x0e) == 0x0a)
#define CA2_FIX_OUTPUT(c) (((c) & 0x0c) == 0x0c)
#define CA2_OUTPUT_LEVEL(c) (((c) & 0x02) >> 1)
#define CB2_INPUT(c) (!((c) & 0x80))
#define CB2_LOW_TO_HIGH(c) (((c) & 0xc0) == 0x40)
#define CB2_HIGH_TO_LOW(c) (((c) & 0xc0) == 0x00)
#define CB2_IND_IRQ(c) (((c) & 0xa0) == 0x20)
#define CB2_AUTO_HS(c) (((c) & 0xc0) == 0x80)
#define CB2_PULSE_OUTPUT(c) (((c) & 0xe0) == 0xa0)
#define CB2_FIX_OUTPUT(c) (((c) & 0xc0) == 0xc0)
#define CB2_OUTPUT_LEVEL(c) (((c) & 0x20) >> 5)
#define PA_LATCH_ENABLE(c) ((c) & 0x01)
#define PB_LATCH_ENABLE(c) ((c) & 0x02)
#define SR_DISABLED(c) (!((c) & 0x1c))
#define SI_T2_CONTROL(c) (((c) & 0x1c) == 0x04)
#define SI_O2_CONTROL(c) (((c) & 0x1c) == 0x08)
#define SI_EXT_CONTROL(c) (((c) & 0x1c) == 0x0c)
#define SO_T2_RATE(c) (((c) & 0x1c) == 0x10)
#define SO_T2_CONTROL(c) (((c) & 0x1c) == 0x14)
#define SO_O2_CONTROL(c) (((c) & 0x1c) == 0x18)
#define SO_EXT_CONTROL(c) (((c) & 0x1c) == 0x1c)
#define T1_SET_PB7(c) ((c) & 0x80)
#define T1_CONTINUOUS(c) ((c) & 0x40)
#define T2_COUNT_PB6(c) ((c) & 0x20)

#define NEVER RL_VIA6522_NEVER
#define TIMER1_VALUE(s) ((uint32_t)((s)->t1ll + ((s)->t1lh << 8)))
#define TIMER2_VALUE(s) ((uint32_t)((s)->t2ll + ((s)->t2lh << 8)))

static uint64_t t2(const rl_via6522_state *s) { return s->now; }

static bool t2_shifter_clocked(uint8_t acr) { return ((acr & 0x0c) == 0x04) || ((acr & 0x1c) == 0x10); }

static void output_irq(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (s->ier & s->ifr & 0x7f) {
        if ((s->ifr & RL_VIA6522_INT_ANY) == 0) {
            s->ifr |= RL_VIA6522_INT_ANY;
            s->irq = true;
            if (v->out_irq)
                v->out_irq(v->ctx, t2(s), true);
        }
    } else if (s->ifr & RL_VIA6522_INT_ANY) {
        s->ifr &= (uint8_t)~RL_VIA6522_INT_ANY;
        s->irq = false;
        if (v->out_irq)
            v->out_irq(v->ctx, t2(s), false);
    }
}

static void set_int(rl_via6522 *v, uint8_t data)
{
    if (!(v->s.ifr & data)) {
        v->s.ifr |= data;
        output_irq(v);
    }
}

static void clear_int(rl_via6522 *v, uint8_t data)
{
    if (v->s.ifr & data) {
        v->s.ifr &= (uint8_t)~data;
        output_irq(v);
    }
}

static void clr_pa_int(rl_via6522 *v) { clear_int(v, RL_VIA6522_INT_CA1 | (!CA2_IND_IRQ(v->s.pcr) ? RL_VIA6522_INT_CA2 : 0)); }
static void clr_pb_int(rl_via6522 *v) { clear_int(v, RL_VIA6522_INT_CB1 | (!CB2_IND_IRQ(v->s.pcr) ? RL_VIA6522_INT_CB2 : 0)); }

static void set_ca2_out(rl_via6522 *v, bool level)
{
    v->s.out_ca2 = level;
    if (v->out_ca2)
        v->out_ca2(v->ctx, t2(&v->s), level);
}

static void set_cb1_out(rl_via6522 *v, bool level)
{
    v->s.out_cb1 = level;
    if (v->out_cb1)
        v->out_cb1(v->ctx, t2(&v->s), level);
}

static void set_cb2_out(rl_via6522 *v, bool level)
{
    v->s.out_cb2 = level;
    if (v->out_cb2)
        v->out_cb2(v->ctx, t2(&v->s), level);
}

static uint8_t input_pa(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    uint8_t in = v->read_a ? v->read_a(v->ctx, t2(s)) : s->in_a;
    return (uint8_t)((s->out_a & s->ddr_a) | (in & (uint8_t)~s->ddr_a));
}

static void output_pa(rl_via6522 *v, rl_via6522_cause cause)
{
    uint8_t pa = (uint8_t)((v->s.out_a & v->s.ddr_a) | (uint8_t)~v->s.ddr_a);
    if (v->out_a)
        v->out_a(v->ctx, t2(&v->s), pa, cause);
}

uint8_t rl_via6522_drive_b(const rl_via6522 *v)
{
    const rl_via6522_state *s = &v->s;
    uint8_t pb = (uint8_t)((s->out_b & s->ddr_b) | (uint8_t)~s->ddr_b);
    if (T1_SET_PB7(s->acr))
        pb = (uint8_t)((pb & 0x7f) | (s->t1_pb7 << 7));
    return pb;
}

static void output_pb(rl_via6522 *v, rl_via6522_cause cause)
{
    if (v->out_b)
        v->out_b(v->ctx, t2(&v->s), rl_via6522_drive_b(v), cause);
}

static uint8_t input_pb(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    uint8_t in = v->read_b ? v->read_b(v->ctx, t2(s)) : s->in_b;
    uint8_t pb = (uint8_t)((in & (uint8_t)~s->ddr_b) | (s->out_b & s->ddr_b));
    if (T1_SET_PB7(s->acr))
        pb = (uint8_t)((pb & 0x7f) | (s->t1_pb7 << 7));
    return pb;
}

uint8_t rl_via6522_pins_a(const rl_via6522 *v)
{
    return (uint8_t)((v->s.out_a & v->s.ddr_a) | (v->s.in_a & (uint8_t)~v->s.ddr_a));
}

static uint64_t clocks_since(const rl_via6522_state *s, uint64_t start) { return s->now - start; }

static uint16_t get_counter1_value(const rl_via6522_state *s)
{
    if (s->t1_active && s->t1_expire <= s->now)
        return 0;
    uint32_t period = TIMER1_VALUE(s) + 2;
    uint64_t elapsed = clocks_since(s, s->time1);
    int64_t e = elapsed ? (int64_t)(elapsed - 1) : 0;
    int64_t v = (s->t1_value == 0xffff) ? -1 : (int64_t)s->t1_value;
    if (e <= v)
        return (uint16_t)(v - e);
    if (e == v + 1)
        return 0xffff;
    uint32_t phase = (uint32_t)((uint64_t)(e - v - 2) % period);
    return (phase <= TIMER1_VALUE(s)) ? (uint16_t)(TIMER1_VALUE(s) - phase) : 0xffff;
}

static void reanchor_counter1(rl_via6522_state *s)
{
    bool underflow_due = s->t1_active && s->t1_expire <= s->now;
    uint16_t value = underflow_due ? 0xffff : get_counter1_value(s);
    s->time1 = s->now - 1;
    s->t1_value = value;
}

static uint32_t t2_underflow_delay(const rl_via6522_state *s)
{
    if (!t2_shifter_clocked(s->acr))
        return TIMER2_VALUE(s) + 2;
    return (uint32_t)(s->t2_start & 0xff) + (uint32_t)(s->t2_start >> 8) * (s->t2ll + 2u) + 2;
}

static uint16_t get_counter2_value(const rl_via6522_state *s)
{
    if (T2_COUNT_PB6(s->acr))
        return (uint16_t)(s->t2cl | (s->t2ch << 8));
    if (t2_shifter_clocked(s->acr)) {
        uint32_t lo0 = s->t2_start & 0xff;
        uint32_t hi0 = s->t2_start >> 8;
        uint64_t elapsed = clocks_since(s, s->t2_load);
        uint64_t t = elapsed ? elapsed - 1 : 0;
        if (t <= lo0)
            return (uint16_t)((hi0 << 8) | (uint32_t)(lo0 - t));
        uint32_t period = s->t2ll + 2u;
        uint64_t since = t - (lo0 + 1);
        uint32_t hi = (hi0 - 1 - (uint32_t)(since / period)) & 0xff;
        uint32_t r = (uint32_t)(since % period);
        return (uint16_t)((hi << 8) | (r ? ((s->t2ll - (r - 1)) & 0xffu) : 0xffu));
    }
    if (s->t2_active && s->t2_expire != NEVER) {
        uint64_t remaining = s->t2_expire > s->now ? s->t2_expire - s->now : 0;
        return remaining ? (uint16_t)(remaining - 1) : 0;
    }
    return (uint16_t)(0x10000 - (clocks_since(s, s->time2) & 0xffff) - 1);
}

static void counter2_decrement(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (!T2_COUNT_PB6(s->acr))
        return;
    if (s->t2cl-- != 0)
        return;
    if (s->t2ch-- != 0)
        return;
    if (s->t2_active) {
        s->t2_active = false;
        set_int(v, RL_VIA6522_INT_T2);
    }
}

static bool shift_blocked(const rl_via6522_state *s)
{
    return s->shift_done && !(SO_T2_RATE(s->acr) || SI_EXT_CONTROL(s->acr) || SO_EXT_CONTROL(s->acr));
}

static bool shift_clock_level(const rl_via6522_state *s)
{
    return (SI_EXT_CONTROL(s->acr) || SO_EXT_CONTROL(s->acr) || SR_DISABLED(s->acr)) ? s->in_cb1 : s->out_cb1;
}

static void shift_out(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (!shift_clock_level(s)) {
        bool bit = (s->sr >> 7) & 1;
        s->sr = (uint8_t)((s->sr << 1) | bit);
        s->shift_counter = (s->shift_counter - 1) & 7;
        set_cb2_out(v, bit);
        if (s->shift_counter == 0 && SO_EXT_CONTROL(s->acr)) {
            s->shift_done = true;
            set_int(v, RL_VIA6522_INT_SR);
        }
    } else if (!SO_T2_RATE(s->acr)) {
        if (s->shift_counter == 0 && (SO_O2_CONTROL(s->acr) || SO_T2_CONTROL(s->acr))) {
            s->shift_done = true;
            set_int(v, RL_VIA6522_INT_SR);
        }
    }
}

static void shift_in(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (shift_clock_level(s)) {
        s->sr = (uint8_t)((s->sr << 1) | (s->in_cb2 & 1));
        s->shift_counter = (s->shift_counter - 1) & 7;
        if (s->shift_counter == 0 && !SR_DISABLED(s->acr)) {
            s->shift_done = true;
            if (SI_EXT_CONTROL(s->acr))
                set_int(v, RL_VIA6522_INT_SR);
            else
                s->shift_irq_expire = s->now + 1;
        }
    }
}

static void shift_tick(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (!shift_blocked(s)) {
        set_cb1_out(v, !s->out_cb1);
        if (SO_T2_RATE(s->acr) || SO_T2_CONTROL(s->acr) || SO_O2_CONTROL(s->acr))
            shift_out(v);
        else if (SI_T2_CONTROL(s->acr) || SI_O2_CONTROL(s->acr))
            shift_in(v);
    }
    if (SO_T2_RATE(s->acr) || SO_T2_CONTROL(s->acr) || SI_T2_CONTROL(s->acr))
        s->shift_expire = s->now + s->t2ll + 2u;
    else if ((SI_O2_CONTROL(s->acr) || SO_O2_CONTROL(s->acr)) && !s->shift_done)
        s->shift_expire = s->now + 1;
    else
        s->shift_expire = NEVER;
}

static void t1_tick(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    if (T1_CONTINUOUS(s->acr)) {
        if (T1_SET_PB7(s->acr))
            s->t1_pb7 = !s->t1_pb7;
        s->t1_expire = s->now + TIMER1_VALUE(s) + 2;
    } else {
        if (T1_SET_PB7(s->acr))
            s->t1_pb7 = !s->t1_pb7;
        s->t1_active = false;
        s->t1_expire = NEVER;
    }
    if (T1_SET_PB7(s->acr))
        output_pb(v, RL_VIA6522_CAUSE_TIMER);
    set_int(v, RL_VIA6522_INT_T1);
}

static void t2_tick(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    s->t2_active = false;
    s->t2_expire = NEVER;
    s->time2 = s->now;
    set_int(v, RL_VIA6522_INT_T2);
}

void rl_via6522_reset(rl_via6522 *v)
{
    rl_via6522_state *s = &v->s;
    memset(s, 0, sizeof *s);
    s->in_a = 0xff;
    s->in_b = 0xff;
    s->t1ll = 0xf3;
    s->t1lh = 0xb5;
    s->t2ll = 0xff;
    s->t2lh = 0xff;
    s->t1cl = s->t1ch = s->t2cl = s->t2ch = 0xff;
    s->shift_done = true;
    s->t2_start = 0xffff;
    s->out_ca2 = true;
    s->out_cb1 = true;
    s->out_cb2 = true;
    s->t1_pb7 = true;
    s->t1_expire = s->t2_expire = s->ca2_expire = s->cb2_expire = NEVER;
    s->shift_expire = s->shift_irq_expire = NEVER;
}

uint64_t rl_via6522_next_event(const rl_via6522 *v)
{
    const rl_via6522_state *s = &v->s;
    uint64_t m = s->t1_expire;
    if (s->t2_expire < m)
        m = s->t2_expire;
    if (s->ca2_expire < m)
        m = s->ca2_expire;
    if (s->cb2_expire < m)
        m = s->cb2_expire;
    if (s->shift_expire < m)
        m = s->shift_expire;
    if (s->shift_irq_expire < m)
        m = s->shift_irq_expire;
    return m;
}

void rl_via6522_catch_up(rl_via6522 *v, uint64_t until)
{
    rl_via6522_state *s = &v->s;
    uint64_t target = until;
    if (target < s->now)
        return;
    for (;;) {
        uint64_t m = s->t1_expire;
        int which = 0;
        if (s->t2_expire < m) { m = s->t2_expire; which = 1; }
        if (s->ca2_expire < m) { m = s->ca2_expire; which = 2; }
        if (s->cb2_expire < m) { m = s->cb2_expire; which = 3; }
        if (s->shift_expire < m) { m = s->shift_expire; which = 4; }
        if (s->shift_irq_expire < m) { m = s->shift_irq_expire; which = 5; }
        if (m == NEVER || m > target)
            break;
        if (m > s->now)
            s->now = m;
        switch (which) {
        case 0: t1_tick(v); break;
        case 1: t2_tick(v); break;
        case 2:
            s->ca2_expire = NEVER;
            set_ca2_out(v, true);
            break;
        case 3:
            s->cb2_expire = NEVER;
            set_cb2_out(v, true);
            break;
        case 4: shift_tick(v); break;
        default:
            s->shift_irq_expire = NEVER;
            set_int(v, RL_VIA6522_INT_SR);
            break;
        }
    }
    s->now = target;
}

static uint8_t do_read(rl_via6522 *v, uint8_t reg, bool fx)
{
    rl_via6522_state *s = &v->s;
    uint8_t val = 0;
    switch (reg & 0xf) {
    case RL_VIA6522_IRB:
        val = PB_LATCH_ENABLE(s->acr) ? s->latch_b : input_pb(v);
        if (fx)
            clr_pb_int(v);
        break;
    case RL_VIA6522_IRA:
        val = PA_LATCH_ENABLE(s->acr) ? s->latch_a : input_pa(v);
        if (fx) {
            clr_pa_int(v);
            if (s->out_ca2 && (CA2_PULSE_OUTPUT(s->pcr) || CA2_AUTO_HS(s->pcr)))
                set_ca2_out(v, false);
            if (CA2_PULSE_OUTPUT(s->pcr))
                s->ca2_expire = s->now + 1;
        }
        break;
    case RL_VIA6522_IRA_NH:
        val = PA_LATCH_ENABLE(s->acr) ? s->latch_a : input_pa(v);
        break;
    case RL_VIA6522_DDRB: val = s->ddr_b; break;
    case RL_VIA6522_DDRA: val = s->ddr_a; break;
    case RL_VIA6522_T1CL:
        if (fx)
            clear_int(v, RL_VIA6522_INT_T1);
        val = get_counter1_value(s) & 0xff;
        break;
    case RL_VIA6522_T1CH: val = get_counter1_value(s) >> 8; break;
    case RL_VIA6522_T1LL: val = s->t1ll; break;
    case RL_VIA6522_T1LH: val = s->t1lh; break;
    case RL_VIA6522_T2CL:
        if (fx)
            clear_int(v, RL_VIA6522_INT_T2);
        val = get_counter2_value(s) & 0xff;
        break;
    case RL_VIA6522_T2CH: val = get_counter2_value(s) >> 8; break;
    case RL_VIA6522_SR:
        val = s->sr;
        if (fx) {
            if (!(SI_EXT_CONTROL(s->acr) || SO_EXT_CONTROL(s->acr))) {
                if ((s->ifr & RL_VIA6522_INT_SR) || (s->shift_done && !SR_DISABLED(s->acr))) {
                    s->shift_counter = 8;
                    s->shift_done = false;
                }
            } else {
                s->shift_counter = 8;
                s->shift_done = false;
            }
            clear_int(v, RL_VIA6522_INT_SR);
            if (SI_O2_CONTROL(s->acr) || SO_O2_CONTROL(s->acr)) {
                if (s->shift_expire == NEVER)
                    s->shift_expire = s->now + 2;
            } else if (SI_T2_CONTROL(s->acr) || SO_T2_CONTROL(s->acr)) {
                if (s->shift_expire == NEVER)
                    s->shift_expire = s->now + s->t2ll + 2u;
            } else if (!SO_T2_RATE(s->acr)) {
                s->shift_expire = NEVER;
            }
        }
        break;
    case RL_VIA6522_PCR: val = s->pcr; break;
    case RL_VIA6522_ACR: val = s->acr; break;
    case RL_VIA6522_IER: val = s->ier | 0x80; break;
    case RL_VIA6522_IFR: val = s->ifr; break;
    }
    return val;
}

uint8_t rl_via6522_read(rl_via6522 *v, uint64_t time, uint8_t reg)
{
    rl_via6522_catch_up(v, time);
    return do_read(v, reg, true);
}

uint8_t rl_via6522_peek(rl_via6522 *v, uint64_t time, uint8_t reg)
{
    rl_via6522_catch_up(v, time);
    return do_read(v, reg, false);
}

void rl_via6522_write(rl_via6522 *v, uint64_t time, uint8_t reg, uint8_t data)
{
    rl_via6522_catch_up(v, time);
    rl_via6522_state *s = &v->s;
    switch (reg & 0xf) {
    case RL_VIA6522_IRB:
        s->out_b = data;
        if (s->ddr_b != 0)
            output_pb(v, RL_VIA6522_CAUSE_WRITE);
        clr_pb_int(v);
        if (s->out_cb2 && (CB2_PULSE_OUTPUT(s->pcr) || CB2_AUTO_HS(s->pcr)))
            set_cb2_out(v, false);
        if (CB2_PULSE_OUTPUT(s->pcr))
            s->cb2_expire = s->now + 1;
        break;
    case RL_VIA6522_IRA:
        s->out_a = data;
        if (s->ddr_a != 0)
            output_pa(v, RL_VIA6522_CAUSE_WRITE);
        clr_pa_int(v);
        if (s->out_ca2 && (CA2_PULSE_OUTPUT(s->pcr) || CA2_AUTO_HS(s->pcr)))
            set_ca2_out(v, false);
        if (CA2_PULSE_OUTPUT(s->pcr))
            s->ca2_expire = s->now + 1;
        break;
    case RL_VIA6522_IRA_NH:
        s->out_a = data;
        if (s->ddr_a != 0)
            output_pa(v, RL_VIA6522_CAUSE_WRITE);
        break;
    case RL_VIA6522_DDRB:
        if (data != s->ddr_b) {
            s->ddr_b = data;
            output_pb(v, RL_VIA6522_CAUSE_WRITE);
        }
        break;
    case RL_VIA6522_DDRA:
        if (s->ddr_a != data) {
            s->ddr_a = data;
            output_pa(v, RL_VIA6522_CAUSE_WRITE);
        }
        break;
    case RL_VIA6522_T1CL:
    case RL_VIA6522_T1LL:
        reanchor_counter1(s);
        s->t1ll = data;
        break;
    case RL_VIA6522_T1LH:
        reanchor_counter1(s);
        s->t1lh = data;
        clear_int(v, RL_VIA6522_INT_T1);
        break;
    case RL_VIA6522_T1CH:
        s->t1ch = s->t1lh = data;
        s->t1cl = s->t1ll;
        clear_int(v, RL_VIA6522_INT_T1);
        s->t1_pb7 = T1_SET_PB7(s->acr) ? false : true;
        if (T1_SET_PB7(s->acr))
            output_pb(v, RL_VIA6522_CAUSE_CONTROL);
        s->time1 = s->now;
        s->t1_value = (uint16_t)TIMER1_VALUE(s);
        s->t1_expire = s->now + TIMER1_VALUE(s) + 2;
        s->t1_active = true;
        break;
    case RL_VIA6522_T2CL: s->t2ll = data; break;
    case RL_VIA6522_T2CH:
        s->t2ch = s->t2lh = data;
        s->t2cl = s->t2ll;
        clear_int(v, RL_VIA6522_INT_T2);
        if (!T2_COUNT_PB6(s->acr)) {
            s->t2_start = (uint16_t)TIMER2_VALUE(s);
            s->t2_load = s->now;
            s->t2_expire = s->now + t2_underflow_delay(s);
            s->t2_active = true;
        } else {
            s->t2_expire = NEVER;
            s->t2_active = true;
            s->time2 = s->now;
        }
        break;
    case RL_VIA6522_SR:
        s->sr = data;
        s->shift_counter = 8;
        s->shift_done = SR_DISABLED(s->acr);
        clear_int(v, RL_VIA6522_INT_SR);
        if (SO_O2_CONTROL(s->acr) || SI_O2_CONTROL(s->acr)) {
            if (s->shift_expire == NEVER)
                s->shift_expire = s->now + 2;
        } else if (SO_T2_RATE(s->acr) || SO_T2_CONTROL(s->acr) || SI_T2_CONTROL(s->acr)) {
            if (s->shift_expire == NEVER)
                s->shift_expire = s->now + s->t2ll + 2u;
        } else {
            s->shift_expire = NEVER;
        }
        break;
    case RL_VIA6522_PCR:
        s->pcr = data;
        if (CA2_FIX_OUTPUT(data) && s->out_ca2 != (bool)CA2_OUTPUT_LEVEL(data))
            set_ca2_out(v, CA2_OUTPUT_LEVEL(data));
        if (CB2_FIX_OUTPUT(data) && s->out_cb2 != (bool)CB2_OUTPUT_LEVEL(data))
            set_cb2_out(v, CB2_OUTPUT_LEVEL(data));
        break;
    case RL_VIA6522_ACR: {
        uint16_t counter2 = get_counter2_value(s);
        bool t2_was_pb6 = T2_COUNT_PB6(s->acr) != 0;
        if (!PA_LATCH_ENABLE(s->acr) && PA_LATCH_ENABLE(data))
            s->latch_a = input_pa(v);
        if (!PB_LATCH_ENABLE(s->acr) && PB_LATCH_ENABLE(data))
            s->latch_b = input_pb(v);
        s->acr = data;
        output_pb(v, RL_VIA6522_CAUSE_CONTROL);
        if (SR_DISABLED(s->acr) || SI_EXT_CONTROL(s->acr) || SO_EXT_CONTROL(s->acr)) {
            s->shift_expire = NEVER;
            if (SR_DISABLED(s->acr) && !s->out_cb1)
                set_cb1_out(v, true);
        } else if ((SO_T2_RATE(s->acr) || SO_T2_CONTROL(s->acr) || SI_T2_CONTROL(s->acr)) && s->shift_expire == NEVER) {
            s->shift_expire = s->now + (counter2 & 0xff) + 3u;
        }
        if ((T2_COUNT_PB6(s->acr) != 0) != t2_was_pb6) {
            if (T2_COUNT_PB6(s->acr)) {
                counter2 = (uint16_t)(counter2 - 1);
                s->t2cl = counter2 & 0xff;
                s->t2ch = counter2 >> 8;
                s->t2_expire = NEVER;
            } else if (s->t2_active) {
                s->t2_expire = s->now + counter2 + 2u;
            } else {
                s->time2 = s->now - (0xfffeu - counter2);
            }
        }
        if (SI_T2_CONTROL(s->acr) || SI_O2_CONTROL(s->acr) || SI_EXT_CONTROL(s->acr))
            set_cb2_out(v, true);
        break;
    }
    case RL_VIA6522_IER:
        if (data & 0x80)
            s->ier |= data & 0x7f;
        else
            s->ier &= (uint8_t)~(data & 0x7f);
        output_irq(v);
        break;
    case RL_VIA6522_IFR: clear_int(v, data & 0x7f); break;
    }
}

void rl_via6522_set_a(rl_via6522 *v, uint64_t time, uint8_t data)
{
    rl_via6522_catch_up(v, time);
    v->s.in_a = data;
}

void rl_via6522_set_a_line(rl_via6522 *v, uint64_t time, int line, bool level)
{
    rl_via6522_catch_up(v, time);
    if (level)
        v->s.in_a |= (uint8_t)(1u << line);
    else
        v->s.in_a &= (uint8_t)~(1u << line);
}

void rl_via6522_set_b(rl_via6522 *v, uint64_t time, uint8_t data)
{
    rl_via6522_catch_up(v, time);
    if (!(data & 0x40) && (v->s.in_b & 0x40))
        counter2_decrement(v);
    v->s.in_b = data;
}

void rl_via6522_set_b_line(rl_via6522 *v, uint64_t time, int line, bool level)
{
    rl_via6522_catch_up(v, time);
    if (level) {
        v->s.in_b |= (uint8_t)(1u << line);
    } else {
        if (line == 6 && (v->s.in_b & 0x40))
            counter2_decrement(v);
        v->s.in_b &= (uint8_t)~(1u << line);
    }
}

void rl_via6522_set_ca1(rl_via6522 *v, uint64_t time, bool level)
{
    rl_via6522_catch_up(v, time);
    rl_via6522_state *s = &v->s;
    if (s->in_ca1 == level)
        return;
    s->in_ca1 = level;
    if ((level && CA1_LOW_TO_HIGH(s->pcr)) || (!level && !CA1_LOW_TO_HIGH(s->pcr))) {
        if (PA_LATCH_ENABLE(s->acr))
            s->latch_a = input_pa(v);
        set_int(v, RL_VIA6522_INT_CA1);
        if (!s->out_ca2 && CA2_AUTO_HS(s->pcr))
            set_ca2_out(v, true);
    }
}

void rl_via6522_set_ca2(rl_via6522 *v, uint64_t time, bool level)
{
    rl_via6522_catch_up(v, time);
    rl_via6522_state *s = &v->s;
    if (s->in_ca2 == level)
        return;
    s->in_ca2 = level;
    if (CA2_INPUT(s->pcr) && ((level && CA2_LOW_TO_HIGH(s->pcr)) || (!level && CA2_HIGH_TO_LOW(s->pcr))))
        set_int(v, RL_VIA6522_INT_CA2);
}

void rl_via6522_set_cb1(rl_via6522 *v, uint64_t time, bool level)
{
    rl_via6522_catch_up(v, time);
    rl_via6522_state *s = &v->s;
    if (s->in_cb1 == level)
        return;
    s->in_cb1 = level;
    if ((level && CB1_LOW_TO_HIGH(s->pcr)) || (!level && !CB1_LOW_TO_HIGH(s->pcr))) {
        if (PB_LATCH_ENABLE(s->acr))
            s->latch_b = input_pb(v);
        set_int(v, RL_VIA6522_INT_CB1);
        if (!s->out_cb2 && CB2_AUTO_HS(s->pcr))
            set_cb2_out(v, true);
    }
    if (SO_EXT_CONTROL(s->acr))
        shift_out(v);
    else if (SI_EXT_CONTROL(s->acr) || SR_DISABLED(s->acr))
        shift_in(v);
}

void rl_via6522_set_cb2(rl_via6522 *v, uint64_t time, bool level)
{
    rl_via6522_catch_up(v, time);
    rl_via6522_state *s = &v->s;
    if (s->in_cb2 == level)
        return;
    s->in_cb2 = level;
    if (CB2_INPUT(s->pcr) && ((level && CB2_LOW_TO_HIGH(s->pcr)) || (!level && CB2_HIGH_TO_LOW(s->pcr))))
        set_int(v, RL_VIA6522_INT_CB2);
}

bool rl_via6522_irq(const rl_via6522 *v) { return v->s.irq; }

uint16_t rl_via6522_t1_value(rl_via6522 *v, uint64_t time)
{
    rl_via6522_catch_up(v, time);
    return get_counter1_value(&v->s);
}

uint16_t rl_via6522_t2_value(rl_via6522 *v, uint64_t time)
{
    rl_via6522_catch_up(v, time);
    return get_counter2_value(&v->s);
}

void rl_via6522_save(const rl_via6522 *v, rl_via6522_state *out) { *out = v->s; }

void rl_via6522_restore(rl_via6522 *v, const rl_via6522_state *in) { v->s = *in; }
