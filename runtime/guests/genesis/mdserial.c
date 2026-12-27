/**
 * @file mdserial.c
 * @brief Mega Drive serial control and timed UART frames.
 *
 * Model assumptions pending hardware measurement: one frame occupies TX
 * until its stop bit ends; baud is nominal and latched at frame start.
 * TX writes and RX reads work without a preceding control read. A new valid
 * frame replaces unread RX data. Reading RX consumes readiness and error;
 * RINT gates a level request while a byte is ready. No CPU acknowledge
 * semantics are modeled here. Disabling a direction aborts its frame.
 * @see https://plutiedev.com/io-ports
 * @see https://md.railgun.works/index.php?title=315-5309
 */
#include "mdserial.h"

enum {
    TX_FULL = 0x01,
    RX_READY = 0x02,
    RX_ERROR = 0x04,
    RX_IRQ = 0x08,
    TX_ENABLE = 0x10,
    RX_ENABLE = 0x20,
    CONTROL_MASK = 0xf8,
    FRAME_BITS = 10,
};

static uint16_t baud(const mdserial *s)
{
    static const uint16_t rates[] = {4800, 2400, 1200, 300};
    return rates[s->control >> 6];
}

void rl_mdserial_reset(mdserial *s, uint32_t clock_hz)
{
    *s = (mdserial){.clock_hz = clock_hz, .tx_data = 0xff, .rx_high = true};
}

static void sample_rx(mdserial *s, uint64_t elapsed)
{
    while (s->rx_rate) {
        uint64_t clocks = (2u * s->rx_sample + 1u) * (uint64_t)s->clock_hz;
        unsigned half_rate = 2u * s->rx_rate;
        if (elapsed < (clocks + half_rate - 1u) / half_rate)
            return;
        if (s->rx_sample == 0) {
            if (s->rx_high)
                s->rx_rate = 0;
        } else if (s->rx_sample == FRAME_BITS - 1) {
            s->rx_rate = 0;
            s->rx_error = !s->rx_high;
            if (s->rx_high) {
                s->rx_data = s->rx_shift;
                s->rx_ready = true;
            }
        } else if (s->rx_high) {
            s->rx_shift |= (uint8_t)(1u << (s->rx_sample - 1u));
        }
        s->rx_sample++;
    }
}

void rl_mdserial_advance(mdserial *s, uint64_t now)
{
    if (s->tx_rate) {
        uint64_t elapsed = now - s->tx_start;
        uint64_t frame_clocks = (uint64_t)FRAME_BITS * s->clock_hz;
        if (elapsed >= (frame_clocks + s->tx_rate - 1u) / s->tx_rate)
            s->tx_rate = 0;
        else
            s->tx_bit = (uint8_t)(elapsed * s->tx_rate / s->clock_hz);
    }
    if (s->rx_rate)
        sample_rx(s, now - s->rx_start);
}

uint8_t rl_mdserial_read(mdserial *s, unsigned reg, uint64_t now)
{
    rl_mdserial_advance(s, now);
    switch (reg) {
    case 0:
        return s->tx_data;
    case 1:
        s->rx_ready = false;
        s->rx_error = false;
        return s->rx_data;
    case 2:
        return (uint8_t)(s->control | (s->tx_rate ? TX_FULL : 0) | (s->rx_ready ? RX_READY : 0) |
                         (s->rx_error ? RX_ERROR : 0));
    default:
        return 0xff;
    }
}

void rl_mdserial_write(mdserial *s, unsigned reg, uint8_t value, uint64_t now)
{
    rl_mdserial_advance(s, now);
    if (reg == 2) {
        s->control = value & CONTROL_MASK;
        if (!(s->control & TX_ENABLE))
            s->tx_rate = 0;
        if (!(s->control & RX_ENABLE))
            s->rx_rate = 0;
    } else if (reg == 0 && !s->tx_rate) {
        s->tx_data = value;
        if (s->control & TX_ENABLE) {
            s->tx_start = now;
            s->tx_bit = 0;
            s->tx_rate = baud(s);
        }
    }
}

void rl_mdserial_rx(mdserial *s, bool high, uint64_t now)
{
    rl_mdserial_advance(s, now);
    if (!high && s->rx_high && !s->rx_rate && (s->control & RX_ENABLE)) {
        s->rx_start = now;
        s->rx_rate = baud(s);
        s->rx_sample = 0;
        s->rx_shift = 0;
    }
    s->rx_high = high;
}

bool rl_mdserial_tx(const mdserial *s)
{
    if (!s->tx_rate || s->tx_bit == FRAME_BITS - 1)
        return true;
    return s->tx_bit && ((s->tx_data >> (s->tx_bit - 1u)) & 1u);
}

bool rl_mdserial_irq(const mdserial *s)
{
    return s->rx_ready && (s->control & (RX_ENABLE | RX_IRQ)) == (RX_ENABLE | RX_IRQ);
}
