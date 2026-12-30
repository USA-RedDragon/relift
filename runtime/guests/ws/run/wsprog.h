/**
 * @file wsprog.h
 * @brief The lifted code of a WonderSwan cartridge as the build gives it to
 * the runtime (guests/ws/guest program::code_c): the interrupt entry unit,
 * one unit per 64 KiB image bank its code came from, and the groups of code
 * lifted from internal RAM with the bytes of each instruction.
 *
 * A block key is CS << 16 | IP. The same key in a banked window reads a
 * different bank for each value of the bank port, so the bank units are not
 * in the core's flat dispatch table: dispatch picks the unit of the bank the
 * window maps and looks the key up there (wsrun.c).
 */
#ifndef RELIFT_WS_PROG_H
#define RELIFT_WS_PROG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <relift/abi_core.h>

/** @brief The most bytes of one instruction lifting reads. */
#define RL_WS_INSN_MAX 16u

/** @brief The unit of one image bank. */
typedef struct rl_ws_bank_unit {
    uint32_t bank;
    const rl_unit *unit;
} rl_ws_bank_unit;

/** @brief An instruction lifted from internal RAM: its block key, its length and the bytes it was lifted from. */
typedef struct rl_ws_iram_insn {
    uint32_t key;
    uint8_t len;
    uint8_t bytes[RL_WS_INSN_MAX];
} rl_ws_iram_insn;

/** @brief One form of the code in internal RAM: its instructions sorted by key, and the unit lifted from them. */
typedef struct rl_ws_iram_group {
    const rl_ws_iram_insn *insns;
    uint32_t count;
    const rl_unit *unit;
} rl_ws_iram_group;

/** @brief Everything a cartridge lifted to. */
typedef struct rl_ws_code {
    const rl_unit *entries;
    const rl_ws_bank_unit *banks;
    uint32_t bank_count;
    const rl_ws_iram_group *irams;
    uint32_t iram_count;
} rl_ws_code;

/** @brief The function of unit u at block key, or NULL. */
rl_fn rl_ws_unit_fn(const rl_unit *u, uint64_t key);

/**
 * @brief The lifted function whose instruction at key matches mem, or NULL.
 * Direct V30MZ stores do not call rl_rc_store. Recheck the bytes at every
 * sync instead of using the shared page cache with stale generations.
 */
rl_fn rl_ws_iram_find(const rl_ws_code *p, const uint8_t *mem, uint64_t key);
/** @brief Whether internal RAM still holds the bytes group g's instruction at key was lifted from. */
bool rl_ws_iram_holds(const rl_ws_code *p, uint32_t g, const uint8_t *mem, uint64_t key);

#endif
