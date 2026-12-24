/**
 * @file run.h
 * @brief What lifted Neo Geo Pocket code calls besides the TLCS-900/H
 * layer: the sync point of every block. Host frames follow guest calls, so
 * a shadow stack holds the return address of each call; a return to any
 * other address (code that pops or rewrites its return address) redirects
 * there through dispatch. Code lifted from work RAM also checks that RAM
 * still holds the bytes of the next instruction it was lifted from.
 */
#ifndef RELIFT_NGP_RUN_ABI_H
#define RELIFT_NGP_RUN_ABI_H

#include <stdint.h>

#include <relift/abi_core.h>

/** @brief The sync kinds (info bits 0 and 1): a jump or fall-through, a call, a return. */
#define RL_NGP_SYNC_JUMP 0u
#define RL_NGP_SYNC_CALL 1u
#define RL_NGP_SYNC_RETURN 2u
/** @brief Set in info for code of a RAM group; the group is info >> RL_NGP_SYNC_GROUP_SHIFT. */
#define RL_NGP_SYNC_RAM 4u
#define RL_NGP_SYNC_GROUP_SHIFT 8u

/**
 * @brief The sync point of a block that goes on at next: keeps the shadow
 * stack (ret is a call's return address), redirects a return that does not
 * go back to the last call or RAM code whose bytes changed, and runs
 * rl_sync(c, mem, next) when the budget is spent.
 */
int rl_ngp_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret);

#endif
