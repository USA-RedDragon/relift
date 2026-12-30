#include "orbis_int.h"
#include "hle_handlers.h"
#include "pad.h"
#include "user_service.h"

#include <relift/input.h>
#include <relift/pad_audio.h>
#include <relift/ports.h>
#include <math.h>

enum {
    PAD_INVALID_ARGUMENT = 0x80920001u,
    PAD_INVALID_HANDLE = 0x80920003u,
    PAD_ALREADY_OPEN = 0x80920004u,
    PAD_NOT_INITIALIZED = 0x80920005u,
    PAD_NO_HANDLE = 0x80920008u,
    PAD_NOT_PERMITTED = 0x80920101u,
};

static pthread_mutex_t g_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_initialized, g_motion, g_deadband, g_triggers_disabled;
static uint32_t g_handle, g_next_handle;

enum { PAD_HISTORY = 64, PAD_BYTES = 120 };
static uint8_t g_history[PAD_HISTORY][PAD_BYTES];
static unsigned g_head, g_count;
static uint64_t g_report_stamp;

static void record_sample(const rl_input_snapshot *sample);

static float g_rotation[4];
static uint64_t g_gyro_stamp;

static void reset_orientation(void)
{
    g_rotation[0] = g_rotation[1] = g_rotation[2] = 0;
    g_rotation[3] = 1;
    g_gyro_stamp = 0;
}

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
    rl_input_set_observer(NULL);
    pthread_mutex_lock(&g_pad_lock);
    if (g_handle) {
        const uint8_t unused = 0;
        (void)rl_pad_output(0, RL_PAD_OUTPUT_CLEAR, &unused, 0);
    }
    g_initialized = false;
    g_report_stamp = 0;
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
    rl_input_set_observer(record_sample);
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
        g_motion = true;
        g_triggers_disabled = false;
        g_deadband = false;
        reset_orientation();
        g_head = g_count = 0;
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

uint64_t h_scePadGetHandle(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const bool local = (uint32_t)k->a[0] == RL_ORBIS_LOCAL_USER_ID && !(uint32_t)k->a[1] && !(uint32_t)k->a[2];
    const uint32_t result = local && g_handle ? g_handle : PAD_NO_HANDLE;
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

uint64_t h_scePadIsRemoteController(rl_orbis_call *k)
{
    const uint8_t local = 0;
    const uint64_t out = k->a[1];
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    bool inaccessible = false;
    if (!result) {
        if (!out)
            result = PAD_INVALID_ARGUMENT;
        else
            inaccessible = !rl_orbis_guest_accessible(out, sizeof local, RL_VM_W) || !rl_orbis_write(out, &local, sizeof local);
    }
    pthread_mutex_unlock(&g_pad_lock);
    if (inaccessible || result == PAD_NOT_INITIALIZED)
        rl_orbis_stop("orbis-pad", "scePadIsRemoteController: %s", inaccessible ? "unwritable output" : "before pad initialization");
    return result;
}

uint64_t h_scePadClose(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    if (!result) {
        const uint8_t unused = 0;
        (void)rl_pad_output(0, RL_PAD_OUTPUT_CLEAR, &unused, 0);
        g_handle = 0;
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

uint64_t h_scePadSetMotionSensorState(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    if (!result) {
        g_motion = (uint8_t)k->a[1] != 0;
        if (!g_motion)
            reset_orientation();
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

uint64_t h_scePadResetOrientation(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    if (!result)
        reset_orientation();
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

uint64_t h_scePadSetAngularVelocityDeadbandState(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    if (!result)
        g_deadband = (uint8_t)k->a[1] != 0;
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

static void angular_velocity(const rl_input_pad *p, float out[3])
{
    for (unsigned i = 0; i < 3; ++i) {
        const float v = p->gyro[i];
        out[i] = g_deadband && v > -0.017453292 && v < 0.017453292 ? 0 : v;
    }
}

static void update_orientation(const rl_input_pad *p, uint64_t stamp)
{
    if (!g_motion || !p->connected || !p->gyro_valid) {
        reset_orientation();
        return;
    }
    const uint64_t previous = g_gyro_stamp;
    g_gyro_stamp = stamp;
    if (!previous || stamp <= previous)
        return;
    float v[3];
    angular_velocity(p, v);
    const double scale = (stamp - previous) * 0.0000005;
    const double x = v[0] * scale, y = v[1] * scale, z = v[2] * scale;
    const double a = g_rotation[0], b = g_rotation[1], c = g_rotation[2], d = g_rotation[3];
    const double next[] = {
        a + d * x + b * z - c * y,
        b + d * y + c * x - a * z,
        c + d * z + a * y - b * x,
        d - a * x - b * y - c * z,
    };
    double norm = 0;
    for (unsigned i = 0; i < 4; ++i)
        norm += next[i] * next[i];
    if (!(norm > 0) || !isfinite(norm)) {
        reset_orientation();
        return;
    }
    const double inverse = 1 / sqrt(norm);
    for (unsigned i = 0; i < 4; ++i)
        g_rotation[i] = (float)(next[i] * inverse);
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

static uint16_t touch_axis(float unit, unsigned extent)
{
    if (!(unit > 0))
        return 0;
    const float scaled = unit * extent + 0.5f;
    return scaled >= extent ? (uint16_t)(extent - 1) : (uint16_t)scaled;
}

static void encode_state(uint8_t out[PAD_BYTES], const rl_input_snapshot *s, uint64_t stamp)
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
    if (g_motion && p->accel_valid) {
        float accel[3];
        for (unsigned i = 0; i < 3; ++i)
            accel[i] = p->accel[i] * 0.098f;
        memcpy(out + 28, accel, sizeof accel);
    } else {
        memcpy(out + 32, &one, sizeof one);
    }
    if (g_motion && p->gyro_valid) {
        const float orientation[] = { g_rotation[0], g_rotation[2], g_rotation[1], g_rotation[3] };
        memcpy(out + 12, orientation, sizeof orientation);
        float velocity[3];
        angular_velocity(p, velocity);
        memcpy(out + 40, velocity, sizeof velocity);
    }
    for (unsigned i = 0; i < 2; i++) {
        const rl_input_contact *c = &p->contacts[i];
        if (!c->down)
            continue;
        uint8_t *point = out + 60 + 8 * out[52]++;
        const uint16_t xy[] = { touch_axis(c->x, 1920), touch_axis(c->y, 1080) };
        memcpy(point, xy, sizeof xy);
        point[4] = c->id;
    }
    out[76] = out[104] = 1;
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

static void output_notice(unsigned feature, unsigned reason, const char *name, const char *why)
{
    static uint32_t warned[4];
    const uint32_t flag = UINT32_C(1) << reason;
    if (!(warned[feature] & flag)) {
        warned[feature] |= flag;
        rl_log(RL_LOG_WARN, "orbis-pad", "%s: %s", name, why);
    }
}

static bool feedback(unsigned feature, rl_pad_output_kind kind, const uint8_t *value, size_t bytes, const char *name)
{
    switch (rl_pad_output(0, kind, value, bytes)) {
    case RL_PAD_OUTPUT_ACCEPTED: return true;
    case RL_PAD_OUTPUT_NO_DEVICE: output_notice(feature, 0, name, "no physical controller; feedback was not sent"); break;
    case RL_PAD_OUTPUT_UNSUPPORTED: output_notice(feature, 1, name, "host lacks the feature; feedback was not sent"); break;
    case RL_PAD_OUTPUT_FAILED: output_notice(feature, 2, name, "host rejected feedback"); break;
    }
    return false;
}

static uint64_t output(rl_orbis_call *k, rl_pad_output_kind kind, size_t input_size, const char *name)
{
    uint8_t value[3] = {0};
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    if (!result && input_size &&
        (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], input_size, RL_VM_R) ||
         !rl_orbis_read(k->a[1], value, input_size)))
        result = PAD_INVALID_ARGUMENT;
    if (!result)
        feedback(kind == RL_PAD_OUTPUT_RUMBLE ? 0 : 1, kind, value, kind == RL_PAD_OUTPUT_RUMBLE ? 2 : 3, name);
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

/** @brief Motor and RGB bytes and reset color follow the pinned MIT duaLib.
 * Relift accepts feedback on the virtual pad even when the host cannot play it;
 * ignored requests are logged separately and are not treated as host playback.
 */
uint64_t h_scePadSetVibration(rl_orbis_call *k)
{
    return output(k, RL_PAD_OUTPUT_RUMBLE, 2, "scePadSetVibration");
}

uint64_t h_scePadSetVibrationMode(rl_orbis_call *k)
{
    const int32_t mode = (int32_t)k->a[1];
    pthread_mutex_lock(&g_pad_lock);
    const uint32_t result = check_handle(k->a[0]);
    pthread_mutex_unlock(&g_pad_lock);
    if (result)
        return result;
    if (mode <= 0)
        return PAD_INVALID_ARGUMENT;
    if (mode != 2)
        rl_orbis_stop("orbis-pad", "scePadSetVibrationMode: unsupported %s", mode == 1 ? "waveform haptics" : "mode");
    return 0;
}

uint64_t h_scePadSetLightBar(rl_orbis_call *k)
{
    return output(k, RL_PAD_OUTPUT_LED, 3, "scePadSetLightBar");
}

uint64_t h_scePadResetLightBar(rl_orbis_call *k)
{
    return output(k, RL_PAD_OUTPUT_LED, 0, "scePadResetLightBar");
}

static void put_trigger_zones(uint8_t *effect, const uint8_t zones[10], unsigned frequency, bool vibration)
{
    uint32_t active = 0;
    uint32_t power = 0;
    for (unsigned i = 0; i < 10; i++) {
        if (!zones[i])
            continue;
        active |= 1u << i;
        power |= ((uint32_t)zones[i] - 1) << (3 * i);
    }
    if (!active || (vibration && !frequency))
        return;
    effect[0] = vibration ? 0x26 : 0x21;
    effect[1] = (uint8_t)active;
    effect[2] = (uint8_t)(active >> 8);
    for (unsigned i = 0; i < 4; i++)
        effect[3 + i] = (uint8_t)(power >> (8 * i));
    if (vibration)
        effect[9] = (uint8_t)frequency;
}

static bool trigger_command(uint8_t *effect, uint32_t mode, const uint8_t *data)
{
    effect[0] = 0x05;
    uint8_t zone[10] = {0};
    unsigned freq = 0;
    switch (mode) {
    case 0: return true;
    case 1:
    case 3:
        if (data[0] > 9 || data[1] > 8)
            return false;
        memset(zone + data[0], data[1], 10u - data[0]);
        freq = mode == 3 ? data[2] : 0;
        break;
    case 2: {
        if (data[0] < 2 || data[0] > 7 || data[1] <= data[0] || data[1] > 8 || data[2] > 8)
            return false;
        if (data[2]) {
            const unsigned active = (1u << data[0]) | (1u << data[1]);
            effect[0] = 0x25;
            effect[1] = (uint8_t)active;
            effect[2] = (uint8_t)(active >> 8);
            effect[3] = (uint8_t)(data[2] - 1);
        }
        return true;
    }
    case 4:
    case 6:
        freq = mode == 6 ? *data++ : 0;
        for (unsigned i = 0; i < 10; i++) {
            if (data[i] > 8)
                return false;
            zone[i] = data[i];
        }
        break;
    case 5: {
        const unsigned start = data[0], end = data[1], low = data[2], high = data[3];
        if (start >= end || end > 9 || !low || low > 8 || !high || high > 8)
            return false;
        for (unsigned i = start; i < end; i++) {
            const unsigned span = end - start;
            const unsigned level = low * (end - i) + high * (i - start);
            zone[i] = (uint8_t)((level + span / 2) / span);
        }
        memset(zone + end, high, 10u - end);
        break;
    }
    default: return false;
    }
    put_trigger_zones(effect, zone, freq, mode == 3 || mode == 6);
    return true;
}

/** @brief The guest mask and two 56-byte commands are from the pinned MIT
 * duaLib header. Its MIT triggerFactory (John Klein) specifies mode encodings;
 * the zlib SDL ee578c013d20f275fdf14d51dd5d23b2a9b31b53 PS5 HID backend and
 * duaLib dataStructures.h agree on the 47-byte report and effect offsets.
 */
uint64_t h_scePadSetTriggerEffect(rl_orbis_call *k)
{
    uint8_t commands[120], report[47] = {0};
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    if (!result && (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof commands, RL_VM_R) ||
                    !rl_orbis_read(k->a[1], commands, sizeof commands)))
        result = PAD_INVALID_ARGUMENT;
    if (!result) {
        for (unsigned side = 0; side < 2; side++) {
            if (!(commands[0] & (1u << side)))
                continue;
            const uint8_t *command = commands + 8 + 56 * side;
            uint32_t mode;
            memcpy(&mode, command, sizeof mode);
            if (trigger_command(report + (side ? 10 : 21), mode, command + 8))
                report[0] |= side ? 0x04 : 0x08;
            else
                output_notice(2, 3, "scePadSetTriggerEffect", "unknown or invalid trigger command; left unchanged");
        }
        const uint8_t off[120] = {3};
        g_triggers_disabled = report[0] && feedback(2, RL_PAD_OUTPUT_EFFECT, report, sizeof report, "scePadSetTriggerEffect") &&
                              !memcmp(commands, off, sizeof off);
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

/** @brief Only a delivered dual disable has a known result. SDL has no live force sensor. */
uint64_t h_scePadGetTriggerEffectState(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    if (!result) {
        if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], 2 * sizeof(uint32_t), RL_VM_W))
            result = PAD_INVALID_ARGUMENT;
        else if (g_triggers_disabled) {
            const uint32_t off[2] = {0};
            if (!rl_orbis_write(k->a[1], off, sizeof off))
                result = PAD_INVALID_ARGUMENT;
        } else {
            output_notice(3, 0, "scePadGetTriggerEffectState", "host does not expose trigger readback");
            result = PAD_NOT_PERMITTED;
        }
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}

static void record_sample(const rl_input_snapshot *sample)
{
    pthread_mutex_lock(&g_pad_lock);
    if (g_handle) {
        const uint64_t now = rl_guest_clock_ns() / 1000;
        g_report_stamp = now > g_report_stamp ? now : g_report_stamp + 1;
        if (g_count == PAD_HISTORY) {
            g_head = (g_head + 1) % PAD_HISTORY;
            --g_count;
        }
        uint8_t *report = g_history[(g_head + g_count) % PAD_HISTORY];
        memset(report, 0, PAD_BYTES);
        update_orientation(&sample->pads[0], g_report_stamp);
        encode_state(report, sample, g_report_stamp);
        ++g_count;
    }
    pthread_mutex_unlock(&g_pad_lock);
}

uint64_t h_scePadRead(rl_orbis_call *k)
{
    const uint32_t requested = (uint32_t)k->a[2];
    const uint64_t addr = k->a[1];
    pthread_mutex_lock(&g_pad_lock);
    uint32_t result = check_handle(k->a[0]);
    if (g_initialized && (!addr || !requested || requested > PAD_HISTORY))
        result = PAD_INVALID_ARGUMENT;
    if (!result && g_count) {
        const unsigned count = requested < g_count ? requested : g_count;
        const size_t bytes = count * PAD_BYTES;
        uint8_t reports[PAD_HISTORY][PAD_BYTES];
        for (unsigned i = 0; i < count; ++i)
            memcpy(reports[i], g_history[(g_head + i) % PAD_HISTORY], PAD_BYTES);
        if (!rl_orbis_guest_accessible(addr, bytes, RL_VM_W) || !rl_orbis_write(addr, reports, bytes)) {
            result = PAD_INVALID_ARGUMENT;
        } else {
            g_head = (g_head + count) % PAD_HISTORY;
            g_count -= count;
            result = count;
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
            encode_state(state, &sample, rl_guest_clock_ns() / 1000);
            if (!rl_orbis_write(k->a[1], state, sizeof state))
                result = PAD_INVALID_ARGUMENT;
        }
    }
    pthread_mutex_unlock(&g_pad_lock);
    return result;
}
