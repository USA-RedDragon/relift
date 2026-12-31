/**
 * @file settings.h
 * @brief Run-time settings: a registry of typed, validated keys.
 *
 * Settings come from the layers below, lowest first: the declared default,
 * the game's default (rl_settings_game_defaults), the per-user settings
 * file, a `--relift-settings <file>` JSON file, each
 * `--relift-set key=value` (later wins), and last the key's environment
 * variable when the setting names one. Unknown keys and invalid values warn
 * and are skipped; they never stop a run.
 *
 * The runtime declares its own keys, a guest layer declares the keys of its
 * host services, and a game declares its own from relift.toml. The same
 * validation applies to every layer.
 */
#ifndef RELIFT_SETTINGS_H
#define RELIFT_SETTINGS_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The type of a setting. */
typedef enum rl_setting_type {
    /** @brief true or false. */
    RL_SETTING_BOOL = 0,
    /** @brief A 64-bit integer in [min, max], on a multiple of step from min. */
    RL_SETTING_INT = 1,
    /** @brief A finite double in [min, max], on a multiple of step from min. */
    RL_SETTING_FLOAT = 2,
    /** @brief One of a list of names. */
    RL_SETTING_ENUM = 3,
    /** @brief Any text. */
    RL_SETTING_STRING = 4,
    /** @brief A comma separated list of host inputs, such as "gamepad:south,key:z" (see ports.h). */
    RL_SETTING_BINDING = 5,
    /**
     * @brief A button: the value "press" presses it, and its value is the count of presses since the start (never
     * saved). choices[0], when given, is the word on the button ("Record"). A mod sees each press once with
     * relift_setting_pressed.
     */
    RL_SETTING_ACTION = 6
} rl_setting_type;

/** @brief When a change takes effect. */
typedef enum rl_setting_apply {
    /** @brief Read once at start. */
    RL_APPLY_START = 0,
    /** @brief Read while running. */
    RL_APPLY_LIVE = 1,
    /**
     * @brief Read while running, a change taking effect at a frame boundary: once the guest presented its first
     * frame, a value set (by a settings screen, a launcher, an input script) is held and published at the next
     * rl_settings_frame, so code reading it sees one value for a whole frame. A game's `apply = "live"` settings and
     * live bundled mods are of this kind.
     */
    RL_APPLY_FRAME = 2
} rl_setting_apply;

/** @brief Who a settings screen shows a setting to. */
typedef enum rl_setting_audience {
    /** @brief Every player: on its page of the settings screen. */
    RL_AUDIENCE_PLAYER = 0,
    /** @brief On the settings screen's Advanced page only. */
    RL_AUDIENCE_ADVANCED = 1,
    /** @brief Never on the settings screen: environment, flags and settings files only. */
    RL_AUDIENCE_DEBUG = 2
} rl_setting_audience;

/** @brief Settings classified as fixes must remain in the debug audience. */
typedef enum rl_setting_kind {
    RL_SETTING_CHOICE = 0,
    RL_SETTING_FIX = 1
} rl_setting_kind;

/** @brief Where a value is kept. */
typedef enum rl_setting_scope {
    /** @brief Each game keeps its own value. */
    RL_SCOPE_GAME = 0,
    /** @brief One value for every game on the device, such as the graphics device. */
    RL_SCOPE_DEVICE = 1
} rl_setting_scope;

/** @brief The hosts a settings screen shows a setting on, as bits; 0 is every host. */
enum {
    /** @brief Linux, macOS and Windows. */
    RL_HOST_DESKTOP = 1u << 0,
    /** @brief Android. */
    RL_HOST_ANDROID = 1u << 1,
    /** @brief iOS. */
    RL_HOST_IOS = 1u << 2
};

/**
 * @brief What a host can do that some settings need (rl_setting_def.needs): a setting shows only on a host that has
 * every capability it needs. Hosts say what they have with rl_menu_set_caps; the default is all of them.
 */
enum {
    /** @brief The program picks its window's size. */
    RL_CAP_WINDOW_SIZE = 1u << 0,
    /** @brief The program can take its window fullscreen and back by itself. */
    RL_CAP_FULLSCREEN = 1u << 1,
    /** @brief The program learns when its window loses the focus (and can mute then). */
    RL_CAP_WINDOW_FOCUS = 1u << 2,
    /** @brief The program drives the GPU itself through Vulkan: pacing, clocks, texture compression, the card. */
    RL_CAP_NATIVE_GPU = 1u << 3,
    /** @brief The program may choose a folder on the file system for its saves. */
    RL_CAP_SAVE_FOLDER = 1u << 4,
    RL_CAP_ALL = (1u << 5) - 1
};

/** @brief The declaration of one setting. Every pointer must outlive the run. */
typedef struct rl_setting_def {
    /** @brief The key: lowercase letters, digits, '_' and '.'. */
    const char *key;
    /** @brief The value type. */
    rl_setting_type type;
    /** @brief A short name for a launcher to show. */
    const char *label;
    /** @brief A sentence for a launcher to show. */
    const char *description;
    /** @brief When a change takes effect. */
    rl_setting_apply apply;
    /** @brief An environment variable that overrides every other layer, or NULL. */
    const char *env;
    /** @brief Default of a bool (0 or 1), int or enum (an index into choices). */
    int64_t def_int;
    /** @brief Smallest int. */
    int64_t min_int;
    /** @brief Largest int. */
    int64_t max_int;
    /** @brief Int step from min_int, 0 for any. */
    int64_t step_int;
    /** @brief Default float. */
    double def_float;
    /** @brief Smallest float. */
    double min_float;
    /** @brief Largest float. */
    double max_float;
    /** @brief Float step from min_float, 0 for any. */
    double step_float;
    /** @brief Default string or binding, NULL for empty. */
    const char *def_str;
    /** @brief The names of an enum. */
    const char *const *choices;
    /** @brief The number of names in choices. */
    uint32_t nchoices;
    /** @brief Who a settings screen shows it to. */
    rl_setting_audience audience;
    /** @brief The settings screen's page that holds it (its title, such as "Graphics"), or NULL. */
    const char *page;
    /** @brief Its place on the page, smallest first. */
    int32_t order;
    /** @brief RL_HOST_* bits of the hosts that show it; 0 is every host. */
    uint32_t hosts;
    /** @brief RL_CAP_* bits the host must have to show it; 0 needs none. */
    uint32_t needs;
    /** @brief Where its value is kept. */
    rl_setting_scope scope;
    /** @brief One short line in player words under the label, or NULL. */
    const char *help;
    /** @brief The player words of each choice of an enum (nchoices of them), or NULL. */
    const char *const *choice_labels;
    /** @brief One short line for each choice of an enum (nchoices of them, NULL entries for none), or NULL. */
    const char *const *choice_help;
    const char *slider_min_label;
    const char *slider_max_label;
    /**
     * @brief The guests whose games show it on the settings screen, comma separated ids as rl_report_info("guest")
     * names them ("switch"), or NULL for every guest: a setting only some guests act on (the shader math of the
     * guests that translate GPU programs) shows only in their games.
     */
    const char *guests;
    /**
     * @brief The heading a settings screen shows it under on its page (such as "Input recording"), or NULL: rows of
     * one section sit together in order, the heading above the first.
     */
    const char *section;
    /**
     * @brief The bundled mod that owns it, or NULL: a mod's own row, shown on the settings screen only while the
     * setting `mod.<owner>` is on. Its value is the game's, read live by the mod's hooks.
     */
    const char *owner;
    /**
     * @brief `<setting key>=<value>`, or NULL: shown on the settings screen only while that setting's value (as
     * rl_setting_text gives it: a choice's name, true or false, a number) is the one named.
     */
    const char *shown_when;
    /**
     * @brief Conditions, `;` separated, each `<setting key>=<value>` or `<setting key>!=<value>`, or NULL: while one
     * holds the settings screen draws the row locked (it takes no input) and shows the matching locked_note in place
     * of its value.
     */
    const char *locked_when;
    /** @brief The words a locked row shows, `;` separated like locked_when's conditions (the first holding one's). */
    const char *locked_note;
    /**
     * @brief How a number row's value reads, or NULL: digits then a unit, "0.0x" for one decimal and an x, "0.00"
     * for two decimals, "0" for a whole number plus any text after the last digit.
     */
    const char *number_format;
    /** @brief Whether this is a player choice or a debug-only fix. */
    rl_setting_kind kind;
    /** @brief This choice is saved for one game only; no all-games default or restart prompt. */
    bool game_only;
} rl_setting_def;

/** @brief The result of setting a key. */
typedef enum rl_setting_status {
    /** @brief The value was valid and is now set. */
    RL_SETTING_OK = 0,
    /** @brief No setting has this key; a warning was logged. */
    RL_SETTING_UNKNOWN = 1,
    /** @brief The value does not fit the type or range; a warning was logged. */
    RL_SETTING_INVALID = 2
} rl_setting_status;

/**
 * @brief Declares settings. A def already declared (the same pointer) is
 * skipped. Returns the number declared, or -1 and logs when a key repeats a
 * different def, the registry is full or a def is malformed (the whole call
 * then declares nothing).
 */
RL_RUNTIME_API int rl_settings_declare(const rl_setting_def *defs, size_t n);

/** @brief Choices of the runtime's `video` setting, as rl_setting_enum returns them. */
enum { RL_VIDEO_AUTO, RL_VIDEO_SDL3, RL_VIDEO_HEADLESS, RL_VIDEO_NONE, RL_VIDEO_OFFSCREEN };

/**
 * @brief Declares the settings of the runtime core: `video` (the window
 * backend, environment RELIFT_VIDEO). Safe to call again.
 */
RL_RUNTIME_API void rl_settings_declare_runtime(void);

/** @brief Opts a monochrome display into the shared Screen colors choice before rl_settings_args. */
RL_RUNTIME_API void rl_settings_declare_monochrome(void);

/** @brief The guest's four original colors or neutral grays, light to dark (0x00RRGGBB). Read once per frame. */
RL_RUNTIME_API const uint32_t *rl_monochrome_palette(const uint32_t original[4]);

/**
 * @brief Gives the game's defaults: pairs holds n key and value texts (2n pointers), each replacing the declared
 * default of a runtime setting for this game, as a game repo's `[defaults]` of relift.toml asks. A player's value (the
 * settings file, a flag, the environment) still wins, and returning a key to its default (rl_settings_save with NULL)
 * returns it to the game's. A key not declared yet takes its default when it is declared; a value that does not fit
 * the key's type warns and is ignored, as is any default of a key binding. Returns the number held.
 */
RL_RUNTIME_API int rl_settings_game_defaults(const char *const *pairs, size_t n);

/**
 * @brief Places runtime setting key on the game's settings page (page, under section or none, at order), as a game
 * repo's `[places]` of relift.toml asks: the row shows there instead of on relift's own page, with the game's label
 * and description when given (NULL or empty keeps relift's). A key not declared yet moves when it is declared. 0 when
 * held, -1 when not.
 */
RL_RUNTIME_API int rl_settings_place(const char *key, const char *page, const char *section, int32_t order,
                                     const char *label, const char *description);
/**
 * @brief The game's words for the choices of enum setting key, placed by rl_settings_place before (a `[places]`
 * table's `choice_labels`): labels[i] shows for its choice i, NULL or empty keeps relift's for that one. n must be
 * the enum's choice count when the key is declared, else the labels are ignored with a warning. 0 when held, -1 when
 * key has no placement.
 */
RL_RUNTIME_API int rl_settings_place_choice_labels(const char *key, const char *const *labels, size_t n);

/** @brief Set up for a weak laptop: the preset of the action video.weak_laptop (presets.c), applied now. */
RL_RUNTIME_API void rl_presets_weak_laptop(void);
/** @brief Watches the presets' actions (once; rl_settings_declare_runtime calls it). */
RL_RUNTIME_API void rl_presets_start(void);

/**
 * @brief The frame boundary: publishes every RL_APPLY_FRAME value set since the last call, and from now on holds such
 * values until the next call. The core calls it when the guest presents a frame (rl_frame_presented), on the guest
 * thread that presents. Returns the number of values published.
 */
RL_RUNTIME_API uint32_t rl_settings_frame(void);

/** @brief Sets key from text, as a --relift-set would. Warns on failure. */
RL_RUNTIME_API rl_setting_status rl_settings_set(const char *key, const char *value);

/**
 * @brief Sets key's hardware-profile value (relift/hwprofile.h) from text; NULL clears it. It is used only while
 * nothing else sets key (the environment, a settings file, a flag, the player): it stands in for the built-in default.
 */
RL_RUNTIME_API rl_setting_status rl_settings_profile(const char *key, const char *value);

/** @brief Where the value key has now comes from. */
typedef enum rl_setting_origin {
    RL_SETTING_FROM_NOWHERE,
    RL_SETTING_FROM_DEFAULT,
    RL_SETTING_FROM_PROFILE,
    RL_SETTING_FROM_SET,
    RL_SETTING_FROM_ENV,
} rl_setting_origin;

/** @brief Where key's value comes from: its environment variable, a set value, the hardware profile, its default. */
RL_RUNTIME_API rl_setting_origin rl_settings_origin(const char *key);

/**
 * @brief The settings file a run writes back to: the last `--relift-settings` file (a launcher's), else the per-user
 * settings file. False when there is neither.
 */
RL_RUNTIME_API bool rl_settings_file(char *out, size_t size);

/**
 * @brief Sets key as rl_settings_set does and writes the value into rl_settings_file, keeping every other entry of
 * the file. A NULL value returns the key to its default and removes it from the file. False when the key is unknown,
 * the value is invalid or the file cannot be written (the value is then set but not saved).
 */
RL_RUNTIME_API bool rl_settings_save(const char *key, const char *value);

/**
 * @brief Applies a flat JSON object (key to bool, number or string; null
 * skipped). Returns the number of values applied, or -1 and logs when the
 * text is not such an object.
 */
RL_RUNTIME_API int rl_settings_load_json(const char *text, const char *origin);

/** @brief Reads path and applies it as rl_settings_load_json does; -1 when it cannot be read. */
RL_RUNTIME_API int rl_settings_load_file(const char *path);

/**
 * @brief Applies the settings flags of a command line: every
 * `--relift-settings <file>` (or `=file`) in order, then every
 * `--relift-set <key=value>` (or `=key=value`) in order, so a --relift-set
 * beats a file wherever they stand. A flag without a value warns. Returns the
 * number of values applied.
 */
RL_RUNTIME_API int rl_settings_args(int argc, char *const *argv);

/** @brief Resolve a declared integer from the environment and CLI before loading game files.
 * Uses the current registry value as the fallback. Call before startup settings load when
 * the integer selects the identity of the game whose settings are to be loaded. */
RL_RUNTIME_API int64_t rl_settings_read_cli_int(const char *key, int argc, char *const *argv);

/**
 * @brief Reads one opt-in boolean at startup without modifying the registry or applying
 * other settings. Uses the settings-file and CLI precedence of rl_settings_args;
 * absent or invalid values leave the lower-priority value (or fallback) intact.
 * Call before other threads start mutating settings.
 */
RL_RUNTIME_API bool rl_settings_read_start_bool(const char *key, int argc, char *const *argv, bool fallback);

/** @brief Most mods a run can list. */
#define RL_SETTINGS_MODS_MAX 256u
/**
 * @brief The ordered mod list: the `mods` array of each settings file (user
 * file first, then each --relift-settings in order), then every
 * `--relift-mods <path>` flag in order. Later wins. The runtime only
 * collects the paths.
 */
RL_RUNTIME_API size_t rl_settings_mod_count(void);
/** @brief The path of mod `index`, or NULL past the end. */
RL_RUNTIME_API const char *rl_settings_mod(size_t index);

/** @brief Forgets every value set so far, and every declaration (tests). */
RL_RUNTIME_API void rl_settings_reset(void);

/** @brief The value of a bool; false when the key is not a declared bool. */
RL_RUNTIME_API bool rl_setting_bool(const char *key);
/** @brief The value of an int; 0 when the key is not a declared int. */
RL_RUNTIME_API int64_t rl_setting_int(const char *key);
/** @brief The value of a float; 0 when the key is not a declared float. */
RL_RUNTIME_API double rl_setting_float(const char *key);
/** @brief The index into choices of an enum; 0 when the key is not a declared enum. */
RL_RUNTIME_API uint32_t rl_setting_enum(const char *key);
/** @brief A live enum availability callback. Runs under the settings lock; it must not call settings APIs. */
typedef bool (*rl_choice_filter_fn)(uint32_t choice, void *user);
/** @brief Registers or clears an enum's live filter. Explicitly configured values are not rewritten. */
RL_RUNTIME_API bool rl_settings_set_choice_filter(const char *key, rl_choice_filter_fn fn, void *user);
/** @brief Whether an enum choice exists and its live filter, if present, accepts it. */
RL_RUNTIME_API bool rl_setting_choice_available(const char *key, uint32_t choice);
/** @brief An enum's live built-in default. Runs under the settings lock; it must not call settings APIs. */
typedef uint32_t (*rl_default_resolver_fn)(void *user);
/** @brief Registers or clears an enum's live default. Higher setting layers win and cells are not live reads. */
RL_RUNTIME_API bool rl_settings_set_default_resolver(const char *key, rl_default_resolver_fn fn, void *user);
/**
 * @brief True when the environment variable of setting key is set to a value the setting does not accept; err then
 * holds the reason (for an enum, the values allowed).
 */
RL_RUNTIME_API bool rl_setting_env_error(const char *key, char *err, size_t errsz);
/** @brief The index of the choice named name of the enum key; -1 when key is not a declared enum or has no such choice. */
RL_RUNTIME_API int64_t rl_setting_choice(const char *key, const char *name);
/**
 * @brief The text of a string; "" when the key is not a declared string. The
 * pointer stays valid until the key is set again.
 */
RL_RUNTIME_API const char *rl_setting_str(const char *key);
/**
 * @brief The host inputs of a key binding, as the text of the list; "" when
 * the key is not a declared binding or has no value. Valid like rl_setting_str.
 * The setting `bind.<port id>.<control id>` of every declared control is a
 * key binding and rebinds that control when set.
 */
RL_RUNTIME_API const char *rl_setting_binding(const char *key);
/**
 * @brief The cell of a bool, int, float or enum setting: a word that always holds its effective value (the int, the
 * enum's index, 0 or 1, or the bits of the double), stored again on every change. Readers load it with a relaxed atomic
 * load and no lock, so a caller may look the cell up once and read it on every run of hot code. The cell of a key that
 * is not a declared setting of the type holds 0. Valid until rl_settings_reset.
 */
RL_RUNTIME_API const uint64_t *rl_setting_cell(const char *key, rl_setting_type type);

/** @brief One call site's hold on a setting's cell (rl_setting_cached); zero-initialize it, usually static. */
typedef struct rl_setting_cache {
    const uint64_t *cell;
    uint64_t gen;
} rl_setting_cache;

/**
 * @brief A bool, int or enum setting's effective value for hot code: the first call (and the first after
 * rl_settings_reset) looks the setting up by name and keeps its cell in c, later ones read the cell with no lock and no
 * lookup. Values set through the settings (rl_settings_set, a settings screen, the frame boundary) are seen at once; an
 * environment variable is read when the cell is first taken, not again.
 */
RL_RUNTIME_API uint64_t rl_setting_cached(const char *key, rl_setting_type type, rl_setting_cache *c);

/** @brief How many times a setting was looked up by name since the start: for tests that hot paths do none. */
RL_RUNTIME_API uint64_t rl_settings_lookups(void);

/** @brief Writes every declared setting's effective value to out, one `key = value (default|env|set)` line each. */
RL_RUNTIME_API void rl_settings_dump(FILE *out);

/**
 * @brief Writes the schema of every declared setting as JSON into buf: an
 * array of objects with key, type, label, description, apply, default and the
 * type's range or choices. Returns the length the text needs (more than size
 * means it was cut), without the terminating NUL.
 */
RL_RUNTIME_API size_t rl_settings_schema_json(char *buf, size_t size);

/** @brief The host systems of rl_settings_dir_for. */
typedef enum rl_dir_os {
    /** @brief XDG data home, else ~/.local/share. */
    RL_DIR_XDG = 0,
    /** @brief ~/Library/Application Support. */
    RL_DIR_MACOS = 1,
    /** @brief %APPDATA%. */
    RL_DIR_WINDOWS = 2,
    RL_DIR_WINDOWS_LOCAL = 3
} rl_dir_os;

RL_RUNTIME_API bool rl_settings_dir_for(char *out, size_t size, rl_dir_os os, const char *app, const char *home,
                                        const char *xdg_data, const char *appdata);
/** @brief rl_settings_dir_for on the host, reading the environment. */
RL_RUNTIME_API bool rl_settings_user_dir(char *out, size_t size, const char *app);
RL_RUNTIME_API bool rl_settings_local_user_dir(char *out, size_t size, const char *app);

/**
 * @brief Names the app for the per-user folder. With a name, a run with no
 * launcher reads <user dir>/settings.json before the flags and keeps its
 * saves under <user dir>/save unless the save folder is set. Without one the
 * runtime touches no per-user folder.
 */
RL_RUNTIME_API void rl_settings_set_app(const char *app);
/** @brief The name from rl_settings_set_app, or NULL. */
RL_RUNTIME_API const char *rl_settings_app(void);
/** @brief Writes the path of the app's per-user settings file; false without an app name or a base. */
RL_RUNTIME_API bool rl_settings_user_file(char *out, size_t size);

#define RL_RENDER_MATCH_WINDOW (-1)
RL_RUNTIME_API void rl_render_window_size_set(uint32_t width, uint32_t height);
RL_RUNTIME_API uint32_t rl_render_window_lines(void);

/**
 * @brief The video.render_resolution setting: the height in lines the player chose, 0 for the console's own size.
 * Which sizes exist is the game's own fact, so a guest turns the number into its lever through its own list
 * (rl_render_sizes_register): a guest with a fixed list picks the offered size at or below it.
 */
RL_RUNTIME_API uint32_t rl_render_resolution_lines(void);

/** @brief One size a game offers for its picture. */
typedef struct rl_render_size {
    /** @brief Its height in lines; this is what video.render_resolution stores. */
    uint32_t lines;
    /** @brief What the settings screen shows, such as "1440 lines (console)". Static. */
    const char *label;
    /** @brief True for the size the console itself uses (the default); the first entry. */
    bool console;
} rl_render_size;

/**
 * @brief Fills out with the sizes the running game offers in the current console mode, console size first, largest to
 * smallest; returns the count (at most max). A guest sets it with rl_render_sizes_register. Zero means the game has no
 * known list, and the settings screen shows no render resolution row.
 */
typedef size_t (*rl_render_sizes_fn)(rl_render_size *out, size_t max);

/** @brief Registers the guest's list, or NULL for none. */
RL_RUNTIME_API void rl_render_sizes_register(rl_render_sizes_fn fn);

/** @brief The sizes the running game offers now; 0 when it has no list (see rl_render_sizes_fn). */
RL_RUNTIME_API size_t rl_render_sizes(rl_render_size *out, size_t max);

/**
 * @brief Names the game for its own settings file. On desktops every game shares the app's per-user folder, so a run
 * with a game id reads two files: <user dir>/settings.json (the all-games layer, also where settings kept once per
 * computer live) and then <user dir>/games/<id>/settings.json (this game's own, which wins). On Android and iOS each
 * game is its own app, so there is one file and no all-games layer. Call before rl_settings_args.
 */
RL_RUNTIME_API void rl_settings_set_game(const char *id);
/** @brief The isolated settings id for game-only choices. Call before rl_settings_args; NULL clears it. */
void rl_settings_set_game_only_id(const char *id);
/**
 * @brief A game id from a cartridge header's id bytes: prefix, then the runs of letters and digits in code joined by
 * '-' (other bytes split runs). False when code has no letter or digit (the header names no id).
 */
RL_RUNTIME_API bool rl_settings_make_game_id(char *out, size_t size, const char *prefix, const uint8_t *code,
                                             size_t len);
/** @brief The id from rl_settings_set_game, or NULL. */
RL_RUNTIME_API const char *rl_settings_game(void);
/** @brief The path of this game's own settings file (the app's file where there is no all-games layer). */
RL_RUNTIME_API bool rl_settings_game_file(char *out, size_t size);
/** @brief The path of the all-games file; false where there is no all-games layer. */
RL_RUNTIME_API bool rl_settings_all_file(char *out, size_t size);
/** @brief Saves key (NULL for its default) in the all-games layer; rl_settings_save where there is none. */
RL_RUNTIME_API bool rl_settings_save_all(const char *key, const char *val);
/** @brief Tests: 1 acts as a desktop (an all-games layer), 0 as Android or iOS (none), -1 as built. */
RL_RUNTIME_API void rl_settings_test_all_layer(int on);

/** @brief The program's arguments as rl_settings_args got them (for starting the program again), or 0 and NULL. */
RL_RUNTIME_API void rl_settings_argv(int *argc, char *const **argv);

/** @brief Heard after a setting changes (set or saved), on the thread that changed it, with no lock held. */
typedef void (*rl_settings_watcher)(void *user, const char *key);
/** @brief Adds a watcher (at most 8); 0, or -1 when full. */
RL_RUNTIME_API int rl_settings_watch(rl_settings_watcher fn, void *user);

/** @brief The number of declared settings. */
RL_RUNTIME_API size_t rl_settings_count(void);
/** @brief The declaration of the index-th setting in declaration order, or NULL. */
RL_RUNTIME_API const rl_setting_def *rl_settings_def_at(size_t index);
/** @brief The declaration of key, or NULL. */
RL_RUNTIME_API const rl_setting_def *rl_settings_def(const char *key);

/** @brief Count declarations that expose fixes to players, and describe them in why when size is nonzero. */
RL_RUNTIME_API size_t rl_settings_check_rules(char *why, size_t size);

/** @brief Where a setting's value comes from. */
typedef enum rl_setting_source {
    RL_SOURCE_DEFAULT = 0,
    RL_SOURCE_ALL_GAMES = 1,
    RL_SOURCE_GAME = 2,
    RL_SOURCE_ENV = 3
} rl_setting_source;
/** @brief Where key's value comes from now. */
RL_RUNTIME_API rl_setting_source rl_setting_source_of(const char *key);
/**
 * @brief key's value as settings text (true, 42, 0.5, a choice name, a string), from the layers at or below layer
 * (RL_SOURCE_ENV for the value in use, RL_SOURCE_ALL_GAMES for what "Same as all games" would give); false for an
 * unknown key.
 */
RL_RUNTIME_API bool rl_setting_text(const char *key, rl_setting_source layer, char *out, size_t size);

/** @brief Whether the game declares a valid default for this setting. */
RL_RUNTIME_API bool rl_setting_has_game_default(const char *key);

#endif
