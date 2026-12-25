/**
 * @file ticalc_irq.c
 * @brief Interrupt sources and hardware timers; see ticalc_irq.h.
 *
 * Portions follow z80e (libz80e/src/ti/hardware/interrupts.c), MIT license,
 * Copyright (c) 2014-2020 The KnightOS Group; the notice is in NOTICE.
 */
#include "ticalc_irq.h"

static const uint32_t basic_period1[4] = {10714, 24194, 35294, 50847};
static const uint32_t basic_period2[4] = {5357, 12072, 17442, 25424};

static uint32_t period1(const ticalc_irq *q)
{
    return ticalc_basic(q->model) ? basic_period1[q->s.speed] : 64u + 80u * q->s.speed;
}

static uint32_t period2(const ticalc_irq *q)
{
    return ticalc_basic(q->model) ? basic_period2[q->s.speed] : 32u + 40u * q->s.speed;
}

void ticalc_irq_init(ticalc_irq *q, ticalc_model model)
{
    q->model = model;
    q->s = (ticalc_irq_state){.on_pressed = false};
}

static void fire(ticalc_irq *q, uint8_t bit)
{
    if (q->s.mask & bit)
        q->s.pending |= bit;
}

void ticalc_irq_advance(ticalc_irq *q, uint64_t cpu, uint64_t crystal)
{
    uint64_t dt = ticalc_basic(q->model) ? cpu : crystal;
    q->s.acc1 += dt;
    q->s.acc2 += dt;
    uint32_t p1 = period1(q);
    uint32_t p2 = period2(q);
    if (q->s.acc1 >= p1) {
        q->s.acc1 %= p1;
        fire(q, TICALC_IRQ_TIMER1);
    }
    if (q->s.acc2 >= p2) {
        q->s.acc2 %= p2;
        fire(q, TICALC_IRQ_TIMER2);
    }
}

/// coverage: ticalc/ports 0x03
uint8_t ticalc_irq_read_mask(const ticalc_irq *q)
{
    return (uint8_t)(q->s.mask | (q->s.low_power ? 0x08 : 0));
}

void ticalc_irq_write_mask(ticalc_irq *q, uint8_t value)
{
    q->s.mask = value & 0x17;
    q->s.low_power = (value >> 3) & 1;
    q->s.pending &= q->s.mask;
}

/// coverage: ticalc/ports 0x04
uint8_t ticalc_irq_read_status(const ticalc_irq *q)
{
    return (uint8_t)(q->s.pending | (q->s.on_pressed ? 0 : 0x08));
}

void ticalc_irq_write_control(ticalc_irq *q, uint8_t value)
{
    q->s.speed = (value >> 1) & 3;
}

/// coverage: ticalc/ports 0x02
void ticalc_irq_write_ack(ticalc_irq *q, uint8_t value)
{
    if (ticalc_basic(q->model))
        return;
    q->s.pending &= (uint8_t)(value | ~0x17);
}

void ticalc_irq_set_on(ticalc_irq *q, bool pressed)
{
    if (pressed && !q->s.on_pressed)
        fire(q, TICALC_IRQ_ON);
    q->s.on_pressed = pressed;
}

void ticalc_irq_link_event(ticalc_irq *q)
{
    fire(q, TICALC_IRQ_LINK);
}

void ticalc_irq_link_clear(ticalc_irq *q)
{
    q->s.pending &= (uint8_t)~TICALC_IRQ_LINK;
}

bool ticalc_irq_line(const ticalc_irq *q)
{
    return q->s.pending != 0;
}
