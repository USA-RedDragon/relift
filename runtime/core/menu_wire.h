/**
 * @file menu_wire.h
 * @brief The menu for a host that is a web page: the page sends input as fixed-size events and takes the menu's
 * pixels back as a message, so the menu (menu.h) is the one the native hosts draw, with no second copy of its
 * logic. Events are 16 bytes: four little-endian i32 (kind, a, b, c). The overlay is premultiplied RGBA8 over the
 * whole window.
 */
#ifndef RELIFT_MENU_WIRE_H
#define RELIFT_MENU_WIRE_H

#include <stddef.h>
#include <stdint.h>

/** @brief Event kinds (the first i32). */
enum rl_wire_kind {
    /** @brief The window: a, b its size in pixels, c its scale times 1000 (0: from the size). */
    RL_WIRE_VIEW = 1,
    /** @brief A menu navigation: a enum rl_menu_nav, b 1 down, 0 up (repeats while held). */
    RL_WIRE_NAV = 2,
    /** @brief A pointer or finger: a phase (0 down, 1 move, 2 up, 3 cancel), b and c window pixels. */
    RL_WIRE_POINTER = 3,
    /** @brief The wheel: a is dy times 100 (down positive). */
    RL_WIRE_WHEEL = 4,
    /** @brief A menu key index in a, b 1 down or 0 up, c key flags and optional physical HID usage in bits 8..15. */
    RL_WIRE_KEY = 5,
    /** @brief The first standard-layout gamepad: a W3C button index 0..16, b 1 down, 0 up. */
    RL_WIRE_PAD = 6,
    /** @brief Left stick x and y in a and b, right stick y in c, -32767..32767 (down positive). */
    RL_WIRE_AXES = 7,
    /** @brief A finger: a is id * 4 + phase (0 down, 1 move, 2 up, 3 cancel), b and c window pixels. */
    RL_WIRE_TOUCH = 8,
    /** @brief The devices: a 1 when the page has a touch screen, b the number of gamepads connected. */
    RL_WIRE_DEVICE = 9,
    RL_WIRE_RAW_PAD = 10,
    /** @brief A physical USB keyboard usage in a, b 1 down or 0 up, c key flags. */
    RL_WIRE_HID_KEY = 11,
    /** @brief Mouse buttons in a, relative x/y in b/c (positive right/down). */
    RL_WIRE_MOUSE = 12,
    RL_WIRE_SECONDARY_PAD = 13,
    /** @brief Browser color scheme: a is 0 for light or 1 for dark. */
    RL_WIRE_THEME = 17,
    /** @brief Page settings button: a is 0 to open settings or 1 to return to the game. */
    RL_WIRE_SETTINGS = 18
};

/** @brief Key flags in c: menu Shift in bit 0, snapshot lock bits in 4..6. */
enum rl_wire_key_flags {
    RL_WIRE_KEY_SHIFT = 1u,
    RL_WIRE_KEY_LOCK_MASK = 0x70u,
    RL_WIRE_KEY_PHYSICAL_SHIFT = 8u,
};

/** @brief The keys of RL_WIRE_KEY (an index of this list, not a DOM code, so the page owns one small table). */
enum rl_wire_key {
    RL_WIRE_KEY_NONE = 0,
    RL_WIRE_KEY_F1,
    RL_WIRE_KEY_ESCAPE,
    RL_WIRE_KEY_INSERT,
    RL_WIRE_KEY_ENTER,
    RL_WIRE_KEY_BACKSPACE,
    RL_WIRE_KEY_UP,
    RL_WIRE_KEY_DOWN,
    RL_WIRE_KEY_LEFT,
    RL_WIRE_KEY_RIGHT,
    RL_WIRE_KEY_Q,
    RL_WIRE_KEY_E,
    RL_WIRE_KEY_SPACE,
    RL_WIRE_KEY_TAB,
    RL_WIRE_KEY_PAGEUP,
    RL_WIRE_KEY_PAGEDOWN,
    RL_WIRE_KEY_F12,
    RL_WIRE_KEY_COUNT
};

/** @brief Handles one event (16 bytes) with a monotonic nanosecond clock. */
void rl_menu_wire_event(const uint8_t event[16], uint64_t now_ns);
/** @brief Checks configured shortcut holds and direction repeat. Call every frame, even when the menu is closed. */
void rl_menu_wire_tick(uint64_t now_ns);
/**
 * @brief The next overlay message payload into out (cap bytes), 0 when nothing changed since the last: six u16
 * (window width, height, then x, y, w, h of the changed rectangle) and w*h*4 bytes of it. A menu that just closed
 * gives twelve bytes of zeros once. Returns the size, 0 for none or when cap is too small.
 */
size_t rl_menu_wire_overlay(uint8_t *out, size_t cap);

#endif
