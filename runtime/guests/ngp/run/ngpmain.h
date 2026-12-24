/**
 * @file ngpmain.h
 * @brief The program of a lifted Neo Geo Pocket cartridge: the units the
 * build lifted, the code it lifted from work RAM, and the window or
 * headless run of the machine with the BIOS in C.
 */
#ifndef RELIFT_NGP_MAIN_H
#define RELIFT_NGP_MAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>
#include "include/relift/ngp/run.h"

/** @brief The most bytes of one instruction. */
#define RL_NGP_INSN_MAX 12u

/** @brief An instruction lifted from work RAM: its address, its length and the bytes it was lifted from. */
typedef struct rl_ngp_ram_insn {
    uint32_t addr;
    uint8_t len;
    uint8_t bytes[RL_NGP_INSN_MAX];
} rl_ngp_ram_insn;

/** @brief One form of the code in work RAM: its instructions, sorted by address, and the unit lifted from them. */
typedef struct rl_ngp_ram_group {
    const rl_ngp_ram_insn *insns;
    uint32_t count;
    const rl_unit *unit;
} rl_ngp_ram_group;

/** @brief What the build gives the program. */
typedef struct rl_ngp_program {
    /** @brief The title, for the window and reports. */
    const char *title;
    /** @brief The cartridge image. */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief Run as a Pocket Color. */
    bool color;
    /** @brief The units that hold the cartridge code and the interrupt entries, registered for dispatch. */
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The groups of code lifted from work RAM. */
    const rl_ngp_ram_group *rams;
    uint32_t ram_count;
} rl_ngp_program;

/** @brief Counts of a run. */
typedef struct rl_ngp_stats {
    uint64_t frames;
    uint64_t ram_dispatches;
    uint64_t ram_redirects;
    uint64_t return_redirects;
} rl_ngp_stats;

/**
 * @brief Runs the program: options --headless, --frames N (stop after N frames and print the frame count and the
 * picture's hash), --no-audio and --stats. Returns the exit code.
 */
int rl_ngp_main(const rl_ngp_program *p, int argc, char **argv);

/** @brief Installs p's RAM groups for dispatch and the RAM sync point (rl_ngp_main does it). */
void rl_ngp_ram_install(const rl_ngp_program *p);
/** @brief The function of the RAM group whose instruction at pc matches the bytes in mem, or NULL. */
rl_fn rl_ngp_ram_find(const uint8_t *mem, uint32_t pc);
/** @brief The counts so far. */
const rl_ngp_stats *rl_ngp_stats_get(void);

#endif
