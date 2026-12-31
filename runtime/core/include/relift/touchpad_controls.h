/**
 * @file touchpad_controls.h
 * @brief Shared with relift-input: native id, placement role, physical touch
 * slot and short legend. Aliases keep their native input and editor keys.
 */
#ifndef RELIFT_TOUCHPAD_CONTROLS_H
#define RELIFT_TOUCHPAD_CONTROLS_H

#define RL_TOUCHPAD_CONTROLS(ROW) \
    ROW("a", A, "a", "A") \
    ROW("b", B, "b", "B") \
    ROW("x", X, "x", "X") \
    ROW("y", Y, "y", "Y") \
    ROW("c", C, "c", "C") \
    ROW("z", Z, "z", "Z") \
    ROW("1", B, "b", "1") \
    ROW("2", A, "a", "2") \
    ROW("i", A, "a", "I") \
    ROW("ii", B, "b", "II") \
    ROW("cross", B, "b", "X") \
    ROW("circle", A, "a", "O") \
    ROW("square", Y, "y", "Sq") \
    ROW("triangle", X, "x", "Tr") \
    ROW("l", L, "l", "L") \
    ROW("r", R, "r", "R") \
    ROW("zl", ZL, "zl", "ZL") \
    ROW("zr", ZR, "zr", "ZR") \
    ROW("l1", L, "l", "L1") \
    ROW("r1", R, "r", "R1") \
    ROW("l2", ZL, "zl", "L2") \
    ROW("r2", ZR, "zr", "R2") \
    ROW("start", START, "start", "Start") \
    ROW("select", SELECT, "select", "Select") \
    ROW("plus", START, "plus", "Plus") \
    ROW("minus", SELECT, "minus", "Minus") \
    ROW("run", START, "start", "Run") \
    ROW("option", START, "start", "Option") \
    ROW("options", START, "start", "Options") \
    ROW("pause", START, "start", "Pause") \
    ROW("mode", SELECT, "select", "Mode") \
    ROW("touchpad", SELECT, "select", "Pad") \
    ROW("up", UP, "up", "-") \
    ROW("right", RIGHT, "right", "-") \
    ROW("down", DOWN, "down", "-") \
    ROW("left", LEFT, "left", "-") \
    ROW("dpad_up", UP, "dpad_up", "-") \
    ROW("dpad_right", RIGHT, "dpad_right", "-") \
    ROW("dpad_down", DOWN, "dpad_down", "-") \
    ROW("dpad_left", LEFT, "dpad_left", "-") \
    ROW("swap", SWAP, "swap", "Screens") \
    ROW("layout", LAYOUT, "layout", "-") \
    ROW("lstick", LS, "lstick", "L3") \
    ROW("rstick", RS, "rstick", "R3") \
    ROW("l3", LS, "lstick", "L3") \
    ROW("r3", RS, "rstick", "R3") \
    ROW("c_up", CU, "x", "Cu") \
    ROW("c_down", CD, "y", "Cd") \
    ROW("c_left", CL, "c", "Cl") \
    ROW("c_right", CR, "c_right", "Cr") \
    ROW("lstick_x", LX, "lstick_x", "-") \
    ROW("lstick_y", LY, "lstick_y", "-") \
    ROW("rstick_x", RX, "rstick_x", "-") \
    ROW("rstick_y", RY, "rstick_y", "-") \
    ROW("left_x", LX, "lstick_x", "-") \
    ROW("left_y", LY, "lstick_y", "-") \
    ROW("right_x", RX, "rstick_x", "-") \
    ROW("right_y", RY, "rstick_y", "-") \
    ROW("circle_x", LX, "lstick_x", "-") \
    ROW("circle_y", LY, "lstick_y", "-") \
    ROW("cstick_x", RX, "rstick_x", "-") \
    ROW("cstick_y", RY, "rstick_y", "-") \
    ROW("stick_x", LX, "lstick_x", "-") \
    ROW("stick_y", LY, "lstick_y", "-")

#endif
