/**
 * @file test_clk.c
 * @brief The ARM9's 134 MHz clock of the DSi mode (SCFG_CLK bit 0): the core's own cycles (TCM accesses, cache hits,
 * BIOS loops) take half a tick each, bus accesses take the ticks they take at 67 MHz, and the DS mode keeps one cycle a
 * tick whatever is written.
 */
#include "ndst.h"

#define SCFG_CLK 0x04004004u
#define DTCM 0x027C0000u

/** @brief A machine with the data TCM at DTCM and the ARM7 far ahead (its ordered accesses never wait). */
static ndst *machine(bool dsi)
{
    ndst *t = ndst_new();
    if (dsi)
        rl_nds_set_dsi(t->m, true);
    rl_nds_cp15_write(t->m, RL_CP15_KEY(0, 9, 1, 0), DTCM | 0x0Au);
    rl_nds_cp15_write(t->m, RL_CP15_KEY(0, 1, 0, 0), rl_nds_cp15(t->m)->control | RL_CP15_DTCM_ON);
    ndst_to(t, RL_NDS_ARM7, (uint64_t)1 << 40);
    return t;
}

/** @brief Ticks the ARM9 takes for n sequential word loads from the data TCM (one cycle each after the first). */
static uint64_t dtcm_loads(ndst *t, unsigned n)
{
    rl_sched_cpu *k = t->k[RL_NDS_ARM9];
    uint64_t t0 = rl_sched_now(k);
    (void)rl_nds_load(t->m, RL_NDS_ARM9, DTCM, 4, RL_NDS_N);
    for (unsigned i = 1; i < n; i++)
        (void)rl_nds_load(t->m, RL_NDS_ARM9, DTCM + 4u * i, 4, RL_NDS_S);
    return rl_sched_now(k) - t0;
}

/** @brief Ticks of one uncached word load from main RAM, started on an even tick. */
static uint64_t main_load(ndst *t)
{
    rl_sched_cpu *k = t->k[RL_NDS_ARM9];
    ndst_to(t, RL_NDS_ARM9, (rl_sched_now(k) + 64u) & ~(uint64_t)1);
    uint64_t t0 = rl_sched_now(k);
    (void)rl_nds_load(t->m, RL_NDS_ARM9, 0x02000000u, 4, RL_NDS_N);
    return rl_sched_now(k) - t0;
}

TEST(clk_ds_mode_keeps_one_cycle_a_tick)
{
    ndst *t = machine(false);
    w9(t, SCFG_CLK, 2, 1);
    CHECK_EQ(dtcm_loads(t, 17), 16);
    uint64_t t0 = rl_sched_now(t->k[RL_NDS_ARM9]);
    rl_sched_stall(t->k[RL_NDS_ARM9], 10);
    CHECK_EQ(rl_sched_now(t->k[RL_NDS_ARM9]) - t0, 10);
}

TEST(clk_dsi_at_67_mhz_is_the_ds_timing)
{
    ndst *ds = machine(false);
    uint64_t a = dtcm_loads(ds, 17), b = main_load(ds);
    ndst *dsi = machine(true);
    CHECK_EQ(r9(dsi, SCFG_CLK, 2) & 1, 0);
    CHECK_EQ(dtcm_loads(dsi, 17), a);
    CHECK_EQ(main_load(dsi), b);
}

TEST(clk_134_mhz_halves_core_cycles_and_keeps_bus_ticks)
{
    ndst *ds = machine(true);
    uint64_t bus = main_load(ds);
    ndst *t = machine(true);
    rl_sched_cpu *k = t->k[RL_NDS_ARM9];
    w9(t, SCFG_CLK, 2, 0x85);
    CHECK_EQ(r9(t, SCFG_CLK, 2), 0x85);
    CHECK_EQ(dtcm_loads(t, 17), 8);
    uint64_t c0 = rl_sched_cycles(k), t0 = rl_sched_now(k);
    rl_sched_stall(k, 100);
    CHECK_EQ(rl_sched_cycles(k) - c0, 100);
    CHECK_EQ(rl_sched_now(k) - t0, 50);
    CHECK_EQ(main_load(t), bus);
    rl_sched_stall(k, 1);
    uint64_t at = rl_sched_now(k);
    CHECK_EQ(rl_sched_part_inline(k), 1);
    rl_nds_idle(t->m, RL_NDS_ARM9, 4);
    CHECK_EQ(rl_sched_now(k), at + 1 + 4);
    CHECK_EQ(rl_sched_part_inline(k), 0);
}

TEST(clk_switching_back_to_67_mhz_waits_for_the_tick)
{
    ndst *t = machine(true);
    rl_sched_cpu *k = t->k[RL_NDS_ARM9];
    w9(t, SCFG_CLK, 2, 0x85);
    rl_sched_stall(k, 3);
    uint64_t at = rl_sched_now(k);
    w9(t, SCFG_CLK, 2, 0x84);
    CHECK_EQ(rl_sched_now(k), at + 1);
    CHECK_EQ(dtcm_loads(t, 17), 16);
}

TEST(clk_leaving_dsi_mode_drops_the_fast_clock)
{
    ndst *t = machine(true);
    w9(t, SCFG_CLK, 2, 0x85);
    rl_nds_set_dsi(t->m, false);
    CHECK_EQ(dtcm_loads(t, 17), 16);
}
