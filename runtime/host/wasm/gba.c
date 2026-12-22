/** @file gba.c
 * @brief A lifted Game Boy Advance cartridge as a blocking WASI command: the guest runs its own loop
 * as on a native host; at each frame boundary it sends one RGB frame on the host channel (channel.h) and
 * blocks for the key mask of the next frame (bit 0 first: a, b, select, start, right, left, up, down, r,
 * l). The end of the host's input stops the program; stdio is the program's own.
 */
#include "channel.h"
#include "menu_host.h"
#include <relift/audio.h>
#include <relift/touchpad.h>
#include "cpu.h"
#include "gba.h"
#include "gbamain.h"
#include "scheduled.h"
#include <stdio.h>
#include <string.h>

enum { W = 240, H = 160 };

static rl_gba_run run;
static uint8_t rgb[W * H * 3];
static bool stop;
static unsigned save_frames;
static bool save_enabled;
static bool save_warned;
static const char save_path[] = "/data/relift/save/cart.sav";

static void save_result(int rc)
{
    if (rc < 0 && !save_warned)
        fprintf(stderr, "relift: could not write %s\n", save_path);
    save_warned = rc < 0;
}

static void flush_save(void)
{
    if (save_enabled && rl_gba_save_dirty(run.g)) {
        rl_wasm_battery_prepare();
        save_result(rl_gba_save_write(run.g, save_path));
    }
}

int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return H; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 * 280896.0 / RL_GBA_HZ; }

static bool next_keys(rl_gba *g)
{
    static const char *const controls[] = {"a", "b", "select", "start", "right", "left", "up", "down", "r", "l"};
    uint32_t pad;
    do {
        if (!rl_channel_keys(&pad))
            return false;
    } while (rl_wasm_menu_frame());
    rl_gba_keypad_set(g, (uint16_t)((pad | rl_wasm_pad_bits(controls, 10)) & 0x3ff));
    return true;
}

static bool send_audio(rl_gba *g, uint64_t when)
{
    int16_t pcm[1024 * 2];
    size_t n;
    const float gain = rl_audio_gain();
    rl_gba_audio_sync(g, when);
    while ((n = rl_gba_audio_take(g, pcm, 1024)) != 0) {
        rl_audio_scale(pcm, pcm, (uint32_t)n * 2, gain);
        if (!rl_channel_audio(RL_GBA_AUDIO_RATE, 2, pcm, n))
            return false;
    }
    return true;
}

static void on_frame(void *user, const uint16_t *pixels, uint64_t when)
{
    (void)user;
    if (++save_frames == 60) {
        save_frames = 0;
        flush_save();
    }
    rl_gba_frame_rgb(pixels, rgb);
    if (!rl_channel_video(W, H, rgb) || !send_audio(run.g, when) || !next_keys(run.g)) {
        flush_save();
        rl_wasm_scheduled_break(&stop, run.k);
    }
}

int rl_gba_main(const rl_gba_program *p, int argc, char **argv)
{
    static const rl_guest_desc guest = {.name = "gba", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GBA_HZ};
    if (!rl_channel_open())
        return 1;
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return 1;
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_units(tx, p->units, p->unit_count) != 0) {
        rl_startup_abort(tx);
        return 1;
    }
    rl_gba_save_info si = rl_gba_save_detect(p->rom, p->rom_len);
    rl_gba_cart cart = {.rom = p->rom, .rom_len = p->rom_len, .save = si.kind, .flash_id = si.flash_id};
    rl_gba *g = rl_gba_create(&cart);
    if (!g || rl_gba_run_init(&run, g) != 0) {
        rl_startup_abort(tx);
        if (g)
            rl_gba_destroy(g);
        return 1;
    }
    rl_touchpad_declare(rl_gba_touchpad());
    rl_wasm_input_declare(rl_gba_ports, rl_gba_ports_count);
    rl_ports_declare(rl_gba_ports_touchpad, rl_gba_ports_touchpad_count);
    rl_ports_bind_defaults();
    rl_wasm_menu_start("gba", "Game Boy Advance", argc, argv);
    if (rl_mods_attach(p->mods, NULL, NULL, NULL)) {
        rl_startup_abort(tx);
        rl_gba_run_free(&run);
        rl_gba_destroy(g);
        return 1;
    }
    save_enabled = si.kind != RL_GBA_SAVE_NONE;
    if (save_enabled && rl_gba_save_read(g, save_path) < 0)
        fprintf(stderr, "relift: could not read %s\n", save_path);
    rl_wasm_menu_save(flush_save);
    run.variants = p->variants;
    run.variant_count = p->variant_count;
    run.check = rl_wasm_scheduled_check;
    run.check_user = &stop;
    rl_gba_set_frame_hook(g, on_frame, NULL);
    int r = RL_OK;
    if (!next_keys(g))
        rl_startup_abort(tx);
    else if (rl_startup_commit(tx) != 0)
        r = RL_PENDING;
    else
        r = rl_gba_run_start(&run);
    flush_save();
    rl_wasm_menu_save(NULL);
    rl_gba_run_free(&run);
    rl_gba_destroy(g);
    return r == RL_OK ? 0 : 1;
}
