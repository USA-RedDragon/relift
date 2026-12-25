/**
 * @file run.h
 * @brief What lifted Virtual Boy code calls besides the V810 layer: the sync
 * point of every block that has one. Host frames follow guest calls, so a
 * shadow stack holds the return address of each call; a return to any other
 * address (code that rewrites its link register) redirects there through
 * dispatch. A sync point also runs the fatal entry of a fatal exception the
 * instruction took, and rl_sync when the budget is spent.
 */
#ifndef RELIFT_VB_RUN_ABI_H
#define RELIFT_VB_RUN_ABI_H

#include <stdint.h>

#include <relift/abi_core.h>

/** @brief The sync kinds (info bits 0 and 1): a jump or fall-through, a call, a return. */
#define RL_VB_SYNC_JUMP 0u
#define RL_VB_SYNC_CALL 1u
#define RL_VB_SYNC_RETURN 2u

/**
 * @brief The sync point of a block that goes on at next: keeps the shadow
 * stack (ret is a call's return address), redirects a return that does not
 * go back to the last call, and runs rl_sync(c, mem, next) when the budget is
 * spent, a fatal exception is pending or the CPU stopped.
 */
int rl_vb_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret);

#endif
