/**
 * @file input.h
 * @brief Host input in the core's own terms: a snapshot of gamepads, touch
 * points, keys and a pointer that a player (or a test) publishes and a
 * guest layer samples. It knows no guest controller layout; a guest layer
 * maps these generic buttons to its own.
 */
#ifndef RELIFT_INPUT_H
#define RELIFT_INPUT_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Most gamepads in a snapshot. */
#define RL_INPUT_PADS 8
/** @brief Most simultaneous touch points. */
#define RL_INPUT_TOUCHES 16
/** @brief Entries of rl_input_snapshot.touch_pad (the TOUCH names of input_names.h). */
#define RL_INPUT_TOUCH_PAD 32

/** @brief Generic gamepad buttons, bit numbers in rl_input_pad.buttons. */
enum rl_input_button {
    RL_BTN_SOUTH = 0,
    RL_BTN_EAST = 1,
    RL_BTN_WEST = 2,
    RL_BTN_NORTH = 3,
    RL_BTN_LEFT_STICK = 4,
    RL_BTN_RIGHT_STICK = 5,
    RL_BTN_LEFT_SHOULDER = 6,
    RL_BTN_RIGHT_SHOULDER = 7,
    RL_BTN_LEFT_TRIGGER = 8,
    RL_BTN_RIGHT_TRIGGER = 9,
    RL_BTN_START = 10,
    RL_BTN_BACK = 11,
    RL_BTN_DPAD_UP = 12,
    RL_BTN_DPAD_RIGHT = 13,
    RL_BTN_DPAD_DOWN = 14,
    RL_BTN_DPAD_LEFT = 15,
    RL_BTN_GUIDE = 16,
    RL_BTN_MISC = 17,
    /** @brief A DualShock 4's or DualSense's touchpad click. */
    RL_BTN_TOUCHPAD = 18,
    /** @brief The back paddles (Xbox Elite, Steam Deck, DualSense Edge), upper then lower. */
    RL_BTN_RIGHT_PADDLE1 = 19,
    RL_BTN_LEFT_PADDLE1 = 20,
    RL_BTN_RIGHT_PADDLE2 = 21,
    RL_BTN_LEFT_PADDLE2 = 22
};

/** @brief Pointer buttons, bit numbers in rl_input_pointer.buttons. */
enum rl_input_pointer_button {
    RL_PTR_LEFT = 0,
    RL_PTR_RIGHT = 1,
    RL_PTR_MIDDLE = 2,
    RL_PTR_BACK = 3,
    RL_PTR_FORWARD = 4
};

/**
 * @brief Which family of button faces a gamepad has, so a program can show
 * the prompts that match what the player holds. Values of rl_input_pad.family
 * and of rl_input_family.
 */
enum rl_input_family {
    /** @brief No gamepad: the keyboard and mouse. */
    RL_FAMILY_KEYBOARD = 0,
    /** @brief Xbox layout (also any unrecognised standard gamepad). */
    RL_FAMILY_XBOX = 1,
    /** @brief PlayStation 3 and 4 (cross, circle, square, triangle; Share and Options). */
    RL_FAMILY_PLAYSTATION4 = 2,
    /** @brief PlayStation 5 (Create and Options). */
    RL_FAMILY_PLAYSTATION5 = 3,
    /** @brief Nintendo Switch and its Joy-Con (A east, B south). */
    RL_FAMILY_SWITCH = 4,
    /** @brief Steam Deck and Steam Controller. */
    RL_FAMILY_STEAM = 5,
    /** @brief Number of families. */
    RL_FAMILY_COUNT
};

/** @brief A physical controller touch surface, normalized from the upper left to the lower right. */
typedef struct rl_input_contact {
    float x, y;
    uint8_t id;
    bool down;
} rl_input_contact;

/** @brief State of one gamepad. Sticks run from -32767 to 32767, up and right positive. */
typedef struct rl_input_pad {
    /** @brief True while the pad is connected. */
    bool connected;
    /** @brief Bit mask of enum rl_input_button. */
    uint32_t buttons;
    /** @brief Left stick. */
    int16_t lx, ly;
    /** @brief Right stick. */
    int16_t rx, ry;
    /** @brief enum rl_input_family of the pad; 0 for a stand-in pad (no real gamepad behind it) or a host that does not know. */
    uint8_t family;
    /** @brief enum rl_pad_model of the picture that shows this pad (padart.h); 0 with a family means the model the family gets (rl_pad_model_for_family). */
    uint8_t model;
    /** @brief Trigger pressure (0 to 255); digital-only sources may leave these zero. */
    uint8_t lt, rt;
    /** @brief Motion in SDL's controller frame: m/s^2 and radians/s. */
    float accel[3], gyro[3];
    bool accel_valid, gyro_valid;
    rl_input_contact contacts[2];
} rl_input_pad;

/** @brief One touch point: x and y run from 0 to 65535 across the view. */
typedef struct rl_input_touch {
    /** @brief Finger id, stable while the finger is down. */
    uint32_t id;
    /** @brief Position. */
    uint16_t x, y;
} rl_input_touch;

/** @brief The pointer. */
typedef struct rl_input_pointer {
    /** @brief Position in view pixels. */
    int32_t x, y;
    /** @brief Movement since the previous snapshot. */
    int32_t dx, dy;
    /** @brief Wheel movement since the previous snapshot. */
    int32_t wheel;
    /** @brief Bit mask of enum rl_input_pointer_button. */
    uint32_t buttons;
    /** @brief The look deflection (mouse.h), -1 to 1, right and up positive; what `mouse:look_x` and `mouse:look_y` read. */
    float look_x, look_y;
    /** @brief Wheel movement along the X axis since the previous snapshot. */
    int32_t wheel_x;
} rl_input_pointer;

/* The first 32 bytes retain the original pointer layout. */
_Static_assert(offsetof(rl_input_pointer, x) == 0 && offsetof(rl_input_pointer, y) == 4 &&
                   offsetof(rl_input_pointer, dx) == 8 && offsetof(rl_input_pointer, dy) == 12 &&
                   offsetof(rl_input_pointer, wheel) == 16,
               "rl_input_pointer position, motion and vertical wheel offsets");
_Static_assert(offsetof(rl_input_pointer, buttons) == 20, "rl_input_pointer buttons offset");
_Static_assert(offsetof(rl_input_pointer, look_x) == 24 && offsetof(rl_input_pointer, look_y) == 28,
               "rl_input_pointer look offsets");
_Static_assert(offsetof(rl_input_pointer, wheel_x) == 32 && sizeof(rl_input_pointer) == 36,
               "rl_input_pointer second wheel axis extension");

/** @brief Everything the host reports at one moment. */
typedef struct rl_input_snapshot {
    /** @brief Gamepads. */
    rl_input_pad pads[RL_INPUT_PADS];
    /** @brief Touch points down. */
    rl_input_touch touches[RL_INPUT_TOUCHES];
    /** @brief Number of valid entries in touches. */
    uint32_t touch_count;
    /** @brief Pointer. */
    rl_input_pointer pointer;
    /** @brief Keys down, one bit per USB HID usage code of the keyboard page (0 to 255). */
    uint64_t keys[4];
    /** @brief Modifier bits: 1 control, 2 shift, 4 alt, 8 meta, 16 caps lock, 32 num lock, 64 scroll lock. */
    uint32_t modifiers;
    /** @brief The on-screen controller's controls: buttons 0 or 1, stick axes -1 to 1 (up and right positive). */
    float touch_pad[RL_INPUT_TOUCH_PAD];
} rl_input_snapshot;

/** @brief Fills a snapshot; called from whichever thread samples input. */
typedef void rl_input_source_fn(void *user, rl_input_snapshot *out);

/** @brief Sets the function that provides snapshots (NULL to use published snapshots). */
RL_RUNTIME_API void rl_input_set_source(rl_input_source_fn *fn, void *user);
/** @brief Observe each published game sample in order. The observer must not publish or replace itself. */
typedef void rl_input_observer_fn(const rl_input_snapshot *sample);
/** @brief Install the active guest's observer, or NULL to detach and wait for pending callbacks. */
RL_RUNTIME_API void rl_input_set_observer(rl_input_observer_fn *fn);
/** @brief Publishes the latest snapshot, used when no source function is set. Thread safe. */
RL_RUNTIME_API void rl_input_publish(const rl_input_snapshot *s);
/** @brief Publish a host snapshot; only feed its pointer to native HID if the generation still matches. */
RL_RUNTIME_API void rl_input_publish_mouse(const rl_input_snapshot *s, uint64_t generation);
/**
 * @brief Samples input: from the source function, else the last published
 * snapshot, else a snapshot with pad 0 connected and nothing pressed. The
 * on-screen controller's controls come from the touch pad (touchpad.h).
 */
RL_RUNTIME_API void rl_input_sample(rl_input_snapshot *out);

/** @brief The names of the families, in enum rl_input_family order: "keyboard", "xbox", "playstation4", ... */
RL_RUNTIME_API const char *rl_input_family_name(unsigned family);
/**
 * @brief The family of button faces to show now: the setting
 * `input.prompts` when it names one, else the family of the device that
 * sent the last real input (rl_input_used). Before any input it is the
 * family of the first connected gamepad that has one, else the keyboard's,
 * taken at the first ask and kept: a gamepad that connects later changes it
 * only once it sends input. A host reports an unrecognised standard gamepad as Xbox.
 */
RL_RUNTIME_API unsigned rl_input_family(void);

/** @brief Kinds of real device input that rl_input_used weighs. */
enum rl_input_use {
    /** @brief A key went down. */
    RL_INPUT_USE_KEY,
    /** @brief A mouse button went down or the wheel turned. */
    RL_INPUT_USE_MOUSE_BUTTON,
    /** @brief The mouse moved: never switches the family. */
    RL_INPUT_USE_MOUSE_MOTION,
    /** @brief A gamepad button went down. */
    RL_INPUT_USE_PAD_BUTTON,
    /** @brief A gamepad stick or trigger axis moved, to value (-32768 to 32767). */
    RL_INPUT_USE_PAD_AXIS,
    /** @brief A touch: never switches the family. */
    RL_INPUT_USE_TOUCH
};

/** @brief An axis inside this distance of rest (about 24% of its travel) is not input for rl_input_used. */
#define RL_INPUT_USE_DEADZONE 8000

/**
 * @brief The family a real device's input switches the prompts to, or
 * RL_FAMILY_COUNT when it switches nothing: a key or a mouse button the
 * keyboard's; a gamepad button, or an axis past RL_INPUT_USE_DEADZONE, the
 * pad's family (Xbox when it has none); mouse motion and touches nothing.
 */
RL_RUNTIME_API unsigned rl_input_use_family(enum rl_input_use use, unsigned family, int32_t value);
/**
 * @brief A host tells that a real device sent input (family: a gamepad's
 * family, value: an axis value), so rl_input_family follows the device last
 * used by the rule of rl_input_use_family. Thread safe.
 */
RL_RUNTIME_API void rl_input_used(enum rl_input_use use, unsigned family, int32_t value);
/** @brief Forgets the device last used, as at start (for tests). */
RL_RUNTIME_API void rl_input_use_reset(void);
/**
 * @brief A number that grows each time rl_input_family changes its answer
 * (counted when it is asked), so a program redraws its prompts only then.
 */
RL_RUNTIME_API uint32_t rl_input_family_serial(void);
/** @brief Declares the `input.*` settings (prompts, each stick's dead zone, the measure button, background pads). Safe to call again. */
RL_RUNTIME_API void rl_input_declare(void);
/**
 * @brief Applies `input.left_stick_dead_zone` and `input.right_stick_dead_zone` to every pad's sticks in s: each stick
 * read as a pair, both 0 while it is within that percent of center, as reported outside it. rl_input_sample does it to
 * every snapshot.
 */
RL_RUNTIME_API void rl_input_dead_zone(rl_input_snapshot *s);

/** @brief How long the measure step lets the player move the sticks before it reads where they rest. */
#define RL_INPUT_MEASURE_MOVE_NS 3000000000ull
/** @brief The whole measure step: moving, then hands off while each stick's resting point is read. */
#define RL_INPUT_MEASURE_NS 5000000000ull
/**
 * @brief Starts measuring the dead zones (the `input.measure_dead_zones` button): for RL_INPUT_MEASURE_MOVE_NS the
 * player moves both sticks around, then lets go; until RL_INPUT_MEASURE_NS each stick's farthest resting point is read,
 * and each dead zone is set just past it. Any thread.
 */
RL_RUNTIME_API void rl_input_measure_begin(uint64_t now_ns);
/**
 * @brief A host's raw snapshot, before dead zones and before a menu quiets it, while measuring (rl_input_measure_begin);
 * nothing otherwise. True when the instruction or result changed and needs drawing. Any thread.
 */
RL_RUNTIME_API bool rl_input_measure_sample(const rl_input_snapshot *raw, uint64_t now_ns);
/** @brief Whether a measure step is running. */
RL_RUNTIME_API bool rl_input_measuring(void);
/** @brief The measure step's state in words for the settings screen ("Let go of both sticks", the result). */
RL_RUNTIME_API void rl_input_measure_status(char *buf, size_t n);
/** @brief Starts a measure step whenever the `input.measure_dead_zones` button is pressed. Safe to call again. */
RL_RUNTIME_API void rl_input_measure_watch(void);

/** @brief Kinds of host input event counted by rl_input_host_event. */
enum rl_input_host_kind {
    RL_INPUT_HOST_KEY,
    RL_INPUT_HOST_MOUSE,
    RL_INPUT_HOST_PAD,
    RL_INPUT_HOST_TOUCH,
    RL_INPUT_HOST_KINDS
};

/**
 * @brief Counts one input event from a real host device (a key, the mouse,
 * a gamepad button or stick, a touch), so a log shows whether a run had
 * manual input; the first one of a run logs an info line. Thread safe.
 */
RL_RUNTIME_API void rl_input_host_event(enum rl_input_host_kind kind);
/** @brief Host input events of kind counted so far (RL_INPUT_HOST_KINDS for all of them). */
RL_RUNTIME_API uint64_t rl_input_host_events(enum rl_input_host_kind kind);

#endif
