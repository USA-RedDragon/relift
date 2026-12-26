/**
 * @file irq_test.c
 * @brief MFP interrupt delivery through the acknowledge cycle at IPL 6 with
 * the vector from VR, GPIP wiring (ACIA IRQ on bit 4, FDC INTRQ on bit 5,
 * monochrome detect on bit 7, printer busy on bit 0) and the MFP timer
 * clock of 2.4576 MHz.
 */
#include "fixture.h"

#define FRAME1 133604ull

static rl_st m;
static unsigned irq_level;

static void on_irq(void *user, unsigned level, uint64_t ns)
{
    (void)user;
    (void)ns;
    irq_level = level;
}

static void setup(void)
{
    irq_level = 0;
    CHECK_EQ(boot(&m, RL_ST_MODEL_ST, false, false, 512), true);
    rl_st_hooks h = {.irq = on_irq};
    rl_st_set_hooks(&m, &h);
}

static void quiet_glue(void)
{
    rl_st_run(&m, rl_st_ns(&m, 100));
    rl_st_iack(&m, 4, rl_st_ns(&m, 100));
    rl_st_iack(&m, 2, rl_st_ns(&m, 100));
}

TEST(mfp_interrupt_through_iack_with_vector)
{
    setup();
    quiet_glue();
    uint64_t t = rl_st_ns(&m, 200);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, t);
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, t);
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x02, t);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x02, t);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    rl_st_gpip_input(&m, rl_st_ns(&m, 300), 1, false);
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(irq_level, 6u);
    uint32_t v = rl_st_iack(&m, 6, rl_st_ns(&m, 310));
    CHECK_EQ(v, 0x41u);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    CHECK_EQ(irq_level, 0u);
    rl_st_free(&m);
}

TEST(mfp_level_beats_vbl_and_hbl_and_iack_clears_only_its_level)
{
    setup();
    uint64_t t = rl_st_ns(&m, FRAME1 + 600);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, t);
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, t);
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x02, t);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x02, t);
    CHECK_EQ(rl_st_ipl(&m), 4u);
    rl_st_gpip_input(&m, rl_st_ns(&m, FRAME1 + 700), 1, false);
    CHECK_EQ(rl_st_ipl(&m), 6u);
    CHECK_EQ(rl_st_iack(&m, 6, rl_st_ns(&m, FRAME1 + 710)), 0x41u);
    CHECK_EQ(rl_st_ipl(&m), 4u);
    CHECK_EQ(rl_st_iack(&m, 4, rl_st_ns(&m, FRAME1 + 720)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 2u);
    CHECK_EQ(rl_st_iack(&m, 2, rl_st_ns(&m, FRAME1 + 730)), (uint32_t)RL_ST_AUTOVECTOR);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    rl_st_free(&m);
}

TEST(masked_mfp_source_raises_nothing)
{
    setup();
    quiet_glue();
    uint64_t t = rl_st_ns(&m, 200);
    wr8(&m, MFP_REG(RL_MFP_AER), 0x00, t);
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x02, t);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x00, t);
    rl_st_gpip_input(&m, rl_st_ns(&m, 300), 1, false);
    CHECK_EQ(rl_st_ipl(&m), 0u);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x02, rl_st_ns(&m, 400));
    CHECK_EQ(rl_st_ipl(&m), 6u);
    rl_st_free(&m);
}

TEST(gpip_wiring_idle_levels_and_printer_busy)
{
    setup();
    uint8_t g = rd8(&m, MFP_REG(RL_MFP_GPIP), 100);
    CHECK_EQ(g & 0x10u, 0x10u);
    CHECK_EQ(g & 0x20u, 0x20u);
    CHECK_EQ(g & 0x80u, 0x80u);
    rl_st_gpip_input(&m, 200, RL_ST_GPIP_PRINTER_BUSY, false);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 300) & 1u, 0u);
    rl_st_gpip_input(&m, 400, RL_ST_GPIP_PRINTER_BUSY, true);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 500) & 1u, 1u);
    rl_st_gpip_input(&m, 600, RL_ST_GPIP_ACIA, false);
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), 700) & 0x10u, 0x10u);
    rl_st_free(&m);
}

TEST(acia_irq_drives_gpip4_low)
{
    setup();
    quiet_glue();
    wr8(&m, ACIA_KBD_CTL, 0x03, rl_st_ns(&m, 150));
    wr8(&m, ACIA_KBD_CTL, 0x96, rl_st_ns(&m, 160));
    wr8(&m, ACIA_MIDI_CTL, 0x03, rl_st_ns(&m, 170));
    wr8(&m, ACIA_MIDI_CTL, 0x95, rl_st_ns(&m, 180));
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), rl_st_ns(&m, 190)) & 0x10u, 0x10u);
    rl_st_midi_in(&m, rl_st_ns(&m, 200), 0x90);
    uint64_t t = rl_st_ns(&m, 200);
    for (unsigned i = 0; i < 100 && (rd8(&m, MFP_REG(RL_MFP_GPIP), t) & 0x10u); i++)
        t += 200000;
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), t) & 0x10u, 0u);
    CHECK_EQ(rd8(&m, ACIA_MIDI_CTL, t) & 0x81u, 0x81u);
    CHECK_EQ(rd8(&m, ACIA_MIDI_DATA, t), 0x90);
    t += 1000;
    CHECK_EQ(rd8(&m, MFP_REG(RL_MFP_GPIP), t) & 0x10u, 0x10u);
    rl_st_free(&m);
}

TEST(timer_c_period_follows_the_2_4576_mhz_clock)
{
    setup();
    quiet_glue();
    uint64_t t = rl_st_ns(&m, 200);
    wr8(&m, MFP_REG(RL_MFP_VR), 0x40, t);
    wr8(&m, MFP_REG(RL_MFP_TCDR), 192, t);
    wr8(&m, MFP_REG(RL_MFP_TCDCR), 0x50, t);
    wr8(&m, MFP_REG(RL_MFP_IERB), 0x20, t);
    wr8(&m, MFP_REG(RL_MFP_IMRB), 0x20, t);
    uint64_t period = 192ull * 64ull * 1000000000ull / RL_ST_MFP_HZ;
    CHECK_EQ(period, 5000000ull);
    uint64_t first = 0;
    for (uint64_t x = t; x < t + 20 * MS; x = run_to_next(&m, x)) {
        rl_st_run(&m, x);
        if (rl_st_ipl(&m) == 6) {
            first = x;
            break;
        }
        if (x == t)
            x++;
    }
    CHECK(first >= t + period - 100);
    CHECK(first <= t + period + 100);
    CHECK_EQ(rl_st_iack(&m, 6, first), 0x45u);
    rl_st_free(&m);
}
