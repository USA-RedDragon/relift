/**
 * @file svmain.h
 * @brief The program of a lifted Watara Supervision cartridge: the units the
 * build lifted (one per window bank and one for the fixed region, given to
 * the bank-aware dispatch of cpu.h, and the interrupt entries) and the window
 * or headless run of the machine under the device scheduler.
 */
#ifndef RELIFT_SV_MAIN_H
#define RELIFT_SV_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>
#include <relift/ramcode.h>

#include "machine.h"

/** @brief A unit of lifted code of one source: a window bank, SV_SRC_FIXED or SV_SRC_RAM. */
typedef struct rl_sv_banked {
    uint32_t src;
    const rl_unit *unit;
} rl_sv_banked;

/** @brief What the build gives the program. */
typedef struct rl_sv_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The cartridge image. */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief The units registered for dispatch: the interrupt entries. */
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief Work RAM versions, or NULL when none were lifted. */
    const rl_rc_table *ram;
    /** @brief The banked code units, dispatched by the source the CPU address shows. */
    const rl_sv_banked *banked;
    uint32_t banked_count;
} rl_sv_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N LCD frames and print the frame count and the
 * picture's hash) and --no-audio. A transfer to an address with no lifted code writes the stop report and ends the
 * run; nothing is interpreted. Returns the exit code.
 */
int rl_sv_main(const rl_sv_program *p, int argc, char **argv);

#endif
