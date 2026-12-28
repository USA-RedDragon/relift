#ifndef RELIFT_GB_PICTURE_H
#define RELIFT_GB_PICTURE_H

#include "../gbdev_abi.h"
#include <relift/menu.h>
#include "picture_settings.h"

#define RL_GB_LCD_W 160u
#define RL_GB_LCD_H 144u
#define RL_GB_SGB_W 256u
#define RL_GB_SGB_H 224u

static inline const rl_menu_picture_preview *rl_gb_picture_preview(void)
{
    static const rl_menu_picture_preview preview = {
        .choice = RL_GB_BORDER_SETTING,
        .secondary = "video.gb_color_correction",
        .absent_help = "This game has not uploaded a border.",
        .normal_caption = "Game Boy picture only.",
        .expanded_caption = "Game Boy picture inside the border. Border artwork may cover parts of the picture.",
    };
    return &preview;
}

typedef struct rl_gb_picture {
    uint8_t composite[RL_GB_SGB_W * RL_GB_SGB_H * 3];
} rl_gb_picture;

static inline const uint8_t *rl_gb_picture_get(rl_gb_picture *p, rlgbd *h, bool preview, uint32_t *width, uint32_t *height)
{
    const uint8_t *lcd = rlgbd_frame_rgb(h);
    bool enabled = rl_setting_bool(RL_GB_BORDER_SETTING);
    bool ready = (enabled || preview) && rlgbd_sgb_frame_rgb(h, p->composite, sizeof p->composite);
    if (preview)
        rl_menu_publish_picture(lcd, RL_GB_LCD_W, RL_GB_LCD_H, ready ? p->composite : NULL, RL_GB_SGB_W, RL_GB_SGB_H);
    if (ready && enabled) {
        *width = RL_GB_SGB_W;
        *height = RL_GB_SGB_H;
        return p->composite;
    }
    *width = RL_GB_LCD_W;
    *height = RL_GB_LCD_H;
    return lcd;
}

#endif
