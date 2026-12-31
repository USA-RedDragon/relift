/**
 * @file input_names.h
 * @brief The names a binding spec uses for host inputs, as one X-macro table
 * that the runtime and the tool both read. X(kind, name, value): GAMEPAD is a
 * bit number of enum rl_input_button, AXIS an index into the four stick
 * axes (left x, left y, right x, right y), KEY a USB HID keyboard usage and
 * MOUSE a bit number of enum rl_input_pointer_button, MOUSELOOK the index of a look axis of rl_input_pointer (x, y) and TOUCH an index into
 * rl_input_snapshot.touch_pad, the controls of the on-screen controller.
 */
#ifndef RELIFT_INPUT_NAMES_H
#define RELIFT_INPUT_NAMES_H

/** @brief Maximum comma-separated alternatives in one port or menu binding. */
#define RL_INPUT_BINDING_LIMIT 8

#define RL_INPUT_NAMES(X) \
    X(GAMEPAD, "south", 0) \
    X(GAMEPAD, "east", 1) \
    X(GAMEPAD, "west", 2) \
    X(GAMEPAD, "north", 3) \
    X(GAMEPAD, "left_stick", 4) \
    X(GAMEPAD, "right_stick", 5) \
    X(GAMEPAD, "left_shoulder", 6) \
    X(GAMEPAD, "right_shoulder", 7) \
    X(GAMEPAD, "left_trigger", 8) \
    X(GAMEPAD, "right_trigger", 9) \
    X(GAMEPAD, "start", 10) \
    X(GAMEPAD, "back", 11) \
    X(GAMEPAD, "dpad_up", 12) \
    X(GAMEPAD, "dpad_right", 13) \
    X(GAMEPAD, "dpad_down", 14) \
    X(GAMEPAD, "dpad_left", 15) \
    X(GAMEPAD, "guide", 16) \
    X(GAMEPAD, "misc", 17) \
    X(GAMEPAD, "touchpad", 18) \
    X(GAMEPAD, "right_paddle1", 19) \
    X(GAMEPAD, "left_paddle1", 20) \
    X(GAMEPAD, "right_paddle2", 21) \
    X(GAMEPAD, "left_paddle2", 22) \
    X(AXIS, "left_x", 0) \
    X(AXIS, "left_y", 1) \
    X(AXIS, "right_x", 2) \
    X(AXIS, "right_y", 3) \
    X(KEY, "a", 4) \
    X(KEY, "b", 5) \
    X(KEY, "c", 6) \
    X(KEY, "d", 7) \
    X(KEY, "e", 8) \
    X(KEY, "f", 9) \
    X(KEY, "g", 10) \
    X(KEY, "h", 11) \
    X(KEY, "i", 12) \
    X(KEY, "j", 13) \
    X(KEY, "k", 14) \
    X(KEY, "l", 15) \
    X(KEY, "m", 16) \
    X(KEY, "n", 17) \
    X(KEY, "o", 18) \
    X(KEY, "p", 19) \
    X(KEY, "q", 20) \
    X(KEY, "r", 21) \
    X(KEY, "s", 22) \
    X(KEY, "t", 23) \
    X(KEY, "u", 24) \
    X(KEY, "v", 25) \
    X(KEY, "w", 26) \
    X(KEY, "x", 27) \
    X(KEY, "y", 28) \
    X(KEY, "z", 29) \
    X(KEY, "1", 30) \
    X(KEY, "2", 31) \
    X(KEY, "3", 32) \
    X(KEY, "4", 33) \
    X(KEY, "5", 34) \
    X(KEY, "6", 35) \
    X(KEY, "7", 36) \
    X(KEY, "8", 37) \
    X(KEY, "9", 38) \
    X(KEY, "0", 39) \
    X(KEY, "enter", 40) \
    X(KEY, "escape", 41) \
    X(KEY, "backspace", 42) \
    X(KEY, "tab", 43) \
    X(KEY, "space", 44) \
    X(KEY, "minus", 45) \
    X(KEY, "equals", 46) \
    X(KEY, "left_bracket", 47) \
    X(KEY, "right_bracket", 48) \
    X(KEY, "backslash", 49) \
    X(KEY, "semicolon", 51) \
    X(KEY, "apostrophe", 52) \
    X(KEY, "grave", 53) \
    X(KEY, "comma", 54) \
    X(KEY, "period", 55) \
    X(KEY, "slash", 56) \
    X(KEY, "caps_lock", 57) \
    X(KEY, "f1", 58) \
    X(KEY, "f2", 59) \
    X(KEY, "f3", 60) \
    X(KEY, "f4", 61) \
    X(KEY, "f5", 62) \
    X(KEY, "f6", 63) \
    X(KEY, "f7", 64) \
    X(KEY, "f8", 65) \
    X(KEY, "f9", 66) \
    X(KEY, "f10", 67) \
    X(KEY, "f11", 68) \
    X(KEY, "f12", 69) \
    X(KEY, "pause", 72) \
    X(KEY, "insert", 73) \
    X(KEY, "home", 74) \
    X(KEY, "delete", 76) \
    X(KEY, "end", 77) \
    X(KEY, "right", 79) \
    X(KEY, "left", 80) \
    X(KEY, "down", 81) \
    X(KEY, "up", 82) \
    X(KEY, "kp_divide", 84) \
    X(KEY, "kp_multiply", 85) \
    X(KEY, "kp_minus", 86) \
    X(KEY, "kp_plus", 87) \
    X(KEY, "kp_enter", 88) \
    X(KEY, "kp_1", 89) \
    X(KEY, "kp_2", 90) \
    X(KEY, "kp_3", 91) \
    X(KEY, "kp_4", 92) \
    X(KEY, "kp_5", 93) \
    X(KEY, "kp_6", 94) \
    X(KEY, "kp_7", 95) \
    X(KEY, "kp_8", 96) \
    X(KEY, "kp_9", 97) \
    X(KEY, "kp_0", 98) \
    X(KEY, "kp_period", 99) \
    X(KEY, "left_ctrl", 224) \
    X(KEY, "left_shift", 225) \
    X(KEY, "left_alt", 226) \
    X(KEY, "left_meta", 227) \
    X(KEY, "right_ctrl", 228) \
    X(KEY, "right_shift", 229) \
    X(KEY, "right_alt", 230) \
    X(KEY, "right_meta", 231) \
    X(MOUSE, "left", 0) \
    X(MOUSE, "right", 1) \
    X(MOUSE, "middle", 2) \
    X(MOUSE, "back", 3) \
    X(MOUSE, "forward", 4) \
    X(MOUSELOOK, "look_x", 0) \
    X(MOUSELOOK, "look_y", 1) \
    X(TOUCH, "a", 0) \
    X(TOUCH, "b", 1) \
    X(TOUCH, "x", 2) \
    X(TOUCH, "y", 3) \
    X(TOUCH, "l", 4) \
    X(TOUCH, "r", 5) \
    X(TOUCH, "zl", 6) \
    X(TOUCH, "zr", 7) \
    X(TOUCH, "start", 8) \
    X(TOUCH, "select", 9) \
    X(TOUCH, "plus", 10) \
    X(TOUCH, "minus", 11) \
    X(TOUCH, "up", 12) \
    X(TOUCH, "down", 13) \
    X(TOUCH, "left", 14) \
    X(TOUCH, "right", 15) \
    X(TOUCH, "dpad_up", 16) \
    X(TOUCH, "dpad_right", 17) \
    X(TOUCH, "dpad_down", 18) \
    X(TOUCH, "dpad_left", 19) \
    X(TOUCH, "lstick", 20) \
    X(TOUCH, "rstick", 21) \
    X(TOUCH, "lstick_x", 22) \
    X(TOUCH, "lstick_y", 23) \
    X(TOUCH, "rstick_x", 24) \
    X(TOUCH, "rstick_y", 25) \
    X(TOUCH, "swap", 26) \
    X(TOUCH, "layout", 27) \
    X(TOUCH, "c", 28) \
    X(TOUCH, "z", 29) \
    X(TOUCH, "c_right", 30)

#endif
