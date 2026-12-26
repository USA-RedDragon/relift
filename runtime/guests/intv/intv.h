/**
 * @file intv.h
 * @brief The Mattel Intellivision Master Component around the CP1610: the
 * bus decode of the 16-bit word address space, the system RAMs, the EXEC
 * and GROM windows, GRAM, the cartridge (cart.h), the AY-3-8914 PSG
 * (psg.h) and the two hand controllers (ctrl.h), with the CP1610 runtime's
 * bus and interrupt hooks.
 *
 * The map, from jzIntv's public memory_map.txt (and MAME's
 * src/mame/mattel/intv.cpp, BSD-3-Clause, used as facts):
 * - $0000-$003F the STIC registers, and their aliases $4000-$403F,
 *   $8000-$803F, $C000-$C03F, which reach the STIC on reads and writes but
 *   whose read data the CPU never sees (the cartridge answers there);
 * - $0040-$005F the Intellicart bankswitch registers, write only;
 * - $0100-$01EF the 8-bit scratch RAM (240 bytes; reads give the byte with
 *   the upper byte 0, writes keep the low byte);
 * - $01F0-$01FF the PSG (8 bits, upper byte 0 on reads);
 * - $0200-$035F the 16-bit system RAM (352 words);
 * - $1000-$1FFF the EXEC ROM and $3000-$37FF the GROM (2048 bytes, upper
 *   byte 0 on reads), both images the caller supplies: relift ships
 *   neither;
 * - $3800-$3FFF GRAM, 512 bytes, the address decoded to 9 bits so
 *   $3A00-$3FFF mirror it, and its write-only aliases $7800-$7FFF,
 *   $B800-$BFFF and $F800-$FFFF (writes update GRAM, reads are the
 *   cartridge's);
 * - every other address is the cartridge's, except that it never answers
 *   reads of $0000-$04FF, $1000-$1FFF or $3000-$3FFF (LUIGI V1.0's
 *   forbidden ranges). Every write also reaches the cartridge, so WOM
 *   under a system device captures it (LUIGI's [memattr] usage note).
 * A read nothing answers gives INTV_OPEN_BUS, the CP1610 layer's value for
 * an unmapped read.
 *
 * Time is CPU cycles (rl_ctx.time) from power on; the CPU runs at a
 * quarter of the system clock (3.579545 MHz NTSC, 4 MHz PAL).
 *
 * The memory window is the CP1610 window (RL_CP1610_WINDOW bytes, the word
 * at a at mem + 2a, low byte first). The machine keeps in it the word a
 * read of every address gives without side effects (intv_peek), and it is
 * the storage of the two system RAMs and of every cartridge paragraph that
 * is readable, writable and 16 bits wide, so lifted code may read and write
 * those directly (narrow cartridge RAM and the 8-bit scratch RAM keep only
 * the low byte, so their writes must come through intv_write): the machine moves cartridge RAM words between the window and
 * the cartridge memory when a page flip or a bankswitch remaps them, and
 * intv_sync does the same for the whole map.
 *
 * The STIC is not in this file. It plugs into the intv_video slot: its
 * registers and aliases, whether the CPU reaches GROM and GRAM now (the
 * STIC holds the bus during the active display), its INTRM request and
 * acknowledge, and the BUSRQ cycles it holds the bus for, which the run
 * layer passes to rl_cp1610_busrq. With no video attached the registers
 * read INTV_OPEN_BUS and drop writes, GROM and GRAM are always reachable,
 * INTRM never rises and BUSRQ is 0.
 */
#ifndef RELIFT_INTV_H
#define RELIFT_INTV_H

#include <relift/cp1610/hook.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cart.h"
#include "cp1610.h"
#include "ctrl.h"
#include "psg.h"

/** @brief The value of a read nothing answers. */
#define INTV_OPEN_BUS 0xFFFFu
/** @brief Words of the EXEC window ($1000-$1FFF). */
#define INTV_EXEC_WORDS 0x1000u
/** @brief Bytes of GROM ($3000-$37FF). */
#define INTV_GROM_SIZE 0x800u
/** @brief Bytes of GRAM. */
#define INTV_GRAM_SIZE 0x200u
/** @brief Bytes of 8-bit scratch RAM ($0100-$01EF). */
#define INTV_RAM8_SIZE 0xF0u
/** @brief Words of 16-bit system RAM ($0200-$035F). */
#define INTV_RAM16_WORDS 0x160u

/** @brief The console's video standard. */
typedef enum intv_region {
    INTV_NTSC = 0,
    INTV_PAL
} intv_region;

/** @brief The slot the STIC fills. Any callback may be NULL (see the file doc). */
typedef struct intv_video {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief A read of STIC register reg (0-0x3F); alias is true at $4000, $8000 and $C000, where the CPU drops the value. */
    uint16_t (*reg_read)(void *opaque, uint16_t reg, bool alias, uint64_t now);
    /** @brief A write of STIC register reg (0-0x3F), at the register or an alias. */
    void (*reg_write)(void *opaque, uint16_t reg, uint16_t value, bool alias, uint64_t now);
    /** @brief Whether the CPU reaches GROM and GRAM at now; while not, reads give INTV_OPEN_BUS and writes are dropped. */
    bool (*gfx_open)(void *opaque, uint64_t now);
    /** @brief INTRM, nonzero while the STIC requests an interrupt. */
    uint8_t (*intrm)(void *opaque);
    /** @brief The CPU takes the interrupt. */
    void (*ack)(void *opaque);
    /** @brief CPU cycles the STIC has held the bus (BUSRQ) since the last call, up to now. */
    uint64_t (*busrq)(void *opaque, uint64_t now);
} intv_video;

/** @brief The machine. */
typedef struct intv {
    intv_region region;
    /** @brief The system clock, Hz. */
    uint32_t sys_hz;
    uint8_t *mem;
    const uint16_t *exec;
    size_t exec_words;
    const uint8_t *grom;
    uint8_t gram[INTV_GRAM_SIZE];
    intv_cart cart;
    intv_psg psg;
    /** @brief The controllers: 0 the left (PSG port B, $01FF), 1 the right (port A, $01FE). */
    intv_hand hand[2];
    intv_video video;
    rl_cp1610_bus bus;
    rl_cp1610_ints ints;
} intv;

/**
 * @brief Power on. mem is the CP1610 window; exec the EXEC's words for
 * $1000 onward (at most INTV_EXEC_WORDS, kept by pointer); grom the
 * INTV_GROM_SIZE GROM bytes (kept by pointer); img the cartridge and
 * cart_mem its INTV_CART_WORDS-word memory. Returns 0, or -1 for a missing
 * or oversized input or a cartridge intv_cart_init refuses.
 */
int intv_init(intv *m, uint8_t *mem, const uint16_t *exec, size_t exec_words, const uint8_t *grom,
              size_t grom_len, const intv_cart_image *img, uint16_t *cart_mem, intv_region region);
/** @brief Console reset at cycle now: the cartridge's tables go back to the initial ones and the PSG's registers to 0; RAM and GRAM keep their contents. */
void intv_reset(intv *m, uint64_t now);
/** @brief Plugs the STIC in (NULL unplugs it). */
void intv_attach_video(intv *m, const intv_video *v);
/** @brief The word a read of addr gives now, without side effects and without the STIC's gating. */
uint16_t intv_peek(const intv *m, uint16_t addr);
/** @brief A CPU read of addr at cycle now. */
uint16_t intv_read(intv *m, uint16_t addr, uint64_t now);
/** @brief A CPU write of value to addr at cycle now. */
void intv_write(intv *m, uint16_t addr, uint16_t value, uint64_t now);
/** @brief Moves every cartridge RAM word from the window to the cartridge memory and refills the window. */
void intv_sync(intv *m);
/** @brief Sets both controllers' inputs (0 left, 1 right). */
void intv_set_input(intv *m, const intv_hand hand[2]);
/** @brief The CPU cycles of BUSRQ the STIC owes up to now (0 with no video). */
uint64_t intv_busrq(intv *m, uint64_t now);
/** @brief Catches the PSG up to now and moves up to max samples out; returns how many. */
size_t intv_audio_take(intv *m, uint64_t now, rl_ay_sample *out, size_t max);
/** @brief The bus for rl_cp1610_bus_map. */
const rl_cp1610_bus *intv_bus(const intv *m);
/** @brief The interrupt input for rl_cp1610_attach. */
const rl_cp1610_ints *intv_ints(const intv *m);

#endif
