/**
 * @file pcemain.h
 * @brief The program of a lifted PC Engine or SuperGrafx HuCard: the units
 * the build lifted (one per ROM bank and logical page and one per work RAM
 * page and contents, given to the bank-aware dispatch of cpu.h, and the
 * interrupt entries) and the window or headless run of the machine under
 * the device scheduler.
 */
#ifndef RELIFT_PCE_MAIN_H
#define RELIFT_PCE_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "cpu.h"

/** @brief A run of consecutive RAM instructions a RAM unit was lifted from: its logical address and bytes. */
typedef struct rl_pce_run {
    uint16_t at;
    uint16_t len;
    const uint8_t *bytes;
} rl_pce_run;

/** @brief A unit of lifted code of one source: a ROM bank of the normalized image, or PCE_SRC_RAM with its runs. */
typedef struct rl_pce_banked {
    uint32_t src;
    const rl_unit *unit;
    const rl_pce_run *runs;
    uint32_t run_count;
} rl_pce_banked;

/** @brief What the build gives the program. */
typedef struct rl_pce_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The normalized HuCard image (whole 8 KiB banks). */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief The units registered for dispatch: the interrupt entries. */
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The banked code units, dispatched by the source the page of the CPU address shows. */
    const rl_pce_banked *banked;
    uint32_t banked_count;
    /** @brief The console and the card's mapper. */
    pce_system system;
    pce_mapper mapper;
} rl_pce_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N video frames and print the frame count and
 * the picture's hash) and --no-audio. A transfer to an address with no lifted code writes the stop report and ends the
 * run; nothing is interpreted. Returns the exit code.
 */
int rl_pce_main(const rl_pce_program *p, int argc, char **argv);

#endif
