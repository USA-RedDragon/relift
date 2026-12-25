/**
 * @file i8255_test.c
 * @brief The 8255 in mode 0: directions from the control word, input
 * callbacks, output change reports, port C bit set and reset, and save and
 * load.
 */
#include "i8255.h"
#include "runner.h"

static rl_i8255 ppi;
static uint8_t pins[3];
static unsigned outs;
static unsigned last_port;
static uint8_t last_value, last_old;

static uint8_t on_in(void *u, unsigned port)
{
    (void)u;
    return pins[port];
}

static void on_out(void *u, unsigned port, uint8_t v, uint8_t old, uint64_t ns)
{
    (void)u;
    (void)ns;
    outs++;
    last_port = port;
    last_value = v;
    last_old = old;
}

static void fresh(uint8_t control)
{
    rl_i8255_bus bus = { NULL, on_in, on_out };
    pins[0] = 0xA5;
    pins[1] = 0x5A;
    pins[2] = 0xF0;
    outs = 0;
    rl_i8255_reset(&ppi, control, 0, 0, 0, &bus);
}

TEST(i8255_inputs_read_the_pins_and_outputs_the_latch)
{
    fresh(0x92);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_A), 0xA5);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_B), 0x5A);
    rl_i8255_write(&ppi, RL_I8255_C, 0x0F, 1);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x0F);
    CHECK_EQ(last_port, RL_I8255_C);
    CHECK_EQ(last_old, 0);
}

TEST(i8255_port_c_nibbles_have_their_own_direction)
{
    fresh(0x88);
    rl_i8255_write(&ppi, RL_I8255_C, 0xFF, 0);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0xFF);
    fresh(0x81);
    rl_i8255_write(&ppi, RL_I8255_C, 0x00, 0);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x00);
    pins[2] = 0xFF;
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x0F);
    CHECK(rl_i8255_is_input(&ppi, 4));
    CHECK(!rl_i8255_is_input(&ppi, 3));
}

TEST(i8255_bit_set_reset_touches_one_bit)
{
    fresh(0x80);
    rl_i8255_write_control(&ppi, 0x07, 1);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x08);
    CHECK_EQ(last_value, 0x08);
    rl_i8255_write_control(&ppi, 0x0F, 2);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x88);
    rl_i8255_write_control(&ppi, 0x06, 3);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0x80);
}

TEST(i8255_mode_set_clears_latches_and_reports)
{
    fresh(0x80);
    rl_i8255_write(&ppi, RL_I8255_A, 0x11, 0);
    rl_i8255_write(&ppi, RL_I8255_C, 0x22, 0);
    outs = 0;
    rl_i8255_write_control(&ppi, 0x82, 5);
    CHECK_EQ(outs, 3);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_A), 0);
    CHECK_EQ(rl_i8255_read(&ppi, RL_I8255_C), 0);
}

TEST(i8255_save_and_load_round_trip)
{
    fresh(0x91);
    rl_i8255_write(&ppi, RL_I8255_C, 0x30, 0);
    uint8_t buf[32];
    CHECK_EQ(rl_i8255_state_size() <= sizeof buf, 1);
    rl_i8255_save(&ppi, buf);
    rl_i8255 q;
    rl_i8255_reset(&q, 0x80, 0, 0, 0, NULL);
    CHECK(rl_i8255_load(&q, buf, rl_i8255_state_size()));
    CHECK_EQ(q.control, 0x91);
    CHECK_EQ(q.latch[2], 0x30);
    CHECK(!rl_i8255_load(&q, buf, 1));
}
