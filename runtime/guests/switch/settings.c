/**
 * @file settings.c
 * @brief The settings of the Switch layer: the vsync, the graphics memory
 * pools, the address space layout, the fixed-step clock for tests, local
 * wireless play and pointer authentication.
 */
#include "hid_priv.h"
#include "services.h"
#include "am.h"
#include "nfc.h"
#include "vk.h"

#include <relift/arm64/pac.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

static const char *const g_layout[] = { "compact", "console" };
static const char *const g_memory[] = { "auto", "import", "mirror", "placed" };

static const char *const g_pac_choices[] = { "fast", "qarma5" };
static const char *const g_net_modes[] = { "off", "lan" };
static const char *const g_console_modes[] = { "handheld", "docked" };
static const char *const g_nfc_tap[] = { "Tap" };
static const char *const g_nfc_remove[] = { "Remove" };
static const char *const g_console_mode_labels[] = { "Handheld mode", "TV mode (docked)" };
static const char *const g_console_mode_help[] = {
    "Lighter on the GPU. The picture the game draws for the console's own screen",
    "Sharper picture. Needs a stronger GPU",
};

const char *const rl_switch_language_codes[RL_SWITCH_LANGUAGES] = {
    "ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419",
    "zh-Hans", "zh-Hant", "pt-BR",
};

static const char *const g_language_labels[] = {
    "Japanese", "American English", "French", "German", "Italian", "Spanish", "Chinese", "Korean", "Dutch",
    "Portuguese", "Russian", "Taiwanese", "British English", "Canadian French", "Latin American Spanish",
    "Simplified Chinese", "Traditional Chinese", "Brazilian Portuguese",
};

static const char *const g_ui_nvn_memory_labels[] = { "Automatic", "Shared", "Copied", "Placed" };
static const char *const g_ui_kernel_layout_labels[] = { "Compact", "As on the console" };
static const char *const g_ui_net_mode_labels[] = { "Off", "Over your network" };
static const char *const g_ui_net_mode_help[] = {
    "The game finds no one nearby",
    "Other relift games and consoles with ldn_mitm on the same network can join",
};

static const char *const g_joycon_mouse[] = { "auto", "right", "left", "off" };

static const rl_setting_def g_defs[] = {
    {
        .key = "input.joycon_mouse",
        .type = RL_SETTING_ENUM,
        .label = "Joy-Con mouse",
        .description = "Which Joy-Con a Switch 2 game sees as a mouse: right, left, auto (right unless the game "
                       "asks only for left), or off. Games that do not use Joy-Con mouse are unaffected",
        .env = "RELIFT_JOYCON_MOUSE",
        .choices = g_joycon_mouse,
        .nchoices = 4,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "input.joycon_mouse_speed",
        .type = RL_SETTING_FLOAT,
        .label = "Joy-Con mouse speed",
        .description = "How many pointer units one host mouse count moves the Joy-Con mouse",
        .env = "RELIFT_JOYCON_MOUSE_SPEED",
        .def_float = 1.0,
        .min_float = 0.1,
        .max_float = 10.0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "vi.follow_display",
        .type = RL_SETTING_BOOL,
        .label = "Match the screen's refresh",
        .description = "Keep the game's 60 Hz vsync in step with the display, where the host reports when it shows a "
                       "frame, so no frame is shown twice or dropped when the display runs slightly off 60 Hz",
        .env = "RELIFT_VI_FOLLOW_DISPLAY",
        .def_int = 1,
        .page = "Graphics",
        .order = 60,
        .help = "Keeps motion smooth by matching the game to the screen",
    },
    {
        .key = "nvn.memory",
        .type = RL_SETTING_ENUM,
        .label = "Graphics memory pools",
        .description = "How the game's graphics memory pools reach the host graphics device. import: the device uses the "
                       "game's pages in place (needs VK_EXT_external_memory_host); placed: device memory takes the "
                       "place of the game's pages at their own addresses (needs VK_EXT_map_memory_placed), so the "
                       "game and the device share them as with an import; mirror: each pool gets a device copy "
                       "that the layer keeps equal at the game's sync points, for devices with neither (some "
                       "Android drivers, MoltenVK) and for GPU capture tools that hide them. auto: import where the "
                       "device has it, else placed, else mirror",
        .env = "RELIFT_NVN_MEMORY",
        .choices = g_memory,
        .nchoices = 4,
        .audience = RL_AUDIENCE_DEBUG,
        .choice_labels = g_ui_nvn_memory_labels,
    },
    {
        .key = "kernel.layout",
        .type = RL_SETTING_ENUM,
        .label = "Address space layout",
        .description = "compact: the regions the game uses packed at the lowest bases, so less host address space is "
                       "reserved; console: the console's exact region sizes",
        .env = "RELIFT_KERNEL_LAYOUT",
        .choices = g_layout,
        .nchoices = 2,
        .audience = RL_AUDIENCE_DEBUG,
        .choice_labels = g_ui_kernel_layout_labels,
    },
    {
        .key = "clock.fixed_step",
        .type = RL_SETTING_BOOL,
        .label = "Fixed-step clock (testing)",
        .description = "For tests: run one guest thread at a time on a guest clock that only the game's progress moves, "
                       "so two runs with the same input script show the same frames. Slower; vi.follow_display is off",
        .env = "RELIFT_FIXED_STEP",
        .def_int = 0,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "net.mode",
        .type = RL_SETTING_ENUM,
        .label = "Local wireless play",
        .description = "off: the game finds no one to play with nearby. lan: the game's local wireless sessions run over "
                       "the host's network with the ldn_mitm LAN protocol, so other relift instances and consoles "
                       "running ldn_mitm on the same network can join; the game's sockets reach only the members of "
                       "the session it is in",
        .env = "RELIFT_NET",
        .choices = g_net_modes,
        .nchoices = 2,
        .page = "Network",
        .order = 10,
        .help = "Play with others nearby over your network",
        .choice_labels = g_ui_net_mode_labels,
        .choice_help = g_ui_net_mode_help,
    },
    {
        .key = "user.name",
        .type = RL_SETTING_STRING,
        .label = "Player name",
        .description = "The name of the console's user, which the game shows for this player, also to other players "
                       "in local wireless play (up to 31 bytes). Empty: relift",
        .env = "RELIFT_USER_NAME",
        .page = "Console",
        .order = 20,
        .help = "The name the game shows for you, also to other players",
    },
    {
        .key = "net.interface",
        .type = RL_SETTING_STRING,
        .label = "Network for local play",
        .description = "The host network interface (a name or one of its IPv4 addresses) local wireless play uses. "
                       "Empty: the first interface that is up and has an IPv4 address that is not loopback",
        .env = "RELIFT_NET_IF",
        .page = "Network",
        .order = 20,
        .hosts = RL_HOST_DESKTOP,
        .help = "Empty picks the first network that works",
    },
    {
        .key = "cpu.pac",
        .type = RL_SETTING_ENUM,
        .label = "Pointer authentication cipher",
        .description = "fast is a keyed hash; qarma5 is the console's QARMA5. A game sees the same behavior with "
                       "either, since it cannot learn the keys",
        .env = "RELIFT_PAC",
        .choices = g_pac_choices,
        .nchoices = 2,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "cpu.pac_seed",
        .type = RL_SETTING_INT,
        .label = "Pointer authentication key seed",
        .description = "The seed of the process's pointer authentication keys, which the console picks at random",
        .env = "RELIFT_PAC_SEED",
        .min_int = 0,
        .max_int = INT64_MAX,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "debug.hang_after",
        .type = RL_SETTING_INT,
        .label = "Hang report after",
        .description = "Debugging: write the hang report to the log, once per stall, when a guest thread has waited for "
                       "one mutex longer than this many seconds and no guest thread was woken for as long. 0: off "
                       "(SIGUSR2 still asks for a report)",
        .env = "RELIFT_HANG_AFTER",
        .def_int = 60,
        .min_int = 0,
        .max_int = 86400,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "system.console_mode",
        .type = RL_SETTING_ENUM,
        .label = "Console mode",
        .description = "Whether the console is docked to a TV or held in the hands, which the game reads as the "
                       "console's operation and performance mode. docked: the game renders for a TV, usually sharper "
                       "and costlier on the GPU; handheld: it renders for the built-in screen, usually lighter. The "
                       "same default on every host. A run can switch while the game runs (rl_am_set_operation_mode, or "
                       "the input script controls console.docked and console.handheld)",
        .env = "RELIFT_CONSOLE_MODE",
        .apply = RL_APPLY_LIVE,
        .choices = g_console_modes,
        .nchoices = 2,
        .page = "Graphics",
        .order = 45,
        .help = "Lighter on the GPU in handheld mode, sharper on a TV",
        .choice_labels = g_console_mode_labels,
        .choice_help = g_console_mode_help,
    },
    {
        .key = "system.language",
        .type = RL_SETTING_ENUM,
        .label = "Game language",
        .description = "The console's language, which the game reads to pick its texts and voices (set's language "
                       "code and am's desired language). A game without that language falls back to its own choice",
        .env = "RELIFT_SYSTEM_LANGUAGE",
        .apply = RL_APPLY_START,
        .def_int = 1,
        .choices = rl_switch_language_codes,
        .nchoices = RL_SWITCH_LANGUAGES,
        .page = "Console",
        .order = 20,
        .help = "The language the game shows",
        .choice_labels = g_language_labels,
    },
    {
        .key = "nfc.tag",
        .type = RL_SETTING_STRING,
        .label = "Synthetic NFC tag",
        .description = "Path to a relift synthetic NFC fixture. Use Tap tag to present the selected fixture.",
        .env = "RELIFT_NFC_TAG",
        .apply = RL_APPLY_LIVE,
        .page = "NFC",
        .order = 10,
    },
    {
        .key = "nfc.tap",
        .type = RL_SETTING_ACTION,
        .label = "Tap tag",
        .description = "Present the selected synthetic fixture to the virtual reader.",
        .choices = g_nfc_tap,
        .nchoices = 1,
        .page = "NFC",
        .order = 20,
    },
    {
        .key = "nfc.remove",
        .type = RL_SETTING_ACTION,
        .label = "Remove tag",
        .description = "Remove the current tag from the virtual reader.",
        .choices = g_nfc_remove,
        .nchoices = 1,
        .page = "NFC",
        .order = 30,
    },
};

static void nfc_setting_changed(void *user, const char *key)
{
    (void)user;
    if (!key)
        return;
    if (!strcmp(key, "nfc.tap")) {
        const char *path = rl_setting_str("nfc.tag");
        if (!*path || !rl_nfc_tap(path))
            rl_log(RL_LOG_WARN, "nfp", "could not load the selected synthetic NFC fixture");
    } else if (!strcmp(key, "nfc.remove")) {
        rl_nfc_remove();
    }
}

void rl_switch_apply_pac_settings(void)
{
    rl_pac_seed((uint64_t)rl_setting_int("cpu.pac_seed"));
    rl_pac_mode = rl_setting_enum("cpu.pac") == 1 ? RL_PAC_QARMA5 : RL_PAC_FAST;
}

void rl_switch_declare_settings(void)
{
    rl_settings_declare_runtime();
    rl_vk_declare_settings();
    rl_settings_declare(g_defs, sizeof g_defs / sizeof g_defs[0]);
    rl_settings_watch(nfc_setting_changed, NULL);
    rl_render_sizes_register(rl_switch_render_sizes);
    rl_touchpad_declare(rl_switch_touchpad());
}
