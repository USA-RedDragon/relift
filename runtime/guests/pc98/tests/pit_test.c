/**
 * @file pit_test.c
 * @brief The i8253/i8254 timer: output waveforms of modes 0-5 at known
 * clock edges, binary and BCD counts, latch, read-back, gate and
 * next_event.
 */
#include "pit.h"
#include "runner.h"

#define HZ RL_PC98_PIT_HZ_5_10

typedef struct log {
    unsigned n;
    uint64_t ns[64];
    bool level[64];
} log_t;

static rl_pc98_pit pit;
static log_t lg;

static void on_out(void *u, unsigned ch, bool level, uint64_t ns)
{
    (void)u;
    if (ch == 0 && lg.n < 64) {
        lg.ns[lg.n] = ns;
        lg.level[lg.n] = level;
        lg.n++;
    }
}

static uint64_t at(uint64_t tick)
{
    return (tick * 1000000000ull + HZ - 1) / HZ;
}

static void fresh(void)
{
    rl_pc98_pit_bus bus = { NULL, on_out };
    memset(&lg, 0, sizeof lg);
    rl_pc98_pit_reset(&pit, HZ, &bus);
}

static void program(unsigned ch, unsigned mode, unsigned rw, bool bcd, uint16_t count, uint64_t tick)
{
    rl_pc98_pit_write_control(&pit, (uint8_t)((ch << 6) | (rw << 4) | (mode << 1) | (bcd ? 1 : 0)), at(tick));
    if (rw == 1 || rw == 3)
        rl_pc98_pit_write_data(&pit, ch, (uint8_t)count, at(tick));
    if (rw == 2 || rw == 3)
        rl_pc98_pit_write_data(&pit, ch, (uint8_t)(count >> 8), at(tick));
}

static bool out_tick(uint64_t tick)
{
    return rl_pc98_pit_output(&pit, 0, at(tick));
}

TEST(pit_mode0_goes_high_n_clocks_after_load)
{
    fresh();
    program(0, 0, 3, false, 5, 10);
    CHECK(!out_tick(10));
    CHECK(!out_tick(16));
    CHECK(out_tick(17));
    CHECK(out_tick(100));
    rl_pc98_pit_run(&pit, at(200));
    CHECK_EQ(lg.n, 1);
    CHECK(lg.level[0]);
    CHECK_EQ(lg.ns[0], at(17));
}

TEST(pit_mode0_count_decrements_then_wraps)
{
    fresh();
    program(0, 0, 3, false, 5, 10);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(12)), 5);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(13)), 4);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(16)), 1);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(17)), 0);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(18)), 0xFFFF);
}

TEST(pit_mode0_gate_low_pauses_counting)
{
    fresh();
    program(0, 0, 3, false, 8, 0);
    rl_pc98_pit_set_gate(&pit, 0, false, at(4));
    CHECK(!out_tick(40));
    uint16_t held = rl_pc98_pit_count(&pit, 0, at(20));
    CHECK_EQ(held, rl_pc98_pit_count(&pit, 0, at(30)));
    rl_pc98_pit_set_gate(&pit, 0, true, at(50));
    CHECK(!out_tick(52));
    CHECK(out_tick(60));
}

TEST(pit_mode1_one_shot_after_gate_trigger)
{
    fresh();
    program(0, 1, 3, false, 4, 0);
    CHECK(out_tick(50));
    rl_pc98_pit_set_gate(&pit, 0, false, at(60));
    rl_pc98_pit_set_gate(&pit, 0, true, at(70));
    CHECK(out_tick(70));
    CHECK(!out_tick(71));
    CHECK(!out_tick(74));
    CHECK(out_tick(75));
    CHECK(out_tick(200));
}

TEST(pit_mode2_rate_generator_low_for_one_clock)
{
    fresh();
    program(0, 2, 3, false, 4, 0);
    CHECK(out_tick(1));
    CHECK(out_tick(3));
    CHECK(!out_tick(4));
    CHECK(out_tick(5));
    CHECK(!out_tick(8));
    CHECK(out_tick(9));
    rl_pc98_pit_run(&pit, at(10));
    CHECK_EQ(lg.n, 5);
    CHECK(lg.level[0]);
    CHECK(!lg.level[1]);
    CHECK_EQ(lg.ns[1], at(4));
    CHECK(lg.level[2]);
    CHECK_EQ(lg.ns[2], at(5));
    CHECK_EQ(lg.ns[3], at(8));
}

TEST(pit_mode2_new_count_takes_effect_at_period_end)
{
    fresh();
    program(0, 2, 3, false, 6, 0);
    rl_pc98_pit_write_data(&pit, 0, 3, at(2));
    rl_pc98_pit_write_data(&pit, 0, 0, at(2));
    CHECK(!out_tick(7));
    CHECK(out_tick(8));
    CHECK(out_tick(9));
    CHECK(!out_tick(10));
    CHECK(out_tick(11));
}

static uint16_t fresh_count_at(unsigned tick)
{
    fresh();
    program(0, 3, 3, false, 6, 0);
    return rl_pc98_pit_count(&pit, 0, at(tick));
}

TEST(pit_mode3_square_wave_even_count)
{
    fresh();
    program(0, 3, 3, false, 6, 0);
    for (unsigned t = 1; t <= 3; t++)
        CHECK(out_tick(t));
    for (unsigned t = 4; t <= 6; t++)
        CHECK(!out_tick(t));
    CHECK(out_tick(7));
    CHECK(!out_tick(10));
    CHECK_EQ(fresh_count_at(1), 6);
    CHECK_EQ(fresh_count_at(2), 4);
    CHECK_EQ(fresh_count_at(3), 2);
    CHECK_EQ(fresh_count_at(4), 6);
}

TEST(pit_mode3_odd_count_high_half_is_longer)
{
    fresh();
    program(0, 3, 3, false, 5, 0);
    unsigned high = 0;
    for (unsigned t = 1; t <= 5; t++)
        high += out_tick(t);
    CHECK_EQ(high, 3);
}

TEST(pit_mode4_software_strobe_pulse)
{
    fresh();
    program(0, 4, 3, false, 3, 0);
    CHECK(out_tick(1));
    CHECK(out_tick(3));
    CHECK(!out_tick(4));
    CHECK(out_tick(5));
    CHECK(out_tick(100));
    rl_pc98_pit_run(&pit, at(10));
    CHECK_EQ(lg.n, 3);
}

TEST(pit_mode5_hardware_strobe_after_trigger)
{
    fresh();
    program(0, 5, 3, false, 3, 0);
    rl_pc98_pit_set_gate(&pit, 0, false, at(10));
    rl_pc98_pit_set_gate(&pit, 0, true, at(20));
    CHECK(out_tick(23));
    CHECK(!out_tick(24));
    CHECK(out_tick(25));
}

TEST(pit_modes_6_and_7_alias_2_and_3)
{
    fresh();
    rl_pc98_pit_write_control(&pit, 0x34 | 0x08, at(0));
    CHECK_EQ(pit.ch[0].mode, 2);
    rl_pc98_pit_write_control(&pit, 0x36 | 0x08, at(0));
    CHECK_EQ(pit.ch[0].mode, 3);
}

TEST(pit_zero_count_is_65536_and_10000_in_bcd)
{
    fresh();
    program(0, 2, 3, false, 0, 0);
    CHECK_EQ(pit.ch[0].n, 65536);
    CHECK(!out_tick(65536));
    CHECK(out_tick(65537));
    fresh();
    program(0, 2, 3, true, 0, 0);
    CHECK_EQ(pit.ch[0].n, 10000);
}

TEST(pit_bcd_count_decodes_digits)
{
    fresh();
    program(0, 2, 3, true, 0x0123, 0);
    CHECK_EQ(pit.ch[0].n, 123);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(1)), 0x0123);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(4)), 0x0120);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(14)), 0x0110);
    CHECK(!out_tick(123));
}

TEST(pit_low_byte_only_and_high_byte_only_access)
{
    fresh();
    program(0, 2, 1, false, 0x00F3, 0);
    CHECK_EQ(pit.ch[0].n, 0xF3);
    program(0, 2, 2, false, 0x2000, 0);
    CHECK_EQ(pit.ch[0].n, 0x2000);
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(1)), 0x20);
}

TEST(pit_counter_latch_freezes_the_reading)
{
    fresh();
    program(0, 2, 3, false, 0x1000, 0);
    rl_pc98_pit_write_control(&pit, 0x00, at(0x10 + 1));
    uint8_t lo = rl_pc98_pit_read_data(&pit, 0, at(0x500));
    uint8_t hi = rl_pc98_pit_read_data(&pit, 0, at(0x900));
    CHECK_EQ(lo, 0xF0);
    CHECK_EQ(hi, 0x0F);
    uint8_t live = rl_pc98_pit_read_data(&pit, 0, at(0x1000));
    CHECK_EQ(live, 0x01);
}

TEST(pit_second_latch_command_keeps_the_first_value)
{
    fresh();
    program(0, 2, 3, false, 0x1000, 0);
    rl_pc98_pit_write_control(&pit, 0x00, at(10));
    rl_pc98_pit_write_control(&pit, 0x00, at(20));
    uint8_t lo = rl_pc98_pit_read_data(&pit, 0, at(30));
    rl_pc98_pit other;
    rl_pc98_pit_reset(&other, HZ, NULL);
    rl_pc98_pit_write_control(&other, 0x34, at(0));
    rl_pc98_pit_write_data(&other, 0, 0, at(0));
    rl_pc98_pit_write_data(&other, 0, 0x10, at(0));
    CHECK_EQ(lo, rl_pc98_pit_count(&other, 0, at(10)) & 0xFF);
}

TEST(pit_readback_status_and_count)
{
    fresh();
    pit.readback = true;
    program(0, 3, 3, false, 6, 0);
    rl_pc98_pit_write_control(&pit, 0xC2 | 0x00, at(2));
    uint8_t st = rl_pc98_pit_read_data(&pit, 0, at(3));
    CHECK_EQ(st, 0x80 | 0x30 | 0x06);
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(3)), 4);
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(3)), 0);
    rl_pc98_pit_write_control(&pit, 0xE2, at(3));
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(5)) & 0x40, 0);
    rl_pc98_pit_write_control(&pit, 0xD2, at(3));
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(5)), 4);
}

TEST(pit_readback_flags_null_count_before_load)
{
    fresh();
    pit.readback = true;
    rl_pc98_pit_write_control(&pit, 0x34, at(0));
    rl_pc98_pit_write_control(&pit, 0xE2, at(1));
    CHECK_EQ(rl_pc98_pit_read_data(&pit, 0, at(1)) & 0x40, 0x40);
}

TEST(pit_readback_ignored_on_8253)
{
    fresh();
    program(0, 2, 3, false, 6, 0);
    rl_pc98_pit_write_control(&pit, 0xE2, at(1));
    CHECK(!pit.ch[0].status_latched);
}

TEST(pit_channels_are_independent)
{
    fresh();
    program(0, 2, 3, false, 4, 0);
    program(2, 3, 3, false, 10, 0);
    CHECK_EQ(rl_pc98_pit_count(&pit, 0, at(2)), 3);
    CHECK_EQ(rl_pc98_pit_count(&pit, 2, at(2)), 8);
}

TEST(pit_next_event_bounds_the_next_edge)
{
    fresh();
    program(0, 2, 3, false, 100, 0);
    rl_pc98_pit_run(&pit, at(10));
    CHECK_EQ(rl_pc98_pit_next_event(&pit), at(100));
    rl_pc98_pit_run(&pit, at(100));
    CHECK_EQ(rl_pc98_pit_next_event(&pit), at(101));
    fresh();
    CHECK_EQ(rl_pc98_pit_next_event(&pit), UINT64_MAX);
}

TEST(pit_run_is_monotonic_and_idempotent)
{
    fresh();
    program(0, 2, 3, false, 4, 0);
    rl_pc98_pit_run(&pit, at(20));
    unsigned n = lg.n;
    rl_pc98_pit_run(&pit, at(20));
    rl_pc98_pit_run(&pit, at(5));
    CHECK_EQ(lg.n, n);
}

TEST(pit_8mhz_lineage_clock_differs)
{
    rl_pc98_pit p2;
    rl_pc98_pit_reset(&p2, RL_PC98_PIT_HZ_8, NULL);
    rl_pc98_pit_write_control(&p2, 0x34, 0);
    rl_pc98_pit_write_data(&p2, 0, 0x10, 0);
    rl_pc98_pit_write_data(&p2, 0, 0x27, 0);
    CHECK_EQ(rl_pc98_pit_count(&p2, 0, 1000000000ull - 1), 3202);
}
