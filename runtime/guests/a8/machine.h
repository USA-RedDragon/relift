/**
 * @file machine.h
 * @brief The Atari 400/800, 1200XL, 600XL, 800XL, 65XE, 130XE and XEGS
 * without the CPU: the memory map, PORTB banking, the cartridge slot, the
 * chips (ANTIC, GTIA, one or two POKEYs, the PIA) and the SIO bus, behind
 * the bus functions the CPU runtime calls (Altirra Hardware Reference
 * Manual, chapter 2; facts only).
 *
 * Time is ANTIC's machine cycle (antic.h). The CPU makes bus access n of
 * its run at the cycle rl_a8_cpu_after returns for it, so every ANTIC halt
 * is skipped; rl_a8_read and rl_a8_write take that cycle. A write to WSYNC
 * returns how long the next read waits, as rl_antic_write does.
 *
 * Memory map (CPU view):
 *   $0000-$7FFF  RAM; on XL/XE with PORTB bit 7 low and the OS on, the
 *                self-test ROM (OS offset $1000-$17FF) at $5000-$57FF; on
 *                the 130XE with PORTB bit 4 low, extended bank (bits 2-3)
 *                at $4000-$7FFF (ANTIC uses bit 5 instead of bit 4).
 *   $8000-$9FFF  cartridge RD4 window, else RAM.
 *   $A000-$BFFF  cartridge RD5 window, else BASIC (XL/XE but the 1200XL,
 *                PORTB bit 1 low), else the XEGS game ROM (bit 6 low),
 *                else RAM.
 *   $C000-$CFFF  XL/XE: OS (PORTB bit 0 high) else RAM; 400/800: no device.
 *   $D000-$D0FF  GTIA (32 registers repeated).
 *   $D200-$D2FF  POKEY (16 registers repeated; with a stereo POKEY,
 *                address bit 4 selects the second).
 *   $D300-$D3FF  PIA (4 registers repeated).
 *   $D400-$D4FF  ANTIC (16 registers repeated).
 *   $D500-$D5FF  cartridge control (CCTL).
 *   $D100, $D600-$D7FF no device (no PBI).
 *   $D800-$FFFF  OS ROM; XL/XE with PORTB bit 0 low: RAM.
 * RAM above the installed size, and no-device ranges, read $FF on the
 * XL/XE (data bus pull-ups) and the last value on the bus on the 400/800.
 * Writes to ROM ranges are dropped (no write-through).
 *
 * ROM images are the caller's buffers: OS (10 KB for the 400/800 at
 * $D800, 16 KB for the XL/XE at $C000), BASIC (8 KB), XEGS game (8 KB).
 * A NULL OS selects OS high level emulation: the OS range reads $FF and
 * the os_hle hook is kept for the CPU runtime to call.
 *
 * CPU window (rl_a8_window): lifted code loads and stores memory straight
 * in a 64 KiB buffer, so the machine can keep one that always shows the
 * CPU's view, in 2 KiB pages. A page that shows RAM holds that RAM (the
 * window is its only copy while shown); a mapping change writes such a
 * page back to its store and copies the new source in (copy on switch).
 * ROM pages hold the ROM bytes, pages nothing drives $FF, the I/O page
 * $D000-$D7FF $FF. Writes to ROM must reach rl_a8_write, which drops them.
 */
#ifndef RELIFT_A8_MACHINE_H
#define RELIFT_A8_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "antic.h"
#include "audio.h"
#include "cart.h"
#include "gtia.h"
#include "pia.h"
#include "pokey.h"
#include "sio.h"

/** @brief The computer. */
typedef enum rl_a8_model {
    RL_A8_400, RL_A8_800, RL_A8_1200XL, RL_A8_600XL, RL_A8_800XL, RL_A8_65XE, RL_A8_130XE, RL_A8_XEGS
} rl_a8_model;

struct rl_a8_machine;

/** @brief An OS call trap for OS high level emulation: true when it handled the call at pc. */
typedef bool (*rl_a8_os_hle)(void *user, struct rl_a8_machine *m, uint16_t pc);

/** @brief What a CPU address shows, for bank-aware dispatch (rl_a8_code_source). */
typedef enum rl_a8_source {
    RL_A8_SRC_NONE, RL_A8_SRC_IO, RL_A8_SRC_RAM, RL_A8_SRC_XRAM, RL_A8_SRC_OS, RL_A8_SRC_BASIC, RL_A8_SRC_GAME,
    RL_A8_SRC_CART, RL_A8_SRC_FF
} rl_a8_source;

/** @brief A page of the CPU window: its source, the offset of its first byte there and the cartridge mirror mask. */
typedef struct rl_a8_page {
    uint8_t src;
    uint16_t mask;
    uint32_t off;
} rl_a8_page;

/** @brief Pages of the CPU window (2 KiB each). */
#define RL_A8_PAGES 32u
/** @brief log2 of the window page size. */
#define RL_A8_PAGE_SHIFT 11u

/** @brief What to build. */
typedef struct rl_a8_config {
    rl_a8_model model;
    rl_atari_region region;
    /** @brief Installed RAM in KB: 8-48 on the 400/800 (8 KB steps), 16 or 64 on the 600XL; others fixed. 0 picks the model's stock size. */
    uint32_t ram_kib;
    /** @brief A second POKEY at $D210 (stereo upgrade). */
    bool stereo;
    /** @brief The CTIA instead of the GTIA (early 400/800). */
    bool ctia;
    const uint8_t *os;
    size_t os_size;
    const uint8_t *basic;
    const uint8_t *game;
    rl_a8_os_hle os_hle;
    void *os_hle_user;
} rl_a8_config;

/** @brief The machine. */
typedef struct rl_a8_machine {
    rl_a8_config cfg;
    uint32_t ram_size;
    /** @brief Main RAM and the 130XE's four extended 16 KB banks. */
    uint8_t ram[0x10000];
    uint8_t xram[0x10000];
    rl_antic antic;
    rl_gtia gtia;
    rl_pokey pokey[2];
    rl_a8_pia pia;
    rl_a8_cart cart;
    rl_a8_sio sio;
    /** @brief The last value on the data bus (the 400/800's floating bus). */
    uint8_t bus;
    /** @brief PORTB decode: OS, BASIC, self-test and game ROM on, extended bank for CPU and ANTIC (-1 = main). */
    bool os_on, basic_on, selftest_on, game_on;
    int cpu_bank, antic_bank;
    /** @brief Interrupt lines: POKEY's and the PIA's IRQ (wired-or), the NMI edge ANTIC raised and when. */
    bool pokey_irq, pia_irq;
    bool nmi;
    uint64_t nmi_cycle;
    /** @brief Inputs: keys held (POKEY scan codes), modifiers, joystick lines per port (active low, bits 0-3), pot counts. */
    bool keys[64];
    bool shift, control, brk;
    uint8_t stick[4];
    uint8_t pot[8];
    bool trigger[4];
    /** @brief Paddle buttons held (bit per paddle; they pull joystick direction lines low). */
    uint8_t paddle_buttons;
    /** @brief The cycle the wired-or IRQ line last became asserted. */
    uint64_t irq_cycle;
    /** @brief The CPU window (rl_a8_window) or NULL, what each page shows, and the store each RAM page writes back to. */
    uint8_t *win;
    rl_a8_page page[RL_A8_PAGES];
    uint8_t *shown[RL_A8_PAGES];
    /** @brief Bumped whenever a window page changes source. */
    uint32_t map_gen;
} rl_a8_machine;

/** @brief Whether model is an XL/XE (PORTB banking, the reset line, cartridge sense on TRIG3). */
bool rl_a8_model_is_xl(rl_a8_model model);
/** @brief Powers on with cfg: false when a ROM size does not fit the model. */
bool rl_a8_power_on(rl_a8_machine *m, const rl_a8_config *cfg);
/** @brief Inserts a cartridge (see cart.h) and updates the cartridge sense; false when it is no supported type. */
bool rl_a8_insert_cart(rl_a8_machine *m, uint32_t type, const uint8_t *rom, size_t size, uint64_t cycle);
/** @brief Removes the cartridge. */
void rl_a8_eject_cart(rl_a8_machine *m, uint64_t cycle);
/** @brief The RESET key at cycle: an NMI on the 400/800; on the XL/XE resets the PIA and returns true (the CPU must reset too). */
bool rl_a8_reset_key(rl_a8_machine *m, uint64_t cycle);
/** @brief A CPU read of addr at cycle (side effects included). */
uint8_t rl_a8_read(rl_a8_machine *m, uint16_t addr, uint64_t cycle);
/** @brief A CPU write of v to addr at cycle; returns how long the CPU's next read waits (WSYNC), else 0. */
uint32_t rl_a8_write(rl_a8_machine *m, uint16_t addr, uint8_t v, uint64_t cycle);
/** @brief The byte the CPU would read at addr, with no side effect and no hardware register read (they give $FF). */
uint8_t rl_a8_peek(const rl_a8_machine *m, uint16_t addr);
/** @brief The byte ANTIC's DMA reads at addr (its bank view, no side effect). */
uint8_t rl_a8_antic_peek(const rl_a8_machine *m, uint16_t addr);
/** @brief The cycle by which a CPU starting at cycle has run n of its cycles, skipping ANTIC's halts. */
uint64_t rl_a8_cpu_after(rl_a8_machine *m, uint64_t cycle, uint32_t n);
/** @brief Runs every chip and the SIO bus up to cycle. */
void rl_a8_run_to(rl_a8_machine *m, uint64_t cycle);
/** @brief The IRQ line at cycle (POKEY or PIA asserting), after catching up to it. */
bool rl_a8_irq(rl_a8_machine *m, uint64_t cycle);
/** @brief Whether an NMI edge fell at or before cycle and was not yet taken; taking clears it. */
bool rl_a8_take_nmi(rl_a8_machine *m, uint64_t cycle);
/**
 * @brief A cycle after cycle up to which nothing outside the CPU changes the
 * interrupt lines with the present registers (ANTIC's next NMI, POKEY's
 * next IRQ, the next SIO byte): the bound for a run of lifted code.
 */
uint64_t rl_a8_next_event(rl_a8_machine *m, uint64_t cycle);
/** @brief Drives the held inputs (sticks, paddle buttons, triggers, cartridge sense) onto the PIA and GTIA pins at cycle. */
void rl_a8_update_inputs(rl_a8_machine *m, uint64_t cycle);
/**
 * @brief Makes win (64 KiB, the caller's, outliving the machine) the CPU
 * window and fills it from the present mapping; NULL turns it off after
 * writing every RAM page back. Call after rl_a8_power_on, which turns it
 * off.
 */
void rl_a8_window(rl_a8_machine *m, uint8_t *win);
/** @brief Brings the window up to date with the mapping (the machine calls it after every change it makes). */
void rl_a8_remap(rl_a8_machine *m);
/** @brief Writes every RAM page of the window back to its store (ram, xram), for a reader of the stores. */
void rl_a8_window_flush(rl_a8_machine *m);
/**
 * @brief What the CPU sees at addr now (an rl_a8_source) and, in *off, the
 * offset there: the address for RAM, bank * 16 KiB + (addr - $4000) for
 * the 130XE banks, the image offset for ROMs and the cartridge.
 */
rl_a8_source rl_a8_code_source(const rl_a8_machine *m, uint16_t addr, uint32_t *off);
/** @brief Stereo frames of sound completed by cycle into out (up to max); see audio.h. */
size_t rl_a8_audio(rl_a8_machine *m, rl_atari_audio *a, uint64_t cycle, int16_t *out, size_t max);

#endif
