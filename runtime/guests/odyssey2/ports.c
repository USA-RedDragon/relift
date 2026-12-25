/**
 * @file ports.c
 * @brief The Odyssey 2's native input ports: the 48-key membrane keyboard in
 * its scan order (row r, bit k is key 8r+k) and the two joysticks (four
 * directions and the button), read through relift's input layer.
 */
#include "odyssey2.h"

static const rl_control_decl g_keys[] = {
    {"0", RL_CONTROL_BUTTON, "key:0"},
    {"1", RL_CONTROL_BUTTON, "key:1"},
    {"2", RL_CONTROL_BUTTON, "key:2"},
    {"3", RL_CONTROL_BUTTON, "key:3"},
    {"4", RL_CONTROL_BUTTON, "key:4"},
    {"5", RL_CONTROL_BUTTON, "key:5"},
    {"6", RL_CONTROL_BUTTON, "key:6"},
    {"7", RL_CONTROL_BUTTON, "key:7"},
    {"8", RL_CONTROL_BUTTON, "key:8"},
    {"9", RL_CONTROL_BUTTON, "key:9"},
    {"row1_2", RL_CONTROL_BUTTON, NULL},
    {"row1_3", RL_CONTROL_BUTTON, NULL},
    {"space", RL_CONTROL_BUTTON, "key:space"},
    {"question", RL_CONTROL_BUTTON, "key:slash"},
    {"l", RL_CONTROL_BUTTON, "key:l"},
    {"p", RL_CONTROL_BUTTON, "key:p"},
    {"plus", RL_CONTROL_BUTTON, "key:kp_plus"},
    {"w", RL_CONTROL_BUTTON, "key:w"},
    {"e", RL_CONTROL_BUTTON, "key:e"},
    {"r", RL_CONTROL_BUTTON, "key:r"},
    {"t", RL_CONTROL_BUTTON, "key:t"},
    {"u", RL_CONTROL_BUTTON, "key:u"},
    {"i", RL_CONTROL_BUTTON, "key:i"},
    {"o", RL_CONTROL_BUTTON, "key:o"},
    {"q", RL_CONTROL_BUTTON, "key:q"},
    {"s", RL_CONTROL_BUTTON, "key:s"},
    {"d", RL_CONTROL_BUTTON, "key:d"},
    {"f", RL_CONTROL_BUTTON, "key:f"},
    {"g", RL_CONTROL_BUTTON, "key:g"},
    {"h", RL_CONTROL_BUTTON, "key:h"},
    {"j", RL_CONTROL_BUTTON, "key:j"},
    {"k", RL_CONTROL_BUTTON, "key:k"},
    {"a", RL_CONTROL_BUTTON, "key:a"},
    {"z", RL_CONTROL_BUTTON, "key:z"},
    {"x", RL_CONTROL_BUTTON, "key:x"},
    {"c", RL_CONTROL_BUTTON, "key:c"},
    {"v", RL_CONTROL_BUTTON, "key:v"},
    {"b", RL_CONTROL_BUTTON, "key:b"},
    {"m", RL_CONTROL_BUTTON, "key:m"},
    {"period", RL_CONTROL_BUTTON, "key:period"},
    {"minus", RL_CONTROL_BUTTON, "key:minus"},
    {"times", RL_CONTROL_BUTTON, "key:kp_multiply"},
    {"divide", RL_CONTROL_BUTTON, "key:kp_divide"},
    {"equals", RL_CONTROL_BUTTON, "key:equals"},
    {"yes", RL_CONTROL_BUTTON, "key:y"},
    {"no", RL_CONTROL_BUTTON, "key:n"},
    {"clear", RL_CONTROL_BUTTON, "key:backspace"},
    {"enter", RL_CONTROL_BUTTON, "key:enter"},
};

static const rl_control_decl g_left[] = {
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up"},
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left"},
    {"fire", RL_CONTROL_BUTTON, "gamepad:south,key:right_ctrl"},
};

static const rl_control_decl g_right[] = {
    {"up", RL_CONTROL_BUTTON, NULL},
    {"right", RL_CONTROL_BUTTON, NULL},
    {"down", RL_CONTROL_BUTTON, NULL},
    {"left", RL_CONTROL_BUTTON, NULL},
    {"fire", RL_CONTROL_BUTTON, NULL},
};

const rl_port_decl odyssey2_ports[] = {
    {"keyboard", "Odyssey 2 keyboard", 48, g_keys},
    {"p1", "Odyssey 2 joystick", 5, g_left},
    {"p2", "Odyssey 2 joystick", 5, g_right},
};
const uint32_t odyssey2_ports_count = 3;

static uint8_t read_bits(const char *port, const rl_control_decl *controls, uint32_t first, uint32_t count)
{
    uint8_t bits = 0;
    for (uint32_t i = 0; i < count; i++)
        if (rl_ports_read(rl_ports_find(port, controls[first + i].id)) >= 0.5f)
            bits = (uint8_t)(bits | 1u << i);
    return bits;
}

void odyssey2_poll_ports(odyssey2 *m, uint64_t now)
{
    uint8_t keys[8] = {0};
    for (uint32_t r = 0; r < 6; r++)
        keys[r] = read_bits("keyboard", g_keys, 8u * r, 8);
    uint8_t left = read_bits("p1", g_left, 0, 5);
    uint8_t right = read_bits("p2", g_right, 0, 5);
    odyssey2_set_input(m, now, keys, left, right);
}
