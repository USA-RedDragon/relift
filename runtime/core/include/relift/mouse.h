/**
 * @file mouse.h
 * @brief The mouse as a camera or stick: raw motion from a host window, a
 * decaying "look" deflection that bindings read as `mouse:look_x` and
 * `mouse:look_y`, and the frame's motion for a program that turns a camera
 * by itself. Knows no guest.
 *
 * The setting `input.mouse.mode` picks what the mouse does: `off` (nothing,
 * the default), `stick` (the look deflection feeds bindings) or `delta` (a
 * program that calls rl_mouse_take at least every 150 ms gets the motion; motion
 * it gives back, and all motion while it does not call, feeds the look).
 * Sensitivity and inversion apply to both.
 *
 * Apart from the mode, a program can point at the game's picture with the free
 * mouse (rl_mouse_pointer: a game's own menus): while it does, the window lets
 * the mouse go and reports where it is over the picture, its clicks and its
 * wheel.
 */
#ifndef RELIFT_MOUSE_H
#define RELIFT_MOUSE_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <relift/input.h>
#include <stdint.h>

/** @brief The choices of `input.mouse.mode`, as rl_mouse_mode returns them. */
enum rl_mouse_mode_choice {
    RL_MOUSE_MODE_OFF,
    RL_MOUSE_MODE_STICK,
    RL_MOUSE_MODE_DELTA
};

/** @brief Declares the `input.mouse.*` settings. Safe to call again. */
RL_RUNTIME_API void rl_mouse_declare(void);
/** @brief The current mode, an enum rl_mouse_mode_choice. */
RL_RUNTIME_API int rl_mouse_mode(void);
/** @brief The sensitivity setting, 0.1 to 5. */
RL_RUNTIME_API double rl_mouse_sensitivity(void);

/**
 * @brief A host window reports motion of the captured mouse in counts
 * (right and down positive). Ignored while the mode is off. Thread safe.
 */
RL_RUNTIME_API void rl_mouse_motion(int32_t dx, int32_t dy);
/** @brief A host window reports that it holds the mouse (hidden, relative) or let it go. Letting go clears the look. */
RL_RUNTIME_API void rl_mouse_set_captured(bool captured);
/** @brief True while a host window holds the mouse. */
RL_RUNTIME_API bool rl_mouse_captured(void);
/**
 * @brief True when a click in the window should capture the mouse: the mode
 * is not off, `input.mouse.capture` is on, and either a binding reads the
 * look or a program took the motion in the last second.
 */
RL_RUNTIME_API bool rl_mouse_wanted(void);
/** @brief Whether an existing capture may be kept (a native mouse or a generic mouse mode). */
RL_RUNTIME_API bool rl_mouse_capture_allowed(void);

/** @brief Metadata frozen with the native pointer in the input snapshot. */
typedef struct rl_mouse_hid_state {
    bool captured;
    uint64_t generation;
} rl_mouse_hid_state;

/** @brief Stage an optional external source without holding locks across user code. */
typedef struct rl_input_hid_source {
    bool present;
    uint64_t generation;
    rl_input_snapshot input;
} rl_input_hid_source;
RL_RUNTIME_API void rl_input_hid_prepare(rl_input_hid_source *source);
/** @brief Freeze input and native mouse together. Activation peeks without consuming motion. */
RL_RUNTIME_API bool rl_input_hid_snapshot(const rl_input_hid_source *source, bool consume, rl_input_snapshot *input,
                                          rl_mouse_hid_state *mouse);
/** @brief Validate a dequeued sample without reading live capture, motion or buttons. */
RL_RUNTIME_API bool rl_mouse_hid_current(uint64_t generation);

/** @brief Whether a native mouse has requested HID samples, with its input generation if non-NULL. */
RL_RUNTIME_API bool rl_mouse_hid_requested(uint64_t *generation);
/** @brief Request native mouse samples and capture independently of the generic mouse mode. */
RL_RUNTIME_API void rl_mouse_hid_request(bool active);
/** @brief Accumulate guest-filtered relative events, rejecting an obsolete generation if provided. */
RL_RUNTIME_API void rl_mouse_hid_publish(const rl_input_pointer *pointer, const uint64_t *generation);
/** @brief Invalidate pending native mouse input when its source changes. */
RL_RUNTIME_API void rl_mouse_hid_clear(void);
/** @brief Overlay native counts on published input. Leave explicit sources and generic bindings intact. */
RL_RUNTIME_API rl_mouse_hid_state rl_mouse_hid_snapshot(rl_input_pointer *pointer, bool from_source, bool consume);

/**
 * @brief The look deflection at time now_ns: x right and y up, each -1 to 1,
 * both 0 while the mouse is not captured or the mode is off. The
 * deflection grows with motion and decays on a fixed 10 ms tick whatever
 * the rate of the mouse, the frames or the readers, so a turn settles
 * smoothly when the mouse stops.
 */
RL_RUNTIME_API void rl_mouse_look(int64_t now_ns, float *x, float *y);

/**
 * @brief Takes the motion since the last take, in counts (right and down
 * positive), unscaled, and marks a program as wanting it. False with zeroes
 * unless the mouse is captured and the mode is `delta`.
 */
RL_RUNTIME_API bool rl_mouse_take(int32_t *dx, int32_t *dy);
/**
 * @brief Takes the motion as rl_mouse_take does, scaled by the sensitivity
 * and with the inversion settings applied, as x right and y up (a stick's
 * directions). A count at sensitivity 1 is 1.0.
 */
RL_RUNTIME_API bool rl_mouse_take_scaled(float *x, float *y);

/**
 * @brief Hands motion taken with rl_mouse_take_scaled that the program did not
 * use (x right, y up, as taken) to the look deflection, so that in `delta`
 * mode the mouse is the stick while the program leaves a camera alone (a menu,
 * for example). Ignored while the mouse is not held or the mode is off.
 */
RL_RUNTIME_API void rl_mouse_give_back(float x, float y);

/**
 * @brief A host window reports where the free pointer (not held by the window) is over the game's picture, the
 * picture as the window shows it, letterbox bars excluded: over false when it is outside the picture or the window;
 * else x and y from 0 to 1 across the picture, (0, 0) its top left corner. buttons is the bit mask of enum
 * rl_input_pointer_button held now; width and height the picture's size in its own pixels (0 when nothing was shown
 * yet). Any thread.
 */
RL_RUNTIME_API void rl_mouse_point(bool over, float x, float y, uint32_t buttons, uint32_t width, uint32_t height);

/**
 * @brief The input script's pointer (its `mouse.` steps): from the first call on, the pointer is over the picture at
 * (x, y) (0 to 1, as rl_mouse_point) with these buttons held, whatever the host window reports. pressed adds button
 * presses (bits of enum rl_input_pointer_button) and wheel adds notches, kept as rl_mouse_press and rl_mouse_wheel
 * keep them. The picture's size stays the window's, or 1920 by 1080 with no window (a headless run). Any thread.
 */
RL_RUNTIME_API void rl_mouse_script_point(float x, float y, uint32_t buttons, uint32_t pressed, float wheel);
/**
 * @brief A host window reports that pointer button button (an enum rl_input_pointer_button) went down while the
 * window did not hold the mouse. Kept for rl_mouse_pointer only while a program points (rl_mouse_pointing), so a
 * click that comes before any program points is no press later. Any thread.
 */
RL_RUNTIME_API void rl_mouse_press(uint32_t button);
/**
 * @brief A host window reports a turn of the wheel in notches, away from the player positive; fractions (a touchpad,
 * a free-spinning wheel) add up to whole notches. Kept only while a program reads the wheel (rl_mouse_pointer or
 * rl_mouse_wheel_take within the last 150 ms). Any thread.
 */
RL_RUNTIME_API void rl_mouse_wheel(float notches);
/**
 * @brief True while a program points (called rl_mouse_pointer in the last 150 ms): the host window lets the mouse go
 * and shows the cursor, and a click does not capture it (rl_mouse_wanted is false).
 */
RL_RUNTIME_API bool rl_mouse_pointing(void);
/**
 * @brief The pointer over the game's picture for a program that points at it (a game's own menus): x and y from 0
 * to 1 across the picture as shown ((0, 0) its top left corner), the buttons held (bits of enum
 * rl_input_pointer_button), the buttons pressed since the last call and the wheel's whole notches since the last call
 * (away from the player positive). Each call says the program points, which frees the mouse (rl_mouse_pointing).
 * False with zeroes, presses and notches dropped, while the pointer is outside the picture, the window holds the
 * mouse, or the runtime's own pause sheet or text entry is open.
 */
RL_RUNTIME_API bool rl_mouse_pointer(float *x, float *y, uint32_t *buttons, uint32_t *pressed, int32_t *wheel);
/**
 * @brief The wheel's whole notches since the last take (by this or rl_mouse_pointer), away from the player positive,
 * without pointing: the mouse stays as it is (held by the window for a camera, say). 0 while the runtime's own pause
 * sheet or text entry is open.
 */
RL_RUNTIME_API int32_t rl_mouse_wheel_take(void);
/** @brief The game's picture's size in its own pixels as the host last reported it; false with zeroes before one was shown. */
RL_RUNTIME_API bool rl_mouse_picture_size(uint32_t *width, uint32_t *height);

/** @brief Multiplies the sensitivity by 1.25 (dir > 0) or 0.8 (dir < 0), within its range, and saves it as the setting. */
RL_RUNTIME_API void rl_mouse_sensitivity_step(int dir);

/** @brief Forgets the motion, the look and the capture (tests). */
RL_RUNTIME_API void rl_mouse_reset(void);

#endif
