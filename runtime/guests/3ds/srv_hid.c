/**
 * @file srv_hid.c
 * @brief hid:USER (3dbrew, HID Services and HID Shared Memory): the shared
 * memory block and the five events GetIPCHandles gives, and the samples
 * written into it. The HID clock, a host thread started at the first
 * GetIPCHandles, samples relift's input layer (ports p1 and touch, so the
 * input script drives it, and the pen the window's bottom screen maps
 * through the screens' layout) once per console frame, writes the pad ring
 * (buttons, the Circle Pad and its direction bits), the touch ring and, once
 * a program enables them, the accelerometer and gyroscope rings with their
 * tick stamps, and signals the events. The console lies flat and still: the
 * accelerometer reads (0, 0, -512), the gyroscope reads zero.
 *
 * Each ring is a section: the tick of the newest entry, the tick of the one
 * before it, the index of the newest entry, then the entries (8 for the pad,
 * touch and accelerometer, 32 for the gyroscope). The touch section also
 * holds the newest raw sample, the touch panel's 12-bit reading before the
 * calibration maps it to pixels (4096 by 4096 over the 320 by 240 screen).
 */
#include "srv_hid.h"

#include "ctrsvc.h"
#include "services.h"

#include <math.h>
#include <string.h>

enum {
    SHM_SIZE = 0x1000,
    PAD = 0x000,
    PAD_ENTRIES = 0x028,
    TOUCH = 0x0A8,
    TOUCH_ENTRIES = 0x0C8,
    ACCEL = 0x108,
    ACCEL_ENTRIES = 0x128,
    GYRO = 0x158,
    GYRO_ENTRIES = 0x178,
    EV_PAD0 = 0,
    EV_PAD1,
    EV_ACCEL,
    EV_GYRO,
    EV_DEBUG,
    EVENTS
};

#define CIRCLE_MAX 156
#define CIRCLE_DIRECTION 40
#define FRAME_NS 16713680ull
#define TOUCH_RAW 4096u
#define TOUCH_W 320u
#define TOUCH_H 240u

static struct {
    uint64_t boot;
    ctr_memblock *shm;
    ctr_event *ev[EVENTS];
    bool accel, gyro;
    uint32_t pad_i, touch_i, accel_i, gyro_i;
    uint64_t pad_tick, touch_tick, accel_tick, gyro_tick;
    uint32_t held;
    ctr_hid_input latest;
    bool clock;
    uint64_t frames;
    uint8_t shadow[SHM_SIZE];
    uint8_t touch_calibration[16];
    bool calibrated;
} H;

static bool g_clock_on = true;

void ctr_hid_set_clock(bool on) { g_clock_on = on; }

static void fresh(void)
{
    if (H.boot == ctr_p.boot_ns && H.boot)
        return;
    memset(&H, 0, sizeof H);
    H.boot = ctr_p.boot_ns;
}

uint8_t *ctr_hid_shared(void)
{
    fresh();
    return H.shm ? H.shadow : NULL;
}

/** @brief Hands the shadow copy to the block, through the kernel path when the process maps private pages of it. */
static void publish(void)
{
    if (H.shm->private_map && H.shm->mapped)
        rl_vm_kernel_write(&ctr_p.vm, H.shm->mapped, H.shadow, SHM_SIZE);
    else
        memcpy(H.shm->shm.host, H.shadow, SHM_SIZE);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/** @brief Starts entry i of the section at s: the ticks and the index; returns the entry index. */
static uint32_t advance(uint8_t *s, uint32_t *i, uint64_t *last, uint32_t count, uint64_t now)
{
    *i = (*i + 1u) % count;
    if (now <= *last)
        now = *last + 1u;
    put64(s + 0x08, *last);
    put64(s + 0x00, now);
    *last = now;
    put32(s + 0x10, *i);
    return *i;
}

void ctr_hid_sample(const ctr_hid_input *in)
{
    fresh();
    if (!H.shm)
        return;
    H.latest = *in;
    uint8_t *m = H.shadow;
    uint64_t now = ctr_ticks();
    uint32_t keys = in->keys & ~(uint32_t)CTR_KEY_EXTRA;
    uint32_t i = advance(m + PAD, &H.pad_i, &H.pad_tick, 8, now);
    uint8_t *e = m + PAD_ENTRIES + 0x10u * i;
    put32(e + 0x0, keys);
    put32(e + 0x4, keys & ~H.held);
    put32(e + 0x8, H.held & ~keys);
    put16(e + 0xC, (uint16_t)in->circle_x);
    put16(e + 0xE, (uint16_t)in->circle_y);
    put32(m + PAD + 0x1C, keys);
    put16(m + PAD + 0x20, (uint16_t)in->circle_x);
    put16(m + PAD + 0x22, (uint16_t)in->circle_y);
    H.held = keys;
    i = advance(m + TOUCH, &H.touch_i, &H.touch_tick, 8, now);
    e = m + TOUCH_ENTRIES + 8u * i;
    put16(e + 0, in->touch ? in->touch_x : 0);
    put16(e + 2, in->touch ? in->touch_y : 0);
    put32(e + 4, in->touch);
    put16(m + TOUCH + 0x18, in->touch ? (uint16_t)(in->touch_x * TOUCH_RAW / TOUCH_W) : 0);
    put16(m + TOUCH + 0x1A, in->touch ? (uint16_t)(in->touch_y * TOUCH_RAW / TOUCH_H) : 0);
    put32(m + TOUCH + 0x1C, in->touch);
    if (H.accel) {
        i = advance(m + ACCEL, &H.accel_i, &H.accel_tick, 8, now);
        e = m + ACCEL_ENTRIES + 6u * i;
        put16(e + 0, 0);
        put16(e + 2, 0);
        put16(e + 4, (uint16_t)-512);
    }
    if (H.gyro) {
        i = advance(m + GYRO, &H.gyro_i, &H.gyro_tick, 32, now);
        e = m + GYRO_ENTRIES + 6u * i;
        memset(e, 0, 6);
    }
    publish();
    ctr_event_signal(H.ev[EV_PAD0]);
    ctr_event_signal(H.ev[EV_PAD1]);
    if (H.accel)
        ctr_event_signal(H.ev[EV_ACCEL]);
    if (H.gyro)
        ctr_event_signal(H.ev[EV_GYRO]);
}

static rl_control_ref g_refs[21] = { [14] = RL_PORT_NONE };
static rl_screens_pen g_pen;
static pthread_mutex_t g_pen_lock = PTHREAD_MUTEX_INITIALIZER;

void ctr_hid_pen(rl_screens_pen pen)
{
    pthread_mutex_lock(&g_pen_lock);
    g_pen = pen;
    pthread_mutex_unlock(&g_pen_lock);
}

static void declare(void)
{
    static const char *const names[] = { "a",    "b",        "x",        "y",        "l",        "r",     "zl",
                                         "zr",   "start",    "select",   "up",       "down",     "left",  "right",
                                         "circle_x", "circle_y", "cstick_x", "cstick_y" };
    if (rl_ports_find("p1", "circle_x") == RL_PORT_NONE)
        rl_ports_declare(rl_3ds_ports, rl_3ds_ports_count);
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        g_refs[i] = rl_ports_find("p1", names[i]);
    g_refs[18] = rl_ports_find("touch", "press");
    g_refs[19] = rl_ports_find("touch", "x");
    g_refs[20] = rl_ports_find("touch", "y");
}

static int16_t axis(float v)
{
    if (v > 1.0f)
        v = 1.0f;
    if (v < -1.0f)
        v = -1.0f;
    return (int16_t)lroundf(v * CIRCLE_MAX);
}

static uint16_t span(float v, uint16_t n)
{
    if (v < 0.0f)
        v = 0.0f;
    if (v > 1.0f)
        v = 1.0f;
    return (uint16_t)lroundf(v * (float)(n - 1u));
}

ctr_hid_input ctr_hid_poll(void)
{
    static const uint32_t bits[14] = { CTR_KEY_A,     CTR_KEY_B,      CTR_KEY_X,      CTR_KEY_Y,     CTR_KEY_L,
                                       CTR_KEY_R,     CTR_KEY_ZL,     CTR_KEY_ZR,     CTR_KEY_START, CTR_KEY_SELECT,
                                       CTR_KEY_DUP,   CTR_KEY_DDOWN,  CTR_KEY_DLEFT,  CTR_KEY_DRIGHT };
    if (g_refs[14] == RL_PORT_NONE || rl_ports_find("p1", "circle_x") != g_refs[14])
        declare();
    rl_input_snapshot s;
    rl_input_sample(&s);
    ctr_hid_input in = { 0 };
    for (unsigned i = 0; i < 14; i++)
        if (rl_ports_eval(g_refs[i], &s) > 0.5f)
            in.keys |= bits[i];
    in.circle_x = axis(rl_ports_eval(g_refs[14], &s));
    in.circle_y = axis(rl_ports_eval(g_refs[15], &s));
    int16_t cx = axis(rl_ports_eval(g_refs[16], &s)), cy = axis(rl_ports_eval(g_refs[17], &s));
    in.cstick_x = cx;
    in.cstick_y = cy;
    if (in.circle_x > CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CPAD_RIGHT;
    if (in.circle_x < -CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CPAD_LEFT;
    if (in.circle_y > CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CPAD_UP;
    if (in.circle_y < -CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CPAD_DOWN;
    if (cx > CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CSTICK_RIGHT;
    if (cx < -CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CSTICK_LEFT;
    if (cy > CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CSTICK_UP;
    if (cy < -CIRCLE_DIRECTION)
        in.keys |= CTR_KEY_CSTICK_DOWN;
    pthread_mutex_lock(&g_pen_lock);
    rl_screens_pen pen = g_pen;
    pthread_mutex_unlock(&g_pen_lock);
    if (pen.down) {
        in.touch = true;
        in.touch_x = (uint16_t)(pen.x < TOUCH_W ? pen.x : TOUCH_W - 1u);
        in.touch_y = (uint16_t)(pen.y < TOUCH_H ? pen.y : TOUCH_H - 1u);
    } else if (!pen.active && rl_ports_eval(g_refs[18], &s) > 0.5f) {
        in.touch = true;
        in.touch_x = span(rl_ports_eval(g_refs[19], &s), TOUCH_W);
        in.touch_y = span(rl_ports_eval(g_refs[20], &s), TOUCH_H);
    }
    return in;
}

ctr_hid_input ctr_hid_extra(void)
{
    fresh();
    return H.clock ? H.latest : ctr_hid_poll();
}

static void *clock_main(void *arg)
{
    uint64_t boot = (uint64_t)(uintptr_t)arg;
    uint64_t next = rl_clock_ns();
    for (;;) {
        next += FRAME_NS;
        uint64_t now = rl_clock_ns();
        if (next > now)
            rl_sleep_ns(next - now);
        ctr_lock();
        bool live = !ctr_p.exiting && H.boot == boot && H.shm;
        uint64_t frame = live ? ++H.frames : 0;
        ctr_unlock();
        if (!live)
            break;
        rl_ports_script_frame(frame);
        ctr_hid_input in = ctr_hid_poll();
        ctr_lock();
        if (!ctr_p.exiting && H.boot == boot)
            ctr_hid_sample(&in);
        ctr_unlock();
    }
    return NULL;
}

static void clock_start(void)
{
    if (H.clock || !g_clock_on)
        return;
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &a, clock_main, (void *)(uintptr_t)H.boot) == 0)
        H.clock = true;
    else
        rl_log(RL_LOG_WARN, "3ds", "hid: cannot start the HID clock; the pad stays released");
    pthread_attr_destroy(&a);
}

static int get_ipc_handles(ctr_call *k)
{
    if (!H.shm) {
        H.shm = ctr_memblock_kernel(SHM_SIZE, CTR_PERM_R | CTR_PERM_W, CTR_PERM_R);
        for (unsigned i = 0; i < EVENTS; i++)
            H.ev[i] = ctr_event_new(CTR_RESET_ONESHOT);
        for (unsigned i = 0; i < EVENTS; i++)
            if (!H.ev[i])
                H.shm = NULL;
        if (!H.shm)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        ctr_hid_input none = { 0 };
        ctr_hid_sample(&none);
    }
    clock_start();
    ctr_obj *o[1 + EVENTS] = { &H.shm->o };
    for (unsigned i = 0; i < EVENTS; i++)
        o[1 + i] = &H.ev[i]->o;
    return ctr_reply_handles(k, CTR_OK, 1, o, 1 + EVENTS);
}

static int ok(ctr_call *k) { return ctr_reply(k, CTR_OK, 1); }

static int enable_accelerometer(ctr_call *k)
{
    H.accel = true;
    return ok(k);
}

static int disable_accelerometer(ctr_call *k)
{
    H.accel = false;
    return ok(k);
}

static int enable_gyroscope(ctr_call *k)
{
    H.gyro = true;
    return ok(k);
}

static int disable_gyroscope(ctr_call *k)
{
    H.gyro = false;
    return ok(k);
}

static int gyro_coefficient(ctr_call *k)
{
    float coeff = 14.375f;
    memcpy(&k->cmd[2], &coeff, sizeof coeff);
    return ctr_reply(k, CTR_OK, 2);
}

static int gyro_calibrate_param(ctr_call *k)
{
    uint8_t p[24] = { 0 };
    for (unsigned axis_i = 0; axis_i < 3; axis_i++) {
        put16(p + 6u * axis_i + 0, 0);
        put16(p + 6u * axis_i + 2, 6700);
        put16(p + 6u * axis_i + 4, (uint16_t)-6700);
    }
    for (unsigned w = 0; w < 5; w++)
        k->cmd[2 + w] = (uint32_t)p[4 * w] | (uint32_t)p[4 * w + 1] << 8 | (uint32_t)p[4 * w + 2] << 16 |
                        (uint32_t)p[4 * w + 3] << 24;
    return ctr_reply(k, CTR_OK, 6);
}

static int get_sound_volume(ctr_call *k)
{
    k->cmd[2] = 0x3F;
    return ctr_reply(k, CTR_OK, 2);
}

bool ctr_hid_touch_calibration(uint8_t data[16])
{
    fresh();
    if (!H.calibrated)
        return false;
    memcpy(data, H.touch_calibration, sizeof H.touch_calibration);
    return true;
}

static int calibrate_touch(ctr_call *k)
{
    if (k->s->service != &ctr_srv_hid_spvr || k->cmd[0] != ctr_ipc_header(1, 8, 0))
        return ctr_ipc_unknown(k->c, k->s, k->cmd[0]);
    for (unsigned i = 1; i <= 8; ++i)
        if (k->cmd[i] > UINT16_MAX)
            return ctr_unsupported(k, "touch calibration word %u has nonzero upper bits", i);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t *point = k->cmd + 1 + 4 * i;
        uint8_t *p = H.touch_calibration + 8 * i;
        put16(p, (uint16_t)point[2]);
        put16(p + 2, (uint16_t)point[3]);
        put16(p + 4, (uint16_t)point[0]);
        put16(p + 6, (uint16_t)point[1]);
    }
    H.calibrated = true;
    return ctr_reply(k, CTR_OK, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=hid:USER:
static const ctr_cmd hid_cmds[] = {
    { 0x0001, "CalibrateTouchScreen", calibrate_touch },
    { 0x000A, "GetIPCHandles", get_ipc_handles },
    { 0x0011, "EnableAccelerometer", enable_accelerometer },
    { 0x0012, "DisableAccelerometer", disable_accelerometer },
    { 0x0013, "EnableGyroscopeLow", enable_gyroscope },
    { 0x0014, "DisableGyroscopeLow", disable_gyroscope },
    { 0x0015, "GetGyroscopeLowRawToDpsCoefficient", gyro_coefficient },
    { 0x0016, "GetGyroscopeLowCalibrateParam", gyro_calibrate_param },
    { 0x0017, "GetSoundVolume", get_sound_volume },
};
/// coverage:end

static int hid_dispatch(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    fresh();
    return ctr_dispatch(c, s, cmd, hid_cmds, sizeof hid_cmds / sizeof hid_cmds[0]);
}

static const char *hid_name(uint32_t id) { return ctr_cmd_name(hid_cmds, sizeof hid_cmds / sizeof hid_cmds[0], id); }

/// coverage: 3ds/ipc hid:SPVR:*
const ctr_service ctr_srv_hid_spvr = { "hid:SPVR", hid_dispatch, hid_name };
const ctr_service ctr_srv_hid_user = { "hid:USER", hid_dispatch, hid_name };
