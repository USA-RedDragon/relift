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
