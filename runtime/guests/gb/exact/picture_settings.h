#ifndef RELIFT_GB_PICTURE_SETTINGS_H
#define RELIFT_GB_PICTURE_SETTINGS_H

#include <relift/settings.h>

#define RL_GB_BORDER_SETTING "video.sgb_border"

static inline void rl_gb_picture_declare_settings(void)
{
    static const rl_setting_def g_defs[] = {
        {
            .key = RL_GB_BORDER_SETTING,
            .type = RL_SETTING_BOOL,
            .label = "Super Game Boy border",
            .description = "Shows the border drawn by the game.",
            .apply = RL_APPLY_LIVE,
            .env = "RELIFT_SGB_BORDER",
            .def_int = 1,
            .page = "Picture",
            .order = 0,
            .scope = RL_SCOPE_DEVICE,
            .help = "Shows the border drawn by the game.",
        },
        {
            .key = "video.gb_color_correction",
            .type = RL_SETTING_BOOL,
            .label = "Color correction",
            .description = "Shows the colours as the LCD of the console does. Off: the plain expansion of the "
                           "5-bit channels the game writes",
            .env = "RELIFT_GB_COLOR_CORRECTION",
            .def_int = 1,
            .page = "Picture",
            .order = 10,
            .help = "The colors as the console's screen shows them.",
        },
    };
    rl_settings_declare_runtime();
    rl_settings_declare(g_defs, sizeof g_defs / sizeof g_defs[0]);
}

#endif
