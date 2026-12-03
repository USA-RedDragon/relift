/**
 * @file padart.h
 * @brief The controller pictures that ship with the runtime, for every guest and host: one picture per controller
 * model (an SVG with the shapes of the pad), the position and hit area of each control read from the picture's own
 * ids, the map from a family or a detected device to its picture, and the two ways a theme changes them.
 *
 * Every picture is 1 unit = 1 mm. A control `<name>` is the group `ctl-<name>` (its shapes) and the circle
 * `anchor-<name>` (the point to put a label or a callout on). The colors are CSS variables with the picture's own
 * color as the fallback, so a theme restyles a picture by setting a token (rl_pad_theme_set) and may replace a
 * picture whole (rl_pad_replace). The pictures carry no guest and no title text. The prompts' glyph font is separate
 * (core/prompts) and unchanged.
 */
#ifndef RELIFT_PADART_H
#define RELIFT_PADART_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The controller models that have a picture. Values are stable. */
enum rl_pad_model {
    /** @brief Keyboard and mouse. */
    RL_PAD_KBM = 0,
    RL_PAD_XBOX360 = 1,
    /** @brief Xbox One and any unrecognised standard gamepad. */
    RL_PAD_XBOXONE = 2,
    RL_PAD_DS4 = 3,
    RL_PAD_DUALSENSE = 4,
    RL_PAD_SWITCHPRO = 5,
    /** @brief The first Steam Controller (2015). */
    RL_PAD_STEAM2015 = 6,
    /** @brief The Steam Controller of 2026. */
    RL_PAD_STEAM2026 = 7,
    RL_PAD_STEAMDECK = 8,
    /** @brief The Xbox Series X|S controller: a Share button, a hybrid d-pad and textured bumpers and triggers. */
    RL_PAD_XBOXSERIES = 9,
    /** @brief Number of models. */
    RL_PAD_MODEL_COUNT
};

/** @brief What a host's gamepad library says about a device. */
enum rl_pad_kind {
    RL_PAD_KIND_UNKNOWN = 0,
    RL_PAD_KIND_STANDARD,
    RL_PAD_KIND_XBOX360,
    RL_PAD_KIND_XBOXONE,
    RL_PAD_KIND_PS3,
    RL_PAD_KIND_PS4,
    RL_PAD_KIND_PS5,
    RL_PAD_KIND_SWITCH_PRO,
    RL_PAD_KIND_SWITCH_JOYCON,
    RL_PAD_KIND_GAMECUBE,
    RL_PAD_KIND_STEAM
};

/** @brief A device as a host sees it: the library's type, the USB ids (0 when unknown) and the product name (may be NULL). */
typedef struct rl_pad_ident {
    uint8_t kind;
    uint16_t vendor, product;
    const char *name;
} rl_pad_ident;

/** @brief A control in its picture's coordinates (mm). */
typedef struct rl_pad_control {
    /** @brief The id after `ctl-` and `anchor-` (for example "a", "lstick", "dpad-up"). */
    char id[32];
    bool has_anchor;
    /** @brief The anchor circle: where a label or callout goes, and its radius. */
    float ax, ay, ar;
    bool has_hit;
    /** @brief The bounding box of the control's shapes: its hit area. A d-pad arm and a mouse part have an anchor but no shapes of their own (has_hit false): use the anchor circle. */
    float x0, y0, x1, y1;
} rl_pad_control;

/** @brief A parsed picture. */
typedef struct rl_pad_info {
    /** @brief The picture's view box: origin and size in mm. */
    float vx, vy, vw, vh;
    uint32_t ncontrols;
    /** @brief The controls in the order the picture lists them. */
    const rl_pad_control *controls;
} rl_pad_info;

/** @brief A guest-neutral place on a pad, which each model's own control id is looked up from (rl_pad_role_id). */
enum rl_pad_role {
    /** @brief The four face buttons by position: south is Xbox A, PlayStation cross. */
    RL_PAD_ROLE_SOUTH,
    RL_PAD_ROLE_EAST,
    RL_PAD_ROLE_WEST,
    RL_PAD_ROLE_NORTH,
    /** @brief The shoulder button (bumper) and the trigger of each side. */
    RL_PAD_ROLE_L1,
    RL_PAD_ROLE_R1,
    RL_PAD_ROLE_L2,
    RL_PAD_ROLE_R2,
    RL_PAD_ROLE_LSTICK,
    RL_PAD_ROLE_RSTICK,
    RL_PAD_ROLE_DPAD,
    /** @brief The small button left of the middle (View, Back, Share, Minus), and the one right of it (Menu, Start, Options, Plus). */
    RL_PAD_ROLE_BACK,
    RL_PAD_ROLE_START,
    /** @brief The logo button. */
    RL_PAD_ROLE_GUIDE,
    RL_PAD_ROLE_COUNT
};

/** @brief The model's name as `input.pad_picture` and file names spell it: "xboxone", "xboxseries", "kbm". */
RL_RUNTIME_API const char *rl_pad_model_name(unsigned model);
/** @brief The model of a name from rl_pad_model_name; -1 when none. */
RL_RUNTIME_API int rl_pad_model_by_name(const char *name);
/**
 * @brief The model that pictures a family of enum rl_input_family: Xbox One, DualShock 4, DualSense, the Pro
 * pad of the Joy-Con family, the Steam Controller of 2026 and keyboard and mouse. Unknown families get the Xbox One picture.
 */
RL_RUNTIME_API unsigned rl_pad_model_for_family(unsigned family);
/**
 * @brief The model of a detected device. The type decides first (Xbox 360, Xbox One, PS3 and PS4, PS5, Pro pad and
 * Joy-Con); a Steam Deck or a Steam Controller is named by its product name or USB ids, the 2015 controller by its
 * known product ids and any other Steam Controller as the 2026 one; an Xbox Series controller by its Microsoft USB ids or
 * its product name; every other device, standard or unknown, gets the Xbox One picture.
 */
RL_RUNTIME_API unsigned rl_pad_model_detect(const rl_pad_ident *id);
/**
 * @brief The picture to show for the device in use: the model of the first connected pad whose family is
 * rl_input_family(), or that family's own model when no pad is (the keyboard, a pad of a host that sends no model, or
 * `input.prompts` naming a family).
 */
RL_RUNTIME_API unsigned rl_pad_model_in_use(void);
/** @brief The enum rl_input_family a model belongs to. */
RL_RUNTIME_API unsigned rl_pad_model_family(unsigned model);

/** @brief The picture's SVG text and its length (the replacement when one is set). NULL for a bad model. */
RL_RUNTIME_API const char *rl_pad_picture(unsigned model, size_t *len);
/** @brief The picture parsed: view box and controls. NULL for a bad model. Valid until the next rl_pad_replace of the model. */
RL_RUNTIME_API const rl_pad_info *rl_pad_info_of(unsigned model);
/** @brief The control with this id (`a`, `lstick`, ...) of a model, or NULL. */
RL_RUNTIME_API const rl_pad_control *rl_pad_control_find(unsigned model, const char *id);
/** @brief The id of the control at a role on a model, or NULL when the model has none there. */
RL_RUNTIME_API const char *rl_pad_role_id(unsigned model, unsigned role);

/** @brief One theme color: `--rl-<name>` set to value (colors, `#rrggbb`, `rgb(..)` and the like). */
typedef struct rl_pad_token {
    const char *name, *value;
} rl_pad_token;

/**
 * @brief Sets the theme every rl_pad_svg applies (at most 64 tokens; NULL or 0 clears it). Tokens whose name or value
 * has anything outside letters, digits and `-#(),.% ` are dropped. Returns how many it kept.
 */
RL_RUNTIME_API unsigned rl_pad_theme_set(const rl_pad_token *tokens, unsigned n);
/**
 * @brief Replaces a model's picture with svg (copied). It must be an `<svg>` with a view box and at least one control
 * by the ids above; otherwise nothing changes and it returns false. NULL restores the built-in picture.
 */
RL_RUNTIME_API bool rl_pad_replace(unsigned model, const char *svg, size_t len);
/** @brief Grows every time rl_pad_theme_set or rl_pad_replace changes what a picture looks like, so a caller that keeps a drawing knows when to draw it again. */
RL_RUNTIME_API unsigned rl_pad_art_serial(void);
/**
 * @brief A copy of the model's picture with the theme, then tokens (the later wins), written into it: each
 * `var(--rl-<name>, fallback)` whose name a token sets becomes the token's value, so a renderer without CSS variables
 * shows the theme as well. The caller frees it with free(). NULL for a bad model or when out of memory. *len is its
 * length.
 */
RL_RUNTIME_API char *rl_pad_svg(unsigned model, const rl_pad_token *tokens, unsigned n, size_t *len);

#endif
