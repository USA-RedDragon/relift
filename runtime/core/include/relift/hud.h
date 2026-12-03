/**
 * @file hud.h
 * @brief A game's 2D layouts placed for a picture of another shape than the one they were made for: what sits at a
 * side or corner of the design canvas moves out (or in) to the screen's, what spans the canvas is drawn the screen's
 * width, and menus keep their shape.
 *
 * A widescreen mod draws the game's 2D canvas at its design shape in the middle of a wider picture (or smaller, to fit
 * a narrower one): rl_hud_scale gives the across and up factors for the canvas's projection. That alone leaves the
 * HUD in a box in the middle. This planner moves the HUD's panes to the screen's edges, as a layout made for that
 * shape would place them.
 *
 * The game half (a mod) tells the planner about the game's 2D engine:
 * - where a pane's final transform is made (rl_hud_parent with its parent, then rl_hud_placed with what the game
 *   stored): the planner notes the panes of the HUD's trees and returns how far to move each one; a child follows its
 *   parent's move by itself, since the game makes its transform from its parent's;
 * - where a pane's drawn size is read (rl_hud_size): a pane spanning the canvas is drawn wider;
 * - what each layout and pane is (rl_hud_game.classify): which root layouts are the HUD, which ones cover the whole
 *   picture, and rules by name for the panes the shape rules below get wrong;
 * - whether a noted pane is still its layout's (rl_hud_game.alive);
 * - and while rl_hud_force is nonzero, it makes the game remake every pane's transform (after a change of the shape
 *   or of the plan).
 *
 * Once a presented frame (rl_hud_tick, from any hook), the plan walks the HUD's noted panes as trees, with how far each
 * pane and its children reach on the canvas: a pane spanning the canvas is widened; a pane touching an edge, or the
 * panes on one side of their parent together when they reach an edge or sit far out, move to that side; a container
 * across the middle is looked into; what is off the canvas or wider than it (a scrolling strip) is left alone. Up and
 * down the same, when the HUD is drawn smaller than its design size (a narrower screen).
 *
 * With rl_hud_shape.menus on a wider picture, every menu's layout (a root that is not the HUD's, not held, not placed
 * from the world and not kept whole) is planned the same way by the picture's whole extra width: its side panes at the
 * screen's edges, its spanning panes the screen's width, the pages of a strip spaced wider apart (RL_HUD_STRIP), and
 * the rules RL_HUD_GROW, RL_HUD_KEEP_WIDE and RL_HUD_SPLIT for what the game half draws by hand.
 *
 * Canvas units: the design canvas spans -half_w to half_w across and -half_h to half_h up, y up, origin in its middle.
 * The planner keeps one table of panes for the process. Every function is safe from any thread; rl_hud_placed and
 * rl_hud_size are lock-free, the plan runs on the thread that calls rl_hud_tick first after a present.
 */
#ifndef RELIFT_HUD_H
#define RELIFT_HUD_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a pane's own layout is (rl_hud_class.kind). */
enum rl_hud_kind {
    /** @brief An ordinary layout: planned by shape. */
    RL_HUD_PLAIN = 0,
    /** @brief A layout the game places from the world (a marker over a character): never moved. */
    RL_HUD_FIXED = 1,
    /** @brief A layout of a screen drawn over the whole picture: never moved, never made smaller. */
    RL_HUD_WHOLE = 2,
    /** @brief A layout held at the HUD's size where the game puts it, moved only by rule (RL_HUD_IN_RIGHT). */
    RL_HUD_HELD = 3,
    /** @brief A page of a menu that the menu places by hand (one of a strip's): never planned as a whole; its own
     * panes are, while the menus are planned. */
    RL_HUD_PAGE = 4,
    /** @brief A page with its own canvas: its root, held by a pane of another layout, counts as at the canvas's origin
     * and is planned as a root while the menus are planned. */
    RL_HUD_CANVAS = 5,
};

/** @brief How a pane is planned, by its name (rl_hud_class.rule). */
enum rl_hud_rule {
    /** @brief By its shape and place. */
    RL_HUD_AUTO = 0,
    /** @brief Left where the game puts it, its children too. */
    RL_HUD_KEEP = 1,
    /** @brief Never moved as a whole; its children are planned. */
    RL_HUD_LOOK = 2,
    /** @brief Drawn the screen's width; its children are planned. */
    RL_HUD_WIDEN = 3,
    /** @brief Moved to the left side. */
    RL_HUD_LEFT = 4,
    /** @brief Moved to the right side. */
    RL_HUD_RIGHT = 5,
    /** @brief Slid in by the game from beside its parent: planned where it comes to rest, at its parent's origin. */
    RL_HUD_SLIDE = 6,
    /** @brief Never moved; when it sits at the canvas's origin its root layout is shown as a menu (rl_hud_placed). */
    RL_HUD_MARK = 7,
    /** @brief In a held layout: moved in to the right side when the canvas at the HUD's size is wider than the screen. */
    RL_HUD_IN_RIGHT = 8,
    /** @brief In a menu: left where it is, its own width (a list's, which cuts off what is in it) made the screen's. */
    RL_HUD_KEEP_WIDE = 9,
    /** @brief In a menu: left where it is, its drawn width grown by the menus' extra width at each side (a panel). */
    RL_HUD_GROW = 10,
    /** @brief In a menu: a strip of pages, its children rl_hud_shape.page_stride apart; the pages are spaced wider by
     * twice the menus' extra width, each by its place along the strip, and the strip slides at the wider spacing. */
    RL_HUD_STRIP = 11,
    /** @brief In a menu: in a strip, its children are pages along it too, spaced as the strip's own. */
    RL_HUD_PAGES = 12,
    /** @brief In a menu: a background the game half draws in pieces when it is spaced (rl_hud_split): never moved. */
    RL_HUD_SPLIT = 13,
    /** @brief Never moved while its root layout is shown as a menu (RL_HUD_MARK): kept over what that menu shows. */
    RL_HUD_KEEP_TAB = 14,
};

/** @brief Flags of a pane's own layout (rl_hud_class.flags). */
enum rl_hud_flag {
    /** @brief One of the HUD's root layouts: its trees are planned. */
    RL_HUD_IS_HUD = 1,
    /** @brief Drawn over the whole picture: as a root, never made smaller to fit a narrower screen. */
    RL_HUD_IS_FULL = 2,
    /** @brief A fade: with rl_hud_shape.fill, its pane spanning the canvas covers the whole picture, and on a narrower
     * screen its other panes are planned as the HUD's. */
    RL_HUD_IS_FILL = 4,
    /** @brief Not the HUD's, but its panes in a placement group (rl_hud_class.place) are placed with the HUD's: its
     * trees are noted, never moved by shape. */
    RL_HUD_IS_PLACED = 8,
};

/** @brief Placement groups at most (rl_hud_class.place, rl_hud_set_place). */
#define RL_HUD_PLACES 8

/** @brief What a pane is, by its layout and its name (rl_hud_game.classify). */
typedef struct rl_hud_class {
    /** @brief enum rl_hud_kind of its own layout. */
    uint8_t kind;
    /** @brief enum rl_hud_rule of the pane. */
    uint8_t rule;
    /** @brief enum rl_hud_flag of its own layout. */
    uint8_t flags;
    /** @brief The placement group it heads, 1 to RL_HUD_PLACES (0: none): the player's place and size for the group
     * (rl_hud_set_place) move and scale it, and its children with it. */
    uint8_t place;
} rl_hud_class;

/** @brief The game half: what the planner asks of the game's 2D engine. Each runs on the thread of the call that needs it. */
typedef struct rl_hud_game {
    /** @brief What pane is, in layout group: asked in rl_hud_placed when a pane is first seen in a group. */
    rl_hud_class (*classify)(uint64_t pane, uint64_t group);
    /** @brief Whether pane is still one of group's (a layout let go leaves its panes noted); asked in rl_hud_tick. */
    int (*alive)(uint64_t pane, uint64_t group);
    /** @brief Optional, for RELIFT_HUD_LOG: the names of pane and its layout, as "layout:pane", into buf. */
    void (*name)(uint64_t pane, uint64_t group, char *buf, size_t n);
} rl_hud_game;

/** @brief The picture's shape and the plan's choices (rl_hud_set_shape). */
typedef struct rl_hud_shape {
    /** @brief The picture's width over its height; 0 or the design ratio: the game's own layout, nothing planned. */
    float ratio;
    /** @brief The ratio the layouts were made for (16:9 for most games). */
    float design;
    /** @brief Half the design canvas's width and height, in canvas units. */
    float half_w, half_h;
    /** @brief 1: the HUD's panes move to the screen's edges; 0: the HUD stays in the middle at the design shape. */
    int edges;
    /** @brief Wider than this ratio the side panes stop moving out (0: the screen's edges at any width). */
    float reach;
    /** @brief At this ratio and wider (a row of three screens) the HUD stays on the middle one (0: never). */
    float surround;
    /** @brief Narrower than this ratio the HUD is drawn smaller, by the ratio over this (0: never). */
    float full;
    /** @brief 1: layouts with RL_HUD_IS_FILL are planned (their screen is not kept whole by the game half). */
    int fill;
    /** @brief 1: on a wider picture the menus' layouts are planned by its whole extra width (an extended menu). */
    int menus;
    /** @brief The distance between the pages of a strip (RL_HUD_STRIP), in canvas units; 0 when none. */
    float page_stride;
} rl_hud_shape;

/** @brief What the game half does with a pane it just placed (rl_hud_placed). */
typedef struct rl_hud_move {
    /** @brief Canvas units to add to the stored translation, across and up. */
    float dx, dy;
    /** @brief A menu's root on a narrower screen: scale its whole transform (matrix and translation) by this; 1 otherwise. */
    float fit;
    /** @brief The pane's drawn width and height times these (as rl_hud_size gives), for a pane the game half draws
     * without asking its size (a capture of the picture: scale the transform's across axis instead). */
    float wide, tall;
    /** @brief A placement group's head (rl_hud_set_place), after dx and dy: scale the whole transform (matrix and
     * translation) by place_scale, then add place_x and place_y to the translation; 1, 0 and 0 otherwise. */
    float place_scale, place_x, place_y;
    /** @brief A list or clip in a planned menu (rl_hud_pane.own_width): the width to store as the pane's own and mark
     * its rectangle to be remade (wider, or the game's own again); 0: leave it. */
    float set_width;
} rl_hud_move;

/** @brief A pane as the game just placed it: its final translation, size and anchor (rl_hud_placed). */
typedef struct rl_hud_pane {
    /** @brief The pane (its guest address) and the layout it belongs to. */
    uint64_t key, group;
    /** @brief Its translation as stored (with the moves of its ancestors), canvas units, y up. */
    float x, y;
    /** @brief Its drawn width and height on the canvas (its size times its scale). */
    float w, h;
    /** @brief Where its origin sits on it: 0 left, 1 centre, 2 right; and 0 top, 1 centre, 2 bottom. */
    uint8_t anchor_x, anchor_y;
    /** @brief 1 when it draws something itself (not an empty group or a nested layout's slot). */
    uint8_t drawn;
    /** @brief 1 when it holds another layout (a part): one at the canvas's origin is looked into as its parent's. */
    uint8_t part;
    /** @brief 1 when it clips what is in it (a scissor): it moves with its contents when they all move one way. */
    uint8_t clip;
    /** @brief 1 when what is in it is cut off at its own width (a list or a clip): widened in a planned menu by its
     * stored width (rl_hud_move.set_width), not by its drawn size. */
    uint8_t own_width;
    /** @brief Its own width as stored (before the drawn scale), for own_width panes. */
    float stored_w;
} rl_hud_pane;

/** @brief Sets the game half; call once before the others. A second call replaces it and forgets every pane. */
RL_RUNTIME_API void rl_hud_setup(const rl_hud_game *g);
/**
 * @brief Sets the picture's shape and the plan's choices; cheap when nothing changed, so call it each frame. A
 * change forgets every pane (each is noted again when next placed) and sets rl_hud_force. Returns 1 when the plan is
 * on (the shape differs from the design's), else 0.
 */
RL_RUNTIME_API int rl_hud_set_shape(const rl_hud_shape *s);
/**
 * @brief The player's place and size for placement group `place` (1 to RL_HUD_PLACES): x and y move it by those shares
 * of the picture's width and height (right and up positive; a share of 0.1 moves it a tenth of the width), scale sizes
 * it about its middle. The group is kept on the picture where it fits. 0, 0 and 1: where the plan puts it. Cheap when
 * nothing changed, so call it each frame; it works at any shape, the design shape too.
 */
RL_RUNTIME_API void rl_hud_set_place(int place, float x, float y, float scale);
/**
 * @brief The rectangle placement group `place` spans, x0 to x1 across and y0 to y1 up in design canvas units where the
 * game puts it, for a group whose panes' sizes do not show its drawn extent (a map drawn into a capture). It moves out
 * with the HUD's side it sits on: right or left, up or down, by the plan's side moves. x1 below x0: measured from the
 * panes again (the default).
 */
RL_RUNTIME_API void rl_hud_set_place_box(int place, float x0, float x1, float y0, float y1);
/**
 * @brief The factors for the canvas's projection, across and up, for every screen the game half does not keep
 * whole: the design canvas at the picture's height in the middle of a wider picture, smaller on a narrower one.
 * 1 and 1 at the design shape.
 */
RL_RUNTIME_API void rl_hud_scale(float *qx, float *qy);
/**
 * @brief The shape of the screen the game shows on, width over height, for a picture that matches the monitor: the
 * main display's size as the window backend reports it before any window opens, or in a headless run the size
 * debug.headless_size names. 0 when neither is known.
 */
RL_RUNTIME_API float rl_screen_aspect(void);
/** @brief Plans once per presented frame (rl_frame_count): call it from a hook that runs every frame. */
RL_RUNTIME_API void rl_hud_tick(void);
/** @brief Nonzero while every pane should remake its transform: a few frames after a change of the shape or the plan. */
RL_RUNTIME_API uint32_t rl_hud_force(void);
/** @brief The parent whose transform the pane being placed on this thread is made from (0: none). */
RL_RUNTIME_API void rl_hud_parent(uint64_t parent);
/** @brief A pane's final transform was just stored: notes it and fills move with what to change (all 0 and 1: nothing). */
RL_RUNTIME_API void rl_hud_placed(const rl_hud_pane *p, rl_hud_move *move);
/** @brief A pane's drawn size: widened or made taller when the plan says so. */
RL_RUNTIME_API void rl_hud_size(uint64_t key, float *w, float *h);
/**
 * @brief For an RL_HUD_SPLIT pane while it is spaced along a strip: the menus' extra width, in canvas units, that the
 * game half draws its background apart by (its left half that far left, its right half that far right, the middle
 * stretched between); 0 otherwise.
 */
RL_RUNTIME_API float rl_hud_split(uint64_t key);
/**
 * @brief A pane of a layout just made, before the game first lays it out, with its stored width: the width to store
 * now (an RL_HUD_KEEP_WIDE list in a planned menu, which places its items by its width as it opens, so widening it
 * at its first placing left them where the narrower width put them), or 0 to leave it.
 */
RL_RUNTIME_API float rl_hud_built(uint64_t key, uint64_t group, float stored_w);
/** @brief Forgets the game half, the shape and every pane (tests). */
RL_RUNTIME_API void rl_hud_reset(void);

#ifdef __cplusplus
}
#endif

#endif
