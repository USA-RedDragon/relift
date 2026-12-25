/**
 * @file i8253_test.c
 * @brief The i8253 and i8254 variants, the output callback, next_event and
 * save and load, at a 1 MHz clock so one tick is 1000 ns.
 */
#include "i8253.h"
#include "runner.h"

#define HZ 1000000u
#define at(t) ((uint64_t)(t) * 1000u)

static rl_i8253 pit;
static unsigned edges;
static bool last_level;
static uint64_t last_ns;

static void on_out(void *u, unsigned ch, bool level, uint64_t ns)
{
    (void)u;
    (void)ch;
    edges++;
    last_level = level;
    last_ns = ns;
}

static void fresh(rl_i8253_variant v)
{
    rl_i8253_bus bus = { NULL, on_out };
    edges = 0;
    rl_i8253_reset(&pit, HZ, v, &bus);
}

static void program(unsigned ch, unsigned mode, unsigned count, unsigned tick)
{
    rl_i8253_write_control(&pit, (uint8_t)((ch << 6) | (3 << 4) | (mode << 1)), at(tick));
    rl_i8253_write_data(&pit, ch, (uint8_t)count, at(tick));
    rl_i8253_write_data(&pit, ch, (uint8_t)(count >> 8), at(tick));
}

TEST(i8253_mode0_output_rises_after_the_count)
{
    fresh(RL_I8253_VARIANT_8253);
    program(0, 0, 10, 0);
    CHECK(!rl_i8253_output(&pit, 0, at(10)));
    CHECK(rl_i8253_output(&pit, 0, at(11)));
    CHECK_EQ(edges, 1);
    CHECK(last_level);
}

TEST(i8253_next_event_bounds_the_run)
{
    fresh(RL_I8253_VARIANT_8253);
    program(0, 3, 8, 0);
    uint64_t ev = rl_i8253_next_event(&pit);
    CHECK(ev != UINT64_MAX);
    rl_i8253_run(&pit, ev);
    CHECK(edges >= 1);
    CHECK_EQ(last_ns, ev);
}

TEST(i8253_readback_only_on_the_8254)
{
    fresh(RL_I8253_VARIANT_8253);
    program(0, 2, 100, 0);
    rl_i8253_write_control(&pit, 0xC2, at(5));
    CHECK(!pit.ch[0].status_latched);
    fresh(RL_I8253_VARIANT_8254);
    program(0, 2, 100, 0);
    rl_i8253_write_control(&pit, 0xE2, at(5));
    CHECK(pit.ch[0].status_latched);
    CHECK_EQ(rl_i8253_read_data(&pit, 0, at(5)) & 0x3F, 0x34);
}

TEST(i8253_counter_latch_freezes_the_read)
{
    fresh(RL_I8253_VARIANT_8253);
    program(0, 2, 1000, 0);
    rl_i8253_write_control(&pit, 0x00, at(100));
    uint16_t live = rl_i8253_count(&pit, 0, at(100));
    uint8_t lo = rl_i8253_read_data(&pit, 0, at(500));
    uint8_t hi = rl_i8253_read_data(&pit, 0, at(500));
    CHECK_EQ((uint16_t)(lo | (hi << 8)), live);
}

TEST(i8253_gate_low_stops_mode2)
{
    fresh(RL_I8253_VARIANT_8253);
    program(1, 2, 10, 0);
    rl_i8253_set_gate(&pit, 1, false, at(3));
    CHECK(rl_i8253_output(&pit, 1, at(50)));
}

TEST(i8253_save_and_load_round_trip)
{
    fresh(RL_I8253_VARIANT_8254);
    program(0, 2, 77, 0);
    program(2, 3, 12, 4);
    uint8_t buf[256];
    CHECK_EQ(rl_i8253_state_size() <= sizeof buf, 1);
    rl_i8253_save(&pit, buf);
    rl_i8253 d;
    rl_i8253_reset(&d, HZ, RL_I8253_VARIANT_8253, NULL);
    CHECK(rl_i8253_load(&d, buf, rl_i8253_state_size()));
    CHECK(d.readback);
    CHECK_EQ(d.ch[0].n, 77);
    CHECK_EQ(d.ch[2].mode, 3);
    CHECK_EQ(rl_i8253_count(&d, 0, at(30)), rl_i8253_count(&pit, 0, at(30)));
    CHECK(!rl_i8253_load(&d, buf, 5));
}
