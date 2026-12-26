/**
 * @file ngp.c
 * @brief The Neo Geo Pocket machine: memory map, internal I/O, the 8-bit
 * timers and prescaler, the interrupt sources, the ADC, the RTC, the
 * watchdog, the joypad, the Z80 side's bus and the wiring of the video and
 * sound chips.
 *
 * Ported from ares (ngp/cpu/cpu.cpp, io.cpp, interrupts.cpp, timers.cpp,
 * adc.cpp, rtc.cpp, watchdog.cpp, memory.cpp, ngp/apu/apu.cpp, memory.cpp,
 * ngp/system/controls.cpp), with the per-clock thread replaced by catch-up.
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
#include "ngp.h"

#include <string.h>

#define CHIP_MAX 0x200000u
#define Z80_STEP 515u

static void notify(ngp *m)
{
    if (m->on_irq)
        m->on_irq(m->user);
}

static void int_power(ngp_int *i, uint8_t vector)
{
    *i = (ngp_int){.vector = vector, .dma_allowed = true, .enable = true, .maskable = true, .edge_rising = true};
}

static const uint8_t vectors[NGP_INT_COUNT] = {
    [NGP_INTTC3] = 0x80, [NGP_INTTC2] = 0x7C, [NGP_INTTC1] = 0x78, [NGP_INTTC0] = 0x74, [NGP_INTAD] = 0x70,
    [NGP_INTTX1] = 0x6C, [NGP_INTRX1] = 0x68, [NGP_INTTX0] = 0x64, [NGP_INTRX0] = 0x60, [NGP_INTTR7] = 0x5C,
    [NGP_INTTR6] = 0x58, [NGP_INTTR5] = 0x54, [NGP_INTTR4] = 0x50, [NGP_INTT3] = 0x4C,  [NGP_INTT2] = 0x48,
    [NGP_INTT1] = 0x44,  [NGP_INTT0] = 0x40,  [NGP_INT7] = 0x38,   [NGP_INT6] = 0x34,   [NGP_INT5] = 0x30,
    [NGP_INT4] = 0x2C,   [NGP_INT0] = 0x28,   [NGP_INTWD] = 0x24,  [NGP_NMI] = 0x20,
};

static void ints_power(ngp *m)
{
    for (unsigned i = 0; i < NGP_INT_COUNT; i++)
        int_power(&m->ints[i], vectors[i]);
    ngp_int *n = &m->ints[NGP_NMI];
    n->enable = false;
    n->maskable = false;
    n->priority = 7;
    n->line = true;
    n->edge_rising = false;
    n->edge_falling = true;
    ngp_int *w = &m->ints[NGP_INTWD];
    w->dma_allowed = false;
    w->maskable = false;
    w->priority = 7;
    w->line = true;
    w->edge_falling = true;
    for (unsigned i = NGP_INTTC3; i <= NGP_INTTC0; i++)
        m->ints[i].dma_allowed = false;
}

ngp_int_id ngp_int_of(uint8_t vector)
{
    for (unsigned i = 0; i < NGP_INT_COUNT; i++)
        if (vectors[i] == vector)
            return (ngp_int_id)i;
    return NGP_INT_COUNT;
}

static void int_raise(ngp *m, ngp_int *i)
{
    if (!i->enable || i->line)
        return;
    i->line = true;
    if (i->pending || !(i->level_high || i->edge_rising))
        return;
    i->pending = true;
    notify(m);
}

static void int_lower(ngp *m, ngp_int *i)
{
    if (!i->enable || !i->line)
        return;
    i->line = false;
    if (i->pending || !(i->level_low || i->edge_falling))
        return;
    i->pending = true;
    notify(m);
}

void ngp_int_set(ngp *m, ngp_int_id id, bool line)
{
    if (line)
        int_raise(m, &m->ints[id]);
    else
        int_lower(m, &m->ints[id]);
}

void ngp_int_trigger(ngp *m, ngp_int_id id)
{
    if (m->ints[id].pending)
        return;
    m->ints[id].pending = true;
    notify(m);
}

void ngp_int_clear(ngp *m, ngp_int_id id)
{
    if (!m->ints[id].pending)
        return;
    m->ints[id].pending = false;
    notify(m);
}

static void int_priority(ngp *m, ngp_int_id id, uint8_t p)
{
    if (m->ints[id].priority == (p & 7u))
        return;
    m->ints[id].priority = p & 7u;
    notify(m);
}

static void int_enable(ngp *m, ngp_int_id id, bool e)
{
    if (m->ints[id].enable == e)
        return;
    m->ints[id].enable = e;
    notify(m);
}

unsigned ngp_pending(const ngp *m, ngp_request *out, unsigned max)
{
    unsigned n = 0;
    for (unsigned i = 0; i < NGP_INT_COUNT && n < max; i++) {
        const ngp_int *s = &m->ints[i];
        if (!s->enable || !s->pending)
            continue;
        out[n++] = (ngp_request){.vector = s->vector, .level = s->priority, .nmi = !s->maskable, .no_dma = !s->dma_allowed};
    }
    return n;
}

void ngp_ack(ngp *m, uint8_t vector)
{
    for (unsigned i = 0; i < NGP_INT_COUNT; i++) {
        ngp_int *s = &m->ints[i];
        if (s->vector != vector)
            continue;
        if (!s->line && !s->level_low)
            s->pending = false;
        if (s->line && !s->level_high)
            s->pending = false;
    }
    notify(m);
}

void ngp_dma_end(ngp *m, unsigned ch)
{
    static const ngp_int_id tc[4] = {NGP_INTTC0, NGP_INTTC1, NGP_INTTC2, NGP_INTTC3};
    m->dmav[ch & 3u] = 0;
    m->ints[tc[ch & 3u]].pending = true;
    notify(m);
}

static void set_to1(ngp *m, bool v) { m->to1 = v; }

static void set_to3(ngp *m, bool v, uint64_t now)
{
    if (m->to3 == v)
        return;
    m->to3 = v;
    if (v && !m->z80_irq) {
        m->z80_irq = true;
        if (m->z80.irq)
            m->z80.irq(m->z80.user, true, now);
    }
}

static void ff1_set(ngp *m, bool v)
{
    m->ff1.output = v;
    set_to1(m, v);
}

static void ff3_set(ngp *m, bool v, uint64_t now)
{
    m->ff3.output = v;
    set_to3(m, v, now);
}

static void clock_t1(ngp *m, uint64_t now);

static void clock_t0(ngp *m, uint64_t now)
{
    ngp_timer *t0 = &m->t[0], *t1 = &m->t[1];
    ngp_timer_pair *p = &m->t01;
    if (!t0->enable)
        return;
    if (p->mode == 0) {
        t0->counter++;
        if (t0->counter == t0->compare) {
            ngp_int_trigger(m, NGP_INTT0);
            t0->counter = 0;
            if (!m->ff1.source && m->ff1.invert)
                ff1_set(m, !m->ff1.output);
            if (t1->mode == 0)
                clock_t1(m, now);
        }
    } else if (p->mode == 1) {
        if (!++t0->counter)
            t1->counter++;
        if (t0->counter == t0->compare && t1->counter == t1->compare) {
            ngp_int_trigger(m, NGP_INTT1);
            t0->counter = 0;
            t1->counter = 0;
            if (m->ff1.invert)
                ff1_set(m, !m->ff1.output);
        }
    } else if (p->mode == 2) {
        t0->counter++;
        bool m0 = t0->counter == t0->compare, m1 = t0->counter == t1->compare;
        if ((m0 || m1) && m->ff1.invert)
            ff1_set(m, !m->ff1.output);
        if (m0)
            ngp_int_trigger(m, NGP_INTT0);
        if (m1) {
            ngp_int_trigger(m, NGP_INTT1);
            t0->counter = 0;
            if (p->buffer_enable)
                t0->compare = p->buffer;
        }
    } else {
        t0->counter++;
        if (p->pwm == 1)
            t0->counter &= 0x3Fu;
        if (p->pwm == 2)
            t0->counter &= 0x7Fu;
        if (t0->counter == t0->compare || t0->counter == 0) {
            ngp_int_trigger(m, NGP_INTT0);
            t0->counter = 0;
            if (p->buffer_enable)
                t0->compare = p->buffer;
            if (m->ff1.invert)
                ff1_set(m, !m->ff1.output);
        }
    }
}

static void clock_t1(ngp *m, uint64_t now)
{
    (void)now;
    ngp_timer *t1 = &m->t[1];
    if (!t1->enable)
        return;
    if (m->t01.mode == 0 || m->t01.mode == 3) {
        t1->counter++;
        if (t1->counter == t1->compare) {
            ngp_int_trigger(m, NGP_INTT1);
            t1->counter = 0;
            if (m->ff1.source && m->ff1.invert)
                ff1_set(m, !m->ff1.output);
        }
    }
}

static void clock_t3(ngp *m, uint64_t now);

static void clock_t2(ngp *m, uint64_t now)
{
    ngp_timer *t2 = &m->t[2], *t3 = &m->t[3];
    ngp_timer_pair *p = &m->t23;
    if (!t2->enable)
        return;
    if (p->mode == 0) {
        t2->counter++;
        if (t2->counter == t2->compare) {
            ngp_int_trigger(m, NGP_INTT2);
            t2->counter = 0;
            if (!m->ff3.source && m->ff3.invert)
                ff3_set(m, !m->ff3.output, now);
            if (t3->mode == 0)
                clock_t3(m, now);
        }
    } else if (p->mode == 1) {
        if (!++t2->counter)
            t3->counter++;
        if (t2->counter == t2->compare && t3->counter == t3->compare) {
            ngp_int_trigger(m, NGP_INTT3);
            t2->counter = 0;
            t3->counter = 0;
            if (m->ff3.invert)
                ff3_set(m, !m->ff3.output, now);
        }
    } else if (p->mode == 2) {
        t2->counter++;
        bool m2 = t2->counter == t2->compare, m3 = t2->counter == t3->compare;
        if ((m2 || m3) && m->ff3.invert)
            ff3_set(m, !m->ff3.output, now);
        if (m2)
            ngp_int_trigger(m, NGP_INTT2);
        if (m3) {
            ngp_int_trigger(m, NGP_INTT3);
            t3->counter = 0;
            if (p->buffer_enable)
                t2->compare = p->buffer;
        }
    } else {
        t2->counter++;
        if (p->pwm == 1)
            t2->counter &= 0x3Fu;
        if (p->pwm == 2)
            t2->counter &= 0x7Fu;
        if (t2->counter == t2->compare || t2->counter == 0) {
            ngp_int_trigger(m, NGP_INTT2);
            t2->counter = 0;
            if (p->buffer_enable)
                t2->compare = p->buffer;
            if (m->ff3.invert)
                ff3_set(m, !m->ff3.output, now);
        }
    }
}

static void clock_t3(ngp *m, uint64_t now)
{
    ngp_timer *t3 = &m->t[3];
    if (!t3->enable)
        return;
    if (m->t23.mode == 0 || m->t23.mode == 3) {
        t3->counter++;
        if (t3->counter == t3->compare) {
            ngp_int_trigger(m, NGP_INTT3);
            t3->counter = 0;
            if (m->ff3.source && m->ff3.invert)
                ff3_set(m, !m->ff3.output, now);
        }
    }
}

static void prescaler_edge(ngp *m, uint32_t latch, uint64_t now)
{
    uint32_t c = m->prescaler;
    if (m->t[0].mode == 1)
        clock_t0(m, now);
    if (m->t[1].mode == 1)
        clock_t1(m, now);
    if (m->t[2].mode == 1)
        clock_t2(m, now);
    if (m->t[3].mode == 1)
        clock_t3(m, now);
    if (!(latch >> 8 & 1u) || (c >> 8 & 1u))
        return;
    if (m->t[0].mode == 2)
        clock_t0(m, now);
    if (m->t[2].mode == 2)
        clock_t2(m, now);
    if (!(latch >> 10 & 1u) || (c >> 10 & 1u))
        return;
    if (m->t[0].mode == 3)
        clock_t0(m, now);
    if (m->t[1].mode == 2)
        clock_t1(m, now);
    if (m->t[2].mode == 3)
        clock_t2(m, now);
    if (m->t[3].mode == 2)
        clock_t3(m, now);
    if (!(latch >> 14 & 1u) || (c >> 14 & 1u))
        return;
    if (m->t[1].mode == 3)
        clock_t1(m, now);
    if (m->t[3].mode == 3)
        clock_t3(m, now);
}

static void prescaler_run(ngp *m, uint64_t from, uint64_t to)
{
    if (!m->prescaler_enable)
        return;
    while (from < to) {
        uint64_t d = 128u - (m->prescaler & 127u);
        if (to - from < d) {
            m->prescaler += (uint32_t)(to - from);
            return;
        }
        from += d;
        m->prescaler += (uint32_t)d;
        prescaler_edge(m, m->prescaler - 1u, from);
    }
}

static void adc_run(ngp *m, uint64_t clocks)
{
    while (m->adc.busy && clocks) {
        uint32_t period = m->adc.speed ? 320u : 160u;
        uint64_t need = period - m->adc.counter;
        if (clocks < need) {
            m->adc.counter += (uint32_t)clocks;
            return;
        }
        clocks -= need;
        m->adc.counter = 0;
        m->adc.result[m->adc.channel & 3u] = 1023;
        if (!m->adc.repeat)
            m->adc.busy = false;
        m->adc.end = true;
        ngp_int_trigger(m, NGP_INTAD);
    }
}

static uint8_t bcd_inc(uint8_t v)
{
    v++;
    if ((v & 0x0Fu) >= 0x0A)
        v = (uint8_t)(v + 6u);
    return v;
}

static uint8_t days_in_month(const ngp_rtc *r)
{
    switch (r->month) {
    case 0x02: return (r->year & 3u) == 0 ? 0x29 : 0x28;
    case 0x04:
    case 0x06:
    case 0x09:
    case 0x11: return 0x30;
    default: return 0x31;
    }
}

static void rtc_second(ngp_rtc *r)
{
    r->second = bcd_inc(r->second);
    if (r->second <= 0x59)
        return;
    r->second = 0;
    r->minute = bcd_inc(r->minute);
    if (r->minute <= 0x59)
        return;
    r->minute = 0;
    r->hour = bcd_inc(r->hour);
    if (r->hour <= 0x23)
        return;
    r->hour = 0;
    r->weekday = (uint8_t)((r->weekday + 1u) % 7u);
    r->day = bcd_inc(r->day);
    if (r->day <= days_in_month(r))
        return;
    r->day = 1;
    r->month = bcd_inc(r->month);
    if (r->month <= 0x12)
        return;
    r->month = 1;
    r->year = bcd_inc(r->year);
    if (r->year > 0x99)
        r->year = 0;
}

static void rtc_run(ngp *m, uint64_t clocks)
{
    m->rtc.counter += clocks;
    while (m->rtc.counter >= NGP_HZ) {
        m->rtc.counter -= NGP_HZ;
        if (m->rtc.enable)
            rtc_second(&m->rtc);
    }
}

static void watchdog_run(ngp *m, uint64_t clocks)
{
    if (!m->watchdog.enable)
        return;
    m->watchdog.counter += clocks;
    while (m->watchdog.counter >= NGP_HZ) {
        m->watchdog.counter -= NGP_HZ;
        m->watchdog.expired++;
        ngp_int_trigger(m, NGP_INTWD);
    }
}

static void pad_latch(ngp *m)
{
    uint32_t b = m->buttons;
    bool up = b & NGP_BUTTON_UP, down = b & NGP_BUTTON_DOWN, left = b & NGP_BUTTON_LEFT, right = b & NGP_BUTTON_RIGHT;
    if (!(up && down)) {
        m->y_hold = false;
        m->up = up;
        m->down = down;
    } else if (!m->y_hold) {
        bool t = m->up;
        m->y_hold = true;
        m->up = m->down;
        m->down = t;
    }
    if (!(left && right)) {
        m->x_hold = false;
        m->left = left;
        m->right = right;
    } else if (!m->x_hold) {
        bool t = m->left;
        m->x_hold = true;
        m->left = m->right;
        m->right = t;
    }
}

static void kge_line(void *user, ngp_kge_line_id line, bool level, uint64_t time)
{
    ngp *m = user;
    switch (line) {
    case NGP_KGE_TI0:
        if (level != m->ti0) {
            m->ti0 = level;
            if (level && m->t[0].mode == 0)
                clock_t0(m, time);
        }
        break;
    case NGP_KGE_INT4:
        ngp_int_set(m, NGP_INT4, level);
        break;
    case NGP_KGE_FRAME: {
        uint64_t frame = m->frames++;
        if (m->input)
            m->buttons = m->input(m->input_user) & 0x1FFu;
        if (m->on_frame)
            m->on_frame(m->user, frame);
        break;
    }
    }
}

static uint8_t chip_speed(const ngp *m, unsigned i)
{
    static const uint8_t waits[4] = {2, 4, 2, 0};
    return (uint8_t)((2u + waits[m->cs[i].timing & 3u]) | (m->cs[i].word ? NGP_BUS_WORD : 0u));
}

static bool chip_at(uint32_t a, uint32_t base, uint32_t mask) { return !(((a ^ base) & ~mask) & 0xFFFFFFu); }

static uint8_t page_speed(const ngp *m, uint32_t a)
{
    if (a < 0x100u)
        return 2u;
    if (a >= 0xFF0000u || (a >= 0x4000u && a < 0xC000u))
        return 2u | NGP_BUS_WORD;
    if (m->cs[0].enable && chip_at(a, NGP_CART0_BASE, 0x1FFFFFu))
        return chip_speed(m, 0);
    if (m->cs[1].enable && chip_at(a, NGP_CART1_BASE, 0x3FFFFFu))
        return chip_speed(m, 1);
    if (m->cs[2].enable && (m->cs[2].mode ? chip_at(a, 0xFF0000u, 0x7FFFFFu) : true))
        return chip_speed(m, 2);
    if (m->cs[3].enable && chip_at(a, 0xFF0000u, 0x7FFFFFu))
        return chip_speed(m, 3);
    return chip_speed(m, 4);
}

static void bus_speed(ngp *m)
{
    for (uint32_t p = 0; p < NGP_SPEED_PAGES; p++)
        m->speed[p] = page_speed(m, p << 8);
}

static void chip_select(ngp *m, unsigned i, uint8_t data)
{
    m->cs[i].timing = data & 3u;
    m->cs[i].word = !(data & 4u);
    if (i == 2)
        m->cs[i].mode = (data >> 3) & 1u;
    if (i < 4)
        m->cs[i].enable = (data >> 4) & 1u;
    bus_speed(m);
}

int ngp_init(ngp *m, uint8_t *mem, const ngp_config *cfg)
{
    if (cfg->rom_len > 2u * CHIP_MAX)
        return -1;
    memset(m, 0, sizeof *m);
    memset(mem, 0, NGP_MEM_SIZE);
    m->mem = mem;
    m->color = cfg->color;
    size_t len0 = cfg->rom_len < CHIP_MAX ? cfg->rom_len : CHIP_MAX;
    size_t len1 = cfg->rom_len - len0;
    if (len0)
        memcpy(mem + NGP_CART0_BASE, cfg->rom, len0);
    if (len1)
        memcpy(mem + NGP_CART1_BASE, cfg->rom + CHIP_MAX, len1);
    ngp_flash_init(&m->flash[0], mem + NGP_CART0_BASE, len0);
    ngp_flash_init(&m->flash[1], mem + NGP_CART1_BASE, len1);
    ngp_flash_reset(&m->flash[0]);
    ngp_flash_reset(&m->flash[1]);
    ngp_kge_reset(&m->kge, cfg->color ? NGP_KGE_K2 : NGP_KGE_K1, kge_line, m);
    ngp_t6w28_reset(&m->psg);
    ints_power(m);
    for (unsigned i = 0; i < NGP_CHIP_SELECTS; i++)
        m->cs[i].word = true;
    m->cs[0].enable = m->cs[1].enable = true;
    bus_speed(m);
    m->ints[NGP_INT4].line = true;
    m->ti0 = true;
    m->gear = 4;
    static const struct {
        uint8_t addr, value;
    } ports[] = {{0x06, 0xFF}, {0x0D, 0x3C}, {0x12, 0x3F}, {0x13, 0xFF}, {0x18, 0x3F},
                 {0x19, 0x0F}, {0x1E, 0x0E}, {0x1F, 0xFF}, {0x3C, 0xFF}, {0x3E, 0xFF},
                 {0x5C, 0xFF}, {0x5E, 0xFF}};
    for (size_t i = 0; i < sizeof ports / sizeof ports[0]; i++)
        m->io[ports[i].addr] = ports[i].value;
    m->rtc.year = cfg->clock[0];
    m->rtc.month = cfg->clock[1] ? cfg->clock[1] : 1;
    m->rtc.day = cfg->clock[2] ? cfg->clock[2] : 1;
    m->rtc.hour = cfg->clock[3];
    m->rtc.minute = cfg->clock[4];
    m->rtc.second = cfg->clock[5];
    m->rtc.weekday = cfg->clock[6] & 7u;
    m->rtc.enable = true;
    return 0;
}

void ngp_catch_up(ngp *m, uint64_t until)
{
    if (until <= m->now)
        return;
    uint64_t from = m->now;
    m->now = until;
    ngp_kge_catch_up(&m->kge, until);
    prescaler_run(m, from, until);
    adc_run(m, until - from);
    rtc_run(m, until - from);
    watchdog_run(m, until - from);
    ngp_t6w28_catch_up(&m->psg, until);
    if (m->z80_on && m->z80.run)
        m->z80.run(m->z80.user, until);
}

static bool timer_ticking(const ngp *m)
{
    if (!m->prescaler_enable)
        return false;
    for (unsigned i = 0; i < 4; i++)
        if (m->t[i].enable && m->t[i].mode != 0)
            return true;
    return false;
}

uint64_t ngp_next_event(const ngp *m)
{
    uint64_t next = ngp_kge_next(&m->kge) + 1u;
    if (next <= m->now)
        next = m->now + 1u;
    if (timer_ticking(m)) {
        uint64_t t = m->now + (128u - (m->prescaler & 127u));
        if (t < next)
            next = t;
    }
    if (m->adc.busy) {
        uint64_t t = m->now + ((m->adc.speed ? 320u : 160u) - m->adc.counter);
        if (t < next)
            next = t;
    }
    if (m->watchdog.enable) {
        uint64_t t = m->now + (NGP_HZ - m->watchdog.counter);
        if (t < next)
            next = t;
    }
    if (m->z80_on && m->now + Z80_STEP < next)
        next = m->now + Z80_STEP;
    return next;
}

bool ngp_is_device(uint32_t addr, bool write)
{
    addr &= 0xFFFFFFu;
    if (addr <= 0xFFu)
        return true;
    if (addr >= NGP_KGE_BASE && addr < NGP_KGE_BASE + NGP_KGE_SIZE)
        return true;
    if (!write)
        return false;
    if (addr >= NGP_CART0_BASE && addr < NGP_CART0_BASE + CHIP_MAX)
        return true;
    if (addr >= NGP_CART1_BASE && addr < NGP_CART1_BASE + CHIP_MAX)
        return true;
    return addr >= NGP_BIOS_BASE;
}

static void dmav_write(ngp *m, unsigned ch, uint8_t data)
{
    m->dmav[ch] = (uint8_t)((data & 0x1Fu) << 2);
    if (m->on_dmav)
        m->on_dmav(m->user, ch, m->dmav[ch]);
    notify(m);
}

static uint8_t pend_bits(const ngp *m, ngp_int_id lo, ngp_int_id hi)
{
    return (uint8_t)((m->ints[lo].pending ? 0x08u : 0) | (m->ints[hi].pending ? 0x80u : 0));
}

static void inte_write(ngp *m, ngp_int_id lo, ngp_int_id hi, uint8_t data)
{
    int_priority(m, lo, data & 7u);
    if (!(data & 0x08u))
        ngp_int_clear(m, lo);
    int_priority(m, hi, (data >> 4) & 7u);
    if (!(data & 0x80u))
        ngp_int_clear(m, hi);
}

static const ngp_int_id inte_pairs[11][2] = {
    {NGP_INT0, NGP_INTAD},   {NGP_INT4, NGP_INT5},     {NGP_INT6, NGP_INT7},     {NGP_INTT0, NGP_INTT1},
    {NGP_INTT2, NGP_INTT3},  {NGP_INTTR4, NGP_INTTR5}, {NGP_INTTR6, NGP_INTTR7}, {NGP_INTRX0, NGP_INTTX0},
    {NGP_INTRX1, NGP_INTTX1}, {NGP_INTTC0, NGP_INTTC1}, {NGP_INTTC2, NGP_INTTC3},
};

uint8_t ngp_io_read(ngp *m, uint8_t a, uint64_t now)
{
    ngp_catch_up(m, now);
    switch (a) {
    case 0x01:
    case 0x06:
    case 0x0D:
    case 0x12:
    case 0x13:
    case 0x18:
    case 0x19:
    case 0x1E:
    case 0x1F:
    case 0x3C:
    case 0x3E:
    case 0x5C:
    case 0x5E:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x55:
    case 0x56:
    case 0x57:
    case 0x5A:
    case 0x5B:
        return m->io[a];
    case 0x38:
    case 0x48:
        return (uint8_t)((m->io[a] & 0x1Fu) | 0x20u);
    case 0x20:
        return (uint8_t)(m->t[0].enable | m->t[1].enable << 1 | m->t[2].enable << 2 | m->t[3].enable << 3 |
                         (m->io[0x20] & 0x30u) | m->prescaler_enable << 7);
    case 0x24:
        return (uint8_t)(m->t[0].mode | m->t[1].mode << 2 | m->t01.pwm << 4 | m->t01.mode << 6);
    case 0x25:
        return (uint8_t)(m->ff1.source | m->ff1.invert << 1 | 0x0Cu | m->ff3.source << 4 | m->ff3.invert << 5 | 0xC0u);
    case 0x28:
        return (uint8_t)(m->t[2].mode | m->t[3].mode << 2 | m->t23.pwm << 4 | m->t23.mode << 6);
    case 0x29:
        return (uint8_t)(m->t01.buffer_enable | m->t23.buffer_enable << 1);
    case 0x60:
    case 0x62:
    case 0x64:
    case 0x66:
        m->adc.end = false;
        return (uint8_t)(0x3Fu | (m->adc.result[(a - 0x60u) >> 1] & 3u) << 6);
    case 0x61:
    case 0x63:
    case 0x65:
    case 0x67:
        m->adc.end = false;
        ngp_int_clear(m, NGP_INTAD);
        return (uint8_t)(m->adc.result[(a - 0x61u) >> 1] >> 2);
    case 0x6D:
        return (uint8_t)(m->adc.channel | m->adc.speed << 3 | m->adc.scan << 4 | m->adc.repeat << 5 | m->adc.busy << 6 |
                         m->adc.end << 7);
    case 0x6E:
        return (uint8_t)(m->watchdog.drive | m->watchdog.reset << 1 | m->watchdog.standby << 2 | m->watchdog.warmup << 4 |
                         m->watchdog.frequency << 5 | m->watchdog.enable << 7);
    case 0x7B:
        return (uint8_t)(m->ints[NGP_NMI].edge_rising | m->ints[NGP_INT0].level_high << 1 | m->ints[NGP_INT0].enable << 2);
    case 0x80:
        return m->gear;
    case 0x90: return m->rtc.enable;
    case 0x91: return m->rtc.year;
    case 0x92: return m->rtc.month;
    case 0x93: return m->rtc.day;
    case 0x94: return m->rtc.hour;
    case 0x95: return m->rtc.minute;
    case 0x96: return m->rtc.second;
    case 0x97: return (uint8_t)((m->rtc.weekday & 15u) | (m->rtc.year & 3u) << 4);
    case 0xB0:
        pad_latch(m);
        return (uint8_t)(m->up | m->down << 1 | m->left << 2 | m->right << 3 | !!(m->buttons & NGP_BUTTON_A) << 4 |
                         !!(m->buttons & NGP_BUTTON_B) << 5 | !!(m->buttons & NGP_BUTTON_OPTION) << 6);
    case 0xB1:
        return (uint8_t)(!(m->buttons & NGP_BUTTON_POWER) | 0x06u);
    case 0xB2:
        return m->rts_disable;
    case 0xB3:
        return (uint8_t)(m->ints[NGP_NMI].enable << 2);
    case 0xB4:
    case 0xB5:
    case 0xB6:
    case 0xB7:
        return m->unknown[a - 0xB4u];
    case 0xBC:
        return m->comm;
    default:
        if (a >= 0x70 && a <= 0x7A)
            return pend_bits(m, inte_pairs[a - 0x70][0], inte_pairs[a - 0x70][1]);
        return 0;
    }
}

static void trun_write(ngp *m, uint8_t data)
{
    static const ngp_int_id tint[4] = {NGP_INTT0, NGP_INTT1, NGP_INTT2, NGP_INTT3};
    for (unsigned i = 0; i < 4; i++) {
        bool on = (data >> i) & 1u;
        if (m->t[i].enable && !on) {
            m->t[i].counter = 0;
            ngp_int_set(m, tint[i], false);
        }
        m->t[i].enable = on;
    }
    m->io[0x20] = data;
    m->prescaler_enable = data >> 7;
    if (!m->prescaler_enable)
        m->prescaler = 0;
}

static void ff_control(ngp *m, uint8_t data, uint64_t now)
{
    m->ff1.source = data & 1u;
    m->ff1.invert = (data >> 1) & 1u;
    switch ((data >> 2) & 3u) {
    case 0: ff1_set(m, !m->ff1.output); break;
    case 1: ff1_set(m, true); break;
    case 2: ff1_set(m, false); break;
    default: break;
    }
    m->ff3.source = (data >> 4) & 1u;
    m->ff3.invert = (data >> 5) & 1u;
    switch ((data >> 6) & 3u) {
    case 0: ff3_set(m, !m->ff3.output, now); break;
    case 1: ff3_set(m, true, now); break;
    case 2: ff3_set(m, false, now); break;
    default: break;
    }
}

void ngp_io_write(ngp *m, uint8_t a, uint8_t data, uint64_t now)
{
    ngp_catch_up(m, now);
    switch (a) {
    case 0x20: trun_write(m, data); return;
    case 0x22:
        if (!m->t01.buffer_enable)
            m->t[0].compare = data;
        m->t01.buffer = data;
        return;
    case 0x23: m->t[1].compare = data; return;
    case 0x24:
        m->t[0].mode = data & 3u;
        m->t[1].mode = (data >> 2) & 3u;
        m->t01.pwm = (data >> 4) & 3u;
        m->t01.mode = (data >> 6) & 3u;
        return;
    case 0x25: ff_control(m, data, now); return;
    case 0x26:
        if (!m->t23.buffer_enable)
            m->t[2].compare = data;
        m->t23.buffer = data;
        return;
    case 0x27: m->t[3].compare = data; return;
    case 0x28:
        m->t[2].mode = data & 3u;
        m->t[3].mode = (data >> 2) & 3u;
        m->t23.pwm = (data >> 4) & 3u;
        m->t23.mode = (data >> 6) & 3u;
        return;
    case 0x29:
        m->t01.buffer_enable = data & 1u;
        m->t23.buffer_enable = (data >> 1) & 1u;
        return;
    case 0x38:
    case 0x48: {
        bool falling = ((data >> 3) & 3u) == 2u;
        ngp_int *i = &m->ints[a == 0x38 ? NGP_INT4 : NGP_INT6];
        i->edge_rising = !falling;
        i->edge_falling = falling;
        m->io[a] = data;
        return;
    }
    case 0x6D: {
        bool busy = m->adc.busy;
        m->adc.channel = data & 3u;
        m->adc.speed = (data >> 3) & 1u;
        m->adc.scan = (data >> 4) & 1u;
        m->adc.repeat = (data >> 5) & 1u;
        if (!busy && (data & 0x04u)) {
            m->adc.busy = true;
            m->adc.counter = 0;
        }
        return;
    }
    case 0x6E:
        m->watchdog.drive = data & 1u;
        m->watchdog.reset = (data >> 1) & 1u;
        m->watchdog.standby = (data >> 2) & 3u;
        m->watchdog.warmup = (data >> 4) & 1u;
        m->watchdog.frequency = (data >> 5) & 3u;
        m->watchdog.enable = data >> 7;
        if (m->watchdog.enable)
            m->watchdog.counter = 0;
        return;
    case 0x6F:
        if (data == 0x4E)
            m->watchdog.counter = 0;
        if (data == 0xB1)
            m->watchdog.enable = false;
        return;
    case 0x7B:
        m->ints[NGP_NMI].edge_rising = data & 1u;
        m->ints[NGP_INT0].edge_rising = !((data >> 1) & 1u);
        m->ints[NGP_INT0].level_high = (data >> 1) & 1u;
        int_enable(m, NGP_INT0, (data >> 2) & 1u);
        notify(m);
        return;
    case 0x7C:
    case 0x7D:
    case 0x7E:
    case 0x7F: dmav_write(m, a - 0x7Cu, data); return;
    case 0x80:
        m->gear = data & 7u;
        if (m->on_gear)
            m->on_gear(m->user, m->gear);
        return;
    case 0x90: m->rtc.enable = data & 1u; return;
    case 0x91: m->rtc.year = data; return;
    case 0x92: m->rtc.month = data; return;
    case 0x93: m->rtc.day = data; return;
    case 0x94: m->rtc.hour = data; return;
    case 0x95: m->rtc.minute = data; return;
    case 0x96: m->rtc.second = data; return;
    case 0x97: m->rtc.weekday = data & 15u; return;
    case 0xA0: ngp_t6w28_write_right(&m->psg, now, data); return;
    case 0xA1: ngp_t6w28_write_left(&m->psg, now, data); return;
    case 0xA2: ngp_t6w28_write_dac_right(&m->psg, now, data); return;
    case 0xA3: ngp_t6w28_write_dac_left(&m->psg, now, data); return;
    case 0xB2: m->rts_disable = data & 1u; return;
    case 0xB3: int_enable(m, NGP_NMI, (data >> 2) & 1u); return;
    case 0xB4:
    case 0xB5:
    case 0xB6:
    case 0xB7: m->unknown[a - 0xB4u] = data; return;
    case 0xB8: ngp_t6w28_select(&m->psg, now, data); return;
    case 0xB9:
        if (data == 0x55) {
            m->z80_on = true;
            m->z80_irq = false;
            if (m->z80.reset)
                m->z80.reset(m->z80.user, now);
        } else if (data == 0xAA) {
            m->z80_on = false;
        }
        return;
    case 0xBA:
        if (m->z80_on && m->z80.nmi)
            m->z80.nmi(m->z80.user, now);
        return;
    case 0xBC: m->comm = data; return;
    case 0x68:
    case 0x69:
    case 0x6A:
    case 0x6B:
    case 0x6C:
        m->io[a] = data;
        chip_select(m, a - 0x68u, data);
        return;
    default:
        if (a >= 0x70 && a <= 0x7A) {
            inte_write(m, inte_pairs[a - 0x70][0], inte_pairs[a - 0x70][1], data);
            return;
        }
        m->io[a] = data;
        return;
    }
}

uint8_t ngp_bus_read(ngp *m, uint32_t addr, uint64_t now)
{
    addr &= 0xFFFFFFu;
    if (addr <= 0xFFu)
        return ngp_io_read(m, (uint8_t)addr, now);
    if (addr >= NGP_KGE_BASE && addr < NGP_KGE_BASE + NGP_KGE_SIZE) {
        ngp_catch_up(m, now);
        return ngp_kge_read(&m->kge, now, addr);
    }
    return m->mem[addr];
}

void ngp_bus_write(ngp *m, uint32_t addr, uint8_t data, uint64_t now, bool privileged)
{
    addr &= 0xFFFFFFu;
    if (addr <= 0xFFu) {
        ngp_io_write(m, (uint8_t)addr, data, now);
        return;
    }
    if (addr >= NGP_KGE_BASE && addr < NGP_KGE_BASE + NGP_KGE_SIZE) {
        ngp_catch_up(m, now);
        ngp_kge_write(&m->kge, now, addr, data, privileged);
        return;
    }
    if (addr >= NGP_CART0_BASE && addr < NGP_CART0_BASE + CHIP_MAX) {
        ngp_flash_write(&m->flash[0], addr - NGP_CART0_BASE, data);
        return;
    }
    if (addr >= NGP_CART1_BASE && addr < NGP_CART1_BASE + CHIP_MAX) {
        ngp_flash_write(&m->flash[1], addr - NGP_CART1_BASE, data);
        return;
    }
    if (addr >= NGP_BIOS_BASE)
        return;
    m->mem[addr] = data;
}

uint8_t ngp_z80_read(ngp *m, uint16_t addr, uint64_t now)
{
    (void)now;
    if (addr <= 0x0FFFu)
        return m->mem[NGP_SHARED_BASE + addr];
    if (addr == 0x8000u)
        return m->comm;
    return 0;
}

void ngp_z80_write(ngp *m, uint16_t addr, uint8_t data, uint64_t now)
{
    if (addr <= 0x0FFFu) {
        m->mem[NGP_SHARED_BASE + addr] = data;
        return;
    }
    switch (addr) {
    case 0x4000: ngp_t6w28_write_right(&m->psg, now, data); return;
    case 0x4001: ngp_t6w28_write_left(&m->psg, now, data); return;
    case 0x8000: m->comm = data; return;
    case 0xC000: ngp_int_set(m, NGP_INT5, true); return;
    default: return;
    }
}

uint8_t ngp_z80_in(ngp *m, uint16_t port, uint64_t now)
{
    (void)m;
    (void)port;
    (void)now;
    return 0;
}

void ngp_z80_out(ngp *m, uint16_t port, uint8_t data, uint64_t now)
{
    (void)data;
    if ((port & 0xFFu) != 0xFFu)
        return;
    if (m->z80_irq) {
        m->z80_irq = false;
        if (m->z80.irq)
            m->z80.irq(m->z80.user, false, now);
    }
    ngp_int_set(m, NGP_INT5, false);
}

void ngp_set_buttons(ngp *m, uint32_t buttons) { m->buttons = buttons & 0x1FFu; }

void ngp_power_button(ngp *m, bool held, uint64_t now)
{
    ngp_catch_up(m, now);
    if (held)
        m->buttons |= NGP_BUTTON_POWER;
    else
        m->buttons &= ~(uint32_t)NGP_BUTTON_POWER;
    ngp_int_set(m, NGP_NMI, !held);
}

size_t ngp_save_image(const ngp *m, uint8_t *out, size_t size)
{
    size_t total = (size_t)m->flash[0].size + m->flash[1].size;
    if (!out)
        return total;
    size_t at = 0;
    for (unsigned c = 0; c < 2; c++) {
        const ngp_flash *f = &m->flash[c];
        for (uint32_t i = 0; i < f->size && at < size; i++, at++)
            out[at] = f->overlay && i < 4 ? f->saved[i] : f->rom[i];
    }
    return total;
}

unsigned ngp_save_blocks(const ngp *m, uint8_t *chips, uint8_t *blocks, unsigned max)
{
    unsigned n = 0;
    for (unsigned c = 0; c < 2; c++)
        for (unsigned b = 0; b < m->flash[c].count; b++)
            if (m->flash[c].blocks[b].dirty) {
                if (n < max) {
                    chips[n] = (uint8_t)c;
                    blocks[n] = (uint8_t)b;
                }
                n++;
            }
    return n;
}

void ngp_save_clean(ngp *m)
{
    for (unsigned c = 0; c < 2; c++) {
        for (unsigned b = 0; b < m->flash[c].count; b++)
            m->flash[c].blocks[b].dirty = false;
        m->flash[c].modified = false;
    }
}

void ngp_picture(const ngp *m, uint32_t *out)
{
    for (size_t i = 0; i < (size_t)NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++)
        out[i] = ngp_kge_rgb(m->kge.s.model, m->kge.fb[i]);
}
