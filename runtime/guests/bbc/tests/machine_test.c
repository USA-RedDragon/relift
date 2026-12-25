/**
 * @file machine_test.c
 * @brief The BBC machine layer at its bus API: the memory map and paging of
 * the B, B+ and Master, SHEILA, the 1 MHz stretch, the IRQ and NMI levels, the
 * VSYNC and keyboard lines into the system VIA and the 1770 registers. The
 * ROMs are synthetic patterns written here.
 */
#include "machine.h"
#include "runner.h"

#include <string.h>

static rl_bbc_machine m;
static uint8_t os[RL_BBC_OS_SIZE];
static uint8_t rom_a[RL_BBC_SLOT_SIZE];
static uint8_t rom_b[RL_BBC_SLOT_SIZE];
static uint8_t swr[RL_BBC_SLOT_SIZE];

static void boot(rl_bbc_model model)
{
    for (size_t i = 0; i < sizeof os; i++)
        os[i] = (uint8_t)(0x40u + (i >> 12));
    memset(rom_a, 0xA1, sizeof rom_a);
    memset(rom_b, 0xB2, sizeof rom_b);
    memset(swr, 0, sizeof swr);
    rl_bbc_config cfg = { model, os, sizeof os, NULL };
    CHECK(rl_bbc_power_on(&m, &cfg));
}

static void wr(uint16_t a, uint8_t v) { rl_bbc_write(&m, a, v, 0); }
static uint8_t rd(uint16_t a) { return rl_bbc_read(&m, a, 0); }

TEST(power_on_rejects_a_wrong_mos_size_and_a_missing_mos)
{
    rl_bbc_config bad = { RL_BBC_B, os, 100, NULL };
    CHECK(!rl_bbc_power_on(&m, &bad));
    rl_bbc_config none = { RL_BBC_B, NULL, 0, NULL };
    CHECK(!rl_bbc_power_on(&m, &none));
}

TEST(model_b_ram_mos_and_sideways_slots)
{
    boot(RL_BBC_B);
    wr(0x1234, 0x56);
    CHECK_EQ(rd(0x1234), 0x56);
    wr(0x7FFF, 0x77);
    CHECK_EQ(rd(0x7FFF), 0x77);
    CHECK_EQ(rd(0x8000), 0xFF);
    CHECK_EQ(rd(0xC000), 0x40);
    CHECK_EQ(rd(0xF000), 0x43);
    wr(0xC000, 0x99);
    CHECK_EQ(rd(0xC000), 0x40);
    rl_bbc_set_rom(&m, 3, rom_a);
    rl_bbc_set_rom(&m, 9, rom_b);
    rl_bbc_set_ram(&m, 5, swr);
    wr(0xFE30, 3);
    CHECK_EQ(rd(0x8000), 0xA1);
    CHECK_EQ(rd(0xBFFF), 0xA1);
    wr(0x8000, 0x11);
    CHECK_EQ(rd(0x8000), 0xA1);
    wr(0xFE30, 9);
    CHECK_EQ(rd(0xA000), 0xB2);
    wr(0xFE30, 0x15);
    wr(0x9000, 0x5A);
    CHECK_EQ(rd(0x9000), 0x5A);
    CHECK_EQ(swr[0x1000], 0x5A);
    wr(0xFE30, 4);
    CHECK_EQ(rd(0x9000), 0xFF);
    CHECK_EQ(rd(0xFE30), 0xFE);
}

TEST(model_b_fred_jim_and_absent_devices_are_open)
{
    boot(RL_BBC_B);
    CHECK_EQ(rd(0xFC00), 0xFF);
    CHECK_EQ(rd(0xFDFF), 0xFF);
    CHECK_EQ(rd(0xFEE0), 0xFE);
    CHECK_EQ(rd(0xFEA0), 0xFE);
    CHECK_EQ(rd(0xFE80), 0xFF);
    CHECK_EQ(rd(0xFE10), 0xFE);
    CHECK(!rl_bbc_model_has_1770(RL_BBC_B));
    CHECK(rl_bbc_model_has_1770(RL_BBC_BPLUS));
    CHECK(rl_bbc_model_has_1770(RL_BBC_MASTER));
}

TEST(acia_stub_reports_transmit_ready_and_adc_reads_centred)
{
    boot(RL_BBC_B);
    CHECK_EQ(rd(0xFE08), 0x02);
    CHECK_EQ(rd(0xFE09), 0x00);
    CHECK_EQ(rd(0xFEC0), 0x40);
    CHECK_EQ(rd(0xFEC1), 0x80);
    CHECK_EQ(rd(0xFEC2), 0x00);
    CHECK_EQ(rd(0xFEC3), 0x00);
    boot(RL_BBC_MASTER);
    CHECK_EQ(rd(0xFE18), 0x40);
    CHECK_EQ(rd(0xFE19), 0x80);
}

TEST(one_mhz_stretch_is_one_cycle_when_aligned_and_two_when_not)
{
    boot(RL_BBC_B);
    CHECK_EQ(rl_bbc_stretch(&m, 0x1000, 4), 0);
    CHECK_EQ(rl_bbc_stretch(&m, 0xC000, 5), 0);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE40, 4), 1);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE40, 5), 2);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE60, 6), 1);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE00, 7), 2);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE08, 8), 1);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFEC0, 9), 2);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFC00, 10), 1);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFD80, 11), 2);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE20, 5), 0);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE30, 5), 0);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE80, 5), 0);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFEE0, 5), 0);
    rl_bbc_read(&m, 0xFE40, 7);
    CHECK_EQ(m.stretch, 2);
    rl_bbc_read(&m, 0x1000, 7);
    CHECK_EQ(m.stretch, 0);
    rl_bbc_write(&m, 0xFE60, 0, 8);
    CHECK_EQ(m.stretch, 1);
}

TEST(model_bplus_paged_ram_and_shadow_follow_the_code_that_runs)
{
    boot(RL_BBC_BPLUS);
    rl_bbc_set_rom(&m, 2, rom_a);
    wr(0xFE30, 2);
    CHECK_EQ(rd(0x8000), 0xA1);
    wr(0xFE30, 0x82);
    wr(0x8000, 0x12);
    wr(0xAFFF, 0x34);
    CHECK_EQ(rd(0x8000), 0x12);
    CHECK_EQ(rd(0xAFFF), 0x34);
    CHECK_EQ(rd(0xB000), 0xA1);
    wr(0xFE30, 2);
    CHECK_EQ(rd(0x8000), 0xA1);
    CHECK_EQ(m.ram[0x8000], 0x12);
    wr(0x4000, 0x21);
    wr(0xFE34, 0x80);
    rl_bbc_set_pc(&m, 0x1000);
    CHECK_EQ(rd(0x4000), 0x21);
    rl_bbc_set_pc(&m, 0xC800);
    CHECK_EQ(rd(0x4000), 0x00);
    wr(0x4000, 0x66);
    CHECK_EQ(m.ram[0xB000 + 0x1000], 0x66);
    CHECK_EQ(m.ram[0x4000], 0x21);
    CHECK_EQ(rd(0x2FFF), m.ram[0x2FFF]);
    rl_bbc_set_pc(&m, 0xE000);
    CHECK_EQ(rd(0x4000), 0x21);
    rl_bbc_set_pc(&m, 0xA100);
    CHECK_EQ(rd(0x4000), 0x21);
    wr(0xFE30, 0x82);
    CHECK_EQ(rd(0x4000), 0x66);
    wr(0xFE34, 0x00);
    CHECK_EQ(rd(0x4000), 0x21);
}

TEST(model_master_andy_hazel_lynne_and_sideways_ram)
{
    boot(RL_BBC_MASTER);
    rl_bbc_set_rom(&m, 9, rom_b);
    wr(0xFE30, 9);
    CHECK_EQ(rd(0x8000), 0xB2);
    wr(0xFE30, 0x89);
    wr(0x8000, 0x31);
    wr(0x8FFF, 0x32);
    CHECK_EQ(rd(0x8000), 0x31);
    CHECK_EQ(rd(0x9000), 0xB2);
    CHECK_EQ(rd(0xFE30), 0x09);
    wr(0xFE30, 5);
    wr(0x8123, 0x7E);
    CHECK_EQ(rd(0x8123), 0x7E);
    CHECK_EQ(m.swram[0x4123], 0x7E);
    wr(0xFE30, 4);
    CHECK_EQ(rd(0x8123), 0x00);
    CHECK_EQ(rd(0xC000), 0x40);
    wr(0xFE34, RL_BBC_ACC_Y);
    CHECK_EQ(rd(0xFE34), RL_BBC_ACC_Y);
    wr(0xC010, 0x44);
    CHECK_EQ(m.ram[0x9010], 0x44);
    CHECK_EQ(rd(0xC010), 0x44);
    CHECK_EQ(rd(0xE000), 0x42);
    wr(0xFE34, 0);
    CHECK_EQ(rd(0xC010), 0x40);
    wr(0x3500, 0x10);
    wr(0xFE34, RL_BBC_ACC_X);
    CHECK_EQ(rd(0x3500), 0x00);
    wr(0x3500, 0x20);
    CHECK_EQ(m.ram[0xB500], 0x20);
    wr(0xFE34, RL_BBC_ACC_E);
    rl_bbc_set_pc(&m, 0x2000);
    CHECK_EQ(rd(0x3500), 0x10);
    rl_bbc_set_pc(&m, 0xD000);
    CHECK_EQ(rd(0x3500), 0x20);
}

TEST(model_master_tst_reads_the_mos_over_io_and_writes_still_reach_io)
{
    boot(RL_BBC_MASTER);
    wr(0xFE34, RL_BBC_ACC_TST);
    CHECK_EQ(rd(0xFE30), os[0x3E30]);
    CHECK_EQ(rd(0xFC10), os[0x3C10]);
    CHECK_EQ(rl_bbc_peek(&m, 0xFD00), os[0x3D00]);
    wr(0xFE30, 3);
    CHECK_EQ(m.romsel, 3);
    wr(0xFE34, 0);
    CHECK_EQ(rd(0xFE30), 3);
    CHECK_EQ(rl_bbc_peek(&m, 0xFE30), 0xFF);
    CHECK_EQ(rl_bbc_peek(&m, 0xFF00), os[0x3F00]);
}

TEST(user_via_timer_raises_the_irq_level_through_the_machine)
{
    boot(RL_BBC_B);
    wr(0xFE6E, 0xC0);
    wr(0xFE64, 10);
    wr(0xFE65, 0);
    CHECK(!rl_bbc_irq(&m, 4));
    CHECK(rl_bbc_irq(&m, 100));
    CHECK(m.user_irq);
    CHECK(!m.sys_irq);
    rl_bbc_write(&m, 0xFE6D, 0x40, 100);
    CHECK(!rl_bbc_irq(&m, 101));
}

TEST(system_via_sees_the_crtc_vsync_on_ca1)
{
    boot(RL_BBC_B);
    static const uint8_t regs[10] = { 63, 40, 49, 0x24, 30, 0, 25, 27, 0, 7 };
    for (unsigned r = 0; r < 10; r++) {
        wr(0xFE00, (uint8_t)r);
        wr(0xFE01, regs[r]);
    }
    wr(0xFE4C, 0x01);
    wr(0xFE4E, 0x82);
    CHECK(!rl_bbc_irq(&m, 100));
    CHECK(rl_bbc_irq(&m, 80000));
    CHECK_EQ(rl_bbc_read(&m, 0xFE4D, 80000) & 0x82, 0x82);
    CHECK(m.sys_irq);
    rl_bbc_write(&m, 0xFE4D, 0x02, 80002);
    CHECK(!rl_bbc_irq(&m, 80004));
}

TEST(keyboard_scan_sets_ca2_through_the_slow_bus)
{
    boot(RL_BBC_B);
    wr(0xFE42, 0xFF);
    wr(0xFE40, 0x0B);
    wr(0xFE4C, 0x04);
    wr(0xFE4E, 0x81);
    CHECK(!rl_bbc_irq(&m, 10));
    rl_bbc_key(&m, 20, 1, 1, true);
    CHECK(rl_bbc_irq(&m, 22));
    CHECK_EQ(rl_bbc_read(&m, 0xFE4D, 24) & 0x01, 0x01);
    CHECK_EQ(m.bus.latch & 8, 8);
}

TEST(master_acccon_irr_asserts_the_irq_line)
{
    boot(RL_BBC_MASTER);
    CHECK(!m.irq);
    wr(0xFE34, RL_BBC_ACC_IRR);
    CHECK(m.irq);
    wr(0xFE34, 0);
    CHECK(!m.irq);
    boot(RL_BBC_BPLUS);
    wr(0xFE34, 0x80);
    CHECK(!m.irq);
}

TEST(nmi_is_an_edge_of_the_fdc_adlc_and_bus_levels)
{
    boot(RL_BBC_B);
    CHECK(!rl_bbc_take_nmi(&m));
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(m.nmi_level);
    CHECK(rl_bbc_take_nmi(&m));
    CHECK(!rl_bbc_take_nmi(&m));
    rl_bbc_set_bus_nmi(&m, true);
    CHECK(!rl_bbc_take_nmi(&m));
    rl_bbc_set_bus_nmi(&m, false);
    CHECK(!m.nmi_level);
    rl_bbc_set_adlc_irq(&m, true);
    CHECK(!m.nmi_level);
    CHECK_EQ(rd(0xFE20), 0xFE);
    CHECK(m.nmi_level);
    CHECK(rl_bbc_take_nmi(&m));
    wr(0xFE18, 0);
    CHECK(!m.nmi_level);
}

TEST(bplus_1770_latch_and_registers_sit_at_fe80_and_fe84)
{
    boot(RL_BBC_BPLUS);
    wr(0xFE80, 0x21);
    CHECK_EQ(m.fdc_latch, 0x21);
    CHECK_EQ(rd(0xFE80), 0xFE);
    rl_bbc_write(&m, 0xFE85, 0x55, 10);
    CHECK_EQ(rl_bbc_read(&m, 0xFE85, 200), 0x55);
    CHECK_EQ(rl_bbc_read(&m, 0xFE89, 202), 0x55);
    CHECK_EQ(rl_bbc_stretch(&m, 0xFE85, 3), 0);
    rl_bbc_write(&m, 0xFE86, 0x07, 300);
    CHECK_EQ(rl_bbc_read(&m, 0xFE86, 500), 0x07);
    boot(RL_BBC_MASTER);
    rl_bbc_write(&m, 0xFE24, 0x04, 0);
    CHECK_EQ(m.fdc_latch, 0x04);
    rl_bbc_write(&m, 0xFE29, 0x33, 10);
    CHECK_EQ(rl_bbc_read(&m, 0xFE29, 200), 0x33);
    CHECK_EQ(rl_bbc_read(&m, 0xFE2D, 202), 0x33);
}

TEST(fdc_1770_restore_with_no_disc_ends_in_an_intrq_nmi)
{
    boot(RL_BBC_BPLUS);
    wr(0xFE80, 0x21);
    CHECK(!m.nmi_level);
    rl_bbc_write(&m, 0xFE84, 0x0B, 10);
    CHECK(!m.nmi_level);
    rl_bbc_run_to(&m, 2000000);
    CHECK(m.fdc_irq);
    CHECK(m.nmi_level);
    CHECK(rl_bbc_take_nmi(&m));
    CHECK_EQ(rl_bbc_read(&m, 0xFE84, 2000002) & 0x01, 0);
    CHECK(!m.fdc_irq);
    CHECK(!m.nmi_level);
}

TEST(break_resets_the_user_via_and_keeps_the_paging_latches)
{
    boot(RL_BBC_BPLUS);
    wr(0xFE62, 0xFF);
    wr(0xFE30, 0x85);
    rl_bbc_break(&m, 40);
    CHECK_EQ(rl_bbc_read(&m, 0xFE62, 42), 0x00);
    CHECK_EQ(m.romsel, 5);
    CHECK(m.ram_page);
}

TEST(video_ula_and_crtc_registers_reach_their_chips)
{
    boot(RL_BBC_B);
    wr(0xFE20, 0x9C);
    CHECK_EQ(m.ula.control, 0x9C);
    wr(0xFE21, 0x37);
    wr(0xFE00, 12);
    wr(0xFE01, 0x25);
    CHECK_EQ(m.crtc.s.disp_start >> 8, 0x25);
    wr(0xFE00, 14);
    wr(0xFE01, 0x11);
    wr(0xFE00, 14);
    CHECK_EQ(rd(0xFE01), 0x11);
    boot(RL_BBC_MASTER);
    wr(0xFE20, 0x01);
    CHECK_EQ(m.ula.control, 0x01);
}
