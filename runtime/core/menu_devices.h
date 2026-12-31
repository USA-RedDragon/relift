/** @file menu_devices.h
 * @brief Browser keyboard and standard gamepad events, with or without a menu.
 */
#ifndef RELIFT_MENU_DEVICES_H
#define RELIFT_MENU_DEVICES_H

#include "menu_input.h"
#include "menu_wire.h"

static const struct {
    unsigned usage;
    int nav;
    const char *token;
} rl_wire_keys[RL_WIRE_KEY_COUNT] = {
    [RL_WIRE_KEY_F1] = { 58, RL_NAVKEY_OTHER, "key:f1" },
    [RL_WIRE_KEY_ESCAPE] = { 41, RL_NAVKEY_ESCAPE, "key:escape" },
    [RL_WIRE_KEY_INSERT] = { 73, RL_NAVKEY_OTHER, NULL },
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
    [RL_WIRE_KEY_PAGEUP] = { 75, RL_NAVKEY_PAGEUP, NULL },
    [RL_WIRE_KEY_PAGEDOWN] = { 78, RL_NAVKEY_PAGEDOWN, NULL },
    [RL_WIRE_KEY_F12] = { 69, RL_NAVKEY_OTHER, "key:f12" },
};

/** @brief Standard-layout pad, in browser order. */
static const struct {
    int button, nav;
    const char *token;
} rl_wire_buttons[] = {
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

static inline uint32_t rl_wire_word(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline unsigned rl_wire_keyboard(rl_input_snapshot *s, const uint8_t event[16], bool deliver)
{
    uint32_t kind = rl_wire_word(event), usage = rl_wire_word(event + 4);
    uint32_t down = rl_wire_word(event + 8), flags = rl_wire_word(event + 12);
    if (kind == RL_WIRE_KEY && usage > RL_WIRE_KEY_NONE && usage < RL_WIRE_KEY_COUNT) {
        unsigned physical = flags >> RL_WIRE_KEY_PHYSICAL_SHIFT & 255u;
        usage = physical ? physical : rl_wire_keys[usage].usage;
    } else if (kind != RL_WIRE_HID_KEY) {
        return 0;
    }
    if (!usage || usage >= 256 || down > 1)
        return 0;
    s->modifiers = flags & RL_WIRE_KEY_LOCK_MASK;
    uint64_t bit = UINT64_C(1) << (usage % 64);
    if (down && deliver)
        s->keys[usage / 64] |= bit;
    else
        s->keys[usage / 64] &= ~bit;
    return usage;
}

static inline void rl_wire_button(rl_input_pad *pad, unsigned index, bool down)
{
    if (index >= sizeof rl_wire_buttons / sizeof *rl_wire_buttons)
        return;
    uint32_t bit = 1u << rl_wire_buttons[index].button;
    pad->connected = true;
    if (down)
        pad->buttons |= bit;
    else
        pad->buttons &= ~bit;
}

#endif
