/**
 * @file mem_test.c
 * @brief Paging, map modes, execution limits and flash. Expected values come
 * from WikiTI 83Plus:Ports:04, 05, 06, 07, 14, 16, 21 to 28.
 */
#include "runner.h"
#include "ticalc_mem.h"

#include <stdlib.h>

static ticalc_mem dev;
static uint8_t *flash, *ram;

static void setup(ticalc_model m)
{
    free(flash);
    free(ram);
    flash = malloc(ticalc_flash_pages(m) * 0x4000);
    ram = calloc(ticalc_ram_pages(m), 0x4000);
    for (uint32_t p = 0; p < ticalc_flash_pages(m); p++)
        memset(flash + p * 0x4000, (int)p, 0x4000);
    ticalc_mem_init(&dev, m, flash, ram);
}

static uint16_t priv_pc(void)
{
    ticalc_mem_port_write(&dev, 0x06, (uint8_t)(ticalc_flash_pages(dev.model) - 4), 0);
    return 0x4000;
}

TEST(sizes_per_model)
{
    CHECK_EQ(ticalc_flash_pages(TICALC_83P) * 16, 512);
    CHECK_EQ(ticalc_flash_pages(TICALC_84P) * 16, 1024);
    CHECK_EQ(ticalc_flash_pages(TICALC_84PSE) * 16, 2048);
    CHECK_EQ(ticalc_ram_pages(TICALC_83P) * 16, 32);
    CHECK_EQ(ticalc_ram_pages(TICALC_83PSE) * 16, 128);
}

TEST(mode0_banks_follow_ports_06_07_and_05)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x06, 0x12, 0);
    ticalc_mem_port_write(&dev, 0x07, 0x81, 0);
    ticalc_mem_port_write(&dev, 0x05, 0x03, 0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x0000), 0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 0x12);
    ticalc_mem_write(&dev, 0x8000, 0x77);
    CHECK_EQ(ram[0x4000], 0x77);
    ticalc_mem_write(&dev, 0xC000, 0x55);
    CHECK_EQ(ram[3 * 0x4000], 0x55);
    uint8_t v;
    CHECK(ticalc_mem_port_read(&dev, 0x07, &v));
    CHECK_EQ(v, 0x81);
    CHECK(ticalc_mem_port_read(&dev, 0x06, &v));
    CHECK_EQ(v, 0x12);
}

TEST(mode1_maps_even_odd_pair_and_bank_b_high)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x06, 0x13, 0);
    ticalc_mem_port_write(&dev, 0x07, 0x81, 0);
    ticalc_mem_port_write(&dev, 0x04, 1, 0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 0x12);
    CHECK_EQ(ticalc_mem_read(&dev, 0x8000), 0x13);
    ticalc_mem_write(&dev, 0xC000, 9);
    CHECK_EQ(ram[0x4000], 9);
}

TEST(basic_model_masks_and_flag_bit_6)
{
    setup(TICALC_83P);
    ticalc_mem_port_write(&dev, 0x06, 0xDF, 0);
    uint8_t v;
    CHECK(ticalc_mem_port_read(&dev, 0x06, &v));
    CHECK_EQ(v, 0x41);
    ticalc_mem_port_write(&dev, 0x06, 0x3F, 0);
    ticalc_mem_port_read(&dev, 0x06, &v);
    CHECK_EQ(v, 0x1F);
    CHECK(!ticalc_mem_port_read(&dev, 0x05, &v));
    ticalc_mem_write(&dev, 0xC000, 0x42);
    CHECK_EQ(ram[0], 0x42);
}

TEST(basic_mode1_puts_bank_a_at_8000)
{
    setup(TICALC_83P);
    ticalc_mem_port_write(&dev, 0x06, 0x0D, 0);
    ticalc_mem_port_write(&dev, 0x04, 1, 0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 0x0C);
    CHECK_EQ(ticalc_mem_read(&dev, 0x8000), 0x0D);
}

TEST(page_masks_84_basic_6_bits_se_7_bits)
{
    setup(TICALC_84P);
    ticalc_mem_port_write(&dev, 0x06, 0x7F, 0);
    uint8_t v;
    ticalc_mem_port_read(&dev, 0x06, &v);
    CHECK_EQ(v, 0x3F);
    setup(TICALC_83PSE);
    ticalc_mem_port_write(&dev, 0x06, 0x7F, 0);
    ticalc_mem_port_read(&dev, 0x06, &v);
    CHECK_EQ(v, 0x7F);
    ticalc_mem_port_write(&dev, 0x06, 0x8F, 0);
    ticalc_mem_port_read(&dev, 0x06, &v);
    CHECK_EQ(v, 0x87);
}

TEST(block_remap_c000_counts_64_byte_blocks_from_the_top)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x05, 2, 0);
    ticalc_mem_port_write(&dev, 0x27, 0x12, 0);
    ticalc_mem_write(&dev, 0xFB80, 0xAB);
    CHECK_EQ(ram[0xFB80 - 0xC000], 0xAB);
    ticalc_mem_write(&dev, 0xFB7F, 0xCD);
    CHECK_EQ(ram[2 * 0x4000 + 0x3B7F], 0xCD);
}

TEST(block_remap_8000_maps_ram_page_1_from_low)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x07, 0x85, 0);
    ticalc_mem_port_write(&dev, 0x28, 0x18, 0);
    ticalc_mem_write(&dev, 0x85FF, 0x11);
    CHECK_EQ(ram[0x4000 + 0x5FF], 0x11);
    ticalc_mem_write(&dev, 0x8600, 0x22);
    CHECK_EQ(ram[5 * 0x4000 + 0x600], 0x22);
}

TEST(flash_is_locked_until_a_privileged_page_writes_port_14)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x06, 0x05, 0);
    ticalc_mem_port_write(&dev, 0x14, 1, 0x4000);
    CHECK(!dev.s.unlocked);
    uint16_t pc = priv_pc();
    ticalc_mem_port_write(&dev, 0x14, 1, pc);
    CHECK(dev.s.unlocked);
    ticalc_mem_port_write(&dev, 0x14, 0, 0);
    CHECK(!dev.s.unlocked);
}

static void cmd(uint16_t a, uint8_t v)
{
    ticalc_mem_write(&dev, a, v);
}

static void unlock(void)
{
    ticalc_mem_port_write(&dev, 0x14, 1, priv_pc());
    ticalc_mem_port_write(&dev, 0x06, 0x05, 0);
}

TEST(program_byte_sequence_clears_bits_only)
{
    setup(TICALC_84PSE);
    memset(flash + 5 * 0x4000, 0xFF, 0x4000);
    unlock();
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0xA0);
    cmd(0x4123, 0x3C);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4123), 0x3C);
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0xA0);
    cmd(0x4123, 0xF0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4123), 0x30);
}

TEST(writes_while_locked_do_nothing)
{
    setup(TICALC_84PSE);
    memset(flash + 5 * 0x4000, 0xFF, 0x4000);
    ticalc_mem_port_write(&dev, 0x06, 0x05, 0);
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0xA0);
    cmd(0x4000, 0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 0xFF);
}

TEST(sector_erase_clears_a_64k_sector)
{
    setup(TICALC_84PSE);
    unlock();
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0x80);
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4000, 0x30);
    for (int p = 4; p < 8; p++)
        CHECK_EQ(flash[p * 0x4000 + 17], 0xFF);
    CHECK_EQ(flash[8 * 0x4000], 8);
    CHECK_EQ(flash[3 * 0x4000], 3);
}

TEST(top_sector_is_split_32_8_8_16)
{
    setup(TICALC_84PSE);
    uint32_t top = ticalc_flash_pages(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x14, 1, priv_pc());
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0x80);
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4000, 0x30);
    CHECK_EQ(flash[(top - 4) * 0x4000], 0xFF);
    CHECK_EQ(flash[(top - 3) * 0x4000 + 0x3FFF], 0xFF);
    CHECK_EQ(flash[(top - 2) * 0x4000], top - 2);
}

TEST(immutable_pages_survive_erase_and_program)
{
    setup(TICALC_84PSE);
    uint32_t top = ticalc_flash_pages(TICALC_84PSE);
    CHECK(ticalc_mem_page_immutable(&dev, top - 1));
    CHECK(!ticalc_mem_page_immutable(&dev, top - 2));
    CHECK(ticalc_mem_page_privileged(&dev, top - 3));
    CHECK(!ticalc_mem_page_privileged(&dev, top - 5));
}

TEST(autoselect_reads_ids_and_f0_leaves_it)
{
    setup(TICALC_84PSE);
    unlock();
    cmd(0x4AAA, 0xAA);
    cmd(0x4555, 0x55);
    cmd(0x4AAA, 0x90);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 0x01);
    cmd(0x4000, 0xF0);
    CHECK_EQ(ticalc_mem_read(&dev, 0x4000), 5);
}

TEST(port_21_masks_and_ram_execution_follows_ports_25_26)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x21, 0xFF, 0);
    uint8_t v;
    ticalc_mem_port_read(&dev, 0x21, &v);
    CHECK_EQ(v, 0x33);
    ticalc_mem_port_write(&dev, 0x21, 0x00, 0);
    ticalc_mem_port_write(&dev, 0x07, 0x81, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x8000));
    ticalc_mem_port_write(&dev, 0x07, 0x82, 0);
    CHECK(!ticalc_mem_can_execute(&dev, 0x8000));
    CHECK(ticalc_mem_can_execute(&dev, 0x0000));
}

TEST(ram_limit_upper_is_inclusive_to_the_end_of_the_1k_block)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x21, 0x02 << 4 | 0x01, 0);
    ticalc_mem_port_write(&dev, 0x07, 0x82, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x83FF));
    CHECK(!ticalc_mem_can_execute(&dev, 0x8400));
    ticalc_mem_port_write(&dev, 0x07, 0x81, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x8000));
}

TEST(flash_limits_22_23_block_the_range_and_24_adds_high_bits)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x14, 1, priv_pc());
    ticalc_mem_port_write(&dev, 0x22, 0x10, 0);
    ticalc_mem_port_write(&dev, 0x23, 0x20, 0);
    ticalc_mem_port_write(&dev, 0x06, 0x0F, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x06, 0x10, 0);
    CHECK(!ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x06, 0x20, 0);
    CHECK(!ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x06, 0x21, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x23, 0x05, 0);
    ticalc_mem_port_write(&dev, 0x06, 0x30, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x24, 0x02, 0);
    uint8_t v;
    ticalc_mem_port_read(&dev, 0x24, &v);
    CHECK_EQ(v, 2);
    CHECK(!ticalc_mem_can_execute(&dev, 0x4000));
}

TEST(flash_limits_ignore_writes_while_locked)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x22, 0x33, 0);
    uint8_t v;
    ticalc_mem_port_read(&dev, 0x22, &v);
    CHECK_EQ(v, 0x08);
}

TEST(basic_page_exclusion_by_port_05_and_16)
{
    setup(TICALC_83P);
    dev.s.unlocked = true;
    ticalc_mem_port_write(&dev, 0x05, 0, 0);
    ticalc_mem_port_write(&dev, 0x16, 0x02, 0);
    ticalc_mem_port_write(&dev, 0x06, 0x09, 0);
    CHECK(!ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x06, 0x0A, 0);
    CHECK(ticalc_mem_can_execute(&dev, 0x4000));
    ticalc_mem_port_write(&dev, 0x05, 1, 0);
    ticalc_mem_port_write(&dev, 0x16, 0x80, 0);
    ticalc_mem_port_write(&dev, 0x06, 0x17, 0);
    CHECK(!ticalc_mem_can_execute(&dev, 0x4000));
}

TEST(ports_0e_0f_keep_two_bits)
{
    setup(TICALC_84PSE);
    ticalc_mem_port_write(&dev, 0x0E, 0xFF, 0);
    uint8_t v;
    ticalc_mem_port_read(&dev, 0x0E, &v);
    CHECK_EQ(v, 3);
    ticalc_mem_port_read(&dev, 0x0F, &v);
    CHECK_EQ(v, 0);
}
