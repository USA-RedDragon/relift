/** @file buttons.h
 * @brief Game Boy joypad register order for a declared controller.
 */
#ifndef RELIFT_GB_BUTTONS_H
#define RELIFT_GB_BUTTONS_H

#include <relift/ports.h>

static inline void rl_gb_find_buttons(rl_control_ref pad[8])
{
    static const char *const names[] = {"a", "b", "select", "start", "right", "left", "up", "down"};
    for (unsigned i = 0; i < 8; i++)
        pad[i] = rl_ports_find("p1", names[i]);
}

static inline uint8_t rl_gb_read_buttons(const rl_control_ref pad[8])
{
    uint8_t mask = 0;
    for (unsigned i = 0; i < 8; i++)
        if (rl_ports_read(pad[i]) > 0.5f)
            mask |= (uint8_t)(1u << i);
    return mask;
}

#endif
