/**
 * @file touchpad.c
 * @brief Default picture policy for the first pad.
 */
#include "gb.h"

#include <relift/touchpad_layout.h>

extern const rl_port_decl rl_gb_ports[];

const struct rl_touchpad_guest *rl_gb_touchpad(void)
{
    static rl_touchpad_defaults defaults;
    return rl_touchpad_build(&defaults, rl_gb_ports, "gb", 160, 144, NULL);
}
