#include "runner.h"
#include "mdserial.h"

TEST(md_serial_tx_frames_at_all_four_baud_rates)
{
    static const unsigned rates[] = {4800, 2400, 1200, 300};
    static const bool frame[] = {false, true, false, true, false, false, true, false, true, true};
    const uint32_t hz = 53693175;
    const uint64_t start = 100;
    for (unsigned mode = 0; mode < 4; mode++) {
        mdserial s;
        uint8_t control = (uint8_t)(0x10u | mode << 6);
        rl_mdserial_reset(&s, hz);
        CHECK(rl_mdserial_tx(&s));
        rl_mdserial_write(&s, 2, control | 7u, start);
        CHECK_EQ(rl_mdserial_read(&s, 2, start), control);
        rl_mdserial_write(&s, 0, 0xa5, start);
        CHECK_EQ(rl_mdserial_read(&s, 2, start), control | 1u);
        for (unsigned bit = 0; bit < 10; bit++) {
            uint64_t end = start + ((uint64_t)(bit + 1u) * hz + rates[mode] - 1u) / rates[mode];
            CHECK_EQ(rl_mdserial_tx(&s), frame[bit]);
            CHECK_EQ(rl_mdserial_read(&s, 2, end - 1u), control | 1u);
            CHECK_EQ(rl_mdserial_tx(&s), frame[bit]);
            rl_mdserial_advance(&s, end);
        }
        CHECK(rl_mdserial_tx(&s));
        CHECK_EQ(rl_mdserial_read(&s, 2, start + (10ull * hz + rates[mode] - 1u) / rates[mode]), control);
    }
}

static void rx_bits(mdserial *s, uint64_t start, uint8_t value, bool stop)
{
    rl_mdserial_rx(s, false, start);
    for (unsigned bit = 0; bit < 8; bit++)
        rl_mdserial_rx(s, (value >> bit) & 1u, start + 100u * (bit + 1u));
    rl_mdserial_rx(s, stop, start + 900u);
}

TEST(md_serial_rx_publishes_a_complete_frame_and_requests_irq)
{
    mdserial s;
    rl_mdserial_reset(&s, 480000);
    rl_mdserial_write(&s, 2, 0x28, 0);
    rx_bits(&s, 100, 0x96, true);
    CHECK_EQ(rl_mdserial_read(&s, 2, 1049), 0x28);
    CHECK(!rl_mdserial_irq(&s));
    rl_mdserial_advance(&s, 1050);
    CHECK(rl_mdserial_irq(&s));
    CHECK_EQ(rl_mdserial_read(&s, 2, 1050), 0x2a);
    rl_mdserial_write(&s, 2, 0x20, 1050);
    CHECK(!rl_mdserial_irq(&s));
    CHECK_EQ(rl_mdserial_read(&s, 2, 1050), 0x22);
    rl_mdserial_write(&s, 1, 0xff, 1050);
    CHECK_EQ(rl_mdserial_read(&s, 1, 1050), 0x96);
}

TEST(md_serial_rx_reports_a_bad_stop_bit_and_accepts_the_next_frame)
{
    mdserial s;
    rl_mdserial_reset(&s, 480000);
    rl_mdserial_write(&s, 2, 0x28, 0);
    rx_bits(&s, 100, 0x69, false);
    CHECK_EQ(rl_mdserial_read(&s, 2, 1050) & 4u, 4u);
    CHECK(!rl_mdserial_irq(&s));
    rl_mdserial_rx(&s, true, 1100);
    rx_bits(&s, 1200, 0x37, true);
    CHECK_EQ(rl_mdserial_read(&s, 2, 2150), 0x2a);
    CHECK_EQ(rl_mdserial_read(&s, 1, 2150), 0x37);
}

TEST(md_serial_rx_ignores_parallel_mode_and_false_starts)
{
    mdserial s;
    rl_mdserial_reset(&s, 480000);
    rl_mdserial_write(&s, 2, 0x18, 0);
    rx_bits(&s, 100, 0x96, true);
    CHECK_EQ(rl_mdserial_read(&s, 2, 1100), 0x18);
    CHECK(!rl_mdserial_irq(&s));
    rl_mdserial_write(&s, 2, 0x28, 1200);
    rl_mdserial_rx(&s, false, 1200);
    rl_mdserial_rx(&s, true, 1249);
    CHECK_EQ(rl_mdserial_read(&s, 2, 2200), 0x28);
    CHECK(!rl_mdserial_irq(&s));
    rx_bits(&s, 2300, 0x81, true);
    CHECK_EQ(rl_mdserial_read(&s, 2, 3250), 0x2a);
    CHECK_EQ(rl_mdserial_read(&s, 1, 3250), 0x81);
}
