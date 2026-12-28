/** @file menu_host.c
 * @brief The menu in a WebAssembly program (menu_host.h).
 */
#include "menu_host.h"

#include "channel.h"
#include "core.h"
#include "menu_wire.h"

#include <relift/menu.h>
#include <relift/mouse.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

enum { TRANSFER_PAGE = 15, TRANSFER_LABEL = 16 };
#ifdef __wasm__
__attribute__((export_name("relift_controls_scheme"))) uint32_t relift_controls_scheme(void) { return 1; }
#endif

static bool transfer_picker;
static char transfer_labels[4][144];
static rl_menu_extra transfer_rows[4];
static const char *const transfer_ids[] = {"n64-transfer-1", "n64-transfer-2", "n64-transfer-3", "n64-transfer-4"};

static bool mouse_selected, mouse_paused, mouse_routed;
static rl_input_pointer relative_pointer;

static uint32_t event_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int32_t mouse_add(int32_t a, int32_t b)
{
    int64_t sum = (int64_t)a + b;
    return sum < INT32_MIN ? INT32_MIN : sum > INT32_MAX ? INT32_MAX : (int32_t)sum;
}

static void mouse_route(void)
{
    bool next = mouse_selected && !mouse_paused;
    if (mouse_routed == next)
        return;
    mouse_routed = next;
    relative_pointer = (rl_input_pointer){0};
    rl_mouse_hid_clear();
    (void)rl_channel_relative_mouse(next);
}

void rl_wasm_mouse_mode(bool enabled)
{
    mouse_selected = enabled;
    mouse_route();
}

static void event(const uint8_t e[16])
{
    if (event_u32(e) == RL_WIRE_MOUSE) {
        if (mouse_routed) {
            relative_pointer.buttons = event_u32(e + 4) & 7u;
            relative_pointer.dx = mouse_add(relative_pointer.dx, (int32_t)event_u32(e + 8));
            relative_pointer.dy = mouse_add(relative_pointer.dy, (int32_t)event_u32(e + 12));
        }
        return;
    }
    if (transfer_picker && e[0] == TRANSFER_PAGE) {
        static const char *const pages[] = {"Graphics", "Sound", "About", "Controls"};
        if (e[4] < sizeof pages / sizeof *pages)
            rl_menu_open_settings_page(pages[e[4]]);
        return;
    }
    if (transfer_picker && e[0] == TRANSFER_LABEL) {
        const unsigned port = e[1], at = e[2], len = e[3];
        if (port < 4 && len <= 12 && at + len < sizeof transfer_labels[port]) {
            memcpy(transfer_labels[port] + at, e + 4, len);
            transfer_labels[port][at + len] = 0;
            rl_menu_set_extras(transfer_rows, 4);
        }
        return;
    }
    rl_menu_wire_event(e, now_ns());
}

static void transfer_action(const char *id)
{
    for (uint8_t i = 0; i < 4; i++)
        if (!strcmp(id, transfer_ids[i]))
            rl_channel_transfer_picker(i);
}

void rl_wasm_menu_save(void (*save)(void)) { rl_channel_on_flush(save); }

void rl_wasm_battery_prepare(void)
{
    mkdir("/data/relift", 0700);
    mkdir("/data/relift/save", 0700);
}

void rl_wasm_input_declare(const rl_port_decl *ports, uint32_t count)
{
    rl_ports_declare(ports, count);
    rl_ports_bind_defaults();
}

static float control(const rl_input_snapshot *snapshot, const char *id)
{
    return rl_ports_eval(rl_ports_find("p1", id), snapshot);
}

float rl_wasm_control(const char *id)
{
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    return control(&snapshot, id);
}

uint32_t rl_wasm_pad_bits(const char *const *controls, uint32_t count)
{
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count && i < 32; ++i)
        if (control(&snapshot, controls[i]) > 0.5f ||
            rl_ports_eval(rl_ports_find("touchpad", controls[i]), &snapshot) > 0.5f)
            mask |= 1u << i;
    return mask;
}

static void leave(void)
{
    rl_channel_flush();
    exit(0);
}
static void open_url(const char *url) { rl_channel_open_url(url); }

static void tp_settings(void) { rl_menu_open(RL_MENU_SETTINGS, false); }

static void menu_closed(int next)
{
    if (rl_touchpad_paused())
        rl_touchpad_host_settings_done(next == RL_MENU_NEXT_PAUSE ? RL_TOUCHPAD_HOST_PAUSE : RL_TOUCHPAD_HOST_RESUME);
}

static const rl_menu_host g_host = { .leave = leave, .closed = menu_closed, .open_url = open_url };
static const rl_touchpad_host g_tp_host = { .leave = leave, .settings = tp_settings };

/** @brief Menu assets (the font) are files the page mounts under /assets. */
static void *asset(const char *name, size_t *len)
{
    char path[256];
    snprintf(path, sizeof path, "/assets/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    void *data = NULL;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (n >= 0 && fseek(f, 0, SEEK_SET) == 0 && (data = malloc(n ? (size_t)n : 1)) && fread(data, 1, (size_t)n, f) == (size_t)n)
        *len = (size_t)n;
    else {
        free(data);
        data = NULL;
    }
    fclose(f);
    return data;
}

void rl_wasm_menu_start(const char *id, const char *name, int argc, char **argv)
{
    /* the same per-user folder a desktop run uses, as an absolute path under the page's /data */
    setenv("XDG_DATA_HOME", "/data", 1);
    setenv("HOME", "/data", 1);
    rl_set_asset_loader(asset);
    rl_settings_set_app("relift");
    rl_settings_set_game(id);
    rl_settings_args(argc, argv);
    transfer_picker = false;
    if (!strcmp(id, "n64"))
        for (int i = 1; i < argc; i++)
            transfer_picker |= !strcmp(argv[i], "--relift-n64-transfer-picker");
    rl_menu_set_host(&g_host);
    if (transfer_picker) {
        static const char *const titles[] = {"Controller 1", "Controller 2", "Controller 3", "Controller 4"};
        for (unsigned i = 0; i < 4; i++) {
            snprintf(transfer_labels[i], sizeof transfer_labels[i], "Transfer Pak · No cartridge chosen");
            transfer_rows[i] = (rl_menu_extra){ .page = "Controls", .id = transfer_ids[i], .title = titles[i],
                                               .sub = transfer_labels[i], .before_bindings = true, .activate = transfer_action };
        }
        rl_menu_set_extras(transfer_rows, 4);
    }
    rl_menu_load_notices("/assets/licenses/runtime-NOTICES");
    rl_touchpad_set_host(&g_tp_host);
    rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
    /* a page has no window of its own to size, no Vulkan to tune and no folder to pick: those settings do not show */
    rl_menu_set_caps(0);
    rl_menu_set_game(name, "WebAssembly", NULL, 0, 0);
    rl_channel_on_event(event);
}

static void put16(uint8_t *p, int i, uint32_t v)
{
    p[i * 2] = (uint8_t)v;
    p[i * 2 + 1] = (uint8_t)(v >> 8);
}

enum { OVERLAY_HEADER = 12 };

struct overlay_buffer {
    uint8_t *data;
    size_t capacity;
};

/* VIEW sizes both overlays. Allocate only on use, and retain capacity through smaller views. */
static bool reserve_overlay(struct overlay_buffer *buf)
{
    uint32_t w, h;
    rl_touchpad_view_size(&w, &h);
    if (!w || !h || w > UINT16_MAX || h > UINT16_MAX || (SIZE_MAX - OVERLAY_HEADER) / 4 / w < h)
        return false;
    size_t n = OVERLAY_HEADER + (size_t)w * h * 4;
    if (n > buf->capacity) {
        /* The previous packet has already been sent; don't copy it or keep it live while growing. */
        free(buf->data);
        buf->data = malloc(n);
        buf->capacity = buf->data ? n : 0;
        if (!buf->data)
            return false;
    }
    return true;
}

/** @brief The on-screen controller's pixels as one 'M' message, the picture's place as a 'P' one. */
static void touchpad_frame(void)
{
    static bool shown;
    static int32_t placed[4];
    static struct overlay_buffer buffer;
    if (!rl_touchpad_wanted()) {
        if (shown) {
            shown = false;
            const uint8_t clear[OVERLAY_HEADER] = {0};
            rl_channel_overlay(clear, sizeof clear);
            rl_channel_picture(0, 0, 0, 0);
            memset(placed, 0, sizeof placed);
        }
        return;
    }
    if (!reserve_overlay(&buffer))
        return;
    uint8_t *buf = buffer.data;
    rl_touchpad_tick(now_ns());
    int32_t pic[4];
    rl_touchpad_picture(pic);
    if (!shown || memcmp(pic, placed, sizeof pic)) {
        memcpy(placed, pic, sizeof pic);
        rl_channel_picture((uint16_t)pic[0], (uint16_t)pic[1], (uint16_t)pic[2], (uint16_t)pic[3]);
    }
    uint32_t w = 0, h = 0;
    int32_t d[4];
    const uint8_t *px = rl_touchpad_pixels(&w, &h, d);
    bool first = !shown;
    shown = true;
    if (!px || w == 0 || h == 0)
        return;
    if (first) {
        d[0] = d[1] = 0;
        d[2] = (int32_t)w;
        d[3] = (int32_t)h;
    }
    if (d[2] <= 0 || d[3] <= 0)
        return;
    size_t n = OVERLAY_HEADER + (size_t)d[2] * (size_t)d[3] * 4;
    if (n > buffer.capacity)
        return;
    put16(buf, 0, w);
    put16(buf, 1, h);
    put16(buf, 2, (uint32_t)d[0]);
    put16(buf, 3, (uint32_t)d[1]);
    put16(buf, 4, (uint32_t)d[2]);
    put16(buf, 5, (uint32_t)d[3]);
    for (int32_t y = 0; y < d[3]; y++)
        memcpy(buf + OVERLAY_HEADER + (size_t)y * (size_t)d[2] * 4, px + ((size_t)(d[1] + y) * w + (size_t)d[0]) * 4,
               (size_t)d[2] * 4);
    rl_channel_overlay(buf, n);
}

unsigned rl_wasm_touch_mask(void)
{
    if (!rl_touchpad_wanted())
        return 0;
    float v[RL_INPUT_TOUCH_PAD];
    memset(v, 0, sizeof v);
    rl_touchpad_fill(v, RL_INPUT_TOUCH_PAD);
    static const struct { int index; unsigned bit; } map[] = {
        {0, 1}, {1, 2}, {9, 4}, {8, 8}, {15, 16}, {14, 32}, {12, 64}, {13, 128},
    };
    unsigned m = 0;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (v[map[i].index] > 0.5f)
            m |= map[i].bit;
    return m;
}

bool rl_wasm_menu_frame(void)
{
    static struct overlay_buffer buffer;
    rl_menu_wire_tick(now_ns());
    bool menu = rl_menu_state() != RL_MENU_CLOSED;
    if (menu) {
        if (reserve_overlay(&buffer)) {
            size_t n = rl_menu_wire_overlay(buffer.data, buffer.capacity);
            if (n)
                rl_channel_overlay(buffer.data, n);
        }
    } else {
        uint8_t clear[OVERLAY_HEADER];
        size_t n = rl_menu_wire_overlay(clear, sizeof clear);
        if (n)
            rl_channel_overlay(clear, n);
        touchpad_frame();
    }
    mouse_paused = menu || rl_touchpad_paused();
    mouse_route();
    if (mouse_routed) {
        rl_mouse_hid_publish(&relative_pointer, NULL);
        relative_pointer.dx = relative_pointer.dy = 0;
    }
    return mouse_paused;
}
