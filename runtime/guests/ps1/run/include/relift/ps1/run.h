/**
 * @file relift/ps1/run.h
 * @brief What emitted C for a PlayStation program calls in the PS1 run layer:
 * the machine's bus for every address that is not RAM, the exception entry
 * of a guard, the return that is not to the call's return address, and the
 * system call of a trap. Every lifted translation unit for the PS1 includes
 * this header after relift/r3000a/abi.h.
 */
#ifndef RELIFT_PS1_RUN_H
#define RELIFT_PS1_RUN_H

#include <relift/r3000a/abi.h>

/** @brief The cycles the lifted code charges for every load, the instruction included: a load from RAM (relift-cpu-mips's r3000a LOAD_CYCLES). */
#define RL_PS1_LOAD_CYCLES 5

/** @brief A CPU load of size 1, 2 or 4 bytes at physical address addr that is not RAM; the value as a number. */
RL_RUNTIME_API uint64_t rl_ps1_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief A CPU store of size 1, 2 or 4 bytes at physical address addr that is not RAM. */
RL_RUNTIME_API void rl_ps1_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
/**
 * @brief The exception of guard code (RL_R3000A_GUARD_EXC plus ExcCode, plus
 * RL_R3000A_GUARD_IN_DELAY) raised by the instruction insn at pc: enters it
 * and continues at its vector. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_ps1_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn);
/** @brief A return whose target is not the call's return address: continues at to through the runtime. Returns RL_PENDING. */
RL_RUNTIME_API uint64_t rl_ps1_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);
/** @brief Waits for an outstanding GTE command before a COP2 access. */
RL_RUNTIME_API void rl_ps1_gte_wait(rl_ctx *c);
/** @brief Starts a GTE command whose result is ready in n CPU cycles. */
RL_RUNTIME_API void rl_ps1_gte_issue(rl_ctx *c, uint32_t n);
/** @brief Charges the CPU for a fetch at virtual instruction address pc. */
RL_RUNTIME_API void rl_ps1_cpu_fetch(rl_ctx *c, uint32_t pc);
/** @brief The trap of code (none are emitted yet). Returns RL_PENDING. */
RL_RUNTIME_API int rl_ps1_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

#endif
