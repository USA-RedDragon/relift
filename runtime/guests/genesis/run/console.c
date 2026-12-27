#include "genesismain.h"
#include "m68k.h"
#include <relift/settings.h>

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

void md_picture(const md_vdp *vdp, uint8_t *rgb)
{
    for (uint32_t i = 0; i < vdp->height * MD_VDP_W; i++) {
        uint32_t color = md_vdp_rgb(vdp->pixels[i]);
        rgb[i * 3] = (uint8_t)(color >> 16);
        rgb[i * 3 + 1] = (uint8_t)(color >> 8);
        rgb[i * 3 + 2] = (uint8_t)color;
    }
}
