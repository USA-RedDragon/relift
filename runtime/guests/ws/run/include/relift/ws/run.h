/**
 * @file run.h
 * @brief What lifted WonderSwan code calls besides the V30MZ layer: the sync
 * point after every instruction (guests/ws/guest/src/frontend.rs). Host
 * frames follow guest calls, so a shadow stack holds the return address of
 * each call and a return to any other address redirects there through
 * dispatch. Code of a ROM bank goes on without dispatch only while the bank
 * it was lifted from is still mapped where it runs; code of an internal RAM
 * group only while internal RAM still holds the bytes it was lifted from.
 */
#ifndef RELIFT_WS_RUN_ABI_H
#define RELIFT_WS_RUN_ABI_H

#include <stdint.h>

#include <relift/abi_core.h>

/** @brief The sync kinds (info bits 0 and 1): a jump or fall-through, a call, a return. */
#define RL_WS_SYNC_JUMP 0u
#define RL_WS_SYNC_CALL 1u
#define RL_WS_SYNC_RETURN 2u
/** @brief Set in info for code of a ROM bank; the image bank is info >> RL_WS_SYNC_SOURCE_SHIFT. */
#define RL_WS_SYNC_BANK 4u
/** @brief Set in info for code of an internal RAM group; the group is info >> RL_WS_SYNC_SOURCE_SHIFT. */
#define RL_WS_SYNC_IRAM 8u
#define RL_WS_SYNC_SOURCE_SHIFT 8u

/**
 * @brief The sync point of an instruction that goes on at next: keeps the
 * shadow stack (ret is a call's return address), redirects a return that
 * does not go back to the last call, bank code whose bank is no longer
 * mapped at next and RAM code whose bytes changed, and runs rl_sync(c, mem,
 * next) when the budget is spent or an interrupt can be taken.
 */
int rl_ws_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret);

/**
 * @brief TODO(boot ROM lift): a user-supplied boot ROM runs from reset at the
 * top of the address space until port A0's lockout bit is set. Its code is
 * to be lifted as a unit of its own (guests/ws has no boot ROM source yet)
 * and given to the runtime here: rl_ws_code.boot, dispatched while
 * ws_boot_covers says the boot ROM is mapped. Until then a dispatch into the
 * boot ROM stops with a report.
 */
#define RL_WS_BOOT_UNIT_TODO 1

#endif
