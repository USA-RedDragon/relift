/**
 * @file nesmain.h
 * @brief The program of a lifted NES or Famicom cartridge: the units the
 * build lifted (the code of the PRG window and the interrupt entries) and
 * the window or headless run of the machine under the device scheduler.
 */
#ifndef RELIFT_NES_MAIN_H
#define RELIFT_NES_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "cart.h"
#include "machine.h"

/** @brief What the build gives the program. */
typedef struct rl_nes_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The cartridge as its header describes it. */
    rl_nes_cart_desc cart;
    rl_nes_region region;
    /** @brief The units registered for dispatch: the lifted code and the interrupt entries. */
    const rl_unit *const *units;
    uint32_t unit_count;
} rl_nes_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count and the
 * picture's hash) and --no-audio. A transfer to an address with no lifted code writes the stop report and ends the
 * run; nothing is interpreted. Returns the exit code.
 */
int rl_nes_main(const rl_nes_program *p, int argc, char **argv);

#endif
