/** @file sms.c
 * @brief A lifted Master System, Game Gear, SG-1000, ColecoVision or MSX1 cartridge as a blocking WASI
 * command: the machine runs its own loop as on a native host; at each frame edge it sends one RGB frame and
 * the sound of the frame on the host channel and waits for input events.
 */
#include "channel.h"
#include "menu_host.h"
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/audio.h>
#include "audio.h"
#include "smsmain.h"
#include "sms.h"
#include <stdio.h>
#include <string.h>

enum { AUDIO_CHUNK = 1024 };

static uint16_t px[SMS_VDP_W * SMS_VDP_H];
static uint8_t rgb[SMS_VDP_W * SMS_VDP_H * 3];
static sms_audio mix;
static bool audio_ready;
static unsigned save_frames;
static sms *machine;
static uint32_t width = 256, height = 192;
static double frame_ms = 1000.0 * 262.0 * SMS_VDP_LINE * SMS_NTSC_HZ_DENOMINATOR / SMS_VDP_NTSC_HZ_NUMERATOR;
static const char save_path[] = "/data/relift/save/cart.sav";
int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return width; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return height; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return frame_ms; }

static void flush_save(void)
{
    if (machine)
        sms_battery_flush(machine);
}

static bool next_keys(void)
{
    do {
        if (!rl_channel_frame())
            return false;
    } while (rl_wasm_menu_frame());
    return true;
}

static bool send_audio(sms *m)
{
    int16_t pcm[AUDIO_CHUNK * 2];
    size_t n;
    const float gain = rl_audio_gain();
    if (!audio_ready) {
        sms_audio_init(&mix, m, SMS_AUDIO_RATE);
        audio_ready = true;
    }
    while ((n = sms_audio_take(&mix, m, m->cycles, pcm, AUDIO_CHUNK)) != 0) {
        rl_audio_scale(pcm, pcm, (uint32_t)n * 2, gain);
        if (!rl_channel_audio(SMS_AUDIO_RATE, 2, pcm, n))
            return false;
    }
    return true;
}

static int on_frame(void *user, sms *m, uint64_t frame)
{
    (void)user;
    (void)frame;
    machine = m;
    if (++save_frames == 60) {
        save_frames = 0;
        flush_save();
    }
    uint32_t w, h;
    sms_screen(m, &w, &h);
    sms_picture(m, px);
    for (uint32_t i = 0; i < w * h; i++)
        sms_rgb(m, px[i], rgb + 3 * i);
    if (!rl_channel_video((uint16_t)w, (uint16_t)h, rgb) || !send_audio(m) || !next_keys()) {
        flush_save();
        return 1;
    }
    return 0;
}

static const char *console_name(sms_system system)
{
    switch (system) {
    case SMS_SYSTEM_GG:
    case SMS_SYSTEM_GG_MS:
        return "Game Gear";
    case SMS_SYSTEM_SG:
        return "SG-1000";
    case SMS_SYSTEM_CV:
        return "ColecoVision";
    case SMS_SYSTEM_MSX1:
        return "MSX";
    default:
        return "Master System";
    }
}

int rl_sms_main(const rl_sms_program *p, int argc, char **argv)
{
    if (!rl_channel_open())
        return 1;
    const bool gg = p->system == SMS_SYSTEM_GG;
    if (gg) {
        width = 160;
        height = 144;
    }
    const uint32_t lines = p->region == SMS_REGION_PAL ? 313u : 262u;
    const uint32_t hz = p->region == SMS_REGION_PAL ? SMS_VDP_PAL_HZ : SMS_VDP_NTSC_HZ_NUMERATOR;
    frame_ms = 1000.0 * lines * SMS_VDP_LINE * sms_hz_denominator(p->region) / hz;
    if (!sms_declare_program_controls(p))
        return 1;
    rl_ports_bind_defaults();
    sms_attach_controls(p);
    if (p->system == SMS_SYSTEM_MS && !p->genesis_slot)
        sms_video_chip_game(p);
    rl_wasm_menu_start("sms", console_name(p->system), argc, argv);
    machine = NULL;
    audio_ready = false;
    save_frames = 0;
    int r = 0;
    rl_wasm_battery_prepare();
    rl_wasm_menu_save(flush_save);
    if (next_keys())
        r = sms_run_saved(p, NULL, 0, on_frame, NULL, save_path, NULL);
    rl_wasm_menu_save(NULL);
    machine = NULL;
    return r;
}