/**
 * @file ports.c
 * @brief The Supervision's native input port: the joypad in the bit order
 * of register 0x2020, read through relift's input layer.
 */
#include "machine.h"

static const rl_control_decl g_pad[] = {
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right", "D-pad right"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left", "D-pad left"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down", "D-pad down"},
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up", "D-pad up"},
    {"b", RL_CONTROL_BUTTON, "gamepad:west,key:z", "B"},
    {"a", RL_CONTROL_BUTTON, "gamepad:south,key:x", "A"},
    {"select", RL_CONTROL_BUTTON, "gamepad:back,key:right_shift", "Select"},
    {"start", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Start"},
};

const rl_port_decl sv_ports[] = {
    {"pad", "Supervision joypad", 8, g_pad},
};
const uint32_t sv_ports_count = 1;

void sv_poll_ports(sv_machine *m)
{
    uint8_t held = 0;
    for (uint32_t i = 0; i < 8; i++)
        if (rl_ports_read(rl_ports_find("pad", g_pad[i].id)) >= 0.5f)
            held = (uint8_t)(held | 1u << i);
    sv_set_pad(m, held);
}
