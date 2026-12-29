/**
 * @file test_ndma.c
 * @brief The DSi's NDMA controller on both CPUs: the register gate (DS mode, SCFG_EXT bit 16), masks and readback,
 * immediate copies, address update modes and reloads, fill mode, logical blocks against the total length, the
 * infinite repeat, the IRQ bits, VBlank and timer starts, the interval between physical blocks, round robin and
 * the write protection of an enabled channel.
 */
#include "ndst.h"

#include "nds_int.h"

#define NDMA_G 0x04004100u
#define NDMA(i, r) (0x04004104u + 0x1Cu * (i) + 4u * (r))
#define SAD 0
#define DAD 1
#define TCNT 2
#define WCNT 3
#define BCNT 4
#define FDATA 5
#define CNT 6
#define IF 0x04000214u
#define SCFG_EXT 0x04004008u
#define ON 0x80000000u
#define IRQ 0x40000000u
#define INF 0x20000000u
#define IMM 0x10000000u

static ndst *dsi(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

static void run_to(ndst *t, uint64_t tick)
{
    ndst_both(t, tick);
    (void)r9(t, IF, 4);
    (void)r7(t, IF, 4);
}

static void seed(ndst *t, uint32_t base, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        w9(t, base + 4 * i, 4, 0x01010101u * (i + 1));
}

TEST(ndma_display_sync_uses_arm9_scanlines_two_through_193)
{
    ndst *t = dsi();
    const uint32_t dst = 0x02006000u, word = 0x75B4E19Au;
    w9(t, NDMA(0, DAD), 4, dst);
    w9(t, NDMA(0, TCNT), 4, 193);
    w9(t, NDMA(0, WCNT), 4, 1);
    w9(t, NDMA(0, FDATA), 4, word);
    w9(t, NDMA(0, CNT), 4, ON | (8u << 24) | (3u << 13));
    for (unsigned line = 1, completed = 0; line < 196; line++) {
        run_to(t, line * RL_NDS_LINE_TICKS - 2);
        CHECK_EQ(r9(t, dst + 4u * completed, 4), 0);
        CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, line <= 194 ? ON : 0);
        run_to(t, line * RL_NDS_LINE_TICKS + 128);
        if (line >= 2 && line <= 193) {
            CHECK_EQ(r9(t, dst + 4u * completed, 4), word);
            completed++;
        }
        CHECK_EQ(r9(t, dst + 4u * completed, 4), 0);
        CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, line < 194 ? ON : 0);
    }
}

TEST(ndma_registers_are_closed_in_ds_mode_and_without_ext_bit_16)
{
    ndst *t = ndst_new();
    w9(t, NDMA(0, SAD), 4, 0x02000000u);
    CHECK_EQ(r9(t, NDMA(0, SAD), 4), 0);
    t = dsi();
    w9(t, NDMA(0, SAD), 4, 0x02000003u);
    CHECK_EQ(r9(t, NDMA(0, SAD), 4), 0x02000000u);
    w7(t, NDMA(3, FDATA), 4, 0xDEADBEEFu);
    CHECK_EQ(r7(t, NDMA(3, FDATA), 4), 0xDEADBEEFu);
    w9(t, SCFG_EXT, 4, 0x8306F100u);
    CHECK_EQ(r9(t, NDMA(0, SAD), 4), 0);
    w9(t, NDMA(0, DAD), 4, 0x02000100u);
    CHECK_EQ(r9(t, NDMA(0, DAD), 4), 0);
    CHECK_EQ(r7(t, NDMA(3, FDATA), 4), 0xDEADBEEFu);
}

TEST(ndma_registers_read_back_with_their_masks)
{
    ndst *t = dsi();
    w9(t, NDMA_G, 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, NDMA_G, 4), 0x800F0000u);
    w9(t, NDMA(1, TCNT), 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, NDMA(1, TCNT), 4), 0x0FFFFFFFu);
    w9(t, NDMA(1, WCNT), 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, NDMA(1, WCNT), 4), 0x00FFFFFFu);
    w9(t, NDMA(1, BCNT), 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, NDMA(1, BCNT), 4), 0x0003FFFFu);
    w9(t, NDMA(1, CNT), 4, 0x7FFFFFFFu & ~0x80000000u);
    CHECK_EQ(r9(t, NDMA(1, CNT), 4), 0x7F0FFC00u);
}

TEST(ndma_immediate_copy_moves_a_logical_block_and_clears_enable)
{
    ndst *t = dsi();
    seed(t, 0x02100000u, 8);
    w9(t, NDMA(0, SAD), 4, 0x02100000u);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 8);
    w9(t, NDMA(0, CNT), 4, ON | IMM | (3u << 16));
    CHECK(r9(t, NDMA(0, CNT), 4) & ON);
    run_to(t, 4000);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(r9(t, 0x02200000u + 4 * i, 4), 0x01010101u * (i + 1));
    CHECK_EQ(r9(t, 0x02200020u, 4), 0);
}

TEST(ndma_each_channel_signals_its_own_interrupt_on_both_cpus)
{
    ndst *t = dsi();
    uint32_t ie = 0x04000210u;
    w9(t, ie, 4, 0xF0000000u);
    w7(t, ie, 4, 0xF0000000u);
    for (unsigned i = 0; i < 4; i++) {
        uint32_t bit = 1u << (28 + i);
        CHECK_EQ(r9(t, ie, 4) & bit, bit);
        CHECK_EQ(r7(t, ie, 4) & bit, bit);
        w9(t, NDMA(i, DAD), 4, 0x02000400u);
        w7(t, NDMA(i, DAD), 4, 0x03800400u);
        w9(t, NDMA(i, WCNT), 4, 1);
        w7(t, NDMA(i, WCNT), 4, 1);
        w9(t, NDMA(i, CNT), 4, ON | IMM | IRQ | (3u << 13));
        w7(t, NDMA(i, CNT), 4, ON | IMM | IRQ | (3u << 13));
        run_to(t, 4000 * (i + 1));
        CHECK_EQ(r9(t, IF, 4) & 0xF0000000u, bit);
        CHECK_EQ(r7(t, IF, 4) & 0xF0000000u, bit);
        w9(t, IF, 4, bit);
        w7(t, IF, 4, bit);
        CHECK_EQ(r9(t, IF, 4) & bit, 0);
        CHECK_EQ(r7(t, IF, 4) & bit, 0);
    }
}

TEST(ndma_arm7_channel_copies_in_wram7)
{
    ndst *t = dsi();
    w7(t, 0x03800000u, 4, 0x12345678u);
    w7(t, NDMA(2, SAD), 4, 0x03800000u);
    w7(t, NDMA(2, DAD), 4, 0x03800100u);
    w7(t, NDMA(2, WCNT), 4, 1);
    w7(t, NDMA(2, CNT), 4, ON | IMM);
    run_to(t, 4000);
    CHECK_EQ(r7(t, 0x03800100u, 4), 0x12345678u);
}

TEST(ndma_address_update_modes)
{
    ndst *t = dsi();
    seed(t, 0x02100000u, 4);
    w9(t, NDMA(0, SAD), 4, 0x0210000Cu);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 4);
    w9(t, NDMA(0, CNT), 4, ON | IMM | (1u << 13));
    run_to(t, 4000);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(r9(t, 0x02200000u + 4 * i, 4), 0x01010101u * (4 - i));
    w9(t, NDMA(1, SAD), 4, 0x02100000u);
    w9(t, NDMA(1, DAD), 4, 0x0220000Cu);
    w9(t, NDMA(1, WCNT), 4, 4);
    w9(t, NDMA(1, CNT), 4, ON | IMM | (1u << 10));
    run_to(t, 8000);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(r9(t, 0x02200000u + 4 * i, 4), 0x01010101u * (4 - i));
    w9(t, NDMA(2, SAD), 4, 0x02100008u);
    w9(t, NDMA(2, DAD), 4, 0x02300000u);
    w9(t, NDMA(2, WCNT), 4, 3);
    w9(t, NDMA(2, CNT), 4, ON | IMM | (2u << 13));
    run_to(t, 12000);
    CHECK_EQ(r9(t, 0x02300000u, 4), 0x03030303u);
    CHECK_EQ(r9(t, 0x02300004u, 4), 0x03030303u);
    CHECK_EQ(r9(t, 0x02300008u, 4), 0x03030303u);
    w9(t, NDMA(3, SAD), 4, 0x02100000u);
    w9(t, NDMA(3, DAD), 4, 0x02400000u);
    w9(t, NDMA(3, WCNT), 4, 3);
    w9(t, NDMA(3, CNT), 4, ON | IMM | (2u << 10));
    run_to(t, 16000);
    CHECK_EQ(r9(t, 0x02400000u, 4), 0x03030303u);
    CHECK_EQ(r9(t, 0x02400004u, 4), 0);
}

TEST(dsi_old_dma_uses_all_four_fill_registers_without_ndma)
{
    ndst *t = dsi();
    w9(t, SCFG_EXT, 4, 0x8306F100u);
    for (unsigned i = 0; i < 4; i++) {
        uint32_t fill = 0x040000E0u + 4 * i;
        uint32_t dst = 0x02400000u + 16 * i;
        uint32_t dma = 0x040000B0u + 12 * i;
        w9(t, fill, 4, 0x87654320u + i);
        w9(t, dma, 4, fill);
        w9(t, dma + 4, 4, dst);
        w9(t, dma + 8, 4, 0x85000003u);
        run_to(t, 4000 * (i + 1));
        for (unsigned j = 0; j < 3; j++)
            CHECK_EQ(r9(t, dst + 4 * j, 4), 0x87654320u + i);
        CHECK_EQ(r9(t, dst + 12, 4), 0);
    }
}

TEST(ndma_fill_mode_writes_fdata)
{
    ndst *t = dsi();
    w9(t, NDMA(0, FDATA), 4, 0xCAFEF00Du);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 5);
    w9(t, NDMA(0, CNT), 4, ON | IMM | (3u << 13));
    run_to(t, 4000);
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(r9(t, 0x02200000u + 4 * i, 4), 0xCAFEF00Du);
    CHECK_EQ(r9(t, 0x02200014u, 4), 0);
}

TEST(ndma_irq_bit_follows_the_channel_on_completion)
{
    ndst *t = dsi();
    w9(t, NDMA(2, FDATA), 4, 1);
    w9(t, NDMA(2, DAD), 4, 0x02200000u);
    w9(t, NDMA(2, WCNT), 4, 2);
    w9(t, NDMA(2, CNT), 4, ON | IMM | IRQ | (3u << 13));
    run_to(t, 4000);
    CHECK_EQ(r9(t, IF, 4) & 0xF0000000u, 0x40000000u);
    w7(t, NDMA(3, FDATA), 4, 1);
    w7(t, NDMA(3, DAD), 4, 0x03800000u);
    w7(t, NDMA(3, WCNT), 4, 2);
    w7(t, NDMA(3, CNT), 4, ON | IMM | IRQ | (3u << 13));
    run_to(t, 8000);
    CHECK_EQ(r7(t, IF, 4) & 0xF0000000u, 0x80000000u);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 2);
    w9(t, NDMA(0, CNT), 4, ON | IMM | (3u << 13));
    run_to(t, 12000);
    CHECK_EQ(r9(t, IF, 4) & 0x10000000u, 0);
}

TEST(ndma_vblank_channel_runs_a_block_per_start_until_the_total)
{
    ndst *t = dsi();
    seed(t, 0x02100000u, 8);
    w9(t, NDMA(0, SAD), 4, 0x02100000u);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, TCNT), 4, 6);
    w9(t, NDMA(0, WCNT), 4, 4);
    w9(t, NDMA(0, CNT), 4, ON | IRQ | (6u << 24));
    run_to(t, 4000);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0);
    nds_ndma_start(t->m, RL_NDS_ARM9, NDS_NDMA_VBLANK, 4000);
    run_to(t, 8000);
    CHECK_EQ(r9(t, 0x0220000Cu, 4), 0x04040404u);
    CHECK_EQ(r9(t, 0x02200010u, 4), 0);
    CHECK(r9(t, NDMA(0, CNT), 4) & ON);
    CHECK_EQ(r9(t, IF, 4) & 0x10000000u, 0);
    nds_ndma_start(t->m, RL_NDS_ARM9, NDS_NDMA_VBLANK, 8000);
    run_to(t, 12000);
    CHECK_EQ(r9(t, 0x02200010u, 4), 0x05050505u);
    CHECK_EQ(r9(t, 0x02200014u, 4), 0x06060606u);
    CHECK_EQ(r9(t, 0x02200018u, 4), 0);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
    CHECK_EQ(r9(t, IF, 4) & 0x10000000u, 0x10000000u);
}

TEST(ndma_real_vblank_edge_starts_a_channel_on_both_cpus)
{
    ndst *t = dsi();
    w7(t, NDMA(0, FDATA), 4, 0x77u);
    w7(t, NDMA(0, DAD), 4, 0x03800000u);
    w7(t, NDMA(0, WCNT), 4, 1);
    w7(t, NDMA(0, CNT), 4, ON | (6u << 24) | (3u << 13));
    w9(t, NDMA(1, FDATA), 4, 0x99u);
    w9(t, NDMA(1, DAD), 4, 0x02200000u);
    w9(t, NDMA(1, WCNT), 4, 1);
    w9(t, NDMA(1, CNT), 4, ON | (6u << 24) | (3u << 13));
    run_to(t, 4000);
    CHECK_EQ(r7(t, 0x03800000u, 4), 0);
    run_to(t, (uint64_t)NDS_VISIBLE * RL_NDS_LINE_TICKS + 4000);
    CHECK_EQ(r7(t, 0x03800000u, 4), 0x77u);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0x99u);
}

TEST(ndma_infinite_repeat_raises_an_irq_per_logical_block_and_reloads)
{
    ndst *t = dsi();
    w9(t, NDMA(1, SAD), 4, 0x02100000u);
    w9(t, NDMA(1, DAD), 4, 0x02200000u);
    w9(t, NDMA(1, WCNT), 4, 2);
    w9(t, NDMA(1, CNT), 4, ON | IRQ | INF | (6u << 24) | (1u << 12) | (1u << 15));
    w9(t, 0x02100000u, 4, 0xA1u);
    nds_ndma_start(t->m, RL_NDS_ARM9, NDS_NDMA_VBLANK, 4000);
    run_to(t, 8000);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0xA1u);
    CHECK_EQ(r9(t, IF, 4) & 0x20000000u, 0x20000000u);
    w9(t, IF, 4, 0x20000000u);
    w9(t, 0x02100000u, 4, 0xB2u);
    nds_ndma_start(t->m, RL_NDS_ARM9, NDS_NDMA_VBLANK, 8000);
    run_to(t, 12000);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0xB2u);
    CHECK_EQ(r9(t, IF, 4) & 0x20000000u, 0x20000000u);
    CHECK(r9(t, NDMA(1, CNT), 4) & ON);
}

TEST(ndma_timer_overflow_starts_a_channel_and_an_unsourced_mode_never_fires)
{
    ndst *t = dsi();
    w9(t, NDMA(0, FDATA), 4, 0x55u);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 1);
    w9(t, NDMA(0, TCNT), 4, 1);
    w9(t, NDMA(0, CNT), 4, ON | (1u << 24) | (3u << 13));
    w9(t, NDMA(1, FDATA), 4, 0x66u);
    w9(t, NDMA(1, DAD), 4, 0x02200100u);
    w9(t, NDMA(1, WCNT), 4, 1);
    w9(t, NDMA(1, CNT), 4, ON | (0xBu << 24) | (3u << 13));
    run_to(t, 100);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0);
    w9(t, 0x04000104u, 4, 0x0080FFF0u);
    run_to(t, 4000);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0x55u);
    CHECK_EQ(r9(t, 0x02200100u, 4), 0);
    CHECK(r9(t, NDMA(1, CNT), 4) & ON);
}

TEST(ndma_enabled_channel_ignores_writes_except_the_enable_bit)
{
    ndst *t = dsi();
    w9(t, NDMA(0, SAD), 4, 0x02100000u);
    w9(t, NDMA(0, WCNT), 4, 4);
    w9(t, NDMA(0, CNT), 4, ON | (6u << 24));
    w9(t, NDMA(0, SAD), 4, 0x02300000u);
    w9(t, NDMA(0, WCNT), 4, 9);
    w9(t, NDMA(0, CNT), 4, ON | (7u << 24));
    CHECK_EQ(r9(t, NDMA(0, SAD), 4), 0x02100000u);
    CHECK_EQ(r9(t, NDMA(0, WCNT), 4), 4);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4), ON | (6u << 24));
    w9(t, NDMA(0, CNT), 4, 0);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
    nds_ndma_start(t->m, RL_NDS_ARM9, NDS_NDMA_VBLANK, 100);
    run_to(t, 4000);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0);
    w9(t, NDMA(0, SAD), 4, 0x02300000u);
    CHECK_EQ(r9(t, NDMA(0, SAD), 4), 0x02300000u);
}

TEST(ndma_block_interval_delays_the_physical_blocks)
{
    ndst *t = dsi();
    w9(t, NDMA(0, FDATA), 4, 0x31u);
    w9(t, NDMA(0, DAD), 4, 0x02200000u);
    w9(t, NDMA(0, WCNT), 4, 4);
    w9(t, NDMA(0, BCNT), 4, 0x200u);
    w9(t, NDMA(0, CNT), 4, ON | IMM | (1u << 16) | (3u << 13));
    run_to(t, 300);
    CHECK_EQ(r9(t, 0x02200000u, 4), 0x31u);
    CHECK_EQ(r9(t, 0x02200008u, 4), 0);
    run_to(t, 800);
    CHECK_EQ(r9(t, 0x02200008u, 4), 0);
    CHECK(r9(t, NDMA(0, CNT), 4) & ON);
    run_to(t, 3000);
    CHECK_EQ(r9(t, 0x02200008u, 4), 0x31u);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
}

TEST(ndma_fixed_priority_serves_channel_zero_first_and_round_robin_alternates)
{
    ndst *t = dsi();
    for (unsigned i = 0; i < 2; i++) {
        w9(t, NDMA(i, FDATA), 4, 0x10u + i);
        w9(t, NDMA(i, DAD), 4, 0x02200000u + 0x100u * i);
        w9(t, NDMA(i, WCNT), 4, 4);
    }
    w9(t, NDMA(0, CNT), 4, ON | IMM | (3u << 13));
    w9(t, NDMA(1, CNT), 4, ON | IMM | (3u << 13));
    run_to(t, 80);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
    CHECK(r9(t, NDMA(1, CNT), 4) & ON);
    run_to(t, 4000);
    CHECK_EQ(r9(t, NDMA(1, CNT), 4) & ON, 0);
    w9(t, NDMA_G, 4, 0x80000000u);
    for (unsigned i = 0; i < 2; i++) {
        w9(t, NDMA(i, DAD), 4, 0x02300000u + 0x100u * i);
        w9(t, NDMA(i, CNT), 4, ON | IMM | (3u << 13));
    }
    run_to(t, 4300);
    CHECK_EQ(r9(t, NDMA(0, CNT), 4) & ON, 0);
    CHECK_EQ(r9(t, NDMA(1, CNT), 4) & ON, 0);
    CHECK_EQ(r9(t, 0x02300104u, 4), 0x11u);
    CHECK_EQ(r9(t, 0x0230000Cu, 4), 0x10u);
}

TEST(ndma_rr11_two_immediate_copies_complete_in_measured_order)
{
    ndst *t = dsi();
    const uint32_t src = 0x02100020u;
    const uint32_t dst[] = {0x02200020u, 0x02200820u};
    const uint32_t guard = 0xA7B4C2D9u;
    const unsigned words = 256;
    const uint64_t start = 1024, deadline = start + 240u * 128u;
    w9(t, 0x04004004u, 2, 0x81u);
    seed(t, src, words);
    w9(t, NDMA_G, 4, 0x800B0000u);
    CHECK_EQ(r9(t, NDMA_G, 4), 0x800B0000u);
    for (unsigned ch = 0; ch < 2; ++ch) {
        w9(t, dst[ch] - 4, 4, guard);
        w9(t, dst[ch] + 4 * words, 4, guard);
        w9(t, NDMA(ch, SAD), 4, src);
        w9(t, NDMA(ch, DAD), 4, dst[ch]);
        w9(t, NDMA(ch, TCNT), 4, words);
        w9(t, NDMA(ch, WCNT), 4, words);
        w9(t, NDMA(ch, BCNT), 4, 0);
    }
    run_to(t, start);
    w9(t, NDMA(1, CNT), 4, ON | IMM);
    run_to(t, start + 32);
    w9(t, NDMA(0, CNT), 4, ON | IMM);
    uint64_t done[2] = {0, 0};
    for (uint64_t tick = start + 34; tick <= deadline && (!done[0] || !done[1]); tick += 2) {
        run_to(t, tick);
        for (unsigned ch = 0; ch < 2; ++ch)
            if (!done[ch] && !(r9(t, NDMA(ch, CNT), 4) & ON))
                done[ch] = tick;
    }
    CHECK(done[1] && done[0] && done[1] < done[0]);
    for (unsigned ch = 0; ch < 2; ++ch) {
        CHECK_EQ(r9(t, dst[ch] - 4, 4), guard);
        for (unsigned i = 0; i < words; ++i)
            CHECK_EQ(r9(t, dst[ch] + 4 * i, 4), 0x01010101u * (i + 1));
        CHECK_EQ(r9(t, dst[ch] + 4 * words, 4), guard);
    }
}
