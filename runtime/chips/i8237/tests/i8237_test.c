/**
 * @file i8237_test.c
 * @brief The 8237 through its register indexes: programming a channel,
 * a memory-write transfer, decrement, auto-init, the carry modes and
 * save and load.
 */
#include "i8237.h"
#include "runner.h"

#include <string.h>

static uint8_t mem[1u << 20];
static uint8_t tx;
static unsigned tcs;
static rl_i8237 d;

static uint8_t mem_r(void *u, uint32_t a)
{
    (void)u;
    return mem[a];
}

static void mem_w(void *u, uint32_t a, uint8_t v)
{
    (void)u;
    mem[a] = v;
}

static uint8_t dev_read(void *u)
{
    (void)u;
    return tx++;
}

static void dev_tc(void *u)
{
    (void)u;
    tcs++;
}

static void fresh(void)
{
    rl_i8237_bus bus = { NULL, mem_r, mem_w };
    rl_i8237_dev dev = { NULL, NULL, dev_read, NULL, dev_tc };
    memset(mem, 0, sizeof mem);
    tx = 1;
    tcs = 0;
    rl_i8237_reset(&d, 0xFF, true, &bus);
    rl_i8237_attach(&d, 1, &dev);
}

static void program(unsigned ch, uint16_t addr, uint16_t count, uint8_t mode)
{
    rl_i8237_write(&d, 12, 0);
    rl_i8237_write(&d, ch * 2, (uint8_t)addr);
    rl_i8237_write(&d, ch * 2, (uint8_t)(addr >> 8));
    rl_i8237_write(&d, ch * 2 + 1, (uint8_t)count);
    rl_i8237_write(&d, ch * 2 + 1, (uint8_t)(count >> 8));
    rl_i8237_write(&d, 11, (uint8_t)(ch | mode));
    rl_i8237_write(&d, 10, (uint8_t)ch);
}

TEST(i8237_registers_read_back_through_the_flip_flop)
{
    fresh();
    program(1, 0x1234, 0x00FF, 0x44);
    rl_i8237_write(&d, 12, 0);
    CHECK_EQ(rl_i8237_read(&d, 2), 0x34);
    CHECK_EQ(rl_i8237_read(&d, 2), 0x12);
    CHECK_EQ(rl_i8237_read(&d, 3), 0xFF);
    CHECK_EQ(rl_i8237_read(&d, 3), 0x00);
}

TEST(i8237_single_mode_moves_one_byte_per_service)
{
    fresh();
    rl_i8237_set_page(&d, 1, 0x02);
    program(1, 0x0100, 2, 0x44);
    bool tc = false;
    CHECK_EQ(rl_i8237_service(&d, 1, 8, &tc), 1);
    CHECK_EQ(mem[0x20100], 1);
    CHECK(!tc);
    rl_i8237_service(&d, 1, 8, &tc);
    rl_i8237_service(&d, 1, 8, &tc);
    CHECK(tc);
    CHECK_EQ(tcs, 1);
    CHECK_EQ(mem[0x20102], 3);
    CHECK(!rl_i8237_unmasked(&d, 1));
    CHECK_EQ(rl_i8237_read(&d, 8) & 2, 2);
}

TEST(i8237_block_mode_runs_to_terminal_count_and_decrements)
{
    fresh();
    program(1, 0x0010, 3, 0xA4);
    bool tc = false;
    CHECK_EQ(rl_i8237_service(&d, 1, 100, &tc), 4);
    CHECK(tc);
    CHECK_EQ(mem[0x10], 1);
    CHECK_EQ(mem[0x0F], 2);
    CHECK_EQ(mem[0x0E], 3);
    CHECK_EQ(mem[0x0D], 4);
}

TEST(i8237_autoinit_reloads_and_stays_unmasked)
{
    fresh();
    program(1, 0x0040, 1, 0x94);
    bool tc = false;
    CHECK_EQ(rl_i8237_service(&d, 1, 100, &tc), 2);
    CHECK(tc);
    CHECK(rl_i8237_unmasked(&d, 1));
    CHECK_EQ(d.ch[1].address, 0x0040);
}

TEST(i8237_page_carry_follows_the_bound_mode)
{
    fresh();
    rl_i8237_set_page(&d, 1, 0x1F);
    rl_i8237_set_bound(&d, 1, 1);
    program(1, 0xFFFF, 1, 0x44);
    bool tc = false;
    rl_i8237_service(&d, 1, 1, &tc);
    CHECK_EQ(d.ch[1].page, 0x10);
    CHECK_EQ(d.ch[1].address, 0);
}

TEST(i8237_save_and_load_round_trip)
{
    fresh();
    rl_i8237_set_page(&d, 1, 0x05);
    rl_i8237_set_ext_page(&d, 1, 0x7F);
    program(1, 0xBEEF, 0x1234, 0x44);
    uint8_t buf[128];
    CHECK_EQ(rl_i8237_state_size() <= sizeof buf, 1);
    rl_i8237_save(&d, buf);
    rl_i8237 e;
    rl_i8237_reset(&e, 0x0F, false, NULL);
    CHECK(rl_i8237_load(&e, buf, rl_i8237_state_size()));
    CHECK_EQ(e.ch[1].address, 0xBEEF);
    CHECK_EQ(e.ch[1].count, 0x1234);
    CHECK_EQ(e.ch[1].page, 0x05);
    CHECK_EQ(e.ch[1].ext_page, 0x7F);
    CHECK_EQ(e.page_mask, 0xFF);
    CHECK(!rl_i8237_load(&e, buf, 7));
}

static bool dev_idle(void *u)
{
    (void)u;
    return false;
}

TEST(i8237_software_request_is_serviced_in_block_mode_only)
{
    fresh();
    rl_i8237_dev dev = { NULL, dev_idle, dev_read, NULL, dev_tc };
    rl_i8237_attach(&d, 1, &dev);
    bool tc = false;
    program(1, 0x0100, 1, 0x44);
    rl_i8237_write(&d, 9, 5);
    CHECK_EQ(rl_i8237_service(&d, 1, 8, &tc), 0);
    program(1, 0x0100, 1, 0x84);
    rl_i8237_write(&d, 9, 5);
    CHECK_EQ(rl_i8237_service(&d, 1, 8, &tc), 2);
    CHECK(tc);
}

TEST(i8237_software_request_ignores_the_mask_and_clears_at_terminal_count)
{
    fresh();
    rl_i8237_dev dev = { NULL, dev_idle, dev_read, NULL, dev_tc };
    rl_i8237_attach(&d, 1, &dev);
    bool tc = false;
    program(1, 0x0100, 1, 0x84);
    rl_i8237_write(&d, 10, 5);
    rl_i8237_write(&d, 9, 5);
    CHECK_EQ(rl_i8237_service(&d, 1, 8, &tc), 2);
    CHECK(tc);
    CHECK_EQ(d.request & 2, 0);
    CHECK_EQ(rl_i8237_service(&d, 1, 8, &tc), 0);
}
