/**
 * @file beam.c
 * @brief The Vectrex beam: MAME's Vectrex analog model in integers (the
 * model and its delays are MAME's, BSD-3-Clause, Mathis Rosenhauer; the code
 * is relift's own). See beam.h.
 */
#include "beam.h"

#include <string.h>

enum { EV_X = 0, EV_Y, EV_OFFSET, EV_Z, EV_RAMP, EV_ZERO };

static bool same_direction(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    if ((ax == 0 && ay == 0) || (bx == 0 && by == 0))
        return false;
    return (int64_t)ax * by - (int64_t)ay * bx == 0 && (int64_t)ax * bx + (int64_t)ay * by > 0;
}

static int32_t whole(int64_t q) { return (int32_t)((q + 2) >> 2); }

static void emit(vectrex_beam *b, int64_t x0, int64_t y0, int32_t vx, int32_t vy, uint64_t from, uint64_t to)
{
    uint8_t brightness = (uint8_t)b->z;
    bool still = vx == 0 && vy == 0;
    vectrex_segment *tail = b->count ? &b->segs[b->count - 1] : NULL;
    bool joins = tail && tail->end == from && tail->brightness == brightness && b->tail_x4 == x0 && b->tail_y4 == y0 &&
                 (still ? (b->tail_vx == 0 && b->tail_vy == 0) : same_direction(b->tail_vx, b->tail_vy, vx, vy));
    if (joins) {
        tail->x1 = whole(b->x4);
        tail->y1 = whole(b->y4);
        tail->end = to;
    } else if (b->count < b->cap) {
        vectrex_segment *s = &b->segs[b->count++];
        s->x0 = whole(x0);
        s->y0 = whole(y0);
        s->x1 = whole(b->x4);
        s->y1 = whole(b->y4);
        s->brightness = brightness;
        s->start = from;
        s->end = to;
    } else {
        b->dropped++;
        return;
    }
    b->tail_x4 = b->x4;
    b->tail_y4 = b->y4;
    b->tail_vx = vx;
    b->tail_vy = vy;
}

static void integrate(vectrex_beam *b, uint64_t to)
{
    if (to <= b->now)
        return;
    int64_t dq = (int64_t)(to - b->now);
    int64_t x0 = b->x4, y0 = b->y4;
    int32_t vx = 0, vy = 0;
    if (b->ramp) {
        vx = b->vx + b->offset;
        vy = b->vy + b->offset;
        b->x4 += (int64_t)vx * VECTREX_BEAM_STEP * dq;
        b->y4 += (int64_t)vy * VECTREX_BEAM_STEP * dq;
    }
    if (b->unblank && b->z > 0)
        emit(b, x0, y0, vx, vy, b->now, to);
    b->now = to;
}

static void apply(vectrex_beam *b, const vectrex_beam_event *e)
{
    if (e->kind == EV_ZERO) {
        b->x4 = (int64_t)b->offset * VECTREX_BEAM_STEP * VECTREX_TICKS_PER_CLOCK;
        b->y4 = b->x4;
        return;
    }
    integrate(b, e->at);
    switch (e->kind) {
    case EV_X:
        b->vx = b->dac;
        break;
    case EV_Y:
        b->vy = e->value;
        break;
    case EV_OFFSET:
        b->offset = e->value;
        break;
    case EV_Z:
        b->z = e->value;
        break;
    case EV_RAMP:
        b->ramp = e->value != 0;
        break;
    default:
        break;
    }
}

static void run_to(vectrex_beam *b, uint64_t ticks)
{
    while (b->queued && b->queue[b->head].at <= ticks) {
        vectrex_beam_event e = b->queue[b->head];
        b->head = (b->head + 1) % VECTREX_BEAM_QUEUE;
        b->queued--;
        apply(b, &e);
    }
    integrate(b, ticks);
}

static void enqueue(vectrex_beam *b, uint64_t t, uint8_t kind, int8_t value)
{
    run_to(b, t * VECTREX_TICKS_PER_CLOCK);
    if (b->queued == VECTREX_BEAM_QUEUE) {
        b->dropped++;
        return;
    }
    vectrex_beam_event *e = &b->queue[(b->head + b->queued++) % VECTREX_BEAM_QUEUE];
    e->at = t * VECTREX_TICKS_PER_CLOCK + VECTREX_ANALOG_DELAY;
    e->kind = kind;
    e->value = value;
}

void vectrex_beam_init(vectrex_beam *b, vectrex_segment *segs, size_t cap)
{
    memset(b, 0, sizeof *b);
    b->segs = segs;
    b->cap = cap;
    b->unblank = true;
}

void vectrex_beam_catch_up(vectrex_beam *b, uint64_t until) { run_to(b, until * VECTREX_TICKS_PER_CLOCK); }

void vectrex_beam_clear(vectrex_beam *b)
{
    b->count = 0;
    b->dropped = 0;
}

void vectrex_beam_set_x(vectrex_beam *b, uint64_t t, int8_t v)
{
    run_to(b, t * VECTREX_TICKS_PER_CLOCK);
    b->dac = v;
    enqueue(b, t, EV_X, v);
}

void vectrex_beam_set_y(vectrex_beam *b, uint64_t t, int8_t v) { enqueue(b, t, EV_Y, v); }

void vectrex_beam_set_offset(vectrex_beam *b, uint64_t t, int8_t v) { enqueue(b, t, EV_OFFSET, v); }

void vectrex_beam_set_brightness(vectrex_beam *b, uint64_t t, uint8_t v) { enqueue(b, t, EV_Z, (int8_t)v); }

void vectrex_beam_set_blank(vectrex_beam *b, uint64_t t, bool blank)
{
    run_to(b, t * VECTREX_TICKS_PER_CLOCK);
    b->unblank = !blank;
}

void vectrex_beam_set_zero(vectrex_beam *b, uint64_t t, bool zero)
{
    if (zero)
        enqueue(b, t, EV_ZERO, 0);
    else
        run_to(b, t * VECTREX_TICKS_PER_CLOCK);
}

void vectrex_beam_set_ramp(vectrex_beam *b, uint64_t t, bool ramp) { enqueue(b, t, EV_RAMP, ramp ? 1 : 0); }
