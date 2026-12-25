/**
 * @file via6522_test.c
 * @brief The 6522 VIA: timer 1 and timer 2 to the cycle, PB7 and PB6, the
 * handshake lines, the input latches, the shift register and the IRQ output.
 * Times are chip clock cycles.
 */
#include "via6522.h"
#include "runner.h"

#include <string.h>

static rl_via6522 dev;

#define CLK(n) ((uint64_t)(n))

typedef struct rec {
    int ca2_edges;
    bool ca2;
    uint64_t ca2_time[8];
    int cb2_n;
    uint8_t cb2_bits[32];
    int irq_edges;
    uint8_t pb;
    int pb_edges;
    uint8_t pa;
    rl_via6522_cause pa_cause, pb_cause;
    int pb_timer_edges;
} rec;

static rec r;

static void on_ca2(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    if (r.ca2_edges < 8)
        r.ca2_time[r.ca2_edges] = time;
    r.ca2_edges++;
    r.ca2 = level;
}

static void on_cb2(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    (void)time;
    if (r.cb2_n < 32)
        r.cb2_bits[r.cb2_n++] = level;
}

static void on_irq(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    (void)time;
    (void)level;
    r.irq_edges++;
}

static void on_pb(void *ctx, uint64_t time, uint8_t value, rl_via6522_cause cause)
{
    (void)ctx;
    (void)time;
    r.pb = value;
    r.pb_cause = cause;
    r.pb_edges++;
    if (cause == RL_VIA6522_CAUSE_TIMER)
        r.pb_timer_edges++;
}

static void on_pa(void *ctx, uint64_t time, uint8_t value, rl_via6522_cause cause)
{
    (void)ctx;
    (void)time;
    r.pa = value;
    r.pa_cause = cause;
}

static void fresh(void)
{
    memset(&dev, 0, sizeof dev);
    memset(&r, 0, sizeof r);
    rl_via6522_reset(&dev);
    dev.out_ca2 = on_ca2;
    dev.out_cb2 = on_cb2;
    dev.out_irq = on_irq;
    dev.out_b = on_pb;
    dev.out_a = on_pa;
}

TEST(reset_leaves_ports_as_inputs_and_interrupts_off)
{
    fresh();
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_DDRA), 0);
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_DDRB), 0);
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_IFR), 0);
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_IER), 0x80);
    CHECK(!rl_via6522_irq(&dev));
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_IRA), 0xff);
}

TEST(output_bits_drive_the_pins_and_inputs_fill_the_rest)
{
    fresh();
    rl_via6522_set_a(&dev, 0, 0xF0);
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRA, 0x0F);
    rl_via6522_write(&dev, 0, RL_VIA6522_IRA, 0x35);
    CHECK_EQ(r.pa, 0xF5);
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_IRA), 0xF5);
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRB, 0xFF);
    rl_via6522_write(&dev, 0, RL_VIA6522_IRB, 0x5A);
    CHECK_EQ(rl_via6522_read(&dev, 0, RL_VIA6522_IRB), 0x5A);
}

TEST(timer1_one_shot_interrupts_n_plus_2_clocks_after_the_high_write)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_IER, 0xC0);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 10);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(1), RL_VIA6522_T1CL), 10);
    CHECK_EQ(rl_via6522_read(&dev, CLK(2), RL_VIA6522_T1CL), 9);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(11), RL_VIA6522_T1CL), 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(11), RL_VIA6522_IFR) & 0x40, 0);
    CHECK(!rl_via6522_irq(&dev));
    CHECK_EQ(rl_via6522_peek(&dev, CLK(12), RL_VIA6522_IFR), 0xC0);
    CHECK(rl_via6522_irq(&dev));
    CHECK_EQ(rl_via6522_peek(&dev, CLK(12), RL_VIA6522_T1CH), 0xFF);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(12), RL_VIA6522_T1CL), 0xFF);
    CHECK_EQ(rl_via6522_read(&dev, CLK(12), RL_VIA6522_T1CL), 0xFF);
    CHECK(!rl_via6522_irq(&dev));
    CHECK_EQ(rl_via6522_peek(&dev, CLK(40), RL_VIA6522_IFR), 0);
}

TEST(timer1_counter_holds_for_one_clock_then_counts_down)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 0x34);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0x12);
    CHECK_EQ(rl_via6522_t1_value(&dev, 0), 0x1234);
    CHECK_EQ(rl_via6522_t1_value(&dev, 1), 0x1234);
    CHECK_EQ(rl_via6522_t1_value(&dev, 2), 0x1233);
    CHECK_EQ(rl_via6522_t1_value(&dev, CLK(0x1235)), 0x0000);
    CHECK_EQ(rl_via6522_t1_value(&dev, CLK(0x1236)), 0xFFFF);
}

TEST(timer1_free_run_reloads_with_period_n_plus_2)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x40);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 6);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    for (int k = 1; k <= 5; k++) {
        uint64_t t = (uint64_t)k * 8;
        CHECK_EQ(rl_via6522_peek(&dev, CLK(t - 1), RL_VIA6522_IFR) & 0x40, 0);
        CHECK_EQ(rl_via6522_peek(&dev, CLK(t), RL_VIA6522_IFR) & 0x40, 0x40);
        rl_via6522_write(&dev, CLK(t), RL_VIA6522_IFR, 0x40);
    }
}

TEST(timer1_pb7_goes_low_on_load_and_toggles_each_timeout)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRB, 0x80);
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0xC0);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 4);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(1), RL_VIA6522_IRB) & 0x80, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(5), RL_VIA6522_IRB) & 0x80, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(6), RL_VIA6522_IRB) & 0x80, 0x80);
    CHECK_EQ(r.pb & 0x80, 0x80);
    CHECK_EQ(rl_via6522_read(&dev, CLK(12), RL_VIA6522_IRB) & 0x80, 0);
    CHECK_EQ(r.pb & 0x80, 0);
    CHECK_EQ(rl_via6522_drive_b(&dev) & 0x80, 0);
}

TEST(timer1_pb7_reaches_the_out_b_hook_with_the_timer_cause)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRB, 0x80);
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0xC0);
    CHECK_EQ(r.pb_cause, RL_VIA6522_CAUSE_CONTROL);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 4);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    CHECK_EQ(r.pb_cause, RL_VIA6522_CAUSE_CONTROL);
    CHECK_EQ(r.pb & 0x80, 0);
    CHECK_EQ(r.pb_timer_edges, 0);
    rl_via6522_catch_up(&dev, CLK(5));
    CHECK_EQ(r.pb_timer_edges, 0);
    rl_via6522_catch_up(&dev, CLK(6));
    CHECK_EQ(r.pb_timer_edges, 1);
    CHECK_EQ(r.pb_cause, RL_VIA6522_CAUSE_TIMER);
    CHECK_EQ(r.pb & 0x80, 0x80);
    rl_via6522_catch_up(&dev, CLK(12));
    CHECK_EQ(r.pb_timer_edges, 2);
    CHECK_EQ(r.pb & 0x80, 0);
    rl_via6522_write(&dev, CLK(13), RL_VIA6522_IRB, 0x00);
    CHECK_EQ(r.pb_cause, RL_VIA6522_CAUSE_WRITE);
    CHECK_EQ(r.pb_timer_edges, 2);
}

TEST(port_writes_report_the_write_cause_on_both_ports)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRA, 0xFF);
    CHECK_EQ(r.pa_cause, RL_VIA6522_CAUSE_WRITE);
    r.pa_cause = RL_VIA6522_CAUSE_TIMER;
    rl_via6522_write(&dev, 0, RL_VIA6522_IRA, 0x12);
    CHECK_EQ(r.pa_cause, RL_VIA6522_CAUSE_WRITE);
    r.pa_cause = RL_VIA6522_CAUSE_TIMER;
    rl_via6522_write(&dev, 0, RL_VIA6522_IRA_NH, 0x34);
    CHECK_EQ(r.pa_cause, RL_VIA6522_CAUSE_WRITE);
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRB, 0xFF);
    CHECK_EQ(r.pb_cause, RL_VIA6522_CAUSE_WRITE);
}

TEST(timer1_one_shot_pb7_stays_high_after_the_timeout)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_DDRB, 0x80);
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x80);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 3);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(4), RL_VIA6522_IRB) & 0x80, 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(5), RL_VIA6522_IRB) & 0x80, 0x80);
    CHECK_EQ(rl_via6522_read(&dev, CLK(50), RL_VIA6522_IRB) & 0x80, 0x80);
}

TEST(timer1_latch_write_does_not_start_the_timer_and_t1lh_clears_the_flag)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 2);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(4), RL_VIA6522_IFR), 0x40);
    rl_via6522_write(&dev, CLK(4), RL_VIA6522_T1LH, 0x01);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(4), RL_VIA6522_IFR), 0);
    CHECK_EQ(rl_via6522_read(&dev, CLK(4), RL_VIA6522_T1LL), 2);
    CHECK_EQ(rl_via6522_read(&dev, CLK(4), RL_VIA6522_T1LH), 1);
}

TEST(timer2_one_shot_interrupts_n_plus_2_clocks_after_the_high_write)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CL, 5);
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CH, 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(6), RL_VIA6522_IFR) & 0x20, 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(7), RL_VIA6522_IFR) & 0x20, 0x20);
    CHECK_EQ(rl_via6522_read(&dev, CLK(7), RL_VIA6522_T2CL) , 0xFF);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(7), RL_VIA6522_IFR) & 0x20, 0);
}

TEST(timer2_counts_down_each_clock_and_rolls_over_without_reinterrupting)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CL, 0x10);
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CH, 0);
    CHECK_EQ(rl_via6522_t2_value(&dev, CLK(1)), 0x10);
    CHECK_EQ(rl_via6522_t2_value(&dev, CLK(5)), 0x0C);
    rl_via6522_read(&dev, CLK(0x12), RL_VIA6522_T2CL);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(0x13), RL_VIA6522_IFR) & 0x20, 0);
    CHECK_EQ(rl_via6522_t2_value(&dev, CLK(0x13)), 0xFFFE);
}

TEST(timer2_pulse_counting_interrupts_on_the_third_falling_edge_of_pb6)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x20);
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CL, 2);
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CH, 0);
    for (int k = 0; k < 2; k++) {
        rl_via6522_set_b_line(&dev, CLK(2 + 2 * k), 6, true);
        rl_via6522_set_b_line(&dev, CLK(3 + 2 * k), 6, false);
    }
    CHECK_EQ(rl_via6522_peek(&dev, CLK(8), RL_VIA6522_IFR) & 0x20, 0);
    CHECK_EQ(rl_via6522_t2_value(&dev, CLK(8)), 0);
    rl_via6522_set_b_line(&dev, CLK(8), 6, true);
    rl_via6522_set_b_line(&dev, CLK(9), 6, false);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(9), RL_VIA6522_IFR) & 0x20, 0x20);
}

TEST(ca1_active_edge_sets_the_flag_and_reading_port_a_clears_it)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_IER, 0x82);
    rl_via6522_set_ca1(&dev, 0, true);
    CHECK_EQ(rl_via6522_peek(&dev, 0, RL_VIA6522_IFR) & 0x02, 0);
    rl_via6522_set_ca1(&dev, CLK(3), false);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(3), RL_VIA6522_IFR), 0x82);
    CHECK(rl_via6522_irq(&dev));
    rl_via6522_read(&dev, CLK(4), RL_VIA6522_IRA);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(4), RL_VIA6522_IFR), 0);
    CHECK(!rl_via6522_irq(&dev));
}

TEST(ca1_rising_edge_is_selected_by_pcr_bit_0)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x01);
    rl_via6522_set_ca1(&dev, 2, true);
    CHECK_EQ(rl_via6522_peek(&dev, 2, RL_VIA6522_IFR), 0x02);
}

TEST(ca1_edge_latches_port_a_when_latching_is_enabled)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x01);
    rl_via6522_set_a(&dev, 0, 0x11);
    rl_via6522_set_ca1(&dev, 2, true);
    rl_via6522_set_ca1(&dev, 4, false);
    rl_via6522_set_a(&dev, 6, 0x22);
    CHECK_EQ(rl_via6522_read(&dev, 8, RL_VIA6522_IRA), 0x11);
}

TEST(ca2_input_modes_use_the_independent_interrupt_flag)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x06);
    rl_via6522_set_ca2(&dev, 2, true);
    CHECK_EQ(rl_via6522_peek(&dev, 2, RL_VIA6522_IFR), 0x01);
    rl_via6522_read(&dev, 4, RL_VIA6522_IRA);
    CHECK_EQ(rl_via6522_peek(&dev, 4, RL_VIA6522_IFR), 0x01);
    rl_via6522_write(&dev, 6, RL_VIA6522_IFR, 0x01);
    CHECK_EQ(rl_via6522_peek(&dev, 6, RL_VIA6522_IFR), 0);
}

TEST(ca2_handshake_output_goes_low_on_port_a_access_and_high_on_ca1)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x08);
    CHECK(r.ca2_edges == 0);
    rl_via6522_read(&dev, CLK(4), RL_VIA6522_IRA);
    CHECK(!r.ca2);
    CHECK_EQ(r.ca2_edges, 1);
    rl_via6522_set_ca1(&dev, CLK(10), true);
    rl_via6522_set_ca1(&dev, CLK(11), false);
    CHECK(r.ca2);
    CHECK_EQ(r.ca2_edges, 2);
}

TEST(ca2_pulse_output_is_low_for_one_clock)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x0A);
    rl_via6522_write(&dev, CLK(4), RL_VIA6522_IRA, 0x55);
    CHECK_EQ(r.ca2_edges, 1);
    CHECK_EQ(r.ca2_time[0], CLK(4));
    rl_via6522_catch_up(&dev, CLK(6));
    CHECK_EQ(r.ca2_edges, 2);
    CHECK(r.ca2);
    CHECK_EQ(r.ca2_time[1], CLK(5));
}

TEST(ca2_manual_output_follows_pcr_bit_1)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x0C);
    CHECK(!r.ca2);
    rl_via6522_write(&dev, 2, RL_VIA6522_PCR, 0x0E);
    CHECK(r.ca2);
}

TEST(cb1_edge_latches_port_b_and_cb2_handshake_follows_port_b_writes)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_PCR, 0x80);
    rl_via6522_write(&dev, CLK(2), RL_VIA6522_IRB, 0x00);
    CHECK_EQ(r.cb2_n, 1);
    CHECK_EQ(r.cb2_bits[0], 0);
    rl_via6522_set_cb1(&dev, CLK(4), true);
    rl_via6522_set_cb1(&dev, CLK(5), false);
    CHECK_EQ(r.cb2_n, 2);
    CHECK_EQ(r.cb2_bits[1], 1);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(5), RL_VIA6522_IFR) & 0x10, 0x10);
}

TEST(ier_set_and_clear_gate_the_irq_line)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 1);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    rl_via6522_catch_up(&dev, CLK(5));
    CHECK(!rl_via6522_irq(&dev));
    rl_via6522_write(&dev, CLK(5), RL_VIA6522_IER, 0xC0);
    CHECK(rl_via6522_irq(&dev));
    CHECK_EQ(r.irq_edges, 1);
    rl_via6522_write(&dev, CLK(6), RL_VIA6522_IER, 0x40);
    CHECK(!rl_via6522_irq(&dev));
    CHECK_EQ(rl_via6522_peek(&dev, CLK(6), RL_VIA6522_IFR), 0x40);
}

TEST(shift_out_under_phi2_sends_the_byte_msb_first_and_interrupts)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x18);
    rl_via6522_write(&dev, CLK(1), RL_VIA6522_SR, 0xA5);
    rl_via6522_catch_up(&dev, CLK(40));
    static const uint8_t want[8] = { 1, 0, 1, 0, 0, 1, 0, 1 };
    CHECK_EQ(r.cb2_n, 8);
    for (int i = 0; i < 8; i++)
        CHECK_EQ(r.cb2_bits[i], want[i]);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(40), RL_VIA6522_IFR) & 0x04, 0x04);
    CHECK_EQ(rl_via6522_read(&dev, CLK(40), RL_VIA6522_SR), 0xA5);
}

TEST(shift_out_stops_after_eight_bits_with_cb2_holding_the_last_bit)
{
    static const uint8_t acrs[2] = { 0x18, 0x14 };
    for (int m = 0; m < 2; m++) {
        fresh();
        if (m != 0)
            rl_via6522_write(&dev, 0, RL_VIA6522_T2CL, 2);
        rl_via6522_write(&dev, 0, RL_VIA6522_ACR, acrs[m]);
        rl_via6522_write(&dev, CLK(1), RL_VIA6522_SR, 0xA5);
        rl_via6522_catch_up(&dev, CLK(1200));
        CHECK_EQ(r.cb2_n, 8);
        CHECK_EQ(r.cb2_bits[7], 1);
        CHECK(dev.s.out_cb2);
        CHECK(dev.s.shift_done);
        CHECK_EQ(dev.s.shift_counter, 0);
        bool cb1 = dev.s.out_cb1;
        rl_via6522_catch_up(&dev, CLK(5000));
        CHECK_EQ(r.cb2_n, 8);
        CHECK(dev.s.out_cb2);
        CHECK_EQ(dev.s.out_cb1, cb1);
        CHECK_EQ(rl_via6522_peek(&dev, CLK(5000), RL_VIA6522_IFR) & 0x04, 0x04);
    }
}

TEST(shift_out_stop_holds_a_low_last_bit_too)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x18);
    rl_via6522_write(&dev, CLK(1), RL_VIA6522_SR, 0xA4);
    rl_via6522_catch_up(&dev, CLK(500));
    CHECK_EQ(r.cb2_n, 8);
    CHECK_EQ(r.cb2_bits[7], 0);
    CHECK(!dev.s.out_cb2);
}

TEST(shift_in_under_phi2_collects_cb2_on_each_clock_pulse)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x08);
    rl_via6522_read(&dev, CLK(1), RL_VIA6522_SR);
    static const uint8_t bits[8] = { 1, 1, 0, 0, 1, 0, 1, 0 };
    for (int i = 0; i < 8; i++) {
        rl_via6522_set_cb2(&dev, CLK(2 + 2 * i), bits[i]);
        rl_via6522_catch_up(&dev, CLK(2 + 2 * i) + CLK(2));
    }
    rl_via6522_catch_up(&dev, CLK(60));
    CHECK_EQ(rl_via6522_peek(&dev, CLK(60), RL_VIA6522_IFR) & 0x04, 0x04);
}

TEST(shift_out_external_clock_shifts_on_cb1_falling_edges)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x1C);
    rl_via6522_write(&dev, CLK(1), RL_VIA6522_SR, 0x81);
    rl_via6522_set_cb1(&dev, CLK(2), true);
    for (int i = 0; i < 8; i++) {
        rl_via6522_set_cb1(&dev, CLK(4 + 4 * i), false);
        rl_via6522_set_cb1(&dev, CLK(6 + 4 * i), true);
    }
    CHECK_EQ(r.cb2_n, 8);
    CHECK_EQ(r.cb2_bits[0], 1);
    CHECK_EQ(r.cb2_bits[7], 1);
    CHECK_EQ(r.cb2_bits[1], 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(40), RL_VIA6522_IFR) & 0x04, 0x04);
}

TEST(shift_in_external_clock_interrupts_after_eight_cb1_rising_edges)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x0C);
    rl_via6522_read(&dev, CLK(1), RL_VIA6522_SR);
    for (int i = 0; i < 8; i++) {
        rl_via6522_set_cb2(&dev, CLK(2 + 4 * i), (i & 1) == 0);
        rl_via6522_set_cb1(&dev, CLK(3 + 4 * i), true);
        rl_via6522_set_cb1(&dev, CLK(5 + 4 * i), false);
    }
    CHECK_EQ(rl_via6522_peek(&dev, CLK(40), RL_VIA6522_IFR) & 0x04, 0x04);
    CHECK_EQ(rl_via6522_read(&dev, CLK(40), RL_VIA6522_SR), 0xAA);
}

TEST(shift_out_free_run_on_t2_never_interrupts)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_ACR, 0x10);
    rl_via6522_write(&dev, 0, RL_VIA6522_T2CL, 2);
    rl_via6522_write(&dev, CLK(1), RL_VIA6522_SR, 0xF0);
    rl_via6522_catch_up(&dev, CLK(400));
    CHECK(r.cb2_n > 16);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(400), RL_VIA6522_IFR) & 0x04, 0);
}

TEST(save_and_restore_carry_a_running_timer)
{
    fresh();
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CL, 20);
    rl_via6522_write(&dev, 0, RL_VIA6522_T1CH, 0);
    rl_via6522_catch_up(&dev, CLK(5));
    rl_via6522_state st;
    rl_via6522_save(&dev, &st);
    fresh();
    rl_via6522_restore(&dev, &st);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(21), RL_VIA6522_IFR) & 0x40, 0);
    CHECK_EQ(rl_via6522_peek(&dev, CLK(22), RL_VIA6522_IFR) & 0x40, 0x40);
}

static uint8_t pins_a(void *ctx, uint64_t time)
{
    (void)ctx;
    return (uint8_t)time;
}

TEST(read_hook_supplies_port_a_input_pins_at_the_access_time)
{
    fresh();
    dev.read_a = pins_a;
    CHECK_EQ(rl_via6522_read(&dev, 0x42, RL_VIA6522_IRA), 0x42);
    rl_via6522_write(&dev, 0x50, RL_VIA6522_DDRA, 0x0F);
    rl_via6522_write(&dev, 0x51, RL_VIA6522_IRA, 0x05);
    CHECK_EQ(rl_via6522_read(&dev, 0x52, RL_VIA6522_IRA), 0x55);
}

TEST(ifr_bit_7_follows_any_enabled_flag_and_writes_clear_flags)
{
    fresh();
    rl_via6522_set_ca1(&dev, 1, true);
    rl_via6522_set_ca1(&dev, 2, false);
    CHECK_EQ(rl_via6522_peek(&dev, 2, RL_VIA6522_IFR), 0x02);
    rl_via6522_write(&dev, 3, RL_VIA6522_IER, 0x82);
    CHECK_EQ(rl_via6522_peek(&dev, 3, RL_VIA6522_IFR), 0x82);
    rl_via6522_write(&dev, 4, RL_VIA6522_IFR, 0x02);
    CHECK_EQ(rl_via6522_peek(&dev, 4, RL_VIA6522_IFR), 0);
}

TEST(next_event_reports_the_nearest_timer)
{
    fresh();
    CHECK(rl_via6522_next_event(&dev) == RL_VIA6522_NEVER);
    rl_via6522_write(&dev, CLK(10), RL_VIA6522_T1CL, 8);
    rl_via6522_write(&dev, CLK(10), RL_VIA6522_T1CH, 0);
    CHECK_EQ(rl_via6522_next_event(&dev), CLK(20));
}
