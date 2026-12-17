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
