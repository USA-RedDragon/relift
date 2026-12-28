/**
 * @file cdc.h
 * @brief The Sega CD's CD controller, an LC8951: its register file behind the
 * sub CPU's $FF8004 and $FF8006 ports, the 16 KiB sector buffer, the decoder
 * that writes each data sector's header and data into it, and the data
 * transfer to the host ports or by DMA to PCM RAM, PRG-RAM and Word RAM.
 *
 * Ported from ares (md/mcd/cdc.cpp, cdc-transfer.cpp, io-internal.cpp); like
 * ares it models a controller that never sees a read error. It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Time is in sub CPU clocks (12.5 MHz). Every 384 clocks the stopwatch
 * counts; every 6 clocks one DMA word moves.
 */
#ifndef RELIFT_SEGACD_CDC_H
#define RELIFT_SEGACD_CDC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Bytes in the sector buffer. */
#define SEGACD_CDC_RAM 0x4000u
/** @brief Bytes in one raw sector. */
#define SEGACD_SECTOR 2352u

/** @brief Transfer destinations, the DD field of $FF8004 bits 8-10. */
enum {
    SEGACD_CDC_DEST_MAIN = 2,
    SEGACD_CDC_DEST_SUB = 3,
    SEGACD_CDC_DEST_PCM = 4,
    SEGACD_CDC_DEST_PRG = 5,
    SEGACD_CDC_DEST_WORD = 7,
};

/** @brief The DMA targets: the machine fills these in. */
typedef struct segacd_cdc_bus {
    /** @brief Passed to every callback. */
    void *user;
    /** @brief A byte to the PCM chip's bus at addr ($1000-$1FFF, the RAM window). */
    void (*pcm_write)(void *user, uint16_t addr, uint8_t value);
    /** @brief A word to PRG-RAM at its sub CPU address ($000000-$07FFFF, even). */
    void (*prg_write)(void *user, uint32_t addr, uint16_t value);
    /** @brief A word to Word RAM at its sub CPU address ($080000-$0BFFFF in 2M mode, $0C0000-$0DFFFF in 1M mode). */
    void (*wram_write)(void *user, uint32_t addr, uint16_t value);
} segacd_cdc_bus;

/** @brief An interrupt source: pending follows enable when raised. */
typedef struct segacd_irq_line {
    bool enable;
    bool pending;
} segacd_irq_line;

/** @brief The controller's state. */
typedef struct segacd_cdc {
    /** @brief The sector buffer, bytes in big-endian word order. */
    uint8_t ram[SEGACD_CDC_RAM];
    /** @brief The register file address, $FF8004 bits 0-4. */
    uint8_t address;
    /** @brief The 12-bit stopwatch at $FF800C. */
    uint16_t stopwatch;
    /** @brief The level 5 line the gate array sees; enable is $FF8032 bit 5. */
    segacd_irq_line irq;
    struct {
        bool enable;
        bool pending;
    } decoder_irq, transfer_irq, command_irq;
    struct {
        uint8_t fifo[8];
        uint8_t read;
        uint8_t write;
        bool empty;
    } command;
    struct {
        uint8_t fifo[8];
        uint8_t read;
        uint8_t write;
        bool empty;
        bool enable;
        bool active;
        bool busy;
        bool wait;
    } status;
    struct {
        uint8_t destination;
        uint32_t address;
        uint16_t source;
        uint16_t target;
        uint16_t pointer;
        uint16_t length;
        bool enable;
        bool active;
        bool busy;
        bool wait;
        bool ready;
        bool completed;
    } transfer;
    struct {
        bool enable;
        bool mode;
        bool form;
        bool valid;
        bool crc_ok;
        uint8_t next_header;
    } decoder;
    /** @brief HEAD0-3 with CTRL1 SHDREN clear: minute, second, frame (BCD) and mode. */
    uint8_t header[4];
    /** @brief HEAD0-3 with SHDREN set: file, channel, submode, coding. */
    uint8_t subheader[4];
    struct {
        bool head, mode, form, command_break, mode_byte_check, erasure_request;
        bool write_request, p_correction, q_correction, auto_correction;
        bool error_correction, edc_correction, correction_write, descramble;
        bool sync_detection, sync_interrupt, erasure_correction;
        bool status_trigger, status_control;
    } control;
    /** @brief Word RAM mode, $FF8002 bit 2 (set: 1M); the machine keeps it current. */
    bool wram_1m;
    /** @brief The DMA targets. */
    segacd_cdc_bus bus;
    /** @brief Sub clocks toward the next stopwatch count. */
    uint32_t divider;
    /** @brief Sub clocks toward the next DMA word. */
    uint32_t dma_clocks;
    /** @brief Decoded sectors (for tests and traces). */
    uint32_t decoded;
} segacd_cdc;

/** @brief Powers the controller on: clears the buffer and every register; keeps bus. */
void segacd_cdc_reset(segacd_cdc *c);
/** @brief Decodes a data sector; raw is NULL if unreadable, and unverified image data retains legacy status. */
void segacd_cdc_decode_source(segacd_cdc *c, int32_t lba, const uint8_t *raw, bool edc_verified);
/** @brief Latches raw mode/form preview from the next data block, or clears it when unavailable. */
void segacd_cdc_preview(segacd_cdc *c, const uint8_t *raw);
/** @brief Reads the register at the current address ($FF8006). */
uint8_t segacd_cdc_reg_read(segacd_cdc *c);
/** @brief Writes the register at the current address ($FF8006). */
void segacd_cdc_reg_write(segacd_cdc *c, uint8_t value);
/** @brief Reads one host data word ($FF8008 for the sub CPU, $A12008 for the main CPU); $FFFF when not ready. */
uint16_t segacd_cdc_host_read(segacd_cdc *c);
/** @brief Moves one DMA word when a DMA transfer is active. */
void segacd_cdc_dma(segacd_cdc *c);
/** @brief Runs the stopwatch and DMA for this many sub CPU clocks. */
void segacd_cdc_step(segacd_cdc *c, uint32_t clocks);
/** @brief Reads a sub CPU port $FF8004-$FF800D; addr is the low 9 address bits, even. */
uint16_t segacd_cdc_io_read(segacd_cdc *c, uint32_t addr);
/** @brief Writes a sub CPU port $FF8004-$FF800D; upper and lower select the bytes. */
void segacd_cdc_io_write(segacd_cdc *c, uint32_t addr, uint16_t value, bool upper, bool lower);
/** @brief The main CPU's view of $A12004: destination, DSR and EDT. */
uint16_t segacd_cdc_main_ctrl(const segacd_cdc *c);
/** @brief Recomputes the level 5 line from the three sources. */
void segacd_cdc_poll(segacd_cdc *c);

#endif
