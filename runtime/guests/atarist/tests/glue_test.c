/**
 * @file glue_test.c
 * @brief GLUE timing at Hatari 2.6.1's measured numbers: line and frame
 * lengths in 50, 60 and 71 Hz modes (line length latched at line start, frame
 * length at frame start, sync reset to 60 Hz so frame 0 is 263 lines), no VBL
 * in frame 0, HBL (IPL 2) at the end of every line and VBL (IPL 4) at line 0
 * clock 64 with autovector acknowledge, interrupt priority against the MFP at
 * IPL 6, display enable into timer B's input and the video address counter,
 * including the STE counter writes. The replay test checks the same numbers
 * against recorded traces.
 */
#include "fixture.h"

#define FRAME0 (508ull + 262ull * 512ull)
#define F50 (512ull * 313ull)

static rl_st m;
static unsigned irq_level;

static void on_irq(void *user, unsigned level, uint64_t ns)
{
    (void)user;
    (void)ns;
    irq_level = level;
}

static void setup(rl_st_model model, bool ntsc, bool mono)
{
    irq_level = 0;
    CHECK_EQ(boot(&m, model, ntsc, mono, 1024), true);
    rl_st_hooks h = {.irq = on_irq};
    rl_st_set_hooks(&m, &h);
}

static void sync50(void)
{
    wr8(&m, 0xFF820A, 2, rl_st_ns(&m, 8));
}

TEST(frame_geometry_per_mode)
{
    setup(RL_ST_MODEL_ST, false, false);
    rl_st_run(&m, rl_st_ns(&m, 1));
    CHECK_EQ(rl_st_line_cycles(&m), 508u);
    CHECK_EQ(rl_st_frame_lines(&m), 263u);
    sync50();
    rl_st_run(&m, rl_st_ns(&m, 600));
    CHECK_EQ(rl_st_line_cycles(&m), 512u);
    CHECK_EQ(rl_st_frame_lines(&m), 263u);
    rl_st_run(&m, rl_st_ns(&m, FRAME0 + 10));
    CHECK_EQ(rl_st_frame_lines(&m), 313u);
    CHECK(RL_ST_CPU_HZ_PAL * 1000ull / (512u * 313u) >= 49900 && RL_ST_CPU_HZ_PAL * 1000ull / (512u * 313u) <= 50100);
    rl_st_free(&m);

    setup(RL_ST_MODEL_ST, true, false);
    rl_st_run(&m, rl_st_ns(&m, 1));
    CHECK_EQ(rl_st_line_cycles(&m), 508u);
    CHECK_EQ(rl_st_frame_lines(&m), 263u);
    CHECK(RL_ST_CPU_HZ_NTSC * 1000ull / (508u * 263u) > 59900);
    CHECK(RL_ST_CPU_HZ_NTSC * 1000ull / (508u * 263u) < 60100);
    rl_st_free(&m);

    setup(RL_ST_MODEL_ST, false, true);
    rl_st_run(&m, rl_st_ns(&m, 1));
    CHECK_EQ(rl_st_line_cycles(&m), 224u);
    CHECK_EQ(rl_st_frame_lines(&m), 501u);
    CHECK(RL_ST_CPU_HZ_PAL * 1000ull / (224u * 501u) > 71000);
    CHECK(RL_ST_CPU_HZ_PAL * 1000ull / (224u * 501u) < 72000);
    rl_st_free(&m);
}

TEST(sync_write_applies_at_the_next_line_and_frame)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    unsigned line, cyc;
    rl_st_beam(&m, rl_st_ns(&m, 600), &line, &cyc);
    CHECK_EQ(line, 1u);
    CHECK_EQ(cyc, 92u);
    CHECK_EQ(rl_st_line_cycles(&m), 512u);
    rl_st_beam(&m, rl_st_ns(&m, FRAME0 + 100u), &line, &cyc);
    CHECK_EQ(line, 0u);
    CHECK_EQ(cyc, 100u);
    CHECK_EQ(rl_st_frame_lines(&m), 313u);
    rl_st_free(&m);
}

static void count_irqs(uint64_t end, unsigned *vbl, unsigned *hbl)
{
    uint64_t t = 1;
    *vbl = *hbl = 0;
    while (t < end) {
        rl_st_run(&m, t);
        if (rl_st_ipl(&m) == 4) {
            (*vbl)++;
            rl_st_iack(&m, 4, t);
        }
        if (rl_st_ipl(&m) == 2) {
            (*hbl)++;
            rl_st_iack(&m, 2, t);
        }
        uint64_t n = rl_st_next_event(&m, t);
        if (n == UINT64_MAX)
            break;
        t = n > t ? n : t + 1;
    }
}

TEST(no_vbl_in_frame_zero_then_one_per_frame_at_line_zero_clock_64)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    rl_st_run(&m, rl_st_ns(&m, FRAME0 + 63));
    CHECK(rl_st_ipl(&m) != 4u);
    rl_st_run(&m, rl_st_ns(&m, FRAME0 + 70));
    CHECK_EQ(rl_st_ipl(&m), 4u);
    CHECK_EQ(irq_level, 4u);
    CHECK_EQ(rl_st_iack(&m, 4, rl_st_ns(&m, FRAME0 + 80)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK(irq_level != 4u);
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, FRAME0 + F50 * 4ull + 100), &vbl, &hbl);
    CHECK_EQ(vbl, 4u);
    rl_st_free(&m);
}

TEST(hbl_fires_at_the_end_of_every_line_at_ipl2)
{
    setup(RL_ST_MODEL_ST, false, false);
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, 508u + 512u * 19u + 10u), &vbl, &hbl);
    CHECK_EQ(hbl, 20u);
    CHECK_EQ(vbl, 0u);
    rl_st_free(&m);
}

TEST(hbl_count_per_frame_by_mode)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, FRAME0 + F50 - 20), &vbl, &hbl);
    CHECK_EQ(hbl, 263u + 312u);
    rl_st_free(&m);
    setup(RL_ST_MODEL_ST, false, true);
    count_irqs(rl_st_ns(&m, 224ull * 501ull * 2ull - 50), &vbl, &hbl);
    CHECK_EQ(hbl, 501u + 500u);
    CHECK_EQ(vbl, 1u);
    rl_st_free(&m);
}

TEST(vbl_outranks_hbl_and_mfp_outranks_both)
{
    setup(RL_ST_MODEL_ST, false, false);
    uint64_t b = FRAME0;
    rl_st_run(&m, rl_st_ns(&m, b + 70));
    CHECK_EQ(rl_st_ipl(&m), 4u);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, rl_st_ns(&m, b + 72));
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, rl_st_ns(&m, b + 72));
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x02, rl_st_ns(&m, b + 72));
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x02, rl_st_ns(&m, b + 72));
    rl_st_gpip_input(&m, rl_st_ns(&m, b + 80), 1, false);
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(rl_st_iack(&m, 6, rl_st_ns(&m, b + 90)), 0x41u);
    CHECK_EQ(rl_st_ipl(&m), 4u);
    CHECK_EQ(rl_st_iack(&m, 4, rl_st_ns(&m, b + 100)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 2u);
    CHECK_EQ(rl_st_iack(&m, 2, rl_st_ns(&m, b + 110)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    rl_st_free(&m);
}

TEST(display_enable_and_video_counter_advance)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF8203, 0x00, 0);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, 100)), 0x010000u);
    uint64_t l63 = 508ull + 61ull * 512ull;
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, l63 + 10)));
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, l63 + 10)), 0x010000u);
    l63 += 512;
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, l63 + 10)));
    CHECK(rl_st_display_enable(&m, rl_st_ns(&m, l63 + 100)));
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, l63 + 380)));
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, l63 + 60)), 0x010000u);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, l63 + 64)), 0x010002u);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, l63 + 60 + 4 * 80)), 0x010000u + 160u);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, l63 + 500)), 0x010000u + 160u);
    rl_st_free(&m);
}

TEST(video_counter_reloads_from_base_at_line_310_clock_56)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    wr8(&m, 0xFF8201, 0x02, 0);
    uint64_t f1 = FRAME0;
    uint64_t reload = f1 + 310ull * 512ull + 56u;
    rl_st_run(&m, rl_st_ns(&m, reload - 1));
    wr8(&m, 0xFF8201, 0x03, rl_st_ns(&m, reload - 1));
    CHECK(rl_st_video_counter(&m, rl_st_ns(&m, reload - 1)) != 0x030000u);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, reload + 8)), 0x030000u);
    rl_st_free(&m);
}

TEST(ste_line_offset_and_counter_writes)
{
    setup(RL_ST_MODEL_STE, false, false);
    sync50();
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF820F, 4, 0);
    uint64_t l63 = 508ull + 62ull * 512ull;
    uint32_t c = rl_st_video_counter(&m, rl_st_ns(&m, l63 + 512 + 20));
    CHECK_EQ(c, 0x010000u + 160u + 8u);
    uint64_t w = rl_st_ns(&m, l63 + 512 + 100);
    wr8(&m, 0xFF8209, 0x40, w);
    CHECK_EQ(rd8(&m, 0xFF8209, w), 0x40);
    rl_st_free(&m);
}

TEST(timer_b_counts_display_enable_edges)
{
    setup(RL_ST_MODEL_ST, false, false);
    sync50();
    wr8(&m, MFP_REG(RL_MFP_TBCR), 0x08, 0);
    wr8(&m, MFP_REG(RL_MFP_TBDR), 3, 0);
    wr8(&m, MFP_REG(RL_MFP_IERA), 0x01, 0);
    wr8(&m, MFP_REG(RL_MFP_IMRA), 0x01, 0);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, 0);
    uint64_t l63 = 508ull + 62ull * 512ull;
    rl_st_run(&m, rl_st_ns(&m, l63 + 512 * 2 + 390));
    CHECK(rl_st_ipl(&m) != 6u);
    rl_st_run(&m, rl_st_ns(&m, l63 + 512 * 2 + 410));
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(rl_st_iack(&m, 6, rl_st_ns(&m, l63 + 512 * 2 + 410)), 0x48u);
    rl_st_free(&m);
}

TEST(mono_detect_on_gpip7)
{
    setup(RL_ST_MODEL_ST, false, true);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 100) & 0x80u, 0u);
    rl_st_free(&m);
    setup(RL_ST_MODEL_ST, false, false);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 100) & 0x80u, 0x80u);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 100) & 0x30u, 0x30u);
    rl_st_free(&m);
}
