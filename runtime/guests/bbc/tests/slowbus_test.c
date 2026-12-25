/**
 * @file slowbus_test.c
 * @brief The IC32 latch, the sound chip write, the keyboard matrix and its
 * CA2 scan interrupt wired into a system VIA.
 */
#include "slowbus.h"
#include "via6522.h"
#include "runner.h"

#include <string.h>

static bbc_slowbus b;
static rl_via6522 via;
static int ca2_edges;
static bool ca2_level;
static uint8_t last_latch;

static void on_ca2(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    ca2_edges++;
    ca2_level = level;
    rl_via6522_set_ca2(&via, time / 2, level);
}

static void on_latch(void *ctx, uint64_t time, uint8_t latch)
{
    (void)ctx;
    (void)time;
    last_latch = latch;
}

static void fresh(void)
{
    memset(&b, 0, sizeof b);
    memset(&via, 0, sizeof via);
    ca2_edges = 0;
    ca2_level = false;
    last_latch = 0;
    b.out_ca2 = on_ca2;
    b.out_latch = on_latch;
    bbc_slowbus_reset(&b);
    rl_via6522_reset(&via);
}

static void latch_bit(unsigned bit, bool v) { bbc_slowbus_write_pb(&b, 0, (uint8_t)(bit | (v ? 8u : 0u))); }

TEST(port_b_writes_one_latch_bit_at_a_time)
{
    fresh();
    latch_bit(4, true);
    latch_bit(5, true);
    CHECK_EQ(b.latch, 0x30);
    CHECK_EQ(bbc_slowbus_screen_bits(&b), 3);
    latch_bit(4, false);
    CHECK_EQ(b.latch, 0x20);
    CHECK_EQ(bbc_slowbus_screen_bits(&b), 2);
    CHECK_EQ(last_latch, 0x20);
}

TEST(led_bits_light_when_the_latch_bit_is_low)
{
    fresh();
    CHECK(bbc_slowbus_caps_led(&b));
    CHECK(bbc_slowbus_shift_led(&b));
    latch_bit(6, true);
    latch_bit(7, true);
    CHECK(!bbc_slowbus_caps_led(&b));
    CHECK(!bbc_slowbus_shift_led(&b));
}

TEST(sound_chip_takes_port_a_when_latch_bit_zero_falls)
{
    fresh();
    latch_bit(0, true);
    bbc_slowbus_write_pa(&b, 0, 0x90);
    latch_bit(0, false);
    sms_psg_catch_up(&b.psg, 64);
    CHECK_EQ(b.psg.s.tone[0].volume, 0);
    latch_bit(0, true);
    bbc_slowbus_write_pa(&b, 100, 0x9A);
    sms_psg_catch_up(&b.psg, 200);
    CHECK_EQ(b.psg.s.tone[0].volume, 0);
    bbc_slowbus_write_pb(&b, 100, 0x00);
    sms_psg_catch_up(&b.psg, 400);
    CHECK_EQ(b.psg.s.tone[0].volume, 10);
}

TEST(sound_chip_is_the_ti_variant_with_fifteen_bit_noise)
{
    fresh();
    CHECK_EQ(b.psg.s.variant, SMS_PSG_TI);
}

TEST(sound_write_time_is_scaled_from_2_mhz_to_the_chip_clock)
{
    fresh();
    latch_bit(0, true);
    bbc_slowbus_write_pa(&b, 0, 0x9F);
    bbc_slowbus_write_pb(&b, 1000, 0x00);
    CHECK_EQ(b.psg.s.samples, 2000 / SMS_PSG_DIV);
}

TEST(software_addressed_key_reads_on_pa7)
{
    fresh();
    bbc_slowbus_key(&b, 0, 3, 2, true);
    latch_bit(3, false);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 3 | (2 << 4)), 0xFF);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 4 | (2 << 4)), 0x7F);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 3 | (1 << 4)), 0x7F);
    bbc_slowbus_key(&b, 0, 3, 2, false);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 3 | (2 << 4)), 0x7F);
}

TEST(keyboard_reads_open_while_the_scan_is_free_running)
{
    fresh();
    bbc_slowbus_key(&b, 0, 3, 2, true);
    latch_bit(3, true);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 3 | (2 << 4)), 0x7F);
}

TEST(option_links_read_as_closed_keys_in_row_zero_columns_2_to_9)
{
    fresh();
    bbc_kbd_set_links(&b.kbd, 0x05);
    latch_bit(3, false);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 2), 0xFF);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 3), 0x7F);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 4), 0xFF);
    CHECK_EQ(bbc_slowbus_read_pa(&b, 1), 0x7F);
}

TEST(free_scan_raises_ca2_while_a_key_in_rows_1_to_7_is_down)
{
    fresh();
    latch_bit(3, true);
    CHECK_EQ(ca2_edges, 0);
    bbc_slowbus_key(&b, 10, 5, 3, true);
    CHECK(ca2_level);
    CHECK_EQ(ca2_edges, 1);
    bbc_slowbus_key(&b, 20, 6, 4, true);
    CHECK_EQ(ca2_edges, 1);
    bbc_slowbus_key(&b, 30, 5, 3, false);
    CHECK(ca2_level);
    bbc_slowbus_key(&b, 40, 6, 4, false);
    CHECK(!ca2_level);
    CHECK_EQ(ca2_edges, 2);
}

TEST(shift_and_control_in_row_zero_do_not_raise_ca2)
{
    fresh();
    latch_bit(3, true);
    bbc_slowbus_key(&b, 0, 0, 0, true);
    bbc_slowbus_key(&b, 0, 1, 0, true);
    CHECK_EQ(ca2_edges, 0);
}

TEST(a_held_key_raises_ca2_when_the_free_scan_starts_and_drops_it_when_it_stops)
{
    fresh();
    latch_bit(3, false);
    bbc_slowbus_key(&b, 0, 2, 1, true);
    CHECK_EQ(ca2_edges, 0);
    latch_bit(3, true);
    CHECK(ca2_level);
    latch_bit(3, false);
    CHECK(!ca2_level);
}

TEST(key_scan_interrupt_sets_the_system_via_ca2_flag_on_the_rising_edge)
{
    fresh();
    rl_via6522_write(&via, 0, RL_VIA6522_PCR, 0x04);
    rl_via6522_write(&via, 0, RL_VIA6522_IER, 0x81);
    latch_bit(3, true);
    CHECK(!rl_via6522_irq(&via));
    bbc_slowbus_key(&b, 20, 4, 2, true);
    CHECK_EQ(rl_via6522_peek(&via, 10, RL_VIA6522_IFR), 0x81);
    CHECK(rl_via6522_irq(&via));
    rl_via6522_write(&via, 12, RL_VIA6522_IFR, 0x01);
    CHECK(!rl_via6522_irq(&via));
}

TEST(matrix_ignores_positions_outside_ten_columns_by_eight_rows)
{
    fresh();
    bbc_kbd_set(&b.kbd, 10, 0, true);
    bbc_kbd_set(&b.kbd, 0, 8, true);
    CHECK(!bbc_kbd_any(&b.kbd));
    CHECK(!bbc_kbd_read(&b.kbd, 11, 0));
}
