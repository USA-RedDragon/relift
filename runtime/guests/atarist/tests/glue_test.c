/**
 * @file glue_test.c
 * @brief GLUE timing: line and frame lengths in 50, 60 and 71 Hz modes, HBL
 * (IPL 2) and VBL (IPL 4) delivery with autovector acknowledge, interrupt
 * priority against the MFP at IPL 6, display enable into timer B's input and
 * the video address counter, including the STE counter writes.
 */
#include "fixture.h"

static rl_st m;
static unsigned irq_level;
static unsigned irq_changes;

static void on_irq(void *user, unsigned level, uint64_t ns)
{
    (void)user;
    (void)ns;
    irq_level = level;
    irq_changes++;
}

static void setup(rl_st_model model, bool ntsc, bool mono)
{
    irq_level = irq_changes = 0;
    CHECK_EQ(boot(&m, model, ntsc, mono, 1024), true);
    rl_st_hooks h = {.irq = on_irq};
    rl_st_set_hooks(&m, &h);
}

static uint64_t frame_ns(unsigned cycles_per_line, unsigned lines)
{
    return rl_st_ns(&m, (uint64_t)cycles_per_line * lines);
}

TEST(frame_geometry_per_mode)
{
    setup(RL_ST_MODEL_ST, false, false);
    rl_st_run(&m, 1);
    CHECK_EQ(rl_st_line_cycles(&m), 512u);
    CHECK_EQ(rl_st_frame_lines(&m), 313u);
    CHECK_EQ(rl_st_cycle(&m, frame_ns(512, 313)), 512u * 313u);
    uint64_t hz = RL_ST_CPU_HZ_PAL;
    CHECK(hz * 1000 / (512u * 313u) >= 49900 && hz * 1000 / (512u * 313u) <= 50100);
    rl_st_free(&m);

    setup(RL_ST_MODEL_ST, true, false);
    wr8(&m, 0xFF820A, 0, 0);
    unsigned line, cyc;
    rl_st_beam(&m, rl_st_ns(&m, 512u * 313u + 10), &line, &cyc);
    CHECK_EQ(rl_st_line_cycles(&m), 508u);
    CHECK_EQ(rl_st_frame_lines(&m), 263u);
    CHECK(RL_ST_CPU_HZ_NTSC * 1000ull / (508u * 263u) > 59900);
    CHECK(RL_ST_CPU_HZ_NTSC * 1000ull / (508u * 263u) < 60100);
    rl_st_free(&m);

    setup(RL_ST_MODEL_ST, false, true);
    rl_st_run(&m, 1);
    CHECK_EQ(rl_st_line_cycles(&m), 224u);
    CHECK_EQ(rl_st_frame_lines(&m), 501u);
    CHECK(RL_ST_CPU_HZ_PAL * 1000ull / (224u * 501u) > 71000);
    CHECK(RL_ST_CPU_HZ_PAL * 1000ull / (224u * 501u) < 72000);
    rl_st_free(&m);
}

TEST(frame_rate_follows_sync_mode_write_at_frame_start)
{
    setup(RL_ST_MODEL_ST, false, false);
    wr8(&m, 0xFF820A, 0, 0);
    unsigned line, cyc;
    uint64_t t = rl_st_ns(&m, 512u * 313u + 100u);
    rl_st_beam(&m, t, &line, &cyc);
    CHECK_EQ(cyc, 100u);
    CHECK_EQ(rl_st_line_cycles(&m), 508u);
    CHECK_EQ(rl_st_frame_lines(&m), 263u);
    CHECK_EQ(line, 0u);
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

TEST(vbl_fires_once_per_frame_at_ipl4)
{
    setup(RL_ST_MODEL_ST, false, false);
    rl_st_run(&m, rl_st_ns(&m, 63));
    CHECK_EQ(irq_level, 0u);
    rl_st_run(&m, rl_st_ns(&m, 70));
    CHECK_EQ(irq_level, 4u);
    CHECK_EQ(rl_st_ipl(&m), 4u);
    CHECK_EQ(rl_st_iack(&m, 4, rl_st_ns(&m, 80)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK(irq_level != 4u);
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, 512ull * 313ull * 5ull - 100), &vbl, &hbl);
    CHECK_EQ(vbl, 4u);
    rl_st_free(&m);
}

TEST(hbl_fires_every_line_at_ipl2)
{
    setup(RL_ST_MODEL_ST, false, false);
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, 512u * 20u + 10u), &vbl, &hbl);
    CHECK_EQ(hbl, 20u);
    CHECK_EQ(vbl, 1u);
    rl_st_free(&m);
}

TEST(hbl_count_per_frame_by_mode)
{
    setup(RL_ST_MODEL_ST, false, false);
    unsigned vbl, hbl;
    count_irqs(rl_st_ns(&m, 512ull * 313ull * 2ull - 100), &vbl, &hbl);
    CHECK_EQ(hbl, 313u + 312u);
    rl_st_free(&m);
    setup(RL_ST_MODEL_ST, false, true);
    count_irqs(rl_st_ns(&m, 224ull * 501ull * 2ull - 50), &vbl, &hbl);
    CHECK_EQ(hbl, 501u + 500u);
    CHECK_EQ(vbl, 2u);
    rl_st_free(&m);
}

TEST(vbl_outranks_hbl_and_mfp_outranks_both)
{
    setup(RL_ST_MODEL_ST, false, false);
    rl_st_run(&m, rl_st_ns(&m, 518));
    CHECK_EQ(rl_st_ipl(&m), 4u);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, rl_st_ns(&m, 520));
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, rl_st_ns(&m, 520));
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x02, rl_st_ns(&m, 520));
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x02, rl_st_ns(&m, 520));
    rl_st_gpip_input(&m, rl_st_ns(&m, 530), 1, false);
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(rl_st_iack(&m, 6, rl_st_ns(&m, 540)), 0x41u);
    CHECK_EQ(rl_st_ipl(&m), 4u);
    CHECK_EQ(rl_st_iack(&m, 4, rl_st_ns(&m, 550)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 2u);
    CHECK_EQ(rl_st_iack(&m, 2, rl_st_ns(&m, 560)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    rl_st_free(&m);
}

#define F (512ull * 313ull)

TEST(display_enable_and_video_counter_advance)
{
    setup(RL_ST_MODEL_ST, false, false);
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF8203, 0x00, 0);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, 100)), 0u);
    uint64_t line_t = F + 63u * 512u;
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, F + 100)));
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, F + 100)), 0x010000u);
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, line_t + 10)));
    CHECK(rl_st_display_enable(&m, rl_st_ns(&m, line_t + 100)));
    uint32_t c1 = rl_st_video_counter(&m, rl_st_ns(&m, line_t + 56 + 160));
    CHECK_EQ(c1, 0x010000u + 80u);
    CHECK(!rl_st_display_enable(&m, rl_st_ns(&m, line_t + 400)));
    uint32_t c2 = rl_st_video_counter(&m, rl_st_ns(&m, line_t + 512 + 20));
    CHECK_EQ(c2, 0x010000u + 160u);
    CHECK(rl_st_display_enable(&m, rl_st_ns(&m, line_t + 512 + 100)));
    uint32_t last = rl_st_video_counter(&m, rl_st_ns(&m, line_t + 512 * 199 + 500));
    CHECK_EQ(last, 0x010000u + 160u * 200u);
    uint64_t e = rl_st_ns(&m, 2 * F - 10);
    CHECK_EQ(rl_st_video_counter(&m, e), 0x010000u + 160u * 200u);
    CHECK_EQ(rd8(&m, 0xFF8209, e), (uint8_t)((0x010000u + 160u * 200u) & 0xFFu));
    CHECK_EQ(rd8(&m, 0xFF8207, e), (uint8_t)(((0x010000u + 160u * 200u) >> 8) & 0xFFu));
    rl_st_free(&m);
}

TEST(video_counter_reloads_from_base_each_frame)
{
    setup(RL_ST_MODEL_ST, false, false);
    wr8(&m, 0xFF8201, 0x02, 0);
    wr8(&m, 0xFF8201, 0x03, rl_st_ns(&m, F - 100));
    uint32_t a = rl_st_video_counter(&m, rl_st_ns(&m, F + 100));
    CHECK_EQ(a, 0x030000u);
    rl_st_free(&m);
}

TEST(ste_line_offset_and_counter_writes)
{
    setup(RL_ST_MODEL_STE, false, false);
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF820F, 4, 0);
    uint64_t line_t = F + 63u * 512u;
    uint32_t c = rl_st_video_counter(&m, rl_st_ns(&m, line_t + 512 + 20));
    CHECK_EQ(c, 0x010000u + 160u + 8u);
    uint64_t w = rl_st_ns(&m, line_t + 512 + 30);
    wr8(&m, 0xFF8209, 0x40, w);
    CHECK_EQ(rd8(&m, 0xFF8209, w), 0x40);
    CHECK_EQ(rl_st_video_counter(&m, rl_st_ns(&m, line_t + 512 + 30)) & 0xFFu, 0x40u);
    rl_st_free(&m);
}

TEST(timer_b_counts_display_enable_edges)
{
    setup(RL_ST_MODEL_ST, false, false);
    wr8(&m, MFP_REG(RL_MFP_TBCR), 0x08, 0);
    wr8(&m, MFP_REG(RL_MFP_TBDR), 3, 0);
    wr8(&m, MFP_REG(RL_MFP_IERA), 0x01, 0);
    wr8(&m, MFP_REG(RL_MFP_IMRA), 0x01, 0);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, 0);
    uint64_t line_t = 63u * 512u;
    rl_st_run(&m, rl_st_ns(&m, line_t + 512 * 2 + 300));
    CHECK(rl_st_ipl(&m) != 6u);
    rl_st_run(&m, rl_st_ns(&m, line_t + 512 * 2 + 400));
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(rl_st_iack(&m, 6, rl_st_ns(&m, line_t + 512 * 2 + 400)), 0x48u);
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
