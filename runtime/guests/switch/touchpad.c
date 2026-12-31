/**
 * @file touchpad.c
 * @brief Default picture policy for the first pad.
 */
#include "hid_priv.h"

#include <relift/touchpad_layout.h>

const struct rl_touchpad_guest *rl_switch_touchpad(void)
{
    static rl_touchpad_defaults defaults;
    static const rl_touchpad_hint hint = { .fractional = true, .game_touch = true };
    return rl_touchpad_build(&defaults, rl_switch_ports, "switch", 1280, 720, &hint);
}
