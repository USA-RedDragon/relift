/**
 * @file channelfmain.h
 * @brief The program of a lifted Channel F console's code: the units the
 * build lifted from the user's BIOS and the cartridge, and the window or
 * headless run of the machine under the device scheduler.
 */
#ifndef RELIFT_CHANNELF_MAIN_H
#define RELIFT_CHANNELF_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "channelf.h"

/** @brief What the build gives the program. */
typedef struct rl_channelf_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The PSU ROMs the user supplied, CHANNELF_BIOS_SIZE bytes. */
    const uint8_t *bios;
    size_t bios_len;
    /** @brief The cartridge image. */
    const uint8_t *rom;
    size_t rom_len;
    channelf_board board;
    channelf_region region;
    /** @brief The units that hold the code and the interrupt entry, registered for dispatch. */
    const rl_unit *const *units;
    uint32_t unit_count;
} rl_channelf_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count and the
 * picture's hash) and --no-audio. A transfer to an address with no lifted code writes the stop report and ends the
 * run; nothing is interpreted. Returns the exit code.
 */
int rl_channelf_main(const rl_channelf_program *p, int argc, char **argv);

#endif
