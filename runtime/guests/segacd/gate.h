/**
 * @file gate.h
 * @brief The Sega CD gate array: the memory it owns (PRG-RAM, Word RAM,
 * backup RAM), the main-side expansion window and registers at $A12000, the
 * sub-side map and registers at $FF8000, the Word RAM ownership handshake, the
 * sub CPU's interrupt controller, the timer, the stopwatch and the font
 * expander.
 *
 * Ported from ares (md/mcd/io-external.cpp, io-internal.cpp, bus-external.cpp,
 * bus-internal.cpp, irq.cpp, timer.cpp). It carries this notice:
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
 * The CDC, the CDD, the PCM chip and the graphics ASIC are not here. Their
 * address ranges are forwarded through segacd_gate_ops, and a callback that is
 * NULL leaves a read as open bus and drops a write.
 *
 * Words are host integers holding the 68000's big-endian word. Reads take the
 * open-bus word the caller last saw; bits no register drives come back from it
 * unchanged.
 */
#ifndef RELIFT_SEGACD_GATE_H
#define RELIFT_SEGACD_GATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SEGACD_PRG_WORDS (512u * 1024u / 2u)
#define SEGACD_WORD_WORDS (256u * 1024u / 2u)
#define SEGACD_BACKUP_BYTES (8u * 1024u)
#define SEGACD_BIOS_BYTES (128u * 1024u)

/** @brief The interrupt levels of the sub CPU the gate array drives. */
enum {
    SEGACD_IRQ_ASIC = 1,
    SEGACD_IRQ_MAIN = 2,
    SEGACD_IRQ_TIMER = 3,
    SEGACD_IRQ_CDD = 4,
    SEGACD_IRQ_CDC = 5,
    SEGACD_IRQ_SUBCODE = 6,
};

/**
 * @brief The gate's links to the rest of the machine. Every callback gets
 * user first.
 *
 * The forwarded reads and writes take the full bus address, the byte lanes
 * and, for a read, the open-bus word. The CDC gets $A12004 (main side) and
 * $FF8004-$FF800A, the CDD $FF8034-$FF804B, $FF8068 and $FF8100-$FF81FF, the
 * ASIC $FF8058-$FF8066, the PCM chip $FF0000-$FF7FFF (the address is the bus
 * address shifted right once; low byte lane only).
 */
typedef struct segacd_gate_ops {
    void *user;
    /** @brief The highest pending, enabled sub IRQ level, 0 when none; called when it changes. */
    void (*set_sub_ipl)(void *user, unsigned level);
    /** @brief The main CPU's level 2 interrupt, raised by segacd_gate_raise_main_irq2. */
    void (*main_irq2)(void *user);
    /** @brief The sub CPU is reset (main wrote run low while it ran). */
    void (*sub_reset)(void *user);
    void (*prg_written)(void *user, uint32_t address, bool upper, bool lower, bool sub);
    /** @brief The sub side wrote the peripheral reset bit ($FF8000 bit 0) low. */
    void (*peripheral_reset)(void *user);
    uint16_t (*cdc_read)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    void (*cdc_write)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    uint16_t (*cdd_read)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    void (*cdd_write)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    uint16_t (*asic_read)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    void (*asic_write)(void *user, uint32_t address, bool upper, bool lower, uint16_t data);
    uint16_t (*pcm_read)(void *user, uint32_t address, uint16_t data);
    void (*pcm_write)(void *user, uint32_t address, uint8_t data);
} segacd_gate_ops;

/** @brief The gate array and the memory it owns. */
typedef struct segacd_gate {
    segacd_gate_ops ops;
    uint16_t prg[SEGACD_PRG_WORDS];
    uint16_t word[SEGACD_WORD_WORDS];
    uint8_t backup[SEGACD_BACKUP_BYTES];
    const uint8_t *bios;
    size_t bios_size;

    bool run;
    bool request;
    bool halt;
    bool word_mode;
    bool word_switch_request;
    bool word_switch;
    bool word_select;
    uint8_t word_priority;
    uint8_t prg_bank;
    uint8_t prg_protect;
    uint16_t word_latch;
    bool vdp_dma_active;
    uint32_t vector_level4;

    bool led_red;
    bool led_green;

    uint8_t cfm;
    uint8_t cfs;
    uint16_t command[8];
    uint16_t status[8];

    bool irq_enable[7];
    bool irq_pending[7];
    unsigned ipl;

    uint8_t timer_frequency;
    uint8_t timer_counter;
    uint16_t stopwatch;

    uint8_t font_background;
    uint8_t font_foreground;
    uint16_t font_data;
} segacd_gate;

/** @brief Clears the whole gate, memory included, and installs ops. */
void segacd_gate_init(segacd_gate *g, const segacd_gate_ops *ops);
/** @brief Power-on (reset false) or a console reset (true: the level 4 vector stays). Memory is kept. */
void segacd_gate_power(segacd_gate *g, bool reset);
/** @brief The main side's view of the boot ROM ($000000-$01FFFF): big-endian bytes, not copied. */
void segacd_gate_set_bios(segacd_gate *g, const uint8_t *bios, size_t size);

/** @brief Main CPU read of the expansion window; address is the 22-bit cartridge-space offset. */
uint16_t segacd_gate_main_read(segacd_gate *g, uint32_t address, uint16_t data);
void segacd_gate_main_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data);
/** @brief Main CPU registers: address is the bus address of $A12000-$A120FF (the upper half mirrors). */
uint16_t segacd_gate_main_io_read(segacd_gate *g, uint32_t address, uint16_t data);
void segacd_gate_main_io_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data);

/** @brief Sub CPU read; address is the 24-bit bus address. */
uint16_t segacd_gate_sub_read(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data);
/**
 * @brief Sub CPU write. Returns false when the access has to wait (2M mode
 * and the main CPU owns Word RAM): the caller holds the bus and retries.
 */
bool segacd_gate_sub_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data);

/** @brief Raises a sub IRQ (levels 1 to 6): pending only when its mask bit is set; false for a bad level or one already pending. */
bool segacd_gate_raise_sub_irq(segacd_gate *g, unsigned level);
/** @brief Clears a sub IRQ; true if it was pending. The sub CPU calls it when it takes the interrupt. */
bool segacd_gate_lower_sub_irq(segacd_gate *g, unsigned level);
/** @brief The main CPU's level 2 interrupt, through ops.main_irq2. */
void segacd_gate_raise_main_irq2(segacd_gate *g);
/** @brief One tick of the 384-sub-clock divider: the timer counts and the stopwatch advances. */
void segacd_gate_clock(segacd_gate *g);
/** @brief Whether the sub CPU is held (reset or bus requested). */
bool segacd_gate_sub_halted(const segacd_gate *g);
/** @brief The stopwatch cleared by the CDC side. */
void segacd_gate_clear_stopwatch(segacd_gate *g);

#endif
