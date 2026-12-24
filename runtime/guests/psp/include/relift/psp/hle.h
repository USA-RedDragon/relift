/**
 * @file relift/psp/hle.h
 * @brief The firmware functions the PSP layer serves high-level, by a stable
 * identifier. relift-psp resolves each import stub of a lifted module (its
 * library and NID) to one of these identifiers when it lifts the module, and
 * the lifted stub calls rl_psp_hle with it, so the runtime needs no string
 * lookup at run time. RL_PSP_HLE_UNKNOWN is an import the runtime does not
 * serve: reaching it stops the program with a report naming the library and
 * the NID. The identifiers are part of the ABI: a new function takes a new
 * value, and a value never changes meaning.
 */
#ifndef RELIFT_PSP_HLE_H
#define RELIFT_PSP_HLE_H

#include <stdint.h>

/** @brief The stable identifiers of the functions served (relift-psp's hle::KNOWN). */
enum rl_psp_hle_id {
    RL_PSP_HLE_UNKNOWN = 0,
    RL_PSP_HLE_EXIT_GAME = 1,
    RL_PSP_HLE_EXIT_GAME_WITH_STATUS = 2,
    RL_PSP_HLE_REGISTER_EXIT_CALLBACK = 3,
    RL_PSP_HLE_CREATE_CALLBACK = 4,
    RL_PSP_HLE_SLEEP_THREAD_CB = 5,
    RL_PSP_HLE_SLEEP_THREAD = 6,
    RL_PSP_HLE_IO_WRITE = 7,
    RL_PSP_HLE_STDOUT = 8,
    RL_PSP_HLE_STDERR = 9,
    RL_PSP_HLE_COUNT = 10,
};

/** @brief One entry of a lifted module's import table (rl_psp_imports, emitted with the module). */
typedef struct rl_psp_import {
    /** @brief The stub's guest address. */
    uint32_t stub;
    /** @brief The library. */
    const char *library;
    /** @brief The NID. */
    uint32_t nid;
    /** @brief The function served, RL_PSP_HLE_UNKNOWN for none. */
    uint32_t id;
} rl_psp_import;

#endif
