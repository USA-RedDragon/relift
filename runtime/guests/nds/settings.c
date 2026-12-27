/**
 * @file settings.c
 * @brief The settings of the DS layer: where the save is kept, the backup
 * chip when the save does not name it, and how the two screens are laid out
 * and scaled in the window, and the LCD's response.
 */
#include "nds_dev.h"

#include <relift/settings.h>

static const char *const g_layouts[] = {"auto",       "stacked",  "side_by_side", "large_top",
                                        "large_bottom", "top_only", "bottom_only"};
static const char *const g_consoles[] = {"auto", "ds", "dsi"};
static const char *const g_displays[] = {"auto", "swapped", "top_both", "bottom_both", "single"};

static const char *const g_ui_video_nds_layout_labels[] = {
    "Automatic",
    "Stacked",
    "Side by side",
    "Large top",
    "Large bottom",
    "Top only",
    "Bottom only",
};
static const char *const g_ui_video_nds_displays_labels[] = {
    "Automatic",
    "Swapped",
    "Top on both",
    "Bottom on both",
    "One display",
};

static const rl_setting_def g_defs[] = {
    {
        .key = "rtc.time",
        .type = RL_SETTING_STRING,
        .label = "RTC start time",
        .description = "Clock start as YYYY-MM-DD HH:MM:SS from 2000 through 2099; empty uses host local time",
        .env = "RELIFT_NDS_RTC_TIME",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "console.mode",
        .type = RL_SETTING_ENUM,
        .label = "Console mode",
        .description = "The console a DSi cartridge starts as. auto: DSi mode, which both DSi-enhanced and DSi-exclusive "
                       "cartridges run in; ds: DS mode, for a DSi-enhanced cartridge only (a DSi-exclusive one does not run "
                       "in DS mode); dsi: DSi mode. A DS cartridge always runs in DS mode",
        .env = "RELIFT_NDS_CONSOLE",
        .choices = g_consoles,
        .nchoices = 3,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "dsi.sd",
        .type = RL_SETTING_STRING,
        .label = "DSi SD card",
        .description = "DSi SD card: image file or native FAT32 seed folder. Empty: no card. "
                       "Image edits are in place. Folder edits persist only in .relift-sd inside the folder, "
                       "not in seed files. Reopening requires the same seed.",
        .env = "RELIFT_NDS_SD",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "dsi.nand",
        .type = RL_SETTING_STRING,
        .label = "DSi NAND",
        .description = "DSi eMMC: decrypted NAND image or native seed folder with main and photo. Empty: no eMMC. "
                       "Image edits are in place. Folder edits persist only in .relift-nand inside the folder, "
                       "not in seed files. Reopening requires the same seed.",
        .env = "RELIFT_NDS_NAND",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "dsi.microphone",
        .type = RL_SETTING_BOOL,
        .label = "DSi capture opt-in",
        .description = "Process setting RELIFT_DSI_MIC=true allows the DSi title to read the host microphone",
        .env = "RELIFT_DSI_MIC",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "save.type",
        .type = RL_SETTING_STRING,
        .label = "Backup chip",
        .description = "The cartridge's backup chip when no save file names it by its length: auto, eeprom512, eeprom8k, "
                       "eeprom64k, eeprom128k, fram8k, fram32k, flash256k, flash512k or flash1m",
        .env = "RELIFT_SAVE_TYPE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "dsi.camera_image",
        .type = RL_SETTING_STRING,
        .label = "DSi camera image",
        .description = "An 8-bit P6 PPM image up to 640x480, only from RELIFT_DSI_CAMERA_IMAGE. Empty: grey bars. No host camera.",
        .env = "RELIFT_DSI_CAMERA_IMAGE",
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "video.nds_layout",
        .apply = RL_APPLY_LIVE,
        .type = RL_SETTING_ENUM,
        .label = "Screen layout",
        .description = "How the two screens share a window. auto: stacked in a tall window, else whichever of "
                       "stacked, side by side and large top shows the most picture, with the bottom screen at least "
                       "twice its size where that is possible; stacked: "
                       "the top screen above the bottom one, as the console holds them; side_by_side: the top screen "
                       "left of the bottom one; large_top and large_bottom: that screen at twice the size and the "
                       "other one small beside or below it; top_only and bottom_only: one screen, swapped with the "
                       "Swap screens control",
        .env = "RELIFT_NDS_LAYOUT",
        .choices = g_layouts,
        .nchoices = 7,
        .page = "Screens",
        .order = 10,
        .help = "How the two screens share the window",
        .choice_labels = g_ui_video_nds_layout_labels,
    },
    {
        .key = "video.nds_displays",
        .apply = RL_APPLY_LIVE,
        .type = RL_SETTING_ENUM,
        .label = "Displays",
        .description = "What the displays show when the device has a second one. auto: the top screen on the first "
                       "display and the bottom screen on the second; swapped: the other way round; top_both and "
                       "bottom_both: that screen on both displays; single: only the first display, with the screen "
                       "layout",
        .env = "RELIFT_NDS_DISPLAYS",
        .choices = g_displays,
        .nchoices = 5,
        .page = "Screens",
        .order = 20,
        .help = "What each display shows when there are two",
        .choice_labels = g_ui_video_nds_displays_labels,
    },
    {
        .key = "video.nds_integer_scale",
        .apply = RL_APPLY_LIVE,
        .type = RL_SETTING_BOOL,
        .label = "Whole-number scaling",
        .description = "Scales the screens by the largest whole multiple that fits the window, so every pixel keeps "
                       "its size. Off: they fill the window with their shape kept",
        .env = "RELIFT_NDS_INTEGER_SCALE",
        .def_int = 0,
        .page = "Screens",
        .order = 30,
        .help = "Every pixel keeps its size",
    },
    {
        .key = "video.nds_lcd_response",
        .apply = RL_APPLY_LIVE,
        .type = RL_SETTING_BOOL,
        .label = "LCD response",
        .description = "Shows a pixel that alternates between two colors on every frame as their mean, the way the "
                       "console's slow LCD does, so a game's flicker transparency looks steady. A pixel that moves or "
                       "changes for good is not touched. Off: every frame is shown as drawn",
        .env = "RELIFT_NDS_LCD_RESPONSE",
        .def_int = 1,
        .page = "Screens",
        .order = 40,
        .help = "Steady flicker effects, the way the console's slow screen shows them",
    },
};

void nds_declare_device_settings(void)
{
    rl_settings_declare(g_defs, sizeof g_defs / sizeof g_defs[0]);
}

void rl_nds_declare_settings(void)
{
    rl_settings_declare_runtime();
    nds_declare_device_settings();
}
