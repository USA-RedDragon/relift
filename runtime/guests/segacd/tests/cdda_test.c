/**
 * @file cdda_test.c
 * @brief The CD-DA DAC: the $FF8034 fader fields, the one-step-per-frame
 * ramp toward the written coefficient, the halved unity output, the queue
 * and its drain (ares md/mcd/cdd-dac.cpp, io-internal.cpp).
 */
#include "runner.h"
#include "cdda.h"

static segacd_cdda d;

TEST(cdda_unity_fader_halves_the_sample)
{
    segacd_cdda_reset(&d);
    CHECK_EQ(d.attenuator, 0x4000);
    segacd_cdda_frame(&d, 1000, -1000);
    segacd_cdda_frame(&d, 32767, -32768);
    int16_t out[4];
    CHECK_EQ(segacd_cdda_drain(&d, out, 2), 2u);
    CHECK_EQ(out[0], 500);
    CHECK_EQ(out[1], -500);
    CHECK_EQ(out[2], 16383);
    CHECK_EQ(out[3], -16384);
    CHECK_EQ(segacd_cdda_drain(&d, out, 2), 0u);
}

TEST(cdda_fader_fields_and_ramp)
{
    segacd_cdda_reset(&d);
    segacd_cdda_write_fader(&d, 0x2002);
    CHECK_EQ(d.rate, 1);
    CHECK_EQ(d.deemphasis, 0);
    CHECK_EQ(d.attenuator, 0x2000);
    CHECK_EQ(d.attenuated, 0x4000);
    segacd_cdda_frame(&d, 0x4000, 0);
    CHECK_EQ(d.attenuated, 0x3FFF);
    for (int i = 0; i < 0x2000 - 1; i++)
        segacd_cdda_frame(&d, 0, 0);
    CHECK_EQ(d.attenuated, 0x2000);
    segacd_cdda_frame(&d, 0x4000, 0x4000);
    CHECK_EQ(d.attenuated, 0x2000);
    int16_t out[2];
    CHECK_EQ(segacd_cdda_drain(&d, out, 1), 1u);
    CHECK_EQ(out[0], 0x2000);
    d.head = 0;
    d.count = 0;
    segacd_cdda_frame(&d, 0x4000, 0x4000);
    segacd_cdda_drain(&d, out, 1);
    CHECK_EQ(out[0], 0x1000);
    segacd_cdda_write_fader(&d, 0x0000);
    CHECK_EQ(d.attenuator, 0);
    segacd_cdda_write_fader(&d, 0x403F);
    CHECK_EQ(d.attenuator, 0x4000);
    CHECK_EQ(d.deemphasis, 3);
}

TEST(cdda_def_selects_the_nominal_cd_deemphasis_response)
{
    const int16_t first[] = {15000, 6441, 7000, 6310};
    for (unsigned def = 0; def < 4; def++) {
        segacd_cdda_reset(&d);
        segacd_cdda_write_fader(&d, (uint16_t)(0x4000u | def << 2));
        segacd_cdda_frame(&d, 30000, 0);
        int16_t out[2];
        CHECK_EQ(segacd_cdda_drain(&d, out, 1), 1u);
        CHECK(out[0] >= first[def] - 2 && out[0] <= first[def] + 2);
        CHECK_EQ(out[1], 0);
        for (unsigned n = 0; n < 80; n++) {
            segacd_cdda_frame(&d, 30000, 0);
            CHECK_EQ(segacd_cdda_drain(&d, out, 1), 1u);
        }
        CHECK(out[0] >= 14998 && out[0] <= 15002);
        CHECK_EQ(out[1], 0);
    }
}

TEST(cdda_above_unity_saturates)
{
    segacd_cdda_reset(&d);
    d.attenuator = d.attenuated = 0xFFC0;
    segacd_cdda_frame(&d, 32767, -32768);
    int16_t out[2];
    segacd_cdda_drain(&d, out, 1);
    CHECK_EQ(out[0], 32767);
    CHECK_EQ(out[1], -32768);
}

TEST(cdda_queue_drops_when_full_and_drains_in_order)
{
    segacd_cdda_reset(&d);
    for (uint32_t i = 0; i < SEGACD_CDDA_QUEUE + 5; i++)
        segacd_cdda_frame(&d, (int16_t)(i * 2), 0);
    CHECK_EQ(d.count, SEGACD_CDDA_QUEUE);
    CHECK_EQ(d.dropped, 5u);
    int16_t out[8];
    CHECK_EQ(segacd_cdda_drain(&d, out, 4), 4u);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[2], 1);
    CHECK_EQ(out[6], 3);
    segacd_cdda_frame(&d, 100, 0);
    CHECK_EQ(d.count, SEGACD_CDDA_QUEUE - 3);
}
