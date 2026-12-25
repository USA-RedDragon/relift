/**
 * @file cia_test.c
 * @brief The 6526, 6526A and 8520 CIA: timer A one-shot and continuous
 * underflow to the cycle, the IRQ cycle on the 6526 against the 6526A, ICR
 * reads and their per-model quirks, force load, timer B counting timer A
 * underflows, the PB6 and PB7 outputs, BCD time of day with alarm against
 * the 8520's binary counter, the serial port in both directions, port
 * direction masking, the /PC handshake and next_event bounds, with expected
 * cycles derived from the pipeline in MAME's mos6526.cpp: a start written
 * at cycle t with the latch loaded underflows at t + latch + 2 and every
 * latch + 1 cycles after.
 */
#include "runner.h"
#include "cia.h"

#include <string.h>

#define MAX_EVENTS 256

typedef enum {
    EV_IRQ,
    EV_PC,
    EV_CNT,
    EV_SP,
    EV_PA,
    EV_PB,
} ev_kind;

typedef struct {
    ev_kind kind;
    uint64_t cycle;
    unsigned value;
} event;

typedef struct {
    rl_cia cia;
    event ev[MAX_EVENTS];
    unsigned count;
    uint8_t pa_pins;
    uint8_t pb_pins;
} rig;

static void record(rig *r, ev_kind kind, uint64_t cycle, unsigned value)
{
    if (r->count < MAX_EVENTS) {
        r->ev[r->count].kind = kind;
        r->ev[r->count].cycle = cycle;
        r->ev[r->count].value = value;
        r->count++;
    }
}

static void on_irq(void *u, uint64_t c, bool v)
{
    record(u, EV_IRQ, c, v);
}

static void on_pc(void *u, uint64_t c, bool v)
{
    record(u, EV_PC, c, v);
}

static void on_cnt(void *u, uint64_t c, bool v)
{
    record(u, EV_CNT, c, v);
}

static void on_sp(void *u, uint64_t c, bool v)
{
    record(u, EV_SP, c, v);
}

static void on_pa(void *u, uint64_t c, uint8_t v)
{
    record(u, EV_PA, c, v);
}

static void on_pb(void *u, uint64_t c, uint8_t v)
{
    record(u, EV_PB, c, v);
}

static uint8_t pa_in(void *u)
{
    return ((rig *)u)->pa_pins;
}

static uint8_t pb_in(void *u)
{
    return ((rig *)u)->pb_pins;
}

static void rig_init(rig *r, rl_cia_model model)
{
    memset(r, 0, sizeof *r);
    r->pa_pins = 0xff;
    r->pb_pins = 0xff;
    rl_cia_pins pins = {
        .user = r,
        .irq = on_irq,
        .pc = on_pc,
        .cnt = on_cnt,
        .sp = on_sp,
        .pa_write = on_pa,
        .pb_write = on_pb,
        .pa_read = pa_in,
        .pb_read = pb_in,
    };
    rl_cia_init(&r->cia, model, &pins, 0);
    r->count = 0;
}

static void wr(rig *r, uint64_t cycle, unsigned reg, uint8_t v)
{
    rl_cia_run(&r->cia, cycle);
    rl_cia_write(&r->cia, reg, v);
}

static uint8_t rd(rig *r, uint64_t cycle, unsigned reg)
{
    rl_cia_run(&r->cia, cycle);
    return rl_cia_read(&r->cia, reg);
}

static uint8_t pk(rig *r, uint64_t cycle, unsigned reg)
{
    rl_cia_run(&r->cia, cycle);
    return rl_cia_peek(&r->cia, reg);
}

static void load_a(rig *r, uint64_t cycle, uint16_t latch)
{
    wr(r, cycle, RL_CIA_TA_LO, (uint8_t)latch);
    wr(r, cycle, RL_CIA_TA_HI, (uint8_t)(latch >> 8));
}

static void load_b(rig *r, uint64_t cycle, uint16_t latch)
{
    wr(r, cycle, RL_CIA_TB_LO, (uint8_t)latch);
    wr(r, cycle, RL_CIA_TB_HI, (uint8_t)(latch >> 8));
}

static unsigned find(const rig *r, ev_kind kind, unsigned nth, uint64_t *cycle, unsigned *value)
{
    for (unsigned i = 0; i < r->count; i++) {
        if (r->ev[i].kind == kind && nth-- == 0) {
            *cycle = r->ev[i].cycle;
            *value = r->ev[i].value;
            return 1;
        }
    }
    return 0;
}

static unsigned count_kind(const rig *r, ev_kind kind)
{
    unsigned n = 0;
    for (unsigned i = 0; i < r->count; i++) {
        n += r->ev[i].kind == kind;
    }
    return n;
}

#define EXPECT_EV(r, kind, nth, want_cycle, want_value)                         \
    do {                                                                        \
        uint64_t ev_c_ = 0;                                                     \
        unsigned ev_v_ = 0;                                                     \
        CHECK(find((r), (kind), (nth), &ev_c_, &ev_v_));                        \
        CHECK_EQ(ev_c_, (want_cycle));                                          \
        CHECK_EQ(ev_v_, (want_value));                                          \
    } while (0)

TEST(cia_timer_a_continuous_underflows_every_latch_plus_one_cycles)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 10);
    CHECK_EQ(pk(&r, 60, RL_CIA_TA_LO), 10);
    wr(&r, 100, RL_CIA_CRA, 0x03);
    rl_cia_run(&r.cia, 140);
    EXPECT_EV(&r, EV_PB, 0, 100, 0xbf);
    EXPECT_EV(&r, EV_PB, 1, 112, 0xff);
    EXPECT_EV(&r, EV_PB, 2, 113, 0xbf);
    EXPECT_EV(&r, EV_PB, 3, 123, 0xff);
    EXPECT_EV(&r, EV_PB, 4, 124, 0xbf);
    EXPECT_EV(&r, EV_PB, 5, 134, 0xff);
    CHECK_EQ(count_kind(&r, EV_PB), 7);
}

TEST(cia_timer_a_one_shot_underflows_once_and_stops)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 10);
    wr(&r, 100, RL_CIA_CRA, 0x0b);
    CHECK_EQ(pk(&r, 111, RL_CIA_CRA) & 1, 1);
    rl_cia_run(&r.cia, 112);
    CHECK_EQ(pk(&r, 112, RL_CIA_CRA) & 1, 0);
    rl_cia_run(&r.cia, 300);
    EXPECT_EV(&r, EV_PB, 1, 112, 0xff);
    EXPECT_EV(&r, EV_PB, 2, 113, 0xbf);
    CHECK_EQ(count_kind(&r, EV_PB), 3);
    CHECK_EQ(pk(&r, 300, RL_CIA_TA_LO), 10);
}

TEST(cia_irq_asserts_a_cycle_later_on_the_6526_than_the_6526a)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_6526A);
    rig_init(&b, RL_CIA_6526);
    rig *both[2] = {&a, &b};
    for (int i = 0; i < 2; i++) {
        load_a(both[i], 50, 10);
        wr(both[i], 60, RL_CIA_IMR, 0x81);
        wr(both[i], 100, RL_CIA_CRA, 0x01);
        rl_cia_run(&both[i]->cia, 130);
    }
    EXPECT_EV(&a, EV_IRQ, 0, 113, 1);
    EXPECT_EV(&b, EV_IRQ, 0, 114, 1);
    CHECK_EQ(pk(&a, 130, RL_CIA_ICR) & 0x81, 0x81);
    CHECK_EQ(pk(&b, 130, RL_CIA_ICR) & 0x81, 0x81);
}

TEST(cia_icr_read_clears_flags_and_releases_irq_per_model)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_6526A);
    rig_init(&b, RL_CIA_6526);
    rig *both[2] = {&a, &b};
    for (int i = 0; i < 2; i++) {
        load_a(both[i], 50, 10);
        wr(both[i], 60, RL_CIA_IMR, 0x81);
        wr(both[i], 100, RL_CIA_CRA, 0x09);
        CHECK_EQ(rd(both[i], 120, RL_CIA_ICR), 0x81);
    }
    CHECK_EQ(rd(&a, 121, RL_CIA_ICR), 0x81);
    CHECK_EQ(rd(&a, 122, RL_CIA_ICR), 0x00);
    CHECK_EQ(rd(&b, 121, RL_CIA_ICR), 0x80);
    CHECK_EQ(rd(&b, 122, RL_CIA_ICR), 0x00);
    rl_cia_run(&a.cia, 124);
    rl_cia_run(&b.cia, 124);
    EXPECT_EV(&a, EV_IRQ, 1, 121, 0);
    EXPECT_EV(&b, EV_IRQ, 1, 122, 0);
    CHECK(!rl_cia_irq_r(&a.cia));
    CHECK(!rl_cia_irq_r(&b.cia));
}

TEST(cia_icr_read_swallows_a_following_timer_b_flag_only_on_the_6526)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_6526A);
    rig_init(&b, RL_CIA_6526);
    rig *both[2] = {&a, &b};
    for (int i = 0; i < 2; i++) {
        load_b(both[i], 50, 10);
        wr(both[i], 100, RL_CIA_CRB, 0x01);
        CHECK_EQ(rd(both[i], 111, RL_CIA_ICR), 0x00);
        CHECK_EQ(pk(both[i], 112, RL_CIA_ICR) & 0x02, 0x02);
    }
    CHECK_EQ(pk(&a, 113, RL_CIA_ICR) & 0x02, 0x02);
    CHECK_EQ(pk(&b, 113, RL_CIA_ICR) & 0x02, 0x00);
}

TEST(cia_force_load_reloads_the_counter_two_cycles_later)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 0x1000);
    wr(&r, 100, RL_CIA_CRA, 0x01);
    wr(&r, 200, RL_CIA_TA_LO, 0x34);
    CHECK(pk(&r, 200, RL_CIA_TA_HI) != 0x10 || pk(&r, 200, RL_CIA_TA_LO) != 0x34);
    wr(&r, 210, RL_CIA_CRA, 0x11);
    CHECK_EQ(pk(&r, 210, RL_CIA_CRA) & 0x10, 0);
    CHECK(pk(&r, 211, RL_CIA_TA_HI) != 0x10 || pk(&r, 211, RL_CIA_TA_LO) != 0x34);
    CHECK_EQ(pk(&r, 212, RL_CIA_TA_HI), 0x10);
    CHECK_EQ(pk(&r, 212, RL_CIA_TA_LO), 0x34);
}

TEST(cia_timer_b_counts_timer_a_underflows)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 3);
    load_b(&r, 50, 2);
    wr(&r, 90, RL_CIA_CRB, 0x43);
    wr(&r, 100, RL_CIA_CRA, 0x01);
    CHECK_EQ(pk(&r, 105, RL_CIA_ICR) & 0x03, 0x01);
    CHECK_EQ(pk(&r, 113, RL_CIA_ICR) & 0x02, 0x00);
    CHECK_EQ(pk(&r, 114, RL_CIA_ICR) & 0x02, 0x02);
    rl_cia_run(&r.cia, 130);
    EXPECT_EV(&r, EV_PB, 0, 90, 0x7f);
    EXPECT_EV(&r, EV_PB, 1, 114, 0xff);
    EXPECT_EV(&r, EV_PB, 2, 115, 0x7f);
}

TEST(cia_pb6_toggle_output_flips_on_each_timer_a_underflow)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 10);
    wr(&r, 100, RL_CIA_CRA, 0x07);
    rl_cia_run(&r.cia, 140);
    EXPECT_EV(&r, EV_PB, 0, 112, 0xbf);
    EXPECT_EV(&r, EV_PB, 1, 123, 0xff);
    EXPECT_EV(&r, EV_PB, 2, 134, 0xbf);
    CHECK_EQ(count_kind(&r, EV_PB), 3);
}

TEST(cia_port_b_read_shows_the_timer_outputs_over_the_pins)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 10);
    wr(&r, 100, RL_CIA_CRA, 0x07);
    r.pb_pins = 0x00;
    CHECK_EQ(rd(&r, 105, RL_CIA_PRB), 0x40);
    CHECK_EQ(rd(&r, 112, RL_CIA_PRB), 0x00);
}

TEST(cia_6526_time_of_day_counts_bcd_and_rolls_the_hour)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    CHECK_EQ(pk(&r, 0, RL_CIA_TOD_HR), 0xff);
    wr(&r, 10, RL_CIA_TOD_HR, 0x11);
    wr(&r, 11, RL_CIA_TOD_MIN, 0x59);
    wr(&r, 12, RL_CIA_TOD_SEC, 0x59);
    wr(&r, 13, RL_CIA_TOD_10THS, 0x09);
    uint64_t t = 20;
    for (int i = 0; i < 5; i++) {
        rl_cia_run(&r.cia, t);
        rl_cia_tod_pulse(&r.cia);
        t += 8;
    }
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_HR), 0x11);
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_10THS), 0x09);
    rl_cia_run(&r.cia, t);
    rl_cia_tod_pulse(&r.cia);
    t += 8;
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_HR), 0x92);
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_MIN), 0x00);
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_SEC), 0x00);
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_10THS), 0x00);
}

TEST(cia_6526_time_of_day_divider_follows_the_50hz_bit)
{
    rig r;
    rig_init(&r, RL_CIA_6526);
    wr(&r, 5, RL_CIA_CRA, 0x80);
    wr(&r, 10, RL_CIA_TOD_HR, 0x01);
    wr(&r, 11, RL_CIA_TOD_10THS, 0x00);
    uint64_t t = 20;
    for (int i = 0; i < 5; i++) {
        rl_cia_run(&r.cia, t);
        rl_cia_tod_pulse(&r.cia);
        t += 8;
    }
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_HR), 0x01);
    CHECK_EQ(rd(&r, t, RL_CIA_TOD_10THS), 0x01);
}

TEST(cia_6526_time_of_day_alarm_raises_its_interrupt)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    wr(&r, 5, RL_CIA_CRB, 0x80);
    wr(&r, 6, RL_CIA_TOD_HR, 0x92);
    wr(&r, 7, RL_CIA_TOD_MIN, 0x00);
    wr(&r, 8, RL_CIA_TOD_SEC, 0x00);
    wr(&r, 9, RL_CIA_TOD_10THS, 0x00);
    wr(&r, 10, RL_CIA_CRB, 0x00);
    wr(&r, 11, RL_CIA_IMR, 0x84);
    wr(&r, 12, RL_CIA_TOD_HR, 0x11);
    wr(&r, 13, RL_CIA_TOD_MIN, 0x59);
    wr(&r, 14, RL_CIA_TOD_SEC, 0x59);
    wr(&r, 15, RL_CIA_TOD_10THS, 0x09);
    uint64_t t = 20;
    for (int i = 0; i < 6; i++) {
        rl_cia_run(&r.cia, t);
        CHECK(!rl_cia_irq_r(&r.cia));
        rl_cia_tod_pulse(&r.cia);
        t += 8;
    }
    rl_cia_run(&r.cia, t);
    CHECK(rl_cia_irq_r(&r.cia));
    CHECK_EQ(rd(&r, t, RL_CIA_ICR) & 0x84, 0x84);
}

TEST(cia_6526_time_of_day_latches_on_hour_read_until_tenths_read)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    wr(&r, 10, RL_CIA_TOD_HR, 0x03);
    wr(&r, 11, RL_CIA_TOD_MIN, 0x20);
    wr(&r, 12, RL_CIA_TOD_SEC, 0x10);
    wr(&r, 13, RL_CIA_TOD_10THS, 0x04);
    CHECK_EQ(rd(&r, 20, RL_CIA_TOD_HR), 0x03);
    for (int i = 0; i < 6; i++) {
        rl_cia_run(&r.cia, 30 + 8 * (uint64_t)i);
        rl_cia_tod_pulse(&r.cia);
    }
    CHECK_EQ(rd(&r, 100, RL_CIA_TOD_10THS), 0x04);
    CHECK_EQ(rd(&r, 101, RL_CIA_TOD_10THS), 0x05);
}

TEST(cia_8520_time_of_day_is_a_binary_counter_with_a_rippling_carry)
{
    rig r;
    rig_init(&r, RL_CIA_8520);
    CHECK_EQ(pk(&r, 0, RL_CIA_TOD_HR), 0xff);
    wr(&r, 5, RL_CIA_CRB, 0x80);
    wr(&r, 6, RL_CIA_TOD_10THS, 0x00);
    wr(&r, 7, RL_CIA_TOD_SEC, 0x00);
    wr(&r, 8, RL_CIA_TOD_MIN, 0x02);
    wr(&r, 9, RL_CIA_CRB, 0x00);
    wr(&r, 10, RL_CIA_IMR, 0x84);
    wr(&r, 11, RL_CIA_TOD_MIN, 0x01);
    wr(&r, 12, RL_CIA_TOD_SEC, 0xff);
    wr(&r, 13, RL_CIA_TOD_10THS, 0xfe);
    wr(&r, 14, RL_CIA_TOD_HR, 0x55);
    rl_cia_run(&r.cia, 20);
    rl_cia_tod_pulse(&r.cia);
    CHECK_EQ(rd(&r, 30, RL_CIA_TOD_MIN), 0x01);
    CHECK_EQ(rd(&r, 30, RL_CIA_TOD_SEC), 0xff);
    CHECK_EQ(rd(&r, 30, RL_CIA_TOD_10THS), 0xff);
    CHECK(!rl_cia_irq_r(&r.cia));
    rl_cia_tod_pulse(&r.cia);
    CHECK_EQ(rd(&r, 40, RL_CIA_TOD_MIN), 0x02);
    CHECK_EQ(rd(&r, 40, RL_CIA_TOD_SEC), 0x00);
    CHECK_EQ(rd(&r, 40, RL_CIA_TOD_10THS), 0x00);
    CHECK_EQ(rd(&r, 40, RL_CIA_TOD_HR), 0xff);
    rl_cia_run(&r.cia, 60);
    CHECK(rl_cia_irq_r(&r.cia));
    CHECK_EQ(rd(&r, 60, RL_CIA_ICR) & 0x84, 0x84);
}

TEST(cia_serial_out_shifts_eight_bits_msb_first_on_timer_a_underflows)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    load_a(&r, 50, 3);
    wr(&r, 60, RL_CIA_IMR, 0x88);
    wr(&r, 100, RL_CIA_CRA, 0x41);
    wr(&r, 101, RL_CIA_SDR, 0xa5);
    rl_cia_run(&r.cia, 300);
    CHECK_EQ(count_kind(&r, EV_SP), 9);
    CHECK_EQ(count_kind(&r, EV_CNT), 16);
    const unsigned bits[8] = {1, 0, 1, 0, 0, 1, 0, 1};
    EXPECT_EV(&r, EV_SP, 0, 100, 0);
    for (unsigned i = 0; i < 8; i++) {
        uint64_t c;
        unsigned v;
        CHECK(find(&r, EV_SP, i + 1, &c, &v));
        CHECK_EQ(v, bits[i]);
    }
    uint64_t c0;
    uint64_t c1;
    unsigned v;
    CHECK(find(&r, EV_SP, 1, &c0, &v));
    CHECK(find(&r, EV_SP, 2, &c1, &v));
    CHECK_EQ(c0, 100 + 3 + 2);
    CHECK_EQ(c1 - c0, 8);
    CHECK_EQ(pk(&r, 300, RL_CIA_ICR) & 0x88, 0x88);
    CHECK(rl_cia_irq_r(&r.cia));
}

TEST(cia_serial_in_collects_eight_bits_on_cnt_rising_edges)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    const unsigned bits[8] = {0, 1, 0, 1, 1, 0, 1, 0};
    uint64_t t = 10;
    for (unsigned i = 0; i < 8; i++) {
        rl_cia_run(&r.cia, t);
        rl_cia_sp_w(&r.cia, (int)bits[i]);
        rl_cia_cnt_w(&r.cia, 0);
        t += 2;
        rl_cia_run(&r.cia, t);
        rl_cia_cnt_w(&r.cia, 1);
        t += 2;
    }
    uint64_t edge = t - 2;
    CHECK_EQ(pk(&r, edge + 4, RL_CIA_SDR), 0x00);
    CHECK_EQ(pk(&r, edge + 4, RL_CIA_ICR) & 0x08, 0x00);
    CHECK_EQ(pk(&r, edge + 5, RL_CIA_SDR), 0x5a);
    CHECK_EQ(pk(&r, edge + 5, RL_CIA_ICR) & 0x08, 0x08);
}

TEST(cia_ports_mask_reads_and_writes_by_the_direction_registers)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    r.pa_pins = 0x0f;
    r.pb_pins = 0x33;
    wr(&r, 10, RL_CIA_DDRA, 0xf0);
    wr(&r, 11, RL_CIA_PRA, 0xaa);
    CHECK_EQ(rd(&r, 12, RL_CIA_PRA), 0xaf);
    CHECK_EQ(rl_cia_pa_r(&r.cia), 0xaf);
    EXPECT_EV(&r, EV_PA, 0, 10, 0x0f);
    EXPECT_EV(&r, EV_PA, 1, 11, 0xaf);
    wr(&r, 13, RL_CIA_DDRB, 0x0f);
    wr(&r, 14, RL_CIA_PRB, 0xc5);
    CHECK_EQ(rd(&r, 15, RL_CIA_PRB), 0x35);
    CHECK_EQ(rl_cia_pb_r(&r.cia), 0xf5);
    CHECK_EQ(rd(&r, 16, RL_CIA_DDRB), 0x0f);
    wr(&r, 17, RL_CIA_DDRA, 0xff);
    wr(&r, 18, RL_CIA_PRA, 0x3c);
    r.pa_pins = 0xf0;
    CHECK_EQ(rd(&r, 19, RL_CIA_PRA), 0x30);
}

TEST(cia_pc_goes_low_for_the_cycle_after_a_port_b_access)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    wr(&r, 10, RL_CIA_PRB, 0x00);
    rl_cia_run(&r.cia, 20);
    EXPECT_EV(&r, EV_PC, 0, 11, 0);
    EXPECT_EV(&r, EV_PC, 1, 12, 1);
    CHECK_EQ(count_kind(&r, EV_PC), 2);
}

TEST(cia_flag_falling_edge_sets_the_flag_interrupt)
{
    rig r;
    rig_init(&r, RL_CIA_6526A);
    wr(&r, 10, RL_CIA_IMR, 0x90);
    rl_cia_run(&r.cia, 20);
    rl_cia_flag_w(&r.cia, 0);
    rl_cia_run(&r.cia, 30);
    CHECK(rl_cia_irq_r(&r.cia));
    CHECK_EQ(rd(&r, 30, RL_CIA_ICR), 0x90);
    rl_cia_flag_w(&r.cia, 1);
    rl_cia_run(&r.cia, 40);
    CHECK_EQ(rd(&r, 40, RL_CIA_ICR), 0x00);
    CHECK(!rl_cia_irq_r(&r.cia));
}

TEST(cia_8520_timer_high_write_starts_a_stopped_one_shot_but_the_6526a_does_not)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_8520);
    rig_init(&b, RL_CIA_6526A);
    rig *both[2] = {&a, &b};
    for (int i = 0; i < 2; i++) {
        wr(both[i], 10, RL_CIA_CRA, 0x08);
        load_a(both[i], 20, 5);
    }
    CHECK_EQ(pk(&a, 21, RL_CIA_CRA) & 1, 1);
    CHECK_EQ(pk(&b, 21, RL_CIA_CRA) & 1, 0);
    rl_cia_run(&a.cia, 40);
    CHECK_EQ(pk(&a, 40, RL_CIA_CRA) & 1, 0);
    CHECK_EQ(pk(&a, 40, RL_CIA_TA_LO), 5);
    CHECK_EQ(pk(&b, 40, RL_CIA_TA_LO), 5);
}

TEST(cia_8520_control_register_a_has_no_tod_input_bit)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_8520);
    rig_init(&b, RL_CIA_6526A);
    wr(&a, 10, RL_CIA_CRA, 0x80);
    wr(&b, 10, RL_CIA_CRA, 0x80);
    CHECK_EQ(pk(&a, 11, RL_CIA_CRA), 0x00);
    CHECK_EQ(pk(&b, 11, RL_CIA_CRA), 0x80);
}

static bool bounded(rig *r, uint64_t limit)
{
    while (r->cia.cycle < limit) {
        uint64_t next = rl_cia_next_event(&r->cia);
        uint64_t target = next > limit + 1 ? limit : next - 1;
        if (target < r->cia.cycle) {
            target = r->cia.cycle;
        }
        unsigned before = r->count;
        rl_cia_run(&r->cia, target);
        if (r->count != before) {
            return false;
        }
        if (target < limit) {
            rl_cia_run(&r->cia, target + 1);
        }
    }
    return true;
}

TEST(cia_next_event_never_passes_the_next_irq_or_pin_change)
{
    for (int m = 0; m < 3; m++) {
        static const rl_cia_model models[3] = {RL_CIA_6526, RL_CIA_6526A, RL_CIA_8520};
        rig r;
        rig_init(&r, models[m]);
        CHECK_EQ(rl_cia_next_event(&r.cia), UINT64_MAX);
        load_a(&r, 50, 40);
        load_b(&r, 50, 3);
        wr(&r, 60, RL_CIA_IMR, 0x83);
        wr(&r, 70, RL_CIA_CRB, 0x43);
        wr(&r, 100, RL_CIA_CRA, 0x03);
        CHECK(bounded(&r, 100));
        unsigned before = r.count;
        CHECK(bounded(&r, 100));
        CHECK_EQ(r.count, before);
        uint64_t next = rl_cia_next_event(&r.cia);
        CHECK(next > 100);
        CHECK(next <= 100 + 40 + 2);
        rl_cia_run(&r.cia, next - 1);
        CHECK_EQ(r.count, before);
        rl_cia_run(&r.cia, 150);
        CHECK(r.count > before);
    }
}

TEST(cia_next_event_bounds_hold_across_a_busy_script)
{
    for (int m = 0; m < 3; m++) {
        static const rl_cia_model models[3] = {RL_CIA_6526, RL_CIA_6526A, RL_CIA_8520};
        rig r;
        rig_init(&r, models[m]);
        load_a(&r, 20, 7);
        load_b(&r, 20, 5);
        wr(&r, 30, RL_CIA_IMR, 0x8f);
        wr(&r, 40, RL_CIA_CRA, 0x41);
        wr(&r, 41, RL_CIA_SDR, 0x96);
        wr(&r, 42, RL_CIA_CRB, 0x43);
        CHECK(bounded(&r, 400));
        wr(&r, 400, RL_CIA_CRA, 0x00);
        wr(&r, 401, RL_CIA_CRB, 0x00);
        CHECK(bounded(&r, 1000));
        CHECK_EQ(rd(&r, 1000, RL_CIA_ICR) & 0x80, 0x80);
        CHECK(bounded(&r, 1100));
        CHECK_EQ(rl_cia_next_event(&r.cia), UINT64_MAX);
    }
}

TEST(cia_running_a_long_idle_stretch_matches_stepping_it)
{
    rig a;
    rig b;
    rig_init(&a, RL_CIA_6526);
    rig_init(&b, RL_CIA_6526);
    rig *both[2] = {&a, &b};
    for (int i = 0; i < 2; i++) {
        wr(both[i], 10, RL_CIA_TOD_HR, 0x01);
        wr(both[i], 11, RL_CIA_TOD_10THS, 0x00);
        rl_cia_run(&both[i]->cia, 30);
        rl_cia_tod_pulse(&both[i]->cia);
    }
    rl_cia_run(&a.cia, 100003);
    for (uint64_t c = 31; c <= 100003; c++) {
        rl_cia_run(&b.cia, c);
    }
    CHECK_EQ(a.cia.cycle, b.cia.cycle);
    CHECK_EQ(a.cia.tod_div, b.cia.tod_div);
    CHECK_EQ(a.cia.tod, b.cia.tod);
    CHECK_EQ(a.cia.icr, b.cia.icr);
    CHECK_EQ(a.count, b.count);
}
