/**
 * @file override.h
 * @brief The header an override includes: settings reads and port input.
 *
 * A game declares its settings in relift.toml (`[settings.<key>]`). An
 * override reads them with the functions below and a string literal key.
 * `relift build` scans the override sources and fails the build when a key
 * is not declared, or is read as another type than it was declared with, so
 * a misspelled key never reaches a run.
 *
 * Values are fixed once the program has started: the launcher passes them
 * before the first guest instruction runs (apply = "start").
 */
#ifndef RELIFT_OVERRIDE_H
#define RELIFT_OVERRIDE_H

#include <relift/abi_core.h>
#include <relift/ports.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The value of a bool setting. */
RL_RUNTIME_API bool relift_setting_bool(const char *key);
/** @brief The value of an int setting. */
RL_RUNTIME_API int64_t relift_setting_int(const char *key);
/** @brief The value of a float setting. */
RL_RUNTIME_API double relift_setting_float(const char *key);
/** @brief The index into the declared choices of an enum setting. */
RL_RUNTIME_API uint32_t relift_setting_enum(const char *key);
/** @brief Whether the enum setting key is now its choice named choice: `relift_setting_is("input.mouse.mode", "stick")`. */
RL_RUNTIME_API bool relift_setting_is(const char *key, const char *choice);
/** @brief The text of a string setting; valid for the run. */
RL_RUNTIME_API const char *relift_setting_str(const char *key);
/** @brief The host inputs of a key-binding setting, as list text such as "gamepad:south,key:z". */
RL_RUNTIME_API const char *relift_setting_binding(const char *key);
/** @brief The current value of a key-binding setting: its inputs read now, 0 to 1 (button) or -1 to 1. */
RL_RUNTIME_API float relift_setting_binding_value(const char *key);
/**
 * @brief The current value of a control of a port: a button is 0 or 1, a
 * trigger 0 to 1 and an axis -1 to 1. An unknown port or control reads 0.
 * For a control read every frame, keep the result of rl_ports_find and call
 * rl_ports_read.
 */
RL_RUNTIME_API float relift_input(const char *port, const char *control);
/**
 * @brief Holds a control of a port at value for the guest, in place of its
 * inputs, until relift_input_release, or until 30 presented frames pass with
 * no other call: a hook that stops running lets go by itself. A hook that
 * swaps a game's buttons for a moment (a game mode with controls of its own)
 * calls it every frame the swap lasts.
 */
RL_RUNTIME_API void relift_input_hold(const char *port, const char *control, float value);
/** @brief Ends relift_input_hold: the control reads its inputs again. */
RL_RUNTIME_API void relift_input_release(const char *port, const char *control);
/**
 * @brief Takes the host inputs of key_binding setting key for the program:
 * they drive no port control (relift_setting_binding_value still reads them)
 * until relift_input_unclaim, or until 30 presented frames pass with no other
 * call. So one key can be a game control and, while the program wants it,
 * a control of the program's own without pressing both.
 */
RL_RUNTIME_API void relift_input_claim(const char *key);
/** @brief Ends relift_input_claim: the inputs drive their controls again. */
RL_RUNTIME_API void relift_input_unclaim(const char *key);
/**
 * @brief How far keys tilt the stick axes they drive, as a share of the whole way (a walk key: the movement keys
 * then tilt the stick part of the way); controllers, the mouse and the other controls are not changed. 1 is the
 * whole way. Holds until the next call, or until 30 presented frames pass with no other call: a hook that stops
 * running lets go by itself.
 */
RL_RUNTIME_API void relift_input_key_tilt(float share);
/**
 * @brief The mouse's motion since the last call, for a program that turns a
 * camera itself: x right and y up, scaled by `input.mouse.sensitivity` and
 * the inversion settings (a count at sensitivity 1 is 1.0). Returns false
 * with zeroes unless `input.mouse.mode` is `delta` and a window holds the
 * mouse. Calling it is what makes a click capture the mouse.
 */
RL_RUNTIME_API bool relift_mouse_delta(float *x, float *y);
/**
 * @brief Gives motion from relift_mouse_delta back to the stick: x and y as
 * returned, for a frame in which the program does not turn its camera (a
 * menu, an aiming mode), so that `mouse:look_x` and `mouse:look_y` bindings
 * still see it.
 */
RL_RUNTIME_API void relift_mouse_give_back(float x, float y);
/**
 * @brief The mouse pointing at the game's picture, for a program that drives a game's own menus with it (hover,
 * click, wheel): x and y from 0 to 1 across the picture as the window shows it, (0, 0) its top left corner, so they
 * hold whatever the window's size and letterboxing; buttons held and buttons pressed since the last call, as bit
 * masks of enum rl_input_pointer_button (bit 0 left, 1 right, 2 middle); wheel the notches turned since the last
 * call, away from the player positive. Returns false with zeroes (and drops the presses and notches) while the
 * pointer is outside the picture or the window, or the runtime's own pause sheet or text entry is open.
 *
 * Calling it says the program points this frame: while some program called it within the last 150 ms the window
 * lets the mouse go and shows the cursor, and a click does not capture it for a camera; once calls stop, a click
 * captures the mouse again as before. Call it every frame the menu wants the mouse, and not otherwise.
 */
RL_RUNTIME_API bool relift_pointer(float *x, float *y, uint32_t *buttons, uint32_t *pressed, int32_t *wheel);
/**
 * @brief The wheel's notches since the last call (by this or relift_pointer), away from the player positive, for a
 * program that wants the wheel but not the pointer (a carousel turned while the mouse turns the camera): the mouse is
 * left as it is. Notches count only while a program reads them at least every 150 ms.
 */
RL_RUNTIME_API int32_t relift_wheel(void);
/**
 * @brief The game's picture's size in its own pixels (its width over height is its shape), so a program can map
 * relift_pointer's 0 to 1 to a layout of its own units. False with zeroes before a picture was shown.
 */
RL_RUNTIME_API bool relift_picture_size(uint32_t *width, uint32_t *height);
/**
 * @brief The family of controller whose buttons to show: 0 keyboard, 1 Xbox,
 * 2 PlayStation 4, 3 PlayStation 5, 4 Switch, 5 Steam (enum rl_input_family
 * of input.h). Follows `input.prompts`, else the gamepad in use.
 */
RL_RUNTIME_API unsigned relift_input_family(void);
/**
 * @brief The host input to show as the way to press a control of a port,
 * for the family of relift_input_family: its first gamepad binding, or with
 * the keyboard its first key or mouse button (see rl_ports_prompt). Follows
 * rebinding. False with kind RL_PROMPT_NONE when there is none.
 */
RL_RUNTIME_API bool relift_input_prompt(const char *port, const char *control, rl_prompt *out);
/** @brief A number that changes when relift_input_family does, so a program redraws its prompts only then. */
RL_RUNTIME_API uint32_t relift_input_family_serial(void);
/**
 * @brief For a mod that shows a change of prompts while the game runs: the
 * code a text shows the button prompt code as now (rl_prompts_code of
 * prompts.h). Rewrite a text's button codes with it before the game lays
 * the text out; the game keeps each code's glyph once drawn, so each
 * drawing has a code of its own.
 */
RL_RUNTIME_API uint32_t relift_prompts_code(uint32_t code);
/**
 * @brief A number that grows each time any prompt's drawing changes: the
 * family in use (relift_input_family) or a binding. A mod lays its texts
 * out again when it moves.
 */
RL_RUNTIME_API uint32_t relift_prompts_serial(void);

#ifdef __cplusplus
}
#endif

#endif
