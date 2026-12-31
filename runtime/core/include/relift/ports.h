/**
 * @file ports.h
 * @brief Input ports: named ports with named controls, bindings from host
 * inputs to those controls, and reading a control's value. A guest layer
 * declares its native ports; a game or mod declares extra ports or controls
 * on top. The module knows no controller layout.
 *
 * Binding text is a comma separated list of host inputs: `gamepad:south`,
 * `gamepad2:left_x-`, `key:z`, `mouse:left`. The names come from input_names.h.
 * A bare `gamepad` means the pad of the control's port: port `pN` reads pad
 * N - 1 and every other port reads pad 0. A `+` or `-` suffix keeps the
 * positive or negative half of a range; a pressed button reads -1 with `-`.
 * `touch:<name>` is a control of the on-screen controller. `mouse:look_x` and
 * `mouse:look_y` are the mouse's look deflection (mouse.h), -1 to 1 like a stick.
 *
 * Each control of the first pad (`p1`, `pad` or `pad1`) also reads the control of the same id on port
 * `touchpad` (RL_TOUCHPAD_PORT) when that port is declared: buttons are
 * pressed when either is, axes take the larger magnitude.
 */
#ifndef RELIFT_PORTS_H
#define RELIFT_PORTS_H

#include <relift/abi_core.h>
#include <relift/input.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief Control kinds. A button reads 0 or 1, a trigger 0 to 1, an axis -1 to 1. */
enum rl_control_kind {
    RL_CONTROL_BUTTON = 0,
    RL_CONTROL_TRIGGER = 1,
    RL_CONTROL_AXIS = 2
};

/** @brief One declared control. */
typedef struct rl_control_decl {
    /** @brief The control id. */
    const char *id;
    /** @brief enum rl_control_kind. */
    uint8_t kind;
    /** @brief Default binding text, or NULL for none. */
    const char *defaults;
    /** @brief Display name, or NULL to derive one from the id. */
    const char *label;
} rl_control_decl;

/** @brief One declared port. */
typedef struct rl_port_decl {
    /** @brief The port id. */
    const char *id;
    /** @brief The controller kind. */
    const char *kind;
    /** @brief Number of entries in controls. */
    uint32_t count;
    /** @brief The controls. */
    const rl_control_decl *controls;
} rl_port_decl;

/** @brief A port and control, found by id; RL_PORT_NONE when absent. */
typedef uint32_t rl_control_ref;
/** @brief The reference of a control that does not exist. It reads 0. */
#define RL_PORT_NONE UINT32_C(0xffffffff)

/**
 * @brief Declares ports. A port whose id is already declared gains the new
 * controls (its kind must match). Returns false and declares nothing for a
 * control id declared twice on a port, a bad default or a kind mismatch.
 */
RL_RUNTIME_API bool rl_ports_declare(const rl_port_decl *ports, uint32_t count);
/** @brief Forgets every port and binding. */
RL_RUNTIME_API void rl_ports_reset(void);
/** @brief The id of the first declared player pad, or NULL when none has been declared. */
RL_RUNTIME_API const char *rl_ports_first_pad(void);
/** @brief Number of declared ports. */
RL_RUNTIME_API uint32_t rl_ports_count(void);
/** @brief Id of port index (declaration order), or NULL past the end. */
RL_RUNTIME_API const char *rl_ports_id(uint32_t index);
/** @brief Number of controls of a port, 0 when it does not exist. */
RL_RUNTIME_API uint32_t rl_ports_control_count(const char *port);
/** @brief Id of control index (declaration order) of a port, or NULL past the end. Its reference is (port index << 16) | index. */
RL_RUNTIME_API const char *rl_ports_control_id(const char *port, uint32_t index);
/** @brief Finds a control. */
RL_RUNTIME_API rl_control_ref rl_ports_find(const char *port, const char *control);
/** @brief Replaces a control's bindings from text; false when it does not parse or the control is absent. */
RL_RUNTIME_API bool rl_ports_bind(const char *port, const char *control, const char *text);
/** @brief A number that grows each time any control's bindings may have changed (bind, defaults, declare, reset). */
RL_RUNTIME_API uint32_t rl_ports_binding_serial(void);
/** @brief Restores the default bindings of every control. */
RL_RUNTIME_API void rl_ports_bind_defaults(void);
/**
 * @brief Applies a `bind.<port>.<control>` setting key; returns false when
 * the key is not a binding key or the value does not apply.
 */
RL_RUNTIME_API bool rl_ports_apply_setting(const char *key, const char *value);
/** @brief Kinds of host input a prompt names. */
enum rl_prompt_kind {
    /** @brief The control has no binding of the asked device. */
    RL_PROMPT_NONE = 0,
    /** @brief A gamepad button; value is an enum rl_input_button. */
    RL_PROMPT_PAD_BUTTON = 1,
    /** @brief A gamepad stick axis; value is 0 left x, 1 left y, 2 right x, 3 right y and half the direction. */
    RL_PROMPT_PAD_AXIS = 2,
    /** @brief A key; value is its USB HID usage. */
    RL_PROMPT_KEY = 3,
    /** @brief A mouse button; value is an enum rl_input_pointer_button. */
    RL_PROMPT_MOUSE = 4,
    /** @brief Mouse motion; value is 0 for x, 1 for y (`mouse:look_x`, `mouse:look_y`). */
    RL_PROMPT_MOUSE_LOOK = 5
};

/** @brief The host input to show as the way to press a control. */
typedef struct rl_prompt {
    /** @brief enum rl_prompt_kind. */
    uint8_t kind;
    /** @brief 0 the whole input, 1 its positive half, -1 its negative half (`+` and `-` of the binding). */
    int8_t half;
    /** @brief The button, axis, key or mouse button, by kind. */
    uint16_t value;
} rl_prompt;

/**
 * @brief The input to show for a control: its first binding on a gamepad, or
 * with keyboard true its first on the keyboard or mouse (keys before the
 * mouse's buttons). The first binding in the order the list was written
 * wins, so a rebinding changes the prompt. Returns false and kind
 * RL_PROMPT_NONE when the control is absent or has no such binding.
 */
RL_RUNTIME_API bool rl_ports_prompt(const char *port, const char *control, bool keyboard, rl_prompt *out);
/**
 * @brief As rl_ports_prompt for one half of an axis control (half 1 its
 * positive half, -1 its negative, 0 the whole): the first binding of that
 * half wins over the others (`key:a-` for the left of `lstick_x`). With
 * keyboard true, mouse motion (`mouse:look_x`) counts as a mouse input,
 * kind RL_PROMPT_MOUSE_LOOK.
 */
RL_RUNTIME_API bool rl_ports_prompt_half(const char *port, const char *control, bool keyboard, int half,
                                         rl_prompt *out);
/** @brief True when some control is bound to `mouse:look_x` or `mouse:look_y`. */
RL_RUNTIME_API bool rl_ports_look_bound(void);
/** @brief True when text is a valid binding list (empty is valid). */
RL_RUNTIME_API bool rl_ports_valid_binding(const char *text);
/** @brief Removes every occurrence of a gamepad button from a binding list in place. Returns true if changed.
 * `pad` is the zero-based pad for bare `gamepad` names in both the list and the captured token. */
RL_RUNTIME_API bool rl_ports_remove_button(char *text, const char *token, int pad);
/** @brief Replace just the captured device's slot. False if the result would exceed the binding limits. */
RL_RUNTIME_API bool rl_ports_rebind(char *out, size_t size, const char *current, const char *token, int pad);
/** @brief Reads a binding list now: the strongest of its inputs. `pad` is the gamepad a bare `gamepad` means. */
RL_RUNTIME_API float rl_ports_read_binding(const char *text, int pad);
/** @brief Whether a binding without @hold completed a new press, trying an unnumbered gamepad as each pad. */
RL_RUNTIME_API bool rl_ports_binding_pressed(const char *text, const rl_input_snapshot *prev,
                                             const rl_input_snapshot *now);

/** @brief Timing state for each held entry and controller. */
typedef struct rl_binding_state rl_binding_state;
RL_RUNTIME_API rl_binding_state *rl_binding_state_new(void);
RL_RUNTIME_API void rl_binding_state_free(rl_binding_state *state);
/** @brief Fires a press once when its hold duration elapses. A NULL snapshot cancels outstanding holds. */
RL_RUNTIME_API bool rl_binding_poll(rl_binding_state *state, const char *text, const rl_input_snapshot *prev,
                                    const rl_input_snapshot *now, uint64_t now_ns);
/** @brief Whether an entry of text uses this host input (a single token), on the given gamepad index. */
RL_RUNTIME_API bool rl_ports_binding_uses(const char *text, const char *token, int pad);
/** @brief The value of a control for a snapshot. */
RL_RUNTIME_API float rl_ports_eval(rl_control_ref ref, const rl_input_snapshot *s);
/** @brief The value of a control now, from rl_input_sample. */
RL_RUNTIME_API float rl_ports_read(rl_control_ref ref);

/**
 * @brief Sets the input script, a debug tool: comma separated steps
 * `<frame>[+<frames>]:<port>.<control>[=<value>]`, each holding a control at
 * the value (default 1) for the frames (default 6) from a guest frame on.
 * Without a call, the first rl_ports_script_frame reads RELIFT_INPUT_SCRIPT (`@<path>` follows a file). Returns false and keeps the old script when the text is invalid.
 */
RL_RUNTIME_API bool rl_ports_set_script(const char *text);
/**
 * @brief Follows a script file: each rl_ports_script_frame adds the steps
 * appended to it since, a step whose frame has passed starting at once.
 * Returns false when the file does not open.
 */
RL_RUNTIME_API bool rl_ports_follow_script(const char *path);
/** @brief True when text is a valid input script (empty is valid). */
RL_RUNTIME_API bool rl_ports_valid_script(const char *text);
/**
 * @brief The guest layer tells the input script the number of the frame the guest is in. The number counts the
 * guest's own clock (for example vsyncs since the guest's vsync clock started), not host presents or host time, and is
 * given before the guest can see that frame.
 */
RL_RUNTIME_API void rl_ports_script_frame(uint64_t frame);
/** @brief True when a script (set, followed or from RELIFT_INPUT_SCRIPT) will hold controls, so the guest layer must step it. */
RL_RUNTIME_API bool rl_ports_script_wanted(void);
/** @brief True with the value when the input script holds port.control at the current frame. */
RL_RUNTIME_API bool rl_ports_script_value(const char *port, const char *control, float *value);

/**
 * @brief Adds the keyboard keys the input script holds now (its `key.<name>` steps, names as in a `key:` binding) to
 * keys, one bit per USB HID usage as rl_input_snapshot.keys. rl_input_sample calls it, so a held key reaches every
 * binding that reads it, as a key pressed on the host would.
 */
RL_RUNTIME_API void rl_ports_script_keys(uint64_t keys[4]);
/** @brief Drops the input script and the frame count (tests). */
RL_RUNTIME_API void rl_ports_script_reset(void);
/** @brief The input recording's frame (debug.input_record): rl_ports_script_frame calls it after the script's steps. */
RL_RUNTIME_API void rl_input_record_frame(uint64_t frame);
/** @brief Ends the input recording: writes the controls still held and closes the file (also at exit). */
RL_RUNTIME_API void rl_input_record_stop(void);

#endif