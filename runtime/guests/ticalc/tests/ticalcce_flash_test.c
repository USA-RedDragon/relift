/**
 * @file ticalcce_flash_test.c
 * @brief The CE flash controller and chip commands. Expected values from WikiTI 84PCE:Ports:1000, :1002,
 * :1005, 84PCE:Wait_States, 84PCE:OS:Serial_Flash_Commands, 83Plus:OS:Raw_Flash_Commands.
 */
#include "runner.h"
#include "ticalcce_flash.h"

#include <stdlib.h>

static ticalcce_flash f;
static uint8_t *data;

static void setup(bool serial)
{
    free(data);
    data = malloc(TICALCCE_FLASH_SIZE);
    memset(data, 0xFF, TICALCCE_FLASH_SIZE);
    ticalcce_flash_init(&f, serial);
}

static void cycle(uint32_t a, uint8_t v)
{
    CHECK_EQ(ticalcce_flash_cycle(&f, data, a, v, true), 1);
}

static void program(uint32_t a, uint8_t v)
{
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0xAAA, 0xA0);
    cycle(a, v);
}

static void ser_cmd(uint32_t addr, uint32_t len, uint8_t cmd)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_flash_write(&f, data, 0x800 + i, (uint8_t)(addr >> (8 * i)), true);
    for (unsigned i = 0; i < 4; i++)
        ticalcce_flash_write(&f, data, 0x808 + i, (uint8_t)(len >> (8 * i)), true);
    ticalcce_flash_write(&f, data, 0x80F, cmd, true);
}

TEST(ce_flash_parallel_defaults)
{
    setup(false);
    CHECK_EQ(ticalcce_flash_read(&f, 0x00), 0x01);
    CHECK_EQ(ticalcce_flash_read(&f, 0x02), 0x06);
    CHECK_EQ(ticalcce_flash_read(&f, 0x05), 0x00);
    CHECK_EQ(ticalcce_flash_read(&f, 0x07), 0xFF);
    CHECK_EQ(ticalcce_flash_mapped_size(&f), 0x400000);
}

TEST(ce_flash_wait_states_are_5_plus_port_1005)
{
    setup(false);
    ticalcce_flash_write(&f, data, 0x05, 4, true);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1000), 9);
    ticalcce_flash_write(&f, data, 0x05, 0, true);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1000), 5);
}

TEST(ce_flash_size_port_maps_8_mib_with_a_mirror_or_smaller_sizes)
{
    setup(false);
    ticalcce_flash_write(&f, data, 0x02, 7, true);
    CHECK_EQ(ticalcce_flash_mapped_size(&f), 0x800000);
    CHECK_EQ(ticalcce_flash_map(&f, 0x400010), 0x10);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x500000), 5);
    ticalcce_flash_write(&f, data, 0x02, 6, true);
    CHECK_EQ(ticalcce_flash_map(&f, 0x400010), -1);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x500000), 257);
    ticalcce_flash_write(&f, data, 0x02, 0, true);
    CHECK_EQ(ticalcce_flash_mapped_size(&f), 0x10000);
    ticalcce_flash_write(&f, data, 0x02, 0x0E, true);
    CHECK_EQ(ticalcce_flash_mapped_size(&f), 0x10000);
    CHECK_EQ(ticalcce_flash_read(&f, 0x02) & 0xF0, 0);
}

TEST(ce_flash_clearing_port_1000_bit_0_asks_for_a_crash)
{
    setup(false);
    CHECK(!ticalcce_flash_take_crash(&f));
    ticalcce_flash_write(&f, data, 0x00, 0, true);
    CHECK(ticalcce_flash_take_crash(&f));
    CHECK(!ticalcce_flash_take_crash(&f));
}

TEST(ce_flash_other_parallel_ports_latch)
{
    setup(false);
    ticalcce_flash_write(&f, data, 0x03, 0xA5, true);
    ticalcce_flash_write(&f, data, 0x09, 0x5A, true);
    ticalcce_flash_write(&f, data, 0x08, 0xFF, true);
    CHECK_EQ(ticalcce_flash_read(&f, 0x03), 0xA5);
    CHECK_EQ(ticalcce_flash_read(&f, 0x09), 0x5A);
    CHECK_EQ(ticalcce_flash_read(&f, 0x08), 0x01);
}

TEST(ce_flash_program_sequence_ands_the_byte)
{
    setup(false);
    data[0x1234] = 0xF0;
    program(0x1234, 0x3C);
    CHECK_EQ(data[0x1234], 0x30);
    program(0x1234, 0xFF);
    CHECK_EQ(data[0x1234], 0x30);
}

TEST(ce_flash_sector_erase_and_chip_erase)
{
    setup(false);
    memset(data, 0, TICALCCE_FLASH_SIZE);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0xAAA, 0x80);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0x20000, 0x30);
    CHECK_EQ(data[0x1FFFF], 0);
    CHECK_EQ(data[0x20000], 0xFF);
    CHECK_EQ(data[0x2FFFF], 0xFF);
    CHECK_EQ(data[0x30000], 0);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0xAAA, 0x80);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0xAAA, 0x10);
    CHECK_EQ(data[0x30000], 0xFF);
    CHECK_EQ(data[0x1FFFF], 0xFF);
}

TEST(ce_flash_a_read_or_a_wrong_cycle_aborts_the_sequence)
{
    setup(false);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    ticalcce_flash_note_read(&f);
    cycle(0xAAA, 0xA0);
    cycle(0x100, 0x00);
    CHECK_EQ(data[0x100], 0xFF);
    cycle(0xAAA, 0xAA);
    cycle(0x554, 0x55);
    cycle(0xAAA, 0xA0);
    cycle(0x100, 0x00);
    CHECK_EQ(data[0x100], 0xFF);
}

TEST(ce_flash_f0_resets_the_sequence)
{
    setup(false);
    cycle(0xAAA, 0xAA);
    cycle(0x555, 0x55);
    cycle(0, 0xF0);
    cycle(0xAAA, 0xA0);
    cycle(0x100, 0x00);
    CHECK_EQ(data[0x100], 0xFF);
}

TEST(ce_flash_commands_are_ignored_while_locked_or_unmapped)
{
    setup(false);
    CHECK_EQ(ticalcce_flash_cycle(&f, data, 0xAAA, 0xAA, false), 0);
    ticalcce_flash_write(&f, data, 0x02, 0, true);
    CHECK_EQ(ticalcce_flash_cycle(&f, data, 0x20000, 0xAA, true), 0);
}

TEST(ce_flash_serial_defaults_and_write_lock)
{
    setup(true);
    CHECK_EQ(ticalcce_flash_read(&f, 0x82F), 0xFF);
    CHECK_EQ(ticalcce_flash_read(&f, 0x82E), 0xC0);
    ticalcce_flash_write(&f, data, 0x800, 0x11, false);
    CHECK_EQ(ticalcce_flash_read(&f, 0x800), 0);
    ticalcce_flash_write(&f, data, 0x800, 0x11, true);
    CHECK_EQ(ticalcce_flash_read(&f, 0x800), 0x11);
}

TEST(ce_flash_serial_device_id_is_ef_15)
{
    setup(true);
    ser_cmd(0, 2, 0x94);
    CHECK_EQ(ticalcce_flash_read(&f, 0x818) & 2, 2);
    CHECK_EQ(ticalcce_flash_read(&f, 0x900), 0xEF);
    CHECK_EQ(ticalcce_flash_read(&f, 0x900), 0x15);
    CHECK_EQ(ticalcce_flash_read(&f, 0x818) & 2, 0);
    CHECK_EQ(ticalcce_flash_read(&f, 0x824) & 1, 1);
    ticalcce_flash_write(&f, data, 0x824, 1, true);
    CHECK_EQ(ticalcce_flash_read(&f, 0x824) & 1, 0);
}

TEST(ce_flash_serial_write_enable_gates_erase_and_program)
{
    setup(true);
    memset(data, 0, TICALCCE_FLASH_SIZE);
    ser_cmd(0x10000, 0, 0xD8);
    CHECK_EQ(data[0x10000], 0);
    ser_cmd(0, 0, 0x06);
    ser_cmd(0x10000, 0, 0xD8);
    CHECK_EQ(data[0x10000], 0xFF);
    CHECK_EQ(data[0x1FFFF], 0xFF);
    CHECK_EQ(data[0x20000], 0);
    ser_cmd(0x5000, 0, 0xD8);
    CHECK_EQ(data[0x5000], 0);
}

TEST(ce_flash_serial_page_program_stops_at_the_page_end)
{
    setup(true);
    ser_cmd(0, 0, 0x06);
    ser_cmd(0x2F0, 40, 0x32);
    CHECK_EQ(ticalcce_flash_read(&f, 0x818) & 1, 1);
    for (unsigned i = 0; i < 40; i++)
        ticalcce_flash_write(&f, data, 0x900, (uint8_t)i, true);
    CHECK_EQ(data[0x2F0], 0);
    CHECK_EQ(data[0x2FF], 15);
    CHECK_EQ(data[0x300], 0xFF);
    CHECK_EQ(ticalcce_flash_read(&f, 0x824) & 1, 1);
}

TEST(ce_flash_serial_status_register_shows_write_enable)
{
    setup(true);
    ser_cmd(0, 1, 0x05);
    CHECK_EQ(ticalcce_flash_read(&f, 0x900), 0);
    ser_cmd(0, 0, 0x06);
    ser_cmd(0, 1, 0x05);
    CHECK_EQ(ticalcce_flash_read(&f, 0x900), 2);
}

TEST(ce_flash_serial_cache_costs)
{
    setup(true);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1000), 197);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1001), 1);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1020), 197);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1000), 2);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x1000), 1);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0x500000), 197);
    CHECK_EQ(ticalcce_flash_read_waits(&f, 0xC00000), 1);
}

TEST(ce_flash_serial_mirrors_follow_the_address_mask)
{
    setup(true);
    CHECK_EQ(ticalcce_flash_map(&f, 0x400123), 0x123);
    CHECK_EQ(ticalcce_flash_map(&f, 0xBFFFFF), 0x3FFFFF);
    CHECK_EQ(ticalcce_flash_map(&f, 0xC00000), -1);
}
