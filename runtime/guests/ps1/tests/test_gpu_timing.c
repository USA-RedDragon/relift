/**
 * @file test_gpu_timing.c
 * @brief GPU draw timing: the busy bits while a fill draws (rate from the
 * ps1-tests gpu/bandwidth hardware log) and the time of SyncMode 1 GPU DMA
 * against the ps1-tests dma/chopping hardware log.
 */
#include "runner.h"

#include "ps1.h"

#include <relift/sched.h>

/** A 320x240 fill keeps bits 26 and 28 clear for 76800 * 88 / 1024 = 6600 cycles. */
TEST(gpu_fill_holds_the_busy_bits_for_its_time)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 1000);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x14000000u, 0x14000000u);
    rl_ps1_gp0(m, 0x02000000u);
    rl_ps1_gp0(m, 0);
    rl_ps1_gp0(m, 240u << 16 | 320u);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x14000000u, 0u);
    rl_ps1_set_now(m, 1000 + 6599);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x14000000u, 0u);
    rl_ps1_set_now(m, 1000 + 6600);
    CHECK_EQ(rl_ps1_gpustat(m) & 0x14000000u, 0x14000000u);
    rl_ps1_destroy(m);
}

/** The GPU request and the interrupt controller have separate acknowledge registers. */
TEST(gp0_1f_delivers_gpu_irq_and_can_retrigger)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    const uint32_t gpu_irq = 1u << 24;
    rl_ps1_gp0(m, 0x1E000000u);
    CHECK_EQ(rl_ps1_gpustat(m) & gpu_irq, 0u);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_GPU, 0u);

    for (int i = 0; i < 2; i++) {
        rl_ps1_gp0(m, 0x1F000000u);
        CHECK_EQ(rl_ps1_gpustat(m) & gpu_irq, gpu_irq);
        CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_GPU, RL_PS1_IRQ_GPU);
        rl_ps1_gp1(m, 0x02000000u);
        CHECK_EQ(rl_ps1_gpustat(m) & gpu_irq, 0u);
        CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_GPU, RL_PS1_IRQ_GPU);
        CHECK(rl_ps1_write(m, RL_PS1_I_STAT, 4, ~RL_PS1_IRQ_GPU));
        CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_GPU, 0u);
    }
    rl_ps1_destroy(m);
}

/** GPU version 2: only defined info indices update the readback latch. */
TEST(gp1_info_readback_distinguishes_zero_and_unmapped_indices)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_gp0(m, 0xE2012345u);
    rl_ps1_gp1(m, 0x10000002u);
    CHECK_EQ(rl_ps1_gpuread(m), 0x012345u);
    rl_ps1_gp1(m, 0x10000008u);
    CHECK_EQ(rl_ps1_gpuread(m), 0u);

    rl_ps1_gp1(m, 0x10000002u);
    for (uint32_t i = 9; i <= 0xFu; i++) {
        rl_ps1_gp1(m, 0x10000000u | i);
        CHECK_EQ(rl_ps1_gpuread(m), 0x012345u);
    }
    rl_ps1_gp1(m, 0x11000017u);
    CHECK_EQ(rl_ps1_gpuread(m), 2u);
    rl_ps1_gp1(m, 0x1F000018u);
    CHECK_EQ(rl_ps1_gpuread(m), 0u);
    rl_ps1_destroy(m);
}

/** dma/chopping, SyncMode 1, 8192 bytes: the console took 22819 cycles with 1-word blocks, 3607 with 16 and 2471 with 128; the model is within 2%. */
TEST(gpu_slice_dma_time_follows_the_chopping_log)
{
    static const uint32_t bs[3] = {1, 16, 128};
    static const uint32_t want[3] = {22819, 3607, 2471};
    for (int i = 0; i < 3; i++) {
        rl_ps1 *m = rl_ps1_create();
        rl_sched *s = rl_sched_create(NULL);
        CHECK(m && s);
        rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
        CHECK(k);
        rl_ps1_attach(m, s, k);
        rl_ps1_gp0(m, 0xA0000000u);
        rl_ps1_gp0(m, 0);
        rl_ps1_gp0(m, 64u << 16 | 64u);
        rl_ps1_write(m, 0x1F8010F0u, 4, 0x07654B21u);
        rl_ps1_write(m, 0x1F8010A0u, 4, 0x10000);
        rl_ps1_write(m, 0x1F8010A4u, 4, (2048u / bs[i]) << 16 | bs[i]);
        uint64_t c0 = rl_sched_cycles(k);
        rl_ps1_write(m, 0x1F8010A8u, 4, 0x01000201u);
        uint64_t took = rl_sched_cycles(k) - c0;
        CHECK(took * 100 >= want[i] * 98ull - 0);
        CHECK(took * 100 <= want[i] * 102ull);
        rl_ps1_destroy(m);
        rl_sched_destroy(s);
    }
}
