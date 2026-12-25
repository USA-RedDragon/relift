/**
 * @file ticalc68_asic_test.c
 * @brief The 68000 machine: the bus, the I/O blocks and the devices on one
 * clock. Expected values from J89hw.txt (ADDRESS SPACE, MEMORY MAPPED I/O)
 * and WikiTI 68k:Ports.
 */
#include "runner.h"
#include "ticalc68_asic.h"

static ticalc68_asic a;
static uint8_t flash[0x400000];
static uint8_t ram[0x40000];
static uint8_t out[30 * 128];

static void up(ticalc68_model model, unsigned hw)
{
    for (uint32_t i = 0; i < sizeof flash; i++)
        flash[i] = 0xFF;
    for (uint32_t i = 0; i < sizeof ram; i++)
        ram[i] = 0;
    ticalc68_asic_init(&a, model, hw, flash, ram);
}

TEST(models_and_hardware_versions_pair_up)
{
    CHECK(ticalc68_hw_valid(TICALC68_89, 1));
    CHECK(ticalc68_hw_valid(TICALC68_92P, 2));
    CHECK(!ticalc68_hw_valid(TICALC68_V200, 1));
    CHECK(ticalc68_hw_valid(TICALC68_89T, 3));
    CHECK(!ticalc68_hw_valid(TICALC68_89T, 2));
    CHECK_EQ(ticalc68_lcd_width(TICALC68_89T), 160);
    CHECK_EQ(ticalc68_lcd_height(TICALC68_V200), 128);
    CHECK_EQ(ticalc68_flash_size(TICALC68_92P), 0x200000);
    CHECK_EQ(ticalc68_flash_size(TICALC68_V200), 0x400000);
    CHECK_EQ(ticalc68_flash_base(TICALC68_89T), 0x800000);
}

TEST(reset_values_of_the_io_ports)
{
    up(TICALC68_89, 1);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600001), 0x04);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600003), 0xFF);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600015), 0x1B);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600017), 0xB2);
    CHECK_EQ(ticalc68_asic_read16(&a, 0, 0x600018), 0x0380);
    CHECK_EQ(ticalc68_asic_read16(&a, 0, 0x600010), 0x0980);
    CHECK_EQ(ticalc68_asic_read16(&a, 0, 0x600012), 0x3180);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x60001C), 0x21);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x60001A), 0x02);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x60001B), 0xFF);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x60000C), 0x8D);
    up(TICALC68_V200, 2);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600017), 0xCC);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x700011), 0x40);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x70001F), 0x07);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x70001D), 0x06);
}

TEST(ram_and_flash_answer_on_the_bus)
{
    up(TICALC68_92P, 2);
    ticalc68_asic_write16(&a, 1, 0x1000, 0xCAFE);
    CHECK_EQ(ticalc68_asic_read16(&a, 2, 0x81000), 0xCAFE);
    CHECK_EQ(ticalc68_asic_read8(&a, 3, 0x1001), 0xFE);
    flash[0x20000] = 0x4E;
    flash[0x20001] = 0x75;
    CHECK_EQ(ticalc68_asic_read16(&a, 4, 0x220000), 0x4E75);
    CHECK_EQ(ticalc68_asic_fetch16(&a, 5, 0x220000, true), 0x4E75);
    CHECK_EQ(ticalc68_asic_read16(&a, 6, 0x800000), 0);
    up(TICALC68_89T, 3);
    flash[0x20000] = 0x4E;
    flash[0x20001] = 0x71;
    CHECK_EQ(ticalc68_asic_read16(&a, 4, 0x820000), 0x4E71);
    CHECK_EQ(ticalc68_asic_read16(&a, 5, 0x220000), 0);
}

TEST(the_second_io_block_exists_from_hardware_2)
{
    up(TICALC68_89, 1);
    ticalc68_asic_write8(&a, 1, 0x700011, 0x57);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x700011), 0);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x70001F), 0);
    up(TICALC68_89, 2);
    ticalc68_asic_write8(&a, 1, 0x700011, 0x57);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x700011), 0x57);
    up(TICALC68_89T, 3);
    ticalc68_asic_write8(&a, 1, 0x710000, 0x57);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x710000), 0);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x600020), 0);
}

TEST(protection_ports_through_the_bus_need_the_protection_disabled)
{
    up(TICALC68_89, 2);
    ticalc68_asic_write16(&a, 1, 0x700014, 0x1234);
    CHECK_EQ(ticalc68_asic_read16(&a, 2, 0x700014), 0);
    a.mem.s.protect_on = false;
    ticalc68_asic_write16(&a, 3, 0x700014, 0x1234);
    CHECK_EQ(ticalc68_asic_read16(&a, 4, 0x700014), 0x1234);
    ticalc68_asic_write16(&a, 5, 0x700012, 0x0020);
    CHECK_EQ(ticalc68_asic_read16(&a, 6, 0x700012), 0x0020);
    ticalc68_asic_write16(&a, 7, 0x700000, 0x0000);
    CHECK_EQ(ticalc68_asic_read16(&a, 8, 0x700008), 0x0000);
}

TEST(the_battery_bit_compares_against_the_trigger_level)
{
    up(TICALC68_89, 1);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600000) & 4, 4);
    ticalc68_asic_write16(&a, 1, 0x600018, 0x0000);
    ticalc68_asic_set_battery(&a, 4500);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x600000) & 4, 0);
    ticalc68_asic_set_battery(&a, 4700);
    CHECK_EQ(ticalc68_asic_read8(&a, 3, 0x600000) & 4, 4);
    ticalc68_asic_write16(&a, 4, 0x600018, 0x0100);
    ticalc68_asic_set_battery(&a, 4350);
    CHECK_EQ(ticalc68_asic_read8(&a, 5, 0x600000) & 4, 0x04);
    ticalc68_asic_set_battery(&a, 4250);
    CHECK_EQ(ticalc68_asic_read8(&a, 6, 0x600000) & 4, 0);
    CHECK_EQ(ticalc68_asic_fault(&a), 0);
}

TEST(hw2_needs_the_battery_checker_bits_and_level_7_resets_a_dead_battery)
{
    up(TICALC68_89, 2);
    CHECK_EQ(ticalc68_asic_read8(&a, 0, 0x600000) & 4, 0);
    ticalc68_asic_write8(&a, 1, 0x70001D, 0x0F);
    CHECK_EQ(ticalc68_asic_read8(&a, 2, 0x600000) & 4, 4);
    ticalc68_asic_set_battery(&a, 2800);
    ticalc68_asic_read8(&a, 3, 0x600000);
    CHECK_EQ(ticalc68_asic_fault(&a), TICALC68_FAULT_BATTERY);
}

TEST(wait_states_are_7_minus_the_register_fields)
{
    up(TICALC68_89, 1);
    CHECK_EQ(ticalc68_asic_wait_states(&a, true), 0);
    CHECK_EQ(ticalc68_asic_wait_states(&a, false), 0);
    ticalc68_asic_write8(&a, 1, 0x600003, 0x52);
    CHECK_EQ(ticalc68_asic_wait_states(&a, true), 5);
    CHECK_EQ(ticalc68_asic_wait_states(&a, false), 2);
}

TEST(the_vector_write_protection_raises_level_7_on_the_bus)
{
    up(TICALC68_89, 1);
    ticalc68_asic_write16(&a, 1, 0x100, 0xBEEF);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 2), 7);
    CHECK_EQ(ticalc68_asic_read16(&a, 3, 0x100), 0);
    ticalc68_asic_iack(&a, 7);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 4), 0);
}

TEST(level_1_and_the_programmable_timer_run_off_the_cpu_clock)
{
    up(TICALC68_V200, 2);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 46874), 0);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 46875), 1);
    ticalc68_asic_iack(&a, 1);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 609375), 5);
    ticalc68_asic_iack(&a, 5);
    CHECK_EQ(ticalc68_asic_read8(&a, 609376, 0x600017), 0x00);
}

TEST(power_down_stops_the_cpu_until_a_listed_level_arrives)
{
    up(TICALC68_V200, 2);
    ticalc68_asic_write8(&a, 10, 0x600005, 0x10);
    CHECK(ticalc68_asic_halted(&a));
    ticalc68_asic_advance(&a, 46885);
    CHECK_EQ(ticalc68_irq_level(&a.irq), 1);
    CHECK(ticalc68_asic_halted(&a));
    ticalc68_asic_advance(&a, 609375);
    CHECK(!ticalc68_asic_halted(&a));
    CHECK_EQ(ticalc68_asic_irq_level(&a, 609375), 5);
}

TEST(a_keypress_through_the_mask_raises_level_2_until_60001b_is_written)
{
    uint8_t code = 0;
    up(TICALC68_89, 1);
    CHECK(ticalc68_keypad_find(TICALC68_89, "CATLG", &code));
    ticalc68_asic_write16(&a, 1, 0x600018, 0x03F7);
    ticalc68_asic_set_key(&a, 2, code, true);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 3), 2);
    CHECK_EQ(ticalc68_asic_read8(&a, 4, 0x60001B), 0xBF);
    ticalc68_asic_write8(&a, 5, 0x60001B, 0);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 6), 0);
    ticalc68_asic_write16(&a, 7, 0x600018, 0x03FF);
    CHECK_EQ(ticalc68_asic_read8(&a, 8, 0x60001B), 0xFF);
}

TEST(the_on_key_raises_level_6_and_reads_through_60001a)
{
    up(TICALC68_89, 1);
    ticalc68_asic_set_on(&a, 1, true);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 2), 6);
    CHECK_EQ(ticalc68_asic_read8(&a, 3, 0x60001A), 0x00);
    ticalc68_asic_write8(&a, 4, 0x60001A, 0xFF);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 5), 0);
    ticalc68_asic_set_on(&a, 6, false);
    CHECK_EQ(ticalc68_asic_read8(&a, 7, 0x60001A), 0x02);
}

TEST(link_bytes_raise_level_4_and_the_data_port_acknowledges)
{
    uint8_t b = 0;
    up(TICALC68_89, 1);
    ticalc68_asic_write8(&a, 1, 0x60000C, 0x83);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 2), 4);
    ticalc68_asic_write8(&a, 3, 0x60000F, 0x99);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 4), 0);
    CHECK(ticalc68_asic_link_take_tx(&a, 5, &b));
    CHECK_EQ(b, 0x99);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 6), 4);
    ticalc68_asic_write8(&a, 7, 0x60000C, 0x81);
    CHECK(ticalc68_asic_link_deliver(&a, 8, 0x42));
    CHECK_EQ(ticalc68_asic_irq_level(&a, 9), 4);
    CHECK_EQ(ticalc68_asic_read8(&a, 10, 0x60000D) & 0x20, 0x20);
    CHECK_EQ(ticalc68_asic_read8(&a, 11, 0x60000F), 0x42);
    CHECK_EQ(ticalc68_asic_irq_level(&a, 12), 0);
    ticalc68_asic_write8(&a, 13, 0x60000E, 0x03);
    CHECK_EQ(ticalc68_asic_read8(&a, 14, 0x60000E), 0x0F);
    ticalc68_asic_link_remote(&a, 15, 0x01);
    ticalc68_asic_link_error(&a, 16);
    CHECK_EQ(ticalc68_asic_read8(&a, 17, 0x60000D) & 0x80, 0x80);
}

TEST(hw1_draws_from_ram_and_hw2_from_the_snooped_writes)
{
    up(TICALC68_89, 1);
    ticalc68_asic_write16(&a, 1, 0x4C00, 0xAA55);
    ticalc68_asic_frame(&a, 2, out);
    CHECK_EQ(out[0], 0xAA);
    CHECK_EQ(out[1], 0x55);
    up(TICALC68_V200, 2);
    ticalc68_asic_write16(&a, 1, 0x4C00, 0xAA55);
    ticalc68_asic_write8(&a, 2, 0x4C1E, 0x81);
    ticalc68_asic_frame(&a, 3, out);
    CHECK_EQ(out[0], 0xAA);
    CHECK_EQ(out[1], 0x55);
    CHECK_EQ(out[30], 0x81);
    ticalc68_asic_write8(&a, 4, 0x700017, 0x01);
    ticalc68_asic_write8(&a, 5, 0x5C00, 0x0F);
    ticalc68_asic_frame(&a, 6, out);
    CHECK_EQ(out[0], 0x0F);
}

TEST(the_screen_goes_blank_when_the_dma_bit_of_600015_clears)
{
    up(TICALC68_89, 1);
    ticalc68_asic_write8(&a, 1, 0x4C00, 0xFF);
    ticalc68_asic_write8(&a, 2, 0x600015, 0x1A);
    ticalc68_asic_frame(&a, 3, out);
    CHECK_EQ(out[0], 0);
    ticalc68_asic_write8(&a, 4, 0x600015, 0x1B);
    ticalc68_asic_frame(&a, 5, out);
    CHECK_EQ(out[0], 0xFF);
    ticalc68_asic_read16(&a, 6, 0x180000);
    ticalc68_asic_frame(&a, 7, out);
    CHECK_EQ(out[0], 0);
    ticalc68_asic_write16(&a, 8, 0x180000, 0);
    ticalc68_asic_frame(&a, 9, out);
    CHECK_EQ(out[0], 0xFF);
}

TEST(contrast_follows_60001d_and_the_70001f_bit)
{
    up(TICALC68_V200, 2);
    ticalc68_asic_write8(&a, 1, 0x60001D, 0x95);
    CHECK_EQ(ticalc68_asic_contrast(&a), 21);
    up(TICALC68_89, 1);
    ticalc68_asic_write8(&a, 1, 0x60001D, 0x8B);
    CHECK_EQ(ticalc68_asic_contrast(&a), 11);
}

TEST(a_fetch_from_a_forbidden_ram_page_crashes_on_hw2_only)
{
    up(TICALC68_89, 2);
    ticalc68_asic_fetch16(&a, 1, 0x5000, true);
    CHECK_EQ(ticalc68_asic_fault(&a), 0);
    ticalc68_asic_fetch16(&a, 2, 0x6000, true);
    CHECK_EQ(ticalc68_asic_fault(&a), TICALC68_FAULT_EXEC_RAM);
    up(TICALC68_89, 1);
    ticalc68_asic_fetch16(&a, 1, 0x6000, true);
    CHECK_EQ(ticalc68_asic_fault(&a), 0);
}

TEST(the_clock_counts_while_70001f_bits_2_and_1_are_set)
{
    uint64_t p = 8192ull * 12000000ull;
    up(TICALC68_89, 2);
    CHECK_EQ(ticalc68_asic_read16(&a, p, 0x700014), 1);
    a.mem.s.protect_on = false;
    ticalc68_asic_write8(&a, p, 0x70001F, 0x03);
    CHECK_EQ(ticalc68_asic_read16(&a, 3 * p, 0x700014), 1);
    ticalc68_asic_write8(&a, 3 * p, 0x70001F, 0x07);
    CHECK_EQ(ticalc68_asic_read16(&a, 6 * p, 0x700014), 4);
}
