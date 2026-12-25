/**
 * @file ticalc68_mem_test.c
 * @brief The 68000 memory map, protections and flash. Expected values from
 * J89hw.txt (HARDWARE PROTECTION OVERVIEW, ADDRESS SPACE, STEALTH I/O, ports
 * 600001, 700000 to 70000F, 700012) and the Sharp flash command set.
 */
#include "runner.h"
#include "ticalc68_mem.h"

static ticalc68_mem m;
static uint8_t flash[0x400000];
static uint8_t ram[0x40000];

static void up(ticalc68_model model, unsigned hw)
{
    for (uint32_t i = 0; i < sizeof flash; i++)
        flash[i] = 0xFF;
    for (uint32_t i = 0; i < sizeof ram; i++)
        ram[i] = 0;
    ticalc68_mem_init(&m, model, hw, flash, ram);
}

TEST(ram_repeats_every_256k_through_1fffff)
{
    up(TICALC68_89, 1);
    ticalc68_mem_write16(&m, 0x1000, 0x1234);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x41000), 0x1234);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x141000), 0x1234);
    CHECK_EQ(ticalc68_mem_read8(&m, 0x1001), 0x34);
}

TEST(vector_table_is_write_protected_and_raises_int7)
{
    up(TICALC68_89, 2);
    CHECK_EQ(ticalc68_mem_ctl_read(&m), 0x04);
    ticalc68_mem_write16(&m, 0x100, 0xBEEF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x100), 0);
    CHECK(ticalc68_mem_take_int7(&m));
    CHECK(!ticalc68_mem_take_int7(&m));
    ticalc68_mem_write8(&m, 0x11F, 1);
    CHECK(ticalc68_mem_take_int7(&m));
    ticalc68_mem_write16(&m, 0x120, 0xBEEF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x120), 0xBEEF);
    CHECK(!ticalc68_mem_take_int7(&m));
    ticalc68_mem_write16(&m, 0xE00000, 1);
    CHECK(ticalc68_mem_take_int7(&m));
}

TEST(clearing_the_protect_bit_lets_the_vectors_change)
{
    up(TICALC68_89, 2);
    ticalc68_mem_ctl_write(&m, 0x00);
    ticalc68_mem_write16(&m, 0x100, 0xBEEF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x100), 0xBEEF);
    CHECK(!ticalc68_mem_take_int7(&m));
}

TEST(hw1_bit_0_of_600001_selects_128k_ram)
{
    up(TICALC68_89, 1);
    ticalc68_mem_ctl_write(&m, 0x05);
    ticalc68_mem_write16(&m, 0x1000, 0x4321);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x21000), 0x4321);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x41000), 0x4321);
}

TEST(flash_reads_big_endian_at_each_models_base)
{
    up(TICALC68_89, 2);
    flash[0x20000] = 0x12;
    flash[0x20001] = 0x34;
    CHECK(ticalc68_mem_owns(&m, 0x220000));
    CHECK_EQ(ticalc68_mem_read16(&m, 0x220000), 0x1234);
    CHECK_EQ(ticalc68_mem_read8(&m, 0x220001), 0x34);
    CHECK(!ticalc68_mem_owns(&m, 0x400000));
    up(TICALC68_89T, 3);
    flash[0x20000] = 0x56;
    flash[0x20001] = 0x78;
    CHECK(ticalc68_mem_owns(&m, 0x820000));
    CHECK_EQ(ticalc68_mem_read16(&m, 0x820000), 0x5678);
    CHECK(ticalc68_mem_owns(&m, 0xBFFFFE));
    CHECK(!ticalc68_mem_owns(&m, 0xC00000));
    CHECK(!ticalc68_mem_owns(&m, 0x200000));
    up(TICALC68_V200, 2);
    CHECK(ticalc68_mem_owns(&m, 0x5FFFFE));
    CHECK(!ticalc68_mem_owns(&m, 0x600000));
}

TEST(certificate_memory_reads_ff_while_protected)
{
    up(TICALC68_89, 2);
    flash[0x10000] = 0x12;
    flash[0x10001] = 0x34;
    flash[0x18000] = 0x56;
    flash[0x18001] = 0x78;
    CHECK_EQ(ticalc68_mem_read16(&m, 0x210000), 0xFFFF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x218000), 0xFFFF);
    m.s.protect_on = false;
    CHECK_EQ(ticalc68_mem_read16(&m, 0x210000), 0x1234);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x218000), 0x5678);
}

TEST(flash_writes_are_filtered_while_protected)
{
    up(TICALC68_89, 2);
    ticalc68_mem_write16(&m, 0x230000, 0x0040);
    ticalc68_mem_write16(&m, 0x230000, 0x1234);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0xFFFF);
}

TEST(program_word_clears_bits_and_reports_a_0_to_1_change)
{
    up(TICALC68_89, 2);
    m.s.protect_on = false;
    ticalc68_mem_write16(&m, 0x230000, 0x0040);
    ticalc68_mem_write16(&m, 0x230000, 0x1234);
    ticalc68_mem_write16(&m, 0x230000, 0x00FF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x1234);
    ticalc68_mem_write16(&m, 0x230000, 0x0070);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x0080);
    ticalc68_mem_write16(&m, 0x230000, 0x0010);
    ticalc68_mem_write16(&m, 0x230000, 0x00FF);
    ticalc68_mem_write16(&m, 0x230000, 0x0070);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x0090);
    ticalc68_mem_write16(&m, 0x230000, 0x0050);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x0080);
    ticalc68_mem_write16(&m, 0x230000, 0x00FF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x0034);
}

TEST(block_erase_clears_one_64k_sector_to_ff)
{
    up(TICALC68_89, 2);
    m.s.protect_on = false;
    for (uint32_t i = 0x30000; i < 0x50000; i++)
        flash[i] = 0;
    ticalc68_mem_write16(&m, 0x234000, 0x0020);
    ticalc68_mem_write16(&m, 0x234000, 0x00D0);
    ticalc68_mem_write16(&m, 0x234000, 0x00FF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0xFFFF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x23FFFE), 0xFFFF);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x240000), 0);
}

TEST(erase_needs_the_confirm_and_never_touches_the_boot_sector)
{
    up(TICALC68_89, 2);
    m.s.protect_on = false;
    flash[0x100] = 0;
    ticalc68_mem_write16(&m, 0x200100, 0x0020);
    ticalc68_mem_write16(&m, 0x200100, 0x00D0);
    ticalc68_mem_write16(&m, 0x200100, 0x00FF);
    CHECK_EQ(flash[0x100], 0);
    flash[0x30000] = 0;
    ticalc68_mem_write16(&m, 0x230000, 0x0020);
    ticalc68_mem_write16(&m, 0x230000, 0x0001);
    ticalc68_mem_write16(&m, 0x230000, 0x0070);
    CHECK_EQ(ticalc68_mem_read16(&m, 0x230000), 0x00B0);
    CHECK_EQ(flash[0x30000], 0);
}

TEST(hw1_three_reads_from_the_authorization_ranges_unlock_the_protection_port)
{
    up(TICALC68_89, 1);
    ticalc68_mem_read16(&m, 0x200000);
    ticalc68_mem_read16(&m, 0x200002);
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(ticalc68_mem_protected(&m));
    ticalc68_mem_read16(&m, 0x212000);
    ticalc68_mem_read16(&m, 0x21A000);
    ticalc68_mem_read16(&m, 0x20FFFE);
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(!ticalc68_mem_protected(&m));
    ticalc68_mem_read16(&m, 0x200000);
    ticalc68_mem_read16(&m, 0x200002);
    ticalc68_mem_read16(&m, 0x200004);
    ticalc68_mem_read16(&m, 0x1C0000);
    CHECK(ticalc68_mem_protected(&m));
}

TEST(hw1_four_consecutive_accesses_to_the_protection_range_crash)
{
    up(TICALC68_89, 1);
    for (int i = 0; i < 3; i++)
        ticalc68_mem_read16(&m, 0x1C0000);
    CHECK_EQ(m.s.fault, 0);
    ticalc68_mem_read16(&m, 0x1C0000);
    CHECK_EQ(m.s.fault, TICALC68_FAULT_HW1_PROTECTION_PORT);
}

TEST(hw1_archive_limit_bits_come_from_the_stealth_ranges)
{
    up(TICALC68_89, 1);
    m.s.protect_on = false;
    CHECK_EQ(m.s.archive_limit, 7);
    ticalc68_mem_read16(&m, 0x040000);
    ticalc68_mem_read16(&m, 0x0C0000);
    CHECK_EQ(m.s.archive_limit, 2);
    ticalc68_mem_write16(&m, 0x080000, 0);
    CHECK_EQ(m.s.archive_limit, 2);
    ticalc68_mem_write16(&m, 0x0C0000, 0);
    ticalc68_mem_write16(&m, 0x040000, 0);
    CHECK_EQ(m.s.archive_limit, 7);
}

TEST(hw1_three_consecutive_accesses_above_the_archive_limit_crash)
{
    up(TICALC68_89, 1);
    m.s.protect_on = false;
    for (int i = 0; i < 3; i++)
        ticalc68_mem_read16(&m, 0x3F0000);
    CHECK_EQ(m.s.fault, 0);
    ticalc68_mem_read16(&m, 0x040000);
    CHECK_EQ(m.s.archive_limit, 6);
    ticalc68_mem_read16(&m, 0x3F0000);
    ticalc68_mem_read16(&m, 0x3F0002);
    CHECK_EQ(m.s.fault, 0);
    ticalc68_mem_read16(&m, 0x3F0004);
    CHECK_EQ(m.s.fault, TICALC68_FAULT_HW1_ARCHIVE);
}

TEST(reads_of_the_screen_power_range_switch_it_off_and_writes_on)
{
    up(TICALC68_89, 2);
    CHECK(m.s.screen_power);
    ticalc68_mem_read16(&m, 0x180000);
    CHECK(!m.s.screen_power);
    ticalc68_mem_write16(&m, 0x1BFFFE, 0);
    CHECK(m.s.screen_power);
    ticalc68_mem_read16(&m, 0x180000);
    ticalc68_mem_read16(&m, 0x200000);
    CHECK(m.s.screen_power);
}

static void feed(const uint16_t *w, int n, bool sup)
{
    for (int i = 0; i < n; i++) {
        flash[2 * i] = (uint8_t)(w[i] >> 8);
        flash[2 * i + 1] = (uint8_t)w[i];
    }
    for (int i = 0; i < n; i++)
        ticalc68_mem_fetch(&m, 0x200000 + 2u * (uint32_t)i, sup);
}

TEST(hw2_fetch_sequence_disables_then_enables_the_protection)
{
    static const uint16_t off[7] = {0x4E71, 0x4E71, 0x4E71, 0x46FC, 0x2700, 0x3080, 0x4E75};
    static const uint16_t on[7] = {0x4E71, 0x4E71, 0x4E71, 0x46FC, 0x2700, 0x3010, 0x4E75};
    up(TICALC68_89, 2);
    feed(off, 7, true);
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(!ticalc68_mem_protected(&m));
    feed(on, 7, true);
    ticalc68_mem_read16(&m, 0x1C0000);
    CHECK(ticalc68_mem_protected(&m));
}

TEST(hw2_sequence_needs_supervisor_and_the_very_next_access)
{
    static const uint16_t off[7] = {0x4E71, 0x4E71, 0x4E71, 0x46FC, 0x2700, 0x3080, 0x4E75};
    up(TICALC68_89, 2);
    feed(off, 7, false);
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(ticalc68_mem_protected(&m));
    feed(off, 7, true);
    ticalc68_mem_read16(&m, 0x1000);
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(ticalc68_mem_protected(&m));
    feed(off, 7, true);
    ticalc68_mem_read16(&m, 0x1C0000);
    CHECK(ticalc68_mem_protected(&m));
    ticalc68_mem_write16(&m, 0x1C0000, 0);
    CHECK(ticalc68_mem_protected(&m));
}

TEST(hw2_ram_pages_run_only_where_their_bit_is_clear)
{
    up(TICALC68_89, 2);
    CHECK(ticalc68_mem_can_execute(&m, 0x5000));
    CHECK(ticalc68_mem_can_execute(&m, 0x5FFE));
    CHECK(!ticalc68_mem_can_execute(&m, 0x4FFE));
    CHECK(!ticalc68_mem_can_execute(&m, 0x6000));
    CHECK(!ticalc68_mem_can_execute(&m, 0x45000));
    CHECK(!ticalc68_mem_can_execute(&m, 0x1FF000));
    ticalc68_mem_fetch(&m, 0x6000, true);
    CHECK_EQ(m.s.fault, TICALC68_FAULT_EXEC_RAM);
}

TEST(hw2_flash_runs_below_the_limit_of_700012)
{
    up(TICALC68_89, 2);
    CHECK(ticalc68_mem_can_execute(&m, 0x380000));
    CHECK(ticalc68_mem_can_execute(&m, 0x38FFFE));
    CHECK(!ticalc68_mem_can_execute(&m, 0x390000));
    m.s.protect_on = false;
    ticalc68_mem_port_write(&m, 0x13, 0x20);
    CHECK(ticalc68_mem_can_execute(&m, 0x3FFFFE));
    ticalc68_mem_port_write(&m, 0x13, 0x00);
    CHECK(ticalc68_mem_can_execute(&m, 0x20FFFE));
    CHECK(!ticalc68_mem_can_execute(&m, 0x210000));
    ticalc68_mem_fetch(&m, 0x220000, true);
    CHECK_EQ(m.s.fault, TICALC68_FAULT_EXEC_FLASH);
}

TEST(hw1_runs_code_anywhere)
{
    up(TICALC68_89, 1);
    CHECK(ticalc68_mem_can_execute(&m, 0x6000));
    CHECK(ticalc68_mem_can_execute(&m, 0x3F0000));
}

TEST(protection_ports_ignore_writes_and_read_zero_while_protected)
{
    up(TICALC68_89, 2);
    ticalc68_mem_port_write(&m, 0x00, 0x00);
    ticalc68_mem_port_write(&m, 0x13, 0x00);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x13), 0x18);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x00), 0);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x1F), 0x07);
    CHECK(!ticalc68_mem_can_execute(&m, 0x4000 + 0x1000 * 0));
    m.s.protect_on = false;
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x00), 0xFF);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x01), 0xDF);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x07), 0xFF);
}

TEST(ghost_ports_mirror_the_ram_execution_bits)
{
    up(TICALC68_89, 2);
    m.s.protect_on = false;
    ticalc68_mem_port_write(&m, 0x0A, 0x00);
    ticalc68_mem_port_write(&m, 0x0B, 0x00);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x02), 0);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x03), 0);
    CHECK_EQ(ticalc68_mem_port_read(&m, 0x0A), 0);
    CHECK(ticalc68_mem_can_execute(&m, 0x10000));
    CHECK(ticalc68_mem_can_execute(&m, 0x1F000));
    CHECK(!ticalc68_mem_can_execute(&m, 0x20000));
}
