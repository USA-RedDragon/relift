/**
 * @file relift/psp/run.h
 * @brief What emitted C for a PSP module calls in the PSP layer: the
 * machine's bus for every address that is not the scratchpad, VRAM or main
 * RAM, the HLE call of an import stub, the exception entry of a guard, the
 * return that is not to the call's return address, and the SYSCALL, CACHE,
 * COP0 and system register intrinsics. Every lifted translation unit for the
 * PSP includes this header after relift/allegrex/abi.h.
 */
#ifndef RELIFT_PSP_RUN_H
#define RELIFT_PSP_RUN_H

#include <relift/allegrex/abi.h>
#include <relift/psp/hle.h>

/** @brief A CPU load of size 1, 2 or 4 bytes at physical address addr that is not plain memory. */
RL_RUNTIME_API uint64_t rl_psp_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief A CPU store of size 1, 2 or 4 bytes at physical address addr that is not plain memory. */
RL_RUNTIME_API void rl_psp_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
/**
 * @brief The HLE call of an import stub: runs the firmware function id
 * (enum rl_psp_hle_id) with the arguments in a0 to a3 and t0 to t3 and its
 * result in v0. nid and library name the import for reports. Returns 0 when
 * the code goes on at the stub's return, RL_PENDING when it must not (an
 * import the runtime does not serve stops the program with a report).
 */
RL_RUNTIME_API int rl_psp_hle(rl_ctx *c, uint8_t *mem, uint32_t id, uint32_t nid, const char *library);
/**
 * @brief The sync point at a jump back of lifted code, reached when the
 * thread's clock budget is spent: the kernel turns the instructions the
 * thread ran into virtual time and lets a thread that is now better run
 * first. next is the jump's target. Returns 0.
 */
RL_RUNTIME_API int rl_psp_sync(rl_ctx *c, uint8_t *mem, uint64_t next);
/** @brief The trap of code with no import (none are emitted). Returns RL_PENDING. */
RL_RUNTIME_API int rl_psp_trap(rl_ctx *c, uint8_t *mem, uint32_t code);
/**
 * @brief The exception of guard code (RL_ALLEGREX_GUARD_EXC plus ExcCode,
 * plus RL_ALLEGREX_GUARD_IN_DELAY) raised by the instruction insn at pc:
 * stops the guest with a report. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_psp_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn);
/** @brief A return whose target is not the call's return address: continues at to through the runtime. */
RL_RUNTIME_API uint64_t rl_psp_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);

/** @brief SYSCALL code outside an import stub (when runs is 1): stops the program with a report. */
RL_RUNTIME_API void rl_psp_syscall(rl_ctx *c, uint32_t code, uint32_t runs);
/** @brief CACHE op at va: no caches are kept. */
RL_RUNTIME_API void rl_psp_cache(rl_ctx *c, uint32_t op, uint32_t va, uint32_t runs);
/** @brief A write of Status or Cause: no interrupts are delivered yet. */
RL_RUNTIME_API void rl_psp_cp0_sync(rl_ctx *c, uint32_t runs);
/** @brief A read of system register rd of space (0 a COP0 register without a slot, 1 the interrupt controller). */
RL_RUNTIME_API uint32_t rl_psp_sys_read(rl_ctx *c, uint32_t space, uint32_t rd);
/** @brief A write of system register rd of space; a write of space 2 is HALT. */
RL_RUNTIME_API void rl_psp_sys_write(rl_ctx *c, uint32_t space, uint32_t rd, uint32_t v, uint32_t runs);

#endif
