/**
 * @file touchpad.c
 * @brief Default picture policy for the first pad.
 */
#include "gba.h"

#include <relift/touchpad_layout.h>

const struct rl_touchpad_guest *rl_gba_touchpad(void)
{
    static rl_touchpad_defaults defaults;
    return rl_touchpad_build(&defaults, rl_gba_ports, "gba", 240, 160, NULL);
}
