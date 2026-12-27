/**
 * @file mdserial.h
 * @brief One Mega Drive I/O port's UART, timed in master clocks.
 */
#ifndef RELIFT_GENESIS_MDSERIAL_H
#define RELIFT_GENESIS_MDSERIAL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct mdserial {
    uint64_t tx_start, rx_start;
    uint32_t clock_hz;
    uint16_t tx_rate, rx_rate;
    uint8_t control, tx_data, rx_data, rx_shift, tx_bit, rx_sample;
    bool rx_high, rx_ready, rx_error;
} mdserial;

/** @brief Reset to parallel mode with both UART signals idle high. */
void rl_mdserial_reset(mdserial *s, uint32_t clock_hz);
/** @brief Read TX (0), RX (1) or serial control (2) at master clock now. */
uint8_t rl_mdserial_read(mdserial *s, unsigned reg, uint64_t now);
/** @brief Write TX (0) or serial control (2) at master clock now. */
void rl_mdserial_write(mdserial *s, unsigned reg, uint8_t value, uint64_t now);
/** @brief Process serial events through now; pass times in nondecreasing order. */
void rl_mdserial_advance(mdserial *s, uint64_t now);
/** @brief Set RX at now, after processing samples through now at the old level. */
void rl_mdserial_rx(mdserial *s, bool high, uint64_t now);
/** @brief TX signal at the last advance; the caller owns TL pin multiplexing. */
bool rl_mdserial_tx(const mdserial *s);
/** @brief UART receive request at the last advance, before VDP and CPU masks. */
bool rl_mdserial_irq(const mdserial *s);

#endif
