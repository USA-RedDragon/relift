/**
 * @file menu_wire.c
 * @brief The menu for a host that is a web page (menu_wire.h).
 */
#include "menu_wire.h"

#include "menu_input.h"
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static rl_menu_repeat g_repeat;
static bool g_was_open;

static int32_t get(const uint8_t *p, int i)
{
    return (int32_t)((uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 |
                     (uint32_t)p[i * 4 + 3] << 24);
}

static void put16(uint8_t *p, int i, uint32_t v)
{
    p[i * 2] = (uint8_t)v;
    p[i * 2 + 1] = (uint8_t)(v >> 8);
}

#include <relift/input_names.h>

static void capture_key_usage(unsigned usage)
{
    const char *name = NULL;
#define X(kind, text, code) if (!strcmp(#kind, "KEY") && usage == (unsigned)(code)) name = text;
    RL_INPUT_NAMES(X)
#undef X
    if (name) {
        char token[48];
        snprintf(token, sizeof token, "key:%s", name);
        rl_menu_capture(token);
    }
}

/* USB HID usages and tokens from input_names.h. Insert and Page Up/Down are navigation only. */
static const struct {
    unsigned usage;
    int nav;
    const char *token;
} keys[RL_WIRE_KEY_COUNT] = {
    [RL_WIRE_KEY_F1] = { 58, RL_NAVKEY_OTHER, "key:f1" },
    [RL_WIRE_KEY_ESCAPE] = { 41, RL_NAVKEY_ESCAPE, "key:escape" },
    [RL_WIRE_KEY_ENTER] = { 40, RL_NAVKEY_ENTER, "key:enter" },
    [RL_WIRE_KEY_BACKSPACE] = { 42, RL_NAVKEY_BACKSPACE, "key:backspace" },
    [RL_WIRE_KEY_UP] = { 82, RL_NAVKEY_UP, "key:up" },
    [RL_WIRE_KEY_DOWN] = { 81, RL_NAVKEY_DOWN, "key:down" },
    [RL_WIRE_KEY_LEFT] = { 80, RL_NAVKEY_LEFT, "key:left" },
    [RL_WIRE_KEY_RIGHT] = { 79, RL_NAVKEY_RIGHT, "key:right" },
    [RL_WIRE_KEY_Q] = { 20, RL_NAVKEY_Q, "key:q" },
    [RL_WIRE_KEY_E] = { 8, RL_NAVKEY_E, "key:e" },
    [RL_WIRE_KEY_SPACE] = { 44, RL_NAVKEY_SPACE, "key:space" },
    [RL_WIRE_KEY_TAB] = { 43, RL_NAVKEY_TAB, "key:tab" },
    [RL_WIRE_KEY_PAGEUP] = { 0, RL_NAVKEY_PAGEUP, NULL },
    [RL_WIRE_KEY_PAGEDOWN] = { 0, RL_NAVKEY_PAGEDOWN, NULL },
    [RL_WIRE_KEY_F12] = { 69, RL_NAVKEY_OTHER, "key:f12" },
};

/* The wire carries one standard-layout pad, in browser order rather than rl_input_button order. */
static const struct {
    int button, nav;
    const char *token;
} buttons[] = {
    { RL_BTN_SOUTH, RL_NAVPAD_SOUTH, "gamepad:south" },
    { RL_BTN_EAST, RL_NAVPAD_EAST, "gamepad:east" },
    { RL_BTN_WEST, RL_NAVPAD_WEST, "gamepad:west" },
    { RL_BTN_NORTH, RL_NAVPAD_OTHER, "gamepad:north" },
    { RL_BTN_LEFT_SHOULDER, RL_NAVPAD_LEFT_SHOULDER, "gamepad:left_shoulder" },
    { RL_BTN_RIGHT_SHOULDER, RL_NAVPAD_RIGHT_SHOULDER, "gamepad:right_shoulder" },
    { RL_BTN_LEFT_TRIGGER, RL_NAVPAD_OTHER, "gamepad:left_trigger" },
    { RL_BTN_RIGHT_TRIGGER, RL_NAVPAD_OTHER, "gamepad:right_trigger" },
    { RL_BTN_BACK, RL_NAVPAD_OTHER, "gamepad:back" },
    { RL_BTN_START, RL_NAVPAD_START, "gamepad:start" },
    { RL_BTN_LEFT_STICK, RL_NAVPAD_OTHER, "gamepad:left_stick" },
    { RL_BTN_RIGHT_STICK, RL_NAVPAD_OTHER, "gamepad:right_stick" },
    { RL_BTN_DPAD_UP, RL_NAVPAD_DPAD_UP, "gamepad:dpad_up" },
    { RL_BTN_DPAD_DOWN, RL_NAVPAD_DPAD_DOWN, "gamepad:dpad_down" },
    { RL_BTN_DPAD_LEFT, RL_NAVPAD_DPAD_LEFT, "gamepad:dpad_left" },
    { RL_BTN_DPAD_RIGHT, RL_NAVPAD_DPAD_RIGHT, "gamepad:dpad_right" },
    { RL_BTN_GUIDE, RL_NAVPAD_OTHER, "gamepad:guide" },
};

static rl_input_snapshot g_raw;
static rl_input_pad g_calibration_pad;
static rl_input_pad g_secondary_pad;

static int16_t wire_axis(uint32_t packed, unsigned shift, bool invert)
{
    int value = (int16_t)(packed >> shift);
    if (value < -32767)
        value = -32767;
    return (int16_t)(invert ? -value : value);
}

static void toggle(void)
{
    if (rl_menu_state() == RL_MENU_CLOSED)
        rl_menu_open(RL_MENU_PAUSE, false);
    else if (!rl_menu_launcher())
        rl_menu_close();
}

/* As on desktop, configured shortcuts own their inputs ahead of built-ins and pause navigation,
 * but not in settings, capture or text entry. */
static const char *shortcuts(void)
{
    const char *text = rl_setting_binding("input.menu");
    if (!text || !*text)
        return NULL;
    enum rl_input_owner owner = rl_menu_input_owner();
    if (owner == RL_OWNER_GAME || (owner == RL_OWNER_MENU && rl_menu_state() == RL_MENU_PAUSE))
        return text;
    return NULL;
}

static void poll_shortcuts(uint64_t now_ns)
{
    static rl_input_snapshot previous;
    static rl_binding_state *timed;
    const char *text = shortcuts();
    if (text && !timed && strchr(text, '@'))
        timed = rl_binding_state_new();
    if (rl_binding_poll(timed, text, &previous, &g_raw, now_ns)) {
        g_repeat.deadline = 0;
        toggle();
    }
    previous = g_raw;
}

static void press(int nav, uint64_t source, uint64_t now)
{
    rl_menu_nav(rl_menu_press(&g_repeat, nav, source, now));
}

static void key(int k, bool down, bool shift, uint64_t now)
{
    bool open = rl_menu_state() != RL_MENU_CLOSED;
    uint64_t source = (uint64_t)k;
    if (!down) {
        rl_menu_release(&g_repeat, source);
        return;
    }
    int opener = k == RL_WIRE_KEY_F1 ? RL_MENU_KEY_F1 : k == RL_WIRE_KEY_F12 ? RL_MENU_KEY_F12
                 : k == RL_WIRE_KEY_INSERT ? RL_MENU_KEY_INSERT : k == RL_WIRE_KEY_ESCAPE ? RL_MENU_KEY_ESCAPE : -1;
    if (opener >= 0 && rl_menu_opens_with(opener, open)) {
        toggle();
        return;
    }
    if (!open)
        return;
    int nav = rl_menu_key_nav(keys[k].nav, shift);
    if (nav >= 0)
        press(nav, source, now);
}

static void pad(int b, bool down, uint64_t now)
{
    bool open = rl_menu_state() != RL_MENU_CLOSED;
    uint64_t source = (1ull << 32) | (uint32_t)b;
    if (!down) {
        rl_menu_release(&g_repeat, source);
        return;
    }
    if (buttons[b].button == RL_BTN_GUIDE && rl_menu_opens_with(RL_MENU_PAD_HOME, open)) {
        toggle();
        return;
    }
    if (!open)
        return;
    int nav = rl_menu_pad_nav(buttons[b].nav);
    if (nav >= 0)
        press(nav, source, now);
}

void rl_menu_wire_event(const uint8_t event[16], uint64_t now_ns)
{
    uint64_t now_ms = now_ns / 1000000u;
    int32_t kind = get(event, 0), a = get(event, 1), b = get(event, 2), c = get(event, 3);
    if (kind == RL_WIRE_THEME) {
        if (a == 0 || a == 1)
            rl_menu_set_dark(a != 0);
        return;
    }
    bool open = rl_menu_state() != RL_MENU_CLOSED;
    bool measuring = rl_input_measuring();
    if (measuring) {
        g_repeat = (rl_menu_repeat){ 0 };
        if (kind != RL_WIRE_RAW_PAD && kind != RL_WIRE_DEVICE && kind != RL_WIRE_VIEW &&
            kind != RL_WIRE_KEY && kind != RL_WIRE_PAD && kind != RL_WIRE_AXES && kind != RL_WIRE_SECONDARY_PAD)
            return;
    }
    switch (kind) {
    case RL_WIRE_SECONDARY_PAD:
        g_secondary_pad = (rl_input_pad){ 0 };
        if ((uint32_t)a & (1u << 17)) {
            g_secondary_pad.connected = true;
            for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; i++)
                if ((uint32_t)a & (1u << i))
                    g_secondary_pad.buttons |= 1u << buttons[i].button;
            g_secondary_pad.lx = wire_axis((uint32_t)b, 0, false);
            g_secondary_pad.ly = wire_axis((uint32_t)b, 16, true);
            g_secondary_pad.rx = wire_axis((uint32_t)c, 0, false);
            g_secondary_pad.ry = wire_axis((uint32_t)c, 16, true);
        }
        return;
    case RL_WIRE_RAW_PAD:
        g_calibration_pad = (rl_input_pad){ 0 };
        if (a == 1) {
            g_calibration_pad.connected = true;
            g_calibration_pad.lx = wire_axis((uint32_t)b, 0, false);
            g_calibration_pad.ly = wire_axis((uint32_t)b, 16, true);
            g_calibration_pad.rx = wire_axis((uint32_t)c, 0, false);
            g_calibration_pad.ry = wire_axis((uint32_t)c, 16, true);
        }
        return;
    case RL_WIRE_VIEW:
        if (a > 0 && b > 0) {
            /* The page reports device pixels per CSS pixel. Fit the menu's design units
             * into small stages without changing the touchpad or pointer coordinates. */
            float scale = c > 0 ? (float)c / 1000.0f : 0;
            float fit = (float)(a < b ? a : b) / 1080.0f;
            rl_menu_view((uint32_t)a, (uint32_t)b, scale > fit ? fit : scale);
            rl_touchpad_view((uint32_t)a, (uint32_t)b, c > 0 ? (float)c / 1000.0f : 1.0f, NULL);
        }
        break;
    case RL_WIRE_TOUCH:
        if ((a & 3) <= RL_TOUCHPAD_CANCEL && a >= 0) {
            if (open)
                rl_menu_pointer(a & 3, (float)b, (float)c);
            else
                rl_touchpad_finger((uint64_t)(a >> 2), a & 3, (float)b, (float)c);
        }
        break;
    case RL_WIRE_DEVICE:
        if (b == 0) {
            g_raw.pads[0] = (rl_input_pad){ 0 };
            g_secondary_pad = (rl_input_pad){ 0 };
            g_calibration_pad = (rl_input_pad){ 0 };
        }
        rl_touchpad_set_touch_screen(a != 0);
        rl_touchpad_gamepad(b > 0, b > 0 ? "gamepad" : "", b > 0 ? (uint32_t)b : 0);
        break;
    case RL_WIRE_NAV:
        if (open && a >= RL_MENU_UP && a <= RL_MENU_COMPACT) {
            if (b)
                press(a, (uint64_t)(2ull << 32) | (uint32_t)a, now_ms);
            else
                rl_menu_release(&g_repeat, (uint64_t)(2ull << 32) | (uint32_t)a);
        }
        break;
    case RL_WIRE_POINTER:
        if (open && a >= 0 && a <= 3)
            rl_menu_pointer(a, (float)b, (float)c);
        break;
    case RL_WIRE_WHEEL:
        if (open)
            rl_menu_wheel((float)a / 100.0f);
        break;
    case RL_WIRE_HID_KEY:
        if (open && b && a > 0 && a < 256 && rl_menu_input_owner() == RL_OWNER_BIND)
            capture_key_usage((unsigned)a);
        break;
    case RL_WIRE_KEY:
        if (a > RL_WIRE_KEY_NONE && a < RL_WIRE_KEY_COUNT) {
            unsigned physical = (uint32_t)c >> RL_WIRE_KEY_PHYSICAL_SHIFT & 255u;
            unsigned usage = physical ? physical : keys[a].usage;
            if (usage) {
                uint64_t bit = 1ull << (usage % 64);
                if (b)
                    g_raw.keys[usage / 64] |= bit;
                else
                    g_raw.keys[usage / 64] &= ~bit;
            }
            if (open && b && usage && a != RL_WIRE_KEY_ESCAPE && rl_menu_input_owner() == RL_OWNER_BIND) {
                capture_key_usage(usage);
                break;
            }
            if (measuring || rl_ports_binding_uses(shortcuts(), keys[a].token, -1))
                g_repeat.deadline = 0;
            else
                key(a, b != 0, ((uint32_t)c & RL_WIRE_KEY_SHIFT) != 0, now_ms);
        }
        break;
    case RL_WIRE_PAD:
        if (a >= 0 && (size_t)a < sizeof buttons / sizeof buttons[0]) {
            uint32_t bit = 1u << buttons[a].button;
            g_raw.pads[0].connected = true;
            if (b)
                g_raw.pads[0].buttons |= bit;
            else
                g_raw.pads[0].buttons &= ~bit;
            if (measuring || rl_ports_binding_uses(shortcuts(), buttons[a].token, 0))
                g_repeat.deadline = 0;
            else
                pad(a, b != 0, now_ms);
        }
        break;
    case RL_WIRE_AXES: {
        if (a < -32767 || a > 32767 || b < -32767 || b > 32767 || c < -32767 || c > 32767)
            break;
        int old_left = rl_menu_stick_y_direction(g_raw.pads[0].ly);
        int old_right = rl_menu_stick_y_direction(g_raw.pads[0].ry);
        g_raw.pads[0].connected = true;
        g_raw.pads[0].lx = (int16_t)a;
        g_raw.pads[0].ly = (int16_t)-b;
        g_raw.pads[0].ry = (int16_t)-c;
        if (rl_menu_input_owner() == RL_OWNER_BIND) {
            g_repeat.deadline = 0;
            int left = rl_menu_stick_y_direction(g_raw.pads[0].ly), right = rl_menu_stick_y_direction(g_raw.pads[0].ry);
            if (left == old_left)
                left = 0;
            if (right == old_right)
                right = 0;
            if (right * g_raw.pads[0].ry > left * g_raw.pads[0].ly)
                rl_menu_capture_stick_y(true, right);
            else
                rl_menu_capture_stick_y(false, left);
        } else if (open && !measuring) {
            const char *text = shortcuts();
            if (rl_ports_binding_uses(text, "gamepad:left_x", 0))
                a = 0;
            if (rl_ports_binding_uses(text, "gamepad:left_y", 0))
                b = 0;
            if (rl_ports_binding_uses(text, "gamepad:right_y", 0))
                c = 0;
            const uint64_t right = 4ull << 32;
            int nav = rl_menu_notice_stick(&g_repeat, right, c, now_ms);
            if (nav < 0 && (!g_repeat.deadline || g_repeat.source != right))
                nav = rl_menu_stick(&g_repeat, 3ull << 32, a, b, now_ms);
            if (nav >= 0)
                rl_menu_nav(nav);
        }
        break;
    }
    default:
        break;
    }
    poll_shortcuts(now_ns);
}

void rl_menu_wire_tick(uint64_t now_ns)
{
    poll_shortcuts(now_ns);
    if (!rl_input_measuring()) {
        rl_input_snapshot sample = g_raw;
        sample.pads[1] = g_secondary_pad;
        if (g_calibration_pad.connected) {
            sample.pads[0].rx = g_calibration_pad.rx;
            sample.pads[0].ry = g_calibration_pad.ry;
        }
        rl_menu_filter_input(&sample, now_ns);
        rl_input_publish(&sample);
    }
    if (rl_input_measuring()) {
        g_repeat = (rl_menu_repeat){ 0 };
        rl_input_snapshot sample = { 0 };
        sample.pads[0] = g_calibration_pad;
        rl_menu_filter_input(&sample, now_ns);
        rl_input_publish(&sample);
        return;
    }
    if (!g_repeat.deadline)
        return;
    if (rl_menu_state() == RL_MENU_CLOSED) {
        g_repeat.deadline = 0;
        return;
    }
    int nav = rl_menu_tick(&g_repeat, now_ns / 1000000u);
    if (nav >= 0)
        rl_menu_nav(nav);
}

size_t rl_menu_wire_overlay(uint8_t *out, size_t cap)
{
    uint32_t w = 0, h = 0;
    int32_t dirty[4];
    const uint8_t *px = rl_menu_pixels(&w, &h, dirty);
    if (!px) {
        if (!g_was_open || cap < 12)
            return 0;
        g_was_open = false;
        memset(out, 0, 12);
        return 12;
    }
    g_was_open = true;
    if (dirty[2] <= 0 || dirty[3] <= 0)
        return 0;
    size_t n = 12 + (size_t)dirty[2] * (size_t)dirty[3] * 4;
    if (!out || cap < n)
        return 0;
    put16(out, 0, w);
    put16(out, 1, h);
    put16(out, 2, (uint32_t)dirty[0]);
    put16(out, 3, (uint32_t)dirty[1]);
    put16(out, 4, (uint32_t)dirty[2]);
    put16(out, 5, (uint32_t)dirty[3]);
    for (int32_t y = 0; y < dirty[3]; y++)
        memcpy(out + 12 + (size_t)y * (size_t)dirty[2] * 4, px + ((size_t)(dirty[1] + y) * w + (size_t)dirty[0]) * 4,
               (size_t)dirty[2] * 4);
    return n;
}