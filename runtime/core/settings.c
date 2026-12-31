/**
 * @file settings.c
 * @brief The settings registry: declaration, typed validation, layered
 * values, the JSON file reader, the command-line flags, the schema writer
 * and the per-user folder.
 */
#include <relift/input.h>
#include <relift/mouse.h>
#include <relift/override.h>
#include <relift/settings.h>
#include <relift/upscale.h>
#include <relift/ports.h>

#include "aa_policy.h"
#include "core.h"
#include "driver_cache.h"
#include "place.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#include <errno.h>
#include <math.h>
#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#endif
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief The value of one setting. */
typedef struct value {
    bool set;
    int64_t i;
    double f;
    char *s;
} value;

/** @brief A declared setting and its value. */
typedef struct slot {
    const rl_setting_def *def;
    /** @brief The declaration as declared, when def is a copy that a placement moved (rl_settings_place). */
    const rl_setting_def *orig;
    value val;
    /** @brief The all-games layer's value (desktop), below val. */
    value allval;
    /** @brief The hardware profile's value (rl_settings_profile): below the game's default, above relift's. */
    value prof;
    value envval;
    char *env_text;
    bool env_warned;
    /** @brief The effective value's bits for rl_setting_cell: the int, or the double's bits. Stored under the lock. */
    uint64_t cell;
    /** @brief The game's default (rl_settings_game_defaults), which replaces the declared one when set. */
    value gdef;
    /** @brief An RL_APPLY_FRAME value set since the last frame boundary, published by rl_settings_frame. */
    value pending;
    /** @brief Whether pending holds a value to publish (an unset one returns the key to its default). */
    bool has_pending;
    /** @brief The pending value goes into the all-games layer. */
    bool pending_all;
    rl_choice_filter_fn filter;
    void *filter_user;
    rl_default_resolver_fn resolver;
    void *resolver_user;
} slot;

/** @brief Most game defaults a run can hold. */
#define GAME_DEFAULTS_MAX 64u

/** @brief A game default by text, kept until its key is declared. */
typedef struct game_default {
    char *key;
    char *val;
} game_default;

#if defined(_WIN32)
#define RL_SETTINGS_SEP "\\"
#else
#define RL_SETTINGS_SEP "/"
#endif

static const char *const g_apply_choices[] = { "Apply" };
static const char *const g_save_choices[] = { "Save" };
static const char *const g_restart_choices[] = { "Restart" };
static const char *const g_quit_choices[] = { "Quit" };
static const char *const g_video_choices[] = { "auto", "sdl3", "headless", "none", "offscreen" };
static const char *const g_present_choices[] = { "auto", "fifo", "relaxed", "latest_ready", "mailbox", "immediate" };
static const char *const g_frame_generation_method_choices[] = { "auto", "fsr3", "dlssg", "adreno", "fsr4" };
static const char *const g_frame_generation_method_labels[] = { "Auto", "FSR 3 Frame Generation", "DLSS Frame Generation", "Snapdragon frame extrapolation", "FSR 4 Frame Generation" };
static const char *const g_anisotropy_choices[] = { "0", "2", "4", "8", "16" };
static const char *const g_anisotropy_labels[] = { "Game default", "2x", "4x", "8x", "16x" };
static const char *const g_sharpening_choices[] = { "off", "cas", "rcas" };
static const char *const g_sharpening_labels[] = { "Off", "AMD CAS", "AMD RCAS" };
static const char *const g_hdr_choices[] = { "off", "hdr10" };
static const char *const g_hdr_labels[] = { "Off", "HDR10" };
static const char *const g_aa_choices[] = { "off", "fxaa", "smaa", "cmaa2", "taa", "dlaa", "fsr2", "fsr3",
                                            "msaa2x", "msaa4x", "msaa8x", "smaa_t2x", "ssaa15", "ssaa2", "ssaa4" };
static const char *const g_colour_vision_choices[] = { "off", "protan", "deutan", "tritan" };
static const char *const g_fps_choices[] = { "off", "rate", "time", "graph" };
static const char *const g_fps_corner_choices[] = { "top_right", "top_left", "bottom_right", "bottom_left" };
static const char *const g_grade_choices[] = { "off", "warm", "cool" };
static const char *const g_aa_quality_choices[] = { "low", "medium", "high", "ultra" };
static const char *const g_filter_choices[] = { "default", "integer", "nearest", "sharp_bilinear" };
static const char *const g_gpu_math_choices[] = { "exact", "native" };
static const char *const g_gpu_breadcrumb_choices[] = { "auto", "on", "off" };
static const char *const g_gpu_hold_choices[] = { "auto", "off", "peak", "standard" };
static const char *const g_ui_gpu_hold_labels[] = { "Auto", "Off", "Peak", "Standard" };
static const char *const g_panel_choices[] = { "auto", "always", "never" };
static const char *const g_upscale_quality_choices[] = {
    "game", "native", "quality", "balanced", "performance", "ultra_performance",
};
static const char *const g_upscale_quality_labels[] = { "Game default", "Native (100%)", "Quality (67%)", "Balanced (58%)", "Performance (50%)", "Ultra performance (33%)" };
static const char *const g_dlss_model_choices[] = {
    "auto", "k", "m", "l", "default", "e", "f", "j", "transformer", "cnn",
};
static const char *const g_dlss_model_labels[] = {
    "Automatic", "Transformer K", "Transformer M", "Transformer L", "Library default",
    "CNN E", "CNN F", "Transformer J", "Transformer by quality", "CNN (less memory)",
};
static const char *const g_upscaler_choices[] = {
    "auto", "game", "off", "nearest", "bilinear", "sharp_bilinear", "lanczos", "fsr1", "fsr2", "fsr3", "taa", "dlss",
    "fsr4", "xess", "nis", "sgsr", "sgsr2", "asr", "metalfx-spatial", "metalfx-temporal", "smaa_t2x",
};

const char *rl_settings_upscale_caption(uint32_t choice)
{
    const rl_setting_def *def = rl_settings_def("picture.upscaler");
    if (!def || choice >= def->nchoices)
        return "unknown";
    const char *label = def->choice_labels && def->choice_labels[choice] ? def->choice_labels[choice] : def->choices[choice];
    if (choice == RL_UPSCALE_DLSS || choice == RL_UPSCALE_FSR2 || choice == RL_UPSCALE_FSR3 ||
        choice == RL_UPSCALE_FSR4 || choice == RL_UPSCALE_XESS) {
        const char *method = strchr(label, ' ');
        if (method)
            return method + 1;
    }
    return label;
}

uint32_t rl_settings_choice_at(const char *key, uint32_t position)
{
    static const uint32_t order[] = {
        RL_UPSCALE_AUTO, RL_UPSCALE_DLSS, RL_UPSCALE_FSR3, RL_UPSCALE_FSR2, RL_UPSCALE_TAA,
        RL_UPSCALE_GAME, RL_UPSCALE_FSR1, RL_UPSCALE_LANCZOS, RL_UPSCALE_SHARP_BILINEAR,
        RL_UPSCALE_BILINEAR, RL_UPSCALE_NEAREST, RL_UPSCALE_OFF,
    };
    if (position < sizeof order / sizeof order[0] && !strcmp(key, "picture.upscaler"))
        return order[position];
    return position;
}

static const char *const g_ui_video_present_mode_labels[] = {
    "Automatic",
    "On",
    "Adaptive",
    "On, lowest delay",
    "Fast, no tearing",
    "Off",
};
static const char *const g_ui_video_present_mode_help[] = {
    "On, or the fastest way without tearing on a second screen",
    "Wait for the screen to refresh, no tearing",
    "A late picture shows at once. May tear without variable refresh",
    "Wait for the refresh, but skip pictures a newer one has passed",
    "The newest picture at each refresh, where the screen has it",
    "Show every picture at once. May tear",
};
static const char *const g_ui_gpu_math_labels[] = { "Exact", "Fast" };
static const char *const g_ui_gpu_math_help[] = {
    "The same picture as the console",
    "Faster on most GPUs. The picture may differ slightly from the console's",
};
static const char *const g_ui_picture_upscaler_labels[] = {
    "Automatic",
    "The game's own",
    "Off",
    "Nearest neighbor",
    "Bilinear",
    "Sharp bilinear",
    "Lanczos",
    "AMD FSR 1 (EASU + RCAS)",
    "AMD FSR 2",
    "AMD FSR 3",
    "relift TAA",
    "NVIDIA DLSS",
    "AMD FSR 4",
    "Intel XeSS",
    "NVIDIA Image Scaling",
    "Snapdragon GSR 1",
    "Snapdragon GSR 2",
    "Arm ASR",
    "Apple MetalFX Spatial",
    "Apple MetalFX Temporal",
    "SMAA T2x",
};
static const char *const g_ui_picture_upscaler_help[] = {
    "Picks a method the game and GPU support",
    "Uses the game's original scaling",
    "Leaves the picture at the size the game draws",
    "Keeps hard pixel edges, even at uneven sizes",
    "Blends nearby pixels for a softer picture",
    "Blends only where enlarged pixels meet",
    "Preserves fine lines but can add halos",
    "Finds and sharpens edges in a single picture",
    "Combines recent frames to reduce shimmer",
    "Uses motion and earlier frames to sharpen moving detail",
    "Blends recent frames to steady edges with less GPU work",
    "Uses AI and motion to rebuild detail",
    "Needs AMD's library beside the program; runs FSR 2 without it",
    "Needs Intel's library beside the program; runs FSR 2 without it",
    "Enlarges the picture quickly up to twice its size. Uses Lanczos for larger sizes",
    "Quick, for any GPU. Sharpens edges while it enlarges",
    "Snapdragon Game Super Resolution 2 uses motion and depth",
    "Uses depth and motion from the game to restore detail",
    "Enlarges each picture on supported Apple devices",
    "Uses earlier frames to restore detail on supported Apple devices",
    "Blends edges from two frames to reduce shimmer",
};
static const char *const g_ui_picture_aa_labels[] = { "Off", "FXAA 3.11", "SMAA 1x", "Intel CMAA2", "relift TAA", "NVIDIA DLAA", "AMD FSR 2 Native AA", "AMD FSR 3 Native AA",
    "Forced MSAA 2x", "Forced MSAA 4x", "Forced MSAA 8x", "SMAA T2x",
    "Supersampling 1.5x", "Supersampling 2x", "Supersampling 4x" };
static const char *const g_ui_picture_aa_help[] = {
    "Skips extra smoothing of jagged edges",
    "Quickly softens jagged edges",
    "Smooths jagged edges while keeping fine lines clear",
    "Smooths edges without blurring fine detail",
    "Smooths edges using recent frames without enlarging the picture",
    "Smooths edges with DLSS without enlarging the picture",
    "Smooths edges with FSR 2 without enlarging the picture",
    "Smooths edges with FSR 3 without enlarging the picture",
    "Smooths edges in supported GameCube games. Takes effect after restart",
    "Smooths more edges in supported GameCube games. Takes effect after restart",
    "Smooths the most edges in supported GameCube games. Takes effect after restart",
    "Blends edges from two frames to reduce shimmer",
    "Draws parts of the 3D picture at 1.5 times the size, then shrinks them to smooth edges",
    "Draws parts of the 3D picture at twice the size, then shrinks them to smooth edges",
    "Draws parts of the 3D picture at four times the size, then shrinks them to smooth edges",
};
static const char *const g_ui_picture_colour_vision_labels[] = { "Off", "Protan (red-green)", "Deutan (red-green)",
                                                                  "Tritan (blue-yellow)" };
static const char *const g_ui_fps_labels[] = { "Off", "Rate", "Rate and frame time", "Graph and parts" };
static const char *const g_ui_fps_help[] = {
    "No counter",
    "The frames per second",
    "Adds the frame time and its slowest 1%",
    "Adds the last four seconds of frame times and where the time goes",
};
static const char *const g_ui_fps_corner_labels[] = { "Top right", "Top left", "Bottom right", "Bottom left" };
static const char *const g_ui_picture_grade_labels[] = { "Off", "Warm", "Cool" };
static const char *const g_ui_picture_aa_quality_labels[] = { "Low", "Medium", "High", "Ultra" };
static const char *const g_ui_picture_filter_labels[] = {
    "Automatic",
    "Integer scaling",
    "Nearest neighbor",
    "Sharp bilinear",
};
static const char *const g_ui_picture_filter_help[] = {
    "Keeps the picture's shape and stays sharp at whole-number sizes",
    "Keeps pixels evenly sized and adds borders if needed",
    "Fills the window without blurring, but some pixels may be wider",
    "Fills the window by blending the edges of enlarged pixels",
};
static const char *const g_ui_text_entry_panel_labels[] = { "Automatic", "Always", "Never" };

static const char *const g_frame_limit_choices[] = { "off", "30", "60", "120" };
static const char *const g_frame_limit_labels[] = { "No limit", "30 fps", "60 fps", "120 fps" };
static const char *const g_frame_generation_choices[] = { "off", "auto", "2x" };
static const char *const g_frame_generation_labels[] = { "Off", "Automatic", "2x" };
static const char *const g_frame_generation_help[] = {
    "Shows only the frames the game draws",
    "Adds a frame whenever the screen would repeat one",
    "Adds one frame between each pair the game draws",
};
static const char *const g_window_size_choices[] = { "auto", "1280x720", "1600x900", "1920x1080", "2560x1440" };
static const char *const g_window_size_labels[] = { "Automatic", "1280 x 720", "1600 x 900", "1920 x 1080",
                                                    "2560 x 1440" };

static const char *const g_menu_shortcut_choices[] = { "f1", "f1_insert", "f1_insert_escape", "f12" };
static const char *const g_menu_shortcut_labels[] = { "F1 only", "Insert or F1", "Insert, F1 or Esc", "F12 only" };
static const char *const g_menu_pad_choices[] = { "home", "none", "paddle_left", "paddle_right" };
static const char *const g_menu_pad_labels[] = { "Home", "None", "Back left", "Back right" };

#define SCREENFX_STRENGTH_MIN 0
#define SCREENFX_STRENGTH_MAX 100
#define SCREENFX_STRENGTH_STEP 5
#define SCREENFX_STRENGTH_DEFAULT 100

static const rl_setting_def g_runtime_defs[] = {
    {
        .key = RL_PLACE_KEY,
        .type = RL_SETTING_ENUM,
        .label = "CPU role placement",
        .description = "Off keeps the normal render-core reservation. Affinity moves guest, replay and present threads "
                       "to the faster allowed CPUs on Linux and Android; uclamp asks the scheduler for a utilization "
                       "floor. Hint enables Android performance hints; all requests all available arms.",
        .apply = RL_APPLY_START,
        .env = "RELIFT_CPU_PLACEMENT",
        .def_int = 0,
        .choices = (const char *const[]){"off", "affinity", "uclamp", "hint", "all"},
        .nchoices = 5,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "menu.shortcut",
        .type = RL_SETTING_ENUM,
        .label = "Menu shortcut",
        .description = "Which keys open and close relift's menu while the game runs: F1; Insert too, and Esc too as a PC "
                       "game's pause menu (while the menu is open Esc still goes back a page or closes it); or F12 alone, "
                       "the default of a computer whose own keyboard has F1, Insert and Esc",
        .apply = RL_APPLY_LIVE,
        .choices = g_menu_shortcut_choices,
        .nchoices = 4,
        .choice_labels = g_menu_shortcut_labels,
        .page = "Controls",
        .order = 130,
        .hosts = RL_HOST_DESKTOP,
        .help = "Which keys open and close this menu",
    },
    {
        .key = "menu.pad_button",
        .type = RL_SETTING_ENUM,
        .label = "Controller menu button",
        .description = "Which of the controller's buttons opens and closes relift's menu, so that no keyboard is needed: "
                       "Home, or one of the back buttons of a pad that has them; none leaves all of them to the game",
        .apply = RL_APPLY_LIVE,
        .choices = g_menu_pad_choices,
        .nchoices = 4,
        .choice_labels = g_menu_pad_labels,
        .page = "Controls",
        .order = 140,
        .hosts = RL_HOST_DESKTOP,
        .help = "Which controller button opens and closes this menu",
    },
    {
        .key = "menu.launch",
        .type = RL_SETTING_BOOL,
        .label = "Open the settings screen first",
        .description = "Opens the settings screen as the window opens, before the game shows anything, with Start game "
                       "to go on: the game icon's Settings entry on a desktop and the Game settings shortcut on "
                       "Android start the program with it. A next-start setting changed there starts the program again",
        .env = "RELIFT_MENU_LAUNCH",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "menu.script",
        .type = RL_SETTING_STRING,
        .label = "Settings screen script",
        .description = "Drives the window's settings screen by time, for tests and screenshots: comma separated "
                       "<ms>:<step> after the window opens, steps open (the pause sheet), settings, f1, f2, f11, up, "
                       "down, left, right, accept, back, next, prev, page=<title>, dark, light, quit and shot=<file.png> (what "
                       "the window shows). Empty: off",
        .env = "RELIFT_MENU_SCRIPT",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "control.socket",
        .type = RL_SETTING_STRING,
        .label = "Control socket",
        .description = "Starts the control bridge: a local socket (a Unix socket on Linux, macOS and Android; a pipe name on \
Windows) that a tool reads the game's published values from, as newline-delimited JSON (docs/reference/control.md). The \
folder must be yours and closed to others. Empty: off",
        .env = "RELIFT_CONTROL",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "video.frame_limit",
        .type = RL_SETTING_ENUM,
        .label = "Frame limit",
        .description = "The most pictures a second the game hands the window: off, 30, 60 or 120. The game waits for "
                       "its turn when it would hand more, so a fast guest does not run ahead of the limit",
        .env = "RELIFT_FRAME_LIMIT",
        .apply = RL_APPLY_LIVE,
        .def_int = 2,
        .choices = g_frame_limit_choices,
        .nchoices = 4,
        .page = "Graphics",
        .order = 21,
        .help = "Never draw more pictures per second than this",
        .choice_labels = g_frame_limit_labels,
    },
    {
        .key = "video.frame_generation",
        .type = RL_SETTING_ENUM,
        .label = "Frame multiplier",
        .description = "Frames the window shows between two of the game's own, made from the depth and motion the "
                       "game's frame handed relift's upscaler (its motion vectors, or the camera's motion from depth): "
                       "off; auto or 2x, a frame made half-way between each two of the game's (AMD FidelityFX Frame "
                       "Interpolation). The game's own frames are shown unchanged "
                       "and the game keeps its own rate; frames without motion (menus, movies, loading screens, games "
                       "without an upscaler) get no made frames",
        .env = "RELIFT_FRAME_GENERATION",
        .apply = RL_APPLY_LIVE,
        .choices = g_frame_generation_choices,
        .nchoices = 3,
        .page = "Graphics",
        .order = 7,
        .help = "Adds frames between the game's own for smoother motion",
        .choice_labels = g_frame_generation_labels,
        .choice_help = g_frame_generation_help,
    },
    {
        .key = "video.window_size",
        .needs = RL_CAP_WINDOW_SIZE,
        .type = RL_SETTING_ENUM,
        .label = "Window size",
        .description = "The size the game's window opens at on a desktop, in screen points; auto is the size the game "
                       "asks for. A window the player resizes keeps its new size until the next start",
        .env = "RELIFT_WINDOW_SIZE",
        .choices = g_window_size_choices,
        .nchoices = 5,
        .page = "Graphics",
        .order = 35,
        .hosts = RL_HOST_DESKTOP,
        .help = "The size the window opens at",
        .choice_labels = g_window_size_labels,
    },
    {
        .key = "audio.volume",
        .type = RL_SETTING_INT,
        .label = "Volume",
        .description = "This game's volume in percent, applied to its sound before the host's own volume",
        .env = "RELIFT_VOLUME",
        .apply = RL_APPLY_LIVE,
        .def_int = 100,
        .min_int = 0,
        .max_int = 100,
        .step_int = 1,
        .page = "Sound",
        .order = 10,
        .help = "This game's volume",
    },
    {
        .key = "audio.output",
        .type = RL_SETTING_STRING,
        .label = "Output",
        .description = "The name of the sound device the game plays on; empty is the system's default device, which "
                       "follows the system when it changes",
        .env = "RELIFT_AUDIO_OUTPUT",
        .apply = RL_APPLY_LIVE,
        .page = "Sound",
        .order = 20,
        .help = "Where the sound plays",
    },
    {
        .key = "audio.mute_background",
        .needs = RL_CAP_WINDOW_FOCUS,
        .type = RL_SETTING_BOOL,
        .label = "Mute in the background",
        .description = "Silences the game while another window has the focus",
        .apply = RL_APPLY_LIVE,
        .def_int = 1,
        .page = "Sound",
        .order = 30,
        .hosts = RL_HOST_DESKTOP,
        .help = "When another window is in front",
    },
    {
        .key = "audio.pad_volume",
        .type = RL_SETTING_INT,
        .label = "Controller speaker volume",
        .description = "How loud the controller's own speaker plays the sounds a game sends it, in percent of the sound's "
                       "level; 0 turns the speaker off",
        .env = "RELIFT_PAD_VOLUME",
        .apply = RL_APPLY_LIVE,
        .def_int = 100,
        .min_int = 0,
        .max_int = 200,
        .step_int = 5,
        .page = "Sound",
        .order = 40,
        .help = "How loud the controller's speaker plays",
    },
    {
        .key = "audio.pad_sync",
        .type = RL_SETTING_INT,
        .label = "Controller sync",
        .description = "Lines up the sounds that play on both the controller and the game's output, in milliseconds: "
                       "above 0 the controller waits, below 0 the game's output waits",
        .env = "RELIFT_PAD_SYNC",
        .apply = RL_APPLY_LIVE,
        .def_int = 0,
        .min_int = -200,
        .max_int = 200,
        .step_int = 5,
        .page = "Sound",
        .order = 50,
        .help = "Lines up the controller with the game's output",
    },
    {
        .key = "audio.pad_output",
        .type = RL_SETTING_STRING,
        .label = "Controller sound device",
        .description = "Part of the name of the sound device of the controller that plays the game's sounds and HD "
                       "haptics; empty is the first controller whose sound card the host finds",
        .env = "RELIFT_PAD_OUTPUT",
        .audience = RL_AUDIENCE_ADVANCED,
    },
    {
        .key = "audio.source_trace",
        .type = RL_SETTING_BOOL,
        .label = "Sound class trace",
        .description = "Logs each sound a voice starts that a game classes for the controller's speaker, with its id "
                       "and class, to check the game's classes",
        .env = "RELIFT_AUDIO_SOURCE_TRACE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "input.rumble_strength",
        .type = RL_SETTING_INT,
        .label = "Vibration strength",
        .description = "Scales the game's vibration on every controller, in percent",
        .env = "RELIFT_RUMBLE_STRENGTH",
        .apply = RL_APPLY_LIVE,
        .def_int = 100,
        .min_int = 25,
        .max_int = 200,
        .step_int = 5,
        .page = "Controls",
        .order = 70,
        .help = "How strong the vibration is",
    },
    {
        .key = "video",
        .type = RL_SETTING_ENUM,
        .label = "Window backend",
        .description = "auto opens SDL3 when it is built in and a display exists; sdl3 skips the display check; "
                       "headless (or none) opens no window; offscreen opens one window without a display (a headless "
                       "Vulkan surface), so the presenter and its pacing run in headless runs and tests",
        .env = "RELIFT_VIDEO",
        .choices = g_video_choices,
        .nchoices = 5,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "language",
        .type = RL_SETTING_STRING,
        .label = "Game name language",
        .description = "The language of the game's window title: a language name such as AmericanEnglish or French, "
                       "or a locale such as ja or fr_CA. Empty follows the host's language",
        .env = "RELIFT_LANGUAGE",
        .page = "Console",
        .order = 30,
        .hosts = RL_HOST_DESKTOP,
        .help = "The language of the game's name in the window title",
        .guests = "switch",
    },
    {
        .key = "video.present_mode",
        .type = RL_SETTING_ENUM,
        .label = "Vertical sync",
        .description = "How the host shows a finished frame. auto: fifo for the game's own window, mailbox where the "
                       "surface has it for windows on other displays. fifo: at the display's next refresh. relaxed: "
                       "at once when the frame is late (a variable refresh display shows it as it arrives; a fixed "
                       "one may tear). latest_ready: fifo that drops queued frames a newer one has passed. mailbox: "
                       "the newest frame at each refresh. immediate: at once, may tear. A mode the surface lacks "
                       "falls back to auto",
        .env = "RELIFT_PRESENT_MODE",
        .apply = RL_APPLY_LIVE,
        .choices = g_present_choices,
        .nchoices = 6,
        .page = "Graphics",
        .order = 20,
        .help = "How a finished picture reaches the screen",
        .choice_labels = g_ui_video_present_mode_labels,
        .choice_help = g_ui_video_present_mode_help,
        .section = "Motion and timing",
    },
    {
        .key = "video.frame_cap",
        .type = RL_SETTING_INT,
        .label = "Frame rate cap",
        .description = "The rate, in frames a second, of the display a guest paces its frames to (its vsync timeline \
and swapchains, for a guest layer that has them). 60 is the console's and the default. A game made for 60 frames a second runs its \
game logic too fast at another rate: raise it only with a mod that makes the game follow the measured frame time",
        .env = "RELIFT_FRAME_CAP",
        .def_int = 60,
        .min_int = 20,
        .max_int = 480,
        .audience = RL_AUDIENCE_DEBUG,
        .kind = RL_SETTING_FIX,
        .help = "Raise it only with a mod made for a faster rate",
    },
    {
        .key = "video.frame_pacing",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_BOOL,
        .label = "Frame pacing",
        .description = "When each frame is shown. Off: as soon as it is ready. On: at an even interval, the frames' "
                       "average, for less stutter at up to one frame of delay",
        .env = "RELIFT_FRAME_PACING",
        .def_int = 0,
        .apply = RL_APPLY_LIVE,
        .page = "Graphics",
        .order = 22,
        .hosts = RL_HOST_DESKTOP,
        .help = "When each frame is shown",
    },
    {
        .key = "video.save_pipeline_list",
        .type = RL_SETTING_ACTION,
        .label = "Save my pipeline list",
        .description = "Helps remove first-load stutter for everyone: saves the pipelines your play built (their keys: "
                       "shader hashes and draw state, no game data) with a report as a zip in Downloads, to send to the "
                       "game's maintainers. Nothing is uploaded for you",
        .choices = g_save_choices,
        .nchoices = 1,
        .page = "Graphics",
        .order = 52,
        .hosts = RL_HOST_DESKTOP,
        .help = "Save the pipelines your play built, to share",
    },
    {
        .key = "app.restart",
        .type = RL_SETTING_ACTION,
        .label = "Restart",
        .description = "Starts the game again from the beginning, as closing and opening it would. Save your progress "
                       "first. The settings screen asks for a second press before it restarts",
        .choices = g_restart_choices,
        .nchoices = 1,
        .page = "Console",
        .order = 900,
        .hosts = RL_HOST_DESKTOP,
        .help = "Starts the game again. Save your progress first",
    },
    {
        .key = "app.quit",
        .type = RL_SETTING_ACTION,
        .label = "Quit",
        .description = "Ends the game, as closing its window would. Save your progress first. The settings screen asks "
                       "for a second press before it quits",
        .choices = g_quit_choices,
        .nchoices = 1,
        .page = "Console",
        .order = 910,
        .hosts = RL_HOST_DESKTOP,
        .help = "Ends the game. Save your progress first",
    },
    {
        .key = "video.weak_laptop",
        .type = RL_SETTING_ACTION,
        .label = "Set up for a weak laptop",
        .description = "For integrated graphics: the game's smallest render size with its own upscaler, the plain "
                       "window scale without sharpening, no edge smoothing, and handheld mode, which applies after a "
                       "restart. Shown on integrated graphics only",
        .choices = g_apply_choices,
        .nchoices = 1,
        .page = "Graphics",
        .order = 51,
        .hosts = RL_HOST_DESKTOP,
        .help = "The lightest settings at once",
    },
    {
        .key = "video.present_trace",
        .type = RL_SETTING_STRING,
        .label = "Present trace",
        .description = "A file to write a line to for each frame the core presenter shows: when the guest handed the "
                       "frame over, when it was queued to the display and when the display showed it (nanoseconds of "
                       "the host clock), where the device can wait for presents. Empty: off",
        .env = "RELIFT_PRESENT_TRACE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "video.fullscreen",
        .needs = RL_CAP_FULLSCREEN,
        .type = RL_SETTING_BOOL,
        .label = "Fullscreen",
        .description = "Open the game's window fullscreen. A compositor applies variable refresh (adaptive sync) only "
                       "to fullscreen windows, so frames that miss the display's refresh show as soon as they are "
                       "ready there. Off: a normal window",
        .env = "RELIFT_FULLSCREEN",
        .apply = RL_APPLY_LIVE,
        .def_int = 0,
        .page = "Graphics",
        .order = 30,
        .hosts = RL_HOST_DESKTOP,
        .help = "Lets supported screens match the game's frame rate",
        .section = "Display and rendering",
    },
    {
        .key = "video.fullscreen_display",
        .needs = RL_CAP_FULLSCREEN,
        .type = RL_SETTING_STRING,
        .label = "Fullscreen monitor",
        .description = "The display Fullscreen, F11 and Alt+Enter use, by its name; empty: the display the window is on",
        .apply = RL_APPLY_LIVE,
        .page = "Graphics",
        .order = 31,
        .hosts = RL_HOST_DESKTOP,
        .help = "Chooses which screen to use in fullscreen",
    },
    {
        .key = "video.gpu_driver",
        .type = RL_SETTING_STRING,
        .label = "GPU driver",
        .description = "Android: system uses the device's Vulkan driver; the name of an installed driver package "
                       "(a meta.json and its library under the app's gpu_drivers folder) loads that driver instead",
        .env = "RELIFT_GPU_DRIVER",
        .def_str = "system",
        .page = "Graphics",
        .order = 30,
        .hosts = RL_HOST_ANDROID,
        .help = "Uses the device's built-in graphics driver or one you added",
        .section = "Display and rendering",
    },
    {
        .key = "gpu.math",
        .type = RL_SETTING_ENUM,
        .label = "Shader math",
        .description = "exact gives the console GPU's float results bit for "
                       "bit; native uses this GPU's own "
                       "multiply-add, special functions and denormal handling, "
                       "which is faster on GPUs that are not "
                       "NVIDIA's and changes the picture from the console's. "
                       "Games that translate shaders read the tables of "
                       "the mode chosen",
        .env = "RELIFT_GPU_MATH",
        .choices = g_gpu_math_choices,
        .nchoices = 2,
        .page = "Graphics",
        .order = 40,
        .help = "Trades a closer match to the original picture for speed",
        .choice_labels = g_ui_gpu_math_labels,
        .choice_help = g_ui_gpu_math_help,
        .guests = "switch",
    },
    {
        .key = "gpu.clock_floor",
        .type = RL_SETTING_BOOL,
        .label = "Minimum GPU speed",
        .description = "Android: keeps the GPU clock up while a frame's work runs, so the GPU does not clock down "
                       "between frames and stretch the next one: steadier frame times, more battery. Through "
                       "VK_QCOM_queue_perf_hint on Qualcomm's driver, else an ADPF performance hint session told each "
                       "frame's work time against 60 frames a second. Other hosts: no effect",
        .env = "RELIFT_GPU_CLOCK_FLOOR",
        .def_int = 1,
        .page = "Graphics",
        .order = 47,
        .hosts = RL_HOST_ANDROID,
        .help = "Keeps the GPU from slowing down mid-game",
    },
    {
        .key = "display.second_screen_black",
        .type = RL_SETTING_BOOL,
        .label = "Black second screen",
        .description = "Covers a supported spare Android display with black while the game is visible. "
                       "A game using its own second screen takes precedence.",
        .def_int = 0,
        .page = "Graphics",
        .order = 49,
        .hosts = RL_HOST_ANDROID,
        .help = "Covers a supported spare display with black",
    },
    {
        .key = "gpu.clock_hold",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_ENUM,
        .label = "GPU clock hold",
        .description = "Linux with an AMD GPU: asks the driver for a stable power state while the game runs, so the "
                       "GPU clock does not drop in the gaps between frames. auto holds the peak on a handheld's own "
                       "APU while its power level is automatic; off leaves the driver's clocks; peak and standard "
                       "hold that state on any AMD GPU, whatever its power level. It costs power. Other GPUs and "
                       "hosts: no effect",
        .env = "RELIFT_GPU_CLOCK_HOLD",
        .choices = g_gpu_hold_choices,
        .nchoices = 4,
        .page = "Graphics",
        .order = 48,
        .hosts = RL_HOST_DESKTOP,
        .audience = RL_AUDIENCE_ADVANCED,
        .help = "Keeps an AMD GPU's clock up",
        .choice_labels = g_ui_gpu_hold_labels,
    },
    {
        .key = "gpu.compress_textures",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_BOOL,
        .label = "Compress large textures",
        .description = "Keeps the game's large compressed textures (ASTC) at 8 bits a texel in the GPU's memory instead of "
                       "32, on a GPU that cannot sample them as they are (desktop NVIDIA and AMD): each is decoded, then "
                       "re-encoded as BC3 on the GPU, a quarter of the memory. The encoding is lossy: textures look a "
                       "little softer and blockier, so it is off unless the game runs out of video memory. A GPU that "
                       "samples ASTC itself keeps every texture exact and ignores it. Takes effect for textures made after "
                       "the change, at start",
        .env = "RELIFT_GPU_COMPRESS_TEXTURES",
        .def_int = 0,
        .apply = RL_APPLY_START,
        .page = "Graphics",
        .order = 49,
        .hosts = RL_HOST_DESKTOP,
        .audience = RL_AUDIENCE_ADVANCED,
        .help = "Uses a quarter of the video memory for big textures, at a small cost in sharpness",
    },
    {
        .key = "video.low_latency",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_BOOL,
        .label = "Low latency",
        .description = "Marks each present for the GPU driver so it can pace the frame: NVIDIA Reflex "
                       "(VK_NV_low_latency2) on NVIDIA, AMD Anti-Lag (VK_AMD_anti_lag) on AMD, where the driver has "
                       "the extension; elsewhere no effect. It paces the presenter, so a game that runs far ahead of "
                       "it gains less. At start",
        .env = "RELIFT_LOW_LATENCY",
        .page = "Graphics",
        .order = 23,
        .hosts = RL_HOST_DESKTOP,
        .help = "Shortens the time from your input to the picture",
    },
    {
        .key = "picture.upscale_lod_bias",
        .type = RL_SETTING_BOOL,
        .label = "Texture detail",
        .description = "When a temporal upscaler (FSR 2, FSR 3 or DLSS) is chosen and the game draws at a smaller size "
                       "than the console, adds a texture detail bias to the samplers the game biases below zero, "
                       "log2 of the share over the 3/4 the game was made for (DLSS one step finer), so the upscaler "
                       "has the output's detail to work from. Games whose GPU layer makes the samplers, at start; takes effect for samplers made "
                       "after the change",
        .env = "RELIFT_UPSCALE_LOD_BIAS",
        .def_int = 1,
        .page = "Graphics",
        .order = 9,
        .help = "Keeps textures sharp when the game draws smaller",
    },
    {
        .key = "video.auto_resolution",
        .type = RL_SETTING_BOOL,
        .label = "Auto render resolution",
        .description = "Steps the render resolution one size at a time in the first minutes of play toward what this PC "
                       "holds at its frame rate cap: smaller where frames are missed and the GPU is the cause, larger "
                       "with room to spare. At most two steps, never up after down. Needs a game that offers sizes and "
                       "a layer that reports its GPU time (a GPU layer with gpu.profile on)",
        .env = "RELIFT_AUTO_RESOLUTION",
        .page = "Graphics",
        .order = 46,
        .help = "Adjusts picture detail to keep the game running smoothly",
    },
    {
        .key = "video.render_resolution",
        .type = RL_SETTING_INT,
        .label = "Render resolution",
        .description = "The height in lines the game draws at. 0 keeps the console size. -1 (Match window) chooses the smallest \
offered size that covers the fitted 16:9 picture, up to the console size. It overrides automatic tuning, not \
display scaling. Games without a size list hide this setting.",
        .env = "RELIFT_RENDER_RESOLUTION",
        .def_int = 0,
        .min_int = RL_RENDER_MATCH_WINDOW,
        .max_int = 4320,
        .apply = RL_APPLY_START,
        .page = "Graphics",
        .order = 46,
        .help = "How sharp the game draws its picture",
    },
    {
        .key = "gpu.profile",
        .type = RL_SETTING_BOOL,
        .label = "GPU profile",
        .description = "Times the GPU work of every batch with timestamps: render passes, dispatches, copies, clears, "
                       "uploads and the layer's own work (the present copy, the upscaler), plus the time between "
                       "batches and the presenter's own GPU work, and logs a ranking every 5 seconds. Each timestamp "
                       "waits for the work before it, so the game runs slower while it is on. Off: no timestamps",
        .env = "RELIFT_GPU_PROFILE",
        .def_int = 0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "gpu.breadcrumbs",
        .type = RL_SETTING_ENUM,
        .label = "GPU breadcrumbs",
        .description = "NVN guests: writes one marker into a host buffer after each draw and dispatch, so a lost or hung \
GPU's stop report names the draws it had started and not finished. auto turns it on for AMD GPUs, where the marker is \
native and costs about 80 ns a draw, and off elsewhere (an NVIDIA driver pays about 0.2 us a draw); on and off force it",
        .env = "RELIFT_GPU_BREADCRUMBS",
        .choices = g_gpu_breadcrumb_choices,
        .nchoices = 3,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "gpu.profile_memory",
        .type = RL_SETTING_BOOL,
        .label = "GPU memory report",
        .description = "With the GPU profile on, every report interval also logs which memory each timed pass and \
dispatch binds and uses (loads, stores, atomics), where that memory lives (host memory over the bus, a device mirror, \
device-local, placed), the GPU time split by it, the transfers and full-readback fallbacks, and per pool the GPU reads \
and writes against the CPU pages written. Needs gpu.profile; off: no accounting",
        .env = "RELIFT_GPU_PROFILE_MEMORY",
        .def_int = 0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "video.frame_generation_method",
        .type = RL_SETTING_ENUM,
        .label = "Frame generation",
        .apply = RL_APPLY_LIVE,
        .description = "Chooses how extra frames are made",
        .env = "RELIFT_FRAME_GENERATION_METHOD",
        .choices = g_frame_generation_method_choices,
        .choice_labels = g_frame_generation_method_labels,
        .choice_help = (const char *const[]){ "Uses motion from the game to fill gaps between frames",
                                             "Uses motion from the game to draw frames between existing ones",
                                             "Uses NVIDIA hardware to draw extra frames",
                                             "Predicts the next frame on a Snapdragon GPU",
                                             "Uses motion from the game to draw frames between existing ones" },
        .nchoices = 5,
        .page = "Graphics",
        .order = 3,
        .help = "Chooses how extra frames are made",
    },
    {
        .key = "video.anisotropy",
        .type = RL_SETTING_ENUM,
        .label = "Anisotropic filtering",
        .apply = RL_APPLY_START,
        .description = "Keeps surfaces clearer when viewed at an angle",
        .env = "RELIFT_ANISOTROPY",
        .choices = g_anisotropy_choices,
        .choice_labels = g_anisotropy_labels,
        .choice_help = (const char *const[]){
            "Leaves angled surfaces as the game draws them",
            "Sharpens slightly angled surfaces",
            "Keeps more detail on sloping surfaces",
            "Keeps distant floors and roads clearer",
            "Keeps the most detail at steep viewing angles",
        },
        .nchoices = 5,
        .page = "Graphics",
        .order = 47,
        .help = "Keeps surfaces clearer when viewed at an angle",
    },
    {
        .key = "picture.sharpening",
        .type = RL_SETTING_ENUM,
        .label = "Sharpening",
        .apply = RL_APPLY_LIVE,
        .description = "Sharpen the final picture independently of the upscaler",
        .env = "RELIFT_SHARPENING",
        .choices = g_sharpening_choices,
        .choice_labels = g_sharpening_labels,
        .choice_help = (const char *const[]){
            "Leaves the picture as it is",
            "Makes fine details stand out",
            "Sharpens edges while limiting noise",
        },
        .nchoices = 3,
        .page = "Graphics",
        .order = 10,
        .help = "Sharpen the final picture independently of the upscaler",
    },
    {
        .key = "picture.sharpness",
        .type = RL_SETTING_INT,
        .label = "Sharpening strength",
        .apply = RL_APPLY_LIVE,
        .description = "Sets how much sharpening to add to the finished picture",
        .env = "RELIFT_SHARPNESS",
        .def_int = 50,
        .min_int = 0,
        .max_int = 100,
        .page = "Graphics",
        .order = 11,
        .help = "Sets how much sharpening to add to the finished picture",
        .locked_when = "picture.sharpening=off",
        .locked_note = "Choose a sharpening method first.",
    },
    {
        .key = "picture.hdr",
        .type = RL_SETTING_ENUM,
        .label = "HDR output",
        .apply = RL_APPLY_START,
        .description = "Expand SDR highlights on HDR10 displays. Unsupported displays stay in SDR",
        .env = "RELIFT_HDR",
        .choices = g_hdr_choices,
        .choice_labels = g_hdr_labels,
        .nchoices = 2,
        .page = "Picture",
        .order = 70,
        .help = "Expand SDR highlights on HDR10 displays. Unsupported displays stay in SDR",
    },
    {
        .key = "picture.hdr_peak",
        .type = RL_SETTING_INT,
        .label = "HDR peak brightness",
        .apply = RL_APPLY_START,
        .description = "Peak display brightness in nits",
        .env = "RELIFT_HDR_PEAK",
        .def_int = 1000,
        .min_int = 400,
        .max_int = 4000,
        .page = "Picture",
        .order = 71,
        .help = "Peak display brightness in nits",
    },
    {
        .key = "picture.hdr_paper_white",
        .type = RL_SETTING_INT,
        .label = "HDR paper white",
        .apply = RL_APPLY_START,
        .description = "Brightness of diffuse white in nits",
        .env = "RELIFT_HDR_PAPER_WHITE",
        .def_int = 203,
        .min_int = 80,
        .max_int = 400,
        .page = "Picture",
        .order = 72,
        .help = "Brightness of diffuse white in nits",
    },
    {
        .key = "picture.aa",
        .type = RL_SETTING_ENUM,
        .label = "Anti-aliasing",
        .apply = RL_APPLY_LIVE,
        .description = "FXAA 3.11, SMAA 1x and Intel CMAA2 smooth the final picture. TAA, NVIDIA "
                       "DLAA and AMD FSR 2 or 3 Native AA replace in-frame upscaling and request native resolution. "
                       "They need depth and motion from the game",
        .choices = g_aa_choices,
        .nchoices = sizeof g_aa_choices / sizeof g_aa_choices[0],
        .page = "Graphics",
        .order = 2,
        .help = "Smooths jagged edges",
        .choice_labels = g_ui_picture_aa_labels,
        .choice_help = g_ui_picture_aa_help,
    },
    {
        .key = "picture.colour_vision",
        .type = RL_SETTING_ENUM,
        .label = "Color vision correction",
        .apply = RL_APPLY_LIVE,
        .description = "Recolors the picture the window shows for red-green (protan, deutan) or blue-yellow (tritan) color \
vision deficiency, keeping luminance and grays. Anything but off changes the picture from the console's",
        .choices = g_colour_vision_choices,
        .nchoices = 4,
        .page = "Picture",
        .order = 55,
        .help = "Recolors the picture for color vision deficiency",
        .choice_labels = g_ui_picture_colour_vision_labels,
    },
    {
        .key = "overlay.fps",
        .type = RL_SETTING_ENUM,
        .label = "FPS counter",
        .apply = RL_APPLY_LIVE,
        .description = "A card in a corner of the window with the frame rate and, from the next levels, the frame time \
with its slowest 1%, the last four seconds of frame times and where the time goes. Drawn over the picture by the \
runtime, for every game; it is not in screenshots of the game",
        .choices = g_fps_choices,
        .nchoices = 4,
        .page = "Picture",
        .order = 90,
        .help = "Show frame rate or frame times",
        .choice_labels = g_ui_fps_labels,
        .choice_help = g_ui_fps_help,
    },
    {
        .key = "overlay.fps_corner",
        .type = RL_SETTING_ENUM,
        .label = "FPS counter corner",
        .apply = RL_APPLY_LIVE,
        .description = "The corner of the window the FPS counter's card sits in",
        .choices = g_fps_corner_choices,
        .nchoices = 4,
        .page = "Picture",
        .order = 91,
        .help = "Where the FPS counter sits",
        .choice_labels = g_ui_fps_corner_labels,
    },
    {
        .key = "overlay.fps_resolution",
        .type = RL_SETTING_BOOL,
        .label = "FPS counter resolution lines",
        .apply = RL_APPLY_LIVE,
        .description = "Adds the size the 3D is drawn at, what upscales it and the size it gives to the FPS counter's \
card, as the last frame drew them (for games whose layer reports them)",
        .page = "Picture",
        .order = 92,
        .help = "Adds the 3D size and the upscaler to the counter",
    },
    {
        .key = "picture.grade",
        .type = RL_SETTING_ENUM,
        .label = "Color grade",
        .apply = RL_APPLY_LIVE,
        .description = "A color grade over the picture the window shows: warm or cool tints (a game's own looks come \
from its mods). Anything but off changes the picture from the console's",
        .choices = g_grade_choices,
        .nchoices = 3,
        .page = "Picture",
        .order = 57,
        .help = "Adjust the picture's tones",
        .choice_labels = g_ui_picture_grade_labels,
    },
#if RL_HAVE_SCREENFX
    {
        .key = "picture.screen_shader",
        .type = RL_SETTING_STRING,
        .label = "ScreenFX preset",
        .description = "Optional ScreenFX preset for the picture before overlays. Empty disables it; "
                       "relift:<name> selects a bundled preset, otherwise use an absolute shader or preset path "
                       "or a path under relift's screen-shaders data folder",
        .env = "RELIFT_SCREEN_SHADER",
        .apply = RL_APPLY_LIVE,
        .audience = RL_AUDIENCE_DEBUG,
        .help = "Changes the game picture without affecting menus or counters",
    },
    {
        .key = "picture.screen_shader_strength",
        .type = RL_SETTING_INT,
        .label = "Strength",
        .description = "How much of the ScreenFX effect to blend with the original picture, as a percentage",
        .apply = RL_APPLY_LIVE,
        .audience = RL_AUDIENCE_DEBUG,
        .def_int = SCREENFX_STRENGTH_DEFAULT,
        .min_int = SCREENFX_STRENGTH_MIN,
        .max_int = SCREENFX_STRENGTH_MAX,
        .step_int = SCREENFX_STRENGTH_STEP,
        .help = "Blend the effect with the original picture",
    },
#endif
    {
        .key = "picture.aa_quality",
        .type = RL_SETTING_ENUM,
        .label = "SMAA quality",
        .apply = RL_APPLY_LIVE,
        .description = "SMAA's preset: higher finds longer and diagonal edges and costs more GPU time. With smaa on it "
                       "changes the picture from the console's",
        .def_int = 2,
        .choices = g_aa_quality_choices,
        .nchoices = 4,
        .page = "Graphics",
        .order = 6,
        .help = "Higher quality smooths more edges but can slow the game down",
        .choice_labels = g_ui_picture_aa_quality_labels,
        .choice_help = (const char *const[]){ "Smooths short edges with the least GPU work",
                                             "Looks farther along edges to smooth longer lines",
                                             "Finds long and diagonal edges",
                                             "Searches the farthest for long and diagonal edges" },
        .locked_when = "picture.aa!=smaa",
        .locked_note = "Choose SMAA 1x under Anti-aliasing first.",
    },
    {
        .key = "picture.filter",
        .type = RL_SETTING_ENUM,
        .label = "Screen fit",
        .apply = RL_APPLY_LIVE,
        .description = "How windows scale and sample the picture. default: fill the window with the picture's shape "
                       "kept (bars only for what is left over), or whole multiples where a setting such as "
                       "video.nds_integer_scale asks, "
                       "nearest at whole multiples, sharp_bilinear above 2x when the scale is not whole, bilinear below 2x. integer: whole "
                       "multiples only, sharp. nearest: fill the window, sharp uneven pixels. sharp_bilinear: fill "
                       "the window with even pixels whose edges blend over one screen pixel. Anything but nearest "
                       "sampling changes the picture from the console's",
        .env = "RELIFT_PICTURE_FILTER",
        .choices = g_filter_choices,
        .nchoices = 4,
        .page = "Graphics",
        .order = 4,
        .help = "How the picture fills the window",
        .choice_labels = g_ui_picture_filter_labels,
        .choice_help = g_ui_picture_filter_help,
    },
    {
        .key = "picture.upscaler",
        .type = RL_SETTING_ENUM,
        .label = "Upscaling",
        .apply = RL_APPLY_LIVE,
        .description = "Inside the frame, before the game's UI, auto uses the game's own upscaler if it can run. "
                       "Otherwise, auto chooses by GPU: taa on integrated and mobile GPUs; fsr3 on discrete AMD "
                       "GPUs, with fsr2 then taa as fallbacks; and on other discrete GPUs dlss where it runs, "
                       "else fsr2 then taa. For Vulkan windows without an in-frame upscaler, auto uses fsr1 "
                       "when the picture grows; game uses only the game's own; off copies the "
                       "picture at its render size; "
                       "nearest, bilinear, sharp_bilinear and lanczos are relift's; fsr1 is AMD FSR 1 (EASU and "
                       "RCAS); fsr2 and fsr3 are AMD FSR 2 and the FSR 3 upscaler, temporal, where the game gives "
                       "depth and motion vectors, else FSR 1; taa is relift's plain temporal upscaler, else "
                       "bilinear; dlss is NVIDIA DLSS, temporal, on an NVIDIA GPU with the driver's NGX library and "
                       "NVIDIA's DLSS library beside the program, else fsr2; fsr4 and xess are AMD's and Intel's libraries beside the program (relift ships neither), else fsr2; nis is NVIDIA Image Scaling, spatial, 1x to 2x (larger sizes use lanczos); sgsr is Qualcomm's Snapdragon Game Super Resolution 1, spatial. "
                       "asr opts into Arm ASR Balanced with in-frame depth and motion on Vulkan GPUs with 16-bit shader support; "
                       "falls back to FSR 2 without that support and uses FSR 1 without temporal inputs. Every choice but game changes the "
                       "picture from the console's",
        .env = "RELIFT_UPSCALER",
        .choices = g_upscaler_choices,
        .nchoices = 21,
        .page = "Graphics",
        .order = 1,
        .help = "Makes the game's picture bigger and sharper",
        .choice_labels = g_ui_picture_upscaler_labels,
        .choice_help = g_ui_picture_upscaler_help,
    },
    {
        .key = "picture.upscale_quality",
        .type = RL_SETTING_ENUM,
        .label = "Upscale quality",
        .apply = RL_APPLY_LIVE,
        .description = "The size a temporal upscaler (dlss, fsr2, fsr3, taa) has a game draw at, for games whose "
                       "render size relift sets: game keeps the game's own; native draws at the output size (DLAA); "
                       "quality 67%, balanced 58%, performance 50% and ultra_performance 33% of each side",
        .env = "RELIFT_UPSCALE_QUALITY",
        .choices = g_upscale_quality_choices,
        .nchoices = 6,
        .choice_labels = g_upscale_quality_labels,
        .choice_help = (const char *const[]){
            "Uses the size the game requests",
            "Draws at full resolution before smoothing edges",
            "Draws at two thirds of the output width and height",
            "Balances fine detail and GPU work",
            "Draws at half the output width and height",
            "Draws at a third of the output width and height",
        },
        .page = "Graphics",
        .order = 12,
        .help = "Sets the size the game draws before enlarging the picture",
    },
    {
        .key = "picture.dlss_model",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_ENUM,
        .label = "DLSS model",
        .apply = RL_APPLY_LIVE,
        .description = "Automatic picks a model for the installed DLSS library, render size and video memory. "
                       "Choose a letter to request the same preset at every size. The driver can override it",
        .env = "RELIFT_DLSS_MODEL",
        .choices = g_dlss_model_choices,
        .nchoices = 10,
        .choice_labels = g_dlss_model_labels,
        .choice_help = (const char *const[]){
            "Picks a model based on available GPU memory",
            "Uses the K transformer model",
            "Uses the M transformer model",
            "Uses the L transformer model",
            "Lets the NVIDIA driver choose a model",
            "Uses the E model for lower memory use",
            "Uses the F convolutional model",
            "Uses the J transformer model",
            "Chooses a transformer preset based on quality",
            "Uses a convolutional model to save memory",
        },
        .hosts = RL_HOST_DESKTOP,
        .page = "Graphics",
        .order = 13,
        .help = "Choose a model or a specific preset when using DLSS",
    },
    {
        .key = "profile",
        .type = RL_SETTING_BOOL,
        .label = "Settings for this PC",
        .description = "Measure this computer's GPU, its memory, CPU and RAM at start and use the defaults chosen "
                       "for them (relift/hwprofile.h) wherever nothing else sets a setting. Off: relift's built-in "
                       "defaults",
        .env = "RELIFT_PROFILE",
        .audience = RL_AUDIENCE_DEBUG,
        .def_int = 1,
    },
    {
        .key = "picture.upscale_scale",
        .type = RL_SETTING_INT,
        .label = "Upscale size",
        .apply = RL_APPLY_LIVE,
        .description = "For the window upscaler: by default or at 0, scale to the rectangle where the window "
                       "shows the picture. A number above 0 sets a fixed multiple of the source size",
        .def_int = 2,
        .min_int = 0,
        .max_int = 8,
        .page = "Graphics",
        .order = 8,
        .number_format = "0x",
        .help = "Sets how much to enlarge the picture. Zero fits it to the window",
    },
    {
        .key = "picture.taa_sharpness",
        .type = RL_SETTING_FLOAT,
        .label = "TAA sharpening",
        .apply = RL_APPLY_LIVE,
        .description = "How strongly AMD's RCAS sharpens the picture the taa upscaler writes, from 0 (no sharpening "
                       "pass) to 1 (its strongest). Anything but 0 changes the picture further from the console's",
        .env = "RELIFT_TAA_SHARPNESS",
        .def_float = 0.5,
        .min_float = 0.0,
        .max_float = 1.0,
        .step_float = 0.05,
        .page = "Graphics",
        .order = 5,
        .help = "Sharpens the picture after relift TAA. Zero turns sharpening off",
    },
    /* docgen:region debug-settings */
    {
        .key = "renderdoc.capture",
        .type = RL_SETTING_STRING,
        .label = "RenderDoc capture",
        .description = "<present>[:<frames>]: when the program runs under RenderDoc, capture that many frames "
                       "(default 1) from the numbered guest present (counting from 1), including runs with no "
                       "window. file: capture the next present each time a file named capture-next appears in "
                       "the capture folder (the program removes it). Only Vulkan work is captured. Empty: off",
        .env = "RELIFT_RENDERDOC_CAPTURE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "renderdoc.capture_dir",
        .type = RL_SETTING_STRING,
        .label = "RenderDoc capture folder",
        .description = "Where RenderDoc writes the captures renderdoc.capture asks for. Empty: the captures folder of "
                       "the user data folder",
        .env = "RELIFT_RENDERDOC_DIR",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "present.capture",
        .type = RL_SETTING_STRING,
        .label = "Window capture (debugging)",
        .description = "Debugging: <folder>[:<every>][:<from>-<to>] writes the window's pictures exactly as they reach "
                       "the screen, after relift's scaling, picture passes and overlays, as "
                       "<folder>/present-<frame>-d<draw>.png (frame: the number of the guest frame handed to the "
                       "window; draw: the number of the swapchain image drawn, counting from 1), every <every>th draw "
                       "(default 1), only draws of the frames from <from> to before <to> when given, with a log line "
                       "each saying what the presenter drew. Each capture waits for the GPU. Empty: off",
        .env = "RELIFT_PRESENT_CAPTURE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "present.flash",
        .type = RL_SETTING_STRING,
        .label = "Flash watch (debugging)",
        .description = "Debugging: <folder>[:<threshold>] reads back every new frame the window shows and, when one "
                       "frame differs sharply from the frames on both sides while those two agree, writes the three as "
                       "<folder>/flash-<frame>/present-<n>.png with flash.json (threshold in luminance steps, default "
                       "10). Each new frame waits for the GPU. Empty: off",
        .env = "RELIFT_PRESENT_FLASH",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.gdb",
        .type = RL_SETTING_INT,
        .label = "GDB server port",
        .description = "A port on 127.0.0.1 where a GDB remote-protocol server waits for gdb or lldb, which then see "
                       "the guest's threads, registers and memory by guest address. 0: off",
        .env = "RELIFT_DEBUG_GDB",
        .def_int = 0,
        .min_int = 0,
        .max_int = 65535,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.trace_fn",
        .type = RL_SETTING_STRING,
        .label = "Trace function calls (debugging)",
        .description = "Debugging, in a development build: comma separated globs of the lifted functions whose entry is "
                       "logged (`trace` lines with the function and the first three argument registers, then the "
                       "return addresses of its caller and the caller's caller where the CPU keeps a frame chain). A "
                       "glob is tried against the host symbol, the guest name, module+0x<offset> and fn_<8 hex digits> "
                       "of the offset, so a stripped game's functions are named by address, as fn_008[0-3]* or "
                       "tenpex+0x824e*. Empty: off",
        .env = "RELIFT_TRACE_FN",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.gdb_wait",
        .type = RL_SETTING_BOOL,
        .label = "Wait for the debugger",
        .description = "With debug.gdb set, the game starts only once a debugger attached and continued",
        .env = "RELIFT_DEBUG_GDB_WAIT",
        .def_int = 0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.snapshot",
        .type = RL_SETTING_INT,
        .label = "Diagnostic snapshot presents",
        .description = "In a development build, F12, holding Minus while clicking the right stick, or a "
                       "snapshot-now file in the save folder writes a snapshot folder (memory, GPU, batches, "
                       "threads, the picture and the settings) covering that many presents after the trigger. "
                       "0: no trigger works",
        .env = "RELIFT_DEBUG_SNAPSHOT",
        .def_int = 3,
        .min_int = 0,
        .max_int = 600,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.check_marks",
        .type = RL_SETTING_BOOL,
        .label = "Check write marks (debugging)",
        .description = "Debugging: pages a layer tracks by write marks are also write protected, as before marks, and "
                       "a write that faults on one and leaves no mark by the next collection but one is logged as an "
                       "unmarked write, with the host code that made it, once per site. Slower: every first write to "
                       "such a page after each collection faults",
        .env = "RELIFT_DEBUG_CHECK_MARKS",
        .def_int = 0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.input_record",
        .type = RL_SETTING_STRING,
        .label = "Record input (debugging)",
        .description = "Debugging: <file> records what every input control read each guest frame, from the first frame on, as an "
                       "input script (<frame>+<frames>:<port>.<control>=<value> steps, programs' notes as #<frame> "
                       "lines), so RELIFT_INPUT_SCRIPT=@<file> plays it back. Empty: off",
        .env = "RELIFT_INPUT_RECORD",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.menu_shots",
        .type = RL_SETTING_STRING,
        .label = "Menu pictures (debugging)",
        .description = "Debugging: <folder> where an input script's menu.shot step writes the window as the player sees "
                       "it as window-<frame>.png (the game, with relift's menu over it when open) and relift's menu as "
                       "menu-<frame>.png. Empty: none",
        .env = "RELIFT_MENU_SHOTS",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.headless_size",
        .type = RL_SETTING_STRING,
        .label = "Headless window size (debugging)",
        .description = "Debugging: the window size, <width>x<height> in pixels, a run without a window draws relift's "
                       "menu and its window shots at. Empty: 1920x1080",
        .env = "RELIFT_HEADLESS_SIZE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    /* docgen:end */
    {
        .key = "text_entry.text",
        .type = RL_SETTING_STRING,
        .label = "Typed text",
        .description = "When set, the answer to every text the game asks for (a name, for one), given without showing "
                       "the text entry panel. Empty: a run with a window and no input script shows the panel",
        .env = "RELIFT_TEXT_ENTRY_TEXT",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "text_entry.default",
        .type = RL_SETTING_STRING,
        .label = "Default typed text",
        .description = "The answer when the game asks for text, no panel can be shown (no window, or an input script "
                       "drives the run) and the game offers no text of its own",
        .def_str = "Player",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "text_entry.panel",
        .type = RL_SETTING_ENUM,
        .label = "Text entry panel",
        .description = "When the panel that takes typed text is shown: auto in a run with a window and no input script; "
                       "always also when an input script drives the run (the run waits for the player); never answers "
                       "from the settings at once",
        .env = "RELIFT_TEXT_ENTRY_PANEL",
        .choices = g_panel_choices,
        .nchoices = 3,
        .audience = RL_AUDIENCE_DEBUG,
        .kind = RL_SETTING_FIX,
        .help = "When the panel for typing text shows",
        .choice_labels = g_ui_text_entry_panel_labels,
    },
    {
        .key = "save.dir",
        .needs = RL_CAP_SAVE_FOLDER,
        .type = RL_SETTING_STRING,
        .label = "Save folder",
        .description = "Where the game's save data is kept. Empty: <user folder>/save when the program names an app, "
                       "else next to the ROM for a cartridge and ./save for other programs",
        .env = "RELIFT_SAVE",
        .page = "Storage",
        .order = 10,
        .hosts = RL_HOST_DESKTOP,
        .help = "Where this game keeps its saves",
    },
    {
        .key = "vk.device",
        .needs = RL_CAP_NATIVE_GPU,
        .type = RL_SETTING_STRING,
        .label = "Graphics card",
        .description = "A part of the name of the host graphics device the game uses. Empty: the first device that "
                       "can present",
        .env = "RELIFT_VK_DEVICE",
        .page = "Graphics",
        .order = 50,
        .hosts = RL_HOST_DESKTOP,
        .scope = RL_SCOPE_DEVICE,
        .help = "Chooses which graphics card games use",
    },
    {
        .key = "stats.every",
        .type = RL_SETTING_INT,
        .label = "Frame stats",
        .description = "Every this many guest frames, log the frames per second, the process CPU and the CPU the "
                       "presenting thread spent per frame over them. 0: off",
        .env = "RELIFT_STATS",
        .def_int = 0,
        .min_int = 0,
        .max_int = 1000000,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "stats.trace",
        .type = RL_SETTING_STRING,
        .label = "Frame trace",
        .description = "A file to write the frame trace to: vsyncs, presents and the points each guest layer traces, "
                       "for finding why a vsync went without a new frame. Empty: off",
        .env = "RELIFT_FRAME_TRACE",
        .audience = RL_AUDIENCE_DEBUG,
    },
};

static char *g_mods[RL_SETTINGS_MODS_MAX];
static size_t g_nmods;
static game_default g_gdefs[GAME_DEFAULTS_MAX];
static size_t g_ngdefs;
/** @brief Whether the guest presented a frame since the reset: RL_APPLY_FRAME values are held from then on. */
static bool g_frames;
/** @brief The settings' slots in chunks of SLOT_CHUNK that are never moved, so a pointer into a slot stays valid while more are declared. */
enum { SLOT_CHUNK = 256 };
static slot **g_chunks;
static size_t g_nchunks;
static size_t g_nslots;
/** @brief Lookups of a setting by name since the start (rl_settings_lookups), and rl_settings_reset's count. */
static uint64_t g_lookups, g_resets;

static slot *slot_at(size_t i) { return &g_chunks[i / SLOT_CHUNK][i % SLOT_CHUNK]; }

/** @brief Makes room for count slots in all; false when memory is out. */
static bool slots_reserve(size_t count)
{
    size_t need = (count + SLOT_CHUNK - 1) / SLOT_CHUNK;
    if (need <= g_nchunks)
        return true;
    slot **grown = realloc(g_chunks, need * sizeof *grown);
    if (!grown)
        return false;
    g_chunks = grown;
    while (g_nchunks < need) {
        slot *c = calloc(SLOT_CHUNK, sizeof *c);
        if (!c)
            return false;
        g_chunks[g_nchunks++] = c;
    }
    return true;
}
static char *g_app;
static char *g_file;
/** @brief The game's id for its own settings file (rl_settings_set_game), or NULL. */
static char *g_game;
static char g_game_only_id[128];
static bool g_game_from_argv;
/** @brief While a file loads into the all-games layer: rl_settings_set writes allval. Lock not held; set only by
 * rl_settings_args on its own thread before the run starts. */
static bool g_into_all;
/** @brief Who hears of changes (rl_settings_watch). */
#define WATCHERS 8
static rl_settings_watcher g_watch[WATCHERS];
static void *g_watch_user[WATCHERS];
static size_t g_nwatch;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void cell_sync(slot *s);
static void game_default_take(slot *s);
static void place_take(slot *s);

static void value_free(value *v)
{
    free(v->s);
    memset(v, 0, sizeof *v);
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static bool key_ok(const char *k)
{
    if (!k || !*k || *k == '.' || *k == '_' || (*k >= '0' && *k <= '9'))
        return false;
    for (; *k; k++)
        if (!((*k >= 'a' && *k <= 'z') || (*k >= '0' && *k <= '9') || *k == '_' || *k == '.'))
            return false;
    return true;
}

static bool def_ok(const rl_setting_def *d, const char **why)
{
    if (d->kind == RL_SETTING_FIX && d->audience != RL_AUDIENCE_DEBUG)
        return *why = "a fix must have the debug audience", false;
    if (!key_ok(d->key)) {
        *why = "the key must be lowercase letters, digits, '_' and '.', starting with a letter";
        return false;
    }
    switch (d->type) {
    case RL_SETTING_BOOL:
        if (d->def_int != 0 && d->def_int != 1)
            return *why = "the default of a bool is 0 or 1", false;
        break;
    case RL_SETTING_INT:
        if (d->min_int > d->max_int || d->def_int < d->min_int || d->def_int > d->max_int || d->step_int < 0)
            return *why = "the int range is empty, the step is negative or the default is outside it", false;
        break;
    case RL_SETTING_FLOAT:
        if (!(d->min_float <= d->max_float) || !(d->def_float >= d->min_float && d->def_float <= d->max_float) ||
            d->step_float < 0 || !isfinite(d->min_float) || !isfinite(d->max_float))
            return *why = "the float range is empty or not finite, the step is negative or the default is outside it",
                   false;
        break;
    case RL_SETTING_ENUM:
        if (!d->choices || d->nchoices == 0 || d->def_int < 0 || d->def_int >= (int64_t)d->nchoices)
            return *why = "an enum needs choices and a default that is one of them", false;
        break;
    case RL_SETTING_STRING:
    case RL_SETTING_BINDING:
        break;
    case RL_SETTING_ACTION:
        if (d->nchoices > 1 || (d->nchoices && (!d->choices || !d->choices[0] || !*d->choices[0])))
            return *why = "an action has at most one choice: the word on its button", false;
        break;
    default:
        return *why = "unknown type", false;
    }
    if ((unsigned)d->audience > RL_AUDIENCE_DEBUG || (unsigned)d->scope > RL_SCOPE_DEVICE ||
        (d->hosts & ~(uint32_t)(RL_HOST_DESKTOP | RL_HOST_ANDROID | RL_HOST_IOS)))
        return *why = "unknown audience, scope or host bits", false;
    if (d->type == RL_SETTING_ENUM && d->choice_labels)
        for (uint32_t c = 0; c < d->nchoices; c++)
            if (!d->choice_labels[c] || !*d->choice_labels[c])
                return *why = "choice_labels needs words for every choice", false;
    return true;
}

/** @brief The slots by name: an open-addressed table of slot index + 1, made for g_index_slots slots and g_index_resets. */
static uint32_t *g_index;
static size_t g_index_cap, g_index_slots;
static uint64_t g_index_resets = UINT64_MAX;

static uint64_t key_hash(const char *s)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; s++)
        h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

static bool index_make(void)
{
    size_t cap = 64;
    while (cap < g_nslots * 2)
        cap *= 2;
    uint32_t *t = calloc(cap, sizeof *t);
    if (!t)
        return false;
    for (size_t i = 0; i < g_nslots; i++) {
        size_t at = (size_t)key_hash(slot_at(i)->def->key) & (cap - 1);
        while (t[at])
            at = (at + 1) & (cap - 1);
        t[at] = (uint32_t)i + 1;
    }
    free(g_index);
    g_index = t;
    g_index_cap = cap;
    g_index_slots = g_nslots;
    g_index_resets = g_resets;
    return true;
}

static slot *find(const char *key)
{
    if (!key)
        return NULL;
    if ((g_index_slots != g_nslots || g_index_resets != g_resets) && !index_make()) {
        for (size_t i = 0; i < g_nslots; i++)
            if (!strcmp(slot_at(i)->def->key, key))
                return slot_at(i);
        return NULL;
    }
    for (size_t at = (size_t)key_hash(key) & (g_index_cap - 1); g_index[at]; at = (at + 1) & (g_index_cap - 1))
        if (!strcmp(slot_at(g_index[at] - 1)->def->key, key))
            return slot_at(g_index[at] - 1);
    return NULL;
}

static const value *effective(slot *s, value *dflt);

static int declare_locked(const rl_setting_def *defs, size_t n)
{
    int added = 0;
    size_t fresh = 0;
    for (size_t i = 0; i < n; i++) {
        const char *why = NULL;
        slot *s = find(defs[i].key);
        if (s && (s->def == &defs[i] || s->orig == &defs[i]))
            continue;
        if (s) {
            rl_log(RL_LOG_ERROR, "settings", "%s is declared twice", defs[i].key);
            goto fail;
        }
        for (size_t j = 0; j < i; j++)
            if (defs[j].key && !strcmp(defs[j].key, defs[i].key)) {
                rl_log(RL_LOG_ERROR, "settings", "%s is declared twice", defs[i].key);
                goto fail;
            }
        if (!def_ok(&defs[i], &why)) {
            rl_log(RL_LOG_ERROR, "settings", "%s: %s", defs[i].key ? defs[i].key : "(no key)", why);
            goto fail;
        }
        fresh++;
    }
    if (!slots_reserve(g_nslots + fresh)) {
        rl_log(RL_LOG_ERROR, "settings", "no memory for %zu more settings", fresh);
        goto fail;
    }
    for (size_t i = 0; i < n; i++) {
        slot *s = find(defs[i].key);
        if (s)
            continue;
        *slot_at(g_nslots++) = (slot){ .def = &defs[i] };
        game_default_take(slot_at(g_nslots - 1));
        place_take(slot_at(g_nslots - 1));
        added++;
    }
    return added;
fail:
    return -1;
}

int rl_settings_declare(const rl_setting_def *defs, size_t n)
{
    pthread_mutex_lock(&g_lock);
    int added = declare_locked(defs, n);
    pthread_mutex_unlock(&g_lock);
    return added;
}

bool rl_settings_port_default(rl_setting_def *def, const char *text, char **binding)
{
    char *copy = text ? dup_str(text) : NULL;
    if (text && !copy)
        return false;
    pthread_mutex_lock(&g_lock);
    const char *previous = def->def_str;
    def->def_str = copy;
    bool ok = declare_locked(def, 1) >= 0;
    if (ok) {
        slot *s = find(def->key);
        if (s->orig == def)
            ((rl_setting_def *)s->def)->def_str = copy;
        free((char *)previous);
        value d;
        *binding = dup_str(effective(s, &d)->s);
        ok = *binding != NULL;
    } else {
        def->def_str = previous;
        free(copy);
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static bool parse_bool(const char *t, bool *out)
{
    static const char *const yes[] = { "true", "1", "yes", "on" };
    static const char *const no[] = { "false", "0", "no", "off" };
    for (size_t i = 0; i < 4; i++) {
        if (!strcmp(t, yes[i]))
            return *out = true, true;
        if (!strcmp(t, no[i]))
            return *out = false, true;
    }
    return false;
}

/** @brief Parses and checks text against def; on failure writes why into err. */
static bool parse_value(const rl_setting_def *d, const char *t, value *out, char *err, size_t errsz)
{
    char *end;
    const char *shown = strncmp(d->key, "text_entry.", sizeof "text_entry." - 1) == 0 ? "<redacted>" : t;
    value v = { .set = true };
    switch (d->type) {
    case RL_SETTING_BOOL: {
        bool b;
        if (!parse_bool(t, &b)) {
            snprintf(err, errsz, "'%s' is not true or false", shown);
            return false;
        }
        v.i = b;
        break;
    }
    case RL_SETTING_INT: {
        errno = 0;
        long long x = strtoll(t, &end, 0);
        if (!*t || *end || errno) {
            snprintf(err, errsz, "'%s' is not an integer", shown);
            return false;
        }
        if (x < d->min_int || x > d->max_int) {
            snprintf(err, errsz, "'%s' is outside %lld to %lld", shown, (long long)d->min_int, (long long)d->max_int);
            return false;
        }
        if (d->step_int > 0 && (x - d->min_int) % d->step_int != 0) {
            snprintf(err, errsz, "'%s' is not a multiple of %lld from %lld", shown, (long long)d->step_int,
                     (long long)d->min_int);
            return false;
        }
        v.i = x;
        break;
    }
    case RL_SETTING_FLOAT: {
        errno = 0;
        double x = strtod(t, &end);
        if (!*t || *end || errno || !isfinite(x)) {
            snprintf(err, errsz, "'%s' is not a number", shown);
            return false;
        }
        if (x < d->min_float || x > d->max_float) {
            snprintf(err, errsz, "'%s' is outside %g to %g", shown, d->min_float, d->max_float);
            return false;
        }
        if (d->step_float > 0) {
            double q = (x - d->min_float) / d->step_float;
            if (fabs(q - (double)(long long)(q + 0.5)) > 1e-6) {
                snprintf(err, errsz, "'%s' is not a multiple of %g from %g", shown, d->step_float, d->min_float);
                return false;
            }
        }
        v.f = x;
        break;
    }
    case RL_SETTING_ENUM: {
        uint32_t i = 0;
        if (!strcmp(d->key, "picture.aa")) {
            if (!strcmp(t, "Light") || !strcmp(t, "light"))
                t = "fxaa";
            else if (!strcmp(t, "Strong") || !strcmp(t, "strong"))
                t = "smaa";
        }
        while (i < d->nchoices && strcmp(d->choices[i], t))
            i++;
        if (i == d->nchoices) {
            size_t n = (size_t)snprintf(err, errsz, "'%s' is not one of", shown);
            for (uint32_t k = 0; k < d->nchoices && n < errsz; k++)
                n += (size_t)snprintf(err + n, errsz - n, "%s%s", k ? ", " : " ", d->choices[k]);
            return false;
        }
        v.i = i;
        break;
    }
    case RL_SETTING_STRING:
        v.s = dup_str(t);
        break;
    case RL_SETTING_BINDING:
        if (!rl_ports_valid_binding(t)) {
            snprintf(err, errsz, "expected a comma separated list of host inputs such as gamepad:south,key:z");
            return false;
        }
        v.s = dup_str(t);
        break;
    case RL_SETTING_ACTION:
        if (strcmp(t, "press")) {
            snprintf(err, errsz, "an action takes only \"press\"");
            return false;
        }
        v.i = 1;
        break;
    }
    if ((d->type == RL_SETTING_STRING || d->type == RL_SETTING_BINDING) && !v.s) {
        snprintf(err, errsz, "out of memory");
        return false;
    }
    *out = v;
    return true;
}

/**
 * @brief Takes v as s's value (v.set false: back to the default), or holds it for the next frame boundary when s is
 * RL_APPLY_FRAME and frames run; into the all-games layer when all. Lock held.
 */
static void take_value(slot *s, value v, bool all)
{
    if (s->def->apply == RL_APPLY_FRAME && g_frames) {
        value_free(&s->pending);
        s->pending = v;
        s->has_pending = true;
        s->pending_all = all;
        return;
    }
    value *into = all ? &s->allval : &s->val;
    value_free(into);
    *into = v;
    cell_sync(s);
}

/** @brief Counts a press of the action s, at once (a press is an event, not a value held for a frame). Lock held. */
static void press(slot *s)
{
    s->val.i++;
    s->val.set = true;
    cell_sync(s);
}

uint32_t rl_settings_frame(void)
{
    uint32_t n = 0;
    pthread_mutex_lock(&g_lock);
    g_frames = true;
    for (size_t i = 0; i < g_nslots; i++) {
        slot *s = slot_at(i);
        if (!s->has_pending)
            continue;
        value *into = s->pending_all ? &s->allval : &s->val;
        value_free(into);
        *into = s->pending;
        memset(&s->pending, 0, sizeof s->pending);
        s->has_pending = false;
        cell_sync(s);
        n++;
    }
    pthread_mutex_unlock(&g_lock);
    return n;
}

/** @brief Tells the watchers that key changed (lock not held). */
static void notify(const char *key)
{
    pthread_mutex_lock(&g_lock);
    size_t n = g_nwatch;
    rl_settings_watcher w[WATCHERS];
    void *u[WATCHERS];
    memcpy(w, g_watch, sizeof w);
    memcpy(u, g_watch_user, sizeof u);
    pthread_mutex_unlock(&g_lock);
    for (size_t i = 0; i < n; i++)
        w[i](u[i], key);
}

int rl_settings_watch(rl_settings_watcher fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    int r = -1;
    for (size_t i = 0; i < g_nwatch; i++)
        if (g_watch[i] == fn && g_watch_user[i] == user)
            r = 0;
    if (r && g_nwatch < WATCHERS) {
        g_watch[g_nwatch] = fn;
        g_watch_user[g_nwatch++] = user;
        r = 0;
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

static uint64_t g_tuning_revision;

uint64_t rl_render_tuning_revision(void)
{
    pthread_mutex_lock(&g_lock);
    uint64_t revision = g_tuning_revision;
    pthread_mutex_unlock(&g_lock);
    return revision;
}

static rl_setting_status set_checked(const char *key, const char *val, const uint64_t *revision)
{
    char err[256];
    value v;
    pthread_mutex_lock(&g_lock);
    if (revision && *revision != g_tuning_revision) {
        pthread_mutex_unlock(&g_lock);
        return RL_SETTING_INVALID;
    }
    slot *s = find(key);
    if (!s) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "unknown setting; ignored");
        return RL_SETTING_UNKNOWN;
    }
    if (g_into_all && s->def->game_only) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "%s: only applies to one game; ignored", key);
        return RL_SETTING_INVALID;
    }
    if (!parse_value(s->def, val ? val : "", &v, err, sizeof err)) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "%s: %s; ignored", key, err);
        return RL_SETTING_INVALID;
    }
    if (s->def->type == RL_SETTING_ACTION) {
        press(s);
        pthread_mutex_unlock(&g_lock);
        notify(key);
        return RL_SETTING_OK;
    }
    take_value(s, v, g_into_all);
    const bool port_binding = s->def->type == RL_SETTING_BINDING && !strncmp(key, "bind.", 5);
    pthread_mutex_unlock(&g_lock);
    if (port_binding)
        rl_ports_apply_setting(key, val ? val : "");
    notify(key);
    return RL_SETTING_OK;
}

rl_setting_status rl_settings_set(const char *key, const char *val) { return set_checked(key, val, NULL); }

bool rl_render_tuning_apply(uint64_t revision, const char *lines)
{
    return set_checked("video.render_resolution", lines, &revision) == RL_SETTING_OK;
}

/** @brief Parses the game default of s's key, when one is held, into s->gdef. Lock held. */
static void game_default_take(slot *s)
{
    for (size_t i = 0; i < g_ngdefs; i++) {
        if (strcmp(g_gdefs[i].key, s->def->key))
            continue;
        char err[256];
        value v;
        value_free(&s->gdef);
        if (s->def->type == RL_SETTING_BINDING && !strncmp(s->def->key, "bind.", 5)) {
            rl_log(RL_LOG_WARN, "settings", "%s: a port binding takes its default from the game's ports; game default ignored",
                   s->def->key);
        } else if (parse_value(s->def, g_gdefs[i].val, &v, err, sizeof err)) {
            s->gdef = v;
        } else {
            rl_log(RL_LOG_WARN, "settings", "%s: game default: %s; ignored", s->def->key, err);
        }
        cell_sync(s);
        return;
    }
}

/** @brief Most placements a run can hold. */
#define PLACES_MAX 32u

/** @brief A game's placement of a runtime setting (rl_settings_place), kept until its key is declared. */
typedef struct place {
    char *key, *page, *section, *label, *description;
    int32_t order;
    /** @brief The game's choice words (rl_settings_place_choice_labels), n of them; NULL for relift's. */
    const char **choice_labels;
    size_t nchoice_labels;
} place;

static place g_places[PLACES_MAX];
static size_t g_nplaces;

/** @brief Moves slot s to the page its placement names, when it has one (lock held). */
static void place_take(slot *s)
{
    for (size_t i = 0; i < g_nplaces; i++) {
        if (strcmp(g_places[i].key, s->def->key))
            continue;
        rl_setting_def *d = malloc(sizeof *d);
        if (!d)
            return;
        *d = s->orig ? *s->orig : *s->def;
        d->page = g_places[i].page;
        d->section = g_places[i].section;
        d->order = g_places[i].order;
        if (g_places[i].label)
            d->label = g_places[i].label;
        if (g_places[i].description)
            d->description = g_places[i].description;
        const char **cl = g_places[i].choice_labels && d->type == RL_SETTING_ENUM &&
                                  g_places[i].nchoice_labels == d->nchoices
                              ? calloc(d->nchoices, sizeof *cl)
                              : NULL;
        for (uint32_t c = 0; cl && c < d->nchoices; c++)
            cl[c] = g_places[i].choice_labels[c]      ? g_places[i].choice_labels[c]
                    : d->choice_labels && d->choice_labels[c] ? d->choice_labels[c]
                                                              : d->choices[c];
        if (cl)
            d->choice_labels = cl;
        else if (g_places[i].choice_labels)
            rl_log(RL_LOG_WARN, "settings", "places.%s: %zu choice labels for %u choices; relift's kept", d->key,
                   g_places[i].nchoice_labels, d->type == RL_SETTING_ENUM ? (unsigned)d->nchoices : 0u);
        if (!s->orig)
            s->orig = s->def;
        s->def = d;
        return;
    }
}

int rl_settings_place(const char *key, const char *page, const char *section, int32_t order, const char *label,
                      const char *description)
{
    if (!key || !page)
        return -1;
    pthread_mutex_lock(&g_lock);
    if (g_nplaces == PLACES_MAX) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "more than %u placements; %s ignored", PLACES_MAX, key);
        return -1;
    }
    char *k = dup_str(key), *p = dup_str(page), *c = section && *section ? dup_str(section) : NULL;
    char *l = label && *label ? dup_str(label) : NULL;
    char *t = description && *description ? dup_str(description) : NULL;
    if (!k || !p || (section && *section && !c) || (label && *label && !l) || (description && *description && !t)) {
        pthread_mutex_unlock(&g_lock);
        free(k);
        free(p);
        free(c);
        free(l);
        free(t);
        return -1;
    }
    g_places[g_nplaces++] = (place){ k, p, c, l, t, order, NULL, 0 };
    slot *s = find(key);
    if (s)
        place_take(s);
    pthread_mutex_unlock(&g_lock);
    return 0;
}

int rl_settings_place_choice_labels(const char *key, const char *const *labels, size_t n)
{
    if (!key || !labels || !n)
        return -1;
    pthread_mutex_lock(&g_lock);
    place *p = NULL;
    for (size_t i = 0; i < g_nplaces; i++)
        if (!strcmp(g_places[i].key, key))
            p = &g_places[i];
    const char **l = p ? calloc(n, sizeof *l) : NULL;
    for (size_t i = 0; l && i < n; i++)
        l[i] = labels[i] && *labels[i] ? dup_str(labels[i]) : NULL;
    if (l) {
        slot *s = find(key);
        p->choice_labels = l;
        p->nchoice_labels = n;
        if (s)
            place_take(s);
    }
    pthread_mutex_unlock(&g_lock);
    return l ? 0 : -1;
}

int rl_settings_game_defaults(const char *const *pairs, size_t n)
{
    int held = 0;
    pthread_mutex_lock(&g_lock);
    for (size_t p = 0; p < n; p++) {
        const char *key = pairs[2 * p], *val = pairs[2 * p + 1];
        if (!key || !val)
            continue;
        size_t at = 0;
        while (at < g_ngdefs && strcmp(g_gdefs[at].key, key))
            at++;
        if (at == GAME_DEFAULTS_MAX) {
            rl_log(RL_LOG_WARN, "settings", "more than %u game defaults; %s ignored", GAME_DEFAULTS_MAX, key);
            continue;
        }
        char *k = dup_str(key), *v = dup_str(val);
        if (!k || !v) {
            free(k);
            free(v);
            continue;
        }
        if (at == g_ngdefs) {
            g_ngdefs++;
        } else {
            free(g_gdefs[at].key);
            free(g_gdefs[at].val);
        }
        g_gdefs[at] = (game_default){ k, v };
        slot *s = find(key);
        if (s)
            game_default_take(s);
        held++;
    }
    pthread_mutex_unlock(&g_lock);
    return held;
}

rl_setting_status rl_settings_profile(const char *key, const char *val)
{
    char err[256];
    value v = { 0 };
    pthread_mutex_lock(&g_lock);
    slot *s = find(key);
    if (!s) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_DEBUG, "settings", "profile: unknown setting %s; ignored", key ? key : "(null)");
        return RL_SETTING_UNKNOWN;
    }
    if (val && !parse_value(s->def, val, &v, err, sizeof err)) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "profile: %s: %s; ignored", key, err);
        return RL_SETTING_INVALID;
    }
    value_free(&s->prof);
    s->prof = v;
    cell_sync(s);
    pthread_mutex_unlock(&g_lock);
    return RL_SETTING_OK;
}

rl_setting_origin rl_settings_origin(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = find(key);
    rl_setting_origin o = RL_SETTING_FROM_DEFAULT;
    if (!s)
        o = RL_SETTING_FROM_NOWHERE;
    else if (s->def->env && getenv(s->def->env) && *getenv(s->def->env))
        o = RL_SETTING_FROM_ENV;
    else if (s->val.set || s->allval.set)
        o = RL_SETTING_FROM_SET;
    else if (s->gdef.set)
        o = RL_SETTING_FROM_DEFAULT;
    else if (s->prof.set)
        o = RL_SETTING_FROM_PROFILE;
    pthread_mutex_unlock(&g_lock);
    return o;
}

typedef struct jp {
    const char *p;
} jp;

static void skip_ws(jp *j)
{
    while (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')
        j->p++;
}

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= c - '0';
        else if (c >= 'a' && c <= 'f')
            v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            v |= c - 'A' + 10;
        else
            return -1;
    }
    return v;
}

static size_t utf8(unsigned c, char *o)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | (c >> 6));
        o[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    o[0] = (char)(0xE0 | (c >> 12));
    o[1] = (char)(0x80 | ((c >> 6) & 0x3F));
    o[2] = (char)(0x80 | (c & 0x3F));
    return 3;
}

/** @brief Reads a JSON string at j into a new buffer; NULL when malformed. */
static char *jstring(jp *j)
{
    if (*j->p != '"')
        return NULL;
    j->p++;
    size_t cap = strlen(j->p) + 1, n = 0;
    char *o = malloc(cap);
    if (!o)
        return NULL;
    while (*j->p && *j->p != '"') {
        unsigned char c = (unsigned char)*j->p++;
        if (c < 0x20)
            goto bad;
        if (c != '\\') {
            o[n++] = (char)c;
            continue;
        }
        c = (unsigned char)*j->p++;
        switch (c) {
        case '"':
        case '\\':
        case '/':
            o[n++] = (char)c;
            break;
        case 'b':
            o[n++] = '\b';
            break;
        case 'f':
            o[n++] = '\f';
            break;
        case 'n':
            o[n++] = '\n';
            break;
        case 'r':
            o[n++] = '\r';
            break;
        case 't':
            o[n++] = '\t';
            break;
        case 'u': {
            int u = hex4(j->p);
            if (u < 0)
                goto bad;
            j->p += 4;
            if (u >= 0xD800 && u < 0xE000)
                u = 0xFFFD;
            n += utf8((unsigned)u, o + n);
            break;
        }
        default:
            goto bad;
        }
    }
    if (*j->p != '"')
        goto bad;
    j->p++;
    o[n] = 0;
    return o;
bad:
    free(o);
    return NULL;
}

static bool add_mod(const char *path)
{
    if (!path || !*path)
        return false;
    if (g_nmods >= RL_SETTINGS_MODS_MAX) {
        rl_log(RL_LOG_WARN, "settings", "more than %u mods; %s ignored", RL_SETTINGS_MODS_MAX, path);
        return false;
    }
    char *p = dup_str(path);
    if (!p)
        return false;
    g_mods[g_nmods++] = p;
    return true;
}

/** @brief Reads a JSON array of strings at j into the mod list; false when malformed. */
static bool jmods(jp *j, int *applied, bool use)
{
    j->p++;
    skip_ws(j);
    if (*j->p == ']') {
        j->p++;
        return true;
    }
    for (;;) {
        skip_ws(j);
        char *s = jstring(j);
        if (!s)
            return false;
        pthread_mutex_lock(&g_lock);
        if (use && add_mod(s))
            ++*applied;
        pthread_mutex_unlock(&g_lock);
        free(s);
        skip_ws(j);
        if (*j->p == ',') {
            j->p++;
            continue;
        }
        if (*j->p++ == ']')
            return true;
        return false;
    }
}

enum setting_file_filter { LOAD_ALL_SETTINGS, LOAD_COMMON_SETTINGS, LOAD_GAME_ONLY_SETTINGS };

static const char *json_end(const char *p);

static int load_json(const char *text, const char *origin, enum setting_file_filter filter)
{
    jp j = { text };
    int applied = 0;
    skip_ws(&j);
    if (*j.p++ != '{')
        goto bad;
    skip_ws(&j);
    if (*j.p == '}')
        j.p++;
    else
        for (;;) {
            skip_ws(&j);
            char *key = jstring(&j);
            if (!key)
                goto bad;
            skip_ws(&j);
            if (*j.p++ != ':') {
                free(key);
                goto bad;
            }
            skip_ws(&j);
            char *val = NULL;
            bool null = false;
            if (!strcmp(key, "mods") && *j.p == '[') {
                bool ok = jmods(&j, &applied, filter != LOAD_GAME_ONLY_SETTINGS);
                free(key);
                if (!ok)
                    goto bad;
                skip_ws(&j);
                if (*j.p == ',') {
                    j.p++;
                    continue;
                }
                if (*j.p++ != '}')
                    goto bad;
                break;
            }
            const rl_setting_def *d = filter != LOAD_ALL_SETTINGS ? rl_settings_def(key) : NULL;
            const bool game_only = d && d->game_only;
            const bool ignore_common = game_only && filter == LOAD_COMMON_SETTINGS;
            if (ignore_common && (*j.p == '[' || *j.p == '{')) {
                const char *end = json_end(j.p);
                if (!end) {
                    free(key);
                    goto bad;
                }
                j.p = end;
                null = true;
            } else if (*j.p == '"') {
                val = jstring(&j);
            } else {
                const char *b = j.p;
                while (*j.p && *j.p != ',' && *j.p != '}' && *j.p != ' ' && *j.p != '\n' && *j.p != '\r' &&
                       *j.p != '\t')
                    j.p++;
                size_t n = (size_t)(j.p - b);
                if (n == 4 && !strncmp(b, "null", 4))
                    null = true;
                else if (n && *b != '{' && *b != '[') {
                    val = malloc(n + 1);
                    if (val) {
                        memcpy(val, b, n);
                        val[n] = 0;
                    }
                }
            }
            if (!val && !null) {
                free(key);
                goto bad;
            }
            if (ignore_common)
                rl_log(RL_LOG_WARN, "settings", "%s: ignored outside the game's private settings", key);
            else if (val && (filter == LOAD_ALL_SETTINGS || game_only == (filter == LOAD_GAME_ONLY_SETTINGS)) &&
                rl_settings_set(key, val) == RL_SETTING_OK)
                applied++;
            free(key);
            free(val);
            skip_ws(&j);
            if (*j.p == ',') {
                j.p++;
                continue;
            }
            if (*j.p++ != '}')
                goto bad;
            break;
        }
    skip_ws(&j);
    if (*j.p)
        goto bad;
    return applied;
bad:
    rl_log(RL_LOG_WARN, "settings", "%s is not a JSON object of settings; ignored", origin ? origin : "settings");
    return -1;
}

int rl_settings_load_json(const char *text, const char *origin) { return load_json(text, origin, LOAD_ALL_SETTINGS); }

static int load_file(const char *path, enum setting_file_filter filter)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        rl_log(RL_LOG_WARN, "settings", "cannot read %s: %s; ignored", path, strerror(errno));
        return -1;
    }
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    while (buf) {
        size_t got = fread(buf + n, 1, cap - n - 1, f);
        n += got;
        if (n + 1 < cap)
            break;
        if (cap > (size_t)1 << 24) {
            free(buf);
            buf = NULL;
            break;
        }
        char *bigger = realloc(buf, cap * 2);
        if (!bigger) {
            free(buf);
            buf = NULL;
            break;
        }
        buf = bigger;
        cap *= 2;
    }
    bool bad = ferror(f) || !buf;
    fclose(f);
    if (bad) {
        free(buf);
        rl_log(RL_LOG_WARN, "settings", "cannot read %s; ignored", path);
        return -1;
    }
    buf[n] = 0;
    int r = load_json(buf, path, filter);
    free(buf);
    return r;
}

int rl_settings_load_file(const char *path) { return load_file(path, LOAD_ALL_SETTINGS); }

/** @brief The end of the JSON value at p (string, array, object or bare token); NULL when malformed. */
static const char *json_end(const char *p)
{
    int depth = 0;
    do {
        if (*p == '"') {
            p++;
            while (*p && *p != '"')
                p += *p == '\\' && p[1] ? 2 : 1;
            if (!*p)
                return NULL;
            p++;
        } else if (*p == '[' || *p == '{') {
            depth++;
            p++;
        } else if (*p == ']' || *p == '}') {
            if (!depth)
                return p;
            depth--;
            p++;
        } else if (depth) {
            if (!*p)
                return NULL;
            p++;
        } else {
            while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t')
                p++;
            return p;
        }
    } while (depth);
    return p;
}

typedef struct entry {
    char *key;
    char *raw;
} entry;

static void entries_free(entry *e, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(e[i].key);
        free(e[i].raw);
    }
    free(e);
}

static char *slice(const char *b, const char *e)
{
    char *s = malloc((size_t)(e - b) + 1);
    if (s) {
        memcpy(s, b, (size_t)(e - b));
        s[e - b] = 0;
    }
    return s;
}

/** @brief The keys of a flat JSON object with each value's text as written; false when malformed. */
static bool entries_parse(const char *text, entry **out, size_t *count)
{
    jp j = { text };
    entry *e = NULL;
    size_t n = 0;
    skip_ws(&j);
    if (*j.p++ != '{')
        return false;
    skip_ws(&j);
    if (*j.p == '}') {
        j.p++;
        goto done;
    }
    for (;;) {
        skip_ws(&j);
        char *key = jstring(&j);
        if (!key)
            goto bad;
        skip_ws(&j);
        const char *b = *j.p == ':' ? ++j.p : NULL;
        if (b) {
            skip_ws(&j);
            b = j.p;
        }
        const char *end = b ? json_end(b) : NULL;
        entry *ne = end && end > b ? realloc(e, (n + 1) * sizeof *e) : NULL;
        if (!ne) {
            free(key);
            goto bad;
        }
        e = ne;
        e[n].key = key;
        e[n].raw = slice(b, end);
        n++;
        j.p = end;
        skip_ws(&j);
        if (*j.p == ',') {
            j.p++;
            continue;
        }
        if (*j.p++ != '}')
            goto bad;
        break;
    }
done:
    skip_ws(&j);
    if (*j.p)
        goto bad;
    *out = e;
    *count = n;
    return true;
bad:
    entries_free(e, n);
    return false;
}

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long len = ftell(f);
        if (len >= 0 && len < (1L << 24) && fseek(f, 0, SEEK_SET) == 0) {
            buf = malloc((size_t)len + 1);
            if (buf && fread(buf, 1, (size_t)len, f) != (size_t)len) {
                free(buf);
                buf = NULL;
            }
            if (buf)
                buf[len] = 0;
        }
    }
    fclose(f);
    return buf;
}

static void make_dirs(const char *path)
{
    char d[4096];
    size_t n = strlen(path);
    if (n >= sizeof d)
        return;
    memcpy(d, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (d[i] != '/' && d[i] != '\\')
            continue;
        char c = d[i];
        d[i] = 0;
#if defined(_WIN32)
        _mkdir(d);
#else
        mkdir(d, 0755);
#endif
        d[i] = c;
    }
}

static void json_quote(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            fprintf(f, "\\%c", c);
        else if (c < 0x20)
            fprintf(f, "\\u%04x", c);
        else
            fputc(c, f);
    }
    fputc('"', f);
}

bool rl_settings_file(char *out, size_t size)
{
    pthread_mutex_lock(&g_lock);
    bool ok = false;
    if (g_file) {
        int n = snprintf(out, size, "%s", g_file);
        ok = n > 0 && (size_t)n < size;
    }
    pthread_mutex_unlock(&g_lock);
    return ok || rl_settings_game_file(out, size);
}

/** @brief True on hosts with an all-games layer: desktops, where every game shares one user folder. */
static int g_layer_test = -1;
static bool has_all_layer(void)
{
    if (g_layer_test >= 0)
        return g_layer_test != 0;
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return false;
#else
    return true;
#endif
}

void rl_settings_test_all_layer(int on) { g_layer_test = on; }

bool rl_settings_game_file(char *out, size_t size)
{
    char dir[4096];
    pthread_mutex_lock(&g_lock);
    bool game = g_game && has_all_layer();
    int n = 0;
    const char *app = g_app ? g_app : "relift";
    if (game && rl_settings_user_dir(dir, sizeof dir, app))
        n = snprintf(out, size, "%s" RL_SETTINGS_SEP "games" RL_SETTINGS_SEP "%s" RL_SETTINGS_SEP "settings.json", dir, g_game);
    pthread_mutex_unlock(&g_lock);
    if (game)
        return n > 0 && (size_t)n < size;
    return rl_settings_user_file(out, size);
}

bool rl_settings_all_file(char *out, size_t size)
{
    pthread_mutex_lock(&g_lock);
    bool game = g_game && has_all_layer();
    pthread_mutex_unlock(&g_lock);
    return game && rl_settings_user_file(out, size);
}

static bool game_only_file(char *out, size_t size)
{
    char dir[4096];
    int n = 0;
    pthread_mutex_lock(&g_lock);
    const char *app = g_app ? g_app : "relift";
    if (*g_game_only_id && rl_settings_user_dir(dir, sizeof dir, app))
        n = snprintf(out, size, "%s" RL_SETTINGS_SEP "games" RL_SETTINGS_SEP "%s" RL_SETTINGS_SEP "settings.json",
                     dir, g_game_only_id);
    pthread_mutex_unlock(&g_lock);
    return n > 0 && (size_t)n < size;
}

void rl_settings_set_game_only_id(const char *id)
{
    pthread_mutex_lock(&g_lock);
    *g_game_only_id = '\0';
    if (id && *id && strlen(id) < sizeof g_game_only_id && !strpbrk(id, "/\\") && strcmp(id, ".") && strcmp(id, ".."))
        memcpy(g_game_only_id, id, strlen(id) + 1);
    pthread_mutex_unlock(&g_lock);
}

void rl_settings_set_game(const char *id)
{
    pthread_mutex_lock(&g_lock);
    free(g_game);
    g_game = NULL;
    g_game_from_argv = false;
    if (id && *id && !strpbrk(id, "/\\") && strcmp(id, ".") && strcmp(id, ".."))
        g_game = dup_str(id);
    pthread_mutex_unlock(&g_lock);
}

const char *rl_settings_game(void) { return g_game; }

const char *rl_driver_cache_game(void) { return g_game_from_argv ? NULL : g_game; }

bool rl_settings_make_game_id(char *out, size_t size, const char *prefix, const uint8_t *code, size_t len)
{
    size_t n = 0, letters = 0;
    if (!out || !size)
        return false;
    for (const char *c = prefix ? prefix : ""; *c && n + 1 < size; c++)
        out[n++] = *c;
    bool gap = n > 0;
    for (size_t i = 0; i < len && code; i++) {
        unsigned char c = code[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!ok) {
            gap = n > 0;
            continue;
        }
        if (gap && n + 1 < size && out[n - 1] != '-')
            out[n++] = '-';
        gap = false;
        if (n + 1 < size) {
            out[n++] = (char)c;
            letters++;
        }
    }
    out[n] = 0;
    return letters > 0;
}

/** @brief The JSON text of a parsed value of d. */
static char *json_value(const rl_setting_def *d, const value *v)
{
    char num[64];
    switch (d->type) {
    case RL_SETTING_BOOL:
        return dup_str(v->i ? "true" : "false");
    case RL_SETTING_INT:
        snprintf(num, sizeof num, "%lld", (long long)v->i);
        return dup_str(num);
    case RL_SETTING_FLOAT:
        snprintf(num, sizeof num, "%.17g", v->f);
        return dup_str(num);
    default:
        break;
    }
    const char *s = d->type == RL_SETTING_ENUM ? d->choices[v->i] : v->s ? v->s : "";
    size_t cap = strlen(s) * 6 + 3;
    char *o = malloc(cap);
    if (!o)
        return NULL;
    size_t n = 0;
    o[n++] = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            o[n++] = '\\';
            o[n++] = (char)c;
        } else if (c < 0x20) {
            n += (size_t)snprintf(o + n, cap - n, "\\u%04x", c);
        } else {
            o[n++] = (char)c;
        }
    }
    o[n++] = '"';
    o[n] = 0;
    return o;
}

/** @brief Writes key's raw JSON value into the settings file at path (NULL raw removes it); false when it fails. */
static bool write_entry(const char *path, const char *key, char *raw)
{
    char *text = read_text(path);
    entry *e = NULL;
    size_t n = 0;
    if (text && !entries_parse(text, &e, &n)) {
        rl_log(RL_LOG_WARN, "settings", "%s is not a JSON object of settings; %s not saved", path, key);
        free(text);
        free(raw);
        return false;
    }
    free(text);
    size_t at = n;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(e[i].key, key))
            at = i;
    if (!raw && at == n) {
        entries_free(e, n);
        return true;
    }
    if (raw && at == n) {
        entry *ne = realloc(e, (n + 1) * sizeof *e);
        if (!ne) {
            entries_free(e, n);
            free(raw);
            return false;
        }
        e = ne;
        e[n].key = dup_str(key);
        e[n].raw = NULL;
        n++;
    }
    if (at < n) {
        free(e[at].raw);
        e[at].raw = raw;
        raw = NULL;
    }
    free(raw);
    make_dirs(path);
    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    bool ok = f != NULL;
    if (f) {
        fputs("{", f);
        bool first = true;
        for (size_t i = 0; i < n; i++) {
            if (!e[i].raw)
                continue;
            fputs(first ? "\n  " : ",\n  ", f);
            first = false;
            json_quote(f, e[i].key);
            fprintf(f, ": %s", e[i].raw);
        }
        fputs(first ? "}\n" : "\n}\n", f);
        ok = !ferror(f);
        if (fclose(f) != 0)
            ok = false;
    }
    entries_free(e, n);
#if defined(_WIN32)
    if (ok)
        remove(path);
#endif
    if (ok && rename(tmp, path) != 0)
        ok = false;
    if (!ok) {
        remove(tmp);
        rl_log(RL_LOG_WARN, "settings", "cannot write %s; %s not saved", path, key);
    }
    return ok;
}

/** @brief Sets key in one layer (the all-games one when all) and writes it to that layer's file. */
static bool save_in(const char *key, const char *val, bool all)
{
    char err[256];
    value v;
    memset(&v, 0, sizeof v);
    pthread_mutex_lock(&g_lock);
    slot *s = find(key);
    if (!s || (val && !parse_value(s->def, val, &v, err, sizeof err))) {
        pthread_mutex_unlock(&g_lock);
        rl_log(RL_LOG_WARN, "settings", "%s: %s; not saved", key ? key : "(null)", s ? err : "unknown setting");
        return false;
    }
    if (all && s->def->game_only) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    if (s->def->type == RL_SETTING_ACTION) {   /* a press, never written to a file */
        if (val)
            press(s);
        pthread_mutex_unlock(&g_lock);
        notify(key);
        return val != NULL;
    }
    char *raw = val ? json_value(s->def, &v) : NULL;
    const bool isolated = s->def->game_only && *g_game_only_id;
    take_value(s, v, all);
    const bool port_binding = s->def->type == RL_SETTING_BINDING && !strncmp(key, "bind.", 5);
    value d;
    char *binding = port_binding ? dup_str(effective(s, &d)->s) : NULL;
    pthread_mutex_unlock(&g_lock);
    if (binding) {
        rl_ports_apply_setting(key, binding);
        free(binding);
    }
    notify(key);
    char path[4096];
    if (!(isolated ? game_only_file(path, sizeof path) :
          all ? rl_settings_all_file(path, sizeof path) : rl_settings_file(path, sizeof path))) {
        free(raw);
        return false;
    }
    return write_entry(path, key, raw);
}

static bool save_uses_all(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = find(key);
    bool device = s && s->def->scope == RL_SCOPE_DEVICE && !g_file;
    pthread_mutex_unlock(&g_lock);
    char p[4096];
    return device && rl_settings_all_file(p, sizeof p);
}

bool rl_settings_save(const char *key, const char *val) { return save_in(key, val, save_uses_all(key)); }

bool rl_settings_save_all(const char *key, const char *val)
{
    char p[4096];
    if (!rl_settings_all_file(p, sizeof p))
        return rl_settings_save(key, val);
    return save_in(key, val, true);
}

/** @brief The value of `--name value` or `--name=value` at argv[*i]; NULL when the flag is another. */
static const char *flag_value(int argc, char *const *argv, int *i, const char *name, bool *missing)
{
    size_t n = strlen(name);
    const char *a = argv[*i];
    if (strncmp(a, name, n))
        return NULL;
    if (a[n] == '=')
        return a + n + 1;
    if (a[n])
        return NULL;
    if (*i + 1 >= argc) {
        *missing = true;
        return NULL;
    }
    return argv[++*i];
}

static void argv_game_id(int argc, char *const *argv, char id[128])
{
    const char *base = argc > 0 && argv[0] ? argv[0] : "";
    for (const char *c = base; *c; c++)
        if (*c == '/' || *c == '\\')
            base = c + 1;
    snprintf(id, 128, "%s", base);
    char *dot = strrchr(id, '.');
    if (dot && dot != id)
        *dot = 0;
    if (!strcmp(id, ".") || !strcmp(id, ".."))
        *id = 0;
}

static void read_file_bool(const char *path, const char *key, bool *enabled)
{
    char *text = read_text(path);
    entry *e;
    size_t n;
    if (text && entries_parse(text, &e, &n)) {
        for (size_t i = 0; i < n; i++) {
            const char *raw = e[i].raw;
            if (!raw || strcmp(e[i].key, key))
                continue;
            if (*raw == '"') {
                jp j = { raw };
                char *s = jstring(&j);
                if (s)
                    parse_bool(s, enabled);
                free(s);
            } else {
                parse_bool(raw, enabled);
            }
        }
        entries_free(e, n);
    }
    free(text);
}

bool rl_settings_read_start_bool(const char *key, int argc, char *const *argv, bool fallback)
{
    bool enabled = fallback, file_flag = false;
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *v = flag_value(argc, argv, &i, "--relift-settings", &missing);
        if (v) {
            file_flag = true;
            read_file_bool(v, key, &enabled);
        }
    }
    if (!file_flag) {
        char id[128], path[4096], dir[4096];
        argv_game_id(argc, argv, id);
        const char *game = g_game ? g_game : *id ? id : NULL;
        const char *app = g_app ? g_app : game ? "relift" : NULL;
        if (app && rl_settings_user_dir(dir, sizeof dir, app)) {
            int n = snprintf(path, sizeof path, "%s" RL_SETTINGS_SEP "settings.json", dir);
            if (n > 0 && (size_t)n < sizeof path)
                read_file_bool(path, key, &enabled);
            if (game && has_all_layer()) {
                n = snprintf(path, sizeof path, "%s" RL_SETTINGS_SEP "games" RL_SETTINGS_SEP "%s" RL_SETTINGS_SEP "settings.json", dir, game);
                if (n > 0 && (size_t)n < sizeof path)
                    read_file_bool(path, key, &enabled);
            }
        }
    }
    size_t n = strlen(key);
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *v = flag_value(argc, argv, &i, "--relift-set", &missing);
        if (v && !strncmp(v, key, n) && v[n] == '=')
            parse_bool(v + n + 1, &enabled);
    }
    return enabled;
}

int64_t rl_settings_read_cli_int(const char *key, int argc, char *const *argv)
{
    const rl_setting_def *d = rl_settings_def(key);
    if (!d || d->type != RL_SETTING_INT)
        return 0;
    value parsed;
    char error[128];
    const char *env = d->env ? getenv(d->env) : NULL;
    if (env && parse_value(d, env, &parsed, error, sizeof error))
        return parsed.i;
    int64_t selected = rl_setting_int(key);
    size_t n = strlen(key);
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *arg = flag_value(argc, argv, &i, "--relift-set", &missing);
        if (arg && !strncmp(arg, key, n) && arg[n] == '=' &&
            parse_value(d, arg + n + 1, &parsed, error, sizeof error))
            selected = parsed.i;
    }
    return selected;
}

static int g_argc;
static char *const *g_argv;

void rl_settings_argv(int *argc, char *const **argv)
{
    *argc = g_argc;
    *argv = g_argv;
}

int rl_settings_args(int argc, char *const *argv)
{
    g_argc = argc;
    g_argv = argv;
    int applied = 0, n;
    rl_settings_declare_runtime();
    const enum setting_file_filter filter = *g_game_only_id ? LOAD_COMMON_SETTINGS : LOAD_ALL_SETTINGS;
    bool file_flag = false;
    if (!g_game && argc > 0 && argv[0] && *argv[0]) {
        /* A guest whose header names no game id keeps its own settings by its program's name. */
        char id[128];
        argv_game_id(argc, argv, id);
        rl_settings_set_game(id);
        g_game_from_argv = true;
        rl_log(RL_LOG_INFO, "settings", "the game names no id: its settings are kept as %s", g_game ? g_game : "?");
    }
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *v = flag_value(argc, argv, &i, "--relift-settings", &missing);
        if (missing)
            rl_log(RL_LOG_WARN, "settings", "--relift-settings needs a file; ignored");
        if (!v)
            continue;
        file_flag = true;
        pthread_mutex_lock(&g_lock);
        free(g_file);
        g_file = dup_str(v);
        pthread_mutex_unlock(&g_lock);
        if ((n = load_file(v, filter)) > 0)
            applied += n;
    }
    char user[4096];
    if (!file_flag && rl_settings_all_file(user, sizeof user)) {
        FILE *f = fopen(user, "rb");
        if (f) {
            fclose(f);
            g_into_all = true;
            if ((n = load_file(user, filter)) > 0)
                applied += n;
            g_into_all = false;
        }
    }
    if (!file_flag && rl_settings_game_file(user, sizeof user)) {
        FILE *f = fopen(user, "rb");
        if (f) {
            fclose(f);
            if ((n = load_file(user, filter)) > 0)
                applied += n;
        }
    }
    if (game_only_file(user, sizeof user)) {
        FILE *f = fopen(user, "rb");
        if (f) {
            fclose(f);
            if ((n = load_file(user, LOAD_GAME_ONLY_SETTINGS)) > 0)
                applied += n;
        }
    }
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *v = flag_value(argc, argv, &i, "--relift-mods", &missing);
        if (missing)
            rl_log(RL_LOG_WARN, "settings", "--relift-mods needs a path; ignored");
        if (!v)
            continue;
        pthread_mutex_lock(&g_lock);
        if (add_mod(v))
            applied++;
        pthread_mutex_unlock(&g_lock);
    }
    return applied + rl_settings_apply_sets(argc, argv);
}

int rl_settings_apply_sets(int argc, char *const *argv)
{
    int applied = 0;
    for (int i = 1; i < argc; i++) {
        bool missing = false;
        const char *v = flag_value(argc, argv, &i, "--relift-set", &missing);
        if (missing)
            rl_log(RL_LOG_WARN, "settings", "--relift-set needs key=value; ignored");
        if (!v)
            continue;
        const char *eq = strchr(v, '=');
        if (!eq || eq == v) {
            rl_log(RL_LOG_WARN, "settings", "--relift-set expects key=value; ignored");
            continue;
        }
        char key[128];
        size_t kn = (size_t)(eq - v);
        if (kn >= sizeof key) {
            rl_log(RL_LOG_WARN, "settings", "--relift-set: the key is too long; ignored");
            continue;
        }
        memcpy(key, v, kn);
        key[kn] = 0;
        if (rl_settings_set(key, eq + 1) == RL_SETTING_OK)
            applied++;
    }
    return applied;
}

static pthread_mutex_t g_runtime_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_runtime_declared;

void rl_settings_declare_runtime(void)
{
    if (__atomic_load_n(&g_runtime_declared, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&g_runtime_lock);
    if (!__atomic_load_n(&g_runtime_declared, __ATOMIC_RELAXED)) {
        rl_settings_declare(g_runtime_defs, sizeof g_runtime_defs / sizeof g_runtime_defs[0]);
        rl_mouse_declare();
        rl_input_declare();
        rl_input_measure_watch();
        rl_presets_start();
        rl_pipeline_list_start();
        rl_aa_register();
        __atomic_store_n(&g_runtime_declared, true, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_runtime_lock);
}

static const char g_monochrome_key[] = "picture.monochrome_palette";

void rl_settings_declare_monochrome(void)
{
    static const char *const choices[] = { "original", "grayscale" };
    static const char *const labels[] = { "Original", "Black and white" };
    static const rl_setting_def palette = {
        .key = g_monochrome_key,
        .type = RL_SETTING_ENUM,
        .label = "Screen colors",
        .description = "Use the original screen tint or show the picture in black and white.",
        .apply = RL_APPLY_LIVE,
        .choices = choices,
        .nchoices = 2,
        .page = "Picture",
        .order = 10,
        .help = "Choose how the four shades look",
        .choice_labels = labels,
    };
    rl_settings_declare(&palette, 1);
}

const uint32_t *rl_monochrome_palette(const uint32_t original[4])
{
    static const uint32_t gray[] = { 0xFFFFFFu, 0xAAAAAAu, 0x555555u, 0x000000u };
    return rl_setting_enum(g_monochrome_key) == 1 ? gray : original;
}

void rl_settings_reset(void)
{
    pthread_mutex_lock(&g_runtime_lock);
    __atomic_store_n(&g_runtime_declared, false, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_lock);
    __atomic_add_fetch(&g_resets, 1, __ATOMIC_RELEASE);
    for (size_t i = 0; i < g_nslots; i++) {
        value_free(&slot_at(i)->val);
        value_free(&slot_at(i)->allval);
        value_free(&slot_at(i)->prof);
        value_free(&slot_at(i)->envval);
        value_free(&slot_at(i)->gdef);
        value_free(&slot_at(i)->pending);
        free(slot_at(i)->env_text);
    }
    for (size_t i = 0; i < g_ngdefs; i++) {
        free(g_gdefs[i].key);
        free(g_gdefs[i].val);
    }
    g_ngdefs = 0;
    for (size_t i = 0; i < g_nplaces; i++) {
        free(g_places[i].key);
        free(g_places[i].page);
        free(g_places[i].section);
        free(g_places[i].label);
        free(g_places[i].description);
    }
    g_nplaces = 0;
    g_frames = false;
    for (size_t i = 0; i < g_nmods; i++)
        free(g_mods[i]);
    g_nmods = 0;
    for (size_t c = 0; c < g_nchunks; c++)
        free(g_chunks[c]);
    free(g_chunks);
    g_chunks = NULL;
    g_nchunks = 0;
    g_nslots = 0;
    free(g_app);
    g_app = NULL;
    free(g_file);
    g_file = NULL;
    free(g_game);
    g_game = NULL;
    *g_game_only_id = '\0';
    g_nwatch = 0;
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_unlock(&g_runtime_lock);
}

/** @brief The slot of key when it has the type, else NULL (with a debug log). */

uint64_t rl_settings_lookups(void) { return __atomic_load_n(&g_lookups, __ATOMIC_RELAXED); }


static slot *typed(const char *key, rl_setting_type type)
{
    __atomic_add_fetch(&g_lookups, 1, __ATOMIC_RELAXED);
    slot *s = find(key);
    if (!s || s->def->type != type) {
        rl_log(RL_LOG_DEBUG, "settings", "%s is not a declared %s setting", key ? key : "(null)",
               type == RL_SETTING_BOOL    ? "bool"
               : type == RL_SETTING_INT   ? "int"
               : type == RL_SETTING_FLOAT ? "float"
               : type == RL_SETTING_ENUM  ? "enum"
               : type == RL_SETTING_STRING ? "string"
               : type == RL_SETTING_ACTION ? "action"
                                           : "binding");
        return NULL;
    }
    return s;
}

static bool choice_available(const slot *s, uint32_t choice)
{
    return s && s->def->type == RL_SETTING_ENUM && choice < s->def->nchoices &&
           (!s->filter || s->filter(choice, s->filter_user));
}

bool rl_settings_set_choice_filter(const char *key, rl_choice_filter_fn fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    slot *s = key ? find(key) : NULL;
    bool ok = s && s->def->type == RL_SETTING_ENUM;
    if (ok) {
        s->filter = fn;
        s->filter_user = user;
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

bool rl_setting_choice_available(const char *key, uint32_t choice)
{
    pthread_mutex_lock(&g_lock);
    bool available = choice_available(key ? find(key) : NULL, choice);
    pthread_mutex_unlock(&g_lock);
    return available;
}

bool rl_settings_set_default_resolver(const char *key, rl_default_resolver_fn fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    slot *s = key ? find(key) : NULL;
    bool ok = s && s->def->type == RL_SETTING_ENUM;
    if (ok) {
        s->resolver = fn;
        s->resolver_user = user;
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static void builtin_default(const slot *s, value *out)
{
    const rl_setting_def *d = s->def;
    *out = (value){ .i = d->def_int, .f = d->def_float, .s = (char *)(d->def_str ? d->def_str : "") };
    if (!s->resolver)
        return;
    uint32_t pick = s->resolver(s->resolver_user);
    if (choice_available(s, pick)) {
        out->i = pick;
        return;
    }
    for (uint32_t i = 0; i < d->nchoices; i++)
        if (choice_available(s, i)) {
            out->i = i;
            return;
        }
}

/**
 * @brief The value that wins for s: the environment, the set value, the all-games value, the game's default, the
 * hardware profile's, the default. Lock held.
 */
static const value *effective(slot *s, value *dflt)
{
    const rl_setting_def *d = s->def;
    const char *e = d->env ? getenv(d->env) : NULL;
    if (e && *e) {
        if (!s->env_text || strcmp(s->env_text, e)) {
            char err[256];
            value_free(&s->envval);
            free(s->env_text);
            s->env_text = dup_str(e);
            s->env_warned = false;
            if (!parse_value(d, e, &s->envval, err, sizeof err) && !s->env_warned) {
                s->env_warned = true;
                rl_log(RL_LOG_WARN, "settings", "%s: %s; ignored", d->env, err);
            }
        }
        if (s->envval.set)
            return &s->envval;
    }
    if (s->val.set)
        return &s->val;
    if (s->allval.set)
        return &s->allval;
    if (s->gdef.set)
        return &s->gdef;
    if (s->prof.set)
        return &s->prof;
    builtin_default(s, dflt);
    return dflt;
}

bool rl_setting_env_error(const char *key, char *err, size_t errsz)
{
    pthread_mutex_lock(&g_lock);
    slot *s = find(key);
    const char *e = s && s->def->env ? getenv(s->def->env) : NULL;
    bool bad = false;
    if (e && *e) {
        value v = { 0 };
        char msg[256] = "";
        if (!parse_value(s->def, e, &v, msg, sizeof msg)) {
            snprintf(err, errsz, "%s: %s", s->def->env, msg);
            bad = true;
        } else {
            value_free(&v);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return bad;
}

/** @brief Stores s's effective value in its cell. Lock held. */
static void cell_sync(slot *s)
{
    value d;
    const value *v = effective(s, &d);
    uint64_t bits = (uint64_t)v->i;
    if (s->def->type == RL_SETTING_FLOAT)
        memcpy(&bits, &v->f, sizeof bits);
    else if (s->def->type == RL_SETTING_BOOL)
        bits = v->i != 0;
    if (bits != __atomic_load_n(&s->cell, __ATOMIC_RELAXED) &&
        (!strcmp(s->def->key, "video.render_resolution") || !strcmp(s->def->key, "video.auto_resolution")))
        g_tuning_revision++;
    __atomic_store_n(&s->cell, bits, __ATOMIC_RELAXED);
}

uint64_t rl_setting_cached(const char *key, rl_setting_type type, rl_setting_cache *c)
{
    uint64_t gen = __atomic_load_n(&g_resets, __ATOMIC_ACQUIRE) + 1;
    const uint64_t *cell = __atomic_load_n(&c->cell, __ATOMIC_ACQUIRE);
    if (!cell || __atomic_load_n(&c->gen, __ATOMIC_ACQUIRE) != gen) {
        pthread_mutex_lock(&g_lock);
        slot *s = typed(key, type);
        if (s)
            cell_sync(s);
        pthread_mutex_unlock(&g_lock);
        /* A key not declared yet (read between a reset and the declarations) is not kept: the next read looks again. */
        if (!s)
            return 0;
        cell = &s->cell;
        __atomic_store_n(&c->gen, gen, __ATOMIC_RELEASE);
        __atomic_store_n(&c->cell, cell, __ATOMIC_RELEASE);
    }
    return __atomic_load_n(cell, __ATOMIC_RELAXED);
}

const uint64_t *rl_setting_cell(const char *key, rl_setting_type type)
{
    static const uint64_t none;
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, type);
    if (s)
        cell_sync(s);
    pthread_mutex_unlock(&g_lock);
    return s ? &s->cell : &none;
}

size_t rl_settings_count(void)
{
    pthread_mutex_lock(&g_lock);
    size_t n = g_nslots;
    pthread_mutex_unlock(&g_lock);
    return n;
}

const rl_setting_def *rl_settings_def_at(size_t index)
{
    pthread_mutex_lock(&g_lock);
    const rl_setting_def *d = index < g_nslots ? slot_at(index)->def : NULL;
    pthread_mutex_unlock(&g_lock);
    return d;
}

static bool presentation_choice(const char *key)
{
    return !strncmp(key, "picture.", 8) || !strcmp(key, "n64.picture.upscale") ||
           !strcmp(key, "n64.picture.crop_overscan") || !strcmp(key, "gpu.math");
}

size_t rl_settings_check_rules(char *why, size_t size)
{
    size_t bad = 0, used = 0;
    if (size)
        why[0] = 0;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < g_nslots; i++) {
        const rl_setting_def *d = slot_at(i)->def;
        if (d->audience == RL_AUDIENCE_DEBUG)
            continue;
        const char *desc = d->description, *reason = NULL;
        if (d->kind == RL_SETTING_FIX)
            reason = "a fix must have the debug audience";
        else if (desc && (strstr(desc, "workaround") || strstr(desc, "Workaround")))
            reason = "a workaround must have the debug audience";
        else if (desc && strstr(desc, "changes the picture from the console's") && !presentation_choice(d->key))
            reason = "a non-presentation accuracy knob must have the debug audience";
        if (!reason)
            continue;
        ++bad;
        if (used < size) {
            int n = snprintf(why + used, size - used, "%s%s: %s", used ? "; " : "", d->key, reason);
            if (n > 0)
                used += (size_t)n < size - used ? (size_t)n : size - used - 1;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return bad;
}

const rl_setting_def *rl_settings_def(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = key ? find(key) : NULL;
    const rl_setting_def *d = s ? s->def : NULL;
    pthread_mutex_unlock(&g_lock);
    return d;
}

rl_setting_source rl_setting_source_of(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = key ? find(key) : NULL;
    rl_setting_source r = RL_SOURCE_DEFAULT;
    if (s) {
        value d;
        const value *v = effective(s, &d);
        r = v == &s->envval ? RL_SOURCE_ENV : v == &s->val ? RL_SOURCE_GAME : v == &s->allval ? RL_SOURCE_ALL_GAMES
                                                                                                : RL_SOURCE_DEFAULT;
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

bool rl_setting_has_game_default(const char *key)
{
    pthread_mutex_lock(&g_lock);
    const slot *s = key ? find(key) : NULL;
    bool declared = s && s->gdef.set;
    pthread_mutex_unlock(&g_lock);
    return declared;
}

static void value_text(const rl_setting_def *def, const value *v, char *out, size_t size, int float_digits)
{
    switch (def->type) {
    case RL_SETTING_BOOL:
        snprintf(out, size, "%s", v->i ? "true" : "false");
        break;
    case RL_SETTING_INT:
        snprintf(out, size, "%lld", (long long)v->i);
        break;
    case RL_SETTING_FLOAT:
        snprintf(out, size, "%.*g", float_digits, v->f);
        break;
    case RL_SETTING_ENUM:
        snprintf(out, size, "%s", v->i >= 0 && (uint64_t)v->i < def->nchoices ? def->choices[v->i] : "");
        break;
    default:
        snprintf(out, size, "%s", v->s ? v->s : "");
        break;
    }
}

bool rl_settings_save_layer_text(const char *key, char *out, size_t size)
{
    bool all = save_uses_all(key);
    pthread_mutex_lock(&g_lock);
    const slot *s = find(key);
    const value *v = NULL;
    if (s) {
        if (s->has_pending && s->pending_all == all)
            v = &s->pending;
        else
            v = all ? &s->allval : &s->val;
    }
    bool set = v && v->set;
    if (set)
        value_text(s->def, v, out, size, 17);
    pthread_mutex_unlock(&g_lock);
    return set;
}

bool rl_setting_text(const char *key, rl_setting_source layer, char *out, size_t size)
{
    pthread_mutex_lock(&g_lock);
    slot *s = key ? find(key) : NULL;
    if (!s) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    value d;
    const value *v = effective(s, &d);
    if ((v == &s->envval && layer < RL_SOURCE_ENV) || (v == &s->val && layer < RL_SOURCE_GAME))
        v = s->allval.set && layer >= RL_SOURCE_ALL_GAMES ? &s->allval : NULL;
    if (v == &s->allval && layer < RL_SOURCE_ALL_GAMES)
        v = NULL;
    /* A live value set since the last frame boundary (rl_settings_frame publishes it) is what the setting says now:
       the settings screen holds the game, so no frame publishes it while the screen shows, and a row that read the
       published value would show the old one and step again from it. The cell keeps the published value. */
    if (s->has_pending && s->pending.set && v != &s->envval) {
        if (!s->pending_all && layer >= RL_SOURCE_GAME)
            v = &s->pending;
        else if (s->pending_all && layer >= RL_SOURCE_ALL_GAMES && v != &s->val)
            v = &s->pending;
    }
    if (!v && s->gdef.set)
        v = &s->gdef;
    if (!v) {
        builtin_default(s, &d);
        v = &d;
    }
    value_text(s->def, v, out, size, 6);
    pthread_mutex_unlock(&g_lock);
    return true;
}

bool rl_setting_bool(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_BOOL);
    value d;
    bool r = s && effective(s, &d)->i != 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

int64_t rl_setting_int(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_INT);
    value d;
    int64_t r = s ? effective(s, &d)->i : 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

double rl_setting_float(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_FLOAT);
    value d;
    double r = s ? effective(s, &d)->f : 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

uint32_t rl_setting_enum(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_ENUM);
    value d;
    uint32_t r = s ? (uint32_t)effective(s, &d)->i : 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}

int64_t rl_setting_choice(const char *key, const char *name)
{
    int64_t r = -1;
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_ENUM);
    for (uint32_t i = 0; s && name && i < s->def->nchoices; i++)
        if (!strcmp(s->def->choices[i], name)) {
            r = i;
            break;
        }
    pthread_mutex_unlock(&g_lock);
    return r;
}

const char *rl_setting_str(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_STRING);
    value d;
    const char *r = s ? effective(s, &d)->s : "";
    pthread_mutex_unlock(&g_lock);
    return r;
}

const char *rl_setting_binding(const char *key)
{
    pthread_mutex_lock(&g_lock);
    slot *s = typed(key, RL_SETTING_BINDING);
    value d;
    const char *r = s ? effective(s, &d)->s : "";
    pthread_mutex_unlock(&g_lock);
    return r;
}

void rl_settings_dump(FILE *out)
{
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < g_nslots; i++) {
        slot *s = slot_at(i);
        value d;
        const value *v = effective(s, &d);
        const char *src = s->envval.set ? "env" : s->val.set ? "set" : s->gdef.set ? "game" : "default";
        if (!strcmp(s->def->key, "text_entry.text") || !strcmp(s->def->key, "text_entry.default") ||
            !strcmp(s->def->key, "user.name")) {
            fprintf(out, "%s = %s (%s)\n", s->def->key, v->s && *v->s ? "<redacted>" : "", src);
            continue;
        }
        switch (s->def->type) {
        case RL_SETTING_BOOL:
            fprintf(out, "%s = %s (%s)\n", s->def->key, v->i ? "true" : "false", src);
            break;
        case RL_SETTING_INT:
            fprintf(out, "%s = %lld (%s)\n", s->def->key, (long long)v->i, src);
            break;
        case RL_SETTING_FLOAT:
            fprintf(out, "%s = %g (%s)\n", s->def->key, v->f, src);
            break;
        case RL_SETTING_ENUM:
            fprintf(out, "%s = %s (%s)\n", s->def->key,
                    v->i >= 0 && (size_t)v->i < s->def->nchoices ? s->def->choices[v->i] : "?", src);
            break;
        default:
            fprintf(out, "%s = %s (%s)\n", s->def->key, v->s ? v->s : "", src);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

typedef struct sink {
    char *buf;
    size_t size, len;
} sink;

static void put(sink *k, const char *s, size_t n)
{
    if (k->len < k->size && k->buf) {
        size_t room = k->size - k->len - 1;
        memcpy(k->buf + k->len, s, n < room ? n : room);
    }
    k->len += n;
}

static void puts_(sink *k, const char *s) { put(k, s, strlen(s)); }

static void put_json_str(sink *k, const char *s)
{
    puts_(k, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char tmp[8];
        if (c == '"' || c == '\\') {
            tmp[0] = '\\';
            tmp[1] = (char)c;
            put(k, tmp, 2);
        } else if (c < 0x20) {
            put(k, tmp, (size_t)snprintf(tmp, sizeof tmp, "\\u%04x", c));
        } else {
            put(k, (const char *)&c, 1);
        }
    }
    puts_(k, "\"");
}

static void put_fmt(sink *k, const char *fmt, ...) RL_PRINTF(2, 3);
static void put_fmt(sink *k, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    put(k, tmp, n <= 0 ? 0 : (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

static void put_field(sink *k, const char *name, const char *val)
{
    put_fmt(k, ",\"%s\":", name);
    put_json_str(k, val ? val : "");
}

/** @brief Writes `,"name":[...]` with the n strings of list, NULL entries as "". */
static void put_list(sink *k, const char *name, const char *const *list, uint32_t n)
{
    put_fmt(k, ",\"%s\":[", name);
    for (uint32_t i = 0; i < n; i++) {
        if (i)
            puts_(k, ",");
        put_json_str(k, list[i] ? list[i] : "");
    }
    puts_(k, "]");
}

size_t rl_settings_schema_json(char *buf, size_t size)
{
    static const char *const types[] = { "bool", "int", "float", "enum", "string", "key_binding", "action" };
    sink k = { buf, size, 0 };
    pthread_mutex_lock(&g_lock);
    puts_(&k, "[");
    for (size_t i = 0; i < g_nslots; i++) {
        const rl_setting_def *d = slot_at(i)->def;
        puts_(&k, i ? ",{\"key\":" : "{\"key\":");
        put_json_str(&k, d->key);
        put_fmt(&k, ",\"type\":\"%s\"", types[d->type]);
        put_field(&k, "label", d->label);
        put_field(&k, "description", d->description);
        put_fmt(&k, ",\"apply\":\"%s\"", d->apply == RL_APPLY_START ? "start" : "live");
        const value *g = slot_at(i)->gdef.set ? &slot_at(i)->gdef : NULL;
        const int64_t def_int = g ? g->i : d->def_int;
        switch (d->type) {
        case RL_SETTING_BOOL:
            put_fmt(&k, ",\"default\":%s", def_int ? "true" : "false");
            break;
        case RL_SETTING_INT:
            put_fmt(&k, ",\"default\":%lld,\"min\":%lld,\"max\":%lld,\"step\":%lld", (long long)def_int,
                    (long long)d->min_int, (long long)d->max_int, (long long)d->step_int);
            break;
        case RL_SETTING_FLOAT:
            put_fmt(&k, ",\"default\":%.17g,\"min\":%.17g,\"max\":%.17g,\"step\":%.17g", g ? g->f : d->def_float,
                    d->min_float, d->max_float, d->step_float);
            break;
        case RL_SETTING_ENUM:
            puts_(&k, ",\"default\":");
            put_json_str(&k, d->choices[def_int]);
            puts_(&k, ",\"choices\":[");
            for (uint32_t c = 0; c < d->nchoices; c++) {
                if (c)
                    puts_(&k, ",");
                put_json_str(&k, d->choices[c]);
            }
            puts_(&k, "]");
            break;
        case RL_SETTING_STRING:
            put_field(&k, "default", g ? g->s : d->def_str);
            break;
        case RL_SETTING_BINDING:
            put_field(&k, "default", g ? g->s : d->def_str);
            break;
        case RL_SETTING_ACTION:
            puts_(&k, ",\"default\":null");
            if (d->nchoices)
                put_field(&k, "button", d->choices[0]);
            break;
        }
        if (d->type == RL_SETTING_ENUM && d->choice_labels)
            put_list(&k, "choice_labels", d->choice_labels, d->nchoices);
        if (d->type == RL_SETTING_ENUM && d->choice_help)
            put_list(&k, "choice_help", d->choice_help, d->nchoices);
        if (d->audience != RL_AUDIENCE_PLAYER)
            put_fmt(&k, ",\"audience\":\"%s\"", d->audience == RL_AUDIENCE_ADVANCED ? "advanced" : "debug");
        if (d->page && *d->page)
            put_field(&k, "page", d->page);
        if (d->order)
            put_fmt(&k, ",\"order\":%d", (int)d->order);
        if (d->hosts) {
            static const char *const hosts[] = { "desktop", "android", "ios" };
            puts_(&k, ",\"hosts\":[");
            for (uint32_t b = 0, n = 0; b < 3; b++)
                if (d->hosts & (1u << b)) {
                    puts_(&k, n++ ? ",\"" : "\"");
                    puts_(&k, hosts[b]);
                    puts_(&k, "\"");
                }
            puts_(&k, "]");
        }
        if (d->scope == RL_SCOPE_DEVICE)
            puts_(&k, ",\"scope\":\"device\"");
        if (d->game_only)
            puts_(&k, ",\"game_only\":true");
        if (d->guests && *d->guests) {
            puts_(&k, ",\"guests\":[");
            for (const char *gu = d->guests, *e; *gu; gu = *e ? e + 1 : e) {
                e = strchr(gu, ',');
                if (!e)
                    e = gu + strlen(gu);
                if (gu != d->guests)
                    puts_(&k, ",");
                puts_(&k, "\"");
                put(&k, gu, (size_t)(e - gu));
                puts_(&k, "\"");
            }
            puts_(&k, "]");
        }
        if (d->help && *d->help)
            put_field(&k, "help", d->help);
        if (d->section && *d->section)
            put_field(&k, "section", d->section);
        if (d->owner && *d->owner)
            put_field(&k, "mod", d->owner);
        if (d->shown_when && *d->shown_when)
            put_field(&k, "shown_when", d->shown_when);
        if (d->locked_when && *d->locked_when)
            put_field(&k, "locked_when", d->locked_when);
        if (d->locked_note && *d->locked_note)
            put_field(&k, "locked_note", d->locked_note);
        if (d->number_format && *d->number_format)
            put_field(&k, "number_format", d->number_format);
        if (d->env)
            put_field(&k, "env", d->env);
        puts_(&k, "}");
    }
    puts_(&k, "]");
    pthread_mutex_unlock(&g_lock);
    if (k.buf && k.size)
        k.buf[k.len < k.size ? k.len : k.size - 1] = 0;
    return k.len;
}

static bool absolute(const char *p, rl_dir_os os)
{
    if (!p || !*p)
        return false;
    if (os == RL_DIR_WINDOWS)
        return (p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) || (p[0] == '\\' && p[1] == '\\');
    return p[0] == '/';
}

bool rl_settings_dir_for(char *out, size_t size, rl_dir_os os, const char *app, const char *home,
                         const char *xdg_data, const char *appdata)
{
    bool win = os == RL_DIR_WINDOWS || os == RL_DIR_WINDOWS_LOCAL;
    char sep = win ? '\\' : '/';
    char base[4096];
    int n;
    if (!app || !*app || strpbrk(app, "/\\") || !strcmp(app, ".") || !strcmp(app, ".."))
        return false;
    switch (os) {
    case RL_DIR_MACOS:
        if (!absolute(home, os))
            return false;
        n = snprintf(base, sizeof base, "%s/Library/Application Support", home);
        break;
    case RL_DIR_WINDOWS:
    case RL_DIR_WINDOWS_LOCAL:
        if (absolute(appdata, RL_DIR_WINDOWS))
            n = snprintf(base, sizeof base, "%s", appdata);
        else if (absolute(home, RL_DIR_WINDOWS))
            n = snprintf(base, sizeof base, "%s\\AppData\\%s", home, os == RL_DIR_WINDOWS_LOCAL ? "Local" : "Roaming");
        else
            return false;
        break;
    default:
        if (absolute(xdg_data, os))
            n = snprintf(base, sizeof base, "%s", xdg_data);
        else if (absolute(home, os))
            n = snprintf(base, sizeof base, "%s/.local/share", home);
        else
            return false;
        break;
    }
    if (n < 0 || (size_t)n >= sizeof base)
        return false;
    while (n > 1 && (base[n - 1] == '/' || base[n - 1] == '\\'))
        base[--n] = 0;
    n = snprintf(out, size, "%s%c%s", base, sep, app);
    return n > 0 && (size_t)n < size;
}

bool rl_settings_user_dir(char *out, size_t size, const char *app)
{
#if defined(_WIN32)
    return rl_settings_dir_for(out, size, RL_DIR_WINDOWS, app, getenv("USERPROFILE"), NULL, getenv("APPDATA"));
#elif defined(__APPLE__)
    return rl_settings_dir_for(out, size, RL_DIR_MACOS, app, getenv("HOME"), NULL, NULL);
#else
    return rl_settings_dir_for(out, size, RL_DIR_XDG, app, getenv("HOME"), getenv("XDG_DATA_HOME"), NULL);
#endif
}

bool rl_settings_local_user_dir(char *out, size_t size, const char *app)
{
#if defined(_WIN32)
    return rl_settings_dir_for(out, size, RL_DIR_WINDOWS_LOCAL, app, getenv("USERPROFILE"), NULL, getenv("LOCALAPPDATA"));
#else
    return rl_settings_user_dir(out, size, app);
#endif
}

void rl_settings_set_app(const char *app)
{
    pthread_mutex_lock(&g_lock);
    free(g_app);
    g_app = app && *app ? dup_str(app) : NULL;
    pthread_mutex_unlock(&g_lock);
}

const char *rl_settings_app(void) { return g_app; }

bool rl_settings_user_file(char *out, size_t size)
{
    char dir[4096];
    /* a game named by rl_settings_set_game keeps its settings in relift's folder even when the program names no app
       (the guests that keep their saves beside the ROM) */
    const char *app = g_app ? g_app : g_game ? "relift" : NULL;
    if (!app || !rl_settings_user_dir(dir, sizeof dir, app))
        return false;
    int n = snprintf(out, size, "%s" RL_SETTINGS_SEP "settings.json", dir);
    return n > 0 && (size_t)n < size;
}

bool relift_setting_bool(const char *key) { return rl_setting_bool(key); }
int64_t relift_setting_int(const char *key) { return rl_setting_int(key); }
double relift_setting_float(const char *key) { return rl_setting_float(key); }
uint32_t relift_setting_enum(const char *key) { return rl_setting_enum(key); }
bool relift_setting_is(const char *key, const char *choice)
{
    int64_t i = rl_setting_choice(key, choice);
    return i >= 0 && rl_setting_enum(key) == (uint32_t)i;
}
const char *relift_setting_str(const char *key) { return rl_setting_str(key); }
const char *relift_setting_binding(const char *key)
{
    return rl_setting_binding(key);
}

float relift_setting_binding_value(const char *key)
{
    return rl_ports_read_binding(rl_setting_binding(key), 0);
}

size_t rl_settings_mod_count(void)
{
    pthread_mutex_lock(&g_lock);
    size_t n = g_nmods;
    pthread_mutex_unlock(&g_lock);
    return n;
}

const char *rl_settings_mod(size_t index)
{
    pthread_mutex_lock(&g_lock);
    const char *p = index < g_nmods ? g_mods[index] : NULL;
    pthread_mutex_unlock(&g_lock);
    return p;
}

uint32_t rl_render_resolution_lines(void)
{
    int64_t v = rl_setting_int("video.render_resolution");
    return v > 0 ? (uint32_t)v : 0;
}

static _Atomic uint32_t g_window_lines;

void rl_render_window_size_set(uint32_t width, uint32_t height)
{
    uint64_t fitted = ((uint64_t)width * 9 + 8) / 16;
    g_window_lines = fitted < height ? (uint32_t)fitted : height;
}

uint32_t rl_render_window_lines(void) { return g_window_lines; }

static rl_render_sizes_fn g_render_sizes;

void rl_render_sizes_register(rl_render_sizes_fn fn) { g_render_sizes = fn; }

size_t rl_render_sizes(rl_render_size *out, size_t max)
{
    return g_render_sizes ? g_render_sizes(out, max) : 0;
}
