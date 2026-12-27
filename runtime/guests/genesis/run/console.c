#include "genesismain.h"
#include "m68k.h"

int md_start(md_machine *m, const md_machine_config *cfg)
{
    static rl_guest_desc guest = {.page_size = 4096, .address_bits = 32};
    guest.name = cfg->guest_name ? cfg->guest_name : "genesis";
    guest.tick_hz = cfg->pal ? MD_MCLK_PAL : MD_MCLK_NTSC;
    if (rl_core_init(&guest, rl_m68k_cpu()))
        return 1;
    return md_machine_init(m, cfg);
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
