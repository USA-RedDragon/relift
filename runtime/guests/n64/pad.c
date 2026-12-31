/**
 * @file pad.c
 * @brief Standard controllers on the four Joybus ports: buttons and sticks
 * from the caller or native input bindings, and accessory bus commands.
 * The channel layout is documented in
 * https://n64brew.dev/wiki/PIF-NUS#Joybus_frame_(controller_and_EEPROM_communication).
 *
 * The command answers are ported from ares (n64/controller/gamepad), which
 * carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "n64_int.h"

#include <relift/input.h>
#include <relift/mouse.h>
#include <relift/pad.h>
#include <relift/ports.h>
#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

static const char *const port_ids[] = {"p1", "n64_p2", "n64_p3", "n64_p4"};

enum { PAD_STANDARD, PAD_MOUSE, PAD_TRAIN };
static const char *const devices[] = {"controller", "mouse", "train"};
static const rl_setting_def device = {.key = "n64.p1.device", .type = RL_SETTING_ENUM, .choices = devices,
                                      .nchoices = sizeof devices / sizeof devices[0], .apply = RL_APPLY_LIVE};
static const char *const controller_only[] = {"controller"};
static const char *const keyboard_devices[] = {"controller", "keyboard"};
static const char *const port_four_devices[] = {"controller", "keyboard", "vru"};
static const rl_setting_def aux_devices[] = {
    {.key = "n64.p2.device", .type = RL_SETTING_ENUM, .choices = controller_only,
     .nchoices = 1, .apply = RL_APPLY_LIVE},
    {.key = "n64.p3.device", .type = RL_SETTING_ENUM, .choices = keyboard_devices,
     .nchoices = 2, .apply = RL_APPLY_LIVE},
    {.key = "n64.p4.device", .type = RL_SETTING_ENUM, .choices = port_four_devices,
     .nchoices = 3, .apply = RL_APPLY_LIVE},
};

enum {
    STICK_MAX = 85,
    STICK_DEADZONE = 7,
};

static const struct {
    const char *name;
    uint16_t bit;
} keys[] = {
    {"a", RL_N64_PAD_A},          {"b", RL_N64_PAD_B},          {"z", RL_N64_PAD_Z},
    {"start", RL_N64_PAD_START},  {"up", RL_N64_PAD_UP},        {"down", RL_N64_PAD_DOWN},
    {"left", RL_N64_PAD_LEFT},    {"right", RL_N64_PAD_RIGHT},  {"l", RL_N64_PAD_L},
    {"r", RL_N64_PAD_R},          {"c_up", RL_N64_PAD_C_UP},    {"c_down", RL_N64_PAD_C_DOWN},
    {"c_left", RL_N64_PAD_C_LEFT}, {"c_right", RL_N64_PAD_C_RIGHT},
};

/** @brief The CRC the controller pak protocol appends to 32 data bytes. */
static uint8_t data_crc(const uint8_t *data, unsigned len)
{
    uint8_t crc = 0;
    for (unsigned i = 0; i <= len; i++) {
        for (int j = 7; j >= 0; j--) {
            uint8_t x = crc & 0x80 ? 0x85 : 0x00;
            crc = (uint8_t)(crc << 1);
            if (i < len && (data[i] & (1u << j)))
                crc |= 1;
            crc ^= x;
        }
    }
    return crc;
}

/** @brief A stick axis (-1 to 1) in joybus units: the dead zone cut out and the rest stretched back to the full range. */
/* coverage: n64/modes pif.pad.standard */
static int8_t stick_units(float v)
{
    float m = (v < 0 ? -v : v) * STICK_MAX;
    if (m < STICK_DEADZONE)
        return 0;
    m = (m - STICK_DEADZONE) * STICK_MAX / (STICK_MAX - STICK_DEADZONE);
    if (m > STICK_MAX)
        m = STICK_MAX;
    int r = (int)(m + 0.5f);
    return (int8_t)(v < 0 ? -r : r);
}

/** @brief Publishes controller port as the pad a mod's hook reads: Z as ZL, start as plus, the C buttons as the right stick. */
static void publish(unsigned port, bool present, uint16_t b, int8_t x, int8_t y)
{
    static const struct {
        uint16_t from;
        uint32_t to;
    } map[] = {
        {RL_N64_PAD_A, RL_PAD_A},       {RL_N64_PAD_B, RL_PAD_B},     {RL_N64_PAD_Z, RL_PAD_ZL},
        {RL_N64_PAD_START, RL_PAD_PLUS}, {RL_N64_PAD_UP, RL_PAD_UP},   {RL_N64_PAD_DOWN, RL_PAD_DOWN},
        {RL_N64_PAD_LEFT, RL_PAD_LEFT}, {RL_N64_PAD_RIGHT, RL_PAD_RIGHT}, {RL_N64_PAD_L, RL_PAD_L},
        {RL_N64_PAD_R, RL_PAD_R},
    };
    rl_pad_state s = {.connected = present};
    if (present) {
        for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
            if (b & map[i].from)
                s.buttons |= map[i].to;
        s.lx = (float)x / STICK_MAX;
        s.ly = (float)y / STICK_MAX;
        s.rx = (b & RL_N64_PAD_C_RIGHT ? 1.0f : 0.0f) - (b & RL_N64_PAD_C_LEFT ? 1.0f : 0.0f);
        s.ry = (b & RL_N64_PAD_C_UP ? 1.0f : 0.0f) - (b & RL_N64_PAD_C_DOWN ? 1.0f : 0.0f);
    }
    rl_pad_publish(port, &s);
}

void rl_n64_set_pad(rl_n64 *m, unsigned port, uint16_t buttons, int8_t x, int8_t y)
{
    if (!m || port >= 4)
        return;
    n64_pad *p = &m->pif.pad[port];
    if ((buttons & RL_N64_PAD_UP) && (buttons & RL_N64_PAD_DOWN))
        buttons &= (uint16_t)~(RL_N64_PAD_UP | RL_N64_PAD_DOWN);
    if ((buttons & RL_N64_PAD_LEFT) && (buttons & RL_N64_PAD_RIGHT))
        buttons &= (uint16_t)~(RL_N64_PAD_LEFT | RL_N64_PAD_RIGHT);
    if ((buttons & (RL_N64_PAD_L | RL_N64_PAD_R | RL_N64_PAD_START)) == (RL_N64_PAD_L | RL_N64_PAD_R | RL_N64_PAD_START)) {
        /* coverage: n64/modes pif.pad.reset-combo */
        buttons = (uint16_t)((buttons & ~RL_N64_PAD_START) | RL_N64_PAD_RESET);
        x = 0;
        y = 0;
    }
    p->present = true;
    p->buttons = buttons;
    p->x = x;
    p->y = y;
    publish(port, true, buttons, x, y);
}

void rl_n64_pad_remove(rl_n64 *m, unsigned port)
{
    if (!m || port >= 4)
        return;
    rl_n64_pak_disconnect(m, port);
    memset(&m->pif.pad[port], 0, sizeof m->pif.pad[port]);
    m->pif.keyboard_leds[port] = 0;
    if (port == 3)
        memset(&m->pif.vru, 0, sizeof m->pif.vru);
    publish(port, false, 0, 0, 0);
}

/** @brief Samples the native port table for one connected controller. */
static void sample_port(rl_n64 *m, unsigned port, const rl_input_snapshot *snapshot)
{
    const char *id = port_ids[port];
    uint16_t buttons = 0;
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        rl_control_ref r = rl_ports_find(id, keys[i].name);
        if (rl_ports_eval(r, snapshot) >= 0.5f)
            buttons |= keys[i].bit;
    }
    rl_control_ref rx = rl_ports_find(id, "stick_x"), ry = rl_ports_find(id, "stick_y");
    float x = rl_ports_eval(rx, snapshot);
    float y = rl_ports_eval(ry, snapshot);
    rl_n64_set_pad(m, port, buttons, stick_units(x), stick_units(y));
}

void rl_n64_poll_pad(rl_n64 *m, unsigned port)
{
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    if (port < 4)
        sample_port(m, port, &snapshot);
}

/**
 * @brief Adds runtime-only binding keys for the other three Joybus ports
 * without adding Controls-page rows. These use numbered host gamepads
 * with the standard button map; only p1 inherits keyboard defaults.
 */
static bool declare_aux_ports(void)
{
    enum { CONTROL_COUNT = sizeof keys / sizeof keys[0] + 2 };
    const rl_port_decl *base = &rl_n64_ports[0];
    if (base->count != CONTROL_COUNT)
        return false;
    bool added = false;
    for (unsigned i = 1; i < 4; ++i) {
        if (rl_ports_control_count(port_ids[i]))
            continue;
        rl_control_decl controls[CONTROL_COUNT];
        char defaults[CONTROL_COUNT][64];
        for (unsigned j = 0; j < CONTROL_COUNT; ++j) {
            controls[j] = base->controls[j];
            const char *binding = controls[j].defaults;
            controls[j].defaults = NULL;
            if (binding && !strncmp(binding, "gamepad:", 8)) {
                binding += 8;
                const char *end = strchr(binding, ',');
                int len = (int)(end ? (size_t)(end - binding) : strlen(binding));
                int n = snprintf(defaults[j], sizeof defaults[j], "gamepad%u:%.*s", i + 1, len, binding);
                if (n >= 0 && (size_t)n < sizeof defaults[j])
                    controls[j].defaults = defaults[j];
            }
        }
        const rl_port_decl p = {port_ids[i], base->kind, CONTROL_COUNT, controls};
        if (rl_ports_declare(&p, 1))
            added = true;
    }
    return added;
}

void rl_n64_p1_declare(void) { rl_settings_declare(&device, 1); }

void rl_n64_pad_declare(void)
{
    rl_n64_p1_declare();
    rl_settings_declare(aux_devices, sizeof aux_devices / sizeof aux_devices[0]);
    bool added = !rl_ports_control_count(port_ids[0]) && rl_ports_declare(rl_n64_ports, rl_n64_ports_count);
    static const rl_control_decl reset = {"reset", RL_CONTROL_BUTTON, NULL, "Reset"};
    static const rl_port_decl system = {"n64_system", "Nintendo 64 console", 1, &reset};
    bool system_added = !rl_ports_control_count(system.id) && rl_ports_declare(&system, 1);
    static const rl_control_decl train_controls[] = {
        {"a", RL_CONTROL_BUTTON, "gamepad:south,key:x", "A"}, {"b", RL_CONTROL_BUTTON, "gamepad:west,key:z", "B"},
        {"c", RL_CONTROL_BUTTON, "gamepad:east,key:c", "C"}, {"start", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Start"},
        {"select", RL_CONTROL_BUTTON, "gamepad:back", "Select"}, {"power", RL_CONTROL_TRIGGER, "gamepad:left_trigger", "Power"},
        {"brake", RL_CONTROL_TRIGGER, "gamepad:right_trigger", "Brake"},
    };
    static const rl_port_decl train = {"n64_train", "Nintendo 64 train controller",
                                       sizeof train_controls / sizeof train_controls[0], train_controls};
    bool train_added = !rl_ports_control_count(train.id) && rl_ports_declare(&train, 1);
    if (declare_aux_ports() || added || system_added || train_added)
        rl_ports_bind_defaults();
}

static float train_input(const rl_input_snapshot *snapshot, const char *id)
{
    return rl_ports_eval(rl_ports_find("n64_train", id), snapshot);
}

/** @brief Map the middle quarter between virtual brake detents to the measured 0x0F packet code. */
static void sample_train(n64_pad *pad, const rl_input_snapshot *snapshot)
{
    static const uint16_t power_code[] = {0x2800, 0x2100, 0x2000, 0x0900, 0x0800, 0x0100};
    static const struct {
        const char *id;
        uint16_t mask;
    } buttons[] = {{"a", 0x4000}, {"b", 0x8000}, {"c", 0x20}, {"start", 0x1000}, {"select", 0x10}};
    float power = train_input(snapshot, "power"), brake = train_input(snapshot, "brake");
    unsigned p = power <= 0 ? 0 : power >= 1 ? 5 : (unsigned)(power * 5 + 0.5f);
    float brake_position = brake <= 0 ? 0 : brake >= 1 ? 14 : brake * 14;
    unsigned detent = (unsigned)(brake_position + 0.5f);
    float off_detent = brake_position - (float)detent;
    unsigned b = off_detent < -0.375f || off_detent > 0.375f ? 0x0Fu : detent;
    pad->buttons = power_code[p] | (uint16_t)b;
    for (unsigned i = 0; i < sizeof buttons / sizeof buttons[0]; ++i)
        if (train_input(snapshot, buttons[i].id) >= 0.5f)
            pad->buttons |= buttons[i].mask;
}

/** @brief Samples all four Joybus controller channels from one host snapshot. */
static void sample_ports(rl_n64 *m)
{
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    if (m->pif.pad1_device == PAD_STANDARD)
        sample_port(m, 0, &snapshot);
    else if (m->pif.pad1_device == PAD_TRAIN)
        sample_train(&m->pif.pad[0], &snapshot);
    if (m->pif.pad_keyboard)
        memcpy(m->pif.keyboard_keys, snapshot.keys, sizeof m->pif.keyboard_keys);
    for (unsigned i = 1; i < 4; ++i) {
        if ((m->pif.pad_keyboard & (1u << i)) || (i == 3 && m->pif.pad_vru))
            continue;
        if (snapshot.pads[i].connected)
            sample_port(m, i, &snapshot);
        else if (m->pif.pad[i].present)
            rl_n64_pad_remove(m, i);
    }
}

void rl_n64_pad_use_ports(rl_n64 *m, bool on)
{
    if (!m)
        return;
    m->pif.pad_ports = on;
    if (on) {
        declare_aux_ports();
        rl_n64_pad_refresh(m);
    } else {
        if (m->pif.pad1_device == PAD_MOUSE)
            rl_mouse_hid_request(false);
        m->pif.pad1_device = PAD_STANDARD;
        m->pif.pad_keyboard = 0;
        m->pif.pad_vru = false;
        for (unsigned i = 0; i < 4; ++i)
            rl_n64_pad_remove(m, i);
    }
}

void rl_n64_pad_teardown(rl_n64 *m)
{
    if (m->pif.pad1_device == PAD_MOUSE)
        rl_n64_pad_use_ports(m, false);
    else
        for (unsigned i = 0; i < 4; ++i)
            rl_n64_pak_disconnect(m, i);
}

static void set_p1_device(rl_n64 *m, unsigned next)
{
    if (m->pif.pad1_device == next)
        return;
    rl_n64_pad_remove(m, 0);
    if (m->pif.pad1_device == PAD_MOUSE || next == PAD_MOUSE)
        rl_mouse_hid_request(next == PAD_MOUSE);
    m->pif.pad1_device = (uint8_t)next;
    m->pif.pad[0].present = next != PAD_STANDARD;
}

bool rl_n64_p1_mouse_sync(rl_n64 *m)
{
    bool enabled = rl_setting_enum(device.key) == PAD_MOUSE;
    set_p1_device(m, enabled ? PAD_MOUSE : PAD_STANDARD);
    return enabled;
}

void rl_n64_pad_refresh(rl_n64 *m)
{
    if (m->pif.pad_ports) {
        set_p1_device(m, rl_setting_enum(device.key));
        for (unsigned port = 2; port < 4; ++port) {
            uint8_t bit = (uint8_t)(1u << port);
            unsigned kind = rl_setting_enum(aux_devices[port - 1].key);
            bool keyboard = kind == 1;
            bool vru = port == 3 && kind == 2;
            bool was_vru = port == 3 && m->pif.pad_vru;
            if (((m->pif.pad_keyboard & bit) != 0) == keyboard && was_vru == vru)
                continue;
            rl_n64_pad_remove(m, port);
            if (keyboard)
                m->pif.pad_keyboard |= bit;
            else
                m->pif.pad_keyboard &= (uint8_t)~bit;
            if (port == 3)
                m->pif.pad_vru = vru;
            m->pif.pad[port].present = keyboard || vru;
        }
        sample_ports(m);
    }
    rl_n64_pak_refresh(m);
}

enum {
    KEYBOARD_HOME_USAGE = 74,
    KEYBOARD_LED_NUM = 0x01,
    KEYBOARD_LED_CAPS = 0x02,
    KEYBOARD_LED_POWER = 0x04,
    KEYBOARD_STATUS_HOME = 0x01,
    KEYBOARD_STATUS_ROLLOVER = 0x10,
};

/** @brief USB usages to compressed matrix positions, from https://n64brew.dev/wiki/Keyboard. */
static const uint8_t key_matrix[256] = {
    [4] = 0xB6, 0x57, 0x37, 0x36, 0x40, 0x46, 0x56, 0x66, 0x63, 0x76, 0x72, 0x62,
          0x77, 0x67, 0x53, 0x43, 0xA0, 0x50, 0xA6, 0x60, 0x73, 0x47, 0x30, 0xA7, 0x70, 0xB7,
    [30] = 0xA4, 0x34, 0x44, 0x54, 0x64, 0x74, 0x75, 0x65, 0x55, 0x45,
    [40] = 0xB3, 0x87, 0xB5, 0xB0, 0x41, 0x35, 0x52, 0xA3, 0x25, 0xE3,
    [52] = 0x33, 0xA5, 0x71, 0x61, 0x51, 0xD4,
    [58] = 0x90, 0x80, 0x97, 0x86, 0x96, 0x81, 0x91, 0x82, 0x92, 0x83, 0x02, 0x95,
    [75] = 0x07, 0x00, 0x05, 0x06, 0x24, 0x04, 0x14, 0x03, 0x84,
    [85] = 0x42,
    [101] = 0x94,
    [136] = 0xE5, 0xF4, 0xC1, 0xE1,
    [148] = 0xB4,
    [224] = 0xF6, 0xC0, 0xE7, 0xD6, [229] = 0xC5,
};

static bool keyboard_key_down(const rl_n64 *m, unsigned key)
{
    return (m->pif.keyboard_keys[key / 64] & (UINT64_C(1) << (key % 64))) != 0;
}

static unsigned keyboard_comm(rl_n64 *m, unsigned port, const uint8_t *in, unsigned send, unsigned recv, uint8_t *out)
{
    if (send == 1 && (in[0] == 0 || in[0] == 0xFF)) {
        out[0] = 0;
        out[1] = 2;
        out[2] = 0;
        return 1u | (recv > 3 ? 2u : 0u);
    }
    if (send != 2 || in[0] != 0x13)
        return 0;
    m->pif.keyboard_leds[port] = in[1] & (KEYBOARD_LED_NUM | KEYBOARD_LED_CAPS | KEYBOARD_LED_POWER);
    out[6] = keyboard_key_down(m, KEYBOARD_HOME_USAGE) ? KEYBOARD_STATUS_HOME : 0;
    uint8_t pressed[3];
    unsigned count = 0;
    for (unsigned key = 0; key < sizeof key_matrix; ++key) {
        uint8_t code = key_matrix[key];
        if (!code || !keyboard_key_down(m, key))
            continue;
        if (count == sizeof pressed) {
            out[6] |= KEYBOARD_STATUS_ROLLOVER;
            return 1u | (recv > 7 ? 2u : 0u);
        }
        unsigned i = count++;
        while (i && pressed[i - 1] > code) {
            pressed[i] = pressed[i - 1];
            --i;
        }
        pressed[i] = code;
    }
    for (unsigned i = 0; i < count; ++i) {
        out[2 * i] = (uint8_t)((pressed[i] >> 4) + 2u);
        out[2 * i + 1] = (uint8_t)((pressed[i] & 15u) + 1u);
    }
    return 1u | (recv > 7 ? 2u : 0u);
}

bool rl_n64_vru_supply_result(rl_n64 *m, const uint8_t data[36])
{
    if (!m || !m->pif.pad_vru || !data || m->pif.vru.result_ready || m->pif.vru.result_unavailable)
        return false;
    memcpy(m->pif.vru.result, data, 36);
    m->pif.vru.result_ready = true;
    return true;
}

bool rl_n64_vru_result_unavailable(const rl_n64 *m) { return m && m->pif.vru.result_unavailable; }

/** @brief Frames VRU commands without synthesizing recognition results.
 * coverage: n64/modes pif.pad.vru
 * coverage: n64/registers joybus:0x09
 */
static unsigned vru_comm(rl_n64 *m, const uint8_t *in, unsigned send, unsigned recv, uint8_t *out)
{
    if (!send)
        return 0;
    switch (in[0]) {
    case 0x00:
    case 0xFF:
        if (send != 1 || recv != 3)
            return 0;
        if (in[0] == 0xFF)
            memset(&m->pif.vru, 0, sizeof m->pif.vru);
        out[1] = 1;
        return 1;
    case 0x09:
        if (send != 3 || recv != 37 || in[1] || in[2])
            return 0;
        if (!m->pif.vru.result_ready) {
            m->pif.vru.result_unavailable = true;
            if (m->k)
                rl_sched_break(m->k);
            return 0;
        }
        memcpy(out, m->pif.vru.result, 36);
        out[36] = data_crc(out, 36);
        m->pif.vru.result_ready = false;
        return 1;
    case 0x0A:
        if (send != 23 || recv != 1 || in[1] || in[2])
            return 0;
        out[0] = data_crc(in + 3, 20);
        return 1;
    case 0x0B:
        if (send != 3 || recv != 3 || in[1] || in[2])
            return 0;
        out[0] = m->pif.vru.mode;
        out[2] = data_crc(out, 2);
        return 1;
    case 0x0C:
        if (send != 7 || recv != 1 || in[1] || in[2])
            return 0;
        m->pif.vru.mode = in[3] & 7u;
        out[0] = data_crc(in + 3, 4);
        return 1;
    case 0x0D:
        if (send != 3 || recv != 1)
            return 0;
        out[0] = 0;
        return 1;
    default:
        return 0;
    }
}

static uint8_t mouse_axis(int64_t count)
{
    return (uint8_t)(count > 127 ? 127 : count < -128 ? -128 : count);
}

static unsigned mouse_comm(uint8_t cmd, unsigned recv, uint8_t *out)
{
    if (cmd == 0 || cmd == 0xFF) {
        out[0] = 2;
        out[1] = 0;
        out[2] = 2;
        return 1;
    }
    if (cmd != 1)
        return 0;
    rl_input_hid_source source;
    rl_input_snapshot input;
    rl_mouse_hid_state mouse;
    rl_input_hid_prepare(&source);
    if (rl_input_hid_snapshot(&source, recv > 2, &input, &mouse)) {
        uint32_t buttons = input.pointer.buttons;
        out[0] = ((buttons & (1u << RL_PTR_LEFT)) ? 0x80u : 0u) |
                 ((buttons & (1u << RL_PTR_RIGHT)) ? 0x40u : 0u);
        out[1] = 0;
        out[2] = mouse_axis(input.pointer.dx);
        out[3] = mouse_axis(-(int64_t)input.pointer.dy);
    }
    return 1u | (recv > 4 ? 2u : 0u);
}

unsigned rl_n64_pad_comm(rl_n64 *m, unsigned port, unsigned send, unsigned recv, const uint8_t *input, uint8_t *output)
{
    if (port == 0 && m->pif.pad1_device == PAD_MOUSE)
        return send ? mouse_comm(input[0], recv, output) : 0;
    if (port == 0 && m->pif.pad1_device == PAD_TRAIN) {
        if (send != 1)
            return 0;
        if (input[0] == 0 || input[0] == 0xFF) {
            output[0] = 5;
            output[1] = 0;
            output[2] = 2;
            return 1u | (recv > 3 ? 2u : 0u);
        }
        if (input[0] != 1)
            return 0;
        uint16_t packet = m->pif.pad[0].buttons;
        output[0] = (uint8_t)(packet >> 8);
        output[1] = (uint8_t)packet;
        output[2] = output[3] = 0;
        return 1u | (recv > 4 ? 2u : 0u);
    }
    if (port == 3 && m->pif.pad_vru)
        return vru_comm(m, input, send, recv, output);
    if (m->pif.pad_keyboard & (1u << port))
        return keyboard_comm(m, port, input, send, recv, output);
    bool valid = false, over = false;

    /* coverage: n64/registers joybus:0xFF */
    if (input[0] == 0x00 || input[0] == 0xFF) {
        output[0] = 0x05;
        output[1] = 0x00;
        /* coverage: n64/modes pif.pak.status-byte */
        output[2] = rl_n64_pak_status(m, port);
        valid = true;
    }

    /* coverage: n64/registers joybus:0x01 */
    if (input[0] == 0x01) {
        const n64_pad *p = &m->pif.pad[port];
        output[0] = (uint8_t)(p->buttons >> 8);
        output[1] = (uint8_t)p->buttons;
        output[2] = (uint8_t)p->x;
        output[3] = (uint8_t)p->y;
        over = recv > 4;
        valid = true;
    }

    /* coverage: n64/registers joybus:0x02 */
    if (input[0] == 0x02 && send >= 3 && recv >= 1) {
        unsigned n = recv < 33 ? recv : 33;
        memset(output, 0, n);
        unsigned encoded = (unsigned)input[1] << 8 | input[2];
        bool active = rl_n64_pak_address(m, port, (uint16_t)encoded);
        if (active)
            rl_n64_pak_read(m, port, encoded & ~31u, output, n < 32 ? n : 32);
        valid = true;
        if (recv >= 33)
            output[32] = data_crc(output, 32) ^ (active ? 0u : 0xFFu);
    }

    /* coverage: n64/registers joybus:0x03 */
    if (input[0] == 0x03 && send >= 4 && recv >= 1) {
        unsigned n = send - 3 < 32 ? send - 3 : 32;
        unsigned encoded = (unsigned)input[1] << 8 | input[2];
        bool active = rl_n64_pak_address(m, port, (uint16_t)encoded);
        if (active)
            rl_n64_pak_write(m, port, encoded & ~31u, &input[3], n);
        output[0] = n == 32 ? data_crc(&input[3], 32) : 0x00;
        if (!active)
            output[0] ^= 0xFF;
        valid = true;
    }

    return (valid ? 1u : 0u) | (over ? 2u : 0u);
}
