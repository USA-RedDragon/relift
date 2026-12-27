/**
 * @file test_dsi.c
 * @brief The DSi mode of the machine: SCFG on both CPUs, the 16 MiB main RAM with its limit modes and mirrors, the
 * fake GBA slot, the new shared WRAM with MBK1 to MBK9, and IE2 and IF2. The DS mode must stay as it was.
 */
#include "ndst.h"

#define SCFG_ROM 0x04004000u
#define SCFG_CLK 0x04004004u
#define SCFG_EXT 0x04004008u
#define MBK(n) (0x0400403Cu + 4u * (n))
#define IE2 0x04000218u
#define IF2 0x0400021Cu
#define EXT9_RAM(mode) ((0x8307F100u & ~0xC000u) | ((uint32_t)(mode) << 14))

static ndst *dsi(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

TEST(dsi_exmem_omits_gba_waits_and_keeps_the_nds_owner)
{
    ndst *t = dsi();
    w9(t, 0x04000204u, 2, 0xE8FFu);
    w7(t, 0x04000204u, 1, 0x7Fu);
    CHECK_EQ(r9(t, 0x04000204u, 2), 0xE800u);
    CHECK_EQ(r7(t, 0x04000204u, 2), 0xE800u);
}

TEST(dsi_gba_irq_has_an_enable_latch_but_no_external_source)
{
    ndst *t = dsi();
    uint32_t bits = RL_NDS_IRQ_SLOT | RL_NDS_IRQ_TIMER0;
    w9(t, 0x04000210u, 4, bits);
    w7(t, 0x04000210u, 4, bits);
    CHECK_EQ(r9(t, 0x04000210u, 4), bits);
    CHECK_EQ(r7(t, 0x04000210u, 4), bits);
    rl_nds_request_irq(t->m, RL_NDS_ARM9, bits);
    rl_nds_request_irq(t->m, RL_NDS_ARM7, bits);
    CHECK_EQ(r9(t, 0x04000214u, 4) & bits, RL_NDS_IRQ_TIMER0);
    CHECK_EQ(r7(t, 0x04000214u, 4) & bits, RL_NDS_IRQ_TIMER0);
    ndst *ds = ndst_new();
    rl_nds_request_irq(ds->m, RL_NDS_ARM9, bits);
    CHECK_EQ(r9(ds, 0x04000214u, 4) & bits, bits);
}

TEST(ds_mode_keeps_four_mebibytes_and_reads_scfg_as_zero)
{
    ndst *t = ndst_new();
    CHECK(!rl_nds_is_dsi(t->m));
    w9(t, 0x02000000u, 1, 0x5A);
    CHECK_EQ(r9(t, 0x02400000u, 1), 0x5A);
    CHECK_EQ(r9(t, 0x0C000000u, 1), 0);
    CHECK_EQ(r9(t, SCFG_ROM, 4), 0);
    CHECK_EQ(r7(t, SCFG_EXT, 4), 0);
    w9(t, SCFG_EXT, 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, SCFG_EXT, 4), 0);
    CHECK(r9(t, 0x08000000u, 1) != 0xFF);
}

TEST(dsi_scfg_reset_values_and_a9rom)
{
    ndst *t = dsi();
    CHECK(rl_nds_is_dsi(t->m));
    CHECK_EQ(r9(t, SCFG_ROM, 2), 1);
    CHECK_EQ(r9(t, SCFG_EXT, 4), 0x8307F100u);
    CHECK_EQ(r7(t, SCFG_EXT, 4), 0x93FFFB06u);
    CHECK_EQ(r9(t, SCFG_CLK, 2), 0x84);
}

TEST(dsi_slot_power_off_delay_and_manual_reset_release)
{
    ndst *t = dsi();
    uint32_t mc = 0x04004010u, ctrl = 0x040001A4u;
    w9(t, mc, 2, 0);
    CHECK_EQ(r7(t, mc, 2), 0x18);
    w7(t, mc + 4, 2, 2);
    w7(t, mc, 1, 12);
    CHECK_EQ(r9(t, mc, 2), 0x1C);
    ndst_both(t, 1900);
    CHECK_EQ(r7(t, mc, 2), 0x1C);
    ndst_both(t, 2200);
    CHECK_EQ(r9(t, mc, 2), 0x10);
    w7(t, mc, 1, 4);
    CHECK_EQ(r9(t, ctrl, 4) & 0x20000000u, 0);
    w7(t, mc, 1, 8);
    CHECK_EQ(r9(t, ctrl, 4) & 0x20000000u, 0);
    w9(t, ctrl, 4, 0x87000000u);
    CHECK_EQ(r9(t, ctrl, 4) & 0x80000000u, 0);
    w7(t, ctrl, 4, 0x20000000u);
    w9(t, ctrl, 4, 0xA7000000u);
    CHECK_EQ(r9(t, ctrl, 4) & 0x80000000u, 0x80000000u);
    w7(t, mc, 1, 12);
    CHECK_EQ(r9(t, ctrl, 4) & 0x80000000u, 0);
}

TEST(dsi_slot_reset_is_reversible_only_from_arm7_in_dsi_mode)
{
    ndst *t = ndst_new();
    uint32_t ctrl = 0x040001A4u;
    w7(t, ctrl, 4, 0);
    CHECK_EQ(r7(t, ctrl, 4) & 0x20000000u, 0x20000000u);
    rl_nds_set_dsi(t->m, true);
    w9(t, ctrl, 4, 0);
    CHECK_EQ(r9(t, ctrl, 4) & 0x20000000u, 0x20000000u);
    w7(t, ctrl + 3, 1, 0);
    CHECK_EQ(r9(t, ctrl, 4) & 0x20000000u, 0);
    w7(t, ctrl + 3, 1, 0x20);
    CHECK_EQ(r7(t, ctrl, 4) & 0x20000000u, 0x20000000u);
}

TEST(dsi_eject_cuts_power_and_reinsertion_waits_for_the_sensor)
{
    ndst *t = dsi();
    uint32_t mc = 0x04004010u, ctrl = 0x040001A4u, flags = 0x04000214u;
    rl_nds_input in = {.slot1_ejected = true};
    w7(t, mc + 2, 2, 2);
    w9(t, ctrl, 4, 0xA7000000u);
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(r9(t, mc, 2), 0x11);
    CHECK_EQ(r7(t, ctrl, 4) & 0xA0000000u, 0);
    CHECK_EQ(r9(t, flags, 4) & 0x4000u, 0x4000);
    w9(t, flags, 4, 0x4000);
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(r9(t, flags, 4) & 0x4000u, 0);
    in.slot1_ejected = false;
    rl_nds_set_input(t->m, &in);
    ndst_both(t, 1800);
    CHECK_EQ(r7(t, mc, 2), 0x11);
    w7(t, mc, 2, 8);
    w7(t, ctrl, 4, 0xA7000000u);
    CHECK_EQ(r7(t, ctrl, 4) & 0x80000000u, 0);
    ndst_both(t, 2400);
    CHECK_EQ(r9(t, flags, 4) & 0x4000u, 0x4000);
    CHECK_EQ(r9(t, mc, 2) & 1u, 0);
    CHECK_EQ(r7(t, flags, 4) & 0x4000u, 0);
}

TEST(dsi_scfg_set_once_and_read_only_bits)
{
    ndst *t = dsi();
    CHECK_EQ(r7(t, SCFG_ROM, 4), 0x101);
    w7(t, SCFG_ROM, 4, 0);
    CHECK_EQ(r7(t, SCFG_ROM, 4), 0x101);
    w7(t, SCFG_ROM, 4, 0x400);
    CHECK_EQ(r7(t, SCFG_ROM, 4), 0x501);
    w7(t, SCFG_ROM, 4, 0);
    CHECK_EQ(r7(t, SCFG_ROM, 4), 0x501);
    w9(t, SCFG_ROM, 4, 0xFFFF);
    CHECK_EQ(r9(t, SCFG_ROM, 2), 1);
    w9(t, SCFG_CLK, 2, 5);
    CHECK_EQ(r9(t, SCFG_CLK, 2), 0x85);
    w9(t, SCFG_CLK, 2, 0);
    CHECK_EQ(r9(t, SCFG_CLK, 2), 0x80);
    w9(t, SCFG_EXT, 4, 0xFFFFFFFFu & ~0x01000000u);
    CHECK_EQ(r9(t, SCFG_EXT, 4) & 0x03000000u, 0x03000000u);
    w9(t, SCFG_EXT, 4, 0x80000000u);
    w7(t, SCFG_EXT, 4, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, SCFG_EXT, 4) & 0x0000F080u, 0);
}

TEST(dsi_scfg_bit31_locks_the_window)
{
    ndst *t = dsi();
    w9(t, SCFG_EXT, 4, 0x0307F100u);
    CHECK_EQ(r9(t, SCFG_EXT, 4), 0);
    CHECK_EQ(r9(t, SCFG_ROM, 2), 0);
    w9(t, SCFG_EXT, 4, 0x8307F100u);
    CHECK_EQ(r9(t, SCFG_EXT, 4), 0);
    CHECK_EQ(r7(t, SCFG_EXT, 4), 0x93FFFB06u);
    w7(t, SCFG_EXT, 4, 0x13FFFB06u);
    CHECK_EQ(r7(t, SCFG_EXT, 4), 0);
    CHECK_EQ(r7(t, MBK(9), 4), 0);
}

TEST(dsi_scfg_access_bits_preserve_inactive_device_registers)
{
    ndst *t = dsi();
    const uint32_t ext9 = r9(t, SCFG_EXT, 4);
    const uint32_t ext7 = r7(t, SCFG_EXT, 4);
    const uint32_t ndma = 0x04004104u, trim = 0x04004210u;
    w9(t, ndma, 4, 0x02000400u);
    w7(t, ndma, 4, 0x02000800u);
    w9(t, trim, 4, 0x00010020u);
    CHECK_EQ(r9(t, ndma, 4), 0x02000400u);
    CHECK_EQ(r7(t, ndma, 4), 0x02000800u);
    CHECK_EQ(r9(t, trim, 4), 0x00010020u);

    w9(t, SCFG_EXT, 4, ext9 & ~(1u << 16));
    w9(t, ndma, 4, 0x02000C00u);
    CHECK_EQ(r9(t, ndma, 4), 0);
    CHECK_EQ(r7(t, ndma, 4), 0x02000800u);
    CHECK_EQ(r9(t, trim, 4), 0x00010020u);
    w9(t, SCFG_EXT, 4, ext9 & ~(1u << 17));
    CHECK_EQ(r9(t, ndma, 4), 0x02000400u);
    w9(t, trim, 4, 0x00020040u);
    CHECK_EQ(r9(t, trim, 4), 0);
    w9(t, SCFG_EXT, 4, ext9);
    CHECK_EQ(r9(t, trim, 4), 0x00010020u);

    w7(t, SCFG_EXT, 4, ext7 & ~(1u << 16));
    w7(t, ndma, 4, 0x02001000u);
    CHECK_EQ(r7(t, ndma, 4), 0);
    CHECK_EQ(r9(t, ndma, 4), 0x02000400u);
    CHECK_EQ(r9(t, trim, 4), 0x00010020u);
    w7(t, SCFG_EXT, 4, ext7);
    CHECK_EQ(r7(t, ndma, 4), 0x02000800u);
}

TEST(dsi_main_ram_limit_modes)
{
    ndst *t = dsi();
    w9(t, SCFG_EXT, 4, EXT9_RAM(2));
    w9(t, 0x02000000u, 1, 0xAA);
    w9(t, 0x02400000u, 1, 0xBB);
    w7(t, 0x02FFFFFFu, 1, 0xCC);
    CHECK_EQ(r9(t, 0x02000000u, 1), 0xAA);
    CHECK_EQ(r9(t, 0x02400000u, 1), 0xBB);
    CHECK_EQ(r9(t, 0x0C000000u, 1), 0xAA);
    CHECK_EQ(r7(t, 0x0C400000u, 1), 0xBB);
    CHECK_EQ(r9(t, 0x0D400000u, 1), 0xBB);
    CHECK_EQ(r9(t, 0x0DFFFFFFu, 1), 0xCC);
    w9(t, SCFG_EXT, 4, EXT9_RAM(3));
    CHECK_EQ(r9(t, 0x0C400000u, 1), 0xBB);
    CHECK_EQ(r9(t, 0x0D400000u, 1), 0);
    CHECK_EQ(r7(t, 0x0D000000u, 1), 0);
    w9(t, SCFG_EXT, 4, EXT9_RAM(0));
    w9(t, 0x02000000u, 1, 0x11);
    CHECK_EQ(r9(t, 0x02400000u, 1), 0x11);
    CHECK_EQ(r7(t, 0x02800000u, 1), 0x11);
    CHECK_EQ(r9(t, 0x0C000000u, 1), 0);
    CHECK_EQ(r7(t, 0x0D000000u, 1), 0);
}

TEST(dsi_post_boot_lcd_ready_is_read_only_on_both_cpus)
{
    ndst *t = ndst_new();
    uint32_t stat = 0x04000004u;
    w9(t, stat, 2, 0x40);
    w7(t, stat, 2, 0x40);
    CHECK_EQ(r9(t, stat, 2) & 0x40, 0);
    CHECK_EQ(r7(t, stat, 2) & 0x40, 0);
    rl_nds_set_dsi(t->m, true);
    w9(t, stat, 2, 0);
    w7(t, stat, 2, 0);
    CHECK_EQ(r9(t, stat, 2) & 0x40, 0x40);
    CHECK_EQ(r7(t, stat, 2) & 0x40, 0x40);
}

TEST(dsi_fake_gba_slot_reads_ff_on_the_owner)
{
    ndst *t = dsi();
    CHECK_EQ(r9(t, 0x08000000u, 1), 0xFF);
    CHECK_EQ(r9(t, 0x08000004u, 4), 0xFFFFFFFFu);
    CHECK_EQ(r9(t, 0x0A000000u, 2), 0xFFFF);
    CHECK_EQ(r7(t, 0x08000000u, 1), 0);
}

#define WIN_A_SLOTS4_TWICE 0x00803000u
#define WIN_BC_SLOT0 0x00080000u

TEST(dsi_new_wram_a_maps_by_slot_owner_and_window)
{
    ndst *t = dsi();
    w9(t, MBK(1), 4, 0x8D898480u);
    CHECK_EQ(r9(t, MBK(1), 4), 0x8D898480u);
    w7(t, MBK(1), 4, 0);
    CHECK_EQ(r7(t, MBK(1), 4), 0x8D898480u);
    w9(t, MBK(6), 4, WIN_A_SLOTS4_TWICE);
    w7(t, MBK(6), 4, WIN_A_SLOTS4_TWICE);
    CHECK_EQ(r9(t, MBK(6), 4), WIN_A_SLOTS4_TWICE);
    CHECK_EQ(r7(t, MBK(6), 4), WIN_A_SLOTS4_TWICE);
    w9(t, 0x03000000u, 4, 0x11111111u);
    w9(t, 0x03010000u, 4, 0x22222222u);
    w9(t, 0x03020000u, 4, 0x33333333u);
    w7(t, 0x03020000u, 4, 0x44444444u);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0x11111111u);
    CHECK_EQ(r9(t, 0x03010000u, 4), 0x22222222u);
    CHECK_EQ(r9(t, 0x03020000u, 4), 0);
    CHECK_EQ(r9(t, 0x03040000u, 4), 0x11111111u);
    CHECK_EQ(r9(t, 0x03070000u, 4), 0);
    CHECK_EQ(r7(t, 0x03020000u, 4), 0x44444444u);
    CHECK_EQ(r7(t, 0x03060000u, 4), 0x44444444u);
    CHECK_EQ(r7(t, 0x03000000u, 4), 0);
    w9(t, MBK(6), 4, 0);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0);
    w7(t, 0x03800000u, 4, 0x55555555u);
    CHECK_EQ(r7(t, 0x03800000u, 4), 0x55555555u);
}

TEST(dsi_new_wram_b_and_c_priority_dsp_slots_and_zero_fill)
{
    ndst *t = dsi();
    w9(t, MBK(4), 4, 0x80);
    w9(t, MBK(8), 4, WIN_BC_SLOT0);
    w9(t, 0x03000000u, 4, 0xCCCC0001u);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0xCCCC0001u);
    w9(t, MBK(2), 4, 0x80);
    w9(t, MBK(7), 4, WIN_BC_SLOT0);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0);
    w9(t, 0x03000000u, 4, 0xDEADBEEFu);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0xDEADBEEFu);
    w9(t, MBK(2), 4, 0x82);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0);
    w9(t, MBK(7), 4, 0);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0xCCCC0001u);
    w9(t, MBK(2), 4, 0x81);
    w7(t, MBK(7), 4, WIN_BC_SLOT0);
    CHECK_EQ(r7(t, 0x03000000u, 4), 0xDEADBEEFu);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0xCCCC0001u);
}

TEST(dsi_new_wram_follows_the_scfg_access_bit)
{
    ndst *t = dsi();
    w9(t, MBK(1), 4, 0x80);
    w9(t, MBK(6), 4, 0x00103000u);
    w9(t, 0x03000000u, 4, 0x77u);
    CHECK_EQ(r9(t, 0x03000000u, 4), 0x77u);
    w7(t, SCFG_EXT, 4, 0x91FFFB06u);
    w9(t, 0x03000000u, 4, 0x88u);
    CHECK(r9(t, 0x03000000u, 4) != 0x77u);
}

TEST(dsi_mbk9_protects_slot_registers_and_is_arm7_writable)
{
    ndst *t = dsi();
    w9(t, MBK(9), 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, MBK(9), 4), 0);
    w7(t, MBK(9), 4, 0x00000001u);
    CHECK_EQ(r9(t, MBK(9), 4), 1);
    CHECK_EQ(r7(t, MBK(9), 4), 1);
    w9(t, MBK(1), 4, 0x80808080u);
    CHECK_EQ(r9(t, MBK(1), 4), 0x80808000u);
    w7(t, MBK(9), 4, 0);
    w9(t, MBK(1), 4, 0x80808080u);
    CHECK_EQ(r9(t, MBK(1), 4), 0x80808080u);
    w7(t, MBK(9), 4, 0x0000FF00u);
    w9(t, MBK(2), 4, 0x80808080u);
    CHECK_EQ(r9(t, MBK(2), 4), 0);
    w9(t, MBK(4), 4, 0x80808080u);
    CHECK_EQ(r9(t, MBK(4), 4), 0x80808080u);
}

TEST(dsi_ie2_and_if2_on_the_arm7)
{
    ndst *t = dsi();
    w7(t, IE2, 4, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, IE2, 4), 0x7FF7u);
    CHECK_EQ(r7(t, IF2, 4), 0);
    rl_nds_request_irq2(t->m, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, IF2, 4), 0x7FF7u);
    w7(t, IF2, 4, 0x0100u);
    CHECK_EQ(r7(t, IF2, 4), 0x7EF7u);
    w7(t, IF2, 4, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, IF2, 4), 0);
    w9(t, IE2, 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, IE2, 4), 0);
    w7(t, SCFG_EXT, 4, 0x93FFFA06u);
    CHECK_EQ(r7(t, IE2, 4), 0);
}

TEST(dsi_ie_takes_the_new_sources)
{
    ndst *t = dsi();
    w9(t, 0x04000210u, 4, 0xFFFFFFFFu);
    CHECK_EQ(r9(t, 0x04000210u, 4), 0xFFFFFF7Fu);
    w7(t, 0x04000210u, 4, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, 0x04000210u, 4), 0xFFFFFFFFu);
    rl_nds_request_irq(t->m, RL_NDS_ARM9, 0xF0004000u);
    CHECK_EQ(r9(t, 0x04000214u, 4), 0xF0004000u);
    w9(t, 0x04000214u, 4, 0x80004000u);
    CHECK_EQ(r9(t, 0x04000214u, 4), 0x70000000u);
}
