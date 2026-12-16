/** @file n64.c
 * @brief A lifted Nintendo 64 ROM as a blocking WASI command, like gba.c: at each VI frame the picture the
 * console scans out of RDRAM goes to the host channel (channel.h) and the program blocks for the next key mask
 * (bit 0 first: a, b, select (z), start, right, left, up, down, r, l). There is no RDP renderer (no Vulkan):
 * what the CPU and RSP leave in RDRAM is what VI shows. The end of the host's input stops the program.
 */
#include "channel.h"
#include "cpu.h"
#include "n64.h"
#include "n64main.h"
#include <stdio.h>
#include <string.h>

static rl_n64_run run;
static uint8_t rgb[640 * 576 * 3];
static bool stop;

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return 640; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return 240; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 / 60.0; }

int relift_info_main(void) { return 2; }

static bool next_keys(rl_n64 *m)
{
    static const uint16_t map[10] = {RL_N64_PAD_A, RL_N64_PAD_B, RL_N64_PAD_Z, RL_N64_PAD_START, RL_N64_PAD_RIGHT,
                                     RL_N64_PAD_LEFT, RL_N64_PAD_UP, RL_N64_PAD_DOWN, RL_N64_PAD_R, RL_N64_PAD_L};
    uint32_t mask;
    if (!rl_channel_keys(&mask))
        return false;
    uint16_t buttons = 0;
    for (unsigned i = 0; i < 10; i++)
        if (mask >> i & 1u)
            buttons |= map[i];
    rl_n64_set_pad(m, 0, buttons, 0, 0);
    return true;
}

static void on_frame(void *user, rl_n64 *m)
{
    (void)user;
    uint32_t w = 0, h = 0;
    if (rl_n64_scanout(m, rgb, sizeof rgb / 3, &w, &h) && (!rl_channel_video((uint16_t)w, (uint16_t)h, rgb)))
        stop = true;
    if (!stop && !next_keys(m))
        stop = true;
    if (stop)
        rl_sched_break(run.k);
}

static void on_check(void *user, rl_ctx *c)
{
    (void)user;
    (void)c;
    if (stop)
        rl_process_exit(0);
}

int rl_n64_main(const rl_n64_program *p, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const rl_guest_desc guest = {.name = "n64", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_N64_HZ};
    if (!rl_channel_open() || rl_core_init(&guest, rl_mips_cpu()) != 0)
        return 1;
    rl_n64 *m = rl_n64_create(p->rom, p->rom_len);
    if (!m || rl_n64_code_init(m, p->units, p->unit_count, p->code, p->code_count) != 0)
        return 1;
    char why[256];
    if (rl_n64_run_init(&run, m, p->cic, p->entry) != 0 || rl_n64_run_rsp(&run, p->rsp, p->rsp_count, why, sizeof why) != 0)
        return 1;
    rl_n64_set_frame_hook(m, on_frame, NULL);
    run.check = on_check;
    if (!next_keys(m))
        return 0;
    int r = rl_n64_run_start(&run);
    rl_n64_run_free(&run);
    rl_n64_destroy(m);
    return r == RL_OK ? 0 : 1;
}

extern int rl_wasi_boot(void);

int main(void) { return rl_wasi_boot(); }
