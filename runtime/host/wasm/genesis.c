/** @file genesis.c
 * @brief Ordered main and sound CPU fibers on a JSPI host. K carries the two MD_PAD masks, 16 bits each.
 */
#include "channel.h"
#include "genesismain.h"
#include <relift/settings.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef RL_WASM_JSPI
#error "Genesis requires JSPI and an exported __stack_pointer"
#endif

static md_machine machine;
static md_accessories accessories;
static uint8_t rgb[MD_VDP_W * MD_VDP_H * 3];
static uint32_t height = 224;
static bool pal, failed;

int relift_info_main(void) { return 2; }
__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return MD_VDP_W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return height; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void)
{
    return 1000.0 * MD_VDP_LINE_MCLK * (pal ? 313 : 262) / (pal ? MD_MCLK_PAL : MD_MCLK_NTSC);
}

static void flush(void)
{
    if (md_cart_save_flush(&machine.bus)) {
        fprintf(stderr, "relift-genesis: save failed\n");
        failed = true;
    }
}

static bool input(void)
{
    uint32_t pad;
    if (!rl_channel_keys(&pad))
        return false;
    const uint16_t players[RL_INPUT_PADS] = {(uint16_t)pad, (uint16_t)(pad >> 16)};
    const rl_input_snapshot snapshot = {0};
    md_accessories_sample(&accessories, &machine.io, &snapshot, players);
    return true;
}

static bool frame(void *user, md_machine *m, const int16_t *pcm, size_t frames)
{
    (void)user;
    height = m->vdp.height;
    md_picture(&m->vdp, rgb);
    if (!rl_channel_video(MD_VDP_W, (uint16_t)height, rgb) || !rl_channel_audio(48000, 2, pcm, frames))
        failed = true;
    return failed || !input();
}

int md_main(md_machine_config *cfg, const char *title, const char *id, bool battery, int argc, char **argv)
{
    (void)title;
    (void)id;
    if (!rl_channel_open() || !md_accessories_declare())
        return 1;
    rl_settings_set_app("relift");
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--relift-settings"))
            rl_settings_load_file(argv[++i]);
    pal = cfg->pal;
    cfg->frame = frame;
    if (battery) {
        (void)mkdir("/data/relift", 0700);
        (void)mkdir("/data/relift/save", 0700);
        cfg->save_path = "/data/relift/save/cart.sav";
    }
    if (md_start(&machine, cfg))
        return 1;
    md_accessories_attach(&accessories, &machine.io);
    rl_channel_on_flush(flush);
    int rc = input() ? md_machine_run(&machine) : 0;
    rl_channel_on_flush(NULL);
    if (!md_accessories_flush(&accessories, "/data/relift/save"))
        failed = true;
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
    return failed ? 1 : rc;
}
