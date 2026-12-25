/**
 * @file dma.h
 * @brief The i8237 DMA controller of the PC-98 (odd ports 01h-1Fh, page
 * registers 21h/23h/25h/27h for channels 1, 2, 3, 0, the boundary mode
 * register 29h and, on 386 and later profiles, the extended page registers
 * 0E05h-0E0Bh), ported from neetan's i8237_dma.rs (BSD-3-Clause, see
 * NOTICE-neetan) with the single, block and demand transfer modes and the
 * software request register added.
 *
 * Four 8-bit channels. Channel 2 serves the 2HD floppy controller and
 * channel 3 the 2DD one (the uPD765 wiring is a later stage; any device
 * attaches through rl_pc98_dma_dev). A transfer unit moves one byte between
 * memory (the bus callbacks, which apply the machine's address mask) and
 * the device, and counts down; the terminal count sets the status bit and
 * either reloads (auto-init) or masks the channel.
 */
#ifndef RELIFT_PC98_DMA_H
#define RELIFT_PC98_DMA_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Channel registers. */
typedef struct rl_pc98_dma_ch {
    uint16_t address, count, start_address, start_count;
    uint8_t page, ext_page, mode, bound;
} rl_pc98_dma_ch;

/** @brief How memory is reached; addresses are the full page:offset values. */
typedef struct rl_pc98_dma_bus {
    void *user;
    uint8_t (*mem_read)(void *user, uint32_t addr);
    void (*mem_write)(void *user, uint32_t addr, uint8_t v);
} rl_pc98_dma_bus;

/** @brief The device on a channel; any callback may be NULL. */
typedef struct rl_pc98_dma_dev {
    void *user;
    /** @brief DREQ: the device wants a transfer (demand mode keeps going while it is true). */
    bool (*drq)(void *user);
    /** @brief Memory write transfer: the byte the device supplies. */
    uint8_t (*read)(void *user);
    /** @brief Memory read transfer: the byte the device receives. */
    void (*write)(void *user, uint8_t v);
    /** @brief The channel reached its terminal count (EOP). */
    void (*tc)(void *user);
} rl_pc98_dma_dev;

/** @brief The controller; everything a save state holds except the callbacks. */
typedef struct rl_pc98_dma {
    rl_pc98_dma_ch ch[4];
    bool flip_flop;
    uint8_t command, mask, status, request;
    /** @brief Page register bits that exist (0Fh on 8086 and V30 profiles, FFh otherwise). */
    uint8_t page_mask;
    /** @brief The extended page registers 0E05h-0E0Bh exist. */
    bool has_ext_pages;
    rl_pc98_dma_bus bus;
    rl_pc98_dma_dev dev[4];
} rl_pc98_dma;

/** @brief Power on: every channel masked. */
void rl_pc98_dma_reset(rl_pc98_dma *d, uint8_t page_mask, bool has_ext_pages, const rl_pc98_dma_bus *bus);
/** @brief Attaches the device of channel ch (0-3). */
void rl_pc98_dma_attach(rl_pc98_dma *d, unsigned ch, const rl_pc98_dma_dev *dev);
/** @brief Handles a read of port; false when the port is not the controller's (value untouched). */
bool rl_pc98_dma_read(rl_pc98_dma *d, uint16_t port, uint8_t *value);
/** @brief Handles a write of port; false when the port is not the controller's. */
bool rl_pc98_dma_write(rl_pc98_dma *d, uint16_t port, uint8_t v);
/**
 * @brief Services channel ch: moves up to max bytes while the channel is
 * unmasked and the controller enabled. Single mode moves one byte, block
 * mode moves until the terminal count, demand mode while the device's DREQ
 * holds. Cascade mode and verify transfers move nothing between memory and
 * the device (verify still counts). Returns the bytes counted; *tc is set
 * when the terminal count was reached.
 */
unsigned rl_pc98_dma_service(rl_pc98_dma *d, unsigned ch, unsigned max, bool *tc);
/** @brief Whether channel ch is unmasked. */
bool rl_pc98_dma_unmasked(const rl_pc98_dma *d, unsigned ch);

#endif
