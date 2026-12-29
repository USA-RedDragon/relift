/** @file sms.c
 * @brief A lifted Master System, Game Gear, SG-1000, ColecoVision or MSX1 cartridge as a blocking WASI
 * command: the machine runs its own loop as on a native host; at each frame edge it sends one RGB frame and
 * the sound of the frame on the host channel (channel.h) and blocks for the key mask of the next frame (bit 0
 * first, the SMS_BUTTON_* bits: up, down, left, right, 1, 2, start, reset; a ColecoVision keypad uses the
 * same bits as its native input mask). The end of the host's input stops the program; stdio is the program's
 * own.
 */
#include "channel.h"
#include "menu_host.h"
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/audio.h>
#include "audio.h"
#include "msxkeys.h"
#include "smsmain.h"
#include "sms.h"
#include <stdio.h>
#include <string.h>

enum { AUDIO_CHUNK = 1024 };

static uint32_t keys;
static uint16_t px[SMS_VDP_W * SMS_VDP_H];
static uint8_t rgb[SMS_VDP_W * SMS_VDP_H * 3];
static sms_audio mix;
static bool audio_ready;
static unsigned save_frames;
static sms *machine;
static uint32_t width = 256, height = 192;
static double frame_ms = 1000.0 * 262.0 * SMS_VDP_LINE * SMS_NTSC_HZ_DENOMINATOR / SMS_VDP_NTSC_HZ_NUMERATOR;
static const char save_path[] = "/data/relift/save/cart.sav";
static const char *start_control = "pause";
static sms_system system_kind;
static bool genesis_slot;

int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return width; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return height; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return frame_ms; }

static void flush_save(void)
{
    if (machine)
        sms_battery_flush(machine);
}

static uint32_t pad_bits(void)
{
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    uint32_t mask = 0;
    for (unsigned i = 0; i < SMS_PAD_CONTROLS; i++) {
        rl_control_ref ref;
        if (genesis_slot) {
            ref = sms_genesis_slot_pad_ref(i);
        } else {
            const char *name = sms_pad_control(system_kind, start_control, i);
            ref = name ? rl_ports_find(sms_pad_port(system_kind, i), name) : RL_PORT_NONE;
        }
        if (ref != RL_PORT_NONE && rl_ports_eval(ref, &snapshot) > 0.5f)
            mask |= 1u << i;
    }
    return mask;
}

static bool next_keys(void)
{
    uint32_t pad;
    do {
        if (!rl_channel_keys(&pad))
            return false;
    } while (rl_wasm_menu_frame());
    keys = pad | pad_bits();
    return true;
}

static uint32_t read_keys(void *user)
{
    (void)user;
    return keys;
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

extern const rl_port_decl rl_sms_ports[];
extern const uint32_t rl_sms_ports_count;
extern const rl_port_decl rl_gg_ports[];
extern const uint32_t rl_gg_ports_count;
extern const rl_port_decl rl_sg1000_ports[];
extern const uint32_t rl_sg1000_ports_count;
extern const rl_port_decl rl_msx1_ports[];
extern const uint32_t rl_msx1_ports_count;
extern const rl_port_decl rl_cv_ports[];
extern const uint32_t rl_cv_ports_count;

static void read_keyboard(void *user, uint8_t rows[SMS_PPI_ROWS])
{
    (void)user;
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
        if (rl_ports_eval(rl_ports_find("keyboard", sms_msx_key_id(i)), &snapshot) > 0.5f)
            sms_msx_key_press(rows, i);
}

int rl_sms_main(const rl_sms_program *p, int argc, char **argv)
{
    if (!rl_channel_open())
        return 1;
    system_kind = p->system;
    genesis_slot = p->system == SMS_SYSTEM_MS && p->genesis_slot;
    const bool gg = p->system == SMS_SYSTEM_GG;
    start_control = gg ? "start" : "pause";
    if (gg) {
        width = 160;
        height = 144;
    }
    const uint32_t lines = p->region == SMS_REGION_PAL ? 313u : 262u;
    const uint32_t hz = p->region == SMS_REGION_PAL ? SMS_VDP_PAL_HZ : SMS_VDP_NTSC_HZ_NUMERATOR;
    frame_ms = 1000.0 * lines * SMS_VDP_LINE * sms_hz_denominator(p->region) / hz;
    if (genesis_slot) {
        sms_genesis_slot_declare_controls();
        rl_ports_bind_defaults();
    } else if (p->system == SMS_SYSTEM_CV)
        rl_wasm_input_declare(rl_cv_ports, rl_cv_ports_count);
    else if (p->system == SMS_SYSTEM_MSX1)
        rl_wasm_input_declare(rl_msx1_ports, rl_msx1_ports_count);
    else if (sms_system_tms(p->system))
        rl_wasm_input_declare(rl_sg1000_ports, rl_sg1000_ports_count);
    else
        rl_wasm_input_declare(gg ? rl_gg_ports : rl_sms_ports, gg ? rl_gg_ports_count : rl_sms_ports_count);
    if (p->system == SMS_SYSTEM_MS && !p->genesis_slot)
        sms_video_chip_game(p);
    rl_wasm_menu_start("sms", console_name(p->system), argc, argv);
    rl_sms_input(read_keys, NULL);
    if (system_kind == SMS_SYSTEM_MSX1) {
        rl_menu_full_keyboard(true);
        rl_sms_keys(read_keyboard, NULL);
    }
    machine = NULL;
    audio_ready = false;
    save_frames = 0;
    keys = 0;
    int r = 0;
    rl_wasm_battery_prepare();
    rl_wasm_menu_save(flush_save);
    if (next_keys())
        r = sms_run_saved(p, NULL, 0, on_frame, NULL, save_path, NULL);
    rl_wasm_menu_save(NULL);
    machine = NULL;
    return r;
}