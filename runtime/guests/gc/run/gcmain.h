/**
 * @file gcmain.h
 * @brief The GameCube program: the machine (guests/gc) under the PowerPC
 * layer (cpus/ppc). A built game's main hands its lifted units and its DOL
 * to rl_gc_main.
 */
#ifndef RELIFT_GC_MAIN_H
#define RELIFT_GC_MAIN_H

#include "core.h"
#include "gc.h"

#include <relift/gc/run.h>

/** @brief What a built program gives rl_gc_main. */
typedef struct rl_gc_program {
    /** @brief The lifted units. */
    const rl_unit *const *units;
    /** @brief How many. */
    uint32_t unit_count;
    /** @brief The DOL the units were lifted from. */
    const uint8_t *dol;
    /** @brief Its size. */
    size_t dol_len;
} rl_gc_program;

/**
 * @brief The machine the CPU's device accesses reach (one per process), set
 * by rl_gc_run_attach. Tests attach their own.
 */
rl_gc *rl_gc_run_machine(void);

/**
 * @brief Attaches machine m to the run layer and installs the PowerPC
 * layer's hooks for it: the time base at the bus clock / 4, traps (an `sc`
 * or a trap instruction stops the guest with a report).
 */
void rl_gc_run_attach(rl_gc *m);

/**
 * @brief Records the lifted functions of units with the hash of the MEM1
 * bytes each was lifted from (call after the boot, before the guest runs),
 * so icbi can unbind them and a later entry binds them again only over the
 * same bytes. Returns 0 or -1.
 */
int rl_gc_code_init(const rl_unit *const *units, uint32_t count);

/** @brief Empties the dispatch slots of the lifted functions whose extent touches guest [lo, lo+n). */
void rl_gc_code_invalidate(uint32_t lo, uint32_t n);

/**
 * @brief Runs the program: reserves the 4 GiB guest space with MEM1 at its
 * cached window, boots the DOL there, registers the units and runs the
 * guest from the DOL's entry until it halts. The debug UART's bytes go to
 * standard output, or to the file of `--uart <path>`. Returns the exit
 * status: 0 after a halt, 1 when the guest stopped otherwise.
 */
RL_RUNTIME_API int rl_gc_main(const rl_gc_program *p, int argc, char **argv);

#endif