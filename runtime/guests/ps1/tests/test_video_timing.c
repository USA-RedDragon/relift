/**
 * @file test_video_timing.c
 * @brief Video timing: timer 1 counting hblanks, timer 0 counting the dot
 * clock, PAL line counts and the interlace field bit of GPUSTAT. Expected
 * values are psx-spx "GPU Timings": NTSC 3413 video cycles x 263 lines at
 * 53.693175 MHz, PAL 3406 x 314 at 53.203425 MHz, dot clock = video clock
 * divided by 10/8/5/7/4 for 256/320/512/368/640 pixel rows.
 */
#include "runner.h"

#include "ps1.h"

#define CPU_HZ 33868800ull

/** The CPU cycle at which video cycle v happens (rounded up, so the tick has happened). */
static uint64_t cpu_at(uint64_t v, uint64_t video_hz) { return (v * CPU_HZ + video_hz - 1) / video_hz; }

TEST(timer1_hblank_source_counts_ntsc_lines)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_write(m, 0x1F801114u, 4, 0x0100u); /* source 1: hblank */
    rl_ps1_set_now(m, cpu_at(3413ull * 10, 53693175ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 10u);
    rl_ps1_set_now(m, cpu_at(3413ull * 263, 53693175ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 263u);
    rl_ps1_destroy(m);
}

TEST(timer1_hblank_source_counts_pal_lines)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x08000008u); /* PAL */
    rl_ps1_write(m, 0x1F801114u, 4, 0x0100u);
    rl_ps1_set_now(m, cpu_at(3406ull * 314, 53203425ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 314u);
    rl_ps1_destroy(m);
}

TEST(timer0_dot_clock_follows_the_horizontal_resolution)
{
    static const uint32_t hres[5] = {0x00, 0x01, 0x02, 0x03, 0x40}; /* 256, 320, 512, 640, 368 (bit 6) */
    static const uint32_t div[5] = {10, 8, 5, 4, 7};
    for (int i = 0; i < 5; i++) {
        rl_ps1 *m = rl_ps1_create();
        CHECK(m);
        rl_ps1_set_now(m, 0);
        rl_ps1_gp1(m, 0x08000000u | hres[i]);
        rl_ps1_write(m, 0x1F801104u, 4, 0x0100u); /* source 1: dot clock */
        rl_ps1_set_now(m, cpu_at(1000ull * div[i], 53693175ull));
        CHECK_EQ(rl_ps1_timer_counter(m, 0), 1000u);
        rl_ps1_destroy(m);
    }
}

TEST(gpustat_field_bit_toggles_per_frame_in_interlace)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x08000024u); /* 480 lines, interlaced, 320 wide */
    rl_ps1_set_now(m, 1000);
    uint32_t f0 = rl_ps1_gpustat(m) >> 31;
    rl_ps1_set_now(m, cpu_at(3413ull * 263, 53693175ull) + 1000);
    uint32_t f1 = rl_ps1_gpustat(m) >> 31;
    CHECK(f0 != f1);
    rl_ps1_set_now(m, cpu_at(3413ull * 263 * 2, 53693175ull) + 1000);
    CHECK_EQ(rl_ps1_gpustat(m) >> 31, f0);
    rl_ps1_gp1(m, 0x08000000u); /* progressive: the bit reads 0 */
    CHECK_EQ(rl_ps1_gpustat(m) >> 31, 0u);
    rl_ps1_destroy(m);
}

/* Sync modes of timers 0 and 1: psx-spx "Timers" MODE bits 0-2 (0 = pause during the blank, 1 = reset at the blank,
 * 2 = reset at the blank and pause outside it, 3 = pause until the blank occurs once, then free run; timer 1 uses
 * vblank, timer 0 hblank). The blank is where the display range (GP1(06h) x1..x2 in video clocks, GP1(07h) y1..y2 in
 * lines, "GPU Display Control Commands") is not: with y1=10h y2=100h on 263 lines the vblank is 23 lines (inferred:
 * psx-spx "GPU Timings" does not give the edge positions; the vblank starts at the frame edge the runtime's vblank
 * IRQ uses, cycle 0 here). */
#define FRAME_CPU 566203ull /* floor(3413 * 263 * 33868800 / 53693175) */
#define LINE_VIDEO 3413ull

static uint64_t vblank_cpu(void) { return cpu_at(23ull * LINE_VIDEO, 53693175ull); }

static rl_ps1 *vsync_machine(void)
{
    rl_ps1 *m = rl_ps1_create();
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x07000000u | 0x10u | (0x100u << 10));
    return m;
}

TEST(timer1_sync_mode0_pauses_during_vblank)
{
    rl_ps1 *m = vsync_machine();
    rl_ps1_write(m, 0x1F801114u, 4, 0x0001u); /* sync enable, mode 0, system clock */
    rl_ps1_set_now(m, vblank_cpu() + 1000);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 1000u); /* nothing counted during the 23 blank lines */
    rl_ps1_set_now(m, FRAME_CPU + 100);
    /* the next frame's vblank started at FRAME_CPU: 100 of its cycles are paused */
    CHECK_EQ(rl_ps1_timer_counter(m, 1), (uint32_t)((FRAME_CPU - vblank_cpu()) & 0xFFFFu)); /* 16-bit counter */
    rl_ps1_destroy(m);
}

TEST(timer1_sync_mode1_resets_at_vblank)
{
    rl_ps1 *m = vsync_machine();
    rl_ps1_write(m, 0x1F801114u, 4, 0x0003u);
    rl_ps1_set_now(m, FRAME_CPU - 10);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), (uint32_t)((FRAME_CPU - 10) & 0xFFFFu));
    rl_ps1_set_now(m, FRAME_CPU + 500);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 500u); /* reset at the vblank edge, then runs free */
    rl_ps1_destroy(m);
}

TEST(timer1_sync_mode2_counts_only_inside_vblank)
{
    rl_ps1 *m = vsync_machine();
    rl_ps1_write(m, 0x1F801114u, 4, 0x0005u);
    rl_ps1_set_now(m, 700);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 700u); /* the write is inside the first vblank */
    rl_ps1_set_now(m, FRAME_CPU - 5);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), (uint32_t)vblank_cpu()); /* stopped after the blank ended */
    rl_ps1_set_now(m, FRAME_CPU + 300);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 300u); /* reset at the next vblank */
    rl_ps1_destroy(m);
}

TEST(timer1_sync_mode3_waits_for_one_vblank_then_free_runs)
{
    rl_ps1 *m = vsync_machine();
    rl_ps1_write(m, 0x1F801114u, 4, 0x0007u);
    rl_ps1_set_now(m, FRAME_CPU - 1);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 0u);
    rl_ps1_set_now(m, FRAME_CPU + 5000);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 5000u);
    rl_ps1_set_now(m, 3ull * FRAME_CPU);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), (uint32_t)((2ull * FRAME_CPU) & 0xFFFFu));
    rl_ps1_destroy(m);
}

TEST(timer0_sync_mode1_resets_at_hblank)
{
    rl_ps1 *m = rl_ps1_create();
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x06000000u | 0x260u | (0xC60u << 12));
    /* line k: hblank from video cycle k*3413 + 0xC60 */
    uint64_t start = cpu_at(3413ull * 5 + 0xC60u, 53693175ull);
    rl_ps1_write(m, 0x1F801104u, 4, 0x0003u); /* sync, mode 1, system clock */
    rl_ps1_set_now(m, start + 100);
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 100u);
    rl_ps1_destroy(m);
}

TEST(timer0_sync_modes_gate_across_both_hblank_edges)
{
    const uint64_t start = cpu_at(LINE_VIDEO + 0xC60u, 53693175ull);
    const uint64_t end = cpu_at(2 * LINE_VIDEO + 0x260u, 53693175ull);
    const uint64_t arm = start - 100;
    const uint32_t during[4] = {100, 50, 50, 50};
    const uint32_t after[4] = {175, (uint32_t)(end - start + 75), (uint32_t)(end - start), (uint32_t)(end - start + 75)};
    for (uint32_t mode = 0; mode < 4; mode++) {
        rl_ps1 *m = rl_ps1_create();
        CHECK(m);
        rl_ps1_set_now(m, arm);
        rl_ps1_gp1(m, 0x06000000u | 0x260u | (0xC60u << 12));
        rl_ps1_write(m, 0x1F801104u, 4, 1u | (mode << 1));
        rl_ps1_set_now(m, start + 50);
        CHECK_EQ(rl_ps1_timer_counter(m, 0), during[mode]);
        rl_ps1_set_now(m, end + 75);
        CHECK_EQ(rl_ps1_timer_counter(m, 0), after[mode]);
        rl_ps1_destroy(m);
    }
}
