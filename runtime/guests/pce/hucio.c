/**
 * @file hucio.c
 * @brief The HuC6280 timer and the joypad port. Ported from ares
 * pce/cpu/cpu.cpp, io.cpp and pce/controller (ISC, see NOTICE).
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "hucio.h"

#include <string.h>

#include "timing.h"

void pce_timer_reset(pce_timer *t) { memset(t, 0, sizeof *t); }

void pce_timer_run(pce_timer *t, uint64_t now)
{
    if (!t->enable)
        return;
    while (t->next <= now) {
        if (t->value == 0) {
            t->value = t->reload;
            t->line = 1;
        } else {
            t->value--;
        }
        t->next += PCE_TIMER_DIVIDER;
    }
}

uint8_t pce_timer_read(pce_timer *t, uint64_t now, uint8_t latch)
{
    pce_timer_run(t, now);
    return (uint8_t)((t->value & 0x7f) | (latch & 0x80));
}

void pce_timer_write(pce_timer *t, uint64_t now, uint8_t a, uint8_t d)
{
    pce_timer_run(t, now);
    if (!(a & 1)) {
        t->reload = d & 0x7f;
        return;
    }
    if (!t->enable && (d & 1)) {
        t->value = t->reload;
        t->next = now + PCE_TIMER_DIVIDER;
    }
    t->enable = d & 1;
}

uint64_t pce_timer_next_irq(const pce_timer *t)
{
    if (!t->enable)
        return UINT64_MAX;
    return t->next + (uint64_t)t->value * PCE_TIMER_DIVIDER;
}

void pce_pad_reset(pce_pad *p, int multitap)
{
    memset(p, 0, sizeof *p);
    p->multitap = multitap ? 1 : 0;
}

void pce_pad_write(pce_pad *p, uint8_t d)
{
    uint8_t sel = d & 1, clr = (d >> 1) & 1;
    if (p->multitap) {
        if (!clr && sel && !p->sel)
            p->counter++;
        if (sel && clr && !p->clr)
            p->counter = 0;
    }
    p->sel = sel;
    p->clr = clr;
}

static uint8_t pad_lines(const pce_pad *p, uint8_t b)
{
    if (p->clr)
        return 0;
    if (p->sel)
        return (uint8_t)(~(b >> 4) & 15u);
    return (uint8_t)(~b & 15u);
}

uint8_t pce_pad_read(const pce_pad *p)
{
    uint8_t lines;
    if (p->multitap)
        lines = p->counter < 5 ? pad_lines(p, p->buttons[p->counter]) : 0;
    else
        lines = pad_lines(p, p->buttons[0]);
    return (uint8_t)(lines | 0x30u | (p->japan ? 0x40u : 0) | (p->cd ? 0 : 0x80u));
}
