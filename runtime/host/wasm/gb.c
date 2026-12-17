/** @file gb.c
 * @brief A lifted Game Boy cartridge as a blocking WASI command: at each frame boundary it sends one RGB
 * frame on the host channel (channel.h) and blocks for the key mask of the next frame (bit 0 first: a, b,
 * select, start, right, left, up, down). The end of the host's input stops the program.
 */
#include <relift/finish.h>
#include "channel.h"
#include "exact_int.h"
#include "gbmain.h"
#include "sm83.h"
#include <string.h>

static rlgbd *device;
static rl_ctx cpu;
static uint8_t mem[65536];
static uint32_t frames;
static uint64_t deadline;

enum { FRAME = 100 };

/** Stop before opening the next instruction. Resume through the lifted dispatch table. */
static int poll_frame(void *user, rl_ctx *c, uint16_t pc)
{
    (void)user;
    if (rlgbd_now(device) >= deadline)
        return RL_EXIT_SOFTWARE;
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
    static const rl_guest_desc guest = {.name = "gb", .page_size = 4096, .address_bits = 16, .tick_hz = 4194304};
    if (rl_core_init(&guest, rl_sm83_cpu()) || p->rom_len <= 0x147)
        return 1;
    bool dmg = !strcmp(p->model, "dmg");
    if (!dmg && strcmp(p->model, "cgb"))
        return 1;
    bool mbc1 = p->rom[0x147] >= 1 && p->rom[0x147] <= 3;
    device = rlgbd_new(dmg ? 0 : 1, p->rom, p->rom_len);
    if (!device || rl_gbx_init(device, p->rom, p->rom_len, dmg, mbc1))
        return 1;
    for (uint32_t i = 0; i < p->unit_count; i++)
        if (rl_gbx_add_unit(p->units[i].unit, p->units[i].bank))
            return 1;
    for (uint32_t i = 0; i < p->ram_count; i++)
        if (rl_gbx_add_ram(p->ram[i].pc, p->ram[i].op, p->ram[i].fn))
            return 1;
    for (uint32_t i = 0; i < p->halt_bug_count; i++)
        if (rl_gbx_add_halt_bug(p->halt_bug[i].bank, p->halt_bug[i].pc, p->halt_bug[i].fn))
            return 1;
    for (uint32_t i = 0; i < p->live_count; i++)
        if (rl_gbx_add_live(p->live[i].bank, p->live[i].pc, p->live[i].op, p->live[i].fn))
            return 1;
    for (uint32_t i = 0; i < p->sled_count; i++)
        if (rl_gbx_add_sled(p->sleds[i].bank, p->sleds[i].start, p->sleds[i].end))
            return 1;
    rlgbd_regs r;
    rlgbd_get_regs(device, &r);
    cpu = (rl_ctx){.a = r.a, .f = r.f, .b = r.b, .c = r.c, .d = r.d, .e = r.e, .h = r.h, .l = r.l, .sp = r.sp, .pc = r.pc};
    rl_dispatch_view(&cpu);
    rl_gbx_set_poll(poll_frame, NULL);
    return 0;
}

extern int rl_wasi_boot(void);

__attribute__((export_name("relift_width"))) uint32_t relift_width(void) { return 160; }
__attribute__((export_name("relift_height"))) uint32_t relift_height(void) { return 144; }
__attribute__((export_name("relift_frame_ms"))) double relift_frame_ms(void) { return 1000.0 * 70224.0 / 4194304.0; }

/** One frame: apply the key mask, run to the next frame boundary, return its RGB pixels. */
static const uint8_t *step(uint32_t pad)
{
    rlgbd_set_buttons(device, (uint8_t)pad);
    deadline = rlgbd_now(device) + 4194304;
    cpu.pend = (rl_pending){0};
    if (rl_gbx_run(&cpu, mem, cpu.pc) != FRAME)
        return NULL;
    return rlgbd_frame_rgb(device);
}

int main(void)
{
    uint32_t pad;
    if (!rl_channel_open() || rl_wasi_boot())
        return rl_finish_main(1);
    while (rl_channel_keys(&pad)) {
        const uint8_t *rgb = step(pad);
        if (!rgb || !rl_channel_video(160, 144, rgb))
            return rl_finish_main(RL_EXIT_SOFTWARE);
    }
    return rl_finish_main(0);
}
