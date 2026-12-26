/**
 * @file ticalcce_mem_test.c
 * @brief The CE memory map. Expected values from WikiTI 84PCE:Wait_States (ranges and wait states) and
 * 84PCE:Ports:1002.
 */
#include "runner.h"
#include "ticalcce_mem.h"

#include <stdlib.h>

static ticalcce_mem m;
static ticalcce_flash ctl;
static uint8_t *flash, *ram;

static void setup(bool serial)
{
    free(flash);
    free(ram);
    flash = malloc(TICALCCE_FLASH_SIZE);
    ram = malloc(TICALCCE_RAM_SIZE);
    for (uint32_t i = 0; i < TICALCCE_FLASH_SIZE; i++)
        flash[i] = (uint8_t)(i >> 12);
    ticalcce_flash_init(&ctl, serial);
    ticalcce_mem_init(&m, flash, ram, &ctl);
}

TEST(ce_mem_flash_reads_with_the_parallel_wait_states)
{
    setup(false);
    unsigned w;
    CHECK_EQ(ticalcce_mem_read(&m, 0x003000, &w), 3);
    CHECK_EQ(w, 5);
    ticalcce_flash_write(&ctl, flash, 5, 4, true);
    ticalcce_mem_read(&m, 0x003000, &w);
    CHECK_EQ(w, 9);
}

TEST(ce_mem_unmapped_flash_range_reads_zero_with_257_wait_states_on_a_parallel_unit)
{
    setup(false);
    unsigned w;
    CHECK_EQ(ticalcce_mem_read(&m, 0x400000, &w), 0);
    CHECK_EQ(w, 257);
    CHECK_EQ(ticalcce_mem_read(&m, 0x900000, &w), 0);
    CHECK_EQ(w, 257);
    CHECK_EQ(ticalcce_mem_region(&m, 0x400000), TICALCCE_REGION_FLASH_UNMAPPED);
    CHECK_EQ(ticalcce_mem_region(&m, 0x3FFFFF), TICALCCE_REGION_FLASH);
}

TEST(ce_mem_port_1002_7_mirrors_the_flash_over_8_mib)
{
    setup(false);
    ticalcce_flash_write(&ctl, flash, 2, 7, true);
    CHECK_EQ(ticalcce_mem_read(&m, 0x403000, NULL), 3);
    CHECK_EQ(ticalcce_mem_region(&m, 0x7FFFFF), TICALCCE_REGION_FLASH);
}

TEST(ce_mem_ram_has_3_read_and_1_write_wait_states)
{
    setup(false);
    unsigned w;
    ticalcce_mem_write(&m, 0xD00010, 0x5A, false, &w);
    CHECK_EQ(w, 1);
    CHECK_EQ(ticalcce_mem_read(&m, 0xD00010, &w), 0x5A);
    CHECK_EQ(w, 3);
    CHECK_EQ(ram[0x10], 0x5A);
}

TEST(ce_mem_vram_follows_ram_and_the_gap_is_unmapped)
{
    setup(false);
    ticalcce_mem_write(&m, 0xD657FF, 0x11, false, NULL);
    ticalcce_mem_write(&m, 0xD65800, 0x22, false, NULL);
    CHECK_EQ(ticalcce_mem_read(&m, 0xD657FF, NULL), 0x11);
    CHECK_EQ(ticalcce_mem_read(&m, 0xD65800, NULL), 0);
    CHECK_EQ(ticalcce_mem_region(&m, 0xD40000), TICALCCE_REGION_RAM);
    CHECK_EQ(ticalcce_mem_region(&m, 0xD65800), TICALCCE_REGION_RAM_UNMAPPED);
    CHECK_EQ(ram[0x657FF], 0x11);
}

TEST(ce_mem_d80000_mirrors_d00000)
{
    setup(false);
    ticalcce_mem_write(&m, 0xD00123, 0x77, false, NULL);
    CHECK_EQ(ticalcce_mem_read(&m, 0xD80123, NULL), 0x77);
    ticalcce_mem_write(&m, 0xDC0200, 0x66, false, NULL);
    CHECK_EQ(ticalcce_mem_read(&m, 0xD40200, NULL), 0x66);
}

TEST(ce_mem_flash_writes_do_nothing_without_a_command_sequence)
{
    setup(false);
    ticalcce_mem_write(&m, 0x001000, 0, true, NULL);
    CHECK_EQ(ticalcce_mem_read(&m, 0x001000, NULL), 1);
}

TEST(ce_mem_io_blocks_and_mirror_periods)
{
    CHECK_EQ(ticalcce_io_port(0xE00005), 0x1005);
    CHECK_EQ(ticalcce_io_port(0xE01005), 0x1005);
    CHECK_EQ(ticalcce_io_port(0xE00800), 0x1800);
    CHECK_EQ(ticalcce_io_port(0xE10010), 0x2010);
    CHECK_EQ(ticalcce_io_port(0xE30018), 0x4018);
    CHECK_EQ(ticalcce_io_port(0xE31018), 0x4018);
    CHECK_EQ(ticalcce_io_port(0xF00004), 0x5004);
    CHECK_EQ(ticalcce_io_port(0xF10020), 0x6000);
    CHECK_EQ(ticalcce_io_port(0xF20030), 0x7030);
    CHECK_EQ(ticalcce_io_port(0xF30080), 0x8000);
    CHECK_EQ(ticalcce_io_port(0xF50010), 0xA010);
    CHECK_EQ(ticalcce_io_port(0xF60024), 0xB024);
    CHECK_EQ(ticalcce_io_port(0xF80018), 0xD018);
    CHECK_EQ(ticalcce_io_port(0xE40000), -1);
    CHECK_EQ(ticalcce_io_port(0xFB0000), -1);
    CHECK_EQ(ticalcce_io_port(0xFF0000), -1);
}

TEST(ce_mem_io_wait_states)
{
    CHECK_EQ(ticalcce_io_wait(0xE00000), 1);
    CHECK_EQ(ticalcce_io_wait(0xE10000), 1);
    CHECK_EQ(ticalcce_io_wait(0xE20000), 3);
    CHECK_EQ(ticalcce_io_wait(0xE30000), 2);
    CHECK_EQ(ticalcce_io_wait(0xF00000), 2);
    CHECK_EQ(ticalcce_io_wait(0xFAFFFF), 2);
    CHECK_EQ(ticalcce_io_wait(0xFF0000), 1);
}

TEST(ce_mem_port_fold_uses_the_block_period)
{
    CHECK_EQ(ticalcce_port_fold(0x0105), 0x0005);
    CHECK_EQ(ticalcce_port_fold(0x0F28), 0x0028);
    CHECK_EQ(ticalcce_port_fold(0x1105), 0x1105 & 0x1FFF);
    CHECK_EQ(ticalcce_port_fold(0x5120), 0x5020);
    CHECK_EQ(ticalcce_port_fold(0x6021), 0x6001);
}

TEST(ce_mem_serial_flash_mirrors_and_unmapped_cost_one_wait_state)
{
    setup(true);
    unsigned w;
    ticalcce_mem_read(&m, 0xC00000, &w);
    CHECK_EQ(w, 1);
    CHECK_EQ(ticalcce_mem_read(&m, 0x403000, &w), 3);
}
