/**
 * @file relift/3ds/run.h
 * @brief The entries lifted code of a Nintendo 3DS program calls besides
 * relift/arm32/abi.h (guests/3ds/guest, frontend.rs): guest memory is a host
 * window (relift/memory_le.h) the kernel maps as Horizon maps a process; an
 * SVC runs the kernel; the thread ID register read is the thread's TLS
 * pointer; the exclusive monitor, the hints and the other CP15 accesses go
 * to the kernel layer.
 */
#ifndef RELIFT_3DS_RUN_H
#define RELIFT_3DS_RUN_H

#include <relift/arm32/abi.h>
#include <stdbool.h>

/** @brief Bit of an SVC trap code set in Thumb state; bits 0 to 7 are the call number. */
#define RL_3DS_SVC_THUMB 0x100u

/**
 * @brief SVC #code: runs the kernel call with the thread's registers in c.
 * Returns RL_OK to go on after the instruction, or RL_PENDING when the
 * thread or the process ends (or the program stops with a report).
 */
RL_RUNTIME_API int rl_3ds_svc(rl_ctx *c, uint8_t *mem, uint32_t code);

/** @brief Runs a bounded DSP slice at the end of a guest work quantum. */
RL_RUNTIME_API RL_COLD_CALL void rl_3ds_dsp_quantum(rl_ctx *c);

static inline bool rl_3ds_dsp_armed(const rl_ctx *c)
{
    return *(const uint32_t *)c->machine != UINT32_MAX;
}

static inline void rl_3ds_dsp_retire(rl_ctx *c)
{
    uint32_t *left = c->machine;
    if (*left != UINT32_MAX && !--*left)
        rl_3ds_dsp_quantum(c);
}

/** @brief An instruction whose condition failed: goes on at next (the lifter's COND_FAIL slow path). */
RL_RUNTIME_API int rl_3ds_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next);

/** @brief LDREX of n bytes (1, 2, 4 or 8) at a: the value, zero-extended, and a reservation on it. */
RL_RUNTIME_API uint64_t rl_3ds_excl_load(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n);
/** @brief STREX of n bytes of v at a: 0 when it stored (the reservation held), 1 when not. */
RL_RUNTIME_API uint32_t rl_3ds_excl_store(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n, uint64_t v);
/** @brief CLREX, when g: drops the thread's reservation. */
RL_RUNTIME_API void rl_3ds_clrex(rl_ctx *c, unsigned g);

/** @brief YIELD, when g: a hint; the core stays the thread's. */
RL_RUNTIME_API void rl_3ds_yield(rl_ctx *c, unsigned g);
/** @brief WFE, when g: waits for an event (a SEV or an exclusive store of another thread) or a short time. */
RL_RUNTIME_API void rl_3ds_wfe(rl_ctx *c, unsigned g);
/** @brief WFI, when g: user mode may not; a stop report. */
RL_RUNTIME_API void rl_3ds_wfi(rl_ctx *c, unsigned g);
/** @brief SEV, when g: wakes the threads in WFE. */
RL_RUNTIME_API void rl_3ds_sev(rl_ctx *c, unsigned g);

/**
 * @brief MRC from CP15 register k (relift-cpu-arm32's key): the user
 * read-write thread ID register reads its value; any other register a user
 * program may not read stops the program with a report.
 */
RL_RUNTIME_API uint32_t rl_3ds_cp_read(rl_ctx *c, uint32_t k);
/**
 * @brief MCR to CP15 register k, when g: the barriers (data memory, data
 * synchronization, prefetch flush) are host fences, the user read-write
 * thread ID register keeps v; any other register stops the program.
 */
RL_RUNTIME_API void rl_3ds_cp_write(rl_ctx *c, uint32_t k, uint32_t v, unsigned g);
/** @brief MRRC from CP15: a user program has none; a stop report. */
RL_RUNTIME_API uint64_t rl_3ds_cp_read64(rl_ctx *c, uint32_t k);
/** @brief MCRR to CP15, when g: a user program has none; a stop report. */
RL_RUNTIME_API void rl_3ds_cp_write64(rl_ctx *c, uint32_t k, uint64_t v, unsigned g);

/** @brief MRC p15, 0, Rt, c13, c0, 3: the guest address of the running thread's TLS. */
RL_RUNTIME_API uint32_t rl_3ds_tls(rl_ctx *c);

/**
 * @brief The FPSCR a new thread starts with: DN and FZ, round to nearest. libctru writes this value at startup
 * (__system_initSyscalls) and in every thread it creates (initThreadVars). 3dbrew does not document the value Horizon
 * itself gives a thread, so a program that never sets FPSCR may see different rounding on hardware.
 */
#define RL_3DS_FPSCR_DEFAULT 0x03000000u

/** @brief VMRS from FPEXC: privileged on the ARM11, so a user-mode program stops with a report. */
RL_RUNTIME_API uint32_t rl_3ds_fpexc_read(rl_ctx *c);
/** @brief VMSR to FPEXC, when g: privileged on the ARM11; a stop report. */
RL_RUNTIME_API void rl_3ds_fpexc_write(rl_ctx *c, uint32_t v, unsigned g);

/**
 * @brief A VFP short-vector instruction insn at pc ran with an FPSCR LEN or
 * STRIDE the block was not lifted for: stops the program with a report.
 * Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_3ds_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

/** @brief The single-precision square root of the bit pattern a, rounded to nearest even (the lifter corrects other modes). */
static inline uint32_t rl_3ds_fsqrt32(uint32_t a)
{
    float f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrtf(f);
    memcpy(&a, &f, sizeof a);
    return a;
}

/** @brief The double-precision rl_3ds_fsqrt32. */
static inline uint64_t rl_3ds_fsqrt64(uint64_t a)
{
    double f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrt(f);
    memcpy(&a, &f, sizeof a);
    return a;
}

#endif
