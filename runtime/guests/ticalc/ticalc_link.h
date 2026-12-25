/**
 * @file ticalc_link.h
 * @brief The link port (port 00), the TI-83 Plus receive assist and the
 * 83 Plus SE / 84 Plus link assist (ports 08 to 0D).
 *
 * Facts: WikiTI 83Plus:Ports:00, :05, :08, :09, :0A, :0B, :0D. Port 00
 * bits 0-1 read the two lines (tip, ring), high only when neither end pulls
 * the line low; a write pulls the line low for each set bit (bits 0-1);
 * bits 4-5 read back what this end holds low. On the TI-83 Plus bit 2
 * enables the receive assist, bit 3 reads set once a byte is complete (read
 * through port 05, which clears it) and bit 6 reads set while it receives.
 *
 * The assist ports 08 (enable and interrupt mask: bit 0 receive, bit 1
 * send, bit 2 error, bit 6 no 2 s timeout, bit 7 assist off), 09 (status:
 * bits 0-2 interrupt flags, 3 receiving, 4 byte ready, 5 ready to send, 6
 * error, 7 sending; a write sets the signaling rate for CPU speed 0), 0A (the
 * received byte; a write sets the rate for speed 1), 0B and 0C (rates for
 * speeds 2 and 3, reading 0) and 0D (the byte to send). Reading 0A
 * acknowledges the receive interrupt, writing 0D the send interrupt and
 * reading 09 the error interrupt.
 *
 * The wire is not modeled: the host delivers the other end's lines
 * (set_remote), received bytes (deliver) and takes the byte the assist was
 * given to send (take_tx), at the times it chooses. Status reads show the
 * interrupt flags only for the sources the enable port unmasks (z80e, see
 * NOTICE).
 */
#ifndef RELIFT_TICALC_LINK_H
#define RELIFT_TICALC_LINK_H

#include "ticalc_model.h"

/** @brief Status bits of port 09. */
enum {
    TICALC_ASSIST_INT_RX = 0x01,
    TICALC_ASSIST_INT_TX = 0x02,
    TICALC_ASSIST_INT_ERR = 0x04,
    TICALC_ASSIST_RECEIVING = 0x08,
    TICALC_ASSIST_RX_READY = 0x10,
    TICALC_ASSIST_TX_READY = 0x20,
    TICALC_ASSIST_ERROR = 0x40,
    TICALC_ASSIST_SENDING = 0x80
};

/** @brief Everything a save state holds. */
typedef struct ticalc_link_state {
    uint8_t held;
    uint8_t remote;
    bool assist83_on;
    bool assist83_ready;
    bool assist83_receiving;
    uint8_t assist83_byte;
    uint8_t enable;
    uint8_t status;
    uint8_t rx_byte;
    uint8_t tx_byte;
    uint8_t rate[4];
} ticalc_link_state;

/** @brief The device. */
typedef struct ticalc_link {
    ticalc_model model;
    ticalc_link_state s;
} ticalc_link;

/** @brief Power on: lines released, assist ready to send, interrupts masked. */
void ticalc_link_init(ticalc_link *k, ticalc_model model);
/** @brief Port 00 read. */
uint8_t ticalc_link_read(const ticalc_link *k);
/** @brief Port 00 write. */
void ticalc_link_write(ticalc_link *k, uint8_t value);
/** @brief What the other end holds low (bit 0 tip, bit 1 ring). True when a line the program reads changed. */
bool ticalc_link_set_remote(ticalc_link *k, uint8_t low);
/** @brief The two line levels as the wire shows them (bit set = high), for the other end. */
uint8_t ticalc_link_lines(const ticalc_link *k);
/** @brief Port 05 read on the TI-83 Plus: the receive assist byte; clears bit 3 of port 00. */
uint8_t ticalc_link_read_assist83(ticalc_link *k);
/** @brief The TI-83 Plus receive assist completed a byte (only while enabled). True if accepted. */
bool ticalc_link_deliver83(ticalc_link *k, uint8_t value);
/** @brief Ports 08 to 0D read (84 models). */
uint8_t ticalc_link_assist_read(ticalc_link *k, uint8_t port);
/** @brief Ports 08 to 0D write (84 models). */
void ticalc_link_assist_write(ticalc_link *k, uint8_t port, uint8_t value);
/** @brief A byte arrives at the assist. True if accepted (assist on and the buffer empty). */
bool ticalc_link_deliver(ticalc_link *k, uint8_t value);
/** @brief The byte the assist was sending finished; true and the byte if one was in flight. */
bool ticalc_link_take_tx(ticalc_link *k, uint8_t *value);
/** @brief Whether an unmasked assist interrupt is pending. */
bool ticalc_link_assist_irq(const ticalc_link *k);

#endif
