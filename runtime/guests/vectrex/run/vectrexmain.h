/**
 * @file vectrexmain.h
 * @brief The program of a lifted Vectrex cartridge: the units the build
 * lifted from the cartridge (and from the user's system ROM when there is
 * one), and the window or headless run of the machine under the device
 * scheduler.
 */
#ifndef RELIFT_VECTREX_MAIN_H
#define RELIFT_VECTREX_MAIN_H

#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

#include "vectrex.h"

/** @brief A unit of lifted code of one bank of a 64 KiB cartridge (VIA PB6), dispatched by PB6 at run time. */
typedef struct rl_vectrex_banked {
    uint32_t bank;
    const rl_unit *unit;
} rl_vectrex_banked;

/** @brief The address the executive enters a bank's code at: the `code_start` of its header. */
typedef struct rl_vectrex_entry {
    uint32_t bank;
    uint16_t addr;
} rl_vectrex_entry;

/** @brief The bytes of one instruction discovery found in RAM, which the program checks the RAM still holds. */
typedef struct rl_vectrex_ram_code {
    uint16_t addr;
    uint8_t len;
    uint8_t bytes[5];
} rl_vectrex_ram_code;

/** @brief What the build gives the program. */
typedef struct rl_vectrex_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The user's system ROM, VECTREX_SYS_SIZE bytes, or NULL when there is none. */
    const uint8_t *sys;
    /** @brief The cartridge image. */
    const uint8_t *cart;
    size_t cart_len;
    /** @brief The units registered for dispatch: the interrupt entries, RAM code, the system ROM and an unbanked cartridge. */
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The units of a banked cartridge, dispatched by PB6. */
    const rl_vectrex_banked *banked;
    uint32_t banked_count;
    /** @brief Where each bank's code starts. */
    const rl_vectrex_entry *entries;
    uint32_t entry_count;
    /** @brief The RAM code discovery found. */
    const rl_vectrex_ram_code *ram_code;
    uint32_t ram_code_count;
    /** @brief The system ROM addresses the build found the cartridge transferring to. */
    const uint16_t *external;
    uint32_t external_count;
} rl_vectrex_program;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count, the
 * picture's hash and the count of lit pixels), --segments FILE and --ppm FILE (write the beam segments of every
 * frame, and the last frame's picture, when the frames end), and --no-audio. A transfer to an address with no lifted
 * code writes the stop report and ends the run; with no system ROM, so does any transfer into 0xE000-0xFFFF, naming
 * the target. Nothing is interpreted. Returns the exit code.
 */
int rl_vectrex_main(const rl_vectrex_program *p, int argc, char **argv);

#endif
