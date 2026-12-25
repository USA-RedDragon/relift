/**
 * @file dma_test.c
 * @brief The i8237: register access through its ports, transfer modes,
 * terminal count, auto-init, page registers per profile and the 1 MiB
 * boundary mode, with a fake device on channel 2.
 */
#include "dma.h"
#include "runner.h"

static rl_pc98_dma dma;
static uint8_t mem[0x40000];
static uint8_t rx[64];
static unsigned rx_n;
static uint8_t tx_next;
static unsigned tc_count;
static unsigned drq_budget;

static uint8_t mem_r(void *u, uint32_t a)
{
    (void)u;
    return mem[a & 0x3FFFF];
}

static void mem_w(void *u, uint32_t a, uint8_t v)
{
    (void)u;
    mem[a & 0x3FFFF] = v;
}

static uint8_t dev_read(void *u)
{
    (void)u;
    return tx_next++;
}

static void dev_write(void *u, uint8_t v)
{
    (void)u;
    rx[rx_n++] = v;
}

static void dev_tc(void *u)
{
    (void)u;
    tc_count++;
}

static bool dev_drq(void *u)
{
    (void)u;
    if (!drq_budget)
        return false;
    drq_budget--;
    return true;
}

static void fresh(uint8_t page_mask, bool ext)
{
    rl_pc98_dma_bus bus = { NULL, mem_r, mem_w };
    rl_pc98_dma_dev dev = { NULL, NULL, dev_read, dev_write, dev_tc };
    memset(mem, 0, sizeof mem);
    memset(rx, 0, sizeof rx);
    rx_n = 0;
    tx_next = 0x10;
    tc_count = 0;
    rl_pc98_dma_reset(&dma, page_mask, ext, &bus);
    rl_pc98_dma_attach(&dma, 2, &dev);
}

static void program2(uint16_t addr, uint16_t count, uint8_t page, uint8_t mode)
{
    rl_pc98_dma_write(&dma, 0x19, 0);
    rl_pc98_dma_write(&dma, 0x09, (uint8_t)addr);
    rl_pc98_dma_write(&dma, 0x09, (uint8_t)(addr >> 8));
    rl_pc98_dma_write(&dma, 0x0B, (uint8_t)count);
    rl_pc98_dma_write(&dma, 0x0B, (uint8_t)(count >> 8));
    rl_pc98_dma_write(&dma, 0x23, page);
    rl_pc98_dma_write(&dma, 0x17, mode);
    rl_pc98_dma_write(&dma, 0x15, 0x02);
}

TEST(dma_reset_masks_every_channel)
{
    fresh(0xFF, false);
    CHECK_EQ(dma.mask, 0x0F);
    for (unsigned i = 0; i < 4; i++)
        CHECK(!rl_pc98_dma_unmasked(&dma, i));
}

TEST(dma_address_and_count_use_the_byte_flip_flop)
{
    fresh(0xFF, false);
    uint8_t v;
    rl_pc98_dma_write(&dma, 0x09, 0x34);
    rl_pc98_dma_write(&dma, 0x09, 0x12);
    rl_pc98_dma_write(&dma, 0x0B, 0xCD);
    rl_pc98_dma_write(&dma, 0x0B, 0xAB);
    CHECK_EQ(dma.ch[2].address, 0x1234);
    CHECK_EQ(dma.ch[2].count, 0xABCD);
    rl_pc98_dma_write(&dma, 0x19, 0);
    CHECK(rl_pc98_dma_read(&dma, 0x09, &v));
    CHECK_EQ(v, 0x34);
    CHECK(rl_pc98_dma_read(&dma, 0x09, &v));
    CHECK_EQ(v, 0x12);
    CHECK(rl_pc98_dma_read(&dma, 0x0B, &v));
    CHECK_EQ(v, 0xCD);
}

TEST(dma_channel_register_ports_map_to_channels)
{
    fresh(0xFF, false);
    static const uint16_t ports[8] = { 0x01, 0x03, 0x05, 0x07, 0x09, 0x0B, 0x0D, 0x0F };
    for (unsigned i = 0; i < 8; i++) {
        rl_pc98_dma_write(&dma, 0x19, 0);
        rl_pc98_dma_write(&dma, ports[i], (uint8_t)(0x11 * (i + 1)));
    }
    for (unsigned c = 0; c < 4; c++) {
        CHECK_EQ(dma.ch[c].address, 0x11 * (2 * c + 1));
        CHECK_EQ(dma.ch[c].count, 0x11 * (2 * c + 2));
    }
}

TEST(dma_page_registers_map_to_channels_and_mask_by_profile)
{
    fresh(0x0F, false);
    rl_pc98_dma_write(&dma, 0x21, 0xFF);
    rl_pc98_dma_write(&dma, 0x23, 0xAB);
    rl_pc98_dma_write(&dma, 0x25, 0x35);
    rl_pc98_dma_write(&dma, 0x27, 0x7C);
    CHECK_EQ(dma.ch[1].page, 0x0F);
    CHECK_EQ(dma.ch[2].page, 0x0B);
    CHECK_EQ(dma.ch[3].page, 0x05);
    CHECK_EQ(dma.ch[0].page, 0x0C);
    fresh(0xFF, false);
    rl_pc98_dma_write(&dma, 0x23, 0xAB);
    CHECK_EQ(dma.ch[2].page, 0xAB);
}

TEST(dma_extended_pages_exist_only_where_the_profile_has_them)
{
    fresh(0xFF, false);
    CHECK(!rl_pc98_dma_write(&dma, 0x0E05, 0x12));
    fresh(0xFF, true);
    CHECK(rl_pc98_dma_write(&dma, 0x0E05, 0xFF));
    CHECK(rl_pc98_dma_write(&dma, 0x0E0B, 0x12));
    CHECK_EQ(dma.ch[0].ext_page, 0x7F);
    CHECK_EQ(dma.ch[3].ext_page, 0x12);
}

TEST(dma_write_only_ports_read_open_bus)
{
    fresh(0xFF, false);
    uint8_t v = 0;
    CHECK(rl_pc98_dma_read(&dma, 0x23, &v));
    CHECK_EQ(v, 0xFF);
    CHECK(rl_pc98_dma_read(&dma, 0x15, &v));
    CHECK_EQ(v, 0xFF);
    CHECK(!rl_pc98_dma_read(&dma, 0x20, &v));
}

TEST(dma_memory_to_device_single_mode_with_terminal_count)
{
    fresh(0xFF, false);
    for (unsigned i = 0; i < 4; i++)
        mem[0x1FC00 + i] = (uint8_t)(0xA0 + i);
    program2(0xFC00, 3, 1, 0x4A);
    bool tc = false;
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(rl_pc98_dma_service(&dma, 2, 8, &tc), 1);
        CHECK(!tc);
    }
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 8, &tc), 1);
    CHECK(tc);
    CHECK_EQ(rx_n, 4);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(rx[i], 0xA0 + i);
    CHECK_EQ(tc_count, 1);
    CHECK_EQ(dma.status & 0x04, 0x04);
    CHECK(!rl_pc98_dma_unmasked(&dma, 2));
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 8, &tc), 0);
    uint8_t st;
    rl_pc98_dma_read(&dma, 0x11, &st);
    CHECK_EQ(st & 0x0F, 0x04);
    rl_pc98_dma_read(&dma, 0x11, &st);
    CHECK_EQ(st & 0x0F, 0);
}

TEST(dma_device_to_memory_block_mode)
{
    fresh(0xFF, false);
    program2(0x0100, 7, 0, 0x86);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 100, &tc), 8);
    CHECK(tc);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(mem[0x100 + i], 0x10 + i);
    CHECK_EQ(mem[0x108], 0);
}

TEST(dma_max_limits_a_block_and_the_rest_follows)
{
    fresh(0xFF, false);
    program2(0x0200, 9, 0, 0x86);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 4, &tc), 4);
    CHECK(!tc);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 100, &tc), 6);
    CHECK(tc);
}

TEST(dma_auto_init_reloads_address_and_count)
{
    fresh(0xFF, false);
    program2(0x0300, 1, 0, 0x96);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 2);
    CHECK(tc);
    CHECK(rl_pc98_dma_unmasked(&dma, 2));
    CHECK_EQ(dma.ch[2].address, 0x0300);
    CHECK_EQ(dma.ch[2].count, 1);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 2);
    CHECK_EQ(mem[0x300], 0x12);
    CHECK_EQ(tc_count, 2);
}

TEST(dma_decrement_mode_walks_down)
{
    fresh(0xFF, false);
    program2(0x0013, 3, 0, 0xA6);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 4);
    CHECK_EQ(mem[0x13], 0x10);
    CHECK_EQ(mem[0x12], 0x11);
    CHECK_EQ(mem[0x11], 0x12);
    CHECK_EQ(mem[0x10], 0x13);
}

TEST(dma_demand_mode_follows_drq)
{
    fresh(0xFF, false);
    rl_pc98_dma_dev dev = { NULL, dev_drq, dev_read, dev_write, dev_tc };
    rl_pc98_dma_attach(&dma, 2, &dev);
    program2(0x0400, 9, 0, 0x06);
    bool tc = false;
    drq_budget = 3;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 100, &tc), 3);
    CHECK(!tc);
    drq_budget = 100;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 100, &tc), 7);
    CHECK(tc);
}

TEST(dma_verify_counts_without_moving_data)
{
    fresh(0xFF, false);
    program2(0x0500, 2, 0, 0x82);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 3);
    CHECK(tc);
    CHECK_EQ(rx_n, 0);
    CHECK_EQ(mem[0x500], 0);
    CHECK_EQ(tx_next, 0x10);
}

TEST(dma_masked_or_disabled_controller_moves_nothing)
{
    fresh(0xFF, false);
    program2(0x0600, 3, 0, 0x86);
    bool tc = false;
    rl_pc98_dma_write(&dma, 0x15, 0x06);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 0);
    rl_pc98_dma_write(&dma, 0x15, 0x02);
    rl_pc98_dma_write(&dma, 0x11, 0x04);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 0);
    rl_pc98_dma_write(&dma, 0x11, 0x00);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 4);
}

TEST(dma_one_megabyte_boundary_mode_carries_the_page)
{
    fresh(0xFF, false);
    program2(0xFFFE, 3, 1, 0x86);
    rl_pc98_dma_write(&dma, 0x29, 0x06);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 4);
    CHECK_EQ(mem[0x1FFFE], 0x10);
    CHECK_EQ(mem[0x1FFFF], 0x11);
    CHECK_EQ(mem[0x20000], 0x12);
    CHECK_EQ(mem[0x20001], 0x13);
}

TEST(dma_without_boundary_mode_the_address_wraps_in_its_page)
{
    fresh(0xFF, false);
    program2(0xFFFE, 3, 1, 0x86);
    bool tc = false;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 10, &tc), 4);
    CHECK_EQ(mem[0x1FFFE], 0x10);
    CHECK_EQ(mem[0x1FFFF], 0x11);
    CHECK_EQ(mem[0x10000], 0x12);
    CHECK_EQ(mem[0x10001], 0x13);
}

TEST(dma_master_clear_resets_the_controller)
{
    fresh(0xFF, false);
    program2(0x0700, 3, 0, 0x86);
    rl_pc98_dma_write(&dma, 0x1B, 0);
    CHECK_EQ(dma.mask, 0x0F);
    CHECK(!dma.flip_flop);
    rl_pc98_dma_write(&dma, 0x1D, 0);
    CHECK_EQ(dma.mask, 0);
    rl_pc98_dma_write(&dma, 0x1F, 0x05);
    CHECK_EQ(dma.mask, 0x05);
}

TEST(dma_request_register_forces_a_transfer)
{
    fresh(0xFF, false);
    rl_pc98_dma_dev dev = { NULL, dev_drq, dev_read, dev_write, dev_tc };
    rl_pc98_dma_attach(&dma, 2, &dev);
    program2(0x0800, 0, 0, 0x46);
    bool tc = false;
    drq_budget = 0;
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 1, &tc), 0);
    rl_pc98_dma_write(&dma, 0x13, 0x06);
    CHECK_EQ(rl_pc98_dma_service(&dma, 2, 1, &tc), 1);
    CHECK(tc);
}

TEST(dma_extended_page_forms_the_high_address_bits)
{
    fresh(0xFF, true);
    rl_pc98_dma_write(&dma, 0x0E09, 0x01);
    CHECK_EQ(dma.ch[1].ext_page, 0);
    CHECK_EQ(dma.ch[2].ext_page, 0x01);
}
