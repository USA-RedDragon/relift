/**
 * @file sgx_test.c
 * @brief The SuperGrafx: the HuC6202 registers and their mirrors, the
 * per-dot mixing in every priority mode and window region, the window
 * edges at the exact dot, ST0-ST2 and port routing to the two VDCs, the
 * 32 KiB work RAM, the ORed IRQ1, and that a PC Engine keeps its
 * mirrored VDC page and 8 KiB RAM.
 */
#include "machine.h"
#include "runner.h"

#include <relift/mos6502/abi.h>

static pce_machine m;
static uint8_t rom[8 * 0x2000];

#define PAGE 0x1fe000u

static void sgx(void) { pce_machine_power(&m, rom, 8, PCE_MAPPER_PLAIN, PCE_SYSTEM_SUPERGRAFX, 48000); }

static uint16_t bg(unsigned color, unsigned pal) { return (uint16_t)(color | pal << 4 | PCE_VDC_OUT_OPAQUE); }

static uint16_t sp(unsigned color, unsigned pal)
{
    return (uint16_t)(color | pal << 4 | PCE_VDC_OUT_SPRITE | PCE_VDC_OUT_OPAQUE);
}

static uint16_t mix(uint32_t dot, uint16_t a, uint16_t b) { return pce_vpc_mix(&m.vpc, dot, a, b); }

TEST(sgx_vpc_power_state)
{
    sgx();
    CHECK_EQ(m.ram_size, 0x8000);
    CHECK_EQ(m.video.vdc_count, 2);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x08), 0x11);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x09), 0x11);
    for (uint32_t a = 0x0a; a <= 0x0f; a++)
        CHECK_EQ(pce_read(&m, 0, PAGE + a), 0);
}

TEST(sgx_vpc_registers_and_mirrors)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x08, 0xe7);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x08), 0xe7);
    CHECK_EQ(m.vpc.settings[0].enable0, 1);
    CHECK_EQ(m.vpc.settings[0].enable1, 1);
    CHECK_EQ(m.vpc.settings[0].priority, 1);
    CHECK_EQ(m.vpc.settings[1].enable0, 0);
    CHECK_EQ(m.vpc.settings[1].enable1, 1);
    CHECK_EQ(m.vpc.settings[1].priority, 3);
    pce_write(&m, 0, PAGE + 0x29, 0x5a);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x09), 0x5a);
    pce_write(&m, 0, PAGE + 0x0a, 0x34);
    pce_write(&m, 0, PAGE + 0x0b, 0xff);
    CHECK_EQ(m.vpc.window[0], 0x334);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x0a), 0x34);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x0b), 0x03);
    pce_write(&m, 0, PAGE + 0x0c, 0x80);
    pce_write(&m, 0, PAGE + 0x0d, 0x02);
    CHECK_EQ(m.vpc.window[1], 0x280);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x3c0 + 0x0d), 0x02);
    pce_write(&m, 0, PAGE + 0x0e, 0xff);
    CHECK_EQ(m.vpc.select, 1);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x0e), 0);
    pce_write(&m, 0, PAGE + 0x0f, 0xff);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x0f), 0);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x18), 0xff);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x1f), 0xff);
}

TEST(sgx_priority_0_sp0_bg0_sp1_bg1)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0x30);
    CHECK_EQ(mix(0, bg(5, 1), sp(6, 2)), bg(5, 1));
    CHECK_EQ(mix(0, sp(5, 1), bg(6, 2)), sp(5, 1));
    CHECK_EQ(mix(0, sp(5, 1), sp(6, 2)), sp(5, 1));
    CHECK_EQ(mix(0, 0, sp(6, 2)), sp(6, 2));
    CHECK_EQ(mix(0, 0, bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(0, 0, 0), 0);
}

TEST(sgx_priority_1_sprites_over_backgrounds)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0x70);
    CHECK_EQ(mix(0, bg(5, 1), sp(6, 2)), sp(6, 2));
    CHECK_EQ(mix(0, sp(5, 1), sp(6, 2)), sp(5, 1));
    CHECK_EQ(mix(0, bg(5, 1), bg(6, 2)), bg(5, 1));
    CHECK_EQ(mix(0, 0, bg(6, 2)), bg(6, 2));
}

TEST(sgx_priority_2_bg0_sp1_bg1_sp0)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0xb0);
    CHECK_EQ(mix(0, bg(5, 1), sp(6, 2)), bg(5, 1));
    CHECK_EQ(mix(0, sp(5, 1), sp(6, 2)), sp(6, 2));
    CHECK_EQ(mix(0, sp(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(0, sp(5, 1), 0), sp(5, 1));
}

TEST(sgx_priority_3_is_priority_0)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0xf0);
    CHECK_EQ(mix(0, bg(5, 1), sp(6, 2)), bg(5, 1));
    CHECK_EQ(mix(0, 0, sp(6, 2)), sp(6, 2));
}

TEST(sgx_transparency_and_enables)
{
    sgx();
    CHECK_EQ(mix(0, 0, bg(6, 2)), 0);
    CHECK_EQ(mix(0, bg(5, 1), bg(6, 2)), bg(5, 1));
    pce_write(&m, 0, PAGE + 0x09, 0x20);
    CHECK_EQ(mix(0, sp(5, 1), bg(6, 2)), bg(6, 2));
    pce_write(&m, 0, PAGE + 0x09, 0x00);
    CHECK_EQ(mix(0, sp(5, 1), bg(6, 2)), 0);
    pce_write(&m, 0, PAGE + 0x09, 0x30);
    CHECK_EQ(mix(0, (uint16_t)(0x10u | PCE_VDC_OUT_OPAQUE), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(0, (uint16_t)(0x100u | PCE_VDC_OUT_BLANK), (uint16_t)(0x100u | PCE_VDC_OUT_BLANK)), 0);
}

TEST(sgx_window_1_edge_at_exact_dot)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0x12);
    pce_write(&m, 0, PAGE + 0x0a, 64 + 100);
    CHECK_EQ(mix(0, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(200, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(201, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(202, bg(5, 1), bg(6, 2)), bg(5, 1));
    CHECK_EQ(mix(1360, bg(5, 1), bg(6, 2)), bg(5, 1));
}

TEST(sgx_window_2_and_both_windows)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x08, 0x20);
    pce_write(&m, 0, PAGE + 0x09, 0x10);
    pce_write(&m, 0, PAGE + 0x0c, 64 + 10);
    CHECK_EQ(mix(21, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(22, bg(5, 1), bg(6, 2)), bg(5, 1));
    pce_write(&m, 0, PAGE + 0x08, 0x02);
    pce_write(&m, 0, PAGE + 0x0a, 0x00);
    pce_write(&m, 0, PAGE + 0x0b, 0x01);
    CHECK_EQ(mix(21, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(22, bg(5, 1), sp(6, 2)), 0);
}

TEST(sgx_window_below_64_never_covers)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x09, 0x12);
    pce_write(&m, 0, PAGE + 0x0a, 63);
    CHECK_EQ(mix(0, bg(5, 1), bg(6, 2)), bg(5, 1));
    pce_write(&m, 0, PAGE + 0x0a, 64);
    CHECK_EQ(mix(0, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(1, bg(5, 1), bg(6, 2)), bg(6, 2));
    CHECK_EQ(mix(2, bg(5, 1), bg(6, 2)), bg(5, 1));
}

TEST(sgx_ports_reach_each_vdc)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x10, 0x00);
    pce_write(&m, 0, PAGE + 0x12, 0x34);
    pce_write(&m, 0, PAGE + 0x13, 0x12);
    CHECK_EQ(m.vdc1.addr_write, 0x1234);
    CHECK_EQ(m.vdc0.addr_write, 0);
    pce_write(&m, 0, PAGE + 0x04, 0x07);
    CHECK_EQ(m.vdc0.reg, 7);
    CHECK_EQ(m.vdc1.reg, 0);
    pce_write(&m, 0, PAGE + 0x14, 0x09);
    CHECK_EQ(m.vdc1.reg, 9);
    CHECK_EQ(m.vdc0.reg, 7);
    m.vdc1.irq_pending = PCE_VDC_SR_VD;
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x00), 0);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x10), PCE_VDC_SR_VD);
    CHECK_EQ(m.vdc1.irq_pending, 0);
}

TEST(sgx_st_follows_vdc_select)
{
    sgx();
    pce_store(&m, 0, 0, 0x05);
    CHECK_EQ(m.vdc0.reg, 5);
    CHECK_EQ(m.vdc1.reg, 0);
    pce_write(&m, 0, PAGE + 0x0e, 0x01);
    pce_store(&m, 0, 0, 0x00);
    pce_store(&m, 0, 1, 0x78);
    pce_store(&m, 0, 2, 0x56);
    CHECK_EQ(m.vdc1.reg, 0);
    CHECK_EQ(m.vdc1.addr_write, 0x5678);
    CHECK_EQ(m.vdc0.reg, 5);
    CHECK_EQ(m.vdc0.addr_write, 0);
    pce_write(&m, 0, PAGE + 0x0e, 0x02);
    pce_store(&m, 0, 0, 0x06);
    CHECK_EQ(m.vdc0.reg, 6);
}

TEST(sgx_work_ram_32k_unmirrored)
{
    sgx();
    pce_write(&m, 0, 0x1f0010, 0x5a);
    pce_write(&m, 0, 0x1f2010, 0xa5);
    pce_write(&m, 0, 0x1f4010, 0x3c);
    pce_write(&m, 0, 0x1f7fff, 0x77);
    CHECK_EQ(pce_read(&m, 0, 0x1f0010), 0x5a);
    CHECK_EQ(pce_read(&m, 0, 0x1f2010), 0xa5);
    CHECK_EQ(pce_read(&m, 0, 0x1f4010), 0x3c);
    CHECK_EQ(pce_read(&m, 0, 0x1f6010), 0x00);
    CHECK_EQ(pce_read(&m, 0, 0x1f7fff), 0x77);
    CHECK_EQ(pce_read(&m, 0, 0x1f1fff), 0x00);
    CHECK_EQ(pce_read(&m, 0, 0x1f8000), 0xff);
}

TEST(sgx_irq1_is_either_vdc)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x10, 0x05);
    pce_write(&m, 0, PAGE + 0x12, 0x08);
    uint64_t t = 260u * PCE_LINE_CLOCKS;
    CHECK_EQ(pce_pending(&m, t), RL_MOS6502_PEND_IRQ);
    CHECK_EQ(pce_vdc_irq(&m.vdc0), 0);
    CHECK_EQ(pce_read(&m, t, PAGE + 0x1403) & 2, 2);
    CHECK_EQ(pce_read(&m, t, PAGE + 0x10) & PCE_VDC_SR_VD, PCE_VDC_SR_VD);
    CHECK_EQ(pce_pending(&m, t), 0);
    m.vdc0.irq_pending = PCE_VDC_SR_RR;
    CHECK_EQ(pce_pending(&m, t), RL_MOS6502_PEND_IRQ);
}

TEST(sgx_second_vdc_runs_on_the_same_timing)
{
    sgx();
    pce_write(&m, 0, PAGE + 0x00, 0x05);
    pce_write(&m, 0, PAGE + 0x02, 0x08);
    pce_write(&m, 0, PAGE + 0x10, 0x05);
    pce_write(&m, 0, PAGE + 0x12, 0x08);
    uint64_t t = 260u * PCE_LINE_CLOCKS;
    pce_machine_run(&m, t);
    CHECK_EQ(m.vdc0.irq_pending & PCE_VDC_SR_VD, m.vdc1.irq_pending & PCE_VDC_SR_VD);
    CHECK_EQ(m.vdc1.irq_pending & PCE_VDC_SR_VD, PCE_VDC_SR_VD);
}

TEST(pce_mode_has_no_vpc)
{
    pce_machine_power(&m, rom, 8, PCE_MAPPER_PLAIN, PCE_SYSTEM_PCE, 48000);
    CHECK_EQ(m.video.vdc_count, 1);
    CHECK_EQ(m.ram_size, 0x2000);
    pce_write(&m, 0, PAGE + 0x0e, 0x01);
    CHECK_EQ(m.vpc.select, 0);
    pce_write(&m, 0, PAGE + 0x10, 0x07);
    CHECK_EQ(m.vdc0.reg, 7);
    CHECK_EQ(m.vdc1.reg, 0);
    pce_store(&m, 0, 0, 0x09);
    CHECK_EQ(m.vdc0.reg, 9);
    CHECK_EQ(m.vdc1.reg, 0);
    pce_write(&m, 0, PAGE + 0x08, 0x13);
    CHECK_EQ(m.vdc0.reg, 0x13);
    CHECK_EQ(pce_read(&m, 0, PAGE + 0x18) == 0xff, 0);
    pce_write(&m, 0, 0x1f0010, 0x5a);
    CHECK_EQ(pce_read(&m, 0, 0x1f6010), 0x5a);
}

TEST(pce_reset_is_pce_power)
{
    pce_machine_reset(&m, rom, 8, PCE_MAPPER_PLAIN, 48000);
    CHECK_EQ(m.system, PCE_SYSTEM_PCE);
    CHECK_EQ(m.video.vdc_count, 1);
}
