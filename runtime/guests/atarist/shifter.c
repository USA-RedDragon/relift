/**
 * @file shifter.c
 * @brief The Shifter's pixels, palette timing and frames.
 */
#include "shifter.h"

#include <stdlib.h>
#include <string.h>

#define MONO_WHITE 0x0FFFu

bool rl_shifter_init(rl_shifter *s, bool mono, bool ste)
{
    memset(s, 0, sizeof *s);
    s->mono = mono;
    s->ste = ste;
    for (unsigned i = 0; i < 2; i++) {
        s->fb[i] = calloc(RL_SHIFTER_FB, sizeof(uint16_t));
        if (!s->fb[i]) {
            rl_shifter_free(s);
            return false;
        }
    }
    rl_shifter_reset(s);
    return true;
}

void rl_shifter_free(rl_shifter *s)
{
    free(s->fb[0]);
    free(s->fb[1]);
    s->fb[0] = s->fb[1] = NULL;
}

void rl_shifter_reset(rl_shifter *s)
{
    memset(s->pal, 0, sizeof s->pal);
    s->ev_n = 0;
    s->back = 0;
    s->frames = 0;
    s->width = s->mono ? RL_SHIFTER_MONO_W : RL_SHIFTER_COLOR_W;
    s->height = s->mono ? RL_SHIFTER_MONO_H : RL_SHIFTER_COLOR_H;
    for (unsigned i = 0; i < 2; i++)
        if (s->fb[i])
            memset(s->fb[i], 0, RL_SHIFTER_FB * sizeof(uint16_t));
}

uint16_t rl_shifter_level(uint16_t word)
{
    return (uint16_t)(((word & 0x777u) << 1) | ((word >> 3) & 0x111u));
}

uint32_t rl_shifter_rgb(uint16_t level)
{
    uint32_t r = (level >> 8) & 15u, g = (level >> 4) & 15u, b = level & 15u;
    return r * 17u << 16 | g * 17u << 8 | b * 17u;
}

static void apply(rl_shifter *s, const rl_shifter_event *e)
{
    s->pal[e->index & 15u] = e->value;
}

/// coverage: atarist/hardware shifter.palette ste.palette
void rl_shifter_palette(rl_shifter *s, uint64_t cycle, unsigned index, uint16_t value)
{
    if (s->ev_n == RL_SHIFTER_EVENTS) {
        apply(s, &s->ev[0]);
        memmove(s->ev, s->ev + 1, (RL_SHIFTER_EVENTS - 1) * sizeof s->ev[0]);
        s->ev_n--;
    }
    rl_shifter_event *e = &s->ev[s->ev_n++];
    e->cycle = cycle;
    e->index = (uint8_t)(index & 15u);
    e->value = value;
}

static unsigned plane_index(const uint8_t *data, unsigned planes, unsigned px)
{
    const uint8_t *g = data + (px >> 4) * planes * 2u;
    unsigned bit = 15u - (px & 15u);
    unsigned v = 0;
    for (unsigned p = 0; p < planes; p++) {
        unsigned word = (unsigned)g[2u * p] << 8 | g[2u * p + 1u];
        v |= ((word >> bit) & 1u) << p;
    }
    return v;
}

static int64_t first_column(const rl_shifter *s, unsigned mode, int64_t rel)
{
    if (s->mono)
        return 4 * rel;
    return mode == 1 ? 2 * rel + 3 : 2 * rel;
}

/// coverage: atarist/hardware shifter.low shifter.med shifter.borders
static uint16_t color_pixel(const rl_shifter *s, const rl_shifter_line *l, unsigned col)
{
    if (!l->data || col < RL_SHIFTER_DISPLAY_COL || col >= RL_SHIFTER_DISPLAY_COL + 640u)
        return s->pal[0];
    unsigned x = col - RL_SHIFTER_DISPLAY_COL;
    unsigned idx = l->mode == 1 ? plane_index(l->data, 2, x) : l->mode == 0 ? plane_index(l->data, 4, x >> 1) : 0u;
    return s->pal[idx];
}

/// coverage: atarist/hardware shifter.high
static uint16_t mono_pixel(const rl_shifter *s, const rl_shifter_line *l, unsigned col)
{
    if (!l->data)
        return 0;
    unsigned bit = (l->data[col >> 3] >> (7u - (col & 7u))) & 1u;
    return bit != (s->pal[0] & 1u) ? MONO_WHITE : 0u;
}

static void finish_frame(rl_shifter *s)
{
    s->back ^= 1u;
    s->frames++;
    memset(s->fb[s->back], 0, RL_SHIFTER_FB * sizeof(uint16_t));
}

/// coverage: atarist/hardware shifter.res
void rl_shifter_render(rl_shifter *s, const rl_shifter_line *l)
{
    if (l->frame_start)
        finish_frame(s);
    bool visible = l->row >= 0 && (unsigned)l->row < s->height;
    uint16_t *out = visible ? s->fb[s->back] + (size_t)l->row * s->width : NULL;
    unsigned col = 0;
    unsigned k = 0;
    for (;;) {
        bool more = k < s->ev_n && s->ev[k].cycle < l->end;
        int64_t at = more ? first_column(s, l->mode, (int64_t)s->ev[k].cycle - (int64_t)l->w) : INT64_MAX;
        if (out) {
            int64_t stop = at < (int64_t)s->width ? at : (int64_t)s->width;
            for (; (int64_t)col < stop; col++)
                out[col] = s->mono ? mono_pixel(s, l, col) : rl_shifter_level(color_pixel(s, l, col));
        }
        if (!more)
            break;
        apply(s, &s->ev[k++]);
    }
    if (k) {
        memmove(s->ev, s->ev + k, (s->ev_n - k) * sizeof s->ev[0]);
        s->ev_n -= k;
    }
}

const uint16_t *rl_shifter_frame(const rl_shifter *s, unsigned *width, unsigned *height)
{
    if (width)
        *width = s->width;
    if (height)
        *height = s->height;
    return s->frames ? s->fb[s->back ^ 1u] : NULL;
}

size_t rl_shifter_state_size(const rl_shifter *s)
{
    return 16u * 2u + 4u + (size_t)s->ev_n * 11u + 8u;
}

static void put(uint8_t **p, uint64_t v, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        *(*p)++ = (uint8_t)(v >> (8u * i));
}

static uint64_t get(const uint8_t **p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= (uint64_t)*(*p)++ << (8u * i);
    return v;
}

size_t rl_shifter_save(const rl_shifter *s, uint8_t *out, size_t len)
{
    size_t need = rl_shifter_state_size(s);
    if (len < need)
        return 0;
    uint8_t *p = out;
    for (unsigned i = 0; i < 16; i++)
        put(&p, s->pal[i], 2);
    put(&p, s->ev_n, 4);
    for (unsigned i = 0; i < s->ev_n; i++) {
        put(&p, s->ev[i].cycle, 8);
        put(&p, s->ev[i].index, 1);
        put(&p, s->ev[i].value, 2);
    }
    put(&p, s->frames, 8);
    return need;
}

size_t rl_shifter_load(rl_shifter *s, const uint8_t *in, size_t len)
{
    if (len < 16u * 2u + 4u + 8u)
        return 0;
    const uint8_t *p = in;
    uint16_t pal[16];
    for (unsigned i = 0; i < 16; i++)
        pal[i] = (uint16_t)get(&p, 2);
    uint32_t n = (uint32_t)get(&p, 4);
    if (n > RL_SHIFTER_EVENTS || len < 16u * 2u + 4u + (size_t)n * 11u + 8u)
        return 0;
    memcpy(s->pal, pal, sizeof pal);
    s->ev_n = n;
    for (unsigned i = 0; i < n; i++) {
        s->ev[i].cycle = get(&p, 8);
        s->ev[i].index = (uint8_t)get(&p, 1);
        s->ev[i].value = (uint16_t)get(&p, 2);
    }
    s->frames = get(&p, 8);
    return (size_t)(p - in);
}
