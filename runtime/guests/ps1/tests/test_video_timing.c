/**
 * @file test_video_timing.c
 * @brief Video timing: timer 1 counting hblanks, timer 0 counting the dot
 * clock, PAL line counts and the interlace field bit of GPUSTAT. Expected
 * values are psx-spx "GPU Timings": NTSC 3412.5 video clocks x 263 lines
 * at 53.693175 MHz, PAL 3405 x 314 at 53.203425 MHz, dot clock = video clock
 * divided by 10/8/5/7/4 for 256/320/512/368/640 pixel rows.
 */
#include "runner.h"

#include "ps1.h"
#include "relift/sched.h"

#include <unistd.h>

#define CPU_HZ 33868800ull

/** The CPU cycle at which half video clock v happens (rounded up, so the tick has happened). */
static uint64_t cpu_at(uint64_t v, uint64_t video_hz) { return (v * CPU_HZ + 2u * video_hz - 1) / (2u * video_hz); }

/** Runs due events through CPU cycle c, inclusive. */
static void run_to(rl_sched_cpu *k, uint64_t c)
{
    uint64_t now = rl_sched_cycles(k);
    CHECK(c >= now);
    rl_sched_stall(k, c - now);
    rl_sched_run(k);
    CHECK_EQ(rl_sched_cycles(k), c);
}

/* psx-spx GPU Timings: 262.5/312.5 lines per interlaced field, at
 * 3412.5/3405 video clocks per line (NTSC/PAL respectively). */
TEST(interlaced_ntsc_and_pal_vblank_edges_keep_fractional_periods)
{
    alarm(10);
    for (uint32_t pal = 0; pal < 2; pal++) {
        rl_ps1 *m = rl_ps1_create();
        rl_sched *s = rl_sched_create(NULL);
        CHECK(m && s);
        rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
        CHECK(k);
        rl_ps1_gp1(m, 0x08000024u | (pal << 3));
        rl_ps1_attach(m, s, k);
        uint64_t clocks2 = pal ? 6810u : 6825u;
        uint64_t lines2 = pal ? 625u : 525u;
        uint64_t hz = pal ? 53203425u : 53693175u;
        uint32_t f0 = rl_ps1_gpustat(m) >> 31;
        for (uint64_t field = 1; field <= 2; field++) {
            uint64_t edge = field * clocks2 * lines2 * CPU_HZ / (4u * hz);
            run_to(k, edge - 1);
            CHECK_EQ(rl_ps1_vblanks(m), field - 1);
            CHECK_EQ(rl_ps1_gpustat(m) >> 31, f0 ^ ((field - 1) & 1u));
            run_to(k, edge);
            CHECK_EQ(rl_ps1_vblanks(m), field);
            CHECK_EQ(rl_ps1_gpustat(m) >> 31, f0 ^ (field & 1u));
        }
        rl_sched_destroy(s);
        rl_ps1_destroy(m);
    }
    alarm(0);
}

TEST(gp1_08_rephases_pal_to_ntsc_without_losing_fractional_carry)
{
    alarm(10);
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000008u); /* PAL before attach */
    rl_ps1_attach(m, s, k);
    uint64_t last = 100ull * 3405u * 314u * CPU_HZ / 53203425u;
    run_to(k, last + 300000u); /* mid-frame, after exactly 100 PAL vblanks */
    CHECK_EQ(rl_ps1_vblanks(m), 100u);
    rl_ps1_gp1(m, 0x08000000u);
    for (uint64_t f = 1; f <= 100; f++) {
        uint64_t edge = last + f * 6825u * 263u * CPU_HZ / (2u * 53693175ull);
        run_to(k, edge - 1);
        CHECK_EQ(rl_ps1_vblanks(m), 99u + f);
        run_to(k, edge);
        CHECK_EQ(rl_ps1_vblanks(m), 100u + f);
        /* Neither a horizontal resolution change nor a repeated mode write
         * may throw away the fractional CPU cycles since the real switch. */
        uint32_t mode = 0x08000000u | (uint32_t)(f & 3u);
        rl_ps1_gp1(m, mode);
        rl_ps1_gp1(m, mode);
    }
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
    alarm(0);
}

TEST(gp1_08_shorter_overdue_frame_uses_one_future_edge_for_irq_and_timer1)
{
    alarm(10);
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000008u);
    rl_ps1_attach(m, s, k);
    uint64_t pal = 3405ull * 314u * CPU_HZ / 53203425u;
    uint64_t ntsc = 6825ull * 263u * CPU_HZ / (2u * 53693175ull);
    uint64_t change = pal + ntsc + 100;
    run_to(k, change);
    CHECK_EQ(rl_ps1_vblanks(m), 1u);
    CHECK(rl_ps1_write(m, 0x1F801114u, 4, 0x0003u)); /* Timer 1 resets on vblank */
    CHECK(rl_ps1_write(m, 0x1F801110u, 4, 50u));
    rl_ps1_gp1(m, 0x08000000u);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 50u);
    CHECK_EQ(rl_ps1_vblanks(m), 1u);
    run_to(k, change + 1);
    CHECK_EQ(rl_ps1_vblanks(m), 2u);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 0u);
    run_to(k, change + 38);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 37u);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
    alarm(0);
}

TEST(gp1_00_soft_reset_preserves_elapsed_timer0_dots)
{
    alarm(10);
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000009u); /* PAL, 320 wide: one dot per 8 video clocks */
    rl_ps1_attach(m, s, k);
    CHECK(rl_ps1_write(m, 0x1F801108u, 4, 300u));
    CHECK(rl_ps1_write(m, 0x1F801104u, 4, 0x0110u)); /* dot source, target IRQ */
    run_to(k, 1000u);
    rl_ps1_gp1(m, 0x00000000u); /* NTSC, 256 wide: one dot per 10 video clocks */
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 196u); /* floor(1000 * 53203425 / (33868800 * 8)) */
    /* 158 NTSC dots have elapsed at reset; the 104 remaining ticks hit
     * target at NTSC dot 262, not the original PAL deadline. */
    uint64_t edge = cpu_at(2u * 10u * 262u, 53693175ull);
    run_to(k, edge - 1);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR0, 0u);
    run_to(k, edge);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR0, RL_PS1_IRQ_TMR0);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
    alarm(0);
}

TEST(gp1_00_soft_reset_reposts_timer1_hblank_irq)
{
    alarm(10);
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000008u);
    rl_ps1_attach(m, s, k);
    CHECK(rl_ps1_write(m, 0x1F801118u, 4, 1u));
    CHECK(rl_ps1_write(m, 0x1F801114u, 4, 0x0110u)); /* HBlank source, target IRQ */
    run_to(k, 1000u);
    rl_ps1_gp1(m, 0x00000000u);
    uint64_t edge = cpu_at(6825u, 53693175ull); /* NTSC line ends earlier than the PAL line */
    run_to(k, edge - 1);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR1, 0u);
    run_to(k, edge);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_TMR1, RL_PS1_IRQ_TMR1);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
    alarm(0);
}

TEST(gp1_00_soft_reset_rephases_vblank_when_it_restores_ntsc)
{
    alarm(10);
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_gp1(m, 0x08000008u);
    rl_ps1_attach(m, s, k);
    run_to(k, 300000u);
    rl_ps1_gp1(m, 0x00000000u);
    uint64_t edge = 6825ull * 263u * CPU_HZ / (2u * 53693175ull);
    run_to(k, edge - 1);
    CHECK_EQ(rl_ps1_vblanks(m), 0u);
    run_to(k, edge);
    CHECK_EQ(rl_ps1_vblanks(m), 1u);
    rl_sched_destroy(s);
    rl_ps1_destroy(m);
    alarm(0);
}

TEST(timer1_hblank_source_counts_ntsc_lines)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_write(m, 0x1F801114u, 4, 0x0100u); /* source 1: hblank */
    rl_ps1_set_now(m, cpu_at(6825ull * 10, 53693175ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 10u);
    rl_ps1_set_now(m, cpu_at(6825ull * 263, 53693175ull));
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
    rl_ps1_set_now(m, cpu_at(6810ull * 314, 53203425ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 314u);
    rl_ps1_destroy(m);
}

TEST(timer0_dot_clock_counts_whole_dots_per_line)
{
    static const uint32_t hres[5] = {0x00, 0x01, 0x02, 0x03, 0x40};
    static const uint32_t want[2][5] = {{341, 426, 682, 853, 487}, {340, 426, 681, 851, 486}};
    for (uint32_t pal = 0; pal < 2; pal++) {
        uint64_t line = pal ? 6810 : 6825;
        uint64_t hz = pal ? 53203425 : 53693175;
        for (uint32_t i = 0; i < 5; i++) {
            rl_ps1 *m = rl_ps1_create();
            CHECK(m);
            rl_ps1_gp1(m, 0x08000000u | hres[i] | (pal << 3));
            CHECK(rl_ps1_write(m, 0x1F801104u, 4, 0x0100u));
            for (uint32_t n = 1; n <= 5; n++) {
                rl_ps1_set_now(m, cpu_at(line * n, hz));
                CHECK_EQ(rl_ps1_timer_counter(m, 0), n * want[pal][i]);
            }
            rl_ps1_destroy(m);
        }
    }
}

/* ps1-tests timers/psx.log, 320-wide dot source: steady measurements 112025–112034
 * near 263 whole lines of 426 dots, not the continuous-divider ~112200. */
TEST(timer0_dot_clock_matches_console_frame_sample)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x08000001u);
    CHECK(rl_ps1_write(m, 0x1F801104u, 4, 0x0100u));
    rl_ps1_set_now(m, cpu_at(6825ull * 263, 53693175ull));
    CHECK_EQ(rl_ps1_timer_counter(m, 0), (263u * 426u) & 0xffffu);
    rl_ps1_destroy(m);
}

TEST(gpustat_field_bit_toggles_per_frame_in_interlace)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x08000024u); /* 480 lines, interlaced, 320 wide */
    rl_ps1_set_now(m, 1000);
    uint32_t f0 = rl_ps1_gpustat(m) >> 31;
    rl_ps1_set_now(m, cpu_at(6825ull * 525 / 2, 53693175ull) + 1000);
    uint32_t f1 = rl_ps1_gpustat(m) >> 31;
    CHECK(f0 != f1);
    rl_ps1_set_now(m, cpu_at(6825ull * 525, 53693175ull) + 1000);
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
#define FRAME_CPU 566120ull /* floor(3412.5 * 263 * 33868800 / 53693175) */
#define LINE_VIDEO2 6825ull

static uint64_t vblank_cpu(void) { return cpu_at(23ull * LINE_VIDEO2, 53693175ull); }

static rl_ps1 *vsync_machine(void)
{
    rl_ps1 *m = rl_ps1_create();
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x07000000u | 0x10u | (0x100u << 10));
    return m;
}

TEST(timer1_sync_vblank_uses_the_reset_vertical_range)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1F801114u, 4, 0x0001u));
    rl_ps1_set_now(m, vblank_cpu() + 1000);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 1000u);
    rl_ps1_destroy(m);
}

TEST(timer1_sync_preserves_fractional_interlaced_blank_length)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x08000024u);
    rl_ps1_gp1(m, 0x07000000u | (239u << 10));
    CHECK(rl_ps1_write(m, 0x1F801114u, 4, 0x0001u)); /* pause during vertical blank */
    /* 262.5 - 239 = 23.5 blank lines. Round the quarter-clock product
     * up only at the final CPU boundary (50585, not 50586). */
    uint64_t end = (47ull * 6825u * CPU_HZ + 4u * 53693175ull - 1) / (4u * 53693175ull);
    rl_ps1_set_now(m, end + 1);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 1u);
    rl_ps1_destroy(m);
}

TEST(timer0_sync_resets_at_the_default_hblank_start)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, 0x1F801104u, 4, 0x0003u));
    uint64_t start = cpu_at(LINE_VIDEO2 + 2u * 0xC00u, 53693175ull);
    rl_ps1_set_now(m, start - 1);
    CHECK(rl_ps1_timer_counter(m, 0) > 1000u);
    rl_ps1_set_now(m, start);
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 0u);
    rl_ps1_set_now(m, start + 100);
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 100u);
    rl_ps1_destroy(m);
}

TEST(timer_sync_explicit_zero_ranges_keep_the_entire_scan_blank)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x06000000u);
    rl_ps1_gp1(m, 0x07000000u);
    CHECK(rl_ps1_write(m, 0x1F801104u, 4, 0x0001u));
    CHECK(rl_ps1_write(m, 0x1F801114u, 4, 0x0001u));
    rl_ps1_set_now(m, 100000);
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 0u);
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 0u);
    rl_ps1_destroy(m);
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
    CHECK_EQ(rl_ps1_timer_counter(m, 1), 0u); /* mode 2 reads zero outside the blank */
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
    /* line k: hblank from video cycle k*3412.5 + 0xC60 */
    uint64_t start = cpu_at(6825ull * 5 + 2u * 0xC60u, 53693175ull);
    rl_ps1_write(m, 0x1F801104u, 4, 0x0003u); /* sync, mode 1, system clock */
    rl_ps1_set_now(m, start + 100);
    CHECK_EQ(rl_ps1_timer_counter(m, 0), 100u);
    rl_ps1_destroy(m);
}

TEST(timer0_sync_modes_gate_across_both_hblank_edges)
{
    const uint64_t start = cpu_at(LINE_VIDEO2 + 2u * 0xC60u, 53693175ull);
    const uint64_t end = cpu_at(2 * LINE_VIDEO2 + 2u * 0x260u, 53693175ull);
    const uint64_t arm = start - 100;
    const uint32_t during[4] = {100, 50, 50, 50};
    const uint32_t after[4] = {175, (uint32_t)(end - start + 75), 0, (uint32_t)(end - start + 75)};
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

/* Display ranges applied at present: psx-spx "GP1(06h) - Horizontal Display range" (x1 260h is the first visible pixel,
 * pixels per line = (((x2 - x1) / cycles_per_pix) + 2) AND NOT 3, in video clock units) and "GP1(07h) - Vertical Display
 * range" (lines = y2 - y1; 88h - 120 = 16 is the first line of a centered NTSC picture). The picture is placed at
 * ((x1 - 260h) / cycles_per_pix, y1 - 16) of the nominal frame and the rest of the frame is black. */
TEST(display_ranges_place_and_clip_the_picture_at_present)
{
    static uint8_t rgb[640 * 480 * 3];
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x03000000u); /* display on */
    rl_ps1_gp1(m, 0x08000001u); /* 320 x 240 */
    rl_ps1_gp0(m, 0x02FFFFFFu);
    rl_ps1_gp0(m, 0x00000000u);
    rl_ps1_gp0(m, (240u << 16) | 320u);
    rl_ps1_gp1(m, 0x06000000u | (0x260u + 8u * 16u) | ((0x260u + 8u * 16u + 8u * 288u) << 12));
    rl_ps1_gp1(m, 0x07000000u | 24u | ((24u + 200u) << 10));
    uint32_t w = 0, h = 0;
    CHECK(rl_ps1_display(m, rgb, &w, &h));
    CHECK_EQ(w, 320u);
    CHECK_EQ(h, 240u);
#define PX(x, y) rgb[((size_t)(y) * w + (x)) * 3u]
    CHECK_EQ(PX(15, 100), 0u);
    CHECK_EQ(PX(16, 100), 0xFFu);
    CHECK_EQ(PX(16 + 287, 100), 0xFFu);
    CHECK_EQ(PX(16 + 288, 100), 0u);
    CHECK_EQ(PX(100, 7), 0u);
    CHECK_EQ(PX(100, 8), 0xFFu);
    CHECK_EQ(PX(100, 8 + 199), 0xFFu);
    CHECK_EQ(PX(100, 8 + 200), 0u);

    /* Move the picture partly outside the top-left: the first visible pixel
     * is source (16,8), not source (0,0). */
    rl_ps1_gp0(m, 0x020000FFu); /* red */
    rl_ps1_gp0(m, (8u << 16) | 16u);
    rl_ps1_gp0(m, (1u << 16) | 16u);
    rl_ps1_gp1(m, 0x06000000u | (0x260u - 8u * 16u) | ((0x260u - 8u * 16u + 8u * 288u) << 12));
    rl_ps1_gp1(m, 0x07000000u | 8u | ((8u + 200u) << 10));
    CHECK(rl_ps1_display(m, rgb, &w, &h));
    CHECK_EQ(PX(0, 0), 0xFFu);
    CHECK_EQ(rgb[1], 0u); /* red, not white */
    CHECK_EQ(PX(271, 191), 0xFFu);
    CHECK_EQ(PX(272, 191), 0u);
    CHECK_EQ(PX(271, 192), 0u);
    rl_ps1_gp1(m, 0x06000000u); /* explicit empty range, not the unwritten default */
    CHECK(rl_ps1_display(m, rgb, &w, &h));
    CHECK_EQ(PX(0, 0), 0u);
#undef PX
    rl_ps1_destroy(m);
}

/* 16-word GPU command FIFO: psx-spx "GPU I/O Ports" (64-byte (16-word) command FIFO), "GPUSTAT" bit 25 with GP1(04h)=1
 * (GP0 write FIFO not full), "GP0(E3h..E5h) do not take up space in the FIFO". */
TEST(gp0_fifo_fills_at_16_words_while_the_gpu_is_busy)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    rl_ps1_gp1(m, 0x04000001u);
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_gp0(m, 0x02000000u); /* a big fill keeps the GPU busy: it executes at once, leaving the FIFO empty */
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, (511u << 16) | 1008u);
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    for (int i = 0; i < 3; i++) { /* 3 triangles of 4 words = 12 queued words */
        rl_ps1_gp0(m, 0x20000000u);
        rl_ps1_gp0(m, 0x00100010u);
        rl_ps1_gp0(m, 0x00200020u);
        rl_ps1_gp0(m, 0x00300010u);
    }
    for (uint32_t i = 0; i < 3; i++)
        rl_ps1_gp0(m, 0xE2000000u | i); /* 15 words */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_gp0(m, 0xE3000000u); /* takes no FIFO space */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_gp0(m, 0xE2001234u); /* 16 words queued */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 0u);
    rl_ps1_gp0(m, 0xE2012345u); /* the 17th word is an observable command */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 0u);
    rl_ps1_set_now(m, 100000000ull); /* the GPU finished everything */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_gp1(m, 0x10000002u);
    CHECK_EQ(rl_ps1_gpuread(m), 0x012345u);
    rl_ps1_destroy(m);
}

TEST(gp0_fifo_does_not_wrap_a_maximum_length_polyline)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x04000001u);
    rl_ps1_gp0(m, 0x02000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, (511u << 16) | 1008u);
    rl_ps1_gp0(m, 0x4800FF00u);
    for (uint32_t i = 1; i < 255; i++)
        rl_ps1_gp0(m, 0x00100010u | (i & 1u));
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 0u);
    rl_ps1_gp0(m, 0x50005000u); /* end marker: the assembled packet is 256 words */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 0u);
    rl_ps1_set_now(m, 100000000ull);
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_destroy(m);
}

TEST(gp0_fifo_counts_words_in_a_partial_command_and_can_reset)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp1(m, 0x04000001u);
    rl_ps1_gp0(m, 0x02000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, (511u << 16) | 1008u);
    for (uint32_t i = 0; i < 3; i++) {
        rl_ps1_gp0(m, 0x20000000u);
        rl_ps1_gp0(m, 0x00100010u);
        rl_ps1_gp0(m, 0x00200020u);
        rl_ps1_gp0(m, 0x00300010u);
    }
    rl_ps1_gp0(m, 0xE2012345u); /* 13 words */
    rl_ps1_gp0(m, 0x20000000u);
    rl_ps1_gp0(m, 0x00100010u); /* 15 words, still space for one */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_gp0(m, 0x00200020u); /* 16 words, though the packet is not complete */
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 0u);
    rl_ps1_gp1(m, 0x01000000u);
    CHECK_EQ(rl_ps1_gpustat(m) >> 25 & 1u, 1u);
    rl_ps1_destroy(m);
}
