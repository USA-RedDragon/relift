/**
 * @file test_spu.c
 * @brief The SPU's registers and transfers, after the ps1-tests
 * spu/memory-transfer hardware log (all pass on a console) and psx-spx:
 * ATTR's low bits reaching STATX at the next 44100 Hz step, RAM_CTRL read
 * back, a manual write through the FIFO, DMA channel 4 writes and reads,
 * IRQ9 on a transfer at the IRQ address, and the 16-bit bus's 8-bit write
 * rules.
 */
#include "runner.h"

#include "ps1.h"

#include <relift/sched.h>

#include <string.h>

enum { ATTR = 0x1F801DAAu, STATX = 0x1F801DAEu, TSA = 0x1F801DA6u, FIFO = 0x1F801DA8u, RAMCTL = 0x1F801DACu, IRQA = 0x1F801DA4u };

static uint64_t g_now;

static void step(rl_ps1 *m)
{
    g_now += 768;
    rl_ps1_set_now(m, g_now);
}

static uint32_t rd16(rl_ps1 *m, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, 2, &v);
    return v;
}

static void wr16(rl_ps1 *m, uint32_t a, uint32_t v) { rl_ps1_write(m, a, 2, v); }

static void set_mode(rl_ps1 *m, uint32_t attr)
{
    wr16(m, ATTR, attr);
    step(m);
}

TEST(spu_attr_low_bits_reach_statx_at_the_next_step)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    g_now = 0;
    static const uint32_t v[4] = {0x3F, 0x00, 0x15, 0x2A};
    for (int i = 0; i < 4; i++) {
        wr16(m, ATTR, v[i]);
        if (i == 0)
            CHECK_EQ(rd16(m, STATX) & 0x3Fu, 0u);
        step(m);
        CHECK_EQ(rd16(m, STATX) & 0x3Fu, v[i]);
    }
    rl_ps1_destroy(m);
}

TEST(spu_ram_ctrl_reads_back)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    static const uint32_t v[4] = {0x0000, 0xFFFF, 0x5555, 0xAAAA};
    for (int i = 0; i < 4; i++) {
        wr16(m, RAMCTL, v[i]);
        CHECK_EQ(rd16(m, RAMCTL), v[i]);
    }
    rl_ps1_destroy(m);
}

static const char TEXT[] = "Hello there   :)";

TEST(spu_manual_write_moves_the_fifo_into_ram)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    g_now = 0;
    set_mode(m, 0x8000);
    wr16(m, TSA, 0x1000 / 8);
    for (int i = 0; i < 16; i += 2)
        wr16(m, FIFO, (uint32_t)(uint8_t)TEXT[i] | (uint32_t)(uint8_t)TEXT[i + 1] << 8);
    CHECK(memcmp(rl_ps1_spu_ram(m) + 0x1000, TEXT, 16) != 0);
    set_mode(m, 0x8010);
    CHECK_EQ(rd16(m, STATX) & (1u << 10), 1u << 10);
    g_now += 8 * 32 - 1;
    rl_ps1_set_now(m, g_now);
    CHECK_EQ(rd16(m, STATX) & (1u << 10), 1u << 10);
    g_now += 1;
    rl_ps1_set_now(m, g_now);
    CHECK_EQ(rd16(m, STATX) & (1u << 10), 0u);
    CHECK(memcmp(rl_ps1_spu_ram(m) + 0x1000, TEXT, 16) == 0);
    rl_ps1_destroy(m);
}

TEST(spu_dma_writes_and_reads_sound_ram)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    g_now = 0;
    for (int i = 0; i < 16; i += 4)
        rl_ps1_write(m, 0x3000u + (uint32_t)i, 4, (uint32_t)(uint8_t)TEXT[i] | (uint32_t)(uint8_t)TEXT[i + 1] << 8 | (uint32_t)(uint8_t)TEXT[i + 2] << 16 | (uint32_t)(uint8_t)TEXT[i + 3] << 24);
    rl_ps1_write(m, 0x1F8010F0u, 4, 0x076B4321u);
    set_mode(m, 0x8000);
    wr16(m, TSA, 0x2000 / 8);
    set_mode(m, 0x8020);
    CHECK_EQ(rd16(m, STATX) & 0x3A0u, 0x1A0u);
    rl_ps1_write(m, 0x1F8010C0u, 4, 0x3000);
    rl_ps1_write(m, 0x1F8010C4u, 4, 0x00040001u);
    rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000201u);
    g_now += 8 * 32;
    rl_ps1_set_now(m, g_now);
    rd16(m, STATX);
    CHECK(memcmp(rl_ps1_spu_ram(m) + 0x2000, TEXT, 16) == 0);
    set_mode(m, 0x8000);
    wr16(m, TSA, 0x2000 / 8);
    set_mode(m, 0x8030);
    CHECK_EQ(rd16(m, STATX) & (1u << 9), 0u);
    g_now += 32 * 32;
    rl_ps1_set_now(m, g_now);
    CHECK_EQ(rd16(m, STATX) & (1u << 9), 1u << 9);
    rl_ps1_write(m, 0x1F8010C0u, 4, 0x4000);
    rl_ps1_write(m, 0x1F8010C4u, 4, 0x00040001u);
    rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000200u);
    g_now += 3 * 2 * 32;
    rl_ps1_set_now(m, g_now);
    rd16(m, STATX);
    uint32_t w = 0;
    rl_ps1_read(m, 0x400Cu, 4, &w);
    CHECK_EQ(w, 0x293A2020u);
    rl_ps1_destroy(m);
}

TEST(spu_transfer_at_the_irq_address_raises_irq9)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    g_now = 0;
    wr16(m, IRQA, 0x1008 / 8);
    set_mode(m, 0x8040);
    wr16(m, TSA, 0x1000 / 8);
    for (int i = 0; i < 4; i++)
        wr16(m, FIFO, 0x1111u * (uint32_t)i);
    set_mode(m, 0x8050);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, 0u);
    wr16(m, FIFO, 0xAAAA);
    step(m);
    rd16(m, STATX);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, RL_PS1_IRQ_SPU);
    CHECK_EQ(rd16(m, STATX) & (1u << 6), 1u << 6);
    wr16(m, ATTR, 0x8010);
    CHECK_EQ(rd16(m, STATX) & (1u << 6), 0u);
    rl_ps1_destroy(m);
}

/**
 * ps1-tests spu/memory-transfer testDMAWriteTiming (passes on a console): a
 * 1 KiB SyncMode 1 write in blocks of 16 words lets the CPU run between
 * blocks and ends between 1638 and 18022 cycles after the start. Here: 15
 * blocks drain at 32 halfwords * 32 cycles before the last is handed over,
 * 15360 cycles, plus the DMA's bus time; near the 16384 the test expects.
 */
TEST(spu_dma_write_slices_and_the_cpu_runs_between_blocks)
{
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    rl_ps1_write(m, 0x1F8010F0u, 4, 0x076B4321u);
    wr16(m, TSA, 0x1000 / 8);
    wr16(m, ATTR, 0x8020);
    rl_sched_stall(k, 768);
    rl_sched_run(k);
    CHECK_EQ(rd16(m, STATX) & 0x30u, 0x20u);
    rl_ps1_write(m, 0x1F8010C0u, 4, 0x10000);
    rl_ps1_write(m, 0x1F8010C4u, 4, 0x00100010u);
    rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000201u);
    uint64_t start = rl_sched_cycles(k);
    uint32_t loops = 0;
    uint32_t chcr = 0;
    for (;;) {
        rl_ps1_read(m, 0x1F8010C8u, 4, &chcr);
        if (!(chcr & 0x01000000u))
            break;
        loops++;
        rl_sched_stall(k, 10);
        rl_sched_run(k);
        if (loops > 100000)
            break;
    }
    uint64_t took = rl_sched_cycles(k) - start;
    CHECK(loops > 0);
    CHECK(took > 1638);
    CHECK(took < 18022);
    CHECK(took >= 15360);
    CHECK(took <= 16384 + 1056 + 32);
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
}

/**
 * Without a scheduler, a single jump of the clock over a whole sliced
 * transfer still moves each block at the cycle its request went up. Four
 * one-word blocks: the DMA hands its last block to the FIFO when the third
 * has drained (3 * 2 * 32 = 192 cycles) and is done then; the SPU has it in
 * RAM 64 cycles later (256).
 */
TEST(spu_sliced_write_ends_on_its_cycle_after_one_clock_jump)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    g_now = 0;
    for (int i = 0; i < 16; i += 4)
        rl_ps1_write(m, 0x3000u + (uint32_t)i, 4, (uint32_t)(uint8_t)TEXT[i] | (uint32_t)(uint8_t)TEXT[i + 1] << 8 | (uint32_t)(uint8_t)TEXT[i + 2] << 16 | (uint32_t)(uint8_t)TEXT[i + 3] << 24);
    rl_ps1_write(m, 0x1F8010F0u, 4, 0x076B4321u);
    set_mode(m, 0x8000);
    wr16(m, TSA, 0x2000 / 8);
    set_mode(m, 0x8020);
    rl_ps1_write(m, 0x1F8010C0u, 4, 0x3000);
    rl_ps1_write(m, 0x1F8010C4u, 4, 0x00040001u);
    rl_ps1_write(m, 0x1F8010C8u, 4, 0x01000201u);
    uint64_t start = g_now;
    uint32_t chcr = 0;
    g_now = start + 191;
    rl_ps1_set_now(m, g_now);
    rl_ps1_read(m, 0x1F8010C8u, 4, &chcr);
    CHECK_EQ(chcr & 0x01000000u, 0x01000000u);
    g_now = start + 192;
    rl_ps1_set_now(m, g_now);
    rl_ps1_read(m, 0x1F8010C8u, 4, &chcr);
    CHECK_EQ(chcr & 0x01000000u, 0u);
    uint32_t bcr = 0;
    rl_ps1_read(m, 0x1F8010C4u, 4, &bcr);
    CHECK_EQ(bcr, 0x00000001u);
    g_now = start + 255;
    rl_ps1_set_now(m, g_now);
    rd16(m, STATX);
    CHECK(memcmp(rl_ps1_spu_ram(m) + 0x2000, TEXT, 16) != 0);
    g_now = start + 256;
    rl_ps1_set_now(m, g_now);
    rd16(m, STATX);
    CHECK(memcmp(rl_ps1_spu_ram(m) + 0x2000, TEXT, 16) == 0);
    rl_ps1_destroy(m);
}

/** With a scheduler, the step that writes the FIFO raises IRQ9 at its cycle with no SPU access after it. */
TEST(spu_irq9_comes_at_its_step_without_an_access)
{
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k);
    rl_ps1_attach(m, s, k);
    wr16(m, IRQA, 0x1000 / 8);
    wr16(m, ATTR, 0x8040);
    rl_sched_stall(k, 768);
    rl_sched_run(k);
    wr16(m, TSA, 0x1000 / 8);
    wr16(m, FIFO, 0x1234);
    wr16(m, ATTR, 0x8050);
    rl_sched_stall(k, 767 + 32);
    rl_sched_run(k);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, 0u);
    rl_sched_stall(k, 1);
    rl_sched_run(k);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, RL_PS1_IRQ_SPU);
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
}

TEST(spu_byte_writes_follow_the_16_bit_bus)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    wr16(m, 0x1F801C00u, 0x1111);
    rl_ps1_write(m, 0x1F801C01u, 1, 0x22);
    CHECK_EQ(rd16(m, 0x1F801C00u), 0x1111u);
    rl_ps1_write(m, 0x1F801C00u, 1, 0x12345678u);
    CHECK_EQ(rd16(m, 0x1F801C00u), 0x5678u);
    rl_ps1_write(m, 0x1F801C04u, 4, 0xBBBBAAAAu);
    CHECK_EQ(rd16(m, 0x1F801C04u), 0xAAAAu);
    CHECK_EQ(rd16(m, 0x1F801C06u), 0xBBBBu);
    uint32_t b = 0;
    rl_ps1_read(m, 0x1F801C07u, 1, &b);
    CHECK_EQ(b, 0xBBu);
    rl_ps1_destroy(m);
}
