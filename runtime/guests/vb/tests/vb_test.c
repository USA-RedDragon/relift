/**
 * @file vb_test.c
 * @brief The Virtual Boy machine without lifted code: the ROM fills its
 * window and the CPU's view above 0x07FFFFFF folds onto it, work RAM and VIP
 * memory mirrors, the CHR windows, the timer's period, reload and level 1
 * request with ZCLR, the stand-in frame schedule's VIP flags and level 4
 * request, HALT woken by the timer, the shadow stack of the sync point, a
 * stop that ends a HALT, the sound unit reached through its mirrors and run
 * up to the tick of an access, the sound unit's power-on state, the cartridge
 * RAM's 64 KiB, its mirrors and its save file, and a TCR write that clears the
 * zero status. Synthetic images only.
 */
#include "vbrun.h"
#include "vbsave.h"
#include "runner.h"

#include <relift/vb/run.h>

#include <stdio.h>
#include <stdlib.h>

static uint8_t rom[0x400];

static int boot(rl_vb *h)
{
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u);
    if (rl_core_init(rl_vb_guest(), rl_v810_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (rl_vb_init(h, rom, sizeof rom) != 0)
        return -1;
    rl_vb_shadow_reset();
    h->ctx->psw = 0;
    rl_thread_bind(h->thread);
    rl_sched_run(h->cpu);
    return 0;
}

TEST(vb_the_rom_and_ram_mirrors_fold_onto_the_window)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(h.mem[VB_ROM + 0x400u + 5u], rom[5]);
    CHECK_EQ(h.mem[VB_ROM + VB_ROM_WINDOW - 1u], rom[0x3FF]);
    CHECK_EQ(rl_vb_read(&h, 0xFFFFFFF0u, 1, 0), rom[0x3F0]);
    CHECK_EQ(rl_vb_read(&h, 0x0F000004u, 4, 0), rl_ld32(rom, 4));
    rl_vb_write(&h, 0x05012344u, 4, 0x11223344u, 0);
    CHECK_EQ(rl_ld32(h.mem, VB_WRAM + 0x2344u), 0x11223344u);
    CHECK_EQ(rl_vb_read(&h, 0xFD002344u, 2, 0), 0x3344u);
    rl_vb_write(&h, 0x07000000u, 1, 0xAA, 0);
    CHECK_EQ(h.mem[VB_ROM], rom[0]);
    rl_vb_write(&h, 0x0007A010u, 2, 0xBEEF, 0);
    CHECK_EQ(rl_ld16(h.mem, 0x0E010u), 0xBEEFu);
    CHECK_EQ(rl_vb_read(&h, 0x0005F844u, 2, 0), 2u);
    rl_vb_free(&h);
}

TEST(vb_the_timer_counts_reloads_and_requests_level_1)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    rl_vb_write(&h, VB_HW + VB_HW_TLR, 1, 9, 0);
    rl_vb_write(&h, VB_HW + VB_HW_THR, 1, 0, 0);
    rl_vb_write(&h, VB_HW + VB_HW_TCR, 1, VB_TCR_ENABLE | VB_TCR_INT, 0);
    CHECK_EQ(rl_vb_read(&h, VB_HW + VB_HW_TLR, 1, 0), 9u);
    CHECK_EQ(rl_vb_read(&h, VB_HW + VB_HW_TLR, 1, 4 * VB_TIMER_SLOW), 5u);
    CHECK_EQ(rl_vb_level(&h), -1);
    rl_v810_halt(h.ctx, h.mem);
    CHECK_EQ(h.ctx->halted, RL_V810_RUNNING);
    CHECK_EQ(rl_sched_now(h.cpu), 9u * VB_TIMER_SLOW);
    CHECK_EQ(rl_vb_level(&h), VB_LEVEL_TIMER);
    CHECK_EQ(h.timer_zeros, 1u);
    CHECK(rl_vb_read(&h, VB_HW + VB_HW_TCR, 1, rl_sched_now(h.cpu)) & VB_TCR_ZSTAT);
    rl_vb_write(&h, VB_HW + VB_HW_TCR, 1, VB_TCR_ENABLE | VB_TCR_INT | VB_TCR_ZCLR, rl_sched_now(h.cpu));
    CHECK_EQ(rl_vb_level(&h), -1);
    rl_vb_free(&h);
}

TEST(vb_the_frame_schedule_raises_the_vip_flags_in_order)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(h.frames, 1u);
    uint16_t pnd = (uint16_t)rl_vb_read(&h, VB_VIP_REGS + VB_VIP_INTPND, 2, 0);
    CHECK_EQ(pnd & (VB_VIP_FRAMESTART | VB_VIP_GAMESTART), VB_VIP_FRAMESTART | VB_VIP_GAMESTART);
    rl_vb_write(&h, VB_VIP_REGS + VB_VIP_INTCLR, 2, 0xFFFF, 0);
    rl_vb_write(&h, VB_VIP_REGS + VB_VIP_XPCTRL, 2, 0x0002, 0);
    rl_vb_write(&h, VB_VIP_REGS + VB_VIP_INTENB, 2, VB_VIP_XPEND, 0);
    CHECK_EQ(rl_vb_level(&h), -1);
    rl_v810_halt(h.ctx, h.mem);
    CHECK_EQ(rl_sched_now(h.cpu), VB_FRAME_CYCLES + VB_XP_CYCLES);
    CHECK_EQ(rl_vb_level(&h), VB_LEVEL_VIP);
    pnd = (uint16_t)rl_vb_read(&h, VB_VIP_REGS + VB_VIP_INTPND, 2, 0);
    CHECK(pnd & VB_VIP_LFBEND);
    CHECK(pnd & VB_VIP_XPEND);
    CHECK(!(rl_vb_read(&h, VB_VIP_REGS + VB_VIP_XPSTTS, 2, 0) & 0x0004u));
    CHECK_EQ(h.frames, 2u);
    rl_vb_free(&h);
}

TEST(vb_the_sync_point_keeps_a_shadow_stack_of_calls)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    rl_ctx *c = h.ctx;
    c->time.budget = 1000;
    CHECK_EQ(rl_vb_sync(c, h.mem, 0x07000200u, RL_VB_SYNC_CALL, 0x07000104u), RL_OK);
    CHECK_EQ(rl_vb_sync(c, h.mem, 0x07000104u, RL_VB_SYNC_RETURN, 0), RL_OK);
    CHECK_EQ(rl_vb_stats_get()->return_redirects, 0u);
    CHECK_EQ(rl_vb_sync(c, h.mem, 0x07000200u, RL_VB_SYNC_CALL, 0x07000104u), RL_OK);
    CHECK_EQ(rl_vb_sync(c, h.mem, 0x07000300u, RL_VB_SYNC_RETURN, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x07000300u);
    CHECK_EQ(rl_vb_stats_get()->return_redirects, 1u);
    rl_vb_free(&h);
}

TEST(vb_a_stop_ends_a_halt_and_the_run)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    rl_ctx *c = h.ctx;
    c->psw = RL_V810_PSW_ID;
    h.stop_frames = 3;
    rl_v810_halt(c, h.mem);
    CHECK_EQ(c->halted, RL_V810_RUNNING);
    CHECK(h.stop);
    CHECK_EQ(h.frames, 3u);
    CHECK_EQ(rl_vb_sync(c, h.mem, 0x07000002u, RL_VB_SYNC_JUMP, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    rl_vb_free(&h);
}

TEST(vb_the_vsu_takes_byte_writes_through_its_mirrors_and_runs_by_the_tick)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    for (uint32_t i = 0; i < 32; i++)
        rl_vb_write(&h, 0x01000000u + 4u * i, 1, 0x20u + i, 0);
    rl_vb_write(&h, 0x01800000u + 0x408u, 1, (2048u - VB_VSU_WAVE_TICKS) & 0xFFu, 0);
    rl_vb_write(&h, 0x0100040Cu, 1, (2048u - VB_VSU_WAVE_TICKS) >> 8, 0);
    rl_vb_write(&h, 0x09000404u, 1, 0xF0, 0);
    rl_vb_write(&h, 0x01000410u, 1, 0xF0, 0);
    rl_vb_write(&h, 0x01000400u, 1, 0x80, 0);
    CHECK(h.vsu.ch[0].active);
    CHECK_EQ(h.vsu.ch[0].lrv, 0xF0u);
    rl_vb_sound_sync(&h, 10u * VB_VSU_CLOCKS + 7u);
    CHECK_EQ(h.vsu.samples, 11u);
    CHECK_EQ(h.vsu.raw[0], ((0x20u + 10u) * 29u) >> 4);
    CHECK_EQ(h.vsu.raw[1], 0u);
    rl_vb_write(&h, 0x01000000u, 1, 0x3F, 10u * VB_VSU_CLOCKS + 7u);
    CHECK_EQ(rl_vb_read(&h, 0x01000000u, 1, 0), 0x20u);
    rl_vb_write(&h, 0x01000580u, 1, 1, 20u * VB_VSU_CLOCKS);
    CHECK_EQ(h.vsu.samples, 20u);
    CHECK(!h.vsu.ch[0].active);
    rl_vb_free(&h);
}

TEST(vb_the_sound_unit_starts_from_its_power_on_state)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(h.vsu.latch_left, VB_VSU_SAMPLE_TICKS);
    rl_vb_write(&h, 0x01000548u, 1, 0xF4, 0);
    rl_vb_write(&h, 0x0100054Cu, 1, 0x07, 0);
    rl_vb_write(&h, 0x01000544u, 1, 0xFF, 0);
    rl_vb_write(&h, 0x01000550u, 1, 0xF0, 0);
    rl_vb_write(&h, 0x01000540u, 1, 0x80, 0);
    rl_vb_sound_sync(&h, VB_VSU_CLOCKS - VB_VSU_TICK_CLOCKS);
    CHECK_EQ(h.vsu.samples, 1u);
    CHECK_EQ(h.vsu.raw[0], 0u);
    rl_vb_sound_sync(&h, 2u * VB_VSU_CLOCKS);
    CHECK_EQ(h.vsu.raw[0], (63u * 29u) >> 4);
    rl_vb_free(&h);
}

static void save_path(char *out, size_t n, const char *name)
{
    const char *dir = getenv("TMPDIR");
    snprintf(out, n, "%s/%s", dir ? dir : ".", name);
    remove(out);
}

TEST(vb_the_cartridge_ram_is_64_kib_mirrored_through_its_window)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(VB_SRAM_SIZE, 0x10000u);
    rl_vb_write(&h, 0x0600FFFEu, 2, 0xA55Au, 0);
    CHECK_EQ(rl_ld16(h.mem, VB_SRAM + 0xFFFEu), 0xA55Au);
    CHECK_EQ(rl_vb_read(&h, 0x06FFFFFEu, 2, 0), 0xA55Au);
    rl_vb_write(&h, 0x06012000u, 1, 0x42, 0);
    CHECK_EQ(h.mem[VB_SRAM + 0x2000u], 0x42u);
    CHECK_EQ(h.sram_writes, 3u);
    rl_vb_write(&h, 0x06002000u, 1, 0x42, 0);
    CHECK_EQ(h.sram_writes, 3u);
    rl_vb_free(&h);
}

TEST(vb_the_cartridge_ram_saves_and_loads_back)
{
    char path[512];
    save_path(path, sizeof path, "vb-save-test.sav");
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(rl_vb_save_load(&h, path), 1);
    CHECK_EQ(rl_vb_save_store(&h, path), 1);
    FILE *f = fopen(path, "rb");
    CHECK(f == NULL);
    rl_vb_write(&h, 0x06000010u, 1, 0x5A, 0);
    rl_vb_write(&h, 0x0600FFFFu, 1, 0xC3, 0);
    CHECK_EQ(rl_vb_save_store(&h, path), 0);
    CHECK_EQ(rl_vb_save_store(&h, path), 1);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK_EQ(fseek(f, 0, SEEK_END), 0);
    CHECK_EQ(ftell(f), (long)VB_SRAM_SIZE);
    fclose(f);
    rl_vb_free(&h);

    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(h.mem[VB_SRAM + 0x10u], 0u);
    CHECK_EQ(rl_vb_save_load(&h, path), 0);
    CHECK_EQ(h.mem[VB_SRAM + 0x10u], 0x5Au);
    CHECK_EQ(rl_vb_read(&h, 0x06FFFFFFu, 1, 0), 0xC3u);
    CHECK_EQ(rl_vb_save_store(&h, path), 1);
    rl_vb_write(&h, 0x06000010u, 1, 0, 0);
    rl_vb_write(&h, 0x0600FFFFu, 1, 0, 0);
    CHECK_EQ(rl_vb_save_store(&h, path), 0);
    rl_vb_free(&h);

    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(rl_vb_save_load(&h, path), 0);
    CHECK_EQ(h.mem[VB_SRAM + 0x10u], 0u);
    rl_vb_free(&h);
    remove(path);
}

TEST(vb_a_save_of_the_wrong_size_is_refused)
{
    char path[512];
    save_path(path, sizeof path, "vb-save-short.sav");
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    for (unsigned i = 0; i < 0x2000u; i++)
        fputc(0x77, f);
    fclose(f);
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    CHECK_EQ(rl_vb_save_load(&h, path), -1);
    CHECK_EQ(h.mem[VB_SRAM], 0u);
    CHECK(!h.sram_loaded);
    rl_vb_free(&h);
    remove(path);
}

TEST(vb_a_tcr_write_without_the_interrupt_enable_clears_the_zero_status)
{
    static rl_vb h;
    CHECK_EQ(boot(&h), 0);
    rl_vb_write(&h, VB_HW + VB_HW_TLR, 1, 200, 0);
    rl_vb_write(&h, VB_HW + VB_HW_THR, 1, 0, 0);
    rl_vb_write(&h, VB_HW + VB_HW_TCR, 1, VB_TCR_ENABLE, 0);
    uint64_t t = 7u;
    h.tcr |= VB_TCR_ZSTAT;
    CHECK(rl_vb_read(&h, VB_HW + VB_HW_TCR, 1, t) & VB_TCR_ZSTAT);
    rl_vb_write(&h, VB_HW + VB_HW_TCR, 1, VB_TCR_ENABLE | VB_TCR_INT, t);
    CHECK(rl_vb_read(&h, VB_HW + VB_HW_TCR, 1, t) & VB_TCR_ZSTAT);
    rl_vb_write(&h, VB_HW + VB_HW_TCR, 1, VB_TCR_ENABLE, t);
    CHECK(!(rl_vb_read(&h, VB_HW + VB_HW_TCR, 1, t) & VB_TCR_ZSTAT));
    rl_vb_free(&h);
}
