/** @file test_sdio.c
 * @brief Hardware-visible offline SDIO enumeration and DSP host port transfers without executing any firmware.
 */
#include "ndst.h"
#include "nds_int.h"

#define SDIO 0x04004A00u
#define I2C 0x04004500u

static ndst *ports(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

static uint32_t io_command(ndst *t, uint16_t command, uint32_t arg)
{
    w7(t, SDIO + 0x1C, 4, 0);
    w7(t, SDIO + 4, 4, arg);
    w7(t, SDIO, 2, command);
    ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 20000);
    return r7(t, SDIO + 12, 4);
}

TEST(dsi_sdio_host_irq_mask_ignores_reserved_bits_and_preserves_other_lanes)
{
    ndst *t = ports();
    const uint32_t mask = SDIO + 0x20;
    const uint32_t stat = SDIO + 0x1C;
    const uint32_t if2 = 0x0400021Cu;
    const uint32_t timeout = 1u << 22;
    CHECK_EQ(r7(t, mask, 4), 0x8B7F031Du);
    w7(t, mask, 4, UINT32_MAX);
    CHECK_EQ(r7(t, mask, 4), 0x8B7F031Du);
    w7(t, SDIO, 2, 5);
    CHECK(r7(t, stat, 4) & timeout);
    CHECK_EQ(r7(t, if2, 4) & 0xC00u, 0);
    w7(t, mask + 2, 1, 0xBF);
    CHECK_EQ(r7(t, mask, 4), 0x8B3F031Du);
    CHECK_EQ(r7(t, if2, 4) & 0xC00u, 0x400);
    w7(t, stat + 2, 1, 0xBF);
    w7(t, if2, 4, 0x400);
    CHECK_EQ(r7(t, stat, 4) & timeout, 0);
    CHECK_EQ(r7(t, if2, 4) & 0xC00u, 0);
}

TEST(dsi_sdio_clock_masks_reserved_bits_and_freezes_invalid_dividers)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < sizeof enable / sizeof enable[0]; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
    }
    const uint32_t clock = SDIO + 0x24;
    const uint32_t stat = SDIO + 0x1C;
    const uint32_t result_mask = (1u << 22) | 1u;
    w7(t, clock, 2, 0xF903);
    CHECK_EQ(r7(t, clock, 2), 0x103u);
    CHECK_EQ(io_command(t, 5, 0x00FF8000), 0);
    CHECK_EQ(r7(t, stat, 4) & result_mask, 1u << 22);
    for (unsigned div = 1; div <= 0x80; div <<= 1) {
        w7(t, clock, 1, div);
        CHECK_EQ(r7(t, clock, 2), 0x100u | div);
        CHECK_EQ(io_command(t, 5, 0x00FF8000) >> 28, 9);
        CHECK_EQ(r7(t, stat, 4) & result_mask, 1);
    }
}

TEST(dsi_sdio_no_radio_before_power_then_cmd5_and_cmd52)
{
    ndst *t = ports();
    w7(t, SDIO + 0x24, 2, 0x100);
    CHECK_EQ(io_command(t, 5, 0), 0);
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
        CHECK(r7(t, I2C, 2) & 0x1000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    CHECK_EQ(io_command(t, 5, 0x00FF8000) >> 28, 9);
    CHECK_EQ(io_command(t, 3, 0) >> 16, 1);
    io_command(t, 7, 1u << 16);
    CHECK_EQ(r7(t, SDIO + 2, 2), 0x100);
    CHECK_EQ(io_command(t, 52, 3u << 9) & 2, 0);
    CHECK_EQ(io_command(t, 52, 0x88000402) & 255, 2);
    CHECK_EQ(io_command(t, 52, 3u << 9) & 2, 2);
    CHECK_EQ(io_command(t, 52, 0x20000000) & 0x200, 0x200);
    CHECK_EQ(io_command(t, 52, 0x10Au << 9) & 255, 0x11);
    CHECK_EQ(io_command(t, 52, 0x110u << 9) & 255, 128);
    w7(t, SDIO + 2, 2, 0x40A);
    CHECK_EQ(r7(t, SDIO + 2, 2), 0x10A);
    w7(t, SDIO + 2, 2, 0);
    CHECK_EQ(io_command(t, 52, 0x88022004) & 255, 4);
    CHECK_EQ(io_command(t, 52, 0x110u << 9) & 255, 4);
    w7(t, SDIO + 0x20, 4, ~1u);
    io_command(t, 53, (1u << 26) | (0x1100u << 9) | 4);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x420);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x271);
    CHECK(r7(t, 0x0400021C, 4) & (1u << 10));
    w7(t, SDIO + 0xD8, 2, 2);
    w7(t, SDIO + 0x100, 2, 2);
    w7(t, 0x04004104, 4, SDIO + 0x10C);
    w7(t, 0x04004108, 4, 0x02000000);
    w7(t, 0x0400410C, 4, 1);
    w7(t, 0x04004110, 4, 1);
    w7(t, 0x0400411C, 4, 0x89004000u);
    io_command(t, 53, (1u << 26) | (0x1100u << 9) | 4);
    CHECK_EQ(r7(t, 0x02000000, 4), 0x02710420);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 19));
    CHECK_EQ(r7(t, SDIO + 2, 2), 0);
}

TEST(dsi_sdio_cmd53_infinite_blocks_stop_on_host_count)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    io_command(t, 52, 0x88000002u | (0x10u << 9));
    w7(t, SDIO + 0x26, 2, 2);
    w7(t, SDIO + 0x0A, 2, 2);
    w7(t, SDIO + 0x08, 2, 0x100);
    const uint32_t stream = (1u << 27) | (1u << 26) | (0x1100u << 9);
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x1000u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x420);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 0);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x271);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0);

    w7(t, SDIO + 0x08, 2, 0);
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x1000u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x420);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x271);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x200);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 0);
    w7(t, SDIO + 0x08, 2, 1);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0);

    io_command(t, 53, 0x80000000u | (6u << 9) | 1);
    w7(t, SDIO + 0x30, 2, 8);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & (1u << 25), 0);
    CHECK_EQ(t->m->dd.sdio.remaining, 0);
}

TEST(dsi_sdio_cmd53_rearms_ndma_for_each_block)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    io_command(t, 52, 0x88000004u | (0x10u << 9));
    w7(t, SDIO + 0x26, 2, 4);
    w7(t, SDIO + 0x0A, 2, 2);
    w7(t, SDIO + 0x08, 2, 0x100);
    w7(t, SDIO + 0xD8, 2, 2);
    w7(t, SDIO + 0x100, 2, 2);
    w7(t, SDIO + 0x104, 2, 4);
    w7(t, SDIO + 0x108, 2, 2);
    w7(t, 0x04004104, 4, SDIO + 0x10C);
    w7(t, 0x04004108, 4, 0x02000000);
    w7(t, 0x0400410C, 4, 2);
    w7(t, 0x04004110, 4, 1);
    w7(t, 0x0400411C, 4, 0x89004000u);
    const uint32_t stream = (1u << 27) | (1u << 26) | (0x1100u << 9);
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x1000u);
    CHECK_EQ(r7(t, 0x02000000, 4), 0x02710420u);
    CHECK_EQ(r7(t, 0x02000004, 4), 0x02210200u);
    CHECK_EQ(r7(t, SDIO + 0x108, 2), 1);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
}

static uint32_t direct(ndst *t, unsigned fn, unsigned addr, bool write, uint8_t value)
{
    return io_command(t, 0x0434, (write ? 0x88000000u : 0) | (fn << 28) | (addr << 9) | value);
}

TEST(dsi_sdio_data1_mailbox_is_independent_from_host_irq)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x8294, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    CHECK_EQ(direct(t, 0, 2, true, 2) & 255, 2);
    CHECK_EQ(direct(t, 1, 0x418, true, 0x81) & 255, 0x81);
    CHECK_EQ(direct(t, 1, 0x41A, true, 2) & 255, 2);
    CHECK_EQ(direct(t, 0, 4, true, 3) & 255, 3);
    CHECK_EQ(r7(t, SDIO + 0x38, 2), 0xC007);
    w7(t, SDIO + 0x34, 2, 1);
    w7(t, SDIO + 0x38, 2, 0xC006);
    w7(t, SDIO + 0x36, 2, 0xFFFF);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
    CHECK_EQ(r7(t, 0x0400021C, 4) & 0xC00, 0);
    w7(t, SDIO + 2, 2, 0x400);
    CHECK_EQ(direct(t, 1, 0, false, 0) & 0xFF00u, 0x1000);
    CHECK_EQ(direct(t, 1, 0x402, false, 0) & 255, 2);
    CHECK_EQ(direct(t, 0, 5, false, 0) & 255, 2);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
    CHECK_EQ(r7(t, 0x0400021C, 4) & 0xC00, 0);
    w7(t, SDIO + 2, 2, 0);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 1);
    CHECK_EQ(r7(t, 0x0400021C, 4) & 0xC00, 0x800);
    direct(t, 1, 0x402, true, 2);
    CHECK_EQ(direct(t, 0, 5, false, 0) & 255, 0);
    w7(t, SDIO + 0x36, 2, 0);
    w7(t, 0x0400021C, 4, 0x800);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);

    CHECK_EQ(direct(t, 1, 0x450, false, 0) & 0xFFFF, 0x1001);
    CHECK_EQ(direct(t, 1, 0x450, false, 0) & 0xFFFF, 0x1000);
    io_command(t, 0x0C35, 0x94000004u | (0xFCu << 9));
    w7(t, SDIO + 0x30, 2, 8);
    w7(t, SDIO + 0x30, 2, 0);
    CHECK_EQ(direct(t, 1, 0x405, false, 0) & 1, 1);
    CHECK_EQ(direct(t, 1, 0x408, false, 0) & 255, 0xFF);
    CHECK_EQ(direct(t, 0, 5, false, 0) & 255, 2);
    CHECK_EQ(r7(t, 0x0400021C, 4) & 0xC00, 0x800);
    io_command(t, 0x1C35, 0x14000010u | (0xF0u << 9));
    static const uint16_t reply[] = {0xFFFF, 0xFFFF, 12, 0, 0x0188, 0x2000, 2, 0};
    for (unsigned i = 0; i < sizeof reply / sizeof reply[0]; ++i)
        CHECK_EQ(r7(t, SDIO + 0x30, 2), reply[i]);
    CHECK_EQ(direct(t, 0, 5, false, 0) & 255, 0);
    CHECK_EQ(direct(t, 1, 0x450, false, 0) & 0xFFFF, 0x1001);
}
