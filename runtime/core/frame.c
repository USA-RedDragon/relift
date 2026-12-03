/**
 * @file frame.c
 * @brief The measured frame time and the published pads (relift/frame.h, relift/pad.h).
 */
#include "core.h"

#include <relift/frame.h>
#include <relift/mods.h>
#include <relift/pad.h>
#include <relift/settings.h>

#include <string.h>

static uint64_t g_last_ns;
static uint32_t g_seconds_bits;
static uint64_t g_frames;
static uint32_t g_cap_bits;

static float f32_of(uint32_t b)
{
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}

static uint32_t bits_of(float f)
{
    uint32_t b;
    memcpy(&b, &f, sizeof b);
    return b;
}

void rl_frame_presented(void)
{
    rl_settings_frame();
    rl_mods_frame();
    uint64_t now = rl_guest_clock_ns();
    uint64_t prev = __atomic_exchange_n(&g_last_ns, now, __ATOMIC_ACQ_REL);
    __atomic_fetch_add(&g_frames, 1, __ATOMIC_RELAXED);
    if (prev && now > prev)
        __atomic_store_n(&g_seconds_bits, bits_of((float)((double)(now - prev) * 1e-9)), __ATOMIC_RELAXED);
}

float rl_frame_seconds(void)
{
    uint32_t b = __atomic_load_n(&g_seconds_bits, __ATOMIC_RELAXED);
    if (b)
        return f32_of(b);
    b = __atomic_load_n(&g_cap_bits, __ATOMIC_RELAXED);
    if (!b) {
        int64_t hz = rl_setting_int("video.frame_cap");
        b = bits_of(1.0f / (float)(hz > 0 ? hz : 60));
        __atomic_store_n(&g_cap_bits, b, __ATOMIC_RELAXED);
    }
    return f32_of(b);
}

uint64_t rl_frame_count(void) { return __atomic_load_n(&g_frames, __ATOMIC_RELAXED); }

/** @brief The guest's picture size: width in the low word, height above. */
static uint64_t g_picture;

void rl_frame_set_picture(uint32_t width, uint32_t height)
{
    __atomic_store_n(&g_picture, (uint64_t)height << 32 | width, __ATOMIC_RELAXED);
}

void rl_frame_picture(uint32_t *width, uint32_t *height)
{
    uint64_t v = __atomic_load_n(&g_picture, __ATOMIC_RELAXED);
    *width = (uint32_t)v;
    *height = (uint32_t)(v >> 32);
}

double rl_time_seconds(void) { return (double)rl_guest_clock_ns() * 1e-9; }

void rl_frame_reset(void)
{
    __atomic_store_n(&g_last_ns, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_seconds_bits, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_frames, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cap_bits, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_picture, 0, __ATOMIC_RELAXED);
}

typedef struct pad_slot {
    uint32_t seq;
    uint32_t connected, buttons, lx, ly, rx, ry;
} pad_slot;

static pad_slot g_pads[RL_PAD_PLAYERS];

void rl_pad_publish(uint32_t player, const rl_pad_state *s)
{
    if (player >= RL_PAD_PLAYERS)
        return;
    pad_slot *p = &g_pads[player];
    uint32_t q = __atomic_load_n(&p->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&p->seq, q + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&p->connected, s->connected ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&p->buttons, s->buttons & RL_PAD_ALL, __ATOMIC_RELAXED);
    __atomic_store_n(&p->lx, bits_of(s->lx), __ATOMIC_RELAXED);
    __atomic_store_n(&p->ly, bits_of(s->ly), __ATOMIC_RELAXED);
    __atomic_store_n(&p->rx, bits_of(s->rx), __ATOMIC_RELAXED);
    __atomic_store_n(&p->ry, bits_of(s->ry), __ATOMIC_RELAXED);
    __atomic_store_n(&p->seq, q + 2, __ATOMIC_RELEASE);
}

typedef struct pad_filter {
    rl_pad_filter_fn *fn;
    void *user;
    int32_t mod;
} pad_filter;

static pad_filter g_filters[RL_PAD_FILTERS_MAX];
static uint32_t g_nfilters;

int rl_pad_filter_add(rl_pad_filter_fn *fn, void *user, int32_t mod)
{
    uint32_t n = __atomic_load_n(&g_nfilters, __ATOMIC_ACQUIRE);
    if (!fn || n >= RL_PAD_FILTERS_MAX)
        return -1;
    g_filters[n] = (pad_filter){ fn, user, mod };
    __atomic_store_n(&g_nfilters, n + 1, __ATOMIC_RELEASE);
    return 0;
}

void rl_pad_filter(uint32_t player, rl_pad_state *s)
{
    uint32_t n = __atomic_load_n(&g_nfilters, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        const pad_filter *f = &g_filters[i];
        if (f->mod < 0 || rl_mod_on((uint32_t)f->mod)) {
            f->fn(player, s, f->user);
            s->buttons &= RL_PAD_ALL;
        }
    }
}

void rl_pad_filters_reset(void) { __atomic_store_n(&g_nfilters, 0, __ATOMIC_RELEASE); }

rl_pad_state rl_pad_read(uint32_t player)
{
    rl_pad_state s;
    memset(&s, 0, sizeof s);
    if (player >= RL_PAD_PLAYERS)
        return s;
    pad_slot *p = &g_pads[player];
    for (;;) {
        uint32_t q = __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE);
        if (q & 1u)
            continue;
        s.connected = __atomic_load_n(&p->connected, __ATOMIC_RELAXED) != 0;
        s.buttons = __atomic_load_n(&p->buttons, __ATOMIC_RELAXED);
        s.lx = f32_of(__atomic_load_n(&p->lx, __ATOMIC_RELAXED));
        s.ly = f32_of(__atomic_load_n(&p->ly, __ATOMIC_RELAXED));
        s.rx = f32_of(__atomic_load_n(&p->rx, __ATOMIC_RELAXED));
        s.ry = f32_of(__atomic_load_n(&p->ry, __ATOMIC_RELAXED));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&p->seq, __ATOMIC_RELAXED) == q)
            return s;
    }
}
