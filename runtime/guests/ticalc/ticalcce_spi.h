/**
 * @file ticalcce_spi.h
 * @brief The SPI controller of the TI-84 Plus CE (ports D000-D07F,
 * memory-mapped at 0xF80000) and the LCD panel commands it carries.
 *
 * Facts: WikiTI 84PCE:Ports:D000 (a Faraday FTSSP010-style controller) and
 * 84PCE:LCD Controller (the command list). Registers (offset): 00 CR0
 * (default 0x182B, 16 bits, protocol in bits 12-15), 04 CR1 (default
 * 0x0002000B, 23 bits: bits 0-15 clock divider - 1, bits 16-22 entry
 * length in bits - 1), 08 CR2 (default 0x10C, 12 bits: bit 0 transfer
 * and chip select, bit 1 data output enable, bit 2 clears the receive
 * FIFO, bit 3 clears the send FIFO, bit 6 reset, bit 7 receive enable, bit
 * 8 send enable, bits 9-11 chip select), 0C status (read only: bit 0
 * receive FIFO full, bit 1 send FIFO not full, bit 2 busy, bits 4-8
 * receive count, bits 12-16 send count), 10 interrupt control (default
 * 0x21; bit 0 to 3 enables, bits 7-11 receive threshold, bits 12-16 send
 * threshold), 14 interrupt status (read only, bits 0 and 1 clear when
 * read; bit 2 the receive count is at or over its non-zero threshold, bit
 * 3 the send count is at or under its non-zero threshold), 18 the FIFO
 * (writes push, reads pop; the entry is moved when the low byte is
 * accessed), 1C and 64 the features 0x0E0F0F1F, 60 the revision 0x00012100.
 * The base clock is 24 MHz; an entry of n bits takes n x divider base
 * clocks.
 *
 * The panel protocol is 9 bits per byte: a 0 bit then a command byte, a 1
 * bit then a parameter byte. TI uses 3-bit entries (three per byte). The
 * bits of the entries are collected most significant bit first. The
 * panel here records what the OS sends and models only the commands the
 * OS uses to initialise it (the first table of the page): 01 reset, 10 and
 * 11 sleep, 13 normal mode, 20 and 21 inversion, 28 and 29 display off and
 * on, 2A and 2B windows, 2C and 3C memory writes, 36 memory data access,
 * 3A pixel format; the others are kept in the log with their parameters.
 *
 * Where the sources are silent (relift decisions): receiving does not
 * work on the hardware (the page), so no receive entries are ever queued;
 * a transfer runs while CR2 bit 0 and bit 8 are set and the send FIFO has
 * entries; a send FIFO of 16 entries; the panel's memory pixels are not
 * stored (the frame comes from the PL111 DMA).
 */
#ifndef RELIFT_TICALCCE_SPI_H
#define RELIFT_TICALCCE_SPI_H

#include "ticalc_model.h"

enum { TICALCCE_SPI_FIFO = 16, TICALCCE_SPI_LOG = 64, TICALCCE_SPI_PARAMS = 16 };

/** @brief One command the panel got, with the first parameters. */
typedef struct ticalcce_spi_cmd {
    uint8_t command;
    uint8_t count;
    uint8_t param[TICALCCE_SPI_PARAMS];
} ticalcce_spi_cmd;

/** @brief What the panel knows. */
typedef struct ticalcce_panel {
    bool sleeping;
    bool display_on;
    bool inverted;
    uint8_t madctl;
    uint8_t pixel_format;
    uint16_t column[2];
    uint16_t row[2];
    uint32_t commands;
    ticalcce_spi_cmd log[TICALCCE_SPI_LOG];
    unsigned log_head;
} ticalcce_panel;

/** @brief Everything a save state holds. */
typedef struct ticalcce_spi {
    uint32_t cr0, cr1, cr2, ictl, istat;
    uint32_t fifo[TICALCCE_SPI_FIFO];
    unsigned head, count;
    uint32_t staging;
    uint64_t acc;
    unsigned shift_bits;
    uint16_t shifter;
    ticalcce_panel panel;
} ticalcce_spi;

/** @brief Power on: the documented defaults, panel asleep with the display off. */
void ticalcce_spi_init(ticalcce_spi *s);
/** @brief Runs over CPU clocks at cpu_hz; sends queued entries. */
void ticalcce_spi_advance(ticalcce_spi *s, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0x7F. */
uint8_t ticalcce_spi_read(ticalcce_spi *s, unsigned offset);
/** @brief Byte write of offset 0 to 0x7F. */
void ticalcce_spi_write(ticalcce_spi *s, unsigned offset, uint8_t value);
/** @brief Whether the interrupt line is high. */
bool ticalcce_spi_line(const ticalcce_spi *s);
/** @brief Hands one 9-bit frame (bit 8 set for a parameter) to the panel. */
void ticalcce_panel_frame(ticalcce_panel *p, unsigned frame);

#endif
