/** @file test_sdio.c
 * @brief Hardware-visible offline SDIO enumeration and DSP host port transfers without executing any firmware.
 */
#include "ndst.h"
#include "nds_int.h"

#include <string.h>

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

static ndst *selected_sdio(void)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
    for (unsigned i = 0; i < sizeof enable / sizeof enable[0]; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    return t;
}

TEST(dsi_sdio_cmd52_r5_reports_live_data_lines_and_raw_readback)
{
    ndst *t = selected_sdio();
    const uint32_t cccr7 = 7u << 9;
    CHECK_EQ(io_command(t, 52, 0x800000FFu | cccr7), 0x10FFu);
    CHECK_EQ(io_command(t, 52, 0x880000FFu | cccr7), 0x1083u);
    CHECK_EQ(io_command(t, 52, 0x04000100u | cccr7), 0x1083u);
    CHECK_EQ(io_command(t, 52, 0x20000000u | cccr7), 0x1200u);
    io_command(t, 53, (1u << 26) | (0x1100u << 9) | 4u);
    CHECK_EQ(io_command(t, 52, cccr7), 0x2083u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0420u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0271u);
    CHECK_EQ(io_command(t, 52, cccr7), 0x1083u);
}

TEST(dsi_sdio_cmd53_r5_reports_transfer_for_byte_and_block_operations)
{
    ndst *t = selected_sdio();
    const uint32_t size = 0x10u << 9;
    CHECK_EQ(io_command(t, 53, 0x84000002u | size), 0x2000u);
    w7(t, SDIO + 0x30, 2, 4);
    CHECK_EQ(io_command(t, 52, size), 0x1004u);
    CHECK_EQ(io_command(t, 52, 0x11u << 9), 0x1000u);
    CHECK_EQ(io_command(t, 53, (1u << 27) | (0x1100u << 9) | 2u), 0x2000u);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x2020u);
    CHECK_EQ(io_command(t, 53, (1u << 26) | (0x1FFFEu << 9) | 4u), 0x1100u);
    CHECK_EQ(io_command(t, 53, (1u << 26) | (0x1100u << 9)), 0x2000u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0420u);
    for (unsigned i = 1; i < 256; i++)
        r7(t, SDIO + 0x30, 2);
    CHECK(r7(t, SDIO + 0x1C, 4) & 4u);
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
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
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
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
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
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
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
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x2000u);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x420);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 0);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x271);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0);

    w7(t, SDIO + 0x08, 2, 0);
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x2000u);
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
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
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
    CHECK_EQ(io_command(t, 0x3C35, stream), 0x2000u);
    CHECK_EQ(r7(t, 0x02000000, 4), 0x02710420u);
    CHECK_EQ(r7(t, 0x02000004, 4), 0x02210200u);
    CHECK_EQ(r7(t, SDIO + 0x108, 2), 1);
    CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
}

static uint32_t direct(ndst *t, unsigned fn, unsigned addr, bool write, uint8_t value)
{
    return io_command(t, 0x0434, (write ? 0x88000000u : 0) | (fn << 28) | (addr << 9) | value);
}

TEST(dsi_sdio_four_bit_interrupts_only_at_allowed_block_gaps)
{
    static const struct {
        unsigned length;
        bool block, allow_gap;
    } cases[] = {{4, false, true}, {1, true, true}, {2, true, false}, {2, true, true}, {0, true, true}};
    for (unsigned j = 0; j < sizeof cases / sizeof cases[0]; j++) {
        ndst *t = ports();
        static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
        for (unsigned i = 0; i < sizeof enable / sizeof enable[0]; i++) {
            w7(t, I2C, 2, enable[i]);
            ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
        }
        w7(t, SDIO + 0x24, 2, 0x100);
        io_command(t, 3, 0);
        io_command(t, 7, 1u << 16);
        direct(t, 0, 2, true, 2);
        direct(t, 0, 7, true, 0x82);
        direct(t, 0, 8, true, cases[j].allow_gap ? 0x20 : 0);
        direct(t, 0, 0x10, true, 4);
        direct(t, 1, 0x41B, true, 0x10);
        direct(t, 1, 0x418, true, 0x10);
        direct(t, 0, 4, true, 3);
        CHECK_EQ(direct(t, 0, 5, false, 0) & 255, 2);
        w7(t, SDIO + 0x38, 2, 0xC006);
        w7(t, SDIO + 0x08, 4, 0x00020100);
        CHECK_EQ(io_command(t, 0x0C35, (cases[j].block ? 1u << 27 : 0) | (0x10u << 9) | cases[j].length),
                 0x2000);
        w7(t, SDIO + 0x34, 2, 1);
        const uint32_t irq = 0x0400021C;
        const uint32_t data1 = 1u << 11;
        CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
        CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0404);
        CHECK_EQ(r7(t, irq, 4) & data1, 0);
        CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0404);
        if (cases[j].block && cases[j].length != 1) {
            CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 0);
            CHECK_EQ(r7(t, irq, 4) & data1, cases[j].allow_gap ? data1 : 0);
            w7(t, SDIO + 0x36, 2, 0);
            w7(t, irq, 4, data1);
            CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0404);
            CHECK_EQ(r7(t, irq, 4) & data1, 0);
            CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0404);
        }
        CHECK_EQ(r7(t, SDIO + 0x1C, 4) & 4, 4);
        CHECK_EQ(r7(t, irq, 4) & data1, data1);
    }
}

TEST(dsi_sdio_data1_mailbox_is_independent_from_host_irq)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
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

static unsigned read_function(ndst *t, unsigned fn, unsigned address)
{
    return direct(t, fn, address, false, 0) & 255;
}

TEST(dsi_sdio_ar6002_function_zero_registers_and_cis)
{
    ndst *t = ports();
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
    for (unsigned i = 0; i < sizeof enable / sizeof enable[0]; ++i) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
        CHECK(r7(t, I2C, 2) & 0x1000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    static const struct {
        uint16_t addr;
        uint8_t before, input, after;
    } registers[] = {
        {0x000, 0x11, 0xFF, 0x11}, {0x001, 0, 0xFF, 0},
        {0x002, 0, 0xFF, 2}, {0x003, 2, 0, 2},
        {0x004, 0, 0xFF, 3}, {0x005, 0, 0xFF, 0},
        {0x007, 0x80, 0xFC, 0x80}, {0x007, 0x80, 2, 2},
        {0x008, 0x17, 0xFF, 0x37}, {0x008, 0x37, 0, 0x17},
        {0x009, 0, 0xFF, 0}, {0x00A, 0x10, 0xFF, 0x10}, {0x00B, 0, 0xFF, 0},
        {0x00C, 0, 0xFF, 0}, {0x00F, 0, 0xFF, 0},
        {0x010, 0, 0x00, 0}, {0x011, 0, 8, 8},
        {0x012, 3, 0, 1}, {0x012, 1, 0xFF, 3},
        {0x013, 0, 0xFF, 0}, {0x014, 0, 0xFF, 0}, {0x016, 0, 0xFF, 0},
        {0x100, 0, 0x80, 0}, {0x101, 0, 0xFF, 0}, {0x102, 0, 0xFF, 0},
        {0x109, 0, 0xFF, 0}, {0x10A, 0x11, 0xFF, 0x11}, {0x10B, 0, 0xFF, 0},
        {0x10C, 0, 0xFF, 0}, {0x10F, 0, 0xFF, 0},
        {0x110, 0x80, 0, 0}, {0x111, 0, 8, 8}, {0x210, 0, 8, 0}, {0x710, 0, 8, 0},
    };
    for (size_t i = 0; i < sizeof registers / sizeof registers[0]; ++i) {
        CHECK_EQ(read_function(t, 0, registers[i].addr), registers[i].before);
        CHECK_EQ(direct(t, 0, registers[i].addr, true, registers[i].input) & 255, registers[i].after);
        CHECK_EQ(read_function(t, 0, registers[i].addr), registers[i].after);
    }
    static const struct {
        uint16_t off;
        uint8_t expected;
    } tuples[] = {
        {0x000, 1}, {0x005, 0x20}, {0x007, 0x71}, {0x00B, 0x21}, {0x00F, 0x22},
        {0x013, 8}, {0x014, 0x32}, {0x015, 0x1A}, {0x01C, 0x1B}, {0x026, 0x14},
        {0x028, 0xFF}, {0x044, 0xFF}, {0x045, 0},
        {0x100, 0x20}, {0x102, 0x71}, {0x10A, 0x22}, {0x10B, 0x2A}, {0x10C, 1},
        {0x119, 8}, {0x11C, 0xFF}, {0x11D, 0x80}, {0x122, 1}, {0x123, 0x0A},
        {0x12F, 1}, {0x135, 1}, {0x136, 0x80}, {0x139, 0x81}, {0x13C, 0x82},
        {0x13E, 0xDF}, {0x13F, 0xFF}, {0x140, 1}, {0x141, 0},
    };
    for (size_t i = 0; i < sizeof tuples / sizeof tuples[0]; ++i) {
        CHECK_EQ(read_function(t, 0, 0x1000 + tuples[i].off), tuples[i].expected);
        CHECK_EQ(read_function(t, 0, 0x1200 + tuples[i].off), tuples[i].expected);
        CHECK_EQ(read_function(t, 1, 0x600 + tuples[i].off), tuples[i].expected);
    }
    direct(t, 1, 0x418, true, 0x10);
    direct(t, 1, 0x41B, true, 0x10);
    io_command(t, 0x1C35, (1u << 26) | (0x1000u << 9) | 4);
    w7(t, SDIO + 0x34, 2, 1);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
    direct(t, 0, 8, true, 0x20);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x0301);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 0);
    CHECK_EQ(r7(t, SDIO + 0x30, 2), 0x01D9);
    CHECK_EQ(r7(t, SDIO + 0x36, 2) & 1, 1);
    direct(t, 0, 0x006, true, 8);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    CHECK_EQ(read_function(t, 0, 2), 0);
    CHECK_EQ(read_function(t, 0, 3), 0);
    CHECK_EQ(read_function(t, 0, 4), 0);
    CHECK_EQ(read_function(t, 0, 8), 0x17);
    CHECK_EQ(read_function(t, 0, 0x11), 0);
    CHECK_EQ(read_function(t, 0, 0x110), 0x80);
    CHECK_EQ(read_function(t, 0, 0x111), 0);
}

static void radio_send(ndst *t, const uint8_t *bytes, unsigned count)
{
    unsigned start = 0x1000 - count;
    io_command(t, 0x0C35, 0x94000000u | (start << 9) | count);
    for (unsigned i = 0; i < count - 2; i += 2) {
        unsigned word = bytes[i] | (unsigned)bytes[i + 1] << 8;
        w7(t, SDIO + 0x30, 2, word);
    }
    CHECK_EQ(read_function(t, 1, 0x405), 0);
    w7(t, SDIO + 0x30, 2, bytes[count - 2] | (unsigned)bytes[count - 1] << 8);
}

static void radio_receive(ndst *t, const uint8_t *expected, unsigned len)
{
    CHECK_EQ(read_function(t, 1, 0x405), 1);
    CHECK_EQ(read_function(t, 0, 5), 2);
    for (unsigned repeat = 0; repeat < 2; ++repeat)
        for (unsigned i = 0; i < 4; ++i)
            CHECK_EQ(read_function(t, 1, 0x408 + i), expected[i]);
    io_command(t, 0x1C35, 0x14000080u | (0xF80u << 9));
    for (unsigned i = 0; i < 128; i += 2) {
        unsigned low = i < len ? expected[i] : 0;
        unsigned high = i + 1 < len ? expected[i + 1] : 0;
        CHECK_EQ(r7(t, SDIO + 0x30, 2), low | high << 8);
    }
    CHECK_EQ(read_function(t, 0, 5), 0);
    CHECK_EQ(read_function(t, 1, 0x405), 0);
}

static uint8_t calibration_byte(ndst *t, bool hold, uint8_t value)
{
    w7(t, 0x040001C0u, 2, hold ? 0x8900 : 0x8100);
    w7(t, 0x040001C2u, 2, value);
    ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 140);
    return (uint8_t)r7(t, 0x040001C2u, 2);
}

static void calibration_address(ndst *t, uint8_t command)
{
    calibration_byte(t, true, command);
    calibration_byte(t, true, 0);
    calibration_byte(t, true, 0);
    calibration_byte(t, true, 0x36);
}

typedef struct wifi_test_link {
    unsigned sent, reset;
    uint8_t frame[RL_NDS_WIFI_FRAME_MIN];
} wifi_test_link;

static void wifi_test_send(void *user, const uint8_t *frame, size_t size)
{
    wifi_test_link *link = user;
    CHECK_EQ(size, sizeof link->frame);
    memcpy(link->frame, frame, size);
    ++link->sent;
}

static void wifi_test_reset(void *user)
{
    wifi_test_link *link = user;
    ++link->reset;
}

static void offline_htc_wmi_session(bool replace_mac, bool test_transport)
{
    ndst *t = ports();
    static const uint8_t generated[] = {0x00, 0x09, 0xBF, 0x52, 0x4C, 0x46};
    static const uint8_t alternate[] = {0x02, 0x16, 0x37, 0x84, 0xA5, 0xD9};
    if (replace_mac) {
        calibration_byte(t, false, 6);
        calibration_address(t, 0x0A);
        for (unsigned i = 0; i < sizeof alternate; ++i)
            calibration_byte(t, i + 1 < sizeof alternate, alternate[i]);
    }
    uint8_t mac[6];
    calibration_address(t, 3);
    for (unsigned i = 0; i < sizeof mac; ++i)
        mac[i] = calibration_byte(t, i + 1 < sizeof mac, 0);
    CHECK_EQ(memcmp(mac, replace_mac ? alternate : generated, sizeof mac), 0);
    static const uint16_t enable[] = {0x824A, 0x8030, 0x8110};
    for (unsigned i = 0; i < 3; i++) {
        w7(t, I2C, 2, enable[i]);
        ndst_both(t, rl_sched_now(t->k[RL_NDS_ARM7]) + 2000);
        CHECK(r7(t, I2C, 2) & 0x1000);
    }
    w7(t, SDIO + 0x24, 2, 0x100);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    direct(t, 0, 2, true, 2);
    direct(t, 0, 4, true, 3);
    direct(t, 1, 0x418, true, 0x11);
    direct(t, 1, 0x41B, true, 0x10);
    CHECK_EQ(read_function(t, 1, 0x424), 1);
    CHECK_EQ(read_function(t, 1, 0x403), 0x10);
    CHECK_EQ(read_function(t, 0, 5), 2);
    CHECK_EQ(read_function(t, 1, 0x451), 0);
    CHECK_EQ(read_function(t, 1, 0x450), 1);
    CHECK_EQ(read_function(t, 1, 0x450), 0);
    CHECK_EQ(read_function(t, 0, 5), 0);
    static const uint8_t done[4] = {1};
    radio_send(t, done, sizeof done);
    static const uint8_t ready[] = {0, 0, 8, 0, 0, 0, 1, 0, 8, 0, 128, 0, 6, 0};
    radio_receive(t, ready, sizeof ready);
    struct {
        uint8_t request[128];
        uint8_t reply[22];
    } packets[] = {
        {{0, 0, 8, 0, 0, 0, 2, 0, 0, 1, [127] = 0xA5}, {0, 0, 10, 0, 0, 0, 3, 0, 0, 1, 0, 1, 122}},
        {{0, 0, 8, 0, 0, 0, 2, 0, 1, 1}, {0, 0, 10, 0, 0, 0, 3, 0, 1, 1, 0, 2, 122}},
        {{0, 0, 8, 0, 0, 0, 2, 0, 5, 1}, {0, 0, 10, 0, 0, 0, 3, 0, 5, 1, 1, 0, 122}},
        {{0, 0, 2, 0, 0, 0, 4}, {1, 0, 14, 0, 0, 0, 1, 0x10, 0, 0, 0, 0, 0, 0, 2}},
        {{1, 1, 2, 0, 0, 0, 0x0E}, {1, 2, 10, 0, 4, 0, 0x0E, 0, 0, 1, 0x6C, 9, 1, 2, 1, 1}},
        {{1, 0, 20, 0, 0, 0, 7}, {1, 0, 6, 0, 0, 0, 0x0A, 0x10}},
    };
    memcpy(packets[3].reply + 8, mac, sizeof mac);
    for (unsigned i = 0; i < sizeof packets / sizeof packets[0]; ++i) {
        radio_send(t, packets[i].request, sizeof packets[i].request);
        radio_receive(t, packets[i].reply, 6u + packets[i].reply[2]);
    }
    wifi_test_link link = {0};
    if (test_transport) {
        uint64_t now = rl_sched_now(t->k[RL_NDS_ARM7]);
        uint8_t frame[6 + RL_NDS_WIFI_FRAME_MIN] = {2, 0, RL_NDS_WIFI_FRAME_MIN, 0, 0, 0,
                                                   0, 0, 2, 0x17, 0xA3, 0x51, 0x97, 0x28};
        CHECK(!rl_nds_dsi_wifi_receive(t->m, frame + 6, sizeof link.frame, now));
        rl_nds_dsi_wifi_set_link(t->m, wifi_test_send, wifi_test_reset, &link);
        radio_send(t, frame, sizeof frame);
        CHECK_EQ(link.sent, 1u);
        CHECK_EQ(memcmp(frame + 6, link.frame, sizeof link.frame), 0);
        for (unsigned i = 0; i < 32; ++i)
            CHECK(rl_nds_dsi_wifi_receive(t->m, link.frame, sizeof link.frame, now));
        CHECK(!rl_nds_dsi_wifi_receive(t->m, link.frame, sizeof link.frame, now));
        CHECK_EQ(read_function(t, 1, 0x405), 1);
        CHECK_EQ(read_function(t, 1, 0x408), 2);
        CHECK_EQ(read_function(t, 1, 0x40A), sizeof link.frame);
    }
    direct(t, 0, 6, true, 8);
    io_command(t, 3, 0);
    io_command(t, 7, 1u << 16);
    direct(t, 0, 2, true, 2);
    CHECK_EQ(read_function(t, 1, 0x424), 1);
    CHECK_EQ(read_function(t, 1, 0x405), 0);
    if (test_transport) {
        CHECK_EQ(link.reset, 1u);
        CHECK(!rl_nds_dsi_wifi_receive(t->m, link.frame, sizeof link.frame, rl_sched_now(t->k[RL_NDS_ARM7])));
        rl_nds_dsi_wifi_set_link(t->m, NULL, NULL, NULL);
    }
}

TEST(dsi_sdio_offline_htc_wmi_session)
{
    offline_htc_wmi_session(false, false);
}

TEST(dsi_sdio_wmi_ready_uses_the_guest_spi_mac_without_reordering)
{
    offline_htc_wmi_session(true, false);
}

TEST(dsi_wifi_mailbox_bounds_ingress_and_reset_clears_pending_frames)
{
    offline_htc_wmi_session(false, true);
}
