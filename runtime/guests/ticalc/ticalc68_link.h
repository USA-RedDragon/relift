/**
 * @file ticalc68_link.h
 * @brief The link port of the 68000 TI calculators (ports 60000C to 60000F),
 * on the two-wire link of ticalc_link.
 *
 * Facts: J89hw.txt (see ticalc_model.h) ports 60000C to 60000F and
 * WikiTI 68k:Ports:60000C, :60000D, :60000E, :60000F. The wires are the
 * ones of the Z80 link (ticalc_link): bit 0 is D0 (tip, red), bit 1 D1
 * (ring, white), a wire is low when this end or the other end holds it. Port
 * 60000E bits 1-0 pull the wires down and bits 3-2 read them live (1 = low);
 * relift reads bits 1-0 back as written (the page does not say).
 *
 * Control 60000C (reset 0x8D, the idle value): bit 7 autostart enable, bit 6
 * disables the byte sender and receiver and with it the interrupts, bit 5
 * timeout disable, bits 3-0 choose the level 4 reasons (error, any
 * activity, transmit buffer empty, byte received). Writing 0xE0 then 0x8D
 * resets the link (clears error, both buffers and the activity flags). A
 * read of 60000C begins the acknowledge: relift clears the activity flags.
 * Status 60000D: bit 7 error, bit 6 transmit buffer empty, bit 5 byte in the
 * receive buffer, bit 4 interrupt pending (set while level 4 is asserted),
 * bit 3 link activity, bit 2 external activity, bit 1 reads 1 (the page says
 * "almost always set"), bit 0 reads 0. Reading 60000F takes the received
 * byte (acknowledging bit 5); writing it fills the transmit buffer when it
 * is empty and a write while it is full is ignored (undocumented).
 *
 * The bit-level wire protocol of the byte sender and receiver is not modeled:
 * the host moves whole bytes (deliver, take_tx), flags line changes
 * (set_remote) and errors, at the times it chooses. USB on the Titanium is
 * not built.
 */
#ifndef RELIFT_TICALC68_LINK_H
#define RELIFT_TICALC68_LINK_H

#include "ticalc_link.h"

/** @brief Everything a save state holds. */
typedef struct ticalc68_link_state {
    uint8_t ctl;
    uint8_t rx_byte;
    bool rx_full;
    uint8_t tx_byte;
    bool tx_full;
    bool error;
    bool activity;
    bool external;
} ticalc68_link_state;

/** @brief The device. */
typedef struct ticalc68_link {
    ticalc_link wires;
    ticalc68_link_state s;
} ticalc68_link;

/** @brief Power on: idle control value, lines released, buffers empty. */
void ticalc68_link_init(ticalc68_link *k);
/** @brief Port 60000C read (begins the acknowledge). */
uint8_t ticalc68_link_ctl_read(ticalc68_link *k);
/** @brief Port 60000C write. */
void ticalc68_link_ctl_write(ticalc68_link *k, uint8_t value);
/** @brief Port 60000D read. */
uint8_t ticalc68_link_status_read(const ticalc68_link *k);
/** @brief Port 60000E read. */
uint8_t ticalc68_link_direct_read(const ticalc68_link *k);
/** @brief Port 60000E write. */
void ticalc68_link_direct_write(ticalc68_link *k, uint8_t value);
/** @brief Port 60000F read. */
uint8_t ticalc68_link_data_read(ticalc68_link *k);
/** @brief Port 60000F write. */
void ticalc68_link_data_write(ticalc68_link *k, uint8_t value);
/** @brief Whether level 4 is asserted. */
bool ticalc68_link_irq(const ticalc68_link *k);
/** @brief The other end holds wires low (bit 0 D0, bit 1 D1). */
void ticalc68_link_set_remote(ticalc68_link *k, uint8_t low);
/** @brief A byte arrives; true if accepted (sender and receiver on, buffer empty). */
bool ticalc68_link_deliver(ticalc68_link *k, uint8_t value);
/** @brief The byte in the transmit buffer finished sending; true and the byte if there was one. */
bool ticalc68_link_take_tx(ticalc68_link *k, uint8_t *value);
/** @brief A timeout or protocol violation. */
void ticalc68_link_set_error(ticalc68_link *k);

#endif
