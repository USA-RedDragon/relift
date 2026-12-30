/**
 * @file sysmods.c
 * @brief The system modules a wut program's start-up and WHB loop call:
 * proc_ui (the foreground loop), nn_ac and nsysnet (a console with no
 * network: sockets exist and drop what they send), vpad (a GamePad from
 * host input), and the separate FSA filesystem module.
 *
 * Settings (environment):
 * - RELIFT_WIIU_FRAMES=N: ProcUIProcessMessages answers EXITING once N
 *   frames have been flipped (GX2SwapScanBuffers), so a headless run ends.
 */
#include "wiiu.h"
#include "gx2_gpu.h"

#include <relift/ports.h>
#include <relift/screens.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static void ret(rl_ctx *c, uint32_t v) { c->r[3] = v; }

/* ---- proc_ui ---- */

enum { PROCUI_IN_FOREGROUND = 0, PROCUI_EXITING = 3 };

static struct {
    uint32_t fn, param, prio;
} g_procui_cb[6];

/** @brief ProcUIInit(saveCallback) and ProcUIInitEx(saveCallback, arg). */
static uint64_t procui_init_ex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    /* The save callback runs when the HOME menu releases the foreground, which never happens here. */
    return c->lr;
}

static uint64_t procui_register_callback(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t t = arg(c, 0);
    if (t < 6) {
        g_procui_cb[t].fn = arg(c, 1);
        g_procui_cb[t].param = arg(c, 2);
        g_procui_cb[t].prio = arg(c, 3);
    }
    return c->lr;
}

/** @brief ProcUIProcessMessages(block): in the foreground until RELIFT_WIIU_FRAMES flips, then exiting. */
static uint64_t procui_process(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
    return RL_PENDING;
    const char *n = getenv("RELIFT_WIIU_FRAMES");
    uint32_t status = PROCUI_IN_FOREGROUND;
    if (rl_wiiu_window_quit() || (n && *n && rl_wiiu_gx2_flips() >= (uint32_t)strtoul(n, NULL, 10)))
        status = PROCUI_EXITING;
    ret(c, status);
    return c->lr;
}

static uint64_t returns_void(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

static uint64_t returns_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 0);
    return c->lr;
}

/* ---- nsysnet: a console with no network ---- */

static uint32_t g_next_socket = 1;
static uint64_t g_dropped_bytes;

/** @brief socket(domain, type, protocol): a socket of the null network. */
static uint64_t net_socket(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, __atomic_fetch_add(&g_next_socket, 1, __ATOMIC_RELAXED));
    return c->lr;
}

/** @brief send and sendto: every byte is sent, to nowhere. */
static uint64_t net_send(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    __atomic_fetch_add(&g_dropped_bytes, arg(c, 2), __ATOMIC_RELAXED);
    ret(c, arg(c, 2));
    return c->lr;
}

/** @brief recv: -1, with socketlasterr answering EWOULDBLOCK (6 in nsysnet's numbering): nothing ever arrives. */
static uint64_t net_recv(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, (uint32_t)-1);
    return c->lr;
}

static uint64_t net_lasterr(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 6);
    return c->lr;
}

/** @brief htonl and htons: the identity on a big-endian CPU. */
static uint64_t net_identity(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

static uint64_t net_htons(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, arg(c, 0) & 0xFFFF);
    return c->lr;
}

/* ---- vpad: one GamePad on port p1 ---- */

#define VPAD_STATUS_SIZE 0xACu


static const rl_control_decl vpad_controls[] = {
    {"a", RL_CONTROL_BUTTON, "gamepad:east,key:x", "A"},
    {"b", RL_CONTROL_BUTTON, "gamepad:south,key:z", "B"},
    {"x", RL_CONTROL_BUTTON, "gamepad:north,key:c", "X"},
    {"y", RL_CONTROL_BUTTON, "gamepad:west,key:v", "Y"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,key:left", "D-pad left"},
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,key:right", "D-pad right"},
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,key:up", "D-pad up"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,key:down", "D-pad down"},
    {"zl", RL_CONTROL_BUTTON, "gamepad:left_trigger,key:q", "ZL"},
    {"zr", RL_CONTROL_BUTTON, "gamepad:right_trigger,key:e", "ZR"},
    {"l", RL_CONTROL_BUTTON, "gamepad:left_shoulder,key:1", "L"},
    {"r", RL_CONTROL_BUTTON, "gamepad:right_shoulder,key:3", "R"},
    {"plus", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Plus"},
    {"minus", RL_CONTROL_BUTTON, "gamepad:back,key:backspace", "Minus"},
    {"home", RL_CONTROL_BUTTON, "gamepad:guide", "Home"},
    {"stick_l", RL_CONTROL_BUTTON, "gamepad:left_stick", "Left stick press"},
    {"stick_r", RL_CONTROL_BUTTON, "gamepad:right_stick", "Right stick press"},
    {"lstick_x", RL_CONTROL_AXIS, "gamepad:left_x,key:a-,key:d+", "Left stick horizontal"},
    {"lstick_y", RL_CONTROL_AXIS, "gamepad:left_y,key:s-,key:w+", "Left stick vertical"},
    {"rstick_x", RL_CONTROL_AXIS, "gamepad:right_x,key:j-,key:l+", "Right stick horizontal"},
    {"rstick_y", RL_CONTROL_AXIS, "gamepad:right_y,key:k-,key:i+", "Right stick vertical"},
};
static const uint32_t vpad_masks[] = {
    0x8000, 0x4000, 0x2000, 0x1000, 0x0800, 0x0400, 0x0200, 0x0100,
    0x0080, 0x0040, 0x0020, 0x0010, 0x0008, 0x0004, 0x0002, 0x40000, 0x20000,
};
enum { VPAD_BUTTONS = sizeof vpad_masks / sizeof *vpad_masks };
_Static_assert(sizeof vpad_controls / sizeof *vpad_controls == VPAD_BUTTONS + 4, "VPAD controls");

__attribute__((constructor)) static void vpad_declare(void)
{
    static const rl_port_decl port = {"p1", "Wii U GamePad", VPAD_BUTTONS + 4, vpad_controls};
    rl_ports_declare(&port, 1);
}

static pthread_mutex_t g_vpad_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_vpad_hold;
static rl_window *g_vpad_window;

/** @brief Connects the main window for DRC hit testing, or NULL for headless runs. */
void rl_wiiu_vpad_window(rl_window *win)
{
    pthread_mutex_lock(&g_vpad_lock);
    g_vpad_window = win;
    g_vpad_hold = 0;
    pthread_mutex_unlock(&g_vpad_lock);
}


enum { DRC_W = 854, DRC_H = 480, TP_LEFT = 92, TP_TOP = 3841, TP_XSPAN = 3883, TP_YSPAN = 3694 };

static rl_screens_pen vpad_pen(const rl_input_snapshot *s)
{
    pthread_mutex_lock(&g_vpad_lock);
    rl_window *window = g_vpad_window;
    pthread_mutex_unlock(&g_vpad_lock);
    return window ? rl_wiiu_gx2_touch(window, s) : (rl_screens_pen){0};
}

static void vpad_touch(uint8_t *mem, uint32_t buf, rl_screens_pen pen)
{
    uint32_t x = pen.down ? TP_LEFT + (pen.x * TP_XSPAN + DRC_W - 1) / DRC_W : 0;
    uint32_t y = pen.down ? TP_TOP - (pen.y * TP_YSPAN + DRC_H - 1) / DRC_H : 0;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t at = buf + 0x52 + 8 * i;
        rl_wiiu_st32(mem, at, x << 16 | y);
        rl_wiiu_st32(mem, at + 4, pen.down ? 1u << 16 : 3);
    }
}

static uint32_t vpad_touch_axis(int raw, uint32_t span, uint32_t pixels)
{
    if (raw <= 0)
        return 0;
    if ((uint32_t)raw >= span)
        return pixels - 1;
    return (uint32_t)raw * pixels / span;
}

static void vpad_calibrate(uint8_t *mem, uint32_t src, uint32_t dst, uint32_t w, uint32_t h)
{
    if (!src || !dst || !rl_wiiu_span(src, 8, RL_VM_R) || !rl_wiiu_span(dst, 8, RL_VM_W))
        return;
    uint32_t flags = rl_wiiu_ld32(mem, src + 4);
    uint32_t x = 0, y = 0;
    if (flags >> 16) {
        x = vpad_touch_axis((int)rl_wiiu_ld16(mem, src) - TP_LEFT, TP_XSPAN, w);
        y = vpad_touch_axis(TP_TOP - (int)rl_wiiu_ld16(mem, src + 2), TP_YSPAN, h);
    }
    rl_wiiu_st32(mem, dst, x << 16 | y);
    rl_wiiu_st32(mem, dst + 4, flags);
}

static uint64_t vpad_calibrate_720p(rl_ctx *c, uint8_t *mem)
{
    if (arg(c, 0) == 0)
        vpad_calibrate(mem, arg(c, 2), arg(c, 1), 1280, 720);
    return c->lr;
}

static uint64_t vpad_calibrate_ex(rl_ctx *c, uint8_t *mem)
{
    static const uint16_t sizes[][2] = {{1920, 1080}, {1280, 720}, {DRC_W, DRC_H}};
    uint32_t res = arg(c, 1);
    if (arg(c, 0) == 0 && res < sizeof sizes / sizeof *sizes)
        vpad_calibrate(mem, arg(c, 3), arg(c, 2), sizes[res][0], sizes[res][1]);
    return c->lr;
}

static float vpad_control(unsigned i, const rl_input_snapshot *s)
{
    return rl_ports_eval(rl_ports_find("p1", vpad_controls[i].id), s);
}

/** @brief VPADRead(chan, buffers, count, &error): one sample of the current GamePad. */
static uint64_t vpad_read(rl_ctx *c, uint8_t *mem)
{
    uint32_t buf = arg(c, 1), err = arg(c, 3), status;
    if (err && !rl_wiiu_span(err, 4, RL_VM_W)) {
        ret(c, 0);
        return c->lr;
    }
    if (arg(c, 0) != 0) {
        status = (uint32_t)-2;
    } else if ((int32_t)arg(c, 2) <= 0 || !buf || !rl_wiiu_span(buf, VPAD_STATUS_SIZE, RL_VM_W)) {
        status = (uint32_t)-1;
    } else {
        rl_input_snapshot s;
        rl_ports_script_frame(rl_wiiu_gx2_flips());
        rl_input_sample(&s);
        rl_screens_pen pen = vpad_pen(&s);
        pthread_mutex_lock(&g_vpad_lock);
        uint32_t held = 0;
        for (unsigned i = 0; i < VPAD_BUTTONS; i++)
            if (vpad_control(i, &s) >= 0.5f)
                held |= vpad_masks[i];

        bool connected = s.pads[0].connected || held || g_vpad_hold || pen.down;
        float sticks[4];
        for (unsigned i = 0; i < 4; i++) {
            sticks[i] = vpad_control(VPAD_BUTTONS + i, &s);
            connected |= sticks[i] != 0.0f;
        }
        if (connected) {
            memset(mem + buf, 0, VPAD_STATUS_SIZE);
            rl_wiiu_st32(mem, buf, held);
            rl_wiiu_st32(mem, buf + 4, held & ~g_vpad_hold);
            rl_wiiu_st32(mem, buf + 8, g_vpad_hold & ~held);
            for (unsigned i = 0; i < 4; i++) {
                uint32_t bits;
                memcpy(&bits, &sticks[i], sizeof bits);
                rl_wiiu_st32(mem, buf + 0xc + 4 * i, bits);
            }
            vpad_touch(mem, buf, pen);
        }
        g_vpad_hold = held;
        pthread_mutex_unlock(&g_vpad_lock);
        status = connected ? 0 : (uint32_t)-2;
    }
    if (err)
        rl_wiiu_st32(mem, err, status);
    ret(c, status == 0 ? 1 : 0);
    return c->lr;
}

/* ---- the table ---- */

static const struct {
    const char *name;
    rl_fn fn;
} g_fns[] = {
    {"ProcUIInit", procui_init_ex},
    {"ProcUIInitEx", procui_init_ex},
    {"ProcUIRegisterCallback", procui_register_callback},
    {"ProcUIProcessMessages", procui_process},
    {"ProcUISubProcessMessages", procui_process},
    {"ProcUIDrawDoneRelease", returns_void},
    {"ProcUIShutdown", returns_void},
    {"ACInitialize", returns_zero},
    {"ACConnectAsync", returns_zero},
    {"ACClose", returns_zero},
    {"ACFinalize", returns_void},
    {"socket_lib_init", returns_zero},
    {"socket_lib_finish", returns_zero},
    {"set_multicast_state", returns_zero},
    {"socket", net_socket},
    {"setsockopt", returns_zero},
    {"send", net_send},
    {"sendto", net_send},
    {"recv", net_recv},
    {"shutdown", returns_zero},
    {"socketclose", returns_zero},
    {"socketlasterr", net_lasterr},
    {"htonl", net_identity},
    {"htons", net_htons},
    {"VPADGetTPCalibratedPoint", vpad_calibrate_720p},
    {"VPADGetTPCalibratedPointEx", vpad_calibrate_ex},
    {"VPADRead", vpad_read},
    {"VPADSetGyroAngle", returns_void},
};

rl_fn rl_wiiu_sys_find(const char *name)
{
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; i++)
        if (strcmp(g_fns[i].name, name) == 0)
            return g_fns[i].fn;
    return rl_wiiu_fs_find(name);
}
