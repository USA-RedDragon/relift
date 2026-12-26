/**
 * @file machine.h
 * @brief The Apple II, II+, IIe, enhanced IIe and IIc without the CPU: the
 * memory map, the soft switches, the language card, the IIe/IIc auxiliary
 * memory MMU, the keyboard, game I/O, the speaker and cassette toggles, the
 * slot interface and the floating bus, behind the bus functions the CPU
 * runtime calls.
 *
 * Relift's own code from the public Apple II Reference Manual, the Apple IIe
 * and IIc Technical Reference Manuals and Sather's "Understanding the Apple
 * II" (facts only). Time is in CPU cycles from power on (one per 6502
 * cycle; a frame is 17,030 cycles of 65 per line and 262 lines, the lines
 * 192-261 the vertical blank).
 *
 * ROM: the caller supplies the machine's ROM image and keeps it alive: 12 KiB
 * ($D000-$FFFF), 16 KiB ($C000-$FFFF; the first page is not used) or, for the
 * IIc, 32 KiB as two 16 KiB banks switched by $C028. Slot cards bring their
 * own $Cn00 page and $C800 expansion ROM images the same way. Nothing here
 * ships or generates ROM contents; a missing ROM reads the floating bus.
 *
 * CPU window (a2_window): lifted code loads and stores memory straight in a
 * 64 KiB buffer, so the machine keeps one that always shows what the CPU
 * reads, in 256-byte pages rebuilt on every switch change. A page whose
 * reads and writes reach one RAM store (direct) holds that RAM and is its
 * only copy while shown (copy on switch); every other page holds its read
 * view and writes must reach a2_write, which drops writes to ROM and sends
 * the rest to the page's write store (a lifted store to an address whose page
 * can be split by RAMWRT, 80STORE or the language card must be an IoStore). The guest's I/O map sends every access
 * to $C000-$CFFF, every write to a page that is not direct and every
 * access to anything with a side effect to a2_read and a2_write.
 *
 * Main RAM is 48 KiB (II, II+) or 64 KiB, plus 64 KiB of auxiliary RAM on
 * the IIe with the extended 80-column card and on the IIc. The II and II+
 * may have a 16 KiB language card in slot 0 ($C080-$C08F); the IIe and IIc
 * have one built in. Not modelled: the IIc mouse and VBL interrupts, the
 * IIc serial and disk hardware (stage 6 owns the Disk II); the floating bus
 * value comes from a callback (stage 5 supplies the video scanner's), 0 by
 * default.
 */
#ifndef RELIFT_A2_MACHINE_H
#define RELIFT_A2_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief CPU clock in Hz (the average over a line with its stretched cycle). */
#define A2_CLOCK_HZ 1020484u
#define A2_LINE_CYCLES 65u
#define A2_LINES 262u
#define A2_FRAME_CYCLES 17030u
#define A2_FIRST_VBL_LINE 192u
/** @brief Paddle timer cycles at full scale (255). */
#define A2_PADDLE_FULL 2820u
/** @brief Window page size and count. */
#define A2_PAGE_SHIFT 8u
#define A2_PAGES 256u
/** @brief Capacity of the speaker and cassette toggle logs. */
#define A2_TOGGLES 8192u
/** @brief Slots 0 (language card) to 7. */
#define A2_SLOTS 8u

/** @brief The computer. */
typedef enum a2_model { A2_II, A2_IIPLUS, A2_IIE, A2_IIE_ENH, A2_IIC } a2_model;

/** @brief The card in the IIe's auxiliary slot: 64K extended carries the AN3 line to FRCTXT' (Sather, Understanding the Apple IIe, pp. 8-21 and 8-23); the 1K 80-column card holds only the $400-$7FF text page. */
typedef enum a2_auxcard {
    A2_AUXCARD_DEFAULT,
    A2_AUXCARD_NONE,
    A2_AUXCARD_80COL_1K,
    A2_AUXCARD_EXTENDED_64K
} a2_auxcard;

/** @brief What a CPU address shows, for dispatch of lifted code (a2_code_source). */
typedef enum a2_source {
    A2_SRC_NONE, A2_SRC_IO, A2_SRC_MAIN, A2_SRC_AUX, A2_SRC_MAIN_D2, A2_SRC_AUX_D2, A2_SRC_ROM, A2_SRC_SLOT,
    A2_SRC_EXP
} a2_source;

/** @brief A card in a slot; every callback is optional. reg is 0-15 of the card's $C080+16n window. */
typedef struct a2_card {
    void *user;
    /** @brief The 256-byte $Cn00 page, and the 2 KiB $C800 expansion ROM the card selects. */
    const uint8_t *rom;
    const uint8_t *xrom;
    uint8_t (*io_read)(void *user, unsigned reg, uint64_t now);
    void (*io_write)(void *user, unsigned reg, uint8_t v, uint64_t now);
    void (*catch_up)(void *user, uint64_t now);
    uint64_t (*next_event)(void *user, uint64_t now);
    bool (*irq)(void *user);
    void (*reset)(void *user);
} a2_card;

/** @brief What to build. */
typedef struct a2_config {
    a2_model model;
    /** @brief The IIe's auxiliary 64 KiB (the IIc always has it); false for the II and II+. Resolved by a2_init from auxcard. */
    bool aux;
    /** @brief The auxiliary slot card; A2_AUXCARD_DEFAULT is the 64K card when aux is set and none otherwise. The IIc is always extended and the II and II+ have none. */
    a2_auxcard auxcard;
    /** @brief The II and II+'s 16 KiB language card in slot 0 (the IIe and IIc always have it). */
    bool lang_card;
    const uint8_t *rom;
    size_t rom_len;
    uint32_t audio_rate;
} a2_config;

/** @brief The soft switches and everything else a save state holds. */
typedef struct a2_state {
    uint8_t ram[0x10000];
    uint8_t aux[0x10000];
    uint8_t d2[2][0x1000];
    bool store80, ramrd, ramwrt, intcxrom, altzp, slotc3rom, col80, altcharset;
    bool text, mixed, page2, hires, dhires, ioudis, an[4];
    bool reset_held;
    bool lc_read, lc_write, lc_prewrite, lc_bank1;
    bool intc8rom, rombank;
    uint8_t exp_slot;
    uint8_t latch;
    bool any_key;
    uint8_t buttons;
    uint8_t paddle[4];
    uint64_t paddle_start;
    bool paddle_armed;
    bool cass_in;
    uint64_t now;
    uint64_t spk[A2_TOGGLES];
    uint32_t spk_head, spk_count;
    bool spk_base;
    uint64_t aud_samples;
    uint64_t cass[A2_TOGGLES];
    uint32_t cass_head, cass_count;
    bool cass_level;
} a2_state;

/** @brief One window page: what it shows and where its writes go. */
typedef struct a2_page {
    uint8_t src;
    uint32_t off;
    const uint8_t *rd;
    uint8_t *wr;
    bool direct;
} a2_page;

/** @brief The machine. */
typedef struct a2_machine {
    a2_config cfg;
    a2_state s;
    a2_card card[A2_SLOTS];
    uint8_t *win;
    a2_page page[A2_PAGES];
    uint8_t (*float_bus)(void *user, uint64_t now);
    void *float_user;
    uint32_t map_gen;
} a2_machine;

/** @brief Powers on with cfg; win is the 64 KiB CPU window. Returns 0, or -1 when the ROM size does not fit the model. */
int a2_init(a2_machine *m, const a2_config *cfg, uint8_t *win);
/** @brief The RESET line: the MMU, video and language card switches to their reset state, the cards reset. */
void a2_reset(a2_machine *m);
/** @brief Holds or releases RESET' (CONTROL-RESET). Falling resets every switch except TEXT and MIXED and pulls AN3 low while held (Sather, Understanding the Apple IIe, p. 8-21, Table 8.6 and its notes; p. 8-23). */
void a2_reset_hold(a2_machine *m, bool held);
/** @brief Plugs card (copied) into slot 1-7 (the II, II+ and IIe); NULL empties it. Returns 0 or -1. */
int a2_set_card(a2_machine *m, unsigned slot, const a2_card *card);
/** @brief Sets the floating bus source (stage 5's video scanner); NULL restores 0. */
void a2_set_float_bus(a2_machine *m, uint8_t (*fn)(void *user, uint64_t now), void *user);
/** @brief A CPU read at cycle now, side effects included. */
uint8_t a2_read(a2_machine *m, uint16_t addr, uint64_t now);
/** @brief A CPU write at cycle now. */
void a2_write(a2_machine *m, uint16_t addr, uint8_t v, uint64_t now);
/** @brief The byte the CPU would read at addr with no side effect ($C000-$C0FF and unmapped read 0). */
uint8_t a2_peek(const a2_machine *m, uint16_t addr);
/** @brief What the CPU sees at addr now (an a2_source) and, in *off, the offset there. */
a2_source a2_code_source(const a2_machine *m, uint16_t addr, uint32_t *off);
/** @brief The IRQ line: any card asserting. */
bool a2_irq(const a2_machine *m);
/** @brief Brings the cards up to now. */
void a2_catch_up(a2_machine *m, uint64_t now);
/** @brief The first clock after now at which a card's interrupt may change, or UINT64_MAX. */
uint64_t a2_next_event(const a2_machine *m, uint64_t now);
/** @brief Whether the beam is in the vertical blank at cycle now. */
bool a2_in_vbl(uint64_t now);
/** @brief Writes every direct RAM page of the window back to its store, for a reader of the stores. */
void a2_flush(a2_machine *m);
/** @brief Copies data into main or auxiliary RAM at addr (flushing and refreshing the window around it). */
void a2_load_ram(a2_machine *m, bool aux, uint16_t addr, const uint8_t *data, size_t len);
/** @brief Types key (ASCII); the II and II+ fold lower case to upper. Holds the any-key-down line until a2_key_release. */
void a2_key_press(a2_machine *m, uint8_t key);
/** @brief Releases the key: the any-key-down line goes low (the latch keeps its code until read). */
void a2_key_release(a2_machine *m);
/** @brief Sets button n (0-2; open apple, closed apple and the third on the IIe) held or not. */
void a2_set_button(a2_machine *m, unsigned n, bool held);
/** @brief Sets paddle n (0-3) to value 0-255. */
void a2_set_paddle(a2_machine *m, unsigned n, uint8_t value);
/** @brief The cassette input level ($C060 bit 7). */
void a2_set_cassette_in(a2_machine *m, bool level);
/** @brief Takes the speaker as mono PCM at the configured rate up to cycle now (box filter); returns samples written. */
size_t a2_audio_take(a2_machine *m, uint64_t now, int16_t *out, size_t max);
/** @brief Takes the cassette output toggle cycles logged so far; returns how many. */
size_t a2_cassette_take(a2_machine *m, uint64_t *out, size_t max);
/** @brief Copies the state out (the window flushed first). */
void a2_save(a2_machine *m, a2_state *out);
/** @brief Restores a saved state and rebuilds the window. */
void a2_restore(a2_machine *m, const a2_state *in);

#endif
