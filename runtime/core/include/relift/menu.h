/**
 * @file menu.h
 * @brief The pause sheet and the settings screen every guest and host shares: drawn by the runtime on its own canvas
 * (the compile screen's), with every row read from the settings schema (rl_setting_def's page, order, words, hosts
 * and audience). Keyboard, controller, mouse and touch drive it. While it shows, the game is paused (rl_menu_hold).
 */
#ifndef RELIFT_MENU_H
#define RELIFT_MENU_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief What the menu shows. */
enum rl_menu_state {
    RL_MENU_CLOSED = 0,
    /** @brief The pause sheet: Resume, Settings, the console mode switch, Fullscreen, Leave game. */
    RL_MENU_PAUSE = 1,
    /** @brief The settings screen. */
    RL_MENU_SETTINGS = 2
};

/** @brief Navigation from a keyboard or a controller. */
enum rl_menu_nav {
    RL_MENU_UP = 0,
    RL_MENU_DOWN = 1,
    RL_MENU_LEFT = 2,
    RL_MENU_RIGHT = 3,
    /** @brief Enter, A: choose. */
    RL_MENU_ACCEPT = 4,
    /** @brief Esc, B: back. */
    RL_MENU_BACK = 5,
    /** @brief Tab, R: the next page. */
    RL_MENU_NEXT = 6,
    /** @brief Shift+Tab, L: the page before. */
    RL_MENU_PREV = 7,
    /** @brief Delete: clears a button's binding while one is asked for. */
    RL_MENU_CLEAR = 8,
    /**
     * @brief The compact menu key (setting menu.compact_key) let go alone, X: the settings screen as a compact bar
     * (the focused row alone, over the game) or back to the whole screen.
     */
    RL_MENU_COMPACT = 9
};

/** @brief Why the settings screen closed (rl_menu_host.closed). */
enum rl_menu_next {
    /** @brief Back to the game. */
    RL_MENU_NEXT_RESUME = 0,
    /** @brief Back to the pause sheet that opened it. */
    RL_MENU_NEXT_PAUSE = 1,
    /** @brief Start the game (a screen opened before it starts). */
    RL_MENU_NEXT_START = 2
};

/** @brief A row the host adds (a page of its own, such as Android's GPU driver pages): it shows a title and two lines. */
typedef struct rl_menu_extra {
    /** @brief The page that holds it ("Graphics") and its place there, between the settings' orders. */
    const char *page;
    int32_t order;
    /** @brief What rl_menu_host.action gets. */
    const char *id;
    const char *title, *sub, *sub2;
    /** @brief A pill such as "Next start", or NULL. */
    const char *pill;
    /** @brief Place this interactive row ahead of the Controls binding editor. */
    bool before_bindings;
    void (*activate)(const char *id);
} rl_menu_extra;

/** @brief What the host does for the menu. Any member may be NULL. */
typedef struct rl_menu_host {
    /** @brief The menu changed: draw again (any thread). */
    void (*wake)(void);
    /** @brief Leave game: end the program as a window close would. */
    void (*leave)(void);
    /** @brief Restart the game now (a setting that applies at the next start changed). NULL: no Restart now button. */
    void (*restart)(void);
    /** @brief The screen closed (enum rl_menu_next). */
    void (*closed)(int next);
    /** @brief A host row was chosen (rl_menu_extra.id), or a button: "open_save", "copy_details". */
    void (*action)(const char *id);
    /**
     * @brief The values a string setting can take, such as audio.output's devices or vk.device's GPUs: values and
     * player words, at most max (128 bytes each). Returns the count; 0 shows the setting as plain text.
     */
    uint32_t (*choices)(const char *key, char (*values)[128], char (*labels)[128], uint32_t max);
    /**
     * @brief Whether the host shows key's choices on pages of its own (Android's GPU driver pages): the row then
     * opens them through action(key), and shows the words choices gives for the value now.
     */
    bool (*opens)(const char *key);
    /** @brief Open an HTTPS source link from a bundled license notice. */
    void (*open_url)(const char *url);
} rl_menu_host;

/** @brief Load the packaged aggregate from the host's filesystem; clears the menu's data if the file is absent. */
RL_RUNTIME_API bool rl_menu_load_notices(const char *path);
/** @brief Copy the packaged aggregate from an asset loader; NULL clears it. */
RL_RUNTIME_API bool rl_menu_set_notices(const char *text, size_t len);
/** @brief Whether the menu is reading a notice, so the right stick can scroll only there. */
RL_RUNTIME_API bool rl_menu_reading_notice(void);
/** @brief Current reader visit (0 when browsing anything else). A held scroll may not cross visits. */
RL_RUNTIME_API uint64_t rl_menu_notice_context(void);
/** @brief Tests: read the current license scroll and its laid-out maximum, in layout units. */
RL_RUNTIME_API float rl_menu_test_notice_scroll(float *maximum);

/**
 * @brief Shows the pause sheet's Change disk entry (2 or more disks): count returns the disks and sets the inserted
 * one (1-based); insert swaps disk index (1-based) in. NULL count: no entry.
 */
RL_RUNTIME_API void rl_menu_set_disks(uint32_t (*count)(uint32_t *inserted), void (*insert)(uint32_t index));

/** @brief Sets the host (the pointer must outlive the run). */
RL_RUNTIME_API void rl_menu_set_host(const rl_menu_host *h);
/** @brief Sets the rows the host adds (the array must outlive the run, or until the next call). */
RL_RUNTIME_API void rl_menu_set_extras(const rl_menu_extra *rows, uint32_t count);
/**
 * @brief Which host this is (RL_HOST_DESKTOP, RL_HOST_ANDROID or RL_HOST_IOS from settings.h): settings marked for
 * other hosts do not show. keyboard: shows the keyboard keys in the hints.
 */
/** @brief What the host can do (RL_CAP_* of settings.h): settings that need more do not show. Default: all. */
RL_RUNTIME_API void rl_menu_set_caps(uint32_t caps);
RL_RUNTIME_API void rl_menu_set_host_kind(uint32_t host_bit, bool keyboard);
/** @brief Copy and setting keys for a guest's Picture preview. */
typedef struct rl_menu_picture_preview {
    const char *choice, *secondary, *absent_help, *normal_caption, *expanded_caption;
} rl_menu_picture_preview;

/** @brief Set a guest's Picture page preview (static descriptor), or clear it with NULL. */
RL_RUNTIME_API void rl_menu_set_picture_preview(const rl_menu_picture_preview *preview);
/** @brief Copies the two possible RGB888 inputs for the preview, without retaining guest pointers. */
RL_RUNTIME_API void rl_menu_publish_picture(const uint8_t *normal, uint32_t nw, uint32_t nh,
                                            const uint8_t *expanded, uint32_t ew, uint32_t eh);

/** @brief The game's name and one line (platform and version) from its own data, and its icon (RGBA8 rows) or NULL. */
RL_RUNTIME_API void rl_menu_set_game(const char *name, const char *line, const uint8_t *rgba, uint32_t width,
                                     uint32_t height);
/** @brief The theme: dark or light. */
RL_RUNTIME_API void rl_menu_set_dark(bool dark);
/**
 * @brief The window's size in pixels and its scale: the pixels of one unit of the approved phone mockups (a phone is
 * 1080 units across). 0 picks the desktop scale from the height (0.6 at 1080 lines, at least 0.5).
 */
RL_RUNTIME_API void rl_menu_view(uint32_t width, uint32_t height, float scale);

/** @brief Opens what (enum rl_menu_state); launcher: the game has not started (Start game, no Next start pills). */
RL_RUNTIME_API void rl_menu_open(int what, bool launcher);
/** @brief Resume the game and notify the host once, outside the menu lock. */
RL_RUNTIME_API void rl_menu_resume(void);
/** @brief Dismiss without resuming for a host page handoff or shutdown. */
RL_RUNTIME_API void rl_menu_dismiss(void);
/** @brief What shows (enum rl_menu_state). */
RL_RUNTIME_API int rl_menu_state(void);
RL_RUNTIME_API bool rl_menu_open_settings_page(const char *page);
/** @brief Monotonic nanoseconds excluding time spent in the pause/settings menu. */
RL_RUNTIME_API uint64_t rl_menu_game_clock_ns(void);
/** @brief True when a screen opened before the game started is showing (launcher mode). */
RL_RUNTIME_API bool rl_menu_launcher(void);
/** @brief True while the settings screen shows as the compact bar (RL_MENU_COMPACT). */
RL_RUNTIME_API bool rl_menu_compact(void);

/** @brief Keyboard and controller navigation (enum rl_menu_nav). */
RL_RUNTIME_API void rl_menu_nav(int nav);
/** @brief A pointer or finger in window pixels: phase 0 down, 1 move, 2 up, 3 cancel. */
RL_RUNTIME_API void rl_menu_pointer(int phase, float x, float y);
/** @brief A scroll wheel step (positive: down). */
RL_RUNTIME_API void rl_menu_wheel(float dy);
/** @brief True while the screen asks for a key or button for a control. */
RL_RUNTIME_API bool rl_menu_capturing(void);
/** @brief The input pressed while the screen asks for one: a binding token such as "key:f" or "gamepad:east". */
RL_RUNTIME_API void rl_menu_capture(const char *token);
/** @brief How long a pad button is held to cancel a rebind instead of binding it (rl_menu_capture_held). */
#define RL_MENU_CAPTURE_CANCEL_NS 1000000000ull
/**
 * @brief A pad's back button, released while a control waits for an input: held under RL_MENU_CAPTURE_CANCEL_NS it
 * binds like any button (rl_menu_capture), held longer it cancels, so a pad alone can bind back and still leave.
 */
RL_RUNTIME_API void rl_menu_capture_held(const char *token, uint64_t held_ns);

/**
 * @brief The menu's pixels (premultiplied RGBA8, the window's size) and the rectangle changed since the last call;
 * NULL while closed.
 */
RL_RUNTIME_API const uint8_t *rl_menu_pixels(uint32_t *width, uint32_t *height, int32_t dirty[4]);
RL_RUNTIME_API const uint8_t *rl_menu_pixels_for_vulkan(const char *adapter, uint32_t *width, uint32_t *height,
                                                       int32_t dirty[4]);
/** @brief Waits up to ms while the menu shows and nothing changed; true while it shows (the game stays paused). */
RL_RUNTIME_API bool rl_menu_hold(uint32_t ms);

/** @brief Shows the settings page titled title (a script or test step); false when the game has no such page. */
RL_RUNTIME_API bool rl_menu_show_page(const char *title);
/** @brief Toggles the setting of the console mode switch (F2): false when the game has no console mode. */
RL_RUNTIME_API bool rl_menu_toggle_console_mode(void);

/**
 * @brief A guest that draws its own window picture (a guest layer's own swapchain) registers how to read it back:
 * write the window's picture as the user sees it to path, waiting up to timeout_ms; true when written.
 */
typedef bool (*rl_menu_window_shot_fn)(const char *path, uint32_t timeout_ms);
RL_RUNTIME_API void rl_menu_set_window_shot(rl_menu_window_shot_fn fn);
/**
 * @brief Writes the window's picture as the user sees it (the menu over the game) to path: through the registered
 * function, else from the window's presenter; with no window (a headless run) the shot waits for the guest's next
 * frame (rl_menu_window_shot_frame) and this returns false with rl_menu_window_shot_wanted true. True when written.
 */
RL_RUNTIME_API bool rl_menu_window_shot(const char *path, uint32_t timeout_ms);
/** @brief True while a headless window shot waits for the guest's next frame. */
RL_RUNTIME_API bool rl_menu_window_shot_wanted(void);
/**
 * @brief A guest's frame for a waiting headless window shot (px: w by h pixels, RGBA or BGRA, rows stride bytes
 * apart): fitted into the menu's window size as a window shows it (letterboxed, centred), the menu as it was when the
 * shot was asked for blended over it, and
 * written as the waiting shot's PNG. Does nothing when no shot waits.
 */
RL_RUNTIME_API void rl_menu_window_shot_frame(const uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra);

/** @brief Tests: the current view's title and its rows' titles (at most max, 128 bytes each); returns the count. */
RL_RUNTIME_API uint32_t rl_menu_test_rows(char *title, size_t title_size, char (*rows)[128], uint32_t max);
/**
 * @brief Tests: the Next start pill of the row titled title on the view now: 0 muted (no change waiting), 1 amber (a
 * change waits for the next start), -1 none.
 */
RL_RUNTIME_API int rl_menu_test_next_start(const char *title);
/**
 * @brief Tests: the value text of the row titled title on the view now, copied into value; returns 1 when the row is
 * locked, 0 when not, -1 when there is no such row.
 */
RL_RUNTIME_API int rl_menu_test_row_value(const char *title, char *value, size_t cap);
/** @brief Tests: the focused row's index in the content (-1 when the page list has the focus). */
RL_RUNTIME_API int rl_menu_test_focus(void);
/** @brief Tests: the hint lines the open pause sheet draws under its card (1 or 2; 0 with no keyboard; -1 when it is not open). */
RL_RUNTIME_API int rl_menu_test_pause_hint_lines(void);
/** @brief Tests: what the last drawing of the controls page put where (pixels of the menu's canvas). */
typedef struct rl_menu_controls_info {
    /** @brief 0 when the last drawing had no picture, 1 the wide form (picture left of the rows), 2 the narrow one (picture over them). */
    int layout;
    /** @brief The picture card, and the first binding row. */
    float card[4], first_row[4];
    /** @brief The model drawn (enum rl_pad_model), how many controls are highlighted. */
    int model, highlighted;
    /** @brief The callout: whether there is one, where its line starts (on the control's edge) and ends, the label's box and text. */
    bool callout;
    float line[4], label[4];
    char label_text[96];
    /** @brief The controls' own boxes the line must not start inside of: the highlighted control's. */
    float control[4];
} rl_menu_controls_info;
RL_RUNTIME_API void rl_menu_test_controls(rl_menu_controls_info *info);
/** @brief Tests: how many rows on the open page would draw a right-hand value rather than just a subtitle. */
RL_RUNTIME_API int rl_menu_test_values_at_right(void);
/** @brief Tests: forgets everything. */
RL_RUNTIME_API void rl_menu_reset(void);
/**
 * @brief A row's value shown through a presenter's template, into out (n bytes, always terminated): `{value}` is the
 * value as it is; `{value:<conversion>}` the value as a number through a printf conversion for a double such as `.2f`
 * (`1` shows `1.00`); `{percent}` the value times 100, rounded; `{size}` the guest's picture (rl_frame_picture) times
 * the value, as WIDTHxHEIGHT; `{{` and `}}` are braces. Returns out.
 */
/** @brief Keys and controller buttons that may open the menu (rl_menu_opens_with). */
enum rl_menu_opener {
    RL_MENU_KEY_F1,
    RL_MENU_KEY_INSERT,
    RL_MENU_KEY_ESCAPE,
    RL_MENU_PAD_HOME,
    RL_MENU_PAD_PADDLE_LEFT,
    RL_MENU_PAD_PADDLE_RIGHT,
    RL_MENU_KEY_F12,
};
/**
 * @brief Whether a press of what opens and closes the menu by the settings menu.shortcut and menu.pad_button. Esc
 * opens it only while closed (open, it goes back a page); open says whether the menu is open now.
 */
RL_RUNTIME_API bool rl_menu_opens_with(int what, bool open);
/**
 * @brief Says whether the guest has a full keyboard of its own (a home computer), whose keys F1, Insert and Esc are
 * the game's: then the built-in default of menu.shortcut is `f12` (F12 alone opens the menu), else `f1`. A value the
 * player or the game chose still wins. Declares the runtime settings when they are not yet.
 */
RL_RUNTIME_API void rl_menu_full_keyboard(bool on);
/** @brief The keyboard key that opens the menu now by menu.shortcut, as its label: `F1` or `F12`. */
RL_RUNTIME_API const char *rl_menu_key_shortcut(void);
RL_RUNTIME_API char *rl_menu_format(const char *tmpl, const char *value, char *out, size_t n);

#endif
