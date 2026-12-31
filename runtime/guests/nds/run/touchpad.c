/**
 * @file touchpad.c
 * @brief Default picture policy for the first pad.
 */
#include "play.h"

#include <relift/touchpad_layout.h>

const struct rl_touchpad_guest *rl_nds_touchpad(void)
{
    static rl_touchpad_defaults defaults;
    static const rl_touchpad_hint hint = { .fractional = true, .game_touch = true, .keep_clear = true };
    return rl_touchpad_build(&defaults, rl_nds_ports, "nds", 256, 384, &hint);
}
