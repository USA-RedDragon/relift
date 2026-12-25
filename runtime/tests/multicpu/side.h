/**
 * @file side.h
 * @brief What each CPU family's half of the mixed-CPU test gives the test
 * body. Each half is its own translation unit with its own relift/<cpu>/abi.h,
 * as the lifted code of a guest with several CPU families is; the body sees
 * contexts only as opaque pointers.
 */
#ifndef RELIFT_MULTICPU_SIDE_H
#define RELIFT_MULTICPU_SIDE_H

#include "core.h"
#include <relift/sched.h>

#include <stdint.h>

/** @brief One CPU family's half: its descriptor, its unit and the hooks of its lifted code. */
typedef struct mc_side {
    /** @brief The CPU layer's descriptor. */
    const rl_cpu_desc *(*cpu)(void);
    /** @brief The unit of the family's lifted functions. */
    const rl_unit *(*unit)(void);
    /** @brief Guest memory of the family. */
    uint8_t *(*mem)(void);
    /** @brief Binds a scheduler CPU to the thread through the layer's attach. */
    int (*attach)(rl_sched_cpu *k, struct rl_thread *t);
    /** @brief Runs the lifted code at pc on the context. */
    int (*run)(rl_ctx *c, uint64_t pc);
    /** @brief Calls the layer's rl_undefined the way lifted code does, at pc. */
    int (*undefined)(rl_ctx *c, uint64_t pc);
    /** @brief The address of the lifted function that counts in tag. */
    uint64_t work;
    /** @brief The address of the lifted function that jumps to a guest address with no code. */
    uint64_t lost;
    /** @brief The address of the lifted function that writes the device log once per run and syncs. */
    uint64_t step;
    /** @brief A value the family's run leaves in its context, read back by tag. */
    uint32_t (*tag)(const rl_ctx *c);
    /** @brief The stack or similar register the body sets before a run. */
    void (*prime)(rl_ctx *c);
} mc_side;

/** @brief The Z80 half. */
extern const mc_side mc_z80;
/** @brief The 68000 half. */
extern const mc_side mc_m68k;
/** @brief The TLCS-900/H half. */
extern const mc_side mc_tlcs900h;

/** @brief The device address every step writes: the CPU's number in the low byte. */
#define MC_LOG_ADDR 0x50u
/** @brief The cycles one step charges. */
#define MC_STEP_COST 4

#endif
