/**
 * @file ports.c
 * @brief The NES and Famicom native input ports: two standard controllers in
 * the bit order of RL_NES_PAD_*, read through relift's input layer.
 */
#include "ports.h"

static const rl_control_decl g_pad1[] = {
    {"a", RL_CONTROL_BUTTON, "gamepad:south,key:x", "A"},
    {"b", RL_CONTROL_BUTTON, "gamepad:west,key:z", "B"},
    {"select", RL_CONTROL_BUTTON, "gamepad:back,key:right_shift", "Select"},
    {"start", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Start"},
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up", "D-pad up"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down", "D-pad down"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left", "D-pad left"},
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right", "D-pad right"},
};

static const rl_control_decl g_pad2[] = {
    {"a", RL_CONTROL_BUTTON, "gamepad2:south", "A"},
    {"b", RL_CONTROL_BUTTON, "gamepad2:west", "B"},
    {"select", RL_CONTROL_BUTTON, "gamepad2:back", "Select"},
    {"start", RL_CONTROL_BUTTON, "gamepad2:start", "Start"},
    {"up", RL_CONTROL_BUTTON, "gamepad2:dpad_up,gamepad2:left_y+", "D-pad up"},
    {"down", RL_CONTROL_BUTTON, "gamepad2:dpad_down,gamepad2:left_y-", "D-pad down"},
    {"left", RL_CONTROL_BUTTON, "gamepad2:dpad_left,gamepad2:left_x-", "D-pad left"},
    {"right", RL_CONTROL_BUTTON, "gamepad2:dpad_right,gamepad2:left_x+", "D-pad right"},
};

const rl_port_decl rl_nes_ports[] = {
    {"pad1", "NES controller 1", 8, g_pad1},
    {"pad2", "NES controller 2", 8, g_pad2},
};
const uint32_t rl_nes_ports_count = 2;

static uint8_t read_pad(const char *port, const rl_control_decl *decl)
{
    uint8_t held = 0;
    for (uint32_t i = 0; i < 8; i++)
        if (rl_ports_read(rl_ports_find(port, decl[i].id)) >= 0.5f)
            held = (uint8_t)(held | 1u << i);
    return held;
}

void rl_nes_poll_ports(rl_nes_machine *m)
{
    rl_nes_machine_set_pad(m, 0, read_pad("pad1", g_pad1));
    rl_nes_machine_set_pad(m, 1, read_pad("pad2", g_pad2));
}
