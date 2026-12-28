#include "ndst.h"
#include "nds_int.h"

TEST(arm9_main_ram_read_samples_after_an_older_arm7_dma)
{
    static const uint32_t bases[] = {0x02000000u, 0x0C000000u, 0x0D000000u};
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        ndst *t = ndst_new();
        rl_nds_set_dsi(t->m, true);
        w9(t, 0x04004008u, 4, (r9(t, 0x04004008u, 4) & ~0xC000u) | 0x8000u);
        w9(t, 0x04000204u, 2, 0x8000u);
        w9(t, 0x02008000u, 4, 0x6F83A9B5u);
        w9(t, 0x02008004u, 4, 0xFB018273u);
        CHECK_EQ(r9(t, bases[i] + 0x8004u, 4), 0xFB018273u);
        nds_dma_write(t->m, RL_NDS_ARM7, 0xB0u, 0x02008000u, UINT32_MAX, 0);
        nds_dma_write(t->m, RL_NDS_ARM7, 0xB4u, 0x02008004u, UINT32_MAX, 0);
        nds_dma_write(t->m, RL_NDS_ARM7, 0xB8u, 0x84000001u, UINT32_MAX, 0);
        ndst_to(t, RL_NDS_ARM7, 1000);
        ndst_to(t, RL_NDS_ARM9, 200);
        const uint32_t got = rl_nds_load(t->m, RL_NDS_ARM9, bases[i] + 0x8004u, 4, RL_NDS_N);
        if (got != 0x6F83A9B5u)
            fprintf(stderr, "main RAM alias %08x\n", bases[i]);
        CHECK_EQ(got, 0x6F83A9B5u);
    }
}

static void mirror_loop(ndst *t, unsigned count, uint64_t *elapsed)
{
    uint64_t start = rl_sched_now(t->k[RL_NDS_ARM9]);
    for (unsigned i = 0; i < count; i++) {
        nds_core9(t->m, 1);
        CHECK_EQ(rl_nds_load(t->m, RL_NDS_ARM9, 0x0C008000u, 4, RL_NDS_N), 0x3F829BA6u);
        nds_core9(t->m, 1);
        CHECK_EQ(rl_nds_load(t->m, RL_NDS_ARM9, 0x0C008004u, 4, RL_NDS_N), 0x7C0159B2u);
        nds_core9(t->m, 4);
    }
    *elapsed = rl_sched_now(t->k[RL_NDS_ARM9]) - start;
}

TEST(mapped_uncached_main_ram_mirror_has_the_measured_slopes)
{
    static const unsigned expected[] = {40u, 36u};
    for (unsigned fast = 0; fast < 2; fast++) {
        ndst *t = ndst_new();
        rl_nds_set_dsi(t->m, true);
        ndst_to(t, RL_NDS_ARM7, 1u << 25);
        w9(t, 0x04004004u, 2, 0x84u | fast);
        w9(t, 0x02008000u, 4, 0x3F829BA6u);
        w9(t, 0x02008004u, 4, 0x7C0159B2u);
        uint64_t warm = 0, short_run = 0, long_run = 0;
        mirror_loop(t, 32, &warm);
        mirror_loop(t, 256, &short_run);
        mirror_loop(t, 4096, &long_run);
        CHECK_EQ(long_run - short_run, (4096u - 256u) * expected[fast]);
    }
}
