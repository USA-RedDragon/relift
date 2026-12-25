/**
 * @file dma.h
 * @brief The i8237 DMA controller of the PC-98 (odd ports 01h-1Fh, page
 * registers 21h/23h/25h/27h for channels 1, 2, 3, 0, the boundary mode
 * register 29h and, on 386 and later profiles, the extended page registers
 * 0E05h-0E0Bh): the shared rl_i8237 chip (chips/i8237, see NOTICE-neetan)
 * with this port map. Channel 2 serves the 2HD floppy controller and
 * channel 3 the 2DD one; any device attaches through rl_pc98_dma_dev.
 */
#ifndef RELIFT_PC98_DMA_H
#define RELIFT_PC98_DMA_H

#include "i8237.h"

typedef rl_i8237_ch rl_pc98_dma_ch;
typedef rl_i8237_bus rl_pc98_dma_bus;
typedef rl_i8237_dev rl_pc98_dma_dev;
typedef rl_i8237 rl_pc98_dma;

/** @brief Power on: every channel masked. */
static inline void rl_pc98_dma_reset(rl_pc98_dma *d, uint8_t page_mask, bool has_ext_pages, const rl_pc98_dma_bus *bus)
{
    rl_i8237_reset(d, page_mask, has_ext_pages, bus);
}

/** @brief Attaches the device of channel ch (0-3). */
static inline void rl_pc98_dma_attach(rl_pc98_dma *d, unsigned ch, const rl_pc98_dma_dev *dev)
{
    rl_i8237_attach(d, ch, dev);
}

/** @brief Handles a read of port; false when the port is not the controller's (value untouched). */
bool rl_pc98_dma_read(rl_pc98_dma *d, uint16_t port, uint8_t *value);
/** @brief Handles a write of port; false when the port is not the controller's. */
bool rl_pc98_dma_write(rl_pc98_dma *d, uint16_t port, uint8_t v);

/** @brief Services channel ch (see rl_i8237_service). */
static inline unsigned rl_pc98_dma_service(rl_pc98_dma *d, unsigned ch, unsigned max, bool *tc)
{
    return rl_i8237_service(d, ch, max, tc);
}

/** @brief Whether channel ch is unmasked. */
static inline bool rl_pc98_dma_unmasked(const rl_pc98_dma *d, unsigned ch)
{
    return rl_i8237_unmasked(d, ch);
}

#endif
