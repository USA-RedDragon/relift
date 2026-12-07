/**
 * @file relift/ps2/run.h
 * @brief What emitted C for an EE program calls in the PS2 layer: the
 * machine's bus for every address that is not RAM or the scratchpad, the
 * exception entry of a guard (the kernel's system calls), the return that
 * is not to the call's return address, and the COP0, TLB, cache and VU0
 * intrinsics. Every lifted translation unit for the EE includes this header
 * after relift/r5900/abi.h.
 */
#ifndef RELIFT_PS2_RUN_H
#define RELIFT_PS2_RUN_H

#include <relift/r5900/abi.h>

/** @brief A CPU load of size 1, 2, 4 or 8 bytes at physical address addr that is not plain memory. */
RL_RUNTIME_API uint64_t rl_ee_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief A CPU store of size 1, 2, 4 or 8 bytes at physical address addr that is not plain memory. */
RL_RUNTIME_API void rl_ee_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
/**
 * @brief The exception of guard code (RL_R5900_GUARD_EXC plus ExcCode, plus
 * RL_R5900_GUARD_IN_DELAY) raised by the instruction insn at pc. A system
 * call runs in the kernel and returns 0 (the code goes on after it);
 * anything else stops the guest. Returns RL_PENDING when the code must not
 * go on.
 */
RL_RUNTIME_API int rl_ee_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn);
/** @brief A return whose target is not the call's return address: continues at to through the runtime. */
RL_RUNTIME_API uint64_t rl_ee_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);
/** @brief The trap of code (none are emitted). Returns RL_PENDING. */
RL_RUNTIME_API int rl_ee_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/** @brief A write of Status, EI, DI or ERET (when runs is 1): an interrupt that is now due is taken at the next kernel call. */
RL_RUNTIME_API void rl_ee_cp0_sync(rl_ctx *c, uint32_t runs);
/** @brief TLBR, TLBWI, TLBWR, TLBP (op 0 to 3): the kernel's fixed map stays. */
RL_RUNTIME_API void rl_ee_tlb(rl_ctx *c, uint32_t op, uint32_t runs);
/** @brief CACHE op at va: no caches are kept. */
RL_RUNTIME_API void rl_ee_cache(rl_ctx *c, uint32_t op, uint32_t va, uint32_t runs);
/** @brief MFC0 of a COP0 register the runtime keeps (rd, with the selector bits low). */
RL_RUNTIME_API uint32_t rl_ee_cop0_read(rl_ctx *c, uint32_t rd, uint32_t low);
/** @brief MTC0 of a COP0 register the runtime keeps. */
RL_RUNTIME_API void rl_ee_cop0_write(rl_ctx *c, uint32_t rd, uint32_t low, uint32_t v, uint32_t runs);
/** @brief CPCOND0, which BC0F and BC0T test. */
RL_RUNTIME_API uint32_t rl_ee_cpcond0(rl_ctx *c);
/** @brief A VU control register the runtime keeps (26 TPC, 29 VPU-STAT, 30). */
RL_RUNTIME_API uint32_t rl_ee_vu_ctrl(rl_ctx *c, uint32_t n);
/** @brief Writes a VU control register the runtime keeps (28 FBRST, 31 CMSAR1). */
RL_RUNTIME_API void rl_ee_vu_set_ctrl(rl_ctx *c, uint32_t n, uint32_t v, uint32_t runs);
/** @brief VCALLMS: starts VU0 at instruction index at (micro mode is not run yet: stops the guest). */
RL_RUNTIME_API void rl_ee_vu_callms(rl_ctx *c, uint32_t at, uint32_t runs);

#endif
