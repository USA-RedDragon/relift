/**
 * @file frame.c
 * @brief The measured frame time and the published pads (relift/frame.h, relift/pad.h).
 */
#include "core.h"
#include "vkacct.h"

#include <relift/control.h>
#include <relift/fps.h>
#include <relift/frame.h>
#include <relift/mods.h>
#include <relift/pad.h>
#include <relift/perf.h>
#include <relift/settings.h>

#include <pthread.h>
#include <string.h>

static uint64_t g_last_ns;
static uint64_t g_frame_time_ns;

void rl_set_frame_time_ns(uint64_t ns) { __atomic_store_n(&g_frame_time_ns, ns, __ATOMIC_RELEASE); }

static uint64_t frame_time_ns(void)
{
    uint64_t ns = __atomic_load_n(&g_frame_time_ns, __ATOMIC_ACQUIRE);
    return ns ? ns : rl_guest_clock_ns();
}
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
    uint64_t now = frame_time_ns();
    uint64_t prev = __atomic_exchange_n(&g_last_ns, now, __ATOMIC_ACQ_REL);
#ifndef __wasi__
    rl_fps_frame(now);
    rl_vkacct_tick(RL_VKACCT_FROM_GUEST);
    rl_perf_guest_frame();
    rl_control_start();
#endif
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

/** @brief Watched program prefixes (rl_frame_watch_program) and the frame each last ran in, plus 1. */
static char g_watch[RL_FRAME_WATCHES][65];
static uint64_t g_watch_seen[RL_FRAME_WATCHES];
static uint32_t g_nwatch;
static pthread_mutex_t g_watch_lock = PTHREAD_MUTEX_INITIALIZER;

static int watch_find(const char *prefix, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(g_watch[i], prefix))
            return (int)i;
    return -1;
}

bool rl_frame_watch_program(const char *prefix)
{
    size_t len = prefix ? strlen(prefix) : 0;
    if (len < 8 || len > 64 || strspn(prefix, "0123456789abcdef") != len)
        return false;
    if (watch_find(prefix, __atomic_load_n(&g_nwatch, __ATOMIC_ACQUIRE)) >= 0)
        return true;
    pthread_mutex_lock(&g_watch_lock);
    uint32_t n = g_nwatch;
    bool ok = watch_find(prefix, n) >= 0;
    if (!ok && n < RL_FRAME_WATCHES) {
        memcpy(g_watch[n], prefix, len + 1);
        __atomic_store_n(&g_nwatch, n + 1, __ATOMIC_RELEASE);
        ok = true;
    }
    pthread_mutex_unlock(&g_watch_lock);
    return ok;
}

uint64_t rl_frame_program_seen(const char *prefix)
{
    int i = prefix ? watch_find(prefix, __atomic_load_n(&g_nwatch, __ATOMIC_ACQUIRE)) : -1;
    uint64_t v = i >= 0 ? __atomic_load_n(&g_watch_seen[i], __ATOMIC_RELAXED) : 0;
    return v ? v - 1 : 0;
}

void rl_frame_program_ran(const char *key)
{
    uint32_t n = __atomic_load_n(&g_nwatch, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n && key; i++)
        if (!strncmp(key, g_watch[i], strlen(g_watch[i])))
            __atomic_store_n(&g_watch_seen[i], rl_frame_count() + 1, __ATOMIC_RELAXED);
}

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

double rl_time_seconds(void) { return (double)frame_time_ns() * 1e-9; }

void rl_frame_reset(void)
{
    __atomic_store_n(&g_last_ns, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_seconds_bits, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_frames, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cap_bits, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_picture, 0, __ATOMIC_RELAXED);
    pthread_mutex_lock(&g_watch_lock);
    __atomic_store_n(&g_nwatch, 0, __ATOMIC_RELEASE);
    memset(g_watch_seen, 0, sizeof g_watch_seen);
    pthread_mutex_unlock(&g_watch_lock);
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
