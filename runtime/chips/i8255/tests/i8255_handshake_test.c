/**
 * @file i8255_handshake_test.c
 * @brief The 8255 in modes 1 and 2: strobed input and output on ports A and
 * B, the bidirectional port A, the status bits of port C, INTE through bit
 * set and reset, INTR, the status reported through the out callback, and
 * save and load.
 */
#include "i8255.h"
#include "runner.h"

enum { PA = RL_I8255_A, PB = RL_I8255_B, PC = RL_I8255_C };

static rl_i8255 ppi;
static uint8_t pins[3];
static uint8_t c_last, c_old;
static uint8_t a_last, b_last;
static uint64_t c_ns;

static uint8_t on_in(void *u, unsigned port)
{
    (void)u;
    return pins[port];
}

static void on_out(void *u, unsigned port, uint8_t v, uint8_t old, uint64_t ns)
{
    (void)u;
    if (port == PC) {
        c_last = v;
        c_old = old;
        c_ns = ns;
    } else if (port == PA) {
        a_last = v;
    } else {
        b_last = v;
    }
}

static void fresh(uint8_t control)
{
    rl_i8255_bus bus = { NULL, on_in, on_out };
    pins[0] = 0xA5;
    pins[1] = 0x5A;
    pins[2] = 0x00;
    rl_i8255_reset(&ppi, 0x80, 0, 0, 0, &bus);
    c_last = 0;
    rl_i8255_write_control(&ppi, control, 0);
    a_last = 0xEE;
    b_last = 0xEE;
}

static void bsr(unsigned bit_no, unsigned on, uint64_t ns)
{
    rl_i8255_write_control(&ppi, (uint8_t)((bit_no << 1) | on), ns);
}

TEST(i8255_modes_are_decoded_from_the_control_word)
{
    fresh(0xB0);
    CHECK_EQ(rl_i8255_mode_a(&ppi), 1);
    CHECK_EQ(rl_i8255_mode_b(&ppi), 0);
    fresh(0xC0);
    CHECK_EQ(rl_i8255_mode_a(&ppi), 2);
    fresh(0xE0);
    CHECK_EQ(rl_i8255_mode_a(&ppi), 2);
    fresh(0x84);
    CHECK_EQ(rl_i8255_mode_a(&ppi), 0);
    CHECK_EQ(rl_i8255_mode_b(&ppi), 1);
}

TEST(i8255_mode1_input_a_strobe_sets_ibf_and_latches)
{
    fresh(0xB0);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x28, 0x00);
    rl_i8255_stb_a(&ppi, false, 10);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x20);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0xA5);
    pins[0] = 0x11;
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0xA5);
    CHECK_EQ(c_last & 0x20, 0x20);
    CHECK_EQ(c_ns, 10);
}

TEST(i8255_mode1_input_a_read_clears_ibf_and_intr)
{
    fresh(0xB0);
    bsr(4, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x10);
    rl_i8255_stb_a(&ppi, false, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x30);
    rl_i8255_stb_a(&ppi, true, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x38);
    CHECK_EQ(c_last & 0x28, 0x28);
    CHECK_EQ(rl_i8255_fetch(&ppi, PA, 3), 0xA5);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x10);
    CHECK_EQ(c_last & 0x28, 0x00);
    CHECK_EQ(c_ns, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0x00);
}

TEST(i8255_mode1_input_a_without_inte_raises_no_interrupt)
{
    fresh(0xB0);
    rl_i8255_stb_a(&ppi, false, 1);
    rl_i8255_stb_a(&ppi, true, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
    bsr(4, 1, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0x08);
    bsr(4, 0, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
}

TEST(i8255_mode1_input_a_high_strobe_does_nothing)
{
    fresh(0xB0);
    rl_i8255_stb_a(&ppi, true, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x20, 0);
}

TEST(i8255_mode1_input_a_pc6_pc7_are_free_inputs)
{
    fresh(0xB8);
    pins[2] = 0xC0;
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC0, 0xC0);
    fresh(0xB0);
    bsr(6, 1, 0);
    bsr(7, 1, 0);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC0, 0xC0);
    CHECK_EQ(rl_i8255_pins_c(&ppi) & 0xC0, 0xC0);
}

TEST(i8255_mode1_output_a_starts_with_obf_high)
{
    fresh(0xA0);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0x80);
    CHECK_EQ(c_last, 0x80);
}

TEST(i8255_mode1_output_a_write_pulls_obf_low_and_ack_releases)
{
    fresh(0xA0);
    rl_i8255_write(&ppi, PA, 0x3C, 5);
    CHECK_EQ(a_last, 0x3C);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x80, 0);
    CHECK_EQ(c_last & 0x80, 0);
    CHECK_EQ(c_old & 0x80, 0x80);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0x3C);
    rl_i8255_ack_a(&ppi, false, 6);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x88, 0x80);
    CHECK_EQ(c_ns, 6);
}

TEST(i8255_mode1_output_a_interrupt_follows_inte_and_obf)
{
    fresh(0xA0);
    bsr(6, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0xC8);
    rl_i8255_write(&ppi, PA, 0x01, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0x40);
    rl_i8255_ack_a(&ppi, false, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0xC0);
    rl_i8255_ack_a(&ppi, true, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0xC8);
    rl_i8255_write(&ppi, PA, 0x02, 4);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
}

TEST(i8255_mode1_output_a_ack_without_pending_data_is_ignored)
{
    fresh(0xA0);
    rl_i8255_ack_a(&ppi, false, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x80, 0x80);
}

TEST(i8255_mode1_output_a_pc4_pc5_are_free_outputs)
{
    fresh(0xA0);
    rl_i8255_write(&ppi, PC, 0x30, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x30, 0x30);
    CHECK_EQ(c_last & 0x30, 0x30);
    rl_i8255_write(&ppi, PC, 0x00, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x30, 0x00);
}

TEST(i8255_mode1_input_b_strobe_and_read)
{
    fresh(0x86);
    bsr(2, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x04);
    rl_i8255_strobe_b(&ppi, false, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x06);
    rl_i8255_strobe_b(&ppi, true, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
    CHECK_EQ(rl_i8255_fetch(&ppi, PB, 3), 0x5A);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x04);
    CHECK_EQ(rl_i8255_read(&ppi, PB), 0x00);
}

TEST(i8255_mode1_output_b_write_and_ack)
{
    fresh(0x84);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x03, 0x02);
    bsr(2, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
    rl_i8255_write(&ppi, PB, 0x77, 2);
    CHECK_EQ(b_last, 0x77);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x04);
    rl_i8255_strobe_b(&ppi, false, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x06);
    rl_i8255_strobe_b(&ppi, true, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
}

TEST(i8255_mode1_input_to_a_does_not_write)
{
    fresh(0xB6);
    rl_i8255_write(&ppi, PA, 0x99, 1);
    CHECK_EQ(a_last, 0xEE);
    rl_i8255_write(&ppi, PB, 0x99, 1);
    CHECK_EQ(b_last, 0xEE);
}

TEST(i8255_group_b_mode1_with_group_a_mode0_keeps_port_c_upper)
{
    fresh(0x84);
    rl_i8255_write(&ppi, PC, 0xF0, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF0, 0xF0);
    CHECK_EQ(rl_i8255_pins_c(&ppi) & 0xF0, 0xF0);
}

TEST(i8255_mode2_mode_set_state)
{
    fresh(0xC0);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0x80);
    CHECK_EQ(c_last, 0x80);
}

TEST(i8255_mode2_output_path)
{
    fresh(0xC0);
    bsr(6, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xC8);
    rl_i8255_write(&ppi, PA, 0xC3, 2);
    CHECK_EQ(a_last, 0xC3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0x40);
    rl_i8255_ack_a(&ppi, false, 3);
    rl_i8255_ack_a(&ppi, true, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xC8);
}

TEST(i8255_mode2_input_path)
{
    fresh(0xC0);
    bsr(4, 1, 1);
    rl_i8255_stb_a(&ppi, false, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xB0);
    rl_i8255_stb_a(&ppi, true, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xB8);
    CHECK_EQ(rl_i8255_fetch(&ppi, PA, 3), 0xA5);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0x90);
}

TEST(i8255_mode2_interrupt_combines_both_enables)
{
    fresh(0xC0);
    bsr(6, 1, 1);
    bsr(4, 1, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0x08);
    rl_i8255_write(&ppi, PA, 0x10, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
    rl_i8255_stb_a(&ppi, false, 3);
    rl_i8255_stb_a(&ppi, true, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0x08);
    rl_i8255_ack_a(&ppi, false, 4);
    rl_i8255_ack_a(&ppi, true, 4);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xF8);
    rl_i8255_fetch(&ppi, PA, 5);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xF8, 0xD0);
    bsr(6, 0, 6);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
    bsr(4, 0, 7);
    bsr(6, 1, 7);
    bsr(4, 1, 7);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0x08);
}

TEST(i8255_mode2_group_b_uses_port_c_low_bits)
{
    fresh(0xC0);
    rl_i8255_write(&ppi, PC, 0x07, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
    fresh(0xC1);
    pins[2] = 0x07;
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
    pins[2] = 0xFF;
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x07, 0x07);
}

TEST(i8255_mode_set_resets_the_handshake_state)
{
    fresh(0xA0);
    bsr(6, 1, 1);
    rl_i8255_write(&ppi, PA, 0x12, 2);
    rl_i8255_write_control(&ppi, 0xB0, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x38, 0x00);
    rl_i8255_write_control(&ppi, 0xA0, 4);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0xC8, 0x80);
}

TEST(i8255_read_has_no_side_effects_but_fetch_does)
{
    fresh(0xB0);
    rl_i8255_stb_a(&ppi, false, 1);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0xA5);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0xA5);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x20, 0x20);
    CHECK_EQ(rl_i8255_fetch(&ppi, PC, 2), rl_i8255_read(&ppi, PC));
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x20, 0x20);
}

TEST(i8255_two_chips_wired_as_a_handshake_link)
{
    rl_i8255 tx, rx;
    rl_i8255_reset(&tx, 0xA0, 0, 0, 0, NULL);
    rl_i8255_reset(&rx, 0xB0, 0, 0, 0, NULL);
    rl_i8255_write_control(&tx, 0xA0, 0);
    rl_i8255_write_control(&rx, 0xB0, 0);
    rl_i8255_write(&tx, PA, 0x42, 1);
    rx.bus.in = on_in;
    pins[0] = tx.latch[0];
    rl_i8255_stb_a(&rx, (rl_i8255_read(&tx, PC) & 0x80) != 0, 2);
    CHECK_EQ(rl_i8255_read(&rx, PC) & 0x20, 0x20);
    rl_i8255_stb_a(&rx, true, 2);
    CHECK_EQ(rl_i8255_fetch(&rx, PA, 3), pins[0]);
    CHECK_EQ(rl_i8255_read(&rx, PC) & 0x20, 0);
    rl_i8255_ack_a(&tx, (rl_i8255_read(&rx, PC) & 0x20) != 0, 4);
    CHECK_EQ(rl_i8255_read(&tx, PC) & 0x80, 0x80);
}

TEST(i8255_save_and_load_keep_the_handshake_state)
{
    fresh(0xC0);
    bsr(6, 1, 1);
    bsr(4, 1, 1);
    rl_i8255_write(&ppi, PA, 0x21, 2);
    rl_i8255_stb_a(&ppi, false, 3);
    uint8_t buf[32];
    CHECK_EQ(rl_i8255_state_size() <= sizeof buf, 1);
    rl_i8255_save(&ppi, buf);
    rl_i8255 q;
    rl_i8255_reset(&q, 0x80, 0, 0, 0, NULL);
    CHECK(rl_i8255_load(&q, buf, rl_i8255_state_size()));
    CHECK_EQ(rl_i8255_read(&q, PC), rl_i8255_read(&ppi, PC));
    CHECK_EQ(rl_i8255_read(&q, PA), rl_i8255_read(&ppi, PA));
    CHECK(!rl_i8255_load(&q, buf, 7));
}

TEST(i8255_mode0_state_loads_as_an_idle_handshake)
{
    uint8_t old[4] = { 0xB0, 0, 0, 0 };
    rl_i8255 q;
    rl_i8255_reset(&q, 0x80, 0, 0, 0, NULL);
    CHECK(rl_i8255_load(&q, old, 4));
    CHECK_EQ(rl_i8255_mode_a(&q), 1);
    CHECK_EQ(rl_i8255_read(&q, PC) & 0x38, 0);
}

TEST(i8255_intr_waits_for_the_strobe_to_rise)
{
    fresh(0xB0);
    bsr(4, 1, 1);
    rl_i8255_stb_a(&ppi, false, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0);
    rl_i8255_stb_a(&ppi, true, 3);
    CHECK_EQ(rl_i8255_read(&ppi, PC) & 0x08, 0x08);
    CHECK_EQ(c_ns, 3);
}

TEST(i8255_input_latch_follows_the_pins_while_the_strobe_is_low)
{
    fresh(0xB0);
    rl_i8255_stb_a(&ppi, false, 1);
    pins[0] = 0x77;
    rl_i8255_stb_a(&ppi, false, 2);
    CHECK_EQ(rl_i8255_read(&ppi, PA), 0x77);
}
