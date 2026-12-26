/**
 * @file ctrl.c
 * @brief SceCtrl and SceTouch: the pad and the front touch panel as
 * relift's `vita` native ports read them (port `p1` and port `touch`, so the
 * input script drives them), sampled at each vertical blank (display.c) into
 * a ring of the last 64 samples.
 *
 * Signatures, structures, button bits and error codes are vita-headers'
 * (MIT) psp2common/ctrl.h and psp2/touch.h. A pad sample is SceCtrlData (32
 * bytes: time stamp in microseconds of process time, buttons, the left and
 * right sticks, the pressure bytes and reserved bytes, which read 0: the
 * handheld's buttons have no pressure). In digital mode (the default) both
 * sticks read centred, 128. The shoulder buttons are SCE_CTRL_LTRIGGER and
 * SCE_CTRL_RTRIGGER, as on the handheld. Port 0 is the handheld's own pad;
 * port 1 reads the same, as the PS TV's first controller does.
 *
 * The front panel reports one finger at most: its id (one more for each new
 * touch), force 128, and its position on the panel's 1920 x 1088 grid. The
 * back panel reports none. A panel reports only while its sampling state is
 * started.
 */
#include "vita.h"

#include <relift/ports.h>

#include <string.h>

/** @name Error codes. */
/** @{ */
#define SCE_CTRL_ERROR_INVALID_ARG 0x80340001u
#define SCE_CTRL_ERROR_INVALID_MODE 0x80340022u
#define SCE_TOUCH_ERROR_INVALID_ARG 0x80350001u
/** @} */

#define RING 64u
#define BUTTONS 12u
#define AXES 4u
#define CTRL_DATA 32u
#define TOUCH_DATA 0x90u
#define TOUCH_W 1920u
#define TOUCH_H 1088u

extern const rl_port_decl rl_vita_ports[];
extern const uint32_t rl_vita_ports_count;

typedef struct pad {
    uint64_t ts;
    uint32_t buttons;
    uint8_t axis[AXES];
} pad;

typedef struct touch {
    uint64_t ts;
    bool down;
    uint8_t id;
    uint16_t x, y;
} touch;

static const char *const g_names[BUTTONS + AXES] = { "select", "start", "up",       "right",  "down",  "left",
                                                     "l",      "r",     "triangle", "circle", "cross", "square",
                                                     "lstick_x", "lstick_y", "rstick_x", "rstick_y" };
static const uint32_t g_bits[BUTTONS] = { 0x1u,   0x8u,   0x10u,   0x20u,   0x40u,   0x80u,
                                          0x100u, 0x200u, 0x1000u, 0x2000u, 0x4000u, 0x8000u };

static struct {
    bool resolved;
    rl_control_ref ref[BUTTONS + AXES];
    rl_control_ref touch[3];
    uint32_t mode;
    pad ring[RING];
    uint64_t n;
    uint64_t read_n;
    touch tring[RING];
    uint64_t tn;
    uint64_t tread_n;
    bool sampling[2];
    bool force[2];
    bool was_down;
    uint8_t next_id;
    uint64_t boot;
} K;

bool vita_ctrl_declare(void)
{
    return rl_ports_find("p1", "cross") != RL_PORT_NONE || rl_ports_declare(rl_vita_ports, rl_vita_ports_count);
}

static void resolve(void)
{
    if (K.resolved && K.boot == vita_p.start_ns)
        return;
    memset(&K, 0, sizeof K);
    K.boot = vita_p.start_ns;
    if (!vita_ctrl_declare())
        return;
    K.resolved = true;
    for (unsigned i = 0; i < BUTTONS + AXES; i++)
        K.ref[i] = rl_ports_find("p1", g_names[i]);
    K.touch[0] = rl_ports_find("touch", "press");
    K.touch[1] = rl_ports_find("touch", "x");
    K.touch[2] = rl_ports_find("touch", "y");
}

static float read_ref(rl_control_ref r) { return r == RL_PORT_NONE ? 0.0f : rl_ports_read(r); }

static uint8_t axis(float v, bool flip)
{
    if (flip)
        v = -v;
    float x = 128.0f + v * 128.0f;
    return x < 0.0f ? 0 : x > 255.0f ? 255 : (uint8_t)x;
}

static uint64_t now_us(void) { return (rl_clock_ns() - vita_p.start_ns) / 1000u; }

void vita_ctrl_vblank(uint64_t vcount)
{
    (void)vcount;
    resolve();
    uint64_t ts = now_us();
    pad s = { .ts = ts, .axis = { 128, 128, 128, 128 } };
    for (unsigned i = 0; i < BUTTONS; i++)
        if (read_ref(K.ref[i]) >= 0.5f)
            s.buttons |= g_bits[i];
    if (K.mode != 0)
        for (unsigned i = 0; i < AXES; i++)
            s.axis[i] = axis(read_ref(K.ref[BUTTONS + i]), (i & 1u) != 0);
    K.ring[K.n % RING] = s;
    K.n++;
    touch f = { .ts = ts };
    if (read_ref(K.touch[0]) >= 0.5f) {
        if (!K.was_down)
            K.next_id++;
        float x = read_ref(K.touch[1]), y = read_ref(K.touch[2]);
        x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        y = y < 0.0f ? 0.0f : y > 1.0f ? 1.0f : y;
        f.down = true;
        f.id = K.next_id;
        f.x = (uint16_t)(x * (float)(TOUCH_W - 1u) + 0.5f);
        f.y = (uint16_t)(y * (float)(TOUCH_H - 1u) + 0.5f);
    }
    K.was_down = f.down;
    K.tring[K.tn % RING] = f;
    K.tn++;
}

static void put_pad(uint32_t va, const pad *s, bool negative)
{
    uint8_t b[CTRL_DATA] = { 0 };
    uint32_t buttons = negative ? ~s->buttons : s->buttons;
    memcpy(b, &s->ts, 8);
    memcpy(b + 8, &buttons, 4);
    memcpy(b + 12, s->axis, AXES);
    vita_write(va, b, sizeof b);
}

/** @brief The samples of a buffer call: the newest count (Peek), or those not read yet, waiting for one (Read). */
static int pad_buffer(rl_ctx *c, vita_thread *t, bool negative, bool wait)
{
    resolve();
    uint32_t port = c->r[0], va = c->r[1];
    int32_t count = (int32_t)c->r[2];
    if (port > 1u || count < 1 || count > (int32_t)RING || !va || !vita_mem_ok(va, (uint32_t)count * CTRL_DATA, true)) {
        c->r[0] = SCE_CTRL_ERROR_INVALID_ARG;
        return RL_OK;
    }
    if (!K.n)
        vita_ctrl_vblank(0);
    uint64_t have = K.n;
    if (wait) {
        if (K.n == K.read_n)
            vita_vblank_wait(t, vita_vcount() + 1u);
        have = K.n - K.read_n;
        K.read_n = K.n;
    }
    if (have > RING)
        have = RING;
    uint32_t n = (uint32_t)(have < (uint64_t)count ? have : (uint64_t)count);
    for (uint32_t i = 0; i < n; i++)
        put_pad(va + i * CTRL_DATA, &K.ring[(K.n - n + i) % RING], negative);
    c->r[0] = n;
    return RL_OK;
}

static int peek_positive(rl_ctx *c, vita_thread *t) { return pad_buffer(c, t, false, false); }
static int peek_negative(rl_ctx *c, vita_thread *t) { return pad_buffer(c, t, true, false); }
static int read_positive(rl_ctx *c, vita_thread *t) { return pad_buffer(c, t, false, true); }
static int read_negative(rl_ctx *c, vita_thread *t) { return pad_buffer(c, t, true, true); }

static int set_sampling_mode(rl_ctx *c, vita_thread *t)
{
    (void)t;
    resolve();
    uint32_t mode = c->r[0];
    if (mode > 2u) {
        c->r[0] = SCE_CTRL_ERROR_INVALID_MODE;
        return RL_OK;
    }
    c->r[0] = K.mode;
    K.mode = mode;
    return RL_OK;
}

static int get_sampling_mode(rl_ctx *c, vita_thread *t)
{
    (void)t;
    resolve();
    if (!c->r[0] || !vita_write(c->r[0], &K.mode, 4)) {
        c->r[0] = SCE_CTRL_ERROR_INVALID_ARG;
        return RL_OK;
    }
    c->r[0] = SCE_OK;
    return RL_OK;
}

static void put_touch(uint32_t va, uint32_t port, const touch *s)
{
    uint8_t b[TOUCH_DATA] = { 0 };
    memcpy(b, &s->ts, 8);
    uint32_t reports = port == 0u && s->down && K.sampling[0] ? 1u : 0u;
    memcpy(b + 12, &reports, 4);
    if (reports) {
        b[16] = s->id;
        b[17] = K.force[0] ? 128u : 0u;
        int16_t x = (int16_t)s->x, y = (int16_t)s->y;
        memcpy(b + 18, &x, 2);
        memcpy(b + 20, &y, 2);
    }
    vita_write(va, b, sizeof b);
}

static int touch_buffer(rl_ctx *c, vita_thread *t, bool wait)
{
    resolve();
    uint32_t port = c->r[0], va = c->r[1];
    int32_t count = (int32_t)c->r[2];
    if (port > 1u || count < 1 || count > (int32_t)RING || !va || !vita_mem_ok(va, (uint32_t)count * TOUCH_DATA, true)) {
        c->r[0] = SCE_TOUCH_ERROR_INVALID_ARG;
        return RL_OK;
    }
    if (!K.tn)
        vita_ctrl_vblank(0);
    uint64_t have = K.tn;
    if (wait) {
        if (K.tn == K.tread_n)
            vita_vblank_wait(t, vita_vcount() + 1u);
        have = K.tn - K.tread_n;
        K.tread_n = K.tn;
    }
    if (have > RING)
        have = RING;
    uint32_t n = (uint32_t)(have < (uint64_t)count ? have : (uint64_t)count);
    for (uint32_t i = 0; i < n; i++)
        put_touch(va + i * TOUCH_DATA, port, &K.tring[(K.tn - n + i) % RING]);
    c->r[0] = n;
    return RL_OK;
}

static int touch_peek(rl_ctx *c, vita_thread *t) { return touch_buffer(c, t, false); }
static int touch_read(rl_ctx *c, vita_thread *t) { return touch_buffer(c, t, true); }

static int touch_set_sampling(rl_ctx *c, vita_thread *t)
{
    (void)t;
    resolve();
    if (c->r[0] > 1u || c->r[1] > 1u) {
        c->r[0] = SCE_TOUCH_ERROR_INVALID_ARG;
        return RL_OK;
    }
    K.sampling[c->r[0]] = c->r[1] != 0u;
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int touch_get_sampling(rl_ctx *c, vita_thread *t)
{
    (void)t;
    resolve();
    uint32_t state = c->r[0] <= 1u ? (uint32_t)K.sampling[c->r[0]] : 0u;
    if (c->r[0] > 1u || !c->r[1] || !vita_write(c->r[1], &state, 4)) {
        c->r[0] = SCE_TOUCH_ERROR_INVALID_ARG;
        return RL_OK;
    }
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int touch_force(rl_ctx *c, bool on)
{
    resolve();
    if (c->r[0] > 1u) {
        c->r[0] = SCE_TOUCH_ERROR_INVALID_ARG;
        return RL_OK;
    }
    K.force[c->r[0]] = on;
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int touch_enable_force(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return touch_force(c, true);
}

static int touch_disable_force(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return touch_force(c, false);
}

static int touch_panel_info(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint8_t b[0x30] = { 0 };
    int16_t v[8] = { 0, 0, (int16_t)(TOUCH_W - 1u), (int16_t)(TOUCH_H - 1u), 0, 0, (int16_t)(TOUCH_W - 1u), (int16_t)(TOUCH_H - 1u) };
    memcpy(b, v, sizeof v);
    b[16] = 1;
    b[17] = 128;
    if (c->r[0] > 1u || !c->r[1] || !vita_write(c->r[1], b, sizeof b)) {
        c->r[0] = SCE_TOUCH_ERROR_INVALID_ARG;
        return RL_OK;
    }
    c->r[0] = SCE_OK;
    return RL_OK;
}

/// coverage: vita/imports SceCtrl:0xA497B150 SceCtrl:0xEC752AAF SceCtrl:0xA9C3CED6 SceCtrl:0x104ED1A7 SceCtrl:0x67E7AB83 SceCtrl:0x15F96FB0 SceTouch:0x1B9C5D14 SceTouch:0x26531526 SceTouch:0xB18370C2 SceTouch:0x41194411 SceTouch:0xFF082DF0 SceTouch:0x169A1D58 SceTouch:0x10A2CA25
const vita_hle vita_hle_ctrl[] = {
    { VITA_LIB_SCECTRL, 0xA497B150u, "sceCtrlSetSamplingMode", set_sampling_mode },
    { VITA_LIB_SCECTRL, 0xEC752AAFu, "sceCtrlGetSamplingMode", get_sampling_mode },
    { VITA_LIB_SCECTRL, 0xA9C3CED6u, "sceCtrlPeekBufferPositive", peek_positive },
    { VITA_LIB_SCECTRL, 0x104ED1A7u, "sceCtrlPeekBufferNegative", peek_negative },
    { VITA_LIB_SCECTRL, 0x67E7AB83u, "sceCtrlReadBufferPositive", read_positive },
    { VITA_LIB_SCECTRL, 0x15F96FB0u, "sceCtrlReadBufferNegative", read_negative },
    { VITA_LIB_SCETOUCH, 0x1B9C5D14u, "sceTouchSetSamplingState", touch_set_sampling },
    { VITA_LIB_SCETOUCH, 0x26531526u, "sceTouchGetSamplingState", touch_get_sampling },
    { VITA_LIB_SCETOUCH, 0xB18370C2u, "sceTouchEnableTouchForce", touch_enable_force },
    { VITA_LIB_SCETOUCH, 0x41194411u, "sceTouchDisableTouchForce", touch_disable_force },
    { VITA_LIB_SCETOUCH, 0xFF082DF0u, "sceTouchPeek", touch_peek },
    { VITA_LIB_SCETOUCH, 0x169A1D58u, "sceTouchRead", touch_read },
    { VITA_LIB_SCETOUCH, 0x10A2CA25u, "sceTouchGetPanelInfo", touch_panel_info },
};
const uint32_t vita_hle_ctrl_count = sizeof vita_hle_ctrl / sizeof vita_hle_ctrl[0];
