#include "genesismain.h"
#include "m68k.h"
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <string.h>

extern const rl_port_decl md_ports[];
extern const uint32_t md_ports_count;

bool md_declare_pads(void)
{
    return rl_ports_declare(md_ports, md_ports_count) && rl_touchpad_attach(md_ports, "genesis", MD_VDP_W, 224, NULL);
}

enum md_board_profile {
    MD_BOARD_MD1_VA0_VA5, MD_BOARD_MD1_VA4_SAMSUNG,
    MD_BOARD_MD1_VA6, MD_BOARD_MD1_VA65, MD_BOARD_MD1_VA68, MD_BOARD_MD1_VA7_JAPAN,
    MD_BOARD_MD1_VA7_TAIWAN, MD_BOARD_MD1_VA7_EXPORT, MD_BOARD_MD2, MD_BOARD_GENESIS3_VA1, MD_BOARD_GENESIS3_VA2,
};

static const char *const board_profiles[] = {
    [MD_BOARD_MD1_VA0_VA5] = "md1-va0-va5",
    [MD_BOARD_MD1_VA4_SAMSUNG] = "md1-va4-samsung",
    [MD_BOARD_MD1_VA6] = "md1-va6",
    [MD_BOARD_MD1_VA65] = "md1-va65",
    [MD_BOARD_MD1_VA68] = "md1-va68",
    [MD_BOARD_MD1_VA7_JAPAN] = "md1-va7-japan",
    [MD_BOARD_MD1_VA7_TAIWAN] = "md1-va7-taiwan",
    [MD_BOARD_MD1_VA7_EXPORT] = "md1-va7-export",
    [MD_BOARD_MD2] = "md2",
    [MD_BOARD_GENESIS3_VA1] = "genesis3-va1",
    [MD_BOARD_GENESIS3_VA2] = "genesis3-va2",
};

bool md_console_declare(void)
{
    static const rl_setting_def options[] = {
        {.key = "genesis.board", .type = RL_SETTING_ENUM, .label = "Genesis board",
         .apply = RL_APPLY_START, .audience = RL_AUDIENCE_DEBUG, .def_int = MD_BOARD_MD1_VA0_VA5,
         .choices = board_profiles, .nchoices = sizeof board_profiles / sizeof board_profiles[0]},
        {.key = "genesis.ram_seed", .type = RL_SETTING_INT, .label = "Power-on CPU RAM seed (0 clears RAM)",
         .apply = RL_APPLY_START, .audience = RL_AUDIENCE_DEBUG, .min_int = 0, .max_int = INT32_MAX, .def_int = 0},
    };
    return md_accessories_declare() && rl_settings_declare(options, sizeof options / sizeof options[0]) >= 0;
}

int md_start(md_machine *m, const md_machine_config *cfg)
{
    static rl_guest_desc guest = {.page_size = 4096, .address_bits = 32};
    guest.name = cfg->guest_name ? cfg->guest_name : "genesis";
    guest.tick_hz = cfg->pal ? MD_MCLK_PAL : MD_MCLK_NTSC;
    if (rl_core_init(&guest, rl_m68k_cpu()))
        return 1;
    md_machine_config resolved = *cfg;
    uint32_t board = rl_setting_enum("genesis.board");
    resolved.model3_va2 = board == MD_BOARD_GENESIS3_VA2;
    resolved.no_ext_connector = resolved.no_ext_connector || board == MD_BOARD_MD1_VA4_SAMSUNG ||
                                board == MD_BOARD_MD1_VA65 || board == MD_BOARD_MD1_VA68 ||
                                board == MD_BOARD_MD1_VA7_TAIWAN || board == MD_BOARD_MD1_VA7_EXPORT ||
                                board == MD_BOARD_MD2 || board == MD_BOARD_GENESIS3_VA1;
    resolved.ram_seed = (uint32_t)rl_setting_int("genesis.ram_seed");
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
    const md_vdp_underlay *source = vdp->underlay;
    if (!source || !source->pixel)
        return;
    for (uint32_t y = 0; y < vdp->height; y++) {
        for (uint32_t x = 0; x < vdp->row_width[y]; x++) {
            uint32_t i = y * MD_VDP_W + x, color;
            if (!(vdp->pixels[i] & (1u << 11)) || !source->pixel(source->opaque, x, y, &color))
                continue;
            rgb[i * 3] = (uint8_t)(color >> 16);
            rgb[i * 3 + 1] = (uint8_t)(color >> 8);
            rgb[i * 3 + 2] = (uint8_t)color;
        }
    }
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
