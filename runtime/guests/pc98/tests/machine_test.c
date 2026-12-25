/**
 * @file machine_test.c
 * @brief The machine core: the memory map and address masks per profile,
 * A20, the I/O dispatch to the devices, IRQ wiring and open-bus ports.
 */
#include "machine.h"
#include "runner.h"

static rl_pc98_machine m;
static uint8_t ext[0x400000];

static uint64_t tick_ns(uint64_t tick)
{
    uint32_t hz = m.info->pit_hz;
    return (tick * 1000000000ull + hz - 1) / hz;
}

static void on(rl_pc98_profile p)
{
    size_t size = rl_pc98_profile_get(p)->ext_ram_bytes;
    if (size > sizeof ext)
        size = sizeof ext;
    memset(ext, 0, sizeof ext);
    CHECK(rl_pc98_power_on(&m, p, size ? ext : NULL, size));
}

static void init_pic(void)
{
    rl_pc98_io_write(&m, 0x00, 0x11, 0);
    rl_pc98_io_write(&m, 0x02, 0x08, 0);
    rl_pc98_io_write(&m, 0x02, 0x80, 0);
    rl_pc98_io_write(&m, 0x02, 0x1D, 0);
    rl_pc98_io_write(&m, 0x02, 0x00, 0);
    rl_pc98_io_write(&m, 0x08, 0x11, 0);
    rl_pc98_io_write(&m, 0x0A, 0x10, 0);
    rl_pc98_io_write(&m, 0x0A, 0x07, 0);
    rl_pc98_io_write(&m, 0x0A, 0x09, 0);
    rl_pc98_io_write(&m, 0x0A, 0x00, 0);
}

TEST(machine_profile_table_matches_the_plan)
{
    const rl_pc98_profile_info *f = rl_pc98_profile_get(RL_PC98_9801F);
    const rl_pc98_profile_info *vm = rl_pc98_profile_get(RL_PC98_9801VM);
    const rl_pc98_profile_info *vx = rl_pc98_profile_get(RL_PC98_9801VX);
    const rl_pc98_profile_info *ra = rl_pc98_profile_get(RL_PC98_9801RA);
    const rl_pc98_profile_info *ap = rl_pc98_profile_get(RL_PC98_9821AP);
    CHECK_EQ(f->address_mask, 0xFFFFF);
    CHECK_EQ(vm->address_mask, 0xFFFFF);
    CHECK_EQ(vx->address_mask, 0xFFFFFF);
    CHECK_EQ(ra->address_mask, 0xFFFFFFFFu);
    CHECK_EQ(ap->address_mask, 0xFFFFFFFFu);
    CHECK_EQ(f->ext_ram_bytes, 0);
    CHECK_EQ(vm->ext_ram_bytes, 0);
    CHECK_EQ(vx->ext_ram_bytes, 0x400000);
    CHECK_EQ(ra->ext_ram_bytes, 0xC00000);
    CHECK_EQ(ap->ext_ram_bytes, 0xE00000);
    CHECK(!f->grcg && vm->grcg && !vm->egc && vx->egc && !vx->pegc && ap->pegc);
    CHECK(!f->eplane && vm->eplane);
    CHECK(f->pit_hz == RL_PC98_PIT_HZ_5_10 && vm->pit_hz == RL_PC98_PIT_HZ_8);
    CHECK(!vx->ext_dma_pages && ra->ext_dma_pages && ap->ext_dma_pages);
    CHECK(!vx->a20_nmi_port && ra->a20_nmi_port);
}

TEST(machine_extended_ram_larger_than_the_profile_is_refused)
{
    CHECK(!rl_pc98_power_on(&m, RL_PC98_9801VM, ext, 0x100000));
    CHECK(!rl_pc98_power_on(&m, RL_PC98_9801VX, ext, 0x400001));
    CHECK(rl_pc98_power_on(&m, RL_PC98_9801VX, ext, 0x100000));
}

TEST(machine_conventional_ram_is_640_kib)
{
    for (unsigned p = 0; p < RL_PC98_PROFILES; p++) {
        on((rl_pc98_profile)p);
        rl_pc98_mem_write(&m, 0x00000, 0x11);
        rl_pc98_mem_write(&m, 0x9FFFF, 0x22);
        CHECK_EQ(rl_pc98_mem_read(&m, 0x00000), 0x11);
        CHECK_EQ(rl_pc98_mem_read(&m, 0x9FFFF), 0x22);
    }
}

TEST(machine_text_vram_is_16_kib_at_a0000)
{
    on(RL_PC98_9801F);
    rl_pc98_mem_write(&m, 0xA0000, 0x41);
    rl_pc98_mem_write(&m, 0xA1FFF, 0x42);
    rl_pc98_mem_write(&m, 0xA2000, 0xE1);
    rl_pc98_mem_write(&m, 0xA3FFF, 0xE2);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA0000), 0x41);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA1FFF), 0x42);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA2000), 0xE1);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA3FFF), 0xE2);
    CHECK_EQ(m.text[0x2000], 0xE1);
    rl_pc98_mem_write(&m, 0xA4000, 0x55);
    rl_pc98_mem_write(&m, 0xA7FFF, 0x55);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA4000), 0xFF);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA7FFF), 0xFF);
}

TEST(machine_graphics_planes_are_96_kib_at_a8000_per_page)
{
    on(RL_PC98_9801VM);
    rl_pc98_mem_write(&m, 0xA8000, 0x01);
    rl_pc98_mem_write(&m, 0xBFFFF, 0x02);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA8000), 0x01);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xBFFFF), 0x02);
    CHECK_EQ(m.gfx[0][0x17FFF], 0x02);
    m.gfx_access_page = 1;
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA8000), 0x00);
    rl_pc98_mem_write(&m, 0xA8000, 0x77);
    m.gfx_access_page = 0;
    CHECK_EQ(rl_pc98_mem_read(&m, 0xA8000), 0x01);
    CHECK_EQ(m.gfx[1][0], 0x77);
}

TEST(machine_c0000_to_dffff_is_open_bus)
{
    on(RL_PC98_9801RA);
    rl_pc98_mem_write(&m, 0xC0000, 0x11);
    rl_pc98_mem_write(&m, 0xDFFFF, 0x11);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xC0000), 0xFF);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xDFFFF), 0xFF);
}

TEST(machine_e_plane_needs_the_profile_and_the_enable)
{
    on(RL_PC98_9801F);
    m.eplane_enabled = true;
    rl_pc98_mem_write(&m, 0xE0000, 0x33);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xE0000), 0xFF);
    on(RL_PC98_9801VM);
    rl_pc98_mem_write(&m, 0xE0000, 0x33);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xE0000), 0xFF);
    m.eplane_enabled = true;
    rl_pc98_mem_write(&m, 0xE0000, 0x33);
    rl_pc98_mem_write(&m, 0xE7FFF, 0x34);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xE0000), 0x33);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xE7FFF), 0x34);
}

TEST(machine_bios_rom_window_is_ff_until_loaded_and_read_only)
{
    on(RL_PC98_9801VM);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xE8000), 0xFF);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFF0), 0xFF);
    const uint8_t rom[4] = { 0xEA, 0x00, 0x00, 0xFF };
    rl_pc98_set_rom(&m, rom, 4);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFFC), 0xEA);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFFF), 0xFF);
    rl_pc98_mem_write(&m, 0xFFFFC, 0x00);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFFC), 0xEA);
    CHECK_EQ(RL_PC98_ROM_SIZE, 0xFFFFF - 0xE8000 + 1);
}

TEST(machine_twenty_bit_profiles_wrap_the_megabyte)
{
    on(RL_PC98_9801VM);
    rl_pc98_mem_write(&m, 0x00010, 0x5A);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x100010), 0x5A);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x200010), 0x5A);
    rl_pc98_io_write(&m, 0xF2, 0, 0);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x100010), 0x5A);
}

TEST(machine_vx_has_4_mib_extended_ram_behind_a20)
{
    on(RL_PC98_9801VX);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF2, 0), 0xFF);
    rl_pc98_mem_write(&m, 0x00010, 0x5A);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x100010), 0x5A);
    rl_pc98_mem_write(&m, 0x100020, 0x6B);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x00020), 0x6B);
    CHECK_EQ(ext[0x20], 0);
    rl_pc98_io_write(&m, 0xF2, 0, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF2, 0), 0xFE);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x100010), 0x00);
    rl_pc98_mem_write(&m, 0x100010, 0x7C);
    rl_pc98_mem_write(&m, 0x4FFFFF, 0x7D);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x100010), 0x7C);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x4FFFFF), 0x7D);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x500000), 0xFF);
    CHECK_EQ(ext[0x10], 0x7C);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x1000010), 0x5A);
}

TEST(machine_vx_answers_its_bios_rom_image_high)
{
    on(RL_PC98_9801VX);
    const uint8_t rom[1] = { 0xA5 };
    rl_pc98_set_rom(&m, rom, 1);
    rl_pc98_io_write(&m, 0xF2, 0, 0);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFFFF), 0xA5);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xEFFFFF), 0xA5);
    rl_pc98_mem_write(&m, 0xFFFFFF, 0x00);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFFFFFF), 0xA5);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xFE8000), 0xFF);
}

TEST(machine_ra_has_12_mib_and_the_a20_nmi_port)
{
    on(RL_PC98_9801RA);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0) & 1, 1);
    rl_pc98_io_write(&m, 0xF6, 0x02, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0) & 1, 0);
    rl_pc98_mem_write(&m, 0x4FFFFF, 0x31);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x4FFFFF), 0x31);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x500000), 0xFF);
    CHECK_EQ(rl_pc98_mem_read(&m, 0xD00000), 0xFF);
    rl_pc98_io_write(&m, 0xF6, 0x03, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0) & 1, 1);
    rl_pc98_io_write(&m, 0x52, 0, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0) & 2, 2);
    rl_pc98_io_write(&m, 0x50, 0, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0) & 2, 0);
}

TEST(machine_f6_is_open_bus_without_the_port)
{
    on(RL_PC98_9801VX);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF6, 0), 0xFF);
    rl_pc98_io_write(&m, 0xF6, 0x02, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0xF2, 0), 0xFF);
}

TEST(machine_ap_has_14_mib_of_extended_ram)
{
    on(RL_PC98_9821AP);
    rl_pc98_io_write(&m, 0xF6, 0x02, 0);
    CHECK_EQ(m.ext_size, 0x400000);
    CHECK_EQ(m.info->ext_ram_bytes, 0xE00000);
    rl_pc98_mem_write(&m, 0x4FFFFF, 0x21);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x4FFFFF), 0x21);
    CHECK_EQ(rl_pc98_mem_read(&m, 0x500000), 0xFF);
}

TEST(machine_pic_ports_dispatch_to_both_chips)
{
    on(RL_PC98_9801VM);
    init_pic();
    CHECK_EQ(rl_pc98_io_read(&m, 0x02, 0), 0x00);
    rl_pc98_io_write(&m, 0x02, 0xFE, 0);
    rl_pc98_io_write(&m, 0x0A, 0x5A, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0x02, 0), 0xFE);
    CHECK_EQ(rl_pc98_io_read(&m, 0x0A, 0), 0x5A);
}

TEST(machine_pit_irq0_reaches_the_cpu_through_the_master)
{
    on(RL_PC98_9801VM);
    init_pic();
    rl_pc98_io_write(&m, 0x77, 0x34, tick_ns(0));
    rl_pc98_io_write(&m, 0x71, 100, tick_ns(0));
    rl_pc98_io_write(&m, 0x71, 0, tick_ns(0));
    CHECK(rl_pc98_irq_pending(&m, tick_ns(1)));
    CHECK_EQ(rl_pc98_acknowledge(&m, tick_ns(1)), 0x08);
    rl_pc98_io_write(&m, 0x00, 0x20, tick_ns(2));
    CHECK(!rl_pc98_irq_pending(&m, tick_ns(50)));
    CHECK(!rl_pc98_irq_pending(&m, tick_ns(100)));
    CHECK(rl_pc98_irq_pending(&m, tick_ns(101)));
    CHECK_EQ(rl_pc98_acknowledge(&m, tick_ns(101)), 0x08);
    rl_pc98_io_write(&m, 0x00, 0x20, tick_ns(102));
    CHECK_EQ(rl_pc98_next_event(&m), tick_ns(200));
}

TEST(machine_pit_counter_reads_through_the_ports)
{
    on(RL_PC98_9801VM);
    rl_pc98_io_write(&m, 0x77, 0x74, tick_ns(0));
    rl_pc98_io_write(&m, 0x73, 0x00, tick_ns(0));
    rl_pc98_io_write(&m, 0x73, 0x10, tick_ns(0));
    rl_pc98_io_write(&m, 0x77, 0x40, tick_ns(0x20 + 1));
    CHECK_EQ(rl_pc98_io_read(&m, 0x73, tick_ns(0x500)), 0xE0);
    CHECK_EQ(rl_pc98_io_read(&m, 0x73, tick_ns(0x500)), 0x0F);
}

TEST(machine_keyboard_irq1_reaches_the_cpu)
{
    on(RL_PC98_9801F);
    init_pic();
    rl_pc98_io_write(&m, 0x43, 0x4E, 0);
    rl_pc98_io_write(&m, 0x43, 0x16, 0);
    rl_pc98_kbd_key(&m.kbd, 0x1D, true, 1000);
    CHECK(!rl_pc98_irq_pending(&m, 1000 + RL_PC98_KBD_FRAME_NS - 1));
    CHECK(rl_pc98_irq_pending(&m, 1000 + RL_PC98_KBD_FRAME_NS));
    CHECK_EQ(rl_pc98_next_event(&m), UINT64_MAX);
    CHECK_EQ(rl_pc98_acknowledge(&m, 1000 + RL_PC98_KBD_FRAME_NS), 0x09);
    CHECK_EQ(rl_pc98_io_read(&m, 0x41, 2000000), 0x1D);
    rl_pc98_io_write(&m, 0x00, 0x20, 2000000);
    CHECK(!rl_pc98_irq_pending(&m, 3000000));
}

TEST(machine_next_event_reports_a_pending_keyboard_byte)
{
    on(RL_PC98_9801F);
    rl_pc98_io_write(&m, 0x43, 0x4E, 0);
    rl_pc98_kbd_key(&m.kbd, 0x10, true, 5000);
    CHECK_EQ(rl_pc98_next_event(&m), 5000 + RL_PC98_KBD_FRAME_NS);
}

TEST(machine_ppi_ports_and_the_beeper_buzzer_bit)
{
    on(RL_PC98_9801VM);
    CHECK_EQ(rl_pc98_io_read(&m, 0x31, 0), 0xE3);
    CHECK_EQ(rl_pc98_io_read(&m, 0x35, 0), 0xF9);
    CHECK_EQ(rl_pc98_io_read(&m, 0x42, 0), 0xA2);
    rl_pc98_io_write(&m, 0x77, 0x76, 0);
    rl_pc98_io_write(&m, 0x73, 0x00, 0);
    rl_pc98_io_write(&m, 0x73, 0x06, 0);
    int16_t s[96];
    rl_pc98_beeper_samples(&m, s, 96, 48000, 0);
    for (unsigned i = 0; i < 96; i++)
        CHECK_EQ(s[i], 0);
    rl_pc98_io_write(&m, 0x37, 0x06, 2000000);
    CHECK_EQ(rl_pc98_io_read(&m, 0x35, 2000000), 0xF1);
    rl_pc98_beeper_samples(&m, s, 96, 48000, 0);
    for (unsigned i = 0; i < 96; i++)
        CHECK_EQ(s[i], 0);
    rl_pc98_beeper_samples(&m, s, 96, 48000, 2000000);
    for (unsigned i = 0; i < 96; i++)
        CHECK(s[i] == RL_PC98_BEEPER_AMP || s[i] == -RL_PC98_BEEPER_AMP);
}

TEST(machine_rtc_port_20_and_cdat_on_port_33)
{
    on(RL_PC98_9801VM);
    m.host_unix = 1772548245;
    rl_pc98_io_write(&m, 0x20, 0x03, 0);
    rl_pc98_io_write(&m, 0x20, 0x0B, 0);
    rl_pc98_io_write(&m, 0x20, 0x00, 0);
    rl_pc98_io_write(&m, 0x20, 0x01, 0);
    rl_pc98_io_write(&m, 0x20, 0x09, 0);
    rl_pc98_io_write(&m, 0x20, 0x00, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0x33, 0) & 1, m.rtc.reg[7] & 1);
    CHECK_EQ(m.rtc.reg[7], 0x45);
    CHECK_EQ(m.rtc.reg[2], 0x26);
}

TEST(machine_f2_restores_v30_mode_on_the_vm_only)
{
    on(RL_PC98_9801VM);
    CHECK_EQ(rl_pc98_io_read(&m, 0x42, 0) & 2, 2);
    on(RL_PC98_9801VX);
    CHECK_EQ(rl_pc98_io_read(&m, 0x42, 0) & 2, 0);
    rl_pc98_io_write(&m, 0xF2, 0, 0);
    CHECK_EQ(rl_pc98_io_read(&m, 0x42, 0) & 2, 0);
}

TEST(machine_dma_ports_reach_the_controller_and_page_mask_follows_profile)
{
    on(RL_PC98_9801VM);
    rl_pc98_io_write(&m, 0x23, 0xFF, 0);
    CHECK_EQ(m.dma.ch[2].page, 0x0F);
    on(RL_PC98_9801VX);
    rl_pc98_io_write(&m, 0x23, 0xFF, 0);
    CHECK_EQ(m.dma.ch[2].page, 0xFF);
    rl_pc98_io_write(&m, 0x0E09, 0x55, 0);
    CHECK_EQ(m.dma.ch[2].ext_page, 0);
    on(RL_PC98_9801RA);
    rl_pc98_io_write(&m, 0x0E09, 0x55, 0);
    CHECK_EQ(m.dma.ch[2].ext_page, 0x55);
}

TEST(machine_dma_transfer_moves_bytes_through_machine_memory)
{
    on(RL_PC98_9801VM);
    for (unsigned i = 0; i < 4; i++)
        rl_pc98_mem_write(&m, 0x1000 + i, (uint8_t)(0xC0 + i));
    rl_pc98_io_write(&m, 0x09, 0x00, 0);
    rl_pc98_io_write(&m, 0x09, 0x10, 0);
    rl_pc98_io_write(&m, 0x0B, 0x03, 0);
    rl_pc98_io_write(&m, 0x0B, 0x00, 0);
    rl_pc98_io_write(&m, 0x23, 0x00, 0);
    rl_pc98_io_write(&m, 0x17, 0x8A, 0);
    rl_pc98_io_write(&m, 0x15, 0x02, 0);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&m.dma, 2, 16, &tc), 4);
    CHECK(tc);
    CHECK_EQ(m.dma.ch[2].address, 0x1004);
    CHECK_EQ(m.dma.status & 4, 4);
}

TEST(machine_unclaimed_ports_read_open_bus_and_ignore_writes)
{
    on(RL_PC98_9801VM);
    static const uint16_t ports[] = { 0x60, 0x62, 0x64, 0x68, 0x70, 0x90, 0x92, 0xA0, 0xA2, 0xA4, 0xC8, 0x188, 0x18A, 0x30, 0x40, 0x46, 0x0431 };
    for (unsigned i = 0; i < sizeof ports / sizeof ports[0]; i++) {
        CHECK(!rl_pc98_port_is_core(&m, ports[i]));
        CHECK_EQ(rl_pc98_io_read(&m, ports[i], 0), 0xFF);
        rl_pc98_io_write(&m, ports[i], 0x12, 0);
    }
    CHECK_EQ(m.ram[0x12], 0);
}

TEST(machine_port_ownership_table)
{
    on(RL_PC98_9801VX);
    static const uint16_t core[] = { 0x00, 0x02, 0x08, 0x0A, 0x01, 0x0F, 0x11, 0x1F, 0x21, 0x27, 0x29, 0x20, 0x22, 0x31, 0x33, 0x35, 0x37, 0x41, 0x43, 0x42, 0x71, 0x73, 0x75, 0x77, 0xF2 };
    for (unsigned i = 0; i < sizeof core / sizeof core[0]; i++)
        CHECK(rl_pc98_port_is_core(&m, core[i]));
    CHECK(!rl_pc98_port_is_core(&m, 0xF6));
    CHECK(!rl_pc98_port_is_core(&m, 0x0E05));
    on(RL_PC98_9801RA);
    CHECK(rl_pc98_port_is_core(&m, 0xF6));
    CHECK(rl_pc98_port_is_core(&m, 0x0E0B));
    CHECK(!rl_pc98_port_is_core(&m, 0x0E06));
}

TEST(machine_run_to_is_monotonic)
{
    on(RL_PC98_9801VM);
    rl_pc98_run_to(&m, 1000);
    rl_pc98_run_to(&m, 500);
    CHECK_EQ(m.now_ns, 1000);
}
