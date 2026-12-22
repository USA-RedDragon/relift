# Controller pictures

relift provides a shared catalog of controller art. A host or settings page that displays one can ask the runtime for the detected model's picture, label each control at its anchor, and highlight a control by its hit area. The catalog does not imply controller or overlay support on every guest or host. The pictures are plain SVG, 1 unit = 1 mm, built from rounded shapes and the marks of the controllers' makers drawn as icons. They carry no game and no title text. The button prompts a game shows in its own text still use the glyph font (`core/prompts`); this page is only about the pictures.

The files are in `runtime/assets/controllers/` (`SOURCES.md` there records where each outline and mark came from). `gen.py` writes them into `runtime/core/padart_data.h`; CI fails when that header is stale. The API is `runtime/core/include/relift/padart.h`.

## Models

One picture per model:

<!-- docgen:code file=runtime/core/include/relift/padart.h symbol="enum rl_pad_model" -->
```c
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
```
<!-- /docgen:code -->

## Controls

A control `<name>` is the group `ctl-<name>` (its shapes) and the circle `anchor-<name>` (where to put a label or a callout). `rl_pad_info_of` reads them from the picture's own ids when it is first asked: the anchor is the circle, the hit area is the bounding box of the control's paths. A few controls have an anchor and no shapes (a d-pad arm on some models, the mouse parts): use the anchor circle. `rl_pad_control_find` looks one up by name.

A guest never names a picture's control directly. It names a place on the pad and the runtime says which id sits there on this model:

<!-- docgen:code file=runtime/core/include/relift/padart.h symbol="enum rl_pad_role" -->
```c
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
```
<!-- /docgen:code -->

The table that does it:

<!-- docgen:code file=runtime/core/padart.c region=roles -->
```c
static const char *const g_roles[RL_PAD_MODEL_COUNT][RL_PAD_ROLE_COUNT] = {
    [RL_PAD_KBM] = { 0 },
    [RL_PAD_XBOX360] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "back", "start", "guide" },
    [RL_PAD_XBOXONE] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "guide" },
    [RL_PAD_DS4] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "lstick", "rstick", "dpad", "share",
                     "options", "ps" },
    [RL_PAD_DUALSENSE] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "lstick", "rstick", "dpad",
                           "create", "options", "ps" },
    [RL_PAD_SWITCHPRO] = { "b", "a", "y", "x", "l", "r", "zl", "zr", "lstick", "rstick", "dpad", "minus", "plus", "home" },
    [RL_PAD_STEAM2015] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", 0, 0, "back", "start", "steam" },
    [RL_PAD_STEAM2026] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "steam" },
    [RL_PAD_STEAMDECK] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "steam" },
    [RL_PAD_XBOXSERIES] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "guide" },
};
```
<!-- /docgen:code -->

## Which picture

`rl_pad_model_for_family` maps the families the runtime already has (`rl_input_family`) to a model. `rl_pad_model_in_use` answers for the device in use: the model of the first connected pad of the family `rl_input_family` names, else the family's own model. A host fills `rl_input_pad.model` with `rl_pad_model_detect`, which reads what SDL says about the device:

<!-- docgen:code file=runtime/core/padart.c region=detect -->
```c
/* The Series controller: Microsoft's USB ids of its wired and Bluetooth forms, or "Series" in the product name. The Xbox One
 * family, the Elite and the Adaptive Controller keep the One picture. */
static bool is_series(const rl_pad_ident *id)
{
    if (id->kind == RL_PAD_KIND_XBOX360 || id->vendor == 0x28de)
        return false;
    if (id->vendor == 0x045e && (id->product == 0x0b12 || id->product == 0x0b13))
        return true;
    return has_word(id->name, "xbox series") && !has_word(id->name, "elite");
}

unsigned rl_pad_model_detect(const rl_pad_ident *id)
{
    if (!id)
        return RL_PAD_XBOXONE;
    if (is_series(id))
        return RL_PAD_XBOXSERIES;
    if (has_word(id->name, "steam deck") || (id->vendor == 0x28de && id->product == 0x1205))
        return RL_PAD_STEAMDECK;
    if (has_word(id->name, "steam controller") || id->kind == RL_PAD_KIND_STEAM || id->vendor == 0x28de) {
        bool first = id->vendor == 0x28de && (id->product == 0x1102 || id->product == 0x1142 || id->product == 0x1106);
        return first ? RL_PAD_STEAM2015 : RL_PAD_STEAM2026;
    }
    switch (id->kind) {
    case RL_PAD_KIND_XBOX360: return RL_PAD_XBOX360;
    case RL_PAD_KIND_PS3:
    case RL_PAD_KIND_PS4: return RL_PAD_DS4;
    case RL_PAD_KIND_PS5: return RL_PAD_DUALSENSE;
    case RL_PAD_KIND_SWITCH_PRO:
    case RL_PAD_KIND_SWITCH_JOYCON: return RL_PAD_SWITCHPRO;
    default: return RL_PAD_XBOXONE;
    }
}
```
<!-- /docgen:code -->

The Steam Controller of 2026 has no product id the runtime relies on: any Steam Controller whose ids are not the 2015 controller's gets the 2026 picture, and so does a Steam family pad with no ids. The Xbox Series X|S controller has its own picture (a Share button between View and Menu, a hybrid d-pad, textured bumpers and triggers): Microsoft's wired and Bluetooth USB ids (`0x045e:0x0b12`, `0x045e:0x0b13`) or "Xbox Series" in the product name pick it, an Elite pad does not. A device the table does not know gets the Xbox One picture, which is also what the prompts do.

## Themes

Every color in a picture is a CSS variable with the picture's own color as its fallback (`--rl-body`, `--rl-ctl`, `--rl-glyph`, `--rl-c-a` to `--rl-c-y`, and the per-model ones such as `--rl-face`). A theme restyles a picture without touching it:

- `rl_pad_theme_set` sets tokens that apply to every picture. `rl_pad_svg` returns a copy of a picture with the theme, then its own tokens, written into it: each `var(--rl-<name>, fallback)` whose token is set becomes the token's value, so a renderer with no CSS variables (librsvg is one) shows the theme as well. The caller frees the copy.
- `rl_pad_replace` replaces a model's picture with another SVG that has a view box and `ctl-`/`anchor-` ids; `NULL` restores the built-in one. A replacement that does not parse changes nothing.

A token name takes letters, digits and `-`; a value takes letters, digits and `-#(),.% `. Anything else is dropped, so a theme cannot break out of a value.

## Drawing them

`runtime/core/svgr.c` (`relift/svgr.h`) draws a picture on the CPU: paths with lines, arcs and beziers, circles and rectangles, fills and strokes, linear gradients, clip paths, transforms and the pictures' own style sheet (classes, descendant selectors, `var(--name, fallback)`). It is not a general SVG renderer: filters, masks, patterns, `use`, dashes and radial gradients are ignored. It draws antialiased into premultiplied RGBA, hands `<text>` to a callback so the host uses its own font, and can draw one control (`only`, `ctl-<name>`) as a highlight. `core/tests/test_svgr.c` compares every picture with an `rsvg-convert` rendering (`assets/controllers/ref/`, made by `ref/gen.py`) within a small tolerance.

## The controls page

The settings screen's Controls page shows the picture of the pad in use (`rl_pad_model_in_use`: the keyboard's for keyboard and mouse players) beside or over the bindings, chosen by the width of the page:

- **Wide** (a page at least 2000 units wide, which is a window about 16:10 or wider): the picture card sits left, the bindings right, and the tabs and the card stay while the rows scroll.
- **Narrow** (a smaller window, a phone): the card sits over the rows, full width on a phone, with a line of words beside the picture on a tablet.

Selecting a binding row lights the control it is bound to (`rl_padview_targets` reads the row's `gamepad:`, `key:` and `mouse:` inputs against the picture's ids) and puts a callout on it: a line that starts on the control's edge, so no label is covered, and a pill with the row's name and its keys. A press on a control of the picture selects its row. The Controller column names the buttons in the picture's own words (`rl_padview_pad_word`: east is B on an Xbox pad, Circle on a DualShock). A game theme restyles the pictures with `rl_pad_theme_set` or replaces one with `rl_pad_replace`; the card draws what those give.

## Checking

`core/tests/test_padart.c` checks that every model resolves, that anchors and hit areas parse and lie inside the view, that every role names a control that exists, the family and device maps with their fallbacks, themes and replacements, and that every styled picture is well formed. `core/tests/test_menu.c` checks the Controls page at every size and for each picture, the callout and the press on a control. `runtime/assets/controllers/render_check.py` renders each picture and a recolored copy with `rsvg-convert` (skipped when it is missing) and fails on a blank or unchanged result.
