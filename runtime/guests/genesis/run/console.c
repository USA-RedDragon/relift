#include "genesismain.h"
#include "m68k.h"
#include <relift/settings.h>
#include <string.h>

bool md_console_declare(void)
{
    static const rl_setting_def board = {
        .key = "genesis.model3_va2", .type = RL_SETTING_BOOL, .label = "Genesis 3 VA2 TAS writes",
        .apply = RL_APPLY_START, .audience = RL_AUDIENCE_DEBUG, .def_int = 0,
    };
    return md_accessories_declare() && rl_settings_declare(&board, 1) >= 0;
}

int md_start(md_machine *m, const md_machine_config *cfg)
{
    static rl_guest_desc guest = {.page_size = 4096, .address_bits = 32};
    guest.name = cfg->guest_name ? cfg->guest_name : "genesis";
    guest.tick_hz = cfg->pal ? MD_MCLK_PAL : MD_MCLK_NTSC;
    if (rl_core_init(&guest, rl_m68k_cpu()))
        return 1;
    md_machine_config resolved = *cfg;
    resolved.model3_va2 = rl_setting_bool("genesis.model3_va2");
    return md_machine_init(m, &resolved);
}

static void rgb_span(uint8_t *rgb, const uint16_t *pixels, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        uint32_t color = md_vdp_rgb(pixels[i]);
        rgb[i * 3] = (uint8_t)(color >> 16);
        rgb[i * 3 + 1] = (uint8_t)(color >> 8);
        rgb[i * 3 + 2] = (uint8_t)color;
    }
}

void md_picture(const md_vdp *vdp, uint8_t *rgb)
{
    rgb_span(rgb, vdp->pixels, vdp->height * MD_VDP_W);
}

void md_dump_picture(const md_vdp *vdp, uint8_t *rgb, uint32_t *width, uint32_t *height)
{
    if (!vdp->io.mode5 || !vdp->test.force_layer || !vdp->last_rows_drawn) {
        *width = MD_VDP_W;
        *height = vdp->height;
        md_picture(vdp, rgb);
        return;
    }
    *width = MD_DUMP_W;
    *height = vdp->height + 1u;
    memset(rgb, 0, MD_DUMP_W * *height * 3u);
    rgb_span(rgb + 14 * 3, vdp->top_border, vdp->row_width[0]);
    for (uint32_t y = 0; y < vdp->height; y++) {
        uint32_t active = vdp->row_width[y];
        uint8_t *row = rgb + ((y + 1u) * MD_DUMP_W + 14u) * 3u;
        rgb_span(row, &vdp->pixels[y * MD_VDP_W], active);
        if (vdp->test.force_layer == 1) {
            if (active == 256)
                rgb_span(row + active * 3, &vdp->pixels[y * MD_VDP_W + active], 14);
        } else if (active) {
            uint32_t left = active == 320 ? 13u : 14u;
            rgb_span(row - left * 3, vdp->left_border[y], left);
            rgb_span(row + active * 3, vdp->right_border[y], 14);
        }
    }
}
