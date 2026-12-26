/**
 * @file c64main.h
 * @brief The program of a lifted Commodore 64 image: the user's ROMs and the
 * units the build lifted (the interrupt entries and RAM code as ordinary
 * units, the BASIC, KERNAL and cartridge code as banked units keyed by
 * source), and the window or headless run of the machine under the device
 * scheduler.
 */
#ifndef RELIFT_C64_MAIN_H
#define RELIFT_C64_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "cpu.h"

/** @brief A unit of banked lifted code: its source (rl_c64_source), the address its offsets count from and the unit. */
typedef struct rl_c64_guest_banked {
    uint8_t src;
    uint16_t base;
    const rl_unit *unit;
} rl_c64_guest_banked;

/** @brief What the build gives the program. */
typedef struct rl_c64_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief Nonzero for the NTSC machine, zero for PAL. */
    int ntsc;
    /** @brief The user's KERNAL (8192 bytes), BASIC (8192 bytes) and character generator (4096 bytes); NULL when none. */
    const uint8_t *kernal, *basic, *chargen;
    /** @brief The program the image starts as a PRG file (load address, then the bytes), or NULL. */
    const uint8_t *prg;
    size_t prg_len;
    /** @brief A cartridge: its hardware type, the EXROM and GAME levels and its ROM packets. */
    int has_cart;
    uint16_t cart_type;
    int exrom, game;
    const rl_c64_crt_chip *chips;
    size_t chip_count;
    /** @brief The ordinary units registered for dispatch. */
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The banked code units. */
    const rl_c64_guest_banked *banked;
    uint32_t banked_count;
} rl_c64_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count and the
 * picture's hash), --dump FILE (with --frames: write the last picture as two little-endian 32 bit numbers, width and
 * height, then one colour index byte per pixel) and --no-audio. A program is started once the KERNAL has reached the
 * BASIC prompt: it is copied to RAM as LOAD would leave it and RUN, or SYS for a program that is not BASIC, is typed
 * into the keyboard buffer. A transfer to an address with no lifted code writes the stop report and ends the run;
 * nothing is interpreted. Returns the exit code.
 */
int rl_c64_main(const rl_c64_program *p, int argc, char **argv);

#endif
