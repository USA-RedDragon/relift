/**
 * @file mdpsg_test.c
 * @brief The SN76489 on the master clock: one sample per 240 master
 * clocks, writes placed by the Z80 clock they fall in, and the console's
 * 0.625 gain on the four-channel mean (ares md/vdp/psg.cpp).
 */
#include "runner.h"
#include "mdpsg.h"

static sms_psg p;

TEST(md_psg_makes_one_sample_per_240_master_clocks)
{
    md_psg_reset(&p);
    md_psg_catch_up(&p, 240u * 5u + 239u);
    CHECK_EQ(p.s.samples, 5u);
    md_psg_catch_up(&p, 240u * 6u);
    CHECK_EQ(p.s.samples, 6u);
    CHECK_EQ(MD_PSG_SAMPLE_MCLK, 240u);
}

TEST(md_psg_tone_toggles_by_its_pitch_and_mixes_at_the_console_gain)
{
    md_psg_reset(&p);
    md_psg_write(&p, 0, 0x80);
    md_psg_write(&p, 0, 0x01);
    md_psg_write(&p, 0, 0x90);
    CHECK_EQ(p.s.tone[0].pitch, 0x10);
    md_psg_catch_up(&p, 240u * 40u);
    sms_psg_sample out[40];
    CHECK_EQ(sms_psg_drain(&p, out, 40), 40u);
    for (unsigned k = 0; k < 40; k++) {
        bool on = (k / 16u) % 2u == 0;
        CHECK_EQ(out[k].att[0], on ? 0 : 15);
        CHECK_EQ(out[k].att[1], 15);
        double want = on ? 0.25 * MD_PSG_GAIN : 0.0;
        CHECK(md_psg_level(&out[k]) == want);
    }
}

TEST(md_psg_software_envelope_changes_only_on_timed_guest_writes)
{
    md_psg_reset(&p);
    const unsigned period = MD_PSG_SAMPLE_MCLK;
    md_psg_write(&p, 0, 0x80);
    md_psg_write(&p, 0, 0x01);
    md_psg_write(&p, 0, 0x91);
    md_psg_write(&p, 3 * period, 0x97);
    md_psg_write(&p, 7 * period, 0x9f);
    md_psg_catch_up(&p, 12 * period);
    sms_psg_sample out[12];
    CHECK_EQ(sms_psg_drain(&p, out, 12), 12u);
    for (unsigned sample = 0; sample < 12; sample++) {
        CHECK_EQ(out[sample].att[0], sample < 3 ? 1 : sample < 7 ? 7 : 15);
        CHECK_EQ(out[sample].att[1], 15);
    }
}

TEST(md_psg_write_lands_at_its_z80_clock)
{
    md_psg_reset(&p);
    md_psg_write(&p, 0, 0x80);
    md_psg_write(&p, 0, 0x01);
    md_psg_write(&p, 240u * 3u + 14u, 0x90);
    md_psg_catch_up(&p, 240u * 5u);
    sms_psg_sample out[5];
    CHECK_EQ(sms_psg_drain(&p, out, 5), 5u);
    CHECK_EQ(out[2].att[0], 15);
    CHECK_EQ(out[3].att[0], 0);
    CHECK_EQ(out[4].att[0], 0);
}
