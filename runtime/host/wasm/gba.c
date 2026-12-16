/** @file gba.c
 * @brief A lifted Game Boy Advance cartridge as a blocking WASI command: the guest runs its own loop
 * as on a native host; at each frame boundary it sends one RGB frame on the host channel (channel.h) and
 * blocks for the key mask of the next frame (bit 0 first: a, b, select, start, right, left, up, down, r,
 * l). The end of the host's input stops the program; stdio is the program's own.
 */
#include "channel.h"
#include "cpu.h"
#include "gba.h"
#include "gbamain.h"
#include <stdio.h>
#include <string.h>

enum { W = 240, H = 160 };

static rl_gba_run run;
static uint8_t rgb[W * H * 3];
static bool stop;

int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return H; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 * 280896.0 / RL_GBA_HZ; }

static bool next_keys(rl_gba *g)
{
    uint32_t pad;
    if (!rl_channel_keys(&pad))
        return false;
    rl_gba_keypad_set(g, (uint16_t)(pad & 0x3FF));
    return true;
}

static void on_frame(void *user, const uint16_t *pixels, uint64_t when)
{
    (void)user;
    (void)when;
    rl_gba_frame_rgb(pixels, rgb);
    if (!rl_channel_video(W, H, rgb) || !next_keys(run.g)) {
        stop = true;
        rl_sched_break(run.k);
    }
}

static void on_check(void *user, rl_ctx *c)
{
    (void)user;
    (void)c;
    if (stop)
        rl_process_exit(0);
}

int rl_gba_main(const rl_gba_program *p, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const rl_guest_desc guest = {.name = "gba", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GBA_HZ};
    if (!rl_channel_open())
        return 1;
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0 || rl_units_register(p->units, p->unit_count) != 0)
        return 1;
    rl_gba_save_info si = rl_gba_save_detect(p->rom, p->rom_len);
    rl_gba_cart cart = {.rom = p->rom, .rom_len = p->rom_len, .save = si.kind, .flash_id = si.flash_id};
    rl_gba *g = rl_gba_create(&cart);
    if (!g || rl_gba_run_init(&run, g) != 0)
        return 1;
    run.variants = p->variants;
    run.variant_count = p->variant_count;
    run.check = on_check;
    rl_gba_set_frame_hook(g, on_frame, NULL);
    if (!next_keys(g))
        return 0;
    int r = rl_gba_run_start(&run);
    rl_gba_run_free(&run);
    rl_gba_destroy(g);
    return r == RL_OK ? 0 : 1;
}
