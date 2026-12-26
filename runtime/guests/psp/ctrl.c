/**
 * @file ctrl.c
 * @brief sceCtrl (display.h): the pad as relift's `psp` native ports read
 * it (the input script included), sampled at each vertical blank (cycle 0)
 * or every sampling cycle into a ring of the last 64 samples, with the
 * latch of presses and releases since the last sceCtrlReadLatch. In digital
 * mode the stick reads centred (128, 128). A sample is 16 bytes: time stamp
 * (microseconds), buttons, stick x and y, six reserved bytes of 0. The
 * ring starts full, as the firmware's has sampled since boot, with one
 * sample not read yet.
 */
#include "display.h"

#include <relift/finish.h>
#include <relift/ports.h>

#include <stdlib.h>

enum {
    SCE_INVALID_SIZE = 0x80000104u,
    SCE_INVALID_MODE = 0x80000107u,
    SCE_INVALID_VALUE = 0x800001FEu,
    SCE_INVALID_POINTER = 0x80000023u,
};

/** @brief What a controller call costs on the clock. */
#define CALL_US 1u

#define RING 64u
#define BUTTONS 12u

extern const rl_port_decl rl_psp_ports[];
extern const uint32_t rl_psp_ports_count;

typedef struct sample {
    uint32_t ts, buttons;
    uint8_t lx, ly;
} sample;

typedef struct ctrl {
    rl_psp *owner;
    uint32_t mode, cycle;
    sample ring[RING];
    uint64_t n, read_n, next_us;
    uint32_t prev, count, make, brk, press, release;
    /** @brief sceCtrlSetIdleCancelThreshold's values, -1 for unset. */
    int32_t idle_reset, idle_back;
    bool resolved;
    rl_control_ref ref[BUTTONS + 2];
} ctrl;

static const char *const g_names[BUTTONS + 2] = {"select", "start",  "up",    "right", "down",   "left",    "l",
                                                 "r",      "triangle", "circle", "cross", "square", "stick_x", "stick_y"};
static const uint32_t g_bits[BUTTONS] = {0x1u,   0x8u,    0x10u,   0x20u,   0x40u,   0x80u,
                                         0x100u, 0x200u, 0x1000u, 0x2000u, 0x4000u, 0x8000u};

static ctrl *g_ctrl;

static ctrl *state(rl_psp *m)
{
    if (g_ctrl && g_ctrl->owner == m)
        return g_ctrl;
    if (!g_ctrl && !(g_ctrl = malloc(sizeof *g_ctrl)))
        rl_stop("host memory", "no host memory for the controller");
    memset(g_ctrl, 0, sizeof *g_ctrl);
    g_ctrl->owner = m;
    g_ctrl->idle_reset = g_ctrl->idle_back = -1;
    for (unsigned i = 0; i < RING; i++)
        g_ctrl->ring[i] = (sample){.lx = 128, .ly = 128};
    g_ctrl->n = RING;
    g_ctrl->read_n = RING - 1;
    return g_ctrl;
}

static uint8_t axis(float v, bool flip)
{
    if (flip)
        v = -v;
    float x = 128.0f + v * 128.0f;
    return x < 0.0f ? 0 : x > 255.0f ? 255 : (uint8_t)x;
}

static void resolve(ctrl *k)
{
    if (k->resolved)
        return;
    if (rl_ports_find("p1", "cross") == RL_PORT_NONE)
        rl_ports_declare(rl_psp_ports, rl_psp_ports_count);
    k->resolved = true;
    for (unsigned i = 0; i < BUTTONS + 2; i++)
        k->ref[i] = rl_ports_find("p1", g_names[i]);
}

static void take(ctrl *k, uint64_t us)
{
    resolve(k);
    sample s = {.ts = (uint32_t)us, .lx = 128, .ly = 128};
    for (unsigned i = 0; i < BUTTONS; i++)
        if (k->ref[i] != RL_PORT_NONE && rl_ports_read(k->ref[i]) >= 0.5f)
            s.buttons |= g_bits[i];
    if (k->mode == 1) {
        s.lx = axis(k->ref[BUTTONS] != RL_PORT_NONE ? rl_ports_read(k->ref[BUTTONS]) : 0.0f, false);
        s.ly = axis(k->ref[BUTTONS + 1] != RL_PORT_NONE ? rl_ports_read(k->ref[BUTTONS + 1]) : 0.0f, true);
    }
    k->ring[k->n % RING] = s;
    k->n++;
    k->count++;
    k->make |= s.buttons & ~k->prev;
    k->brk |= k->prev & ~s.buttons;
    k->press |= s.buttons;
    k->release |= ~s.buttons;
    k->prev = s.buttons;
}

void rl_psp_ctrl_vblank(rl_psp *m, uint64_t us)
{
    ctrl *k = state(m);
    if (!k->cycle)
        take(k, us);
}

static void sync(rl_psp *m, ctrl *k)
{
    rl_psp_display_sync(m);
    if (!k->cycle)
        return;
    if (k->next_us + (uint64_t)RING * k->cycle < m->now) {
        uint64_t skip = (m->now - k->next_us) / k->cycle - RING;
        k->n += skip;
        k->next_us += skip * k->cycle;
    }
    while (k->next_us <= m->now) {
        take(k, k->next_us);
        k->next_us += k->cycle;
    }
}

static uint64_t next_sample(rl_psp *m, ctrl *k) { return k->cycle ? k->next_us : rl_psp_display_next_vblank(m); }

static void put(rl_psp *m, uint32_t va, const sample *s, bool neg)
{
    uint8_t b[16] = {0};
    uint32_t buttons = neg ? ~s->buttons : s->buttons;
    memcpy(b, &s->ts, 4);
    memcpy(b + 4, &buttons, 4);
    b[8] = s->lx;
    b[9] = s->ly;
    uint8_t *p = rl_psp_ptr(m, va, 16);
    if (p)
        memcpy(p, b, 16);
}

static int32_t buffer(rl_psp *m, rl_ctx *c, ctrl *k, uint32_t va, int32_t count, bool neg, bool wait)
{
    if (count < 0 || count > (int32_t)RING)
        return (int32_t)SCE_INVALID_SIZE;
    sync(m, k);
    uint64_t have;
    if (wait) {
        if (k->n == k->read_n) {
            rl_psp_wait_until(m, c, next_sample(m, k), false);
            sync(m, k);
        }
        have = k->n - k->read_n;
        k->read_n = k->n;
    } else {
        have = k->n;
    }
    if (have > RING)
        have = RING;
    uint32_t n = (uint32_t)(have < (uint64_t)count ? have : (uint64_t)count);
    for (uint32_t i = 0; i < n; i++)
        put(m, va + i * 16u, &k->ring[(k->n - n + i) % RING], neg);
    return (int32_t)n;
}

static int32_t latch(rl_psp *m, ctrl *k, uint32_t va, bool reset)
{
    sync(m, k);
    uint32_t w[4] = {k->make, k->brk, k->press, k->release};
    uint8_t *p = rl_psp_ptr(m, va, 16);
    if (p)
        memcpy(p, w, 16);
    int32_t r = (int32_t)k->count;
    if (reset)
        k->count = k->make = k->brk = k->press = k->release = 0;
    return r;
}

#define RET(v)                                                                                                         \
    do {                                                                                                               \
        rl_psp_ret(c, (uint32_t)(v));                                                                                  \
        return true;                                                                                                   \
    } while (0)

static int32_t get_idle(rl_psp *m, ctrl *k, uint32_t a0, uint32_t a1)
{
    if ((a0 && !rl_psp_ptr(m, a0, 4)) || (a1 && !rl_psp_ptr(m, a1, 4)))
        return (int32_t)SCE_INVALID_POINTER;
    if (a0)
        rl_psp_wr32(m, a0, (uint32_t)k->idle_reset);
    if (a1)
        rl_psp_wr32(m, a1, (uint32_t)k->idle_back);
    return 0;
}

static int32_t set_idle(ctrl *k, int32_t reset, int32_t back)
{
    if (reset < -1 || reset > 128 || back < -1 || back > 128)
        return (int32_t)SCE_INVALID_VALUE;
    k->idle_reset = reset;
    k->idle_back = back;
    return 0;
}

bool rl_psp_ctrl_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc)
{
    *rc = 0;
    uint32_t a0 = rl_psp_arg(c, 0), a1 = rl_psp_arg(c, 1);
    if (id < RL_PSP_HLE_CTRL_SET_SAMPLING_CYCLE || id > RL_PSP_HLE_CTRL_SET_IDLE_CANCEL_THRESHOLD)
        return false;
    rl_psp_tick(m, CALL_US);
    switch (id) {
    case RL_PSP_HLE_CTRL_SET_SAMPLING_CYCLE: {
        ctrl *k = state(m);
        if (a0 && (a0 < 5555u || a0 > 20000u))
            RET(SCE_INVALID_VALUE);
        sync(m, k);
        uint32_t old = k->cycle;
        k->cycle = a0;
        k->next_us = m->now + a0;
        RET(old);
    }
    case RL_PSP_HLE_CTRL_GET_SAMPLING_CYCLE:
        rl_psp_wr32(m, a0, state(m)->cycle);
        RET(0);
    case RL_PSP_HLE_CTRL_SET_SAMPLING_MODE: {
        ctrl *k = state(m);
        if (a0 > 1)
            RET(SCE_INVALID_MODE);
        sync(m, k);
        uint32_t old = k->mode;
        k->mode = a0;
        RET(old);
    }
    case RL_PSP_HLE_CTRL_GET_SAMPLING_MODE:
        rl_psp_wr32(m, a0, state(m)->mode);
        RET(0);
    case RL_PSP_HLE_CTRL_PEEK_BUFFER_POSITIVE:
    case RL_PSP_HLE_CTRL_PEEK_BUFFER_NEGATIVE:
        RET(buffer(m, c, state(m), a0, (int32_t)a1, id == RL_PSP_HLE_CTRL_PEEK_BUFFER_NEGATIVE, false));
    case RL_PSP_HLE_CTRL_READ_BUFFER_POSITIVE:
    case RL_PSP_HLE_CTRL_READ_BUFFER_NEGATIVE:
        RET(buffer(m, c, state(m), a0, (int32_t)a1, id == RL_PSP_HLE_CTRL_READ_BUFFER_NEGATIVE, true));
    case RL_PSP_HLE_CTRL_PEEK_LATCH:
        RET(latch(m, state(m), a0, false));
    case RL_PSP_HLE_CTRL_READ_LATCH:
        RET(latch(m, state(m), a0, true));
    case RL_PSP_HLE_CTRL_GET_IDLE_CANCEL_THRESHOLD:
        RET(get_idle(m, state(m), a0, a1));
    case RL_PSP_HLE_CTRL_SET_IDLE_CANCEL_THRESHOLD:
        RET(set_idle(state(m), (int32_t)a0, (int32_t)a1));
    default:
        return false;
    }
}
