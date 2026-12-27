#include "ndst.h"

#define POWCNT2 0x04000304u
#define IF7 0x04000214u
#define W0 0x04800000u
#define W1 0x04808000u
#define WRAM 0x4000u
#define W_IF 0x010u
#define W_IE 0x012u
#define W_IF_SET 0x21Cu

TEST(wifi_power_and_ram_mirrors)
{
    ndst *t = ndst_new();
    CHECK_EQ(r7(t, W1, 2), 0);
    w7(t, POWCNT2, 2, 3);
    CHECK_EQ(r7(t, W1, 2), 0x1440u);
    CHECK_EQ(r7(t, W0, 2), 0x1440u);
    CHECK_EQ(r7(t, W1 + 0x6000, 2), 0x1440u);
    CHECK_EQ(r7(t, W0 + 0x2000, 2), 0xFFFFu);
    CHECK_EQ(r9(t, W1, 2), 0);
    w7(t, W0 + WRAM, 4, 0x1234ABCDu);
    w7(t, W0 + WRAM + 1, 1, 0);
    w9(t, W1 + WRAM, 2, 0);
    CHECK_EQ(r7(t, W1 + WRAM, 4), 0x1234ABCDu);
    w7(t, POWCNT2, 2, 1);
    CHECK_EQ(r7(t, W0 + WRAM, 4), 0);
    w7(t, W0 + WRAM, 4, 0);
    w7(t, POWCNT2, 2, 3);
    CHECK_EQ(r7(t, W0 + WRAM, 4), 0x1234ABCDu);
    w7(t, W0 + 0x18, 4, 0xBCDE1234u);
    CHECK_EQ(r7(t, W1 + 0x1018, 4), 0xBCDE1234u);
}

TEST(wifi_interrupt_output_is_rising_edge_only)
{
    ndst *t = ndst_new();
    w7(t, POWCNT2, 2, 3);
    w7(t, W1 + W_IF_SET, 2, 0x4001u | (1u << 10));
    CHECK_EQ(r7(t, W0 + W_IF, 2), 0x4001u);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, 0);
    w7(t, W0 + W_IE, 2, 1u | 2u);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, RL_NDS_IRQ_WIFI);
    w7(t, IF7, 4, RL_NDS_IRQ_WIFI);
    w7(t, W1 + W_IF_SET, 2, 2);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, 0);
    w7(t, W1 + W_IF, 2, 3);
    CHECK_EQ(r7(t, W0 + W_IF, 2), 0x4000u);
    w7(t, W1 + W_IF_SET, 2, 1);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, RL_NDS_IRQ_WIFI);
    CHECK_EQ(r9(t, IF7, 4) & RL_NDS_IRQ_WIFI, 0);
}

TEST(wifi_microsecond_compare_interrupt_runs_without_wifi_reads)
{
    ndst *t = ndst_new();
    w7(t, POWCNT2, 2, 3);
    w7(t, W1 + 0x036, 2, 0);
    w7(t, W1 + W_IE, 2, 1u << 14);
    w7(t, W1 + 0x0F0, 4, 0x00000400u);
    w7(t, W1 + 0x0F4, 4, 0);
    w7(t, W1 + 0x0EA, 2, 1);
    w7(t, W1 + 0x0E8, 2, 1);
    ndst_both(t, 50000);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, 0);
    ndst_both(t, 70000);
    CHECK_EQ(r7(t, IF7, 4) & RL_NDS_IRQ_WIFI, RL_NDS_IRQ_WIFI);
    CHECK_EQ(r7(t, W1 + W_IF, 2) & 0x4000u, 0x4000u);
    CHECK_EQ(r7(t, W1 + 0x0F8, 4), 1044);
    CHECK_EQ(r7(t, W1 + 0x05C, 2), 0);
    w7(t, W1 + 0x0E8, 2, 0);
    ndst_both(t, 120000);
    CHECK_EQ(r7(t, W1 + 0x0F8, 4), 1044);
}

TEST(wifi_offline_scan_can_transmit_without_receiving_a_reply)
{
    ndst *t = ndst_new();
    w7(t, POWCNT2, 2, 3);
    w7(t, W1 + 0x036, 2, 0);
    w7(t, W1 + 0x004, 2, 1);
    w7(t, W1 + 0x03C, 2, 2);
    CHECK_EQ(r7(t, W1 + 0x214, 2), 1);
    w7(t, W1 + 0x15A, 2, 0x25);
    w7(t, W1 + 0x158, 2, 0x5010);
    w7(t, W1 + 0x158, 2, 0x6010);
    CHECK_EQ(r7(t, W1 + 0x15C, 2), 0x25);
    w7(t, W0 + WRAM + 8, 2, 20);
    w7(t, W0 + WRAM + 10, 2, 32);
    w7(t, W0 + WRAM + 16, 2, 0xFFFF);
    w7(t, W1 + 0x0A0, 2, 0x8000);
    w7(t, W1 + 0x0AE, 2, 1);
    CHECK_EQ(r7(t, W1 + 0x0B6, 2), 1);
    CHECK_EQ(r7(t, W1 + W_IF, 2) & 0x83, 0x80);
    ndst_both(t, 20000);
    CHECK_EQ(r7(t, W1 + 0x0B6, 2), 0);
    CHECK_EQ(r7(t, W1 + 0x0B8, 2), 1);
    CHECK_EQ(r7(t, W0 + WRAM, 2), 1);
    CHECK_EQ(r7(t, W1 + W_IF, 2) & 0xC3, 0x82);
    CHECK_EQ(r7(t, W1 + 0x054, 2), 0);
}

TEST(wifi_timed_reads_charge_the_two_wait_state_windows)
{
    ndst *t = ndst_new();
    ndst_to(t, RL_NDS_ARM9, 1000);
    w7(t, POWCNT2, 2, 3);
    uint64_t tick = rl_nds_now(t->m, RL_NDS_ARM7);
    CHECK_EQ(rl_nds_load(t->m, RL_NDS_ARM7, W0 + WRAM, 4, RL_NDS_N), 0);
    CHECK_EQ(rl_nds_now(t->m, RL_NDS_ARM7) - tick, 32);
    tick = rl_nds_now(t->m, RL_NDS_ARM7);
    CHECK_EQ(rl_nds_load(t->m, RL_NDS_ARM7, W1, 2, RL_NDS_N), 0x1440);
    CHECK_EQ(rl_nds_now(t->m, RL_NDS_ARM7) - tick, 12);
}
