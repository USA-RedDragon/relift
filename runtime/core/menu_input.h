/**
 * @file menu_input.h
 * @brief The active interaction owns raw input before hotkeys, navigation and the game.
 */
#ifndef RELIFT_MENU_INPUT_H
#define RELIFT_MENU_INPUT_H

#include <relift/input.h>
#include <relift/menu.h>

/** @brief Milliseconds, shared cadence with launcher/src/ui/gamepad.rs. */
enum { RL_MENU_REPEAT_DELAY = 385, RL_MENU_REPEAT_INTERVAL = 75 };

typedef struct rl_menu_repeat {
    uint64_t source, deadline, notice_context;
    int nav;
} rl_menu_repeat;

/** @brief The most recent press owns repeat. Only directions repeat, never confirm or back. */
static inline int rl_menu_press(rl_menu_repeat *r, int nav, uint64_t source, uint64_t now)
{
    r->source = source;
    r->notice_context = 0;
    r->nav = nav;
    r->deadline = nav >= RL_MENU_UP && nav <= RL_MENU_RIGHT ? now + RL_MENU_REPEAT_DELAY : 0;
    return nav;
}

static inline void rl_menu_release(rl_menu_repeat *r, uint64_t source)
{
    if (r->source == source)
        r->deadline = 0;
}

/** @brief Return at most one action after a slow frame, never a burst of stale steps. */
static inline int rl_menu_tick(rl_menu_repeat *r, uint64_t now)
{
    if (r->deadline && r->notice_context && r->notice_context != rl_menu_notice_context())
        r->deadline = 0;
    if (!r->deadline || now < r->deadline)
        return -1;
    r->deadline = now + RL_MENU_REPEAT_INTERVAL;
    return r->nav;
}

/** @brief Latch the dominant axis until it rests or another direction clearly wins. SDL y grows down. */
static inline int rl_menu_stick(rl_menu_repeat *r, uint64_t source, int x, int y, uint64_t now)
{
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    int peak = ax > ay ? ax : ay;
    if (r->deadline && r->source == source) {
        int held = r->nav == RL_MENU_UP ? -y : r->nav == RL_MENU_DOWN ? y : r->nav == RL_MENU_LEFT ? -x : x;
        if (held > 12000 && (peak <= 20000 || peak - held < 4000))
            return -1;
        rl_menu_release(r, source);
    }
    if (peak <= 20000)
        return -1;
    int nav = ax > ay ? (x > 0 ? RL_MENU_RIGHT : RL_MENU_LEFT) : (y > 0 ? RL_MENU_DOWN : RL_MENU_UP);
    return rl_menu_press(r, nav, source, now);
}

/** @brief Quantize a vertical stick in gameplay coordinates (positive up). */
static inline int rl_menu_stick_y_direction(int y) { return y > 20000 ? 1 : y < -20000 ? -1 : 0; }

/** @brief Capture a signed vertical direction, or ignore neutral. */
static inline void rl_menu_capture_stick_y(bool right, int direction)
{
    if (direction > 0)
        rl_menu_capture(right ? "gamepad:right_y+" : "gamepad:left_y+");
    else if (direction < 0)
        rl_menu_capture(right ? "gamepad:right_y-" : "gamepad:left_y-");
}

/** @brief The keys the menu reads, whatever the host calls them (SDL keycodes, DOM codes); RL_NAVKEY_OTHER: none. */
enum rl_nav_key {
    RL_NAVKEY_OTHER = 0,
    RL_NAVKEY_UP,
    RL_NAVKEY_DOWN,
    RL_NAVKEY_LEFT,
    RL_NAVKEY_RIGHT,
    RL_NAVKEY_ENTER,
    RL_NAVKEY_SPACE,
    RL_NAVKEY_ESCAPE,
    RL_NAVKEY_BACKSPACE,
    RL_NAVKEY_TAB,
    RL_NAVKEY_PAGEUP,
    RL_NAVKEY_PAGEDOWN,
    RL_NAVKEY_Q,
    RL_NAVKEY_E
};

/** @brief The controller buttons the menu reads (the standard layout: SOUTH is A on an Xbox pad). */
enum rl_nav_pad {
    RL_NAVPAD_OTHER = 0,
    RL_NAVPAD_DPAD_UP,
    RL_NAVPAD_DPAD_DOWN,
    RL_NAVPAD_DPAD_LEFT,
    RL_NAVPAD_DPAD_RIGHT,
    RL_NAVPAD_SOUTH,
    RL_NAVPAD_EAST,
    RL_NAVPAD_WEST,
    RL_NAVPAD_START,
    RL_NAVPAD_LEFT_SHOULDER,
    RL_NAVPAD_RIGHT_SHOULDER
};

/** @brief What a key does in the open menu (enum rl_menu_nav), -1 for none. The one table every host uses. */
static inline int rl_menu_key_nav(int key, bool shift)
{
    switch (key) {
    case RL_NAVKEY_UP: return RL_MENU_UP;
    case RL_NAVKEY_DOWN: return RL_MENU_DOWN;
    case RL_NAVKEY_LEFT: return RL_MENU_LEFT;
    case RL_NAVKEY_RIGHT: return RL_MENU_RIGHT;
    case RL_NAVKEY_ENTER:
    case RL_NAVKEY_SPACE: return RL_MENU_ACCEPT;
    case RL_NAVKEY_ESCAPE:
    case RL_NAVKEY_BACKSPACE: return RL_MENU_BACK;
    case RL_NAVKEY_TAB: return shift ? RL_MENU_PREV : RL_MENU_NEXT;
    case RL_NAVKEY_PAGEDOWN:
    case RL_NAVKEY_E: return RL_MENU_NEXT;
    case RL_NAVKEY_PAGEUP:
    case RL_NAVKEY_Q: return RL_MENU_PREV;
    default: return -1;
    }
}

/** @brief What a controller button does in the open menu (enum rl_menu_nav), -1 for none. */
static inline int rl_menu_pad_nav(int button)
{
    switch (button) {
    case RL_NAVPAD_DPAD_UP: return RL_MENU_UP;
    case RL_NAVPAD_DPAD_DOWN: return RL_MENU_DOWN;
    case RL_NAVPAD_DPAD_LEFT: return RL_MENU_LEFT;
    case RL_NAVPAD_DPAD_RIGHT: return RL_MENU_RIGHT;
    case RL_NAVPAD_SOUTH: return RL_MENU_ACCEPT;
    case RL_NAVPAD_EAST:
    case RL_NAVPAD_START: return RL_MENU_BACK;
    case RL_NAVPAD_LEFT_SHOULDER: return RL_MENU_PREV;
    case RL_NAVPAD_RIGHT_SHOULDER: return RL_MENU_NEXT;
    case RL_NAVPAD_WEST: return RL_MENU_COMPACT;
    default: return -1;
    }
}

/** @brief The right stick owns repeat only while this particular document is open. */
static inline int rl_menu_notice_stick(rl_menu_repeat *r, uint64_t source, int y, uint64_t now)
{
    uint64_t context = rl_menu_notice_context();
    if (!context || (r->source == source && r->notice_context != context))
        rl_menu_release(r, source);
    if (!context)
        return -1;
    int nav = rl_menu_stick(r, source, 0, y, now);
    if (nav >= 0)
        r->notice_context = context;
    return nav;
}

enum rl_input_owner {
    RL_OWNER_GAME,
    RL_OWNER_MENU,
    RL_OWNER_TEXT,
    RL_OWNER_MEASURE,
    RL_OWNER_BIND,
    RL_OWNER_POINTER
};

/** @brief The exclusive input recipient for this event. */
enum rl_input_owner rl_menu_input_owner(void);

/** @brief Sample raw controls for the owner, then quiet them before publishing to the game. */
void rl_menu_filter_input(rl_input_snapshot *s, uint64_t now_ns);

#endif