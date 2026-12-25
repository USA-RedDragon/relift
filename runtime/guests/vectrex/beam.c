/**
 * @file beam.c
 * @brief The Vectrex beam: a C port of vectrexy's Screen::Update with integer
 * positions (MIT, see the NOTICE of this directory).
 */
#include "beam.h"

#include <string.h>

static bool same_direction(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    if ((ax == 0 && ay == 0) || (bx == 0 && by == 0))
        return false;
    return ax * by - ay * bx == 0 && ax * bx + ay * by > 0;
}

static void draw(vectrex_beam *b, int32_t last_x, int32_t last_y)
{
    int32_t ex = b->vx + b->offset, ey = b->vy + b->offset;
    bool visible = !b->blank && b->brightness > 0 && b->brightness <= 128;
    if (visible) {
        vectrex_segment *tail = b->count ? &b->segs[b->count - 1] : NULL;
        if (b->last_drawing && tail && same_direction(b->last_dx, b->last_dy, ex, ey)) {
            tail->x1 = b->x;
            tail->y1 = b->y;
            tail->end = b->now + 1;
        } else if (b->last_drawing && tail && b->last_dx == ex && b->last_dy == ey && last_x == b->x && last_y == b->y &&
                   tail->x0 == tail->x1 && tail->y0 == tail->y1 && tail->x1 == b->x && tail->y1 == b->y &&
                   tail->brightness == b->brightness && tail->end == b->now) {
            tail->end = b->now + 1;
        } else if (b->count < b->cap) {
            vectrex_segment *s = &b->segs[b->count++];
            s->x0 = last_x;
            s->y0 = last_y;
            s->x1 = b->x;
            s->y1 = b->y;
            s->brightness = b->brightness;
            s->start = b->now;
            s->end = b->now + 1;
        } else {
            b->dropped++;
        }
    }
    b->last_drawing = visible;
    b->last_dx = ex;
    b->last_dy = ey;
}

static void step(vectrex_beam *b)
{
    if (b->zero) {
        b->x = 0;
        b->y = 0;
        b->last_drawing = false;
    }
    if (b->vx_left > 0 && --b->vx_left == 0)
        b->vx = b->vx_next;

    switch (b->ramp) {
    case VECTREX_RAMP_OFF:
    case VECTREX_RAMP_DOWN:
        if (b->integrators) {
            b->ramp = VECTREX_RAMP_UP;
            b->ramp_delay = VECTREX_RAMP_UP_DELAY;
        }
        break;
    case VECTREX_RAMP_ON:
    case VECTREX_RAMP_UP:
        if (!b->integrators) {
            b->ramp = VECTREX_RAMP_DOWN;
            b->ramp_delay = VECTREX_RAMP_DOWN_DELAY;
        }
        break;
    }

    switch (b->ramp) {
    case VECTREX_RAMP_UP:
        if (--b->ramp_delay <= 0)
            b->ramp = VECTREX_RAMP_ON;
        break;
    case VECTREX_RAMP_DOWN:
        if (--b->ramp_delay <= 0)
            b->ramp = VECTREX_RAMP_OFF;
        break;
    case VECTREX_RAMP_OFF:
    case VECTREX_RAMP_ON:
        break;
    }

    int32_t last_x = b->x, last_y = b->y;
    if (b->ramp == VECTREX_RAMP_DOWN || b->ramp == VECTREX_RAMP_ON) {
        b->x += (b->vx + b->offset) * VECTREX_BEAM_STEP;
        b->y += (b->vy + b->offset) * VECTREX_BEAM_STEP;
    }
    draw(b, last_x, last_y);
    b->now++;
}

void vectrex_beam_init(vectrex_beam *b, vectrex_segment *segs, size_t cap)
{
    memset(b, 0, sizeof *b);
    b->segs = segs;
    b->cap = cap;
}

void vectrex_beam_catch_up(vectrex_beam *b, uint64_t until)
{
    while (b->now < until)
        step(b);
}

void vectrex_beam_clear(vectrex_beam *b)
{
    b->count = 0;
    b->dropped = 0;
    b->last_drawing = false;
}

void vectrex_beam_set_x(vectrex_beam *b, uint64_t t, int8_t v)
{
    vectrex_beam_catch_up(b, t);
    b->vx_next = v;
    b->vx_left = VECTREX_VELOCITY_X_DELAY;
}

void vectrex_beam_set_y(vectrex_beam *b, uint64_t t, int8_t v)
{
    vectrex_beam_catch_up(b, t);
    b->vy = v;
}

void vectrex_beam_set_offset(vectrex_beam *b, uint64_t t, int8_t v)
{
    vectrex_beam_catch_up(b, t);
    b->offset = v;
}

void vectrex_beam_set_brightness(vectrex_beam *b, uint64_t t, uint8_t v)
{
    vectrex_beam_catch_up(b, t);
    b->brightness = v;
}

void vectrex_beam_set_blank(vectrex_beam *b, uint64_t t, bool blank)
{
    vectrex_beam_catch_up(b, t);
    b->blank = blank;
}

void vectrex_beam_set_zero(vectrex_beam *b, uint64_t t, bool zero)
{
    vectrex_beam_catch_up(b, t);
    b->zero = zero;
}

void vectrex_beam_set_ramp(vectrex_beam *b, uint64_t t, bool ramp)
{
    vectrex_beam_catch_up(b, t);
    b->integrators = ramp;
}
