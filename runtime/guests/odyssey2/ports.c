/**
 * @file ports.c
 * @brief The Odyssey 2's native input ports: the 48-key membrane keyboard in
 * its scan order (row r, bit k is key 8r+k) and the two joysticks (four
 * directions and the button), read through relift's input layer.
 */
#include "odyssey2.h"

static const rl_control_decl g_keys[] = {
    {"0", RL_CONTROL_BUTTON, "key:0", "0"},
    {"1", RL_CONTROL_BUTTON, "key:1", "1"},
    {"2", RL_CONTROL_BUTTON, "key:2", "2"},
    {"3", RL_CONTROL_BUTTON, "key:3", "3"},
    {"4", RL_CONTROL_BUTTON, "key:4", "4"},
    {"5", RL_CONTROL_BUTTON, "key:5", "5"},
    {"6", RL_CONTROL_BUTTON, "key:6", "6"},
    {"7", RL_CONTROL_BUTTON, "key:7", "7"},
    {"8", RL_CONTROL_BUTTON, "key:8", "8"},
    {"9", RL_CONTROL_BUTTON, "key:9", "9"},
    {"row1_2", RL_CONTROL_BUTTON, NULL, "Row 1, column 2"},
    {"row1_3", RL_CONTROL_BUTTON, NULL, "Row 1, column 3"},
    {"space", RL_CONTROL_BUTTON, "key:space", "Space"},
    {"question", RL_CONTROL_BUTTON, "key:slash", "Question"},
    {"l", RL_CONTROL_BUTTON, "key:l", "L"},
    {"p", RL_CONTROL_BUTTON, "key:p", "P"},
    {"plus", RL_CONTROL_BUTTON, "key:kp_plus", "Plus"},
    {"w", RL_CONTROL_BUTTON, "key:w", "W"},
    {"e", RL_CONTROL_BUTTON, "key:e", "E"},
    {"r", RL_CONTROL_BUTTON, "key:r", "R"},
    {"t", RL_CONTROL_BUTTON, "key:t", "T"},
    {"u", RL_CONTROL_BUTTON, "key:u", "U"},
    {"i", RL_CONTROL_BUTTON, "key:i", "I"},
    {"o", RL_CONTROL_BUTTON, "key:o", "O"},
    {"q", RL_CONTROL_BUTTON, "key:q", "Q"},
    {"s", RL_CONTROL_BUTTON, "key:s", "S"},
    {"d", RL_CONTROL_BUTTON, "key:d", "D"},
    {"f", RL_CONTROL_BUTTON, "key:f", "F"},
    {"g", RL_CONTROL_BUTTON, "key:g", "G"},
    {"h", RL_CONTROL_BUTTON, "key:h", "H"},
    {"j", RL_CONTROL_BUTTON, "key:j", "J"},
    {"k", RL_CONTROL_BUTTON, "key:k", "K"},
    {"a", RL_CONTROL_BUTTON, "key:a", "A"},
    {"z", RL_CONTROL_BUTTON, "key:z", "Z"},
    {"x", RL_CONTROL_BUTTON, "key:x", "X"},
    {"c", RL_CONTROL_BUTTON, "key:c", "C"},
    {"v", RL_CONTROL_BUTTON, "key:v", "V"},
    {"b", RL_CONTROL_BUTTON, "key:b", "B"},
    {"m", RL_CONTROL_BUTTON, "key:m", "M"},
    {"period", RL_CONTROL_BUTTON, "key:period", "Period"},
    {"minus", RL_CONTROL_BUTTON, "key:minus", "Minus"},
    {"times", RL_CONTROL_BUTTON, "key:kp_multiply", "Times"},
    {"divide", RL_CONTROL_BUTTON, "key:kp_divide", "Divide"},
    {"equals", RL_CONTROL_BUTTON, "key:equals", "Equals"},
    {"yes", RL_CONTROL_BUTTON, "key:y", "Yes"},
    {"no", RL_CONTROL_BUTTON, "key:n", "No"},
    {"clear", RL_CONTROL_BUTTON, "key:backspace", "Clear"},
    {"enter", RL_CONTROL_BUTTON, "key:enter", "Enter"},
};

static const rl_control_decl g_left[] = {
    {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:up", "Stick up"},
    {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:right", "Stick right"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:down", "Stick down"},
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:left", "Stick left"},
    {"fire", RL_CONTROL_BUTTON, "gamepad:south,key:right_ctrl", "Fire"},
};

static const rl_control_decl g_right[] = {
    {"up", RL_CONTROL_BUTTON, NULL, "Stick up"},
    {"right", RL_CONTROL_BUTTON, NULL, "Stick right"},
    {"down", RL_CONTROL_BUTTON, NULL, "Stick down"},
    {"left", RL_CONTROL_BUTTON, NULL, "Stick left"},
    {"fire", RL_CONTROL_BUTTON, NULL, "Fire"},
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
