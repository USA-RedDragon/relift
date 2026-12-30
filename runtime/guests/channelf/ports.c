/**
 * @file ports.c
 * @brief The Channel F's native input ports: the four console buttons and
 * the two hand controllers (eight directions, twist both ways, pull, push),
 * read through relift's input layer into the machine's port bits.
 */
#include "channelf.h"

static const rl_control_decl g_console[] = {
    {"time", RL_CONTROL_BUTTON, "key:1", "Time"},
    {"mode", RL_CONTROL_BUTTON, "key:2", "Mode"},
    {"hold", RL_CONTROL_BUTTON, "key:3", "Hold"},
    {"start", RL_CONTROL_BUTTON, "gamepad:start,key:4", "Start"},
};

static const rl_control_decl g_stick[] = {
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right", "Right"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left", "Left"},
    {"back", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down", "Back"},
    {"forward", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up", "Forward"},
    {"twist_ccw", RL_CONTROL_BUTTON, "gamepad:left_shoulder,key:q", "Twist counterclockwise"},
    {"twist_cw", RL_CONTROL_BUTTON, "gamepad:right_shoulder,key:w", "Twist clockwise"},
    {"pull", RL_CONTROL_BUTTON, "gamepad:east,key:x", "Pull"},
    {"push", RL_CONTROL_BUTTON, "gamepad:south,key:z", "Push"},
};

const rl_port_decl channelf_ports[] = {
    {"console", "Channel F console buttons", 4, g_console},
    {"p1", "Channel F hand controller", 8, g_stick},
    {"p2", "Channel F hand controller", 8, g_stick},
};
const uint32_t channelf_ports_count = 3;

static uint8_t read_bits(const char *port, const rl_control_decl *controls, uint32_t count)
{
    uint8_t bits = 0;
    for (uint32_t i = 0; i < count; i++)
        if (rl_ports_read(rl_ports_find(port, controls[i].id)) >= 0.5f)
            bits = (uint8_t)(bits | 1u << i);
    return bits;
}

void channelf_poll_ports(channelf *m, uint64_t now)
{
    uint8_t buttons = read_bits("console", g_console, 4);
    uint8_t left = read_bits("p1", g_stick, 8);
    uint8_t right = read_bits("p2", g_stick, 8);
    channelf_set_input(m, now, buttons, right, left);
}
