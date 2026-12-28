/** @file n64.c
 * @brief A lifted Nintendo 64 ROM as a blocking WASI command, like gba.c: at each VI frame the picture the
 * console scans out of RDRAM goes to the host channel (channel.h) and the program blocks for the next key mask
 * (bit 0 first: a, b, select (z), start, right, left, up, down, r, l). There is no RDP renderer (no Vulkan):
 * what the CPU and RSP leave in RDRAM is what VI shows. The end of the host's input stops the program.
 */
#include "channel.h"
#include "menu_host.h"
#include <relift/audio.h>
#include <relift/menu.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include "cpu.h"
#include "n64.h"
#include "n64main.h"
#include "scheduled.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static rl_n64_run run;
static uint8_t rgb[640 * 576 * 3];
static bool stop;
static unsigned save_frames;
static bool save_enabled;
static bool save_warned;
static const char save_path[] = "/data/relift/save/cart";
static char disk_save_path[128] = "/data/relift/save/cart.ndr";
static bool disk_save_warned;
static uint8_t *disk_image;
static const rl_n64_program *program;
static uint32_t swap_request;

/** @brief The WASI clock in seconds, which stamps a disk save's last write. */
static uint64_t host_seconds(void) { return (uint64_t)time(NULL); }

/** @brief Reads the disk the program names, exactly one physical image; NULL with a message when it cannot. */
static uint8_t *disk_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "relift: cannot open the 64DD disk %s; the launcher must provide the disk\n", path);
        return NULL;
    }
    uint8_t *d = malloc(RL_N64_DD_DISK_SIZE + 1u);
    size_t n = d ? fread(d, 1, RL_N64_DD_DISK_SIZE + 1u, f) : 0;
    fclose(f);
    if (n != RL_N64_DD_DISK_SIZE) {
        fprintf(stderr, "relift: %s is not a physical 64DD image\n", path);
        free(d);
        return NULL;
    }
    return d;
}

static void save_result(int rc)
{
    if (rc < 0 && !save_warned)
        fprintf(stderr, "relift: could not write %s\n", save_path);
    save_warned = rc < 0;
}

static void flush_save(void)
{
    if (save_enabled && rl_n64_save_dirty(run.m)) {
        rl_wasm_battery_prepare();
        save_result(rl_n64_save_write(run.m, save_path));
    }
    if (disk_image && !rl_n64_dd_swapping(run.m) && rl_n64_dd_dirty(run.m)) {
        rl_wasm_battery_prepare();
        const bool failed = rl_n64_dd_save_write(run.m, disk_save_path, host_seconds()) < 0;
        if (failed && !disk_save_warned)
            fprintf(stderr, "relift: could not write %s\n", disk_save_path);
        disk_save_warned = failed;
    }
}

/** @brief Asks for disk n (1-based) to be swapped in: the disk goes out now and the next at the next frame boundary, as the drive does it. */
__attribute__((export_name("relift_swap_disk"))) void relift_swap_disk(uint32_t n) { swap_request = n; }

static uint32_t disk_menu_count(uint32_t *inserted)
{
    *inserted = run.disk_selected;
    return run.disk_count;
}

static void disk_menu_insert(uint32_t index) { (void)rl_dd_insert(index); }

static void disk_inserted(void *user, rl_n64 *m)
{
    (void)user;
    if (rl_n64_dd_save_load(m, disk_save_path, host_seconds()) < 0)
        fprintf(stderr, "relift: the disk save %s is not one; it is ignored\n", disk_save_path);
}

static void disk_swap(rl_n64 *m, uint32_t n)
{
    const uint32_t count = 1u + program->more_disk_count;
    if (!disk_image || rl_n64_dd_swapping(m) || n == 0 || n > count)
        return;
    const rl_n64_disk *d = n > 1 ? &program->more_disks[n - 2] : NULL;
    uint8_t *next = disk_load(d ? d->path : program->disk_path);
    if (!next)
        return;
    if (rl_n64_dd_dirty(m) && rl_n64_dd_save_write(m, disk_save_path, host_seconds()) < 0)
        fprintf(stderr, "relift: could not write %s\n", disk_save_path);
    if (rl_n64_dd_swap(m, next, NULL, RL_N64_HZ / 2u) != 0) {
        free(next);
        return;
    }
    free(disk_image);
    disk_image = next;
    run.disk_selected = n;
    rl_n64_dd_save_name(disk_save_path, sizeof disk_save_path, "/data/relift/save/cart.ndr", d ? d->sha256 : NULL);
}

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return 640; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return 240; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 / 60.0; }

int relift_info_main(void) { return 2; }

static bool next_keys(rl_n64 *m)
{
    static const uint16_t map[] = {RL_N64_PAD_A, RL_N64_PAD_B, RL_N64_PAD_Z, RL_N64_PAD_START, RL_N64_PAD_RIGHT,
                                   RL_N64_PAD_LEFT, RL_N64_PAD_UP, RL_N64_PAD_DOWN, RL_N64_PAD_R, RL_N64_PAD_L,
                                   RL_N64_PAD_C_UP, RL_N64_PAD_C_DOWN, RL_N64_PAD_C_LEFT, RL_N64_PAD_C_RIGHT};
    static const char *const controls[] = {"a", "b", "z", "start", "right", "left", "up", "down", "r", "l",
                                          "c_up", "c_down", "c_left", "c_right"};
    static bool picker_open;
    bool paused;
    uint32_t mask;
    do {
        if (!rl_channel_keys(&mask))
            return false;
        paused = rl_wasm_menu_frame();
        const bool controls = paused && rl_menu_controls_page();
        if (controls != picker_open) {
            picker_open = controls;
            rl_channel_n64_controls(controls);
        }
    } while (paused);
    mask |= rl_wasm_pad_bits(controls, sizeof map / sizeof *map);
    uint16_t buttons = 0;
    for (unsigned i = 0; i < sizeof map / sizeof *map; i++)
        if (mask >> i & 1u)
            buttons |= map[i];
    rl_n64_set_pad(m, 0, buttons, (int8_t)(rl_wasm_control("stick_x") * 85),
                   (int8_t)(rl_wasm_control("stick_y") * 85));
    return true;
}

static bool send_audio(rl_n64 *m)
{
    int16_t pcm[1024 * 2];
    size_t n;
    const float gain = rl_audio_gain();
    while ((n = rl_n64_audio_take(m, pcm, 1024)) != 0) {
        rl_audio_scale(pcm, pcm, (uint32_t)n * 2, gain);
        if (!rl_channel_audio(RL_N64_AUDIO_RATE, 2, pcm, n))
            return false;
    }
    return true;
}

static void on_frame(void *user, rl_n64 *m)
{
    (void)user;
    if (run.disk_request) {
        disk_swap(m, run.disk_request);
        run.disk_request = 0;
    }
    if (swap_request) {
        disk_swap(m, swap_request);
        swap_request = 0;
    }
    if (++save_frames == 60) {
        save_frames = 0;
        flush_save();
    }
    uint32_t w = 0, h = 0;
    const bool failed_video = rl_n64_scanout(m, rgb, sizeof rgb / 3, &w, &h) &&
                              !rl_channel_video((uint16_t)w, (uint16_t)h, rgb);
    if (failed_video || stop || !send_audio(m) || !next_keys(m)) {
        flush_save();
        rl_wasm_scheduled_break(&stop, run.k);
    }
}

int rl_n64_main(const rl_n64_program *p, int argc, char **argv)
{
    static const rl_guest_desc guest = {.name = "n64", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_N64_HZ};
    if (!rl_channel_open() || rl_core_init(&guest, rl_mips_cpu()) != 0)
        return 1;
    rl_startup *tx = rl_startup_begin();
    if (!tx)
        return 1;
    rl_n64 *m = rl_n64_create(p->rom, p->rom_len);
    if (!m || rl_n64_code_init(m, p->units, p->unit_count, p->code, p->code_count) != 0) {
        rl_startup_abort(tx);
        if (m)
            rl_n64_destroy(m);
        return 1;
    }
    program = p;
    const bool disk = p->disk_path && *p->disk_path;
    if (disk) {
        disk_image = disk_load(p->disk_path);
        if (!disk_image || rl_n64_dd_attach(m, p->ipl, p->ipl ? p->ipl_len : 0) != 0 || rl_n64_dd_insert(m, disk_image, NULL) != 0) {
            rl_startup_abort(tx);
            rl_n64_destroy(m);
            free(disk_image);
            disk_image = NULL;
            return 1;
        }
        rl_n64_dd_swap_hook(m, disk_inserted, NULL);
        disk_inserted(NULL, m);
    }
    char why[256];
    const int booted = disk && p->dd_boot && !(p->ipl && p->ipl_len) && (!p->rom || !p->rom_len)
                           ? rl_n64_run_init_disk(&run, m, p->dd_boot, p->dd_boot_count, p->dd_entry)
                           : rl_n64_run_init(&run, m, p->cic, p->entry);
    if (booted != 0 || rl_n64_run_rsp(&run, p->rsp, p->rsp_count, why, sizeof why) != 0) {
        rl_startup_abort(tx);
        rl_n64_run_free(&run);
        rl_n64_destroy(m);
        return 1;
    }
    run.disk_count = disk ? 1u + p->more_disk_count : 0;
    run.disk_selected = disk ? 1u : 0;
    rl_wasm_input_declare(rl_n64_ports, rl_n64_ports_count);
    rl_wasm_menu_start("n64", "Nintendo 64", argc, argv);
    for (unsigned port = 1; port < 4; ++port) {
        char key[32];
        snprintf(key, sizeof key, "n64.p%u.transfer_rom", port + 1u);
        const char *path = rl_setting_str(key);
        if (path && *path)
            rl_n64_set_pad(m, port, 0, 0, 0);
    }
    if (rl_mods_attach(p->mods, NULL, NULL, NULL)) {
        rl_startup_abort(tx);
        rl_n64_run_free(&run);
        rl_n64_destroy(m);
        return 1;
    }
    save_enabled = true;
    if (rl_n64_save_load(m, save_path) < 0)
        fprintf(stderr, "relift: could not read %s\n", save_path);
    rl_wasm_menu_save(flush_save);
    if (disk && p->disk_menu && p->more_disk_count)
        rl_menu_set_disks(disk_menu_count, disk_menu_insert);
    rl_n64_set_frame_hook(m, on_frame, NULL);
    run.check = rl_wasm_scheduled_check;
    run.check_user = &stop;
    int r = RL_OK;
    if ((rl_n64_is_pal(m) && !rl_channel_timing(50)) || !next_keys(m))
        rl_startup_abort(tx);
    else if (rl_startup_commit(tx) != 0)
        r = RL_PENDING;
    else
        r = rl_n64_run_start(&run);
    flush_save();
    rl_wasm_menu_save(NULL);
    rl_menu_set_disks(NULL, NULL);
    rl_n64_run_free(&run);
    rl_n64_destroy(m);
    free(disk_image);
    disk_image = NULL;
    return r == RL_OK ? 0 : 1;
}

extern int rl_wasi_boot(int argc, char **argv);

int main(int argc, char **argv) { return rl_wasi_boot(argc, argv); }
