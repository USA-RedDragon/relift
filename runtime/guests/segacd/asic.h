/**
 * @file asic.h
 * @brief The Sega CD graphics ASIC: the stamp renderer that rotates and
 * scales a map of 16x16 or 32x32 stamps into a cell image in Word RAM.
 *
 * Behavior is ported from ares, https://github.com/ares-emulator/ares,
 * commit 0b928930af4cc59ed99e942996f0d3c815379388, files md/mcd/gpu.cpp,
 * md/mcd/mcd.hpp and md/mcd/io-internal.cpp, under the ISC license:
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
 * Word RAM layout. The caller owns Word RAM in 2M mode as
 * SEGACD_ASIC_WRAM_SIZE / 2 host-order 16-bit words, word k being sub CPU
 * address 0x80000 + 2k, and the renderer reads and writes it in place (no
 * copy), so it sees every CPU write made before each of its reads. A pixel
 * (nibble) address n names word n >> 2; nibble 0 of a word is its bits
 * 12-15, nibble 3 its bits 0-3.
 *
 * Map entries and trace vectors are 16-bit words read in that order. A map
 * entry holds the stamp index in bits 0-10 (bits 0-1 ignored for 32x32
 * stamps), RT in bits 13-14 (bit 13 rotates 90 degrees, bit 14 rotates 180)
 * and HF in bit 15. A stamp is 16x16 or 32x32 pixels stored as a column-major
 * set of 8x8 cells, 128 bytes per 16x16 unit; index 0 is transparent.
 * A trace vector is four words per line: X start and Y start in 13.3
 * pixels, then dX and dY as signed 5.11.
 *
 * The image buffer is a column-major cell image: cells of 8x8 pixels at
 * 4 bits (32 bytes), (vcells + 1) cells per column. Each rendered line
 * advances the image address by one cell row (8 nibbles).
 *
 * Time is in sub CPU clocks. Writing the trace vector base ($66) in 2M mode
 * starts an operation; each line takes 5 * hdots clocks (ares gpu.cpp line
 * 105, period = 5 * image.hdots), split flat into hdots dots of 5 clocks.
 * The renderer works dot by dot on live Word RAM, in ares's access order
 * (gpu.cpp render, lines 45-98):
 *
 * - at a line's clock 0 (the start of the operation for the first line, the
 *   end of the previous line for the others) it reads the line's four trace
 *   vector words (lines 45-49);
 * - dot k, at the line's clock 5 * (k + 1), reads its stamp map entry (line
 *   64), then its stamp pixel (line 78), then the image pixel under it (line
 *   86), and writes the merged pixel (line 93);
 * - the last dot falls on the line's end, 5 * hdots, where the image address
 *   advances one cell row (line 10); after the last of vdots lines (0 means
 *   256) the busy flag ($58 bit 15) clears and the irq callback runs once at
 *   that same clock (lines 11-13), so busy, the interrupt and the total time
 *   are ares's. The caller applies the interrupt mask register.
 *
 * Accesses due at a clock happen when run() reaches it: a caller that runs
 * the renderer up to a CPU access's clock before making the access gives a
 * CPU write before an access's clock to that access, and one at or after it
 * to later accesses only. Each dot reads the
 * size, repeat, cell height and priority registers as they are at its clock;
 * the map base, image start, dot count and line count are latched at the
 * start.
 */
#ifndef RELIFT_SEGACD_ASIC_H
#define RELIFT_SEGACD_ASIC_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Bytes of Word RAM the renderer addresses in 2M mode. */
#define SEGACD_ASIC_WRAM_SIZE 0x40000u
/** @brief Sub CPU clocks per horizontal dot of each line. */
#define SEGACD_ASIC_CLOCKS_PER_DOT 5u

/** @brief Stamp data size register: RPT, the repeat bit. */
#define SEGACD_ASIC_REG_STAMP_SIZE 0x58u
/** @brief Stamp map base address register. */
#define SEGACD_ASIC_REG_MAP_BASE 0x5Au
/** @brief Image buffer V cell size register. */
#define SEGACD_ASIC_REG_VCELLS 0x5Cu
/** @brief Image buffer start address register. */
#define SEGACD_ASIC_REG_IMAGE_BASE 0x5Eu
/** @brief Image buffer offset register (bits 0-2 H dots, 3-5 V dots). */
#define SEGACD_ASIC_REG_OFFSET 0x60u
/** @brief Image buffer H dot size register. */
#define SEGACD_ASIC_REG_HDOTS 0x62u
/** @brief Image buffer V dot size register. */
#define SEGACD_ASIC_REG_VDOTS 0x64u
/** @brief Trace vector base address register; a write starts an operation. */
#define SEGACD_ASIC_REG_VECTOR_BASE 0x66u

/** @brief Byte lanes of a register write: bits 0-7. */
#define SEGACD_ASIC_LOWER 1u
/** @brief Byte lanes of a register write: bits 8-15. */
#define SEGACD_ASIC_UPPER 2u

/** @brief Priority mode, memory mode register bits 3-4. */
typedef enum segacd_asic_priority {
    /** @brief Every pixel is written. */
    SEGACD_ASIC_PM_OFF = 0,
    /** @brief Underwrite: a nonzero pixel already in the image is kept. */
    SEGACD_ASIC_PM_UNDERWRITE = 1,
    /** @brief Overwrite: a zero stamp pixel keeps the image pixel. */
    SEGACD_ASIC_PM_OVERWRITE = 2,
    /** @brief The reserved mode: the image is left as it was. */
    SEGACD_ASIC_PM_RESERVED = 3,
} segacd_asic_priority;

struct segacd_asic;

/** @brief Called once when an operation finishes (the level 1 interrupt). */
typedef void (*segacd_asic_irq_fn)(struct segacd_asic *asic, void *user);

/** @brief The renderer's registers and the operation in flight. */
typedef struct segacd_asic {
    /** @brief Word RAM, SEGACD_ASIC_WRAM_SIZE / 2 words, owned by the caller. */
    uint16_t *wram;
    /** @brief The completion callback, or NULL. */
    segacd_asic_irq_fn irq;
    /** @brief Passed to irq. */
    void *user;

    /** @brief RPT: the map repeats instead of reading outside as 0. */
    bool repeat;
    /** @brief SMS: 0 for 16x16 stamps, 1 for 32x32. */
    uint8_t stamp_size;
    /** @brief STS: 0 for a 1x1 screen (256 pixels), 1 for 16x16 (4096). */
    uint8_t map_size;
    /** @brief Stamp map base, a Word RAM byte address (bits 7-17). */
    uint32_t map_base;
    /** @brief Image buffer cells per column, less one. */
    uint8_t vcells;
    /** @brief Image buffer start, a Word RAM byte address (bits 5-17). */
    uint32_t image_base;
    /** @brief Image buffer offset in pixels: bits 0-2 H, bits 3-5 V. */
    uint8_t offset;
    /** @brief Pixels per line (9 bits). */
    uint16_t hdots;
    /** @brief Lines per operation (8 bits; 0 means 256). */
    uint8_t vdots;
    /** @brief Trace vector base, a Word RAM byte address (bits 3-17). */
    uint32_t vector_base;

    /** @brief Priority mode from the memory mode register. */
    uint8_t priority;
    /** @brief The memory mode register's 1M bit; operations need 2M. */
    bool mode_1m;

    /** @brief An operation is running (the busy flag). */
    bool active;
    /** @brief Lines left in the running operation. */
    uint8_t lines;
    /** @brief Clocks spent on the line in progress. */
    uint32_t counter;
    /** @brief Clocks per line of the running operation. */
    uint32_t period;
    /** @brief Next image pixel address (nibbles, 19 bits). */
    uint32_t image_addr;
    /** @brief Next trace vector word index (17 bits). */
    uint32_t vector_addr;
    /** @brief Stamp map word index of the running operation (17 bits). */
    uint32_t map_addr;
    /** @brief Dots of the line in progress already drawn. */
    uint32_t dot;
    /** @brief Next image pixel address of the line in progress (nibbles). */
    uint32_t pixel_addr;
    /** @brief Source X of the next dot, 13.11 fixed point (24 bits). */
    uint32_t x;
    /** @brief Source Y of the next dot, 13.11 fixed point (24 bits). */
    uint32_t y;
    /** @brief Per-dot X step of the line in progress, sign-extended. */
    uint32_t xstep;
    /** @brief Per-dot Y step of the line in progress, sign-extended. */
    uint32_t ystep;
} segacd_asic;

/**
 * @brief Clears the registers and stops any operation.
 * @param wram Word RAM, SEGACD_ASIC_WRAM_SIZE / 2 words.
 */
void segacd_asic_init(segacd_asic *asic, uint16_t *wram, segacd_asic_irq_fn irq, void *user);

/**
 * @brief Sets what the renderer reads from the memory mode register $02:
 * bit 2 (1M mode) and bits 3-4 (priority mode).
 */
void segacd_asic_set_memory_mode(segacd_asic *asic, uint16_t value);

/**
 * @brief A sub CPU write to a renderer register.
 * @param reg The register's offset, $58 to $66 (the address's low 8 bits).
 * @param lanes SEGACD_ASIC_LOWER and/or SEGACD_ASIC_UPPER.
 */
void segacd_asic_write_reg(segacd_asic *asic, uint32_t reg, uint16_t value, unsigned lanes);

/** @brief A sub CPU read of a renderer register; unmapped bits read 0. */
uint16_t segacd_asic_read_reg(const segacd_asic *asic, uint32_t reg);

/** @brief Advances the renderer by clocks sub CPU clocks. */
void segacd_asic_run(segacd_asic *asic, uint32_t clocks);

/** @brief Clocks until the line in progress ends (its last dot is written), or 0 when idle. */
uint32_t segacd_asic_next(const segacd_asic *asic);

/** @brief Reads the pixel at nibble address n of Word RAM. */
uint8_t segacd_asic_peek(const segacd_asic *asic, uint32_t n);

/** @brief Writes the pixel at nibble address n of Word RAM. */
void segacd_asic_poke(segacd_asic *asic, uint32_t n, uint8_t pixel);

#endif