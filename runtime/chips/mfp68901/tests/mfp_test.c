/**
 * @file mfp_test.c
 * @brief The MC68901 at the Atari ST's 2.4576 MHz timer clock: exact expiry
 * times of every delay prescaler and of timers A to D, output toggling,
 * event count and pulse width modes on TAI and TBI, GPIP edge detection
 * with both active edges, interrupt priority and vectors, software and
 * automatic end of interrupt, IPR/IER/IMR/ISR write semantics, the USART
 * transmitting and receiving a character, next-event bounds and save
 * states.
 */
#include "mfp68901.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#define CLOCK 2457600u
#define MAX_EV 256

enum { SRC_IRQ, SRC_TAO, SRC_TBO, SRC_TCO, SRC_TDO, SRC_SO, SRC_GPIO, SRC_TX };

typedef struct {
    int src;
    uint64_t ns;
    unsigned value;
} ev;

typedef struct {
    rl_mfp *m;
    ev log[MAX_EV];
    unsigned count;
    uint8_t chain_vector;
    unsigned chain_calls;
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

static void on_irq(void *u, uint64_t ns, bool l) { (void)u, push(SRC_IRQ, ns, l); }
static void on_tao(void *u, uint64_t ns, bool l) { (void)u, push(SRC_TAO, ns, l); }
static void on_tbo(void *u, uint64_t ns, bool l) { (void)u, push(SRC_TBO, ns, l); }
static void on_tco(void *u, uint64_t ns, bool l) { (void)u, push(SRC_TCO, ns, l); }
static void on_tdo(void *u, uint64_t ns, bool l) { (void)u, push(SRC_TDO, ns, l); }
static void on_so(void *u, uint64_t ns, bool l) { (void)u, push(SRC_SO, ns, l); }
static void on_gpio(void *u, uint64_t ns, uint8_t v) { (void)u, push(SRC_GPIO, ns, v); }
static void on_tx(void *u, uint64_t ns, uint8_t v) { (void)u, push(SRC_TX, ns, v); }

static uint8_t on_chain(void *u, uint64_t ns)
{
    (void)u, (void)ns;
    fx.chain_calls++;
    return fx.chain_vector;
}

static void setup(void)
{
    memset(&fx, 0, sizeof fx);
    fx.m = rl_mfp_new(CLOCK);
    rl_mfp_hooks h = {.irq = on_irq,
                      .tao = on_tao,
                      .tbo = on_tbo,
                      .tco = on_tco,
                      .tdo = on_tdo,
                      .so = on_so,
                      .gpio = on_gpio,
                      .tx_byte = on_tx,
                      .iack_chain = on_chain};
    rl_mfp_set_hooks(fx.m, &h);
    fx.count = 0;
    fx.chain_vector = 0x18;
}

static void teardown(void) { rl_mfp_free(fx.m); }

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

static uint64_t expiry(unsigned periods, unsigned div)
{
    return (uint64_t)periods * div * 1000000000ull / CLOCK;
}

static const unsigned DIVS[7] = {4, 10, 16, 50, 64, 100, 200};

TEST(new_rejects_bad_clock)
{
    CHECK(rl_mfp_new(0) == NULL);
    CHECK(rl_mfp_new(200000000u) == NULL);
}

TEST(reset_state)
{
    setup();
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TSR), 0x80);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_RSR), 0x00);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IERA), 0);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IMRB), 0);
    CHECK(!rl_mfp_irq(fx.m));
    CHECK(rl_mfp_so(fx.m));
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), UINT64_MAX);
    teardown();
}

TEST(timer_a_expiry_for_every_prescaler)
{
    for (unsigned k = 0; k < 7; k++) {
        setup();
        rl_mfp_write(fx.m, 0, RL_MFP_TADR, 7);
        rl_mfp_write(fx.m, 0, RL_MFP_TACR, (uint8_t)(k + 1));
        uint64_t at = expiry(7, DIVS[k]);
        rl_mfp_run(fx.m, at - 1);
        CHECK_EQ(count_src(SRC_TAO), 0);
        CHECK_EQ(rl_mfp_next_event(fx.m, at - 1), at);
        rl_mfp_run(fx.m, at);
        CHECK_EQ(count_src(SRC_TAO), 1);
        CHECK_EQ(nth(SRC_TAO, 0)->ns, at);
        CHECK_EQ(nth(SRC_TAO, 0)->value, 1);
        rl_mfp_run(fx.m, expiry(14, DIVS[k]));
        CHECK_EQ(count_src(SRC_TAO), 2);
        CHECK_EQ(nth(SRC_TAO, 1)->ns, expiry(14, DIVS[k]));
        CHECK_EQ(nth(SRC_TAO, 1)->value, 0);
        teardown();
    }
}

TEST(timer_period_is_exact_over_many_periods)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    rl_mfp_run(fx.m, expiry(100, 4));
    CHECK_EQ(count_src(SRC_TAO), 100);
    for (unsigned i = 0; i < 100; i++)
        CHECK_EQ(nth(SRC_TAO, i)->ns, expiry(i + 1, 4));
    CHECK_EQ(nth(SRC_TAO, 99)->ns, 162760);
    teardown();
}

TEST(timers_b_c_d_toggle_their_outputs)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TBDR, 5);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDR, 3);
    rl_mfp_write(fx.m, 0, RL_MFP_TDDR, 2);
    rl_mfp_write(fx.m, 0, RL_MFP_TBCR, 3);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDCR, 0x34);
    uint64_t end = expiry(10, 64);
    rl_mfp_run(fx.m, end);
    CHECK_EQ(nth(SRC_TBO, 0)->ns, expiry(5, 16));
    CHECK_EQ(nth(SRC_TCO, 0)->ns, expiry(3, 16));
    CHECK_EQ(nth(SRC_TDO, 0)->ns, expiry(2, 50));
    CHECK_EQ(nth(SRC_TCO, 1)->ns, expiry(6, 16));
    CHECK_EQ(nth(SRC_TDO, 1)->ns, expiry(4, 50));
    teardown();
}

TEST(delay_mode_data_one_toggles_every_period)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 7);
    rl_mfp_run(fx.m, expiry(4, 200));
    CHECK_EQ(count_src(SRC_TAO), 4);
    CHECK_EQ(nth(SRC_TAO, 0)->value, 1);
    CHECK_EQ(nth(SRC_TAO, 1)->value, 0);
    CHECK_EQ(nth(SRC_TAO, 2)->value, 1);
    CHECK_EQ(nth(SRC_TAO, 3)->value, 0);
    teardown();
}

TEST(data_register_reloads_and_counter_reads_down)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 4);
    CHECK_EQ(rl_mfp_read(fx.m, 0, RL_MFP_TADR), 4);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    CHECK_EQ(rl_mfp_read(fx.m, expiry(1, 4) + 1, RL_MFP_TADR), 3);
    CHECK_EQ(rl_mfp_read(fx.m, expiry(3, 4) + 1, RL_MFP_TADR), 1);
    rl_mfp_write(fx.m, expiry(3, 4) + 2, RL_MFP_TADR, 9);
    CHECK_EQ(rl_mfp_read(fx.m, expiry(3, 4) + 3, RL_MFP_TADR), 1);
    rl_mfp_run(fx.m, expiry(4, 4));
    CHECK_EQ(rl_mfp_read(fx.m, expiry(4, 4), RL_MFP_TADR), 9);
    rl_mfp_run(fx.m, expiry(13, 4));
    CHECK_EQ(count_src(SRC_TAO), 2);
    teardown();
}

TEST(data_zero_counts_256)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 0);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), expiry(256, 4));
    rl_mfp_run(fx.m, expiry(256, 4) - 1);
    CHECK_EQ(count_src(SRC_TAO), 0);
    rl_mfp_run(fx.m, expiry(256, 4));
    CHECK_EQ(count_src(SRC_TAO), 1);
    teardown();
}

TEST(stopping_a_timer_freezes_it_and_reset_bit_clears_output)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    rl_mfp_run(fx.m, expiry(1, 4));
    CHECK_EQ(count_src(SRC_TAO), 1);
    rl_mfp_write(fx.m, expiry(1, 4) + 1, RL_MFP_TACR, 0);
    CHECK_EQ(rl_mfp_next_event(fx.m, expiry(1, 4) + 1), UINT64_MAX);
    rl_mfp_run(fx.m, expiry(10, 4));
    CHECK_EQ(count_src(SRC_TAO), 1);
    rl_mfp_write(fx.m, expiry(10, 4), RL_MFP_TACR, 0x10);
    CHECK_EQ(count_src(SRC_TAO), 2);
    CHECK_EQ(nth(SRC_TAO, 1)->value, 0);
    teardown();
}

TEST(event_count_on_tai_falling_edges)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 3);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 0x08);
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), UINT64_MAX);
    for (unsigned i = 0; i < 3; i++) {
        rl_mfp_tai_w(fx.m, 1000 + i * 100, true);
        rl_mfp_tai_w(fx.m, 1050 + i * 100, false);
        CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TADR), i < 2 ? 2 - i : 3);
    }
    CHECK_EQ(count_src(SRC_TAO), 1);
    CHECK_EQ(nth(SRC_TAO, 0)->ns, 1250);
    teardown();
}

TEST(event_count_on_rising_edges_when_aer_set)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_AER, 0x10);
    rl_mfp_write(fx.m, 0, RL_MFP_TBDR, 2);
    rl_mfp_write(fx.m, 0, RL_MFP_TBCR, 0x08);
    rl_mfp_write(fx.m, 0, RL_MFP_AER, 0x08);
    rl_mfp_tbi_w(fx.m, 100, true);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TBDR), 1);
    rl_mfp_tbi_w(fx.m, 200, false);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TBDR), 1);
    rl_mfp_tbi_w(fx.m, 300, true);
    CHECK_EQ(count_src(SRC_TBO), 1);
    teardown();
}

TEST(event_count_interrupt_sets_pending)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x40);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 0x08);
    rl_mfp_tai_w(fx.m, 10, true);
    CHECK(!rl_mfp_irq(fx.m));
    rl_mfp_tai_w(fx.m, 20, false);
    CHECK(rl_mfp_irq(fx.m));
    CHECK_EQ(nth(SRC_IRQ, 0)->ns, 20);
    CHECK_EQ(rl_mfp_iack(fx.m, 30), 0x4d);
    CHECK(!rl_mfp_irq(fx.m));
    teardown();
}

TEST(pulse_width_counts_while_input_active)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_AER, 0x10);
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0x40);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0x40);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 200);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 0x09);
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), UINT64_MAX);
    uint64_t t0 = 5000;
    rl_mfp_tai_w(fx.m, t0, true);
    CHECK_EQ(rl_mfp_next_event(fx.m, t0), t0 + expiry(200, 4));
    uint64_t t1 = t0 + expiry(50, 4) + 100;
    rl_mfp_tai_w(fx.m, t1, false);
    CHECK_EQ(rl_mfp_read(fx.m, t1, RL_MFP_TADR), 150);
    CHECK(rl_mfp_irq(fx.m));
    CHECK_EQ(rl_mfp_next_event(fx.m, t1), UINT64_MAX);
    rl_mfp_run(fx.m, t1 + expiry(1000, 4));
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TADR), 150);
    CHECK_EQ(rl_mfp_iack(fx.m, t1 + 1), 0x06);
    teardown();
}

TEST(gpip_edge_detection_falling)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x80);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x80);
    rl_mfp_gpio_w(fx.m, 10, 7, true);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0);
    CHECK_EQ(rl_mfp_read(fx.m, 10, RL_MFP_GPIP), 0x80);
    rl_mfp_gpio_w(fx.m, 20, 7, false);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0x80);
    CHECK(rl_mfp_irq(fx.m));
    teardown();
}

TEST(gpip_edge_detection_rising)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_AER, 0x04);
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0x04);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0x04);
    rl_mfp_gpio_w(fx.m, 10, 2, true);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0x04);
    CHECK_EQ(rl_mfp_iack(fx.m, 11), 0x02);
    rl_mfp_gpio_w(fx.m, 12, 2, false);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0);
    teardown();
}

TEST(gpip_disabled_source_never_pends)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_AER, 0x01);
    rl_mfp_gpio_w(fx.m, 10, 0, true);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0);
    teardown();
}

TEST(gpip_output_bits_follow_ddr_and_report)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_DDR, 0xf0);
    rl_mfp_write(fx.m, 1, RL_MFP_GPIP, 0xaa);
    CHECK_EQ(count_src(SRC_GPIO), 1);
    CHECK_EQ(nth(SRC_GPIO, 0)->value, 0xa0);
    CHECK_EQ(nth(SRC_GPIO, 0)->ns, 1);
    rl_mfp_gpio_w(fx.m, 2, 1, true);
    rl_mfp_gpio_w(fx.m, 2, 3, true);
    CHECK_EQ(rl_mfp_read(fx.m, 3, RL_MFP_GPIP), 0xaa);
    teardown();
}

TEST(interrupt_priority_and_vectors)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x40);
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0xff);
    for (unsigned pin = 0; pin < 8; pin++)
        rl_mfp_gpio_w(fx.m, 1, pin, true);
    for (unsigned pin = 0; pin < 8; pin++)
        rl_mfp_gpio_w(fx.m, 2, pin, false);
    CHECK_EQ(count_src(SRC_IRQ), 1);
    static const uint8_t vec_gpip[8] = {0x4f, 0x4e, 0x47, 0x46, 0x43, 0x42, 0x41, 0x40};
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(rl_mfp_iack(fx.m, 3), vec_gpip[i]);
    CHECK(!rl_mfp_irq(fx.m));
    CHECK_EQ(rl_mfp_iack(fx.m, 4), 0x18);
    CHECK_EQ(fx.chain_calls, 1);
    teardown();
}

TEST(vector_base_is_vr_high_bits_and_s_bit_masked)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0xff);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_VR), 0xf8);
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    rl_mfp_run(fx.m, expiry(1, 4));
    CHECK_EQ(rl_mfp_iack(fx.m, expiry(1, 4)), 0xfd);
    teardown();
}

TEST(timer_sources_rank_between_gpip_sources)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x00);
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TBDR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TDDR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TBCR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDCR, 0x11);
    uint64_t t = expiry(1, 4);
    rl_mfp_run(fx.m, t);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0x21 | 0x01);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0x30);
    CHECK_EQ(rl_mfp_iack(fx.m, t), 13);
    CHECK_EQ(rl_mfp_iack(fx.m, t), 8);
    CHECK_EQ(rl_mfp_iack(fx.m, t), 5);
    CHECK_EQ(rl_mfp_iack(fx.m, t), 4);
    teardown();
}

TEST(software_eoi_sets_isr_and_register_writes_clear_it)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x48);
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0xc0);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0xc0);
    rl_mfp_gpio_w(fx.m, 1, 6, true);
    rl_mfp_gpio_w(fx.m, 1, 7, true);
    rl_mfp_gpio_w(fx.m, 2, 6, false);
    rl_mfp_gpio_w(fx.m, 2, 7, false);
    CHECK_EQ(rl_mfp_iack(fx.m, 3), 0x4f);
    CHECK_EQ(rl_mfp_read(fx.m, 3, RL_MFP_ISRA), 0x80);
    CHECK_EQ(rl_mfp_iack(fx.m, 4), 0x4e);
    CHECK_EQ(rl_mfp_read(fx.m, 4, RL_MFP_ISRA), 0xc0);
    rl_mfp_write(fx.m, 5, RL_MFP_ISRA, 0x7f);
    CHECK_EQ(rl_mfp_read(fx.m, 5, RL_MFP_ISRA), 0x40);
    rl_mfp_write(fx.m, 6, RL_MFP_IMRA, 0x00);
    CHECK_EQ(rl_mfp_read(fx.m, 6, RL_MFP_ISRA), 0x00);
    teardown();
}

TEST(automatic_eoi_leaves_isr_clear_and_vr_write_clears_it)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x40);
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x80);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x80);
    rl_mfp_gpio_w(fx.m, 1, 7, true);
    rl_mfp_gpio_w(fx.m, 2, 7, false);
    rl_mfp_iack(fx.m, 3);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_ISRA), 0);
    rl_mfp_write(fx.m, 4, RL_MFP_VR, 0x48);
    rl_mfp_gpio_w(fx.m, 5, 7, true);
    rl_mfp_gpio_w(fx.m, 6, 7, false);
    rl_mfp_iack(fx.m, 7);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_ISRA), 0x80);
    rl_mfp_write(fx.m, 8, RL_MFP_VR, 0x40);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_ISRA), 0);
    teardown();
}

TEST(ipr_clears_by_writing_zero_bits_and_cannot_be_set)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0xff);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0xff);
    rl_mfp_gpio_w(fx.m, 1, 7, true);
    rl_mfp_gpio_w(fx.m, 1, 0, true);
    rl_mfp_gpio_w(fx.m, 2, 7, false);
    rl_mfp_gpio_w(fx.m, 2, 0, false);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0x80);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0x01);
    rl_mfp_write(fx.m, 3, RL_MFP_IPRB, 0xfe);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRB), 0);
    CHECK(rl_mfp_irq(fx.m));
    rl_mfp_write(fx.m, 4, RL_MFP_IPRA, 0xff);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0x80);
    rl_mfp_write(fx.m, 5, RL_MFP_IPRA, 0x7f);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0);
    CHECK(!rl_mfp_irq(fx.m));
    teardown();
}

TEST(disabling_ier_clears_pending_and_imr_gates_irq)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x80);
    rl_mfp_gpio_w(fx.m, 1, 7, true);
    rl_mfp_gpio_w(fx.m, 2, 7, false);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0x80);
    CHECK(!rl_mfp_irq(fx.m));
    rl_mfp_write(fx.m, 3, RL_MFP_IMRA, 0x80);
    CHECK(rl_mfp_irq(fx.m));
    rl_mfp_write(fx.m, 4, RL_MFP_IMRA, 0x00);
    CHECK(!rl_mfp_irq(fx.m));
    rl_mfp_write(fx.m, 5, RL_MFP_IERA, 0x00);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0);
    teardown();
}

TEST(irq_edge_times_follow_timer_expiry)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERB, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRB, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x00);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDR, 192);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDCR, 0x50);
    uint64_t at = expiry(192, 64);
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), at);
    rl_mfp_run(fx.m, at);
    CHECK_EQ(nth(SRC_IRQ, 0)->ns, at);
    CHECK_EQ(nth(SRC_IRQ, 0)->value, 1);
    CHECK_EQ(rl_mfp_iack(fx.m, at + 5), 5);
    CHECK_EQ(nth(SRC_IRQ, 1)->ns, at + 5);
    CHECK_EQ(nth(SRC_IRQ, 1)->value, 0);
    teardown();
}

TEST(next_event_tracks_earliest_timer_and_never_goes_back)
{
    setup();
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), UINT64_MAX);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 10);
    rl_mfp_write(fx.m, 0, RL_MFP_TBDR, 3);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 5);
    rl_mfp_write(fx.m, 0, RL_MFP_TBCR, 2);
    uint64_t a = expiry(10, 64), b = expiry(3, 10);
    CHECK(b < a);
    CHECK_EQ(rl_mfp_next_event(fx.m, 0), b);
    uint64_t t = 0;
    for (unsigned i = 0; i < 20; i++) {
        uint64_t n = rl_mfp_next_event(fx.m, t);
        CHECK(n > t);
        rl_mfp_run(fx.m, n - 1);
        unsigned before = count_src(SRC_TAO) + count_src(SRC_TBO);
        rl_mfp_run(fx.m, n);
        CHECK_EQ(count_src(SRC_TAO) + count_src(SRC_TBO), before + 1);
        t = n;
    }
    teardown();
}

TEST(run_to_an_earlier_time_is_a_no_op)
{
    setup();
    rl_mfp_write(fx.m, 1000, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 1000, RL_MFP_TACR, 1);
    rl_mfp_run(fx.m, 500);
    CHECK_EQ(count_src(SRC_TAO), 0);
    rl_mfp_run(fx.m, 1000 + expiry(1, 4));
    CHECK_EQ(count_src(SRC_TAO), 1);
    teardown();
}

static void clock_tx_bit(uint64_t *t)
{
    rl_mfp_tc_w(fx.m, (*t)++, true);
    rl_mfp_tc_w(fx.m, (*t)++, false);
}

TEST(usart_transmits_an_8n1_frame_on_tc_falling_edges)
{
    setup();
    uint64_t t = 100;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, t, RL_MFP_IERA, 0x04);
    rl_mfp_write(fx.m, t, RL_MFP_IMRA, 0x04);
    rl_mfp_write(fx.m, t, RL_MFP_VR, 0x40);
    rl_mfp_write(fx.m, t, RL_MFP_TSR, 0x01);
    rl_mfp_write(fx.m, t, RL_MFP_UDR, 0x55);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TSR) & 0x80, 0);
    static const bool want[10] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
    bool seen[10];
    for (unsigned i = 0; i < 10; i++) {
        clock_tx_bit(&t);
        seen[i] = rl_mfp_so(fx.m);
    }
    for (unsigned i = 0; i < 10; i++)
        CHECK_EQ(seen[i], want[i]);
    CHECK_EQ(count_src(SRC_TX), 1);
    CHECK_EQ(nth(SRC_TX, 0)->value, 0x55);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TSR) & 0x80, 0x80);
    CHECK(rl_mfp_irq(fx.m));
    CHECK_EQ(rl_mfp_iack(fx.m, t), 0x4a);
    teardown();
}

TEST(usart_even_parity_and_seven_bit_words)
{
    setup();
    uint64_t t = 0;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x2e);
    rl_mfp_write(fx.m, t, RL_MFP_TSR, 0x01);
    rl_mfp_write(fx.m, t, RL_MFP_UDR, 0x07);
    bool seen[10];
    for (unsigned i = 0; i < 10; i++) {
        clock_tx_bit(&t);
        seen[i] = rl_mfp_so(fx.m);
    }
    static const bool want[10] = {0, 1, 1, 1, 0, 0, 0, 0, 1, 1};
    for (unsigned i = 0; i < 10; i++)
        CHECK_EQ(seen[i], want[i]);
    teardown();
}

TEST(usart_underrun_sets_flag_and_error_interrupt)
{
    setup();
    uint64_t t = 0;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, t, RL_MFP_IERA, 0x02);
    rl_mfp_write(fx.m, t, RL_MFP_IMRA, 0x02);
    rl_mfp_write(fx.m, t, RL_MFP_TSR, 0x01);
    rl_mfp_write(fx.m, t, RL_MFP_UDR, 0x00);
    for (unsigned i = 0; i < 12; i++)
        clock_tx_bit(&t);
    CHECK(rl_mfp_peek(fx.m, RL_MFP_TSR) & 0x40);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA) & 0x02, 0x02);
    CHECK(rl_mfp_so(fx.m));
    uint8_t first = rl_mfp_read(fx.m, t, RL_MFP_TSR);
    CHECK(first & 0x40);
    teardown();
}

TEST(usart_transmitter_drives_so_hook_with_times)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, 0, RL_MFP_TSR, 0x01);
    rl_mfp_write(fx.m, 0, RL_MFP_UDR, 0x80);
    fx.count = 0;
    rl_mfp_tc_w(fx.m, 700, true);
    rl_mfp_tc_w(fx.m, 710, false);
    CHECK_EQ(count_src(SRC_SO), 1);
    CHECK_EQ(nth(SRC_SO, 0)->ns, 710);
    CHECK_EQ(nth(SRC_SO, 0)->value, 0);
    teardown();
}

TEST(usart_receives_a_character_on_rc_rising_edges)
{
    setup();
    uint64_t t = 0;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, t, RL_MFP_IERA, 0x10);
    rl_mfp_write(fx.m, t, RL_MFP_IMRA, 0x10);
    rl_mfp_write(fx.m, t, RL_MFP_VR, 0x40);
    rl_mfp_write(fx.m, t, RL_MFP_RSR, 0x01);
    CHECK(rl_mfp_si_byte(fx.m, 0xa5));
    for (unsigned i = 0; i < 14; i++) {
        rl_mfp_rc_w(fx.m, t++, false);
        rl_mfp_rc_w(fx.m, t++, true);
    }
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_RSR) & 0xf8, 0x80);
    CHECK(rl_mfp_irq(fx.m));
    CHECK_EQ(rl_mfp_iack(fx.m, t), 0x4c);
    CHECK_EQ(rl_mfp_read(fx.m, t, RL_MFP_UDR), 0xa5);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_RSR) & 0x80, 0);
    teardown();
}

TEST(usart_second_character_without_a_read_overruns)
{
    setup();
    uint64_t t = 0;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, t, RL_MFP_RSR, 0x01);
    rl_mfp_si_byte(fx.m, 0x11);
    rl_mfp_si_byte(fx.m, 0x22);
    for (unsigned i = 0; i < 26; i++) {
        rl_mfp_rc_w(fx.m, t++, false);
        rl_mfp_rc_w(fx.m, t++, true);
    }
    CHECK_EQ(rl_mfp_read(fx.m, t, RL_MFP_UDR), 0x11);
    CHECK(rl_mfp_peek(fx.m, RL_MFP_RSR) & 0x40);
    uint8_t rsr = rl_mfp_read(fx.m, t, RL_MFP_RSR);
    CHECK(rsr & 0x40);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_RSR) & 0x40, 0);
    teardown();
}

TEST(usart_parity_error_and_sixteen_times_clock)
{
    setup();
    uint64_t t = 0;
    rl_mfp_write(fx.m, t, RL_MFP_UCR, 0x8c);
    rl_mfp_write(fx.m, t, RL_MFP_RSR, 0x01);
    rl_mfp_si_byte(fx.m, 0x03);
    for (unsigned i = 0; i < 16 * 12; i++) {
        rl_mfp_rc_w(fx.m, t++, false);
        rl_mfp_rc_w(fx.m, t++, true);
    }
    CHECK(rl_mfp_peek(fx.m, RL_MFP_RSR) & 0x80);
    CHECK_EQ(rl_mfp_read(fx.m, t, RL_MFP_UDR), 0x03);
    teardown();
}

TEST(usart_si_queue_is_bounded)
{
    setup();
    for (unsigned i = 0; i < 16; i++)
        CHECK(rl_mfp_si_byte(fx.m, (uint8_t)i));
    CHECK(!rl_mfp_si_byte(fx.m, 0));
    teardown();
}

TEST(timer_d_output_clocks_the_usart_when_wired)
{
    setup();
    rl_mfp_set_tdo_usart_clock(fx.m, true);
    rl_mfp_write(fx.m, 0, RL_MFP_UCR, 0x08);
    rl_mfp_write(fx.m, 0, RL_MFP_TSR, 0x01);
    rl_mfp_write(fx.m, 0, RL_MFP_UDR, 0x01);
    rl_mfp_write(fx.m, 0, RL_MFP_TDDR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TCDCR, 0x01);
    rl_mfp_run(fx.m, expiry(2, 4));
    CHECK_EQ(count_src(SRC_TX), 1);
    CHECK_EQ(count_src(SRC_SO), 1);
    rl_mfp_run(fx.m, expiry(22, 4));
    CHECK(rl_mfp_so(fx.m));
    teardown();
}

TEST(state_round_trip_resumes_identically)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_VR, 0x48);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 7);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 4);
    rl_mfp_write(fx.m, 0, RL_MFP_DDR, 0x3c);
    rl_mfp_write(fx.m, 0, RL_MFP_UCR, 0x88);
    rl_mfp_si_byte(fx.m, 0x42);
    uint64_t mid = expiry(3, 50) + 17;
    rl_mfp_run(fx.m, mid);
    size_t n = rl_mfp_state_size();
    uint8_t *buf = malloc(n), *again = malloc(n);
    rl_mfp_save(fx.m, buf);
    uint64_t end = expiry(40, 50);
    fx.count = 0;
    rl_mfp_run(fx.m, end);
    unsigned toggles = count_src(SRC_TAO);
    uint8_t ref = rl_mfp_peek(fx.m, RL_MFP_IPRA);
    uint64_t next = rl_mfp_next_event(fx.m, end);

    rl_mfp_write(fx.m, end, RL_MFP_TADR, 99);
    rl_mfp_write(fx.m, end, RL_MFP_TACR, 0);
    CHECK(rl_mfp_load(fx.m, buf, n));
    rl_mfp_save(fx.m, again);
    CHECK(memcmp(buf, again, n) == 0);
    fx.count = 0;
    rl_mfp_run(fx.m, end);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), ref);
    CHECK_EQ(rl_mfp_next_event(fx.m, end), next);
    CHECK(toggles > 0);
    CHECK_EQ(count_src(SRC_TAO), toggles);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_DDR), 0x3c);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_UCR), 0x88);
    free(buf);
    free(again);
    teardown();
}

TEST(state_load_rejects_wrong_size_clock_and_garbage)
{
    setup();
    size_t n = rl_mfp_state_size();
    uint8_t *buf = malloc(n);
    rl_mfp_save(fx.m, buf);
    CHECK(!rl_mfp_load(fx.m, buf, n - 1));
    rl_mfp *other = rl_mfp_new(CLOCK / 2);
    CHECK(!rl_mfp_load(other, buf, n));
    rl_mfp_free(other);
    buf[0] ^= 0xff;
    CHECK(!rl_mfp_load(fx.m, buf, n));
    buf[0] ^= 0xff;
    CHECK(rl_mfp_load(fx.m, buf, n));
    free(buf);
    teardown();
}

TEST(reset_after_running_stops_timers_and_clears_interrupts)
{
    setup();
    rl_mfp_write(fx.m, 0, RL_MFP_IERA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_IMRA, 0x20);
    rl_mfp_write(fx.m, 0, RL_MFP_TADR, 1);
    rl_mfp_write(fx.m, 0, RL_MFP_TACR, 1);
    rl_mfp_run(fx.m, expiry(1, 4));
    CHECK(rl_mfp_irq(fx.m));
    rl_mfp_reset(fx.m, 5000);
    CHECK(!rl_mfp_irq(fx.m));
    CHECK_EQ(rl_mfp_next_event(fx.m, 5000), UINT64_MAX);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_IPRA), 0);
    CHECK_EQ(rl_mfp_peek(fx.m, RL_MFP_TACR), 0);
    teardown();
}
