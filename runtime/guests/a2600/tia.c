/**
 * @file tia.c
 * @brief The TIA, run one color clock at a time behind the CPU.
 *
 * Ported from ares (a26/tia: tia.cpp, io.cpp, write-queue.cpp, timing.cpp,
 * objects.cpp, player.cpp, missile.cpp, ball.cpp, playfield.cpp,
 * priority.cpp, collision.cpp, trigger.cpp, audio.cpp; a26/video/color.cpp),
 * with the scheduler thread replaced by a catch-up loop over the same
 * per-clock step. The paddle inputs are relift's own digital charge model.
 * It carries this notice:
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
#include "tia.h"

#include <string.h>

/** @brief The loaded DAC output for the sum of both channels' codes, 0-30. */
static const uint16_t mix_level[31] = {
    0,     4228,  8192,  11916, 15420, 18724, 21845, 24797, 27594, 30247, 32768,
    35164, 37445, 39618, 41692, 43690, 45570, 47385, 49128, 50806, 52428, 53986,
    55491, 56939, 58340, 59692, 60996, 62254, 63470, 64646, 65535,
};

static int16_t position(const a2600_tia_state *s) { return (int16_t)(s->hcounter - s->hdelta); }

static bool hblank(const a2600_tia_state *s)
{
    int16_t p = position(s);
    return (s->extended_hblank && p < 76) || p < 68;
}

static uint8_t decode(uint8_t mode, int counter)
{
    if (counter == 156)
        return 1;
    if (counter == 12 && (mode == 1 || mode == 3))
        return 2;
    if (counter == 28 && (mode == 2 || mode == 3 || mode == 6))
        return mode == 3 ? 3 : 2;
    if (counter == 60 && (mode == 4 || mode == 6))
        return mode == 6 ? 3 : 2;
    return 0;
}

static uint8_t player_width(const a2600_tia_player *p) { return p->size == 5 ? 2 : p->size == 7 ? 4 : 1; }

static void player_set_divider(a2600_tia_player *p, uint8_t divider)
{
    p->divider = divider;
    p->trip = divider == 1 ? 0 : 1;
}

static void player_start(a2600_tia_player *p, uint8_t copy)
{
    p->copy = copy;
    p->rendering = true;
    p->sample = 0;
    p->render = -5;
}

static void player_reset(a2600_tia_player *p, uint8_t counter)
{
    p->counter = counter;
    if (p->rendering && p->render + 5 < 4)
        p->render = (int8_t)(-5 + (counter - 157));
}

static void player_latch(a2600_tia_player *p)
{
    p->output = false;
    if (!p->rendering || p->render < p->trip || p->sample > 7)
        return;
    unsigned bit = p->reflect ? p->sample : 7u - p->sample;
    p->output = (p->graphics[p->delay] >> bit) & 1;
}

static uint8_t player_missile_reset(const a2600_tia_player *p)
{
    int offset = p->divider == 1 ? 5 : p->divider == 2 ? 8 : 12;
    int c = p->counter - offset;
    if (c < 0)
        c += 160;
    return (uint8_t)c;
}

static void player_nusiz(a2600_tia_player *p, uint8_t size, bool hb)
{
    uint8_t old = p->size;
    p->size = size;
    p->divider_pending = player_width(p);

    int previous = p->counter ? p->counter - 1 : 159;
    if (!p->rendering) {
        uint8_t copy = decode(size, previous);
        if (copy)
            player_start(p, copy);
    } else if (size != old && p->render + 5 < 2) {
        int dc = p->counter - p->render - 6;
        if (dc < 0)
            dc += 160;
        if (!decode(size, dc))
            p->rendering = false;
    }

    if (p->divider_pending == p->divider)
        return;
    if (!p->rendering) {
        player_set_divider(p, p->divider_pending);
        return;
    }

    int delta = p->render + 5;
    if (p->divider == 1) {
        if (hb ? delta < 4 : delta < 3)
            player_set_divider(p, p->divider_pending);
        else
            p->divider_change = hb && delta >= 5 ? 0 : 1;
        return;
    }

    if (p->divider_pending == 1) {
        if (delta < (hb ? 4 : 3)) {
            player_set_divider(p, p->divider_pending);
        } else if (delta < (hb ? 6 : 5)) {
            player_set_divider(p, p->divider_pending);
            p->render--;
        } else {
            p->divider_change = hb ? 0 : 1;
        }
        return;
    }

    if (p->render < 1 || (hb && p->render % p->divider == 1))
        player_set_divider(p, p->divider_pending);
    else
        p->divider_change = (int8_t)(p->divider - (p->render - 1) % p->divider);
}

static bool player_clock(a2600_tia_player *p)
{
    player_latch(p);
    uint8_t copy = decode(p->size, p->counter);
    if (copy) {
        player_start(p, copy);
    } else if (p->rendering) {
        p->render++;
        if (p->divider == 1) {
            if (p->render > 0)
                p->sample++;
            if (p->render >= 0 && p->divider_change >= 0 && p->divider_change-- == 0)
                player_set_divider(p, p->divider_pending);
        } else {
            if (p->render > 1 && ((p->render - 1) & (p->divider - 1)) == 0)
                p->sample++;
            if (p->render > 0 && p->divider_change >= 0 && p->divider_change-- == 0)
                player_set_divider(p, p->divider_pending);
        }
        if (p->sample > 7)
            p->rendering = false;
    }
    if (++p->counter == 160)
        p->counter = 0;
    return p->rendering && p->sample == 4 && p->copy == 1;
}

static uint8_t missile_width(const a2600_tia_missile *m) { return (uint8_t)(1u << m->size); }

static void missile_start(a2600_tia_missile *m, uint8_t copy)
{
    m->copy = copy;
    m->rendering = true;
    m->render = -4;
}

static void missile_reset(a2600_tia_missile *m, uint8_t counter, bool hb)
{
    m->counter = counter;
    if (!m->rendering)
        return;
    if (m->render < 0) {
        m->render = (int8_t)(-4 + (counter - 157));
        return;
    }
    switch (missile_width(m)) {
    case 8:
        m->render = (int8_t)(counter - 157 + (m->render >= 4 ? 4 : 0));
        break;
    case 4:
        m->render = (int8_t)(counter - 157);
        break;
    case 2:
        if (hb)
            m->rendering = m->render > 1;
        else if (m->render == 0)
            m->render++;
        break;
    default:
        if (hb)
            m->rendering = m->render > 0;
        break;
    }
}

static void missile_nusiz(a2600_tia_missile *m, uint8_t data)
{
    m->copies = data & 7;
    m->size = (data >> 4) & 3;
    if (m->rendering && m->render >= missile_width(m))
        m->rendering = false;
}

static void missile_latch(a2600_tia_missile *m) { m->output = m->rendering && m->render >= 0 && m->enable && !m->locked; }

static void missile_clock(a2600_tia_missile *m, bool regular, uint8_t hcounter)
{
    uint8_t w = missile_width(m);
    bool visible = m->rendering && (m->render >= 0 || (m->moving && regular && m->render == -1 && w < 4 &&
                                                      ((hcounter + 1) & 3) == 3));
    m->output = visible && m->enable && !m->locked;

    uint8_t copy = decode(m->copies, m->counter);
    if (copy && !m->locked) {
        missile_start(m, copy);
    } else if (m->rendering) {
        if (m->render == -1) {
            m->width = w;
            if (m->moving && regular) {
                switch ((hcounter + 1) & 3) {
                case 2:
                    m->width = 0;
                    break;
                case 3:
                    m->width = w == 1 ? 2 : w;
                    if (w < 4)
                        m->render++;
                    break;
                default:
                    break;
                }
            }
        }
        if (++m->render >= (m->moving ? m->width : w))
            m->rendering = false;
    }
    if (++m->counter == 160)
        m->counter = 0;
}

static void ball_reset(a2600_tia_ball *b, uint8_t counter)
{
    b->counter = counter;
    b->rendering = true;
    b->render = (int8_t)(-4 + (counter - 157));
}

static void ball_latch(a2600_tia_ball *b) { b->output = b->rendering && b->render >= 0 && b->enable[b->delay]; }

static void ball_clock(a2600_tia_ball *b, bool regular)
{
    ball_latch(b);
    bool starfield = b->moving && regular;
    uint8_t w = (uint8_t)(1u << b->size);
    if (b->counter == 156) {
        b->rendering = true;
        b->render = -4;
        int delta = (b->counter + 160 - b->last_move_counter) % 4;
        if (starfield && delta == 3 && w < 4)
            b->render++;
        b->width = w;
        if (delta == 2)
            b->width = 0;
        if (delta == 3)
            b->width = w == 1 ? 2 : w;
    } else if (b->rendering && ++b->render >= (starfield ? b->width : w)) {
        b->rendering = false;
    }
    if (++b->counter == 160)
        b->counter = 0;
}

static void objects_clock(a2600_tia_state *s, bool hb, uint8_t hcounter)
{
    if (hb) {
        ball_latch(&s->ball);
        player_latch(&s->player[0]);
        player_latch(&s->player[1]);
        missile_latch(&s->missile[0]);
        missile_latch(&s->missile[1]);
        return;
    }
    ball_clock(&s->ball, true);
    bool reset[2];
    for (int n = 0; n < 2; n++)
        reset[n] = player_clock(&s->player[n]);
    for (int n = 0; n < 2; n++) {
        missile_clock(&s->missile[n], true, hcounter);
        if (reset[n] && s->missile[n].locked)
            s->missile[n].counter = player_missile_reset(&s->player[n]);
    }
}

static bool movement_active(const a2600_tia_state *s)
{
    return s->player[0].moving || s->player[1].moving || s->missile[0].moving || s->missile[1].moving ||
           s->ball.moving;
}

static void movement_clock(a2600_tia_state *s, unsigned phase, bool hb, uint8_t hcounter)
{
    bool late = !hb && hcounter >= 220;
    for (int n = 0; n < 2; n++) {
        a2600_tia_player *p = &s->player[n];
        if (!p->moving)
            continue;
        if (phase == (p->offset ^ 8u))
            p->moving = false;
        else if ((hb || late) && player_clock(p) && s->missile[n].locked)
            s->missile[n].counter = player_missile_reset(p);
    }
    for (int n = 0; n < 2; n++) {
        a2600_tia_missile *m = &s->missile[n];
        if (!m->moving)
            continue;
        if (phase == (m->offset ^ 8u))
            m->moving = false;
        else if (hb || late)
            missile_clock(m, false, hcounter);
    }
    s->ball.last_move_counter = s->ball.counter;
    if (s->ball.moving) {
        if (phase == (s->ball.offset ^ 8u))
            s->ball.moving = false;
        else if (hb || late)
            ball_clock(&s->ball, false);
    }
}

static void run_movement(a2600_tia_state *s, bool hb, uint8_t hcounter)
{
    if (!movement_active(s) || (hcounter & 3))
        return;
    unsigned phase = s->move_phase > 15 ? 0 : s->move_phase;
    movement_clock(s, phase, hb, hcounter);
    if (s->move_phase < 16)
        s->move_phase++;
}

static bool playfield_clock(a2600_tia_state *s, int x)
{
    if (x < 0 || x >= 160)
        return s->pf_pixel;
    if (x == 0 || x == 79)
        s->pf_mirror_active = s->pf_mirror;
    if ((x % 4) == 0) {
        int pos = x >> 2;
        int bit = (!s->pf_mirror_active || pos < 20) ? pos % 20 : 19 - (pos % 20);
        s->pf_pixel = (s->pf >> bit) & 1;
    }
    return s->pf_pixel;
}

static uint8_t resolve(const a2600_tia_state *s, bool pf, int x)
{
    bool bl = s->ball.output, p0 = s->player[0].output || s->missile[0].output;
    bool p1 = s->player[1].output || s->missile[1].output;
    if (s->pf_priority) {
        if (pf || bl)
            return s->color_pf;
        if (p0)
            return s->color_p[0];
        if (p1)
            return s->color_p[1];
        return s->color_bk;
    }
    if (p0)
        return s->color_p[0];
    if (s->score && pf)
        return s->color_p[x >= 80];
    if (p1)
        return s->color_p[1];
    if (pf || bl)
        return s->color_pf;
    return s->color_bk;
}

static void collide(a2600_tia_state *s, bool pf)
{
    if (s->vblank)
        return;
    bool bl = s->ball.output, p0 = s->player[0].output, p1 = s->player[1].output;
    bool m0 = s->missile[0].output, m1 = s->missile[1].output;
    uint16_t c = 0;
    c |= (m0 && p1) ? A2600_CX_M0P1 : 0;
    c |= (m0 && p0) ? A2600_CX_M0P0 : 0;
    c |= (m1 && p0) ? A2600_CX_M1P0 : 0;
    c |= (m1 && p1) ? A2600_CX_M1P1 : 0;
    c |= (p0 && pf) ? A2600_CX_P0PF : 0;
    c |= (p0 && bl) ? A2600_CX_P0BL : 0;
    c |= (p1 && pf) ? A2600_CX_P1PF : 0;
    c |= (p1 && bl) ? A2600_CX_P1BL : 0;
    c |= (m0 && pf) ? A2600_CX_M0PF : 0;
    c |= (m0 && bl) ? A2600_CX_M0BL : 0;
    c |= (m1 && pf) ? A2600_CX_M1PF : 0;
    c |= (m1 && bl) ? A2600_CX_M1BL : 0;
    c |= (bl && pf) ? A2600_CX_BLPF : 0;
    c |= (p0 && p1) ? A2600_CX_P0P1 : 0;
    c |= (m0 && m1) ? A2600_CX_M0M1 : 0;
    s->cx |= c;
}

static void channel_phase0(a2600_tia_channel *c)
{
    if (c->enable) {
        switch (c->control & 3) {
        case 0:
        case 1:
            c->pulse_paused = false;
            break;
        case 2:
            c->pulse_paused = ((c->noise >> 1) & 0xF) != 1;
            break;
        default:
            c->pulse_paused = !(c->noise & 1);
            break;
        }
        c->noise_feedback = (((c->noise >> 2) ^ c->noise) & 1) || c->noise == 0;
        if ((c->control & 3) == 0)
            c->noise_feedback = !((c->control >> 2) & 3) || !(c->noise || c->pulse != 0x0A) ||
                                ((c->pulse ^ c->noise) & 1);
    }
    c->enable = c->div == c->frequency;
    if (c->div == c->frequency || c->div == 0x1F) {
        c->div = 0;
        return;
    }
    c->div++;
}

static void channel_phase1(a2600_tia_channel *c)
{
    if (!c->enable)
        return;
    c->pulse_feedback = false;
    switch ((c->control >> 2) & 3) {
    case 0:
        c->pulse_feedback = c->pulse != 0x0A && (c->control & 7) && (((c->pulse >> 1) ^ c->pulse) & 1);
        break;
    case 1:
        c->pulse_feedback = !((c->pulse >> 3) & 1);
        break;
    case 2:
        c->pulse_feedback = !(c->noise & 1);
        break;
    default:
        c->pulse_feedback = !(((c->pulse >> 1) & 1) || !((c->pulse >> 1) & 7));
        break;
    }
    c->noise = (uint8_t)(c->noise >> 1);
    if (c->noise_feedback)
        c->noise |= 0x10;
    if (!c->pulse_paused) {
        c->pulse = (uint8_t)(~(c->pulse >> 1) & 7);
        if (c->pulse_feedback)
            c->pulse |= 8;
    }
}

static void push_sample(a2600_tia *t, uint16_t v)
{
    if (t->count == A2600_TIA_AUDIO_BUF) {
        t->head = (t->head + 1) % A2600_TIA_AUDIO_BUF;
        t->count--;
        t->dropped++;
    }
    t->audio[(t->head + t->count) % A2600_TIA_AUDIO_BUF] = v;
    t->count++;
}

static void audio_clock(a2600_tia *t)
{
    a2600_tia_state *s = &t->s;
    unsigned code = (s->ch[0].pulse & 1) * s->ch[0].volume + (s->ch[1].pulse & 1) * s->ch[1].volume;
    s->audio_sum += mix_level[code];
    s->audio_clocks++;
    if (s->audio_phase == 9 || s->audio_phase == 81) {
        channel_phase0(&s->ch[0]);
        channel_phase0(&s->ch[1]);
    }
    if (s->audio_phase == 37 || s->audio_phase == 149) {
        channel_phase1(&s->ch[0]);
        channel_phase1(&s->ch[1]);
        push_sample(t, (uint16_t)(s->audio_sum / s->audio_clocks));
        s->samples++;
        s->audio_sum = 0;
        s->audio_clocks = 0;
    }
    if (++s->audio_phase == A2600_TIA_LINE)
        s->audio_phase = 0;
}

static void put(a2600_tia *t, int x, uint8_t code)
{
    if (x >= 0 && x < (int)A2600_TIA_WIDTH && t->s.line < A2600_TIA_MAX_LINES)
        t->frame[t->s.line][x] = code;
}

static void grp(a2600_tia_state *s, int index, uint8_t data)
{
    s->player[index].graphics[0] = data;
    s->player[!index].graphics[1] = s->player[!index].graphics[0];
    if (index)
        s->ball.enable[1] = s->ball.enable[0];
}

static void commit(a2600_tia_state *s, uint8_t addr, uint8_t data)
{
    switch (addr) {
    case A2600_VBLANK:
        s->vblank = (data >> 1) & 1;
        break;
    case A2600_REFP0:
    case A2600_REFP1:
        s->player[addr - A2600_REFP0].reflect = (data >> 3) & 1;
        break;
    case A2600_PF0:
        s->pf = (s->pf & ~0xFu) | (data >> 4);
        break;
    case A2600_PF1:
        for (int n = 0; n < 8; n++)
            s->pf = (s->pf & ~(1u << (4 + n))) | ((uint32_t)((data >> (7 - n)) & 1) << (4 + n));
        break;
    case A2600_PF2:
        s->pf = (s->pf & ~0xFF000u) | ((uint32_t)data << 12);
        break;
    case A2600_GRP0:
    case A2600_GRP1:
        grp(s, addr - A2600_GRP0, data);
        break;
    case A2600_ENAM0:
    case A2600_ENAM1:
        s->missile[addr - A2600_ENAM0].enable = (data >> 1) & 1;
        break;
    case A2600_ENABL:
        s->ball.enable[0] = (data >> 1) & 1;
        break;
    case A2600_HMP0:
    case A2600_HMP1:
        s->player[addr - A2600_HMP0].offset = data >> 4;
        break;
    case A2600_HMM0:
    case A2600_HMM1:
        s->missile[addr - A2600_HMM0].offset = data >> 4;
        break;
    case A2600_HMBL:
        s->ball.offset = data >> 4;
        break;
    case A2600_HMOVE:
        s->move_phase = 0;
        for (int n = 0; n < 2; n++)
            s->player[n].moving = s->missile[n].moving = true;
        s->ball.moving = true;
        if (s->hcounter < A2600_TIA_HBLANK)
            s->extended_hblank = true;
        break;
    case A2600_HMCLR:
        for (int n = 0; n < 2; n++)
            s->player[n].offset = s->missile[n].offset = 0;
        s->ball.offset = 0;
        break;
    default:
        break;
    }
}

static void clock_writes(a2600_tia_state *s)
{
    for (int i = 0; i < 16; i++) {
        a2600_tia_pending *w = &s->writes[i];
        if (w->active && --w->delay == 0) {
            w->active = false;
            commit(s, w->addr, w->data);
        }
    }
}

static void queue(a2600_tia_state *s, uint8_t addr, uint8_t data, int8_t delay)
{
    for (int i = 0; i < 16; i++) {
        a2600_tia_pending *w = &s->writes[i];
        if (!w->active) {
            *w = (a2600_tia_pending){ true, addr, data, delay };
            return;
        }
    }
}

static void step(a2600_tia *t)
{
    a2600_tia_state *s = &t->s;
    clock_writes(s);
    int x = position(s) - (int)A2600_TIA_HBLANK;
    bool hb = hblank(s);
    run_movement(s, hb, s->hcounter);
    objects_clock(s, hb, s->hcounter);
    bool pf = playfield_clock(s, x);
    uint8_t code = resolve(s, pf, x);
    collide(s, s->pf_pixel);
    put(t, x, (hb || s->vblank) ? 0 : code);
    audio_clock(t);
    s->clock++;
    if (++s->hcounter < A2600_TIA_LINE)
        return;
    s->hcounter = 0;
    s->hdelta = 0;
    s->extended_hblank = false;
    s->pf_pixel = false;
    s->line++;
}

void a2600_tia_reset(a2600_tia *t)
{
    memset(t, 0, sizeof *t);
    for (int n = 0; n < 2; n++) {
        t->s.player[n].divider = 1;
        t->s.player[n].divider_pending = 1;
        t->s.player[n].divider_change = -1;
        t->s.trig_value[n] = true;
        t->s.trig_pin[n] = true;
    }
    t->s.ball.width = 1;
    for (int n = 0; n < 4; n++)
        t->s.paddle[n] = A2600_TIA_PADDLE_OPEN;
}

void a2600_tia_catch_up(a2600_tia *t, uint64_t until)
{
    while (t->s.clock < until)
        step(t);
}

static uint8_t reset_counter(const a2600_tia_state *s)
{
    if (!hblank(s))
        return 157;
    return position(s) >= 73 ? 158 : 159;
}

static void trig_sample(a2600_tia_state *s)
{
    if (!s->trig_latch)
        return;
    for (int n = 0; n < 2; n++)
        s->trig_value[n] = s->trig_value[n] && s->trig_pin[n];
}

uint32_t a2600_tia_write(a2600_tia *t, uint64_t time, uint8_t addr, uint8_t data)
{
    a2600_tia_catch_up(t, time);
    a2600_tia_state *s = &t->s;
    addr &= 0x3F;
    switch (addr) {
    case A2600_VSYNC: {
        bool on = (data >> 1) & 1;
        if (on && !s->vsync) {
            uint32_t lines = s->line < A2600_TIA_MAX_LINES ? s->line : A2600_TIA_MAX_LINES;
            memcpy(t->done, t->frame, sizeof t->frame);
            t->frame_lines = lines;
            s->frames++;
            s->line = 0;
        }
        s->vsync = on;
        break;
    }
    case A2600_VBLANK: {
        bool dump = (data >> 7) & 1;
        if (s->dumped && !dump)
            s->dump_end = time;
        s->dumped = dump;
        s->trig_latch = (data >> 6) & 1;
        if (!s->trig_latch)
            s->trig_value[0] = s->trig_value[1] = true;
        queue(s, addr, data, 1);
        break;
    }
    case A2600_WSYNC:
        return s->hcounter ? (A2600_TIA_LINE - s->hcounter + 2u) / 3u : 0;
    case A2600_RSYNC: {
        int x = position(s) - (int)A2600_TIA_HBLANK;
        for (int i = x < 0 ? 0 : x; i < (int)A2600_TIA_WIDTH; i++)
            put(t, i, s->vblank ? 0 : s->color_bk);
        s->hdelta = (int16_t)(225 - position(s));
        s->hcounter = 225;
        break;
    }
    case A2600_NUSIZ0:
    case A2600_NUSIZ1: {
        int n = addr - A2600_NUSIZ0;
        player_nusiz(&s->player[n], data & 7, hblank(s));
        missile_nusiz(&s->missile[n], data);
        break;
    }
    case A2600_COLUP0:
    case A2600_COLUP1:
        s->color_p[addr - A2600_COLUP0] = data >> 1;
        break;
    case A2600_COLUPF:
        s->color_pf = data >> 1;
        break;
    case A2600_COLUBK:
        s->color_bk = data >> 1;
        break;
    case A2600_CTRLPF:
        s->pf_mirror = data & 1;
        s->score = (data >> 1) & 1;
        s->pf_priority = (data >> 2) & 1;
        s->ball.size = (data >> 4) & 3;
        break;
    case A2600_REFP0:
    case A2600_REFP1:
    case A2600_ENAM0:
    case A2600_ENAM1:
    case A2600_ENABL:
        queue(s, addr, data, 1);
        break;
    case A2600_PF0:
    case A2600_PF1:
    case A2600_PF2:
    case A2600_GRP0:
    case A2600_GRP1:
    case A2600_HMP0:
    case A2600_HMP1:
    case A2600_HMM0:
    case A2600_HMM1:
    case A2600_HMBL:
    case A2600_HMCLR:
        queue(s, addr, data, 2);
        break;
    case A2600_HMOVE:
        queue(s, addr, data, 6);
        break;
    case A2600_RESP0:
    case A2600_RESP1:
        player_reset(&s->player[addr - A2600_RESP0], reset_counter(s));
        break;
    case A2600_RESM0:
    case A2600_RESM1:
        missile_reset(&s->missile[addr - A2600_RESM0], reset_counter(s), hblank(s));
        break;
    case A2600_RESBL:
        ball_reset(&s->ball, reset_counter(s));
        break;
    case A2600_AUDC0:
    case A2600_AUDC1:
        s->ch[addr - A2600_AUDC0].control = data & 0xF;
        break;
    case A2600_AUDF0:
    case A2600_AUDF1:
        s->ch[addr - A2600_AUDF0].frequency = data & 0x1F;
        break;
    case A2600_AUDV0:
    case A2600_AUDV1:
        s->ch[addr - A2600_AUDV0].volume = data & 0xF;
        break;
    case A2600_VDELP0:
    case A2600_VDELP1:
        s->player[addr - A2600_VDELP0].delay = data & 1;
        break;
    case A2600_VDELBL:
        s->ball.delay = data & 1;
        break;
    case A2600_RESMP0:
    case A2600_RESMP1:
        s->missile[addr - A2600_RESMP0].locked = (data >> 1) & 1;
        break;
    case A2600_CXCLR:
        s->cx = 0;
        break;
    default:
        break;
    }
    return 0;
}

static bool paddle(const a2600_tia_state *s, unsigned n)
{
    if (s->dumped || s->paddle[n] == A2600_TIA_PADDLE_OPEN)
        return false;
    return s->clock - s->dump_end >= s->paddle[n];
}

uint8_t a2600_tia_read(a2600_tia *t, uint64_t time, uint8_t addr, uint8_t bus)
{
    a2600_tia_catch_up(t, time);
    a2600_tia_state *s = &t->s;
    static const uint16_t cx_bits[8][2] = {
        { A2600_CX_M0P1, A2600_CX_M0P0 }, { A2600_CX_M1P0, A2600_CX_M1P1 }, { A2600_CX_P0PF, A2600_CX_P0BL },
        { A2600_CX_P1PF, A2600_CX_P1BL }, { A2600_CX_M0PF, A2600_CX_M0BL }, { A2600_CX_M1PF, A2600_CX_M1BL },
        { A2600_CX_BLPF, 0 },             { A2600_CX_P0P1, A2600_CX_M0M1 },
    };
    uint8_t data = bus & 0x3F;
    addr &= 0x0F;
    if (addr < 8)
        return (uint8_t)(data | ((s->cx & cx_bits[addr][0]) ? 0x80 : 0) |
                         ((cx_bits[addr][1] && (s->cx & cx_bits[addr][1])) ? 0x40 : 0));
    if (addr < A2600_INPT4)
        return (uint8_t)(data | (paddle(s, addr - A2600_INPT0) ? 0x80 : 0));
    if (addr <= A2600_INPT5) {
        unsigned n = addr - A2600_INPT4;
        trig_sample(s);
        bool v = s->trig_latch ? s->trig_value[n] : s->trig_pin[n];
        return (uint8_t)(data | (v ? 0x80 : 0));
    }
    return data;
}

void a2600_tia_set_trigger(a2600_tia *t, uint64_t time, unsigned index, bool pressed)
{
    a2600_tia_catch_up(t, time);
    t->s.trig_pin[index & 1] = !pressed;
    trig_sample(&t->s);
}

void a2600_tia_set_paddle(a2600_tia *t, uint64_t time, unsigned index, uint32_t charge)
{
    a2600_tia_catch_up(t, time);
    t->s.paddle[index & 3] = charge;
}

uint64_t a2600_tia_sample_end(uint64_t n) { return n / 2 * A2600_TIA_LINE + ((n & 1) ? 150u : 38u); }

size_t a2600_tia_drain(a2600_tia *t, uint16_t *out, size_t max)
{
    size_t n = 0;
    while (n < max && t->count) {
        out[n++] = t->audio[t->head];
        t->head = (t->head + 1) % A2600_TIA_AUDIO_BUF;
        t->count--;
    }
    return n;
}

static const uint32_t ntsc[128] = {
    0x000000, 0x404040, 0x6C6C6C, 0x909090, 0xB0B0B0, 0xC8C8C8, 0xDCDCDC, 0xECECEC, 0x444400, 0x646410, 0x848424,
    0xA0A034, 0xB8B840, 0xD0D050, 0xE8E85C, 0xFCFC68, 0x702800, 0x844414, 0x985C28, 0xAC784C, 0xBC8C4C, 0xCCA05C,
    0xDCB468, 0xECC878, 0x841800, 0x983418, 0xAC5030, 0xC06848, 0xD0805C, 0xE09470, 0xECA880, 0xFCBC94, 0x880000,
    0x9C2020, 0xB03C3C, 0xC05858, 0xD07070, 0xE08888, 0xECA0A0, 0xFCB4B4, 0x78005C, 0x8C2074, 0xA03C88, 0xB0589C,
    0xC070B0, 0xD084C0, 0xDC9CD0, 0xECB0E0, 0x480078, 0x602090, 0x783CA4, 0x8C58B8, 0xA070CC, 0xB484DC, 0xC49CEC,
    0xD4B0FC, 0x140084, 0x302098, 0x4C3CAC, 0x6858C0, 0x7C70D0, 0x9488E0, 0xA8A0EC, 0xBCB4FC, 0x000088, 0x1C209C,
    0x3840B0, 0x505CC0, 0x6874D0, 0x7C8CE0, 0x90A4EC, 0xA4B8FC, 0x00187C, 0x1C3890, 0x3854A8, 0x5070BC, 0x6888CC,
    0x7C9CDC, 0x90B4EC, 0xA4C8FC, 0x002C5C, 0x1C4C78, 0x386890, 0x5084AC, 0x689CC0, 0x7CB4D4, 0x90CCE8, 0xA4E0FC,
    0x003C2C, 0x1C5C48, 0x387C64, 0x509C80, 0x68B494, 0x7CD0AC, 0x90E4C0, 0xA4FCD4, 0x003C00, 0x205C20, 0x407C40,
    0x5C9C5C, 0x74B474, 0x8CD08C, 0xA4E4A4, 0xB8FCB8, 0x143800, 0x345C1C, 0x507C38, 0x6C9850, 0x84B468, 0x9CCC7C,
    0xB4E490, 0xC8FCA4, 0x2C3000, 0x4C501C, 0x687034, 0x848C4C, 0x9CA864, 0xB4C078, 0xCCD488, 0xE0EC9C, 0x442800,
    0x644818, 0x846830, 0xA08444, 0xB89C58, 0xD0B46C, 0xE8CC7C, 0xFCE08C,
};

static const uint32_t pal[128] = {
    0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC, 0x000000, 0x282828, 0x505050,
    0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC, 0x805800, 0x947020, 0xA8843C, 0xBC9C58, 0xCCAC70, 0xDCC084,
    0xECD09C, 0xFCE0B0, 0x445C00, 0x5C7820, 0x74903C, 0x8CAC58, 0xA0C070, 0xB0D484, 0xC4E89C, 0xD4FCB0, 0x703400,
    0x885020, 0xA0683C, 0xB48458, 0xC89870, 0xDCAC84, 0xECC09C, 0xFCD4B0, 0x006414, 0x208034, 0x3C9850, 0x58B06C,
    0x70C484, 0x84D89C, 0x9CE8B4, 0xB0FCC8, 0x700014, 0x882034, 0xA03C50, 0xB4586C, 0xC87084, 0xDC849C, 0xEC9CB4,
    0xFCB0C8, 0x005C5C, 0x207474, 0x3C8C8C, 0x58A4A4, 0x70B8B8, 0x84C8C8, 0x9CDCDC, 0xB0ECEC, 0x70005C, 0x842074,
    0x943C88, 0xA8589C, 0xB470B0, 0xC484C0, 0xD09CD0, 0xE0B0E0, 0x003C70, 0x1C5888, 0x3874A0, 0x508CB4, 0x68A4C8,
    0x7CB8DC, 0x90CCEC, 0xA4E0FC, 0x580070, 0x6C2088, 0x803CA0, 0x9458B4, 0xA470C8, 0xB484DC, 0xC49CEC, 0xD4B0FC,
    0x002070, 0x1C3C88, 0x3858A0, 0x5074B4, 0x6888C8, 0x7CA0DC, 0x90B4EC, 0xA4C8FC, 0x3C0080, 0x542094, 0x6C3CA8,
    0x8058BC, 0x9470CC, 0xA884DC, 0xB89CEC, 0xC8B0FC, 0x000088, 0x20209C, 0x3C3CB0, 0x5858C0, 0x7070D0, 0x8484E0,
    0x9C9CEC, 0xB0B0FC, 0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC, 0x000000,
    0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC,
};

static const uint32_t secam[8] = { 0x000000, 0x2121FF, 0xF03C79, 0xFF50FF, 0x7FFF00, 0x7FFFFF, 0xFFFF3F, 0xFFFFFF };

uint32_t a2600_tia_rgb(a2600_region region, uint8_t code)
{
    switch (region) {
    case A2600_PAL:
        return pal[code & 0x7F];
    case A2600_SECAM:
        return secam[code & 7];
    default:
        return ntsc[code & 0x7F];
    }
}

uint64_t a2600_clock_hz_numerator(a2600_region region) { return region == A2600_NTSC ? 315000000u : 3546894u; }

uint64_t a2600_clock_hz_denominator(a2600_region region) { return region == A2600_NTSC ? 88u : 1u; }
