/** @file test_dsp.c
 * @brief DSP host port transfers without executing any firmware.
 */
#include "ndst.h"
#include "nds_int.h"

#define P 0x04004300u

static ndst *ports(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

TEST(dsi_dsp_mirrors_commands_and_gates_registers)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 1);
    w9(t, P + 0x10, 2, 0x1801);
    w9(t, P + 0x14, 2, 0x8050);
    CHECK_EQ(r9(t, P + 0x50, 2), 0x1801);
    CHECK_EQ(r9(t, P + 0x54, 2), 0x8050);
    for (unsigned i = 0; i < 3; i++) {
        w9(t, P + 0x20 + 8 * i, 2, 0x120 + i);
        CHECK_EQ(r9(t, P + 0x60 + 8 * i, 2), 0x120 + i);
        CHECK_EQ(r9(t, P + 0x24 + 8 * i, 2), 0);
    }
    w9(t, 0x04004004, 4, 0x10004);
    CHECK_EQ(r9(t, P + 0x10, 2), 0);
    w9(t, 0x04004004, 4, 6);
    w9(t, 0x04004004, 4, 0x10006);
    CHECK_EQ(r9(t, P + 0x10, 2), 0);
}

TEST(dsi_dsp_apbp_reply_and_masked_semaphore)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0x1E01);
    w9(t, P + 0x14, 2, 2);
    w9(t, P + 4, 2, 0x80CC);
    w9(t, P, 2, 2);
    ndst_both(t, 1024);
    CHECK_EQ(r9(t, P + 0x1C, 2), 2);
    CHECK_EQ(r9(t, P + 12, 2) & 512, 0);
    w9(t, P + 0x14, 2, 0);
    CHECK(r9(t, P + 12, 2) & 512);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    w9(t, P + 0x18, 2, 2);
    CHECK_EQ(r9(t, P + 0x1C, 2), 0);
    w9(t, 0x04000214, 4, 1u << 24);
    for (unsigned i = 0; i < 3; i++) {
        w9(t, P + 4, 2, 0x80C0 + 4 * i);
        w9(t, P, 2, 0x1200 + i);
    }
    ndst_both(t, 2048);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(r9(t, P + 0x24 + i * 8, 2), 0x1200 + i);
    rl_nds_dsi_set_mbk(t->m, 2, RL_NDS_ARM9, 0x83);
    w9(t, P + 8, 2, 0x5001);
    w9(t, P + 4, 2, 3);
    w9(t, P, 2, 0xBCDE);
    ndst_both(t, 3072);
    (void)r9(t, P + 12, 2);
    CHECK_EQ(t->m->nwram[0x40006], 0xDE);
    CHECK_EQ(t->m->nwram[0x40007], 0xBC);
}

TEST(dsi_dsp_host_data_fifo_uses_mapped_words_and_signals_arm9)
{
    ndst *t = ports();
    rl_nds_dsi_set_mbk(t->m, 4, RL_NDS_ARM9, 0x82);
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 3);
    w9(t, P + 4, 2, 7);
    for (unsigned n = 0; n < 16; n++)
        w9(t, P, 2, 0xAB00 + n);
    ndst_both(t, 1024);
    (void)r9(t, P + 12, 2);
    CHECK_EQ(t->m->nwram[0x8000F], 0xAB);
    CHECK_EQ(t->m->nwram[0x8002C], 15);
    w9(t, P + 4, 2, 7);
    w9(t, P + 8, 2, 0x3B);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, P + 12, 2) & 0x60, 0x60);
    CHECK(r9(t, 0x04000214, 4) & (1u << 24));
    for (unsigned n = 0; n < 16; n++)
        CHECK_EQ(r9(t, P, 2), 0xAB00 + n);
    CHECK_EQ(r9(t, P + 12, 2) & 0x60, 0);
}

TEST(dsi_dsp_extended_hpi_reads_and_writes_both_timer_register_banks)
{
    ndst *t = ports();
    w9(t, 0x04004004, 4, 0x10006);
    w9(t, P + 8, 2, 0x1001);
    w9(t, P + 4, 2, 0x8024);
    w9(t, P, 2, 0x2602);
    w9(t, P + 4, 2, 0x8034);
    w9(t, P, 2, 0x3517);
    ndst_both(t, 1024);
    w9(t, P + 4, 2, 0x8024);
    w9(t, P + 8, 2, 0x1011);
    ndst_both(t, 2048);
    CHECK_EQ(r9(t, P, 2), 0x2602);
    w9(t, P + 4, 2, 0x8034);
    w9(t, P + 8, 2, 0x1011);
    ndst_both(t, 3072);
    CHECK_EQ(r9(t, P, 2), 0x3517);
    CHECK(!rl_nds_stop_reason(t->m));
}
