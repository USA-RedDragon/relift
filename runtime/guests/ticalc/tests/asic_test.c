/**
 * @file asic_test.c
 * @brief The port space: status, speed, ASIC version, delays, mirroring and
 * catch-up. Expected values from WikiTI 83Plus:Ports:02, 15, 20, 29 to 2F.
 */
#include "runner.h"
#include "ticalc_asic.h"

#include <stdlib.h>

static ticalc_asic a;
static uint8_t *flash, *ram;

static void setup(ticalc_model m)
{
    free(flash);
    free(ram);
    flash = calloc(ticalc_flash_pages(m), 0x4000);
    ram = calloc(ticalc_ram_pages(m), 0x4000);
    ticalc_asic_init(&a, m, flash, ram);
}

TEST(status_bits_per_model)
{
    setup(TICALC_83P);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02), 0x03);
    setup(TICALC_83PSE);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02), 0xC3);
    setup(TICALC_84P);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02), 0xE3);
    setup(TICALC_84PSE);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02), 0xE3);
}

TEST(status_bit_2_follows_the_flash_lock)
{
    setup(TICALC_84PSE);
    a.mem.s.unlocked = true;
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02) & 4, 4);
}

TEST(basic_status_bits_3_to_5_hold_the_last_port_05_value)
{
    setup(TICALC_83P);
    ticalc_asic_out(&a, 0, 0x05, 5, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02) & 0x38, 5 << 3);
}

TEST(battery_check_uses_port_04_bits_6_7)
{
    setup(TICALC_84PSE);
    ticalc_asic_set_battery(&a, 1);
    ticalc_asic_out(&a, 0, 0x04, 0x40, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02) & 1, 1);
    ticalc_asic_out(&a, 0, 0x04, 0xC0, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02) & 1, 0);
    ticalc_asic_set_battery(&a, 3);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x02) & 1, 1);
}

TEST(asic_version_port_15)
{
    setup(TICALC_83PSE);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x15), 0x44);
    setup(TICALC_84PSE);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x15), 0x45);
}

TEST(speed_port_20_reads_back_and_basic_mirrors_port_0)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x20, 1, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x20), 1);
    setup(TICALC_83P);
    ticalc_asic_out(&a, 0, 0x20, 1, 0);
    CHECK_EQ(a.speed, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x20), ticalc_asic_in(&a, 0, 0x00));
}

TEST(crystal_ticks_follow_the_cpu_clock)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x03, 0x02, 0);
    ticalc_asic_out(&a, 0, 0x04, 0x06, 0);
    uint64_t period = (uint64_t)(64 + 240) * 6000000 / 32768;
    CHECK(!ticalc_asic_irq(&a, period - 400));
    CHECK(ticalc_asic_irq(&a, period + 400));
}

TEST(fast_mode_runs_the_crystal_slower_per_tstate)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x03, 0x02, 0);
    ticalc_asic_out(&a, 0, 0x20, 1, 0);
    ticalc_asic_out(&a, 0, 0x04, 0x06, 0);
    uint64_t period = (uint64_t)(64 + 240) * 15000000 / 32768;
    CHECK(!ticalc_asic_irq(&a, period - 400));
    CHECK(ticalc_asic_irq(&a, period + 400));
}

TEST(lcd_busy_bit_resets_after_a_write_in_fast_mode_per_port_2f)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x20, 1, 0);
    ticalc_asic_out(&a, 100, 0x10, 0x03, 0);
    CHECK_EQ(ticalc_asic_in(&a, 101, 0x02) & 2, 0);
    CHECK_EQ(ticalc_asic_in(&a, 100 + 48 + 64 * 3 - 1, 0x02) & 2, 0);
    CHECK_EQ(ticalc_asic_in(&a, 100 + 48 + 64 * 3, 0x02) & 2, 2);
}

TEST(lcd_busy_bit_is_always_set_at_6_mhz)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 10, 0x10, 0x03, 0);
    CHECK_EQ(ticalc_asic_in(&a, 11, 0x02) & 2, 2);
}

TEST(lcd_delay_ports_add_value_over_4_rounded)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x29, 0x30, 0);
    CHECK_EQ(ticalc_asic_io_cost(&a, 0x10), 12);
    CHECK_EQ(ticalc_asic_io_cost(&a, 0x13), 12);
    CHECK_EQ(ticalc_asic_io_cost(&a, 0x01), 0);
    ticalc_asic_out(&a, 0, 0x20, 1, 0);
    ticalc_asic_out(&a, 0, 0x2A, 0x5A, 0);
    CHECK_EQ(ticalc_asic_io_cost(&a, 0x11), 23);
}

TEST(port_2e_wait_states_need_the_lcd_delay_enable_bits)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x2E, 0x45, 0);
    ticalc_asic_out(&a, 0, 0x29, 0x0C, 0);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_FLASH_OPCODE), 0);
    ticalc_asic_out(&a, 0, 0x29, 0x0F, 0);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_FLASH_OPCODE), 1);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_FLASH_DATA), 0);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_FLASH_WRITE), 1);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_RAM_OPCODE), 0);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_RAM_DATA), 0);
    CHECK_EQ(ticalc_asic_mem_wait(&a, TICALC_WAIT_RAM_WRITE), 1);
}

TEST(basic_mirrors_08_to_0f_and_17_up_and_ignores_their_writes)
{
    setup(TICALC_83P);
    ticalc_asic_out(&a, 0, 0x03, 0x0B, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x0B), 0x0B);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x1B), 0x0B);
    ticalc_asic_out(&a, 0, 0x0B, 0x00, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x03), 0x0B);
    ticalc_asic_out(&a, 0, 0x12, 0x03, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x10) & 0x20, 0x20);
}

TEST(models_with_usb_mirror_60_7f_onto_40_5f)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x61, 0x77, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x41), 0x77);
}

TEST(on_key_and_keypad_events_reach_the_ports_at_their_time)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x03, 0x01, 0);
    ticalc_asic_set_on(&a, 50, true);
    CHECK_EQ(ticalc_asic_in(&a, 60, 0x04) & 9, 1);
    CHECK(ticalc_asic_irq(&a, 60));
    ticalc_asic_set_key(&a, 70, TICALC_KEY_ENTER, true);
    ticalc_asic_out(&a, 80, 0x01, 0xFD, 0);
    CHECK_EQ(ticalc_asic_in(&a, 90, 0x01), 0xFE);
}

TEST(link_assist_interrupt_reaches_port_04_bit_4)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x03, 0x10, 0);
    ticalc_asic_out(&a, 0, 0x08, 0x01, 0);
    CHECK(ticalc_asic_link_deliver(&a, 10, 0x42));
    CHECK_EQ(ticalc_asic_in(&a, 11, 0x04) & 0x10, 0x10);
    CHECK_EQ(ticalc_asic_in(&a, 12, 0x0A), 0x42);
    CHECK(!ticalc_asic_irq(&a, 13));
}

TEST(crystal_timer_flag_shows_in_port_04_and_clock_ports_work_on_84_only)
{
    setup(TICALC_84PSE);
    ticalc_asic_out(&a, 0, 0x30, 0x44, 0);
    ticalc_asic_out(&a, 0, 0x31, 0x00, 0);
    ticalc_asic_out(&a, 0, 0x32, 1, 0);
    CHECK_EQ(ticalc_asic_in(&a, 1000, 0x04) & 0x20, 0x20);
    ticalc_asic_out(&a, 1000, 0x40, 0x01, 0);
    CHECK_EQ(ticalc_asic_in(&a, 1000, 0x40), 1);
    setup(TICALC_83PSE);
    ticalc_asic_out(&a, 0, 0x40, 0x01, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0x40), 0);
}

TEST(unlisted_ports_read_zero)
{
    setup(TICALC_84PSE);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0xFE), 0);
    ticalc_asic_out(&a, 0, 0xFE, 5, 0);
    CHECK_EQ(ticalc_asic_in(&a, 0, 0xFE), 0);
}
