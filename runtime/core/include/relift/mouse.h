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
 */
#ifndef RELIFT_MOUSE_H
#define RELIFT_MOUSE_H

#include <relift/abi_core.h>

#include <stdbool.h>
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

/** @brief Multiplies the sensitivity by 1.25 (dir > 0) or 0.8 (dir < 0), within its range, and saves it as the setting. */
RL_RUNTIME_API void rl_mouse_sensitivity_step(int dir);

/** @brief Forgets the motion, the look and the capture (tests). */
RL_RUNTIME_API void rl_mouse_reset(void);

#endif
