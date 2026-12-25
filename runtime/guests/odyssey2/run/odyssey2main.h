/**
 * @file odyssey2main.h
 * @brief The program of a lifted Odyssey 2 / Videopac console's code: the
 * units the build lifted from the user's BIOS and the cartridge, and the
 * window or headless run of the machine under the device scheduler.
 */
#ifndef RELIFT_ODYSSEY2_MAIN_H
#define RELIFT_ODYSSEY2_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "odyssey2.h"

/** @brief What the build gives the program. */
typedef struct rl_odyssey2_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The 8048 internal ROM the user supplied, O2_BIOS_SIZE bytes. */
    const uint8_t *bios;
    size_t bios_len;
    /** @brief The video chip's character ROM the user supplied, O2_VDC_CHARSET_SIZE bytes. */
    const uint8_t *charset;
    /** @brief The cartridge image. */
    const uint8_t *rom;
    size_t rom_len;
    o2_board board;
    o2_region region;
    /** @brief The units that hold the code and the interrupt entries, registered for dispatch. */
    const rl_unit *const *units;
    uint32_t unit_count;
} rl_odyssey2_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count and the
 * picture's hash) and --no-audio. A transfer to an address with no lifted code writes the stop report and ends the
 * run; nothing is interpreted. Returns the exit code.
 */
int rl_odyssey2_main(const rl_odyssey2_program *p, int argc, char **argv);

#endif
