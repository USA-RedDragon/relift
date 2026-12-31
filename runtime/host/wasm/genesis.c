/** @file genesis.c
 * @brief Ordered main and sound CPU fibers on a JSPI host. Input arrives as controller and keyboard events.
 */
#include "channel.h"
#include "core.h"
#include "genesismain.h"
#include "menu_host.h"
#include "menu_devices.h"
#include <relift/appinfo.h>
#include <relift/menu.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

extern const rl_port_decl md_ports[];

#ifndef RL_WASM_JSPI
#error "Genesis requires JSPI and an exported __stack_pointer"
#endif

static md_machine machine;
static md_accessories accessories;
static uint8_t rgb[MD_VDP_W * MD_VDP_H * 3];
static uint32_t height = 224;
static bool pal, failed;
static rl_input_snapshot snapshot;
typedef struct mouse_report {
    struct mouse_report *next;
    rl_input_pointer pointer;
} mouse_report;

static mouse_report *mouse_head, *mouse_tail;
static uint16_t players[RL_INPUT_PADS];

static int32_t move_axis(int32_t current, int32_t delta)
{
    int64_t sum = (int64_t)current + delta;
    return sum < INT32_MIN ? INT32_MIN : sum > INT32_MAX ? INT32_MAX : (int32_t)sum;
}

static void input_event(const uint8_t event[16])
{
    struct timespec now = {0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    bool deliver = rl_menu_state() == RL_MENU_CLOSED;
    rl_menu_wire_event(event, (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec);
    deliver = deliver && rl_menu_state() == RL_MENU_CLOSED;
    if (rl_wire_word(event) != RL_WIRE_MOUSE) {
        if (rl_wire_keyboard(&snapshot, event, deliver) && deliver)
            md_accessories_sample(&accessories, &machine.io, &snapshot, players);
        return;
    }
    if (!deliver)
        return;
    uint32_t buttons = rl_wire_word(event + 4) & 7u;
    if (!mouse_tail || mouse_tail->pointer.buttons != buttons) {
        mouse_report *report = calloc(1, sizeof *report);
        if (!report) {
            failed = true;
            return;
        }
        report->pointer.buttons = buttons;
        if (mouse_tail)
            mouse_tail->next = report;
        else
            mouse_head = report;
        mouse_tail = report;
    }
    rl_input_pointer *pointer = &mouse_tail->pointer;
    pointer->dx = move_axis(pointer->dx, (int32_t)rl_wire_word(event + 8));
    pointer->dy = move_axis(pointer->dy, (int32_t)rl_wire_word(event + 12));
}

static void remove_mouse_report(void)
{
    mouse_report *report = mouse_head;
    mouse_head = report->next;
    if (!mouse_head)
        mouse_tail = NULL;
    free(report);
}

int relift_info_main(void) { return 2; }

__attribute__((export_name("relift_relative_mouse"))) uint32_t relift_relative_mouse(void) { return 1; }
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

static bool input(bool power_on)
{
    do {
        if (!rl_channel_frame())
            return false;
    } while (rl_wasm_menu_frame());
    rl_input_snapshot input;
    rl_input_sample(&input);
    md_read_pads(&input, players);
    if (power_on)
        md_accessories_power_on_pads(&machine.io, players);
    if (mouse_head) {
        snapshot.pointer = mouse_head->pointer;
        remove_mouse_report();
    }
    md_accessories_sample(&accessories, &machine.io, &snapshot, players);
    snapshot.pointer.dx = snapshot.pointer.dy = 0;
    return !failed;
}

static bool frame(void *user, md_machine *m, const int16_t *pcm, size_t frames)
{
    (void)user;
    height = m->vdp.height;
    md_picture(&m->vdp, rgb);
    if (!rl_channel_video(MD_VDP_W, (uint16_t)height, rgb) || !rl_channel_audio(48000, 2, pcm, frames))
        failed = true;
    return failed || !input(false);
}

int md_main(md_machine_config *cfg, const char *title, const char *id, bool battery, int argc, char **argv)
{
    if (!rl_channel_open() || !md_console_declare())
        return 1;
    rl_report_info("guest", "genesis");
    if (!md_declare_pads())
        return 1;
    rl_ports_bind_defaults();
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--relift-settings"))
            rl_settings_load_file(argv[++i]);
    rl_wasm_menu_start(id, title, argc > 0 ? 1 : 0, argv);
    rl_settings_apply_sets(argc, argv);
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
    accessories.printer.output_dir = "/data/relift/save";
    snapshot = (rl_input_snapshot){0};

    memset(players, 0, sizeof players);
    rl_channel_on_event(input_event);
    rl_channel_on_flush(flush);
    int rc = input(true) ? md_machine_run(&machine) : 0;
    rl_channel_on_flush(NULL);
    rl_channel_on_event(NULL);
    while (mouse_head)
        remove_mouse_report();
    if (!md_accessories_flush(&accessories, "/data/relift/save"))
        failed = true;
    md_accessories_free(&accessories, &machine.io);
    md_machine_free(&machine);
    return failed ? 1 : rc;
}
