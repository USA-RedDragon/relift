/**
 * @file menu_input.h
 * @brief The active interaction owns raw input before hotkeys, navigation and the game.
 */
#ifndef RELIFT_MENU_INPUT_H
#define RELIFT_MENU_INPUT_H

#include <relift/input.h>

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
