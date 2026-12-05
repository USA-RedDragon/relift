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

/**
 * @brief Code the program writes at run time that the build lifted ahead
 * (docs/abi.md section 6.1): the bytes the boot trace found at guest
 * address addr (the exception vectors, by physical address).
 */
typedef struct rl_gc_code_region {
    /** @brief Guest address. */
    uint32_t addr;
    /** @brief Size in bytes. */
    uint32_t len;
    /** @brief The bytes the code was lifted from. */
    const uint8_t *bytes;
} rl_gc_code_region;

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
    /** @brief The code the DOL's start-up writes, found by the build's boot trace (lifted at its destination). */
    const rl_gc_code_region *traced;
    /** @brief How many regions. */
    uint32_t traced_count;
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
 * @brief Records the lifted functions of units with the hash of the bytes
 * each was lifted from (call after the boot, before the guest runs), so
 * icbi can unbind them and a later entry binds them again only over the
 * same bytes. A function inside one of the traced regions was lifted from
 * the region's bytes, which the program writes later: it is unbound until
 * then, and every entry to it checks the bytes in MEM1 again (it is never
 * left bound), so it runs only over exactly those bytes and otherwise stops
 * as missed code. Returns 0 or -1.
 */
int rl_gc_code_init(const rl_unit *const *units, uint32_t count, const rl_gc_code_region *traced, uint32_t traced_count);

/**
 * @brief Gives c the CPU state the IPL leaves when it jumps to a DOL on a
 * GameCube: MSR with RI, DR, IR and FP set (0x2032), HID0 0x0011c464, HID2
 * 0xE0000000, and the BATs mapping 0x80000000 (IBAT0, DBAT0) and
 * 0xC0000000 uncached (DBAT1). Values as Dolphin's boot gives them (facts,
 * from its BS2 emulation), the state its interpreter compares against.
 */
void rl_gc_boot_cpu(rl_ctx *c);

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