/** @file nds.c
 * @brief A dual-CPU Nintendo DS cartridge on a JSPI WASI host. Both screens
 * travel in a single RGB frame, top first. K carries only the lower-screen pen.
 */
#include "channel.h"
#include "core.h"
#include "cpu.h"
#include "menu_devices.h"
#include "play.h"
#include "nds_dev.h"
#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RL_WASM_JSPI
#error "The DS ordered scheduler requires RL_WASM_JSPI and an exported __stack_pointer"
#endif

enum { W = RL_NDS_SCREEN_W, H = 2 * RL_NDS_SCREEN_H };
static uint8_t rgb[W * H * 3];

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return W; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return H; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 * RL_NDS_FRAME_TICKS / RL_NDS_TICK_HZ; }

static rl_nds_controls controls;
static rl_input_snapshot raw;

static void input_event(const uint8_t event[16])
{
    int32_t a = rl_wire_word(event + 4), b = rl_wire_word(event + 8), c = rl_wire_word(event + 12);
    rl_input_pad *pad = raw.pads;
    switch (rl_wire_word(event)) {
    case RL_WIRE_KEY:
    case RL_WIRE_HID_KEY:
        rl_wire_keyboard(&raw, event, true);
        break;
    case RL_WIRE_DEVICE:
        if (!b)
            *pad = (rl_input_pad){0};
        break;
    case RL_WIRE_PAD:
        rl_wire_button(pad, (unsigned)a, b != 0);
        break;
    case RL_WIRE_AXES:
        if (a >= -32767 && a <= 32767 && b >= -32767 && b <= 32767 && c >= -32767 && c <= 32767) {
            pad->connected = true;
            pad->lx = (int16_t)a;
            pad->ly = (int16_t)-b;
            pad->ry = (int16_t)-c;
        }
        break;
    case RL_WIRE_RAW_PAD:
        pad->rx = a ? (int16_t)c : 0;
        break;
    }
}

static bool next_keys(rl_nds *m)
{
    uint32_t pen;
    if (!rl_channel_keys(&pen))
        return false;
    rl_input_snapshot sample = raw;
    rl_input_dead_zone(&sample);
    bool down = (pen & (1u << 12)) && (pen >> 24) < RL_NDS_SCREEN_H;
    rl_nds_input in;
    rl_nds_input_from(&controls, &sample, down ? RL_NDS_POINT_BOTTOM : RL_NDS_POINT_NONE,
                      (uint8_t)(pen >> 16), (uint8_t)(pen >> 24), &in);
    rl_nds_set_input(m, &in);
    return true;
}

/* A WASI command owns one machine. The guest exit callback has no user
 * pointer and can run on a fiber whose scheduler stack must stay alive. */
static rl_nds *active;
static char save_path[RL_FILE_SAVE_PATH_CAP];

static void save_now(void)
{
    if (save_path[0] && rl_nds_save_dirty(active) && rl_nds_save_write(active, save_path) < 0)
        fprintf(stderr, "relift-nds: could not write the save %s\n", save_path);
}

static void end_run(void)
{
    rl_channel_on_flush(NULL);
    if (active) {
        save_now();
        nds_slot1_dispose(active);
        active = NULL;
    }
}

static void save_tick(rl_sched *s, rl_event *event, uint64_t when)
{
    if (rl_nds_save_poll(active, save_path, RL_NDS_TICK_HZ) < 0)
        fprintf(stderr, "relift-nds: could not write the save %s\n", save_path);
    rl_sched_post(s, event, when + RL_NDS_FRAME_TICKS);
}

static bool save_options(const char *const *args, int count, const char **path)
{
    for (int i = 0; i < count; i++) {
        if (!strcmp(args[i], "--no-save"))
            return false;
        if (!strcmp(args[i], "--save")) {
            if (++i == count || !args[i][0])
                return false;
            *path = args[i];
        }
    }
    return true;
}

static void start_save(rl_nds_run *run, rl_event *event, int argc, char **argv)
{
    const rl_nds_program *p = run->p;
    const char *path = p->save;
    if (rl_nds_save_set(run->m, rl_setting_str("save.type")) != 0)
        fprintf(stderr, "relift-nds: unknown save type; using automatic detection\n");
    if (!save_options(p->args, p->arg_count, &path) ||
        (argc > 1 && !save_options((const char *const *)(argv + 1), argc - 1, &path)))
        return;
    if (path && *path) {
        if (strlen(path) >= sizeof save_path)
            return;
        strcpy(save_path, path);
    } else if (!rl_nds_save_path(save_path, sizeof save_path, "cart")) {
        save_path[0] = 0;
        return;
    }
    if (rl_nds_save_read(run->m, save_path) < 0) {
        fprintf(stderr, "relift-nds: incompatible save %s; leaving it untouched\n", save_path);
        save_path[0] = 0;
        return;
    }
    rl_sched_post(run->s, event, RL_NDS_FRAME_TICKS);
}

static void on_frame(void *user, const uint32_t *pixels, uint64_t when)
{
    (void)when;
    int16_t pcm[1024 * 2];
    uint32_t n;
    while ((n = rl_nds_audio_take(user, pcm, 1024)) != 0)
        if (!rl_channel_audio(RL_NDS_AUDIO_RATE, 2, pcm, n))
            rl_process_exit(1);
    rl_nds_frame_rgb(pixels, rgb);
    if (!rl_channel_video(W, H, rgb))
        rl_process_exit(1);
    if (!next_keys(user))
        rl_process_exit(0);
}

static void power_off(void *user, uint64_t when)
{
    rl_nds_run *run = user;
    const rl_nds_program *p = run->p;
    /* Read the project's diagnostic words without advancing the scheduler
     * inside the power-management device callback. */
    for (uint32_t i = 0; i + 1 < p->arg_count; i++) {
        if (strcmp(p->args[i], "--peek") != 0)
            continue;
        uint32_t addr = (uint32_t)strtoul(p->args[++i], NULL, 0), word;
        if (rl_nds_peek(run->m, RL_NDS_ARM9, addr, 4, &word))
            printf("peek 0x%08x = 0x%08x\n", addr, word);
    }
    fflush(stdout);
    fprintf(stderr, "relift-nds: the program turned the console off at tick %llu\n", (unsigned long long)when);
    rl_process_exit(0);
}

/** @brief The browser always stacks the two displays; only declare its usable controls. */
static bool declare_controls(void)
{
    for (uint32_t i = 0; i < rl_nds_ports_count; i++) {
        rl_port_decl p = rl_nds_ports[i];
        for (uint32_t j = 0; j < rl_nds_ports[i].count; j++) {
            p.controls = &rl_nds_ports[i].controls[j];
            p.count = 1;
            const char *id = p.controls->id;
            if (strcmp(id, "swap") && strcmp(id, "layout") && !rl_ports_declare(&p, 1))
                return false;
        }
    }
    return true;
}

int rl_nds_main_with_slot1(const rl_nds_program *p, int argc, char **argv, int (*init)(rl_nds *m))
{
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--wifi-local")) {
            fprintf(stderr, "relift-nds: --wifi-local is supported only by the Linux desktop runner.\n");
            return 2;
        }
    if (setenv("XDG_DATA_HOME", "/data", 1) != 0 || setenv("HOME", "/data", 1) != 0)
        return 1;
    rl_settings_set_app("relift");
    nds_declare_device_settings();
    if (!declare_controls())
        return 1;
    rl_nds_controls_find(&controls);
    /* Only the launcher settings file is staged. Load it before choosing the bundled hooks. */
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--relift-settings"))
            rl_settings_load_file(argv[++i]);
    rl_settings_apply_sets(argc, argv);
    static const rl_guest_desc guest = {.name = "nds", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_NDS_TICK_HZ};
    rl_nds_run run;
    if (!rl_channel_open() || setenv("RELIFT_RENDER", "sync", 1) != 0 || rl_core_init(&guest, rl_arm32_cpu()) != 0 ||
        rl_nds_run_init(&run, p) != 0)
        return 1;
    rl_event event = {.fire = save_tick};
    int rc = 1;
    if ((!init || init(run.m) == 0) && rl_mods_attach(p->mods, NULL, NULL, NULL) == 0 && rl_at_process_exit(end_run)) {
        active = run.m;
        raw = (rl_input_snapshot){0};
        rl_channel_on_event(input_event);
        save_path[0] = 0;
        start_save(&run, &event, argc, argv);
        rl_channel_on_flush(save_now);
        rl_nds_set_frame_hook(run.m, on_frame, run.m);
        rl_nds_set_power_off_hook(run.m, power_off, &run);
        rc = next_keys(run.m) ? rl_nds_run_start(&run) : 0;
        save_now();
        rl_channel_on_flush(NULL);
        rl_channel_on_event(NULL);
        active = NULL;
    }
    rl_nds_run_free(&run);
    return rc == 0 ? 0 : 1;
}

int rl_nds_main(const rl_nds_program *p, int argc, char **argv)
{
    return rl_nds_main_with_slot1(p, argc, argv, NULL);
}
