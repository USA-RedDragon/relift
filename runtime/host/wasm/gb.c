/** @file gb.c
 * @brief A lifted Game Boy cartridge as a blocking WASI command: at each frame boundary it sends one RGB
 * frame on the host channel (channel.h) and blocks for the key mask of the next frame (bit 0 first: a, b,
 * select, start, right, left, up, down). The end of the host's input stops the program.
 */
#include <relift/finish.h>
#include <relift/audio.h>
#include <relift/ports.h>
#include "channel.h"
#include "exact_int.h"
#include "gbmain.h"
#include "../../guests/gb/cart_flash.h"
#include "menu_host.h"
#include "picture.h"
#include "present.h"
#include <relift/post.h>
#include "sm83.h"
#include <relift/touchpad.h>
extern const struct rl_touchpad_guest *rl_gb_touchpad(void);
extern const rl_port_decl rl_gb_ports[];
extern const uint32_t rl_gb_ports_count;
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>

static rlgbd *device;
static rl_gb_picture picture;
static const rl_mods *mods;
static const char *flash_identity;
static rl_gb_flash_store flash_store;
static bool flash_warned;
static rl_ctx cpu;
static uint8_t mem[65536];
static uint32_t frames;
static uint64_t deadline;
static char game_id[24], game_name[24];

// Both browser hosts scope /data by the original ROM digest, never the title.
static const char battery[] = "/data/relift/save/cart.sav";
static const char temporary[] = "/data/relift/save/cart.sav.tmp";
static size_t size;
static uint8_t *previous, *current;

static bool start_battery(void)
{
    size = rlgbd_save_size(device);
    if (!size)
        return true;
    current = malloc(size);
    previous = malloc(size);
    if (!current || !previous)
        return false;
    FILE *f = fopen(battery, "rb");
    if (!f)
        return errno == ENOENT && rlgbd_save_bytes(device, previous, size) == size;
    bool ok = fread(previous, 1, size, f) == size && fgetc(f) == EOF && !ferror(f);
    if (fclose(f))
        return false;
    return ok && !rlgbd_load_save(device, previous, size);
}

static bool flush_battery(void)
{
    if (!size)
        return true;
    if (rlgbd_save_bytes(device, current, size) != size)
        return false;
    if (!memcmp(previous, current, size))
        return true;
    mkdir("/data/relift", 0700);
    mkdir("/data/relift/save", 0700);
    FILE *f = fopen(temporary, "wb");
    if (!f)
        return false;
    bool ok = fwrite(current, 1, size, f) == size;
    if (fclose(f) || !ok || rename(temporary, battery)) {
        remove(temporary);
        return false;
    }
    memcpy(previous, current, size);
    return true;
}

static void flush_flash(void)
{
    if (!flash_store.path[0])
        return;
    bool ok = rl_gb_flash_flush(&flash_store, rlgbd_flash_take_dirty(device), device, rlgbd_flash_export);
    if (!ok && !flash_warned)
        fputs("relift: could not write cartridge save\n", stderr);
    flash_warned = !ok;
}

static void flush_from_menu(void)
{
    flush_flash();
    if (!flush_battery())
        fputs("relift: could not write cartridge save\n", stderr);
}

enum { FRAME = 100 };

/** Stop before opening the next instruction. Resume through the lifted dispatch table. */
static int poll_frame(void *user, rl_ctx *c, uint16_t pc)
{
    (void)user;
    if (rlgbd_now(device) >= deadline)
        return rl_stop_code(c, "gb", "frame deadline reached at guest pc 0x%04x", pc);
    uint32_t n = rlgbd_frame_poll(device);
    if (n == frames)
        return 0;
    frames = n;
    c->pc = pc;
    return FRAME;
}

int rl_gb_main(const rl_gb_program *p, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    mods = p->mods;
    flash_identity = p->flash_identity;
    static const rl_guest_desc guest = {.name = "gb", .page_size = 4096, .address_bits = 16, .tick_hz = 4194304};
    if (rl_core_init(&guest, rl_sm83_cpu()) || p->rom_len <= 0x147)
        return 1;
    /* the cartridge's title (0x134, up to 15 ASCII bytes) names the game and its settings folder */
    for (int i = 0, k = 0; i < 15; i++) {
        uint8_t ch = p->rom_len > 0x143 ? p->rom[0x134 + i] : 0;
        if (ch >= 32 && ch < 127) {
            game_name[k] = (char)ch;
            game_id[k++] = ch == ' ' || ch == '/' || ch == '\\' || ch == '.' ? '_' : (char)ch;
        }
    }
    if (!game_id[0]) {
        strcpy(game_id, "gb");
        strcpy(game_name, "Game Boy");
    }
    uint32_t model;
    if (!strcmp(p->model, "dmg"))
        model = 0;
    else if (!strcmp(p->model, "cgb"))
        model = 1;
    else if (!strcmp(p->model, "sgb"))
        model = 7;
    else if (!strcmp(p->model, "sgb2"))
        model = 8;
    else
        return 1;
    rlgbd *next = rlgbd_new(model, p->rom, p->rom_len);
    if (!next)
        return 1;
    rl_startup *tx = rl_startup_begin();
    if (rl_gbx_stage(tx, next, p, model != 1) != 0) {
        rl_startup_abort(tx);
        rlgbd_free(next);
        return 1;
    }
    if (rl_startup_commit(tx) != 0) {
        rlgbd_free(next);
        return 1;
    }
    device = next;
    rl_gbx_ready();
    rlgbd_regs r;
    rlgbd_get_regs(device, &r);
    cpu = (rl_ctx){.a = r.a, .f = r.f, .b = r.b, .c = r.c, .d = r.d, .e = r.e, .h = r.h, .l = r.l, .sp = r.sp, .pc = r.pc};
    rl_dispatch_view(&cpu);
    rl_gbx_set_poll(poll_frame, NULL);
    rlgbd_audio_enable(device, 1);
    return 0;
}

extern int rl_wasi_boot(void);

__attribute__((export_name("relift_device_settings"))) void relift_device_settings(void) {}

static bool picture_place(uint32_t w, uint32_t h, bool integer)
{
    static int32_t previous[4];
    if (rl_touchpad_wanted()) {
        memset(previous, 0, sizeof previous);
        return true;
    }
    uint32_t vw, vh;
    rl_touchpad_view_size(&vw, &vh);
    int32_t rect[4] = {0};
    if (integer) {
        rl_present_rect at;
        rl_present_place(w, h, vw, vh, true, &at);
        rect[0] = (int32_t)at.x;
        rect[1] = (int32_t)at.y;
        rect[2] = (int32_t)at.w;
        rect[3] = (int32_t)at.h;
    }
    if (!memcmp(previous, rect, sizeof rect))
        return true;
    memcpy(previous, rect, sizeof rect);
    return rl_channel_picture((uint16_t)rect[0], (uint16_t)rect[1], (uint16_t)rect[2], (uint16_t)rect[3]);
}

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return 160; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return 144; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 * 70224.0 / 4194304.0; }

/** The sound the frame just run produced, as 16-bit stereo at the unit's rate, sent on the channel. */
static bool send_audio(void)
{
    float f[1024 * 2];
    int16_t s[1024 * 2];
    size_t n;
    const float gain = rl_audio_gain();
    while ((n = rlgbd_audio_take(device, f, 1024)) > 0) {
        for (size_t i = 0; i < n * 2; i++) {
            float v = f[i] < -1.0f ? -1.0f : f[i] > 1.0f ? 1.0f : f[i];
            s[i] = (int16_t)(v * 32767.0f);
        }
        rl_audio_scale(s, s, (uint32_t)n * 2, gain);
        if (!rl_channel_audio(RLGBD_AUDIO_RATE, 2, s, n))
            return false;
    }
    return true;
}

/** One frame: apply the key mask, run to the next frame boundary, return its RGB pixels. */
static bool step(uint32_t pad)
{
    rlgbd_set_buttons(device, (uint8_t)pad);
    deadline = rlgbd_now(device) + 4194304;
    cpu.pend = (rl_pending){0};
    return rl_gbx_run(&cpu, mem, cpu.pc) == FRAME;
}

int main(int argc, char **argv)
{
    uint32_t pad;
    if (!rl_channel_open() || rl_wasi_boot())
        return rl_finish_main(1);
    rl_touchpad_declare(rl_gb_touchpad());
    rl_wasm_input_declare(rl_gb_ports, rl_gb_ports_count);
    rl_gb_picture_declare_settings();
    rl_wasm_menu_start(game_id, game_name, argc, argv);
    rl_menu_set_picture_preview(rl_gb_picture_preview());
    rlgbd_set_color_correction(device, rl_setting_bool("video.gb_color_correction"));
    if (rl_mods_attach(mods, NULL, NULL, NULL))
        return rl_finish_main(1);
    if (!start_battery())
        return rl_finish_main(1);
    if (!rl_gb_flash_open(&flash_store, flash_identity, device, rlgbd_flash_import))
        rl_log(RL_LOG_WARN, "gb", "could not load the save %s; leaving it untouched", flash_store.path);
    rl_wasm_menu_save(flush_from_menu);
    static const char *const controls[] = {"a", "b", "select", "start", "right", "left", "up", "down"};
    unsigned checkpoint = 0;
    int status = 0;
    while (rl_channel_keys(&pad)) {
        if (rl_wasm_menu_frame())
            continue;
        uint32_t w = 0, h = 0;
        bool completed = step(pad | rl_wasm_touch_mask() | rl_wasm_pad_bits(controls, 8));
        const uint8_t *rgb = completed ? rl_gb_picture_get(&picture, device, true, &w, &h) : NULL;
        bool integer = rl_setting_enum("picture.filter") == RL_POST_FILTER_INTEGER;
        if (w == RL_GB_SGB_W)
            rl_touchpad_set_picture(w, h, integer);
        else
            rl_touchpad_set_picture(0, 0, false);
        if (!rgb || !picture_place(w, h, integer) || !rl_channel_video((uint16_t)w, (uint16_t)h, rgb) || !send_audio()) {
            status = !rgb && cpu.pend.kind == RL_PEND_EXIT_PROCESS && cpu.pend.code ? (int)cpu.pend.code :
                     (int)rl_stop_code(&cpu, "gb", "%s", rgb ? "cannot send video or audio" : "frame did not complete");
            break;
        }
        if (++checkpoint == 120) {
            checkpoint = 0;
            flush_flash();
            if (!flush_battery()) {
                status = 1;
                break;
            }
        }
    }
    /* Worker stop and normal end of input both arrive as channel EOF. */
    flush_flash();
    if (!flush_battery() && !status)
        status = 1;
    rl_menu_set_picture_preview(NULL);
    return rl_finish_main(status);
}
