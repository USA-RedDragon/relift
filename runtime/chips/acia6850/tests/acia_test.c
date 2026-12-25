/**
 * @file acia_test.c
 * @brief The MC6850 at the Atari ST's 500 kHz baud clock (divide by 16, the
 * 31250 baud of MIDI) and with machine-driven clock pins: control register
 * decoding and master reset, exact transmit times of every bit, TDRE and
 * transmit interrupts, CTS, receive of framed characters with exact RDRF
 * times, overrun, parity and framing errors, DCD and its interrupt, word
 * formats, next-event bounds and save states.
 */
#include "acia6850.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#define CLOCK 500000u
#define HALF 1000ull
#define PERIOD 2000ull
#define MAX_EV 256

enum { SRC_TXD, SRC_RTS, SRC_IRQ, SRC_TX };

typedef struct {
    int src;
    uint64_t ns;
    unsigned value;
} ev;

typedef struct {
    rl_acia *a;
    ev log[MAX_EV];
    unsigned count;
} fixture;

static fixture fx;

static void push(int src, uint64_t ns, unsigned v)
{
    if (fx.count < MAX_EV) {
        fx.log[fx.count].src = src;
        fx.log[fx.count].ns = ns;
        fx.log[fx.count].value = v;
        fx.count++;
    }
}

static void on_txd(void *u, uint64_t ns, bool l) { (void)u, push(SRC_TXD, ns, l); }
static void on_rts(void *u, uint64_t ns, bool l) { (void)u, push(SRC_RTS, ns, l); }
static void on_irq(void *u, uint64_t ns, bool l) { (void)u, push(SRC_IRQ, ns, l); }
static void on_tx(void *u, uint64_t ns, uint8_t v) { (void)u, push(SRC_TX, ns, v); }

static void setup(uint32_t clock)
{
    memset(&fx, 0, sizeof fx);
    fx.a = rl_acia_new(clock);
    rl_acia_hooks h = {.txd = on_txd, .rts = on_rts, .irq = on_irq, .tx_byte = on_tx};
    rl_acia_set_hooks(fx.a, &h);
    fx.count = 0;
}

static void teardown(void) { rl_acia_free(fx.a); }

static unsigned count_src(int src)
{
    unsigned n = 0;
    for (unsigned i = 0; i < fx.count; i++)
        n += fx.log[i].src == src;
    return n;
}

static const ev *nth(int src, unsigned n)
{
    for (unsigned i = 0; i < fx.count; i++)
        if (fx.log[i].src == src && n-- == 0)
            return &fx.log[i];
    return NULL;
}

static void edge_pair(uint64_t *t)
{
    rl_acia_rxc_w(fx.a, (*t)++, true);
    rl_acia_txc_w(fx.a, (*t)++, false);
    rl_acia_txc_w(fx.a, (*t)++, true);
    rl_acia_rxc_w(fx.a, (*t)++, false);
}

static void rx_bit_manual(unsigned level, uint64_t *t)
{
    rl_acia_rxd_w(fx.a, (*t)++, level);
    rl_acia_rxc_w(fx.a, (*t)++, true);
    rl_acia_rxc_w(fx.a, (*t)++, false);
}

TEST(new_rejects_bad_clock)
{
    CHECK(rl_acia_new(200000000u) == NULL);
}

TEST(reset_state)
{
    setup(CLOCK);
    CHECK_EQ(rl_acia_peek_status(fx.a), 0x00);
    CHECK(rl_acia_txd(fx.a));
    CHECK(rl_acia_rts(fx.a));
    CHECK(!rl_acia_irq(fx.a));
    CHECK_EQ(rl_acia_next_event(fx.a, 0), UINT64_MAX);
    teardown();
}

TEST(first_master_reset_forces_rts_high)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    CHECK(rl_acia_rts(fx.a));
    rl_acia_control_w(fx.a, 1, 0x03);
    CHECK(!rl_acia_rts(fx.a));
    rl_acia_control_w(fx.a, 2, 0x15);
    CHECK(!rl_acia_rts(fx.a));
    rl_acia_control_w(fx.a, 3, 0x55);
    CHECK(rl_acia_rts(fx.a));
    rl_acia_control_w(fx.a, 4, 0x03);
    CHECK(!rl_acia_rts(fx.a));
    teardown();
}

TEST(leaving_master_reset_shows_tdre)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    CHECK_EQ(rl_acia_status_r(fx.a, 1), 0x00);
    rl_acia_control_w(fx.a, 2, 0x15);
    CHECK_EQ(rl_acia_status_r(fx.a, 3), RL_ACIA_SR_TDRE);
    teardown();
}

TEST(data_write_during_reset_is_ignored)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_data_w(fx.a, 1, 0x42);
    rl_acia_control_w(fx.a, 2, 0x15);
    CHECK_EQ(rl_acia_status_r(fx.a, 3) & RL_ACIA_SR_TDRE, RL_ACIA_SR_TDRE);
    rl_acia_run(fx.a, 100 * PERIOD);
    CHECK_EQ(count_src(SRC_TX), 0);
    teardown();
}

TEST(transmit_bit_times_are_exact)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x15);
    fx.count = 0;
    rl_acia_data_w(fx.a, 0, 0x55);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_TDRE, 0);
    rl_acia_run(fx.a, 400000);
    CHECK_EQ(count_src(SRC_TX), 1);
    CHECK_EQ(nth(SRC_TX, 0)->ns, PERIOD);
    CHECK_EQ(nth(SRC_TX, 0)->value, 0x55);
    CHECK_EQ(count_src(SRC_TXD), 10);
    static const unsigned level[10] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
    for (unsigned i = 0; i < 10; i++) {
        CHECK_EQ(nth(SRC_TXD, i)->ns, PERIOD + 32000ull * i);
        CHECK_EQ(nth(SRC_TXD, i)->value, level[i]);
    }
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_TDRE, RL_ACIA_SR_TDRE);
    teardown();
}

TEST(even_parity_8e1_transmit)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x19);
    rl_acia_data_w(fx.a, 0, 0x07);
    static const unsigned want[11] = {0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 1};
    for (unsigned k = 0; k < 11; k++) {
        rl_acia_run(fx.a, PERIOD + 32000ull * k + 16000);
        CHECK_EQ(rl_acia_txd(fx.a), want[k]);
    }
    teardown();
}

TEST(odd_parity_8o1_transmit)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x1d);
    rl_acia_data_w(fx.a, 0, 0x07);
    rl_acia_run(fx.a, PERIOD + 32000ull * 9 + 16000);
    CHECK(!rl_acia_txd(fx.a));
    teardown();
}

TEST(transmit_interrupt_follows_tdre)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 10, 0x35);
    CHECK(rl_acia_irq(fx.a));
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_IRQ, RL_ACIA_SR_IRQ);
    rl_acia_data_w(fx.a, 20, 0x00);
    CHECK(!rl_acia_irq(fx.a));
    rl_acia_run(fx.a, 3 * PERIOD);
    CHECK(rl_acia_irq(fx.a));
    CHECK_EQ(nth(SRC_IRQ, count_src(SRC_IRQ) - 1)->ns, PERIOD);
    teardown();
}

TEST(transmit_interrupt_masked_by_control_and_by_cts)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 1, 0x15);
    CHECK(!rl_acia_irq(fx.a));
    rl_acia_control_w(fx.a, 2, 0x35);
    CHECK(rl_acia_irq(fx.a));
    rl_acia_cts_w(fx.a, 3, true);
    rl_acia_data_w(fx.a, 4, 0x01);
    CHECK_EQ(rl_acia_status_r(fx.a, 5) & (RL_ACIA_SR_CTS | RL_ACIA_SR_TDRE), RL_ACIA_SR_CTS);
    rl_acia_run(fx.a, 50 * PERIOD);
    CHECK_EQ(count_src(SRC_TX), 0);
    rl_acia_cts_w(fx.a, 50 * PERIOD, false);
    rl_acia_run(fx.a, 54 * PERIOD);
    CHECK_EQ(count_src(SRC_TX), 1);
    teardown();
}

TEST(break_holds_txd_low_when_idle)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x75);
    CHECK(rl_acia_txd(fx.a));
    rl_acia_run(fx.a, 3 * PERIOD);
    CHECK(!rl_acia_txd(fx.a));
    rl_acia_control_w(fx.a, 3 * PERIOD, 0x15);
    rl_acia_run(fx.a, 5 * PERIOD);
    CHECK(rl_acia_txd(fx.a));
    teardown();
}

TEST(receive_sets_rdrf_at_exact_time)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x95);
    CHECK(rl_acia_rx_byte(fx.a, 0xa5));
    uint64_t at = HALF + 135 * PERIOD;
    rl_acia_run(fx.a, at - 1);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_RDRF, 0);
    CHECK(!rl_acia_irq(fx.a));
    rl_acia_run(fx.a, at);
    CHECK_EQ(rl_acia_peek_status(fx.a), RL_ACIA_SR_RDRF | RL_ACIA_SR_IRQ | RL_ACIA_SR_TDRE);
    CHECK(rl_acia_irq(fx.a));
    CHECK_EQ(nth(SRC_IRQ, count_src(SRC_IRQ) - 1)->ns, at);
    CHECK_EQ(rl_acia_data_r(fx.a, at + 5), 0xa5);
    CHECK(!rl_acia_irq(fx.a));
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_FE | RL_ACIA_SR_PE), 0);
    rl_acia_run(fx.a, at + 40 * PERIOD);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_FE, 0);
    teardown();
}

TEST(receive_works_at_divide_64_and_1)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x16);
    rl_acia_rx_byte(fx.a, 0x3c);
    rl_acia_run(fx.a, HALF + (32 + 64 * 9 - 1) * PERIOD);
    CHECK(rl_acia_peek_status(fx.a) & RL_ACIA_SR_RDRF);
    CHECK_EQ(rl_acia_data_r(fx.a, HALF + (32 + 64 * 9) * PERIOD), 0x3c);
    teardown();
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x14);
    rl_acia_rx_byte(fx.a, 0x81);
    rl_acia_run(fx.a, 200 * PERIOD);
    CHECK_EQ(rl_acia_data_r(fx.a, 200 * PERIOD), 0x81);
    teardown();
}

TEST(second_character_without_read_overruns)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x15);
    rl_acia_rx_byte(fx.a, 0x11);
    rl_acia_rx_byte(fx.a, 0x22);
    rl_acia_run(fx.a, 400 * PERIOD);
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_OVRN), RL_ACIA_SR_RDRF);
    CHECK_EQ(rl_acia_data_r(fx.a, 400 * PERIOD), 0x11);
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_OVRN),
             RL_ACIA_SR_RDRF | RL_ACIA_SR_OVRN);
    CHECK_EQ(rl_acia_data_r(fx.a, 400 * PERIOD + 1), 0x11);
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_OVRN), 0);
    teardown();
}

TEST(rx_queue_is_bounded)
{
    setup(CLOCK);
    for (unsigned i = 0; i < 16; i++)
        CHECK(rl_acia_rx_byte(fx.a, (uint8_t)i));
    CHECK(!rl_acia_rx_byte(fx.a, 0));
    teardown();
}

TEST(manual_clock_parity_error)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x18);
    uint64_t t = 10;
    rx_bit_manual(0, &t);
    for (unsigned i = 0; i < 8; i++)
        rx_bit_manual(0, &t);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_RDRF, 0);
    rx_bit_manual(1, &t);
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_PE), RL_ACIA_SR_RDRF | RL_ACIA_SR_PE);
    rx_bit_manual(1, &t);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_FE, 0);
    teardown();
}

TEST(manual_clock_framing_error_waits_for_mark)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x14);
    uint64_t t = 10;
    rx_bit_manual(0, &t);
    for (unsigned i = 0; i < 8; i++)
        rx_bit_manual(0, &t);
    rx_bit_manual(0, &t);
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_RDRF | RL_ACIA_SR_FE), RL_ACIA_SR_RDRF | RL_ACIA_SR_FE);
    rx_bit_manual(0, &t);
    rx_bit_manual(0, &t);
    rl_acia_data_r(fx.a, t);
    rx_bit_manual(1, &t);
    rx_bit_manual(0, &t);
    for (unsigned i = 0; i < 8; i++)
        rx_bit_manual(1, &t);
    rx_bit_manual(1, &t);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_FE, 0);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_RDRF, RL_ACIA_SR_RDRF);
    CHECK_EQ(rl_acia_peek_data(fx.a), 0xff);
    teardown();
}

TEST(dcd_raises_status_and_interrupt_until_status_then_data_read)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x94);
    CHECK(!rl_acia_irq(fx.a));
    rl_acia_dcd_w(fx.a, 1, true);
    rl_acia_rxc_w(fx.a, 2, true);
    CHECK(rl_acia_irq(fx.a));
    CHECK_EQ(rl_acia_peek_status(fx.a) & (RL_ACIA_SR_DCD | RL_ACIA_SR_IRQ), RL_ACIA_SR_DCD | RL_ACIA_SR_IRQ);
    rl_acia_data_r(fx.a, 3);
    CHECK(rl_acia_irq(fx.a));
    uint8_t st = rl_acia_status_r(fx.a, 4);
    CHECK(st & RL_ACIA_SR_DCD);
    CHECK(rl_acia_irq(fx.a));
    rl_acia_data_r(fx.a, 5);
    CHECK(!rl_acia_irq(fx.a));
    rl_acia_dcd_w(fx.a, 6, false);
    rl_acia_rxc_w(fx.a, 7, false);
    rl_acia_rxc_w(fx.a, 8, true);
    CHECK_EQ(rl_acia_peek_status(fx.a) & RL_ACIA_SR_DCD, 0);
    teardown();
}

TEST(manual_clock_transmit_two_stop_bits)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x10);
    rl_acia_data_w(fx.a, 0, 0x00);
    fx.count = 0;
    for (unsigned n = 1; n <= 14; n++) {
        rl_acia_txc_w(fx.a, 100 * n - 50, true);
        rl_acia_txc_w(fx.a, 100 * n, false);
        if (n == 2)
            rl_acia_data_w(fx.a, 100 * n + 1, 0x00);
    }
    CHECK_EQ(count_src(SRC_TXD), 3);
    CHECK_EQ(nth(SRC_TXD, 0)->value, 0);
    CHECK_EQ(nth(SRC_TXD, 0)->ns, 100);
    CHECK_EQ(nth(SRC_TXD, 1)->value, 1);
    CHECK_EQ(nth(SRC_TXD, 1)->ns, 1000);
    CHECK_EQ(nth(SRC_TXD, 2)->value, 0);
    CHECK_EQ(nth(SRC_TXD, 2)->ns, 1300);
    CHECK_EQ(count_src(SRC_TX), 2);
    teardown();
}

TEST(seven_bit_words_mask_the_parity_bit)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x0c);
    uint64_t t = 1;
    rx_bit_manual(0, &t);
    static const unsigned bits[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    for (unsigned i = 0; i < 7; i++)
        rx_bit_manual(bits[i], &t);
    rx_bit_manual(1, &t);
    CHECK(rl_acia_peek_status(fx.a) & RL_ACIA_SR_RDRF);
    CHECK_EQ(rl_acia_peek_data(fx.a), 0x7f);
    teardown();
}

TEST(next_event_idle_and_tracks_transmit_and_receive)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x15);
    CHECK_EQ(rl_acia_next_event(fx.a, 0), UINT64_MAX);
    rl_acia_run(fx.a, 123456789);
    CHECK_EQ(rl_acia_next_event(fx.a, 123456789), UINT64_MAX);
    rl_acia_data_w(fx.a, 123456789, 0xff);
    uint64_t n = rl_acia_next_event(fx.a, 123456789);
    CHECK(n > 123456789 && n <= 123456789 + PERIOD);
    teardown();
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x15);
    rl_acia_data_w(fx.a, 0, 0xa5);
    CHECK_EQ(rl_acia_next_event(fx.a, 0), PERIOD);
    rl_acia_run(fx.a, PERIOD);
    CHECK_EQ(rl_acia_next_event(fx.a, PERIOD), PERIOD + 16 * PERIOD);
    teardown();
}

TEST(next_event_never_skips_an_output_change)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0xb5);
    rl_acia_data_w(fx.a, 0, 0x5a);
    rl_acia_rx_byte(fx.a, 0x3c);
    uint64_t t = 0;
    for (unsigned i = 0; i < 80; i++) {
        uint64_t n = rl_acia_next_event(fx.a, t);
        if (n == UINT64_MAX)
            break;
        CHECK(n > t);
        unsigned before = fx.count;
        uint8_t st = rl_acia_peek_status(fx.a);
        rl_acia_run(fx.a, n - 1);
        CHECK_EQ(fx.count, before);
        CHECK_EQ(rl_acia_peek_status(fx.a), st);
        rl_acia_run(fx.a, n);
        t = n;
    }
    CHECK(t > 10 * PERIOD);
    teardown();
}

TEST(state_round_trip_resumes_identically)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0xb9);
    rl_acia_data_w(fx.a, 0, 0x5a);
    rl_acia_rx_byte(fx.a, 0x3c);
    rl_acia_rx_byte(fx.a, 0xc3);
    rl_acia_run(fx.a, 70 * PERIOD + 33);
    size_t n = rl_acia_state_size();
    uint8_t *buf = malloc(n), *again = malloc(n);
    rl_acia_save(fx.a, buf);
    fx.count = 0;
    rl_acia_run(fx.a, 600 * PERIOD);
    unsigned events = fx.count;
    uint8_t st = rl_acia_peek_status(fx.a);
    uint8_t rd = rl_acia_peek_data(fx.a);
    rl_acia_data_w(fx.a, 600 * PERIOD, 0x77);
    CHECK(rl_acia_load(fx.a, buf, n));
    rl_acia_save(fx.a, again);
    CHECK(memcmp(buf, again, n) == 0);
    fx.count = 0;
    rl_acia_run(fx.a, 600 * PERIOD);
    CHECK_EQ(fx.count, events);
    CHECK_EQ(rl_acia_peek_status(fx.a), st);
    CHECK_EQ(rl_acia_peek_data(fx.a), rd);
    free(buf);
    free(again);
    teardown();
}

TEST(state_load_rejects_wrong_size_clock_and_garbage)
{
    setup(CLOCK);
    size_t n = rl_acia_state_size();
    uint8_t *buf = malloc(n);
    rl_acia_save(fx.a, buf);
    CHECK(!rl_acia_load(fx.a, buf, n - 1));
    rl_acia *other = rl_acia_new(CLOCK / 2);
    CHECK(!rl_acia_load(other, buf, n));
    rl_acia_free(other);
    buf[0] ^= 0xff;
    CHECK(!rl_acia_load(fx.a, buf, n));
    buf[0] ^= 0xff;
    CHECK(rl_acia_load(fx.a, buf, n));
    free(buf);
    teardown();
}

TEST(reset_after_running_returns_to_master_reset)
{
    setup(CLOCK);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0xb5);
    rl_acia_data_w(fx.a, 0, 0x01);
    rl_acia_run(fx.a, 5 * PERIOD);
    rl_acia_reset(fx.a, 9 * PERIOD);
    CHECK(rl_acia_txd(fx.a));
    CHECK(rl_acia_rts(fx.a));
    CHECK(!rl_acia_irq(fx.a));
    CHECK_EQ(rl_acia_peek_status(fx.a), 0x00);
    CHECK_EQ(rl_acia_next_event(fx.a, 9 * PERIOD), UINT64_MAX);
    teardown();
}

TEST(edge_pair_helper_drives_both_clock_pins)
{
    setup(0);
    rl_acia_control_w(fx.a, 0, 0x03);
    rl_acia_control_w(fx.a, 0, 0x14);
    rl_acia_data_w(fx.a, 0, 0x01);
    uint64_t t = 10;
    for (unsigned i = 0; i < 4; i++)
        edge_pair(&t);
    CHECK_EQ(count_src(SRC_TX), 1);
    CHECK(!rl_acia_txd(fx.a));
    teardown();
}
