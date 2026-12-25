/**
 * @file i8237.h
 * @brief The Intel 8237 DMA controller, guest-neutral (ported from neetan's
 * i8237_dma.rs, BSD-3-Clause, see NOTICE) with the single, block and demand
 * transfer modes, address decrement, auto-init and the software request
 * register added.
 *
 * Four 8-bit channels and the 16 registers of the chip, selected by an
 * index 0-15: 0-7 address and count of channels 0-3 (even address, odd
 * count), 8 command (write) and status (read), 9 request, 10 single mask,
 * 11 mode, 12 clear flip-flop, 13 master clear, 14 clear mask, 15 write
 * all mask bits. The machine maps its ports to these indexes and supplies
 * the bits above the 16-bit address as a page per channel (rl_i8237_set_page,
 * bits 16-23, plus an extended page for bits 24-30 where the machine has
 * one) and a carry mode per channel for the page. A transfer unit moves one
 * byte between memory (the bus callbacks) and the device attached to the
 * channel, and counts down; the terminal count sets the status bit and
 * either reloads (auto-init) or masks the channel.
 */
#ifndef RELIFT_I8237_H
#define RELIFT_I8237_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Channel registers. */
typedef struct rl_i8237_ch {
    uint16_t address, count, start_address, start_count;
    uint8_t page, ext_page, mode, bound;
} rl_i8237_ch;

/** @brief How memory is reached; addresses are the full page:offset values. */
typedef struct rl_i8237_bus {
    void *user;
    uint8_t (*mem_read)(void *user, uint32_t addr);
    void (*mem_write)(void *user, uint32_t addr, uint8_t v);
} rl_i8237_bus;

/** @brief The device on a channel; any callback may be NULL. */
typedef struct rl_i8237_dev {
    void *user;
    /** @brief DREQ: the device wants a transfer (demand mode keeps going while it is true). */
    bool (*drq)(void *user);
    /** @brief Memory write transfer: the byte the device supplies. */
    uint8_t (*read)(void *user);
    /** @brief Memory read transfer: the byte the device receives. */
    void (*write)(void *user, uint8_t v);
    /** @brief The channel reached its terminal count (EOP). */
    void (*tc)(void *user);
} rl_i8237_dev;

/** @brief The controller; everything a save state holds except the callbacks. */
typedef struct rl_i8237 {
    rl_i8237_ch ch[4];
    bool flip_flop;
    uint8_t command, mask, status, request;
    /** @brief Page bits that exist (what rl_i8237_set_page keeps). */
    uint8_t page_mask;
    /** @brief The machine has extended pages (rl_i8237_set_ext_page). */
    bool has_ext_pages;
    rl_i8237_bus bus;
    rl_i8237_dev dev[4];
} rl_i8237;

/** @brief Power on: every channel masked. */
void rl_i8237_reset(rl_i8237 *d, uint8_t page_mask, bool has_ext_pages, const rl_i8237_bus *bus);
/** @brief Attaches the device of channel ch (0-3). */
void rl_i8237_attach(rl_i8237 *d, unsigned ch, const rl_i8237_dev *dev);
/** @brief Reads register reg (0-15): address or count bytes through the flip-flop, status (clears the terminal-count bits), else FFh. */
uint8_t rl_i8237_read(rl_i8237 *d, unsigned reg);
/** @brief Writes register reg (0-15). */
void rl_i8237_write(rl_i8237 *d, unsigned reg, uint8_t v);
/** @brief Sets the page (address bits 16-23) of channel ch, masked by page_mask. */
void rl_i8237_set_page(rl_i8237 *d, unsigned ch, uint8_t v);
/** @brief Sets the extended page (address bits 24-30) of channel ch. */
void rl_i8237_set_ext_page(rl_i8237 *d, unsigned ch, uint8_t v);
/** @brief Sets the page carry mode of channel ch: 0 wraps in the 64 KiB page, 1 carries within the low 4 page bits, 3 carries through all of the page. */
void rl_i8237_set_bound(rl_i8237 *d, unsigned ch, uint8_t mode);
/**
 * @brief Services channel ch: moves up to max bytes while the channel is
 * unmasked and the controller enabled. Single mode moves one byte, block
 * mode moves until the terminal count, demand mode while the device's DREQ
 * holds. Cascade mode and verify transfers move nothing between memory and
 * the device (verify still counts). Returns the bytes counted; *tc is set
 * when the terminal count was reached.
 */
unsigned rl_i8237_service(rl_i8237 *d, unsigned ch, unsigned max, bool *tc);
/** @brief Whether channel ch is unmasked. */
bool rl_i8237_unmasked(const rl_i8237 *d, unsigned ch);

/** @brief Size of a saved state, and save and restore (the bus and devices are not saved). */
size_t rl_i8237_state_size(void);
void rl_i8237_save(const rl_i8237 *d, uint8_t *out);
bool rl_i8237_load(rl_i8237 *d, const uint8_t *in, size_t len);

#endif
