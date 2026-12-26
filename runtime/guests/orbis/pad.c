#include "orbis_int.h"
#include "hle_handlers.h"
#include "pad.h"
#include "user_service.h"

#include <relift/input.h>
#include <relift/ports.h>

enum {
    PAD_INVALID_ARGUMENT = 0x80920001u,
    PAD_INVALID_HANDLE = 0x80920003u,
    PAD_ALREADY_OPEN = 0x80920004u,
    PAD_NOT_INITIALIZED = 0x80920005u,
};

static pthread_mutex_t g_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_initialized;
static uint32_t g_handle, g_next_handle;

/** @brief Wire bits for the ordinary (not particular-mode) ScePad button mask. */
static const struct {
    const char *id;
    enum rl_input_button button;
    uint32_t mask;
} buttons[] = {
    {"l3", RL_BTN_LEFT_STICK, 0x0002}, {"r3", RL_BTN_RIGHT_STICK, 0x0004},
    {"options", RL_BTN_START, 0x0008}, {"dpad_up", RL_BTN_DPAD_UP, 0x0010},
    {"dpad_right", RL_BTN_DPAD_RIGHT, 0x0020}, {"dpad_down", RL_BTN_DPAD_DOWN, 0x0040},
    {"dpad_left", RL_BTN_DPAD_LEFT, 0x0080}, {"l1", RL_BTN_LEFT_SHOULDER, 0x0400},
    {"r1", RL_BTN_RIGHT_SHOULDER, 0x0800}, {"triangle", RL_BTN_NORTH, 0x1000},
    {"circle", RL_BTN_EAST, 0x2000}, {"cross", RL_BTN_SOUTH, 0x4000},
    {"square", RL_BTN_WEST, 0x8000}, {"touchpad", RL_BTN_TOUCHPAD, 0x100000},
};

void rl_orbis_pad_reset(void)
{
    pthread_mutex_lock(&g_pad_lock);
    g_initialized = false;
    g_handle = g_next_handle = 0;
    pthread_mutex_unlock(&g_pad_lock);
}

uint64_t h_scePadInit(rl_orbis_call *k)
{
    (void)k;
    pthread_mutex_lock(&g_pad_lock);
    g_initialized = true;
    pthread_mutex_unlock(&g_pad_lock);
    (void)rl_ports_script_wanted();
    return 0;
}

uint64_t h_scePadOpen(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result;
    if (!g_initialized)
        result = PAD_NOT_INITIALIZED;
    else if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID || (uint32_t)k->a[1] || (uint32_t)k->a[2] || k->a[3])
        result = PAD_INVALID_ARGUMENT;
    else if (g_handle)
        result = PAD_ALREADY_OPEN;
    else {
        g_next_handle = g_next_handle == INT32_MAX ? 1 : g_next_handle + 1;
        result = g_handle = g_next_handle;
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

static uint32_t check_handle(uint64_t handle)
{
    if (!g_initialized)
        return PAD_NOT_INITIALIZED;
    const uint32_t value = (uint32_t)handle;
    return value && value == g_handle ? 0 : PAD_INVALID_HANDLE;
}

uint64_t h_scePadClose(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    if (!result)
        g_handle = 0;
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

static float control(const rl_input_snapshot *s, const char *id, float fallback)
{
    const rl_control_ref ref = rl_ports_find("p1", id);
    if (ref != RL_PORT_NONE)
        return rl_ports_eval(ref, s);
    float held;
    return rl_ports_script_value("p1", id, &held) ? held : fallback;
}

static uint8_t axis(float value)
{
    if (!(value > -1.0f))
        return 0;
    if (value >= 1.0f)
        return 255;
    return (uint8_t)(128.0f + value * (value < 0.0f ? 128.0f : 127.0f) + 0.5f);
}

static float trigger(const rl_input_snapshot *s, const char *name, uint8_t analog, bool down)
{
    const float raw = analog ? analog / 255.0f : down;
    const float value = control(s, name, raw);
    return value >= 1.0f ? 1.0f : value > 0.0f ? value : 0.0f;
}

static void encode_state(uint8_t out[120], const rl_input_snapshot *s)
{
    const rl_input_pad neutral = {0};
    const rl_input_pad *p = s->pads[0].connected ? &s->pads[0] : &neutral;
    uint32_t mask = 0;
    for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; ++i) {
        const bool down = (p->buttons & (1u << buttons[i].button)) != 0;
        if (control(s, buttons[i].id, down) > 0.5f)
            mask |= buttons[i].mask;
    }
    const float l2 = trigger(s, "l2", p->lt, p->buttons & (1u << RL_BTN_LEFT_TRIGGER));
    const float r2 = trigger(s, "r2", p->rt, p->buttons & (1u << RL_BTN_RIGHT_TRIGGER));
    if (l2 >= 0.5f)
        mask |= 0x100;
    if (r2 >= 0.5f)
        mask |= 0x200;
    memcpy(out, &mask, sizeof mask);
    out[4] = axis(control(s, "left_x", p->lx / 32767.0f));
    out[5] = axis(-control(s, "left_y", p->ly / 32767.0f));
    out[6] = axis(control(s, "right_x", p->rx / 32767.0f));
    out[7] = axis(-control(s, "right_y", p->ry / 32767.0f));
    out[8] = (uint8_t)(l2 * 255.0f + 0.5f);
    out[9] = (uint8_t)(r2 * 255.0f + 0.5f);
    const float one = 1.0f;
    memcpy(out + 24, &one, sizeof one);
    memcpy(out + 32, &one, sizeof one);
    out[76] = out[104] = 1;
    const uint64_t stamp = rl_guest_clock_ns() / 1000;
    memcpy(out + 80, &stamp, sizeof stamp);
}

/** @brief The 28-byte wire layout (including the eight reserved tail bytes)
 * follows s_ScePadInfo in MIT duaLib, WujekFoliarz/duaLib at
 * 03bad1bea2a36561b520846776f2a07ced6773e0, src/include/duaLib.h.
 * At that revision src/source/duaLib.cpp's scePadGetControllerInformation
 * reports touch density 44.86, resolution 1920 by 1080, and stick dead zones 13 and 13 for
 * DualSense. The same layout puts connectedCount and connected at bytes 11
 * and 12. We report 1 and true for the persistent virtual local pad, as in
 * ReadState, even when its host input comes from a keyboard or script.
 */
uint64_t h_scePadGetControllerInformation(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    if (!result) {
        uint8_t info[28] = {0};
        const float density = 44.86f;
        const uint16_t resolution[] = {1920, 1080};
        if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof info, RL_VM_W))
            result = PAD_INVALID_ARGUMENT;
        else {
            memcpy(info, &density, sizeof density);
            memcpy(info + 4, resolution, sizeof resolution);
            info[8] = info[9] = 13;
            info[11] = info[12] = 1;
            if (!rl_orbis_write(k->a[1], info, sizeof info))
                result = PAD_INVALID_ARGUMENT;
        }
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

uint64_t h_scePadReadState(rl_orbis_call *k)
{
    rl_input_snapshot sample;
    rl_input_sample(&sample);
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = g_initialized && !k->a[1] ? PAD_INVALID_ARGUMENT : check_handle(k->a[0]);
    if (!result) {
        uint8_t state[120] = {0};
        if (!rl_orbis_guest_accessible(k->a[1], sizeof state, RL_VM_W))
            result = PAD_INVALID_ARGUMENT;
        else {
            encode_state(state, &sample);
            if (!rl_orbis_write(k->a[1], state, sizeof state))
                result = PAD_INVALID_ARGUMENT;
        }
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}
