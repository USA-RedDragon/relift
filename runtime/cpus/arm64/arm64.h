/**
 * @file arm64.h
 * @brief The ARM64 (A64) CPU layer of the runtime: its descriptor for the
 * core, FPCR handling, and the host-side entry into lifted A64 code.
 *
 * Not tied to a guest OS: a guest layer with A64 code picks this descriptor
 * and passes it to rl_core_init with its own guest descriptor.
 */
#ifndef RELIFT_ARM64_H
#define RELIFT_ARM64_H

#include "core.h"

#include <relift/arm64/abi.h>

/** @brief Default FPCR of new contexts. A guest layer whose OS starts threads with another value sets c->fpcr. */
#define RL_FPCR_DEFAULT 0u

/** @brief The A64 CPU descriptor (context layout, 4-byte code granule, little-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_arm64_cpu(void);

struct rl_gdb_cpu;
/** @brief The A64 registers for the GDB server (core/gdbstub.h), in gdb's aarch64 numbering. Only with RL_DEBUG_STUB. */
RL_RUNTIME_API const struct rl_gdb_cpu *rl_arm64_gdb(void);

/**
 * @brief Whether new contexts run in the reference exact-flags mode
 * (RL_FPCR_EXACT, every guarded block on the slow path): RELIFT_FP_EXACT=1,
 * for checking the host-flag path against it.
 */
RL_RUNTIME_API int rl_arm64_exact_flags(void);
/** @brief Whether FPSR flags are produced on host hardware (the build's FPSR census found a usable read). */
RL_RUNTIME_API int rl_arm64_fp_flags(void);
/** @brief What rl_arm64_fp_flags returns, for the runtime's per-operation checks. */
extern int rl_arm64_fp_flags_on;
/** @brief Turns FPSR flag production on; program.c calls it before the program starts. */
RL_RUNTIME_API void rl_arm64_set_fp_flags(int on);
/** @brief Records that lifted code was built without FPCR guards (RL_FPCR_CONST); program.c calls it before the program starts. */
RL_RUNTIME_API void rl_arm64_set_fpcr_const(int on);
/** @brief Whether lifted code was built without FPCR guards. */
RL_RUNTIME_API int rl_arm64_fpcr_const(void);
/** @brief Whether the program was built in trampoline mode (docs/abi.md section 5.5). */
extern int rl_arm64_trampoline_on;
/** @brief Records that the program was built in trampoline mode; program.c calls it before the program starts. */
RL_RUNTIME_API void rl_arm64_set_trampoline(int on);
/** @brief Whether the program was built in trampoline mode. */
RL_RUNTIME_API int rl_arm64_trampoline(void);
/**
 * @brief What a safe point runs (rl_arm64_preempt_resume): the guest layer's delivery of signals.
 * The registers are in the context and c->pc is the resume address. Returns RL_OK to go on at
 * c->pc as the hook left it, or RL_PENDING with a pending record set (a redirect, an exit).
 */
typedef int rl_arm64_safepoint_hook(rl_ctx *c, uint8_t *mem);
/** @brief Sets the safe point hook; without one a safe point only clears the budget. */
RL_RUNTIME_API void rl_arm64_set_safepoint_hook(rl_arm64_safepoint_hook *hook);
/**
 * @brief The guest layer's answer to BRK #imm, for an immediate its OS gives a meaning of its own: a status for
 * rl_brk to return, or -1 to leave the breakpoint to rl_brk's stop report.
 */
typedef int rl_arm64_brk_hook(rl_ctx *c, uint8_t *mem, uint32_t imm);
/** @brief Sets the BRK hook; without one every BRK is a stop report. */
RL_RUNTIME_API void rl_arm64_set_brk_hook(rl_arm64_brk_hook *hook);
/** @brief The faults rl_arm64_fault_hook is asked about: an undefined instruction (rl_undefined) and a misaligned
 * atomic, ordered or exclusive access (rl_align_fault). */
enum { RL_ARM64_FAULT_UNDEFINED = 1, RL_ARM64_FAULT_ALIGN = 2 };
/**
 * @brief The guest layer's answer to a fault of kind at pc (the instruction word insn), for an OS that hands faults to
 * the program: a status for the fault's call to return, or -1 to leave it to the stop report.
 */
typedef int rl_arm64_fault_hook(rl_ctx *c, uint8_t *mem, int kind, uint64_t pc, uint32_t insn);
/** @brief Sets the fault hook; without one every such fault is a stop report. */
RL_RUNTIME_API void rl_arm64_set_fault_hook(rl_arm64_fault_hook *hook);
/** @brief Saves and clears the host FP flags at a runtime entry that may do host FP work, in flag mode. */
static inline uint32_t rl_arm64_flags_enter(void)
{
    if (!rl_arm64_fp_flags_on)
        return 0;
    uint32_t f = rl_fp_host_flags();
    rl_fp_host_clear();
    return f;
}
/** @brief Restores the flags rl_arm64_flags_enter saved when leaving the runtime entry. */
static inline void rl_arm64_flags_leave(uint32_t f)
{
    if (rl_arm64_fp_flags_on) {
        rl_fp_host_clear();
        rl_fp_host_raise(f);
    }
}

/** @brief Whether lifted code keeps the guest's flush mode in MXCSR (abi.h, RL_FP_MXCSR), for the runtime entries. */
extern int rl_arm64_fp_mxcsr_on;
/**
 * @brief Records that lifted code was built with RL_FP_MXCSR_ENTRY (x86-64 only; no effect elsewhere): from then on
 * rl_call_guest enters lifted code with MXCSR's flush bits set from FPCR.FZ, the runtime entries below run host code on the
 * host's default mode, and host override functions dispatch through one funnel that does the same
 * (rl_dispatch_set_host_wrap). program.c calls it before the program starts, before any unit is registered, with the
 * build stamp RL_FP_MXCSR_ENTRY_VERSION (0 leaves the mode off); a program built with an older stamp is refused with a fatal
 * message that names the rebuild.
 */
RL_RUNTIME_API void rl_arm64_set_fp_mxcsr(int version);
/**
 * @brief The build stamp of the MXCSR mode that this runtime runs: lifted code and program.c emitted with the mode pass
 * it to rl_arm64_set_fp_mxcsr. Version 1 (before bundled mod switches and other lifted overrides carried RL_FN_LIFTED)
 * is refused, because its cross-module lifted calls would run on the host's mode.
 */
#define RL_FP_MXCSR_ENTRY_VERSION 2
/** @brief Whether rl_arm64_set_fp_mxcsr accepts version: 0 (the mode off) and RL_FP_MXCSR_ENTRY_VERSION. */
RL_RUNTIME_API int rl_arm64_fp_mxcsr_version_ok(int version);
/** @brief Whether rl_arm64_set_fp_mxcsr turned the mode on. */
RL_RUNTIME_API int rl_arm64_fp_mxcsr(void);

/**
 * @brief At a runtime entry from lifted code that may compute in host floating point, in the MXCSR mode: clears MXCSR's
 * flush bits and returns the ones the lifted code ran with, for rl_arm64_host_leave; 0 and nothing elsewhere. One MXCSR
 * read, and a write only when the guest runs with FZ.
 */
static inline uint32_t rl_arm64_host_enter(void)
{
#if defined(__x86_64__)
    if (!rl_arm64_fp_mxcsr_on)
        return 0;
    uint32_t csr = rl_csr_get();
    if (csr & RL_CSR_FZ)
        rl_csr_put(csr & ~RL_CSR_FZ);
    return csr & RL_CSR_FZ;
#else
    return 0;
#endif
}

/** @brief Gives MXCSR's flush bits the value mode (from rl_arm64_host_enter or rl_arm64_guest_enter) back, in the MXCSR mode. */
static inline void rl_arm64_host_leave(uint32_t mode)
{
#if defined(__x86_64__)
    if (!rl_arm64_fp_mxcsr_on)
        return;
    uint32_t csr = rl_csr_get();
    if ((csr & RL_CSR_FZ) != mode)
        rl_csr_put((csr & ~RL_CSR_FZ) | mode);
#else
    (void)mode;
#endif
}

/**
 * @brief Where host code enters lifted code, in the MXCSR mode: sets MXCSR's flush bits from fpcr's FZ and returns the
 * bits before, for rl_arm64_host_leave; 0 and nothing elsewhere.
 */
static inline uint32_t rl_arm64_guest_enter(uint32_t fpcr)
{
#if defined(__x86_64__)
    if (!rl_arm64_fp_mxcsr_on)
        return 0;
    uint32_t csr = rl_csr_get(), want = (fpcr & RL_FPCR_FZ) ? RL_CSR_FZ : 0u;
    if ((csr & RL_CSR_FZ) != want)
        rl_csr_put((csr & ~RL_CSR_FZ) | want);
    return csr & RL_CSR_FZ;
#else
    (void)fpcr;
    return 0;
#endif
}

/**
 * @brief Reports, once per place, MXCSR's flush bits csr & RL_CSR_FZ found out of step at a place in the MXCSR mode:
 * where names the place, want the bits it needs. An error log line, "[relift error fpcr] MXCSR mode wrong at <where>";
 * the program goes on.
 */
RL_RUNTIME_API void rl_arm64_fp_mode_bad(const char *where, uint32_t csr, uint32_t want);

/**
 * @brief At a runtime entry that lifted code reaches with its registers stored in c (a call through dispatch, a system
 * call, a dispatch miss), in the MXCSR mode: checks (RL_CHECKS) that MXCSR's flush bits are c's FPCR.FZ, which lifted
 * code ran with, then clears them for host code. where names the entry for rl_arm64_fp_mode_bad.
 */
static inline void rl_arm64_host_enter_ctx(const rl_ctx *c, const char *where)
{
#if defined(__x86_64__)
    if (!rl_arm64_fp_mxcsr_on)
        return;
    uint32_t csr = rl_csr_get();
#if defined(RL_CHECKS)
    uint32_t want = (c->fpcr & RL_FPCR_FZ) ? RL_CSR_FZ : 0u;
    if (RL_UNLIKELY((csr & RL_CSR_FZ) != want))
        rl_arm64_fp_mode_bad(where, csr, want);
#else
    (void)c;
    (void)where;
#endif
    if (csr & RL_CSR_FZ)
        rl_csr_put(csr & ~RL_CSR_FZ);
#else
    (void)c;
    (void)where;
#endif
}

/**
 * @brief Ends an entry of rl_arm64_host_enter_ctx: sets MXCSR's flush bits from c's FPCR, which lifted code reloads
 * from c after the entry, so an FPCR that guest code called inside the entry changed (a callback that writes FPCR) is
 * the one lifted code runs with.
 */
static inline void rl_arm64_host_leave_ctx(const rl_ctx *c) { (void)rl_arm64_guest_enter(c->fpcr); }

/**
 * @brief In the MXCSR mode, checks (RL_CHECKS) that host code at a place lifted code never runs (where) has the host's
 * flush mode: runtime code reached from lifted code without an entry above would compute on the guest's. Reports only;
 * the mode stays, for the lifted code the path returns to.
 */
static inline void rl_arm64_host_check(const char *where)
{
#if defined(__x86_64__) && defined(RL_CHECKS)
    if (!rl_arm64_fp_mxcsr_on)
        return;
    uint32_t csr = rl_csr_get();
    if (RL_UNLIKELY(csr & RL_CSR_FZ))
        rl_arm64_fp_mode_bad(where, csr, 0);
#else
    (void)where;
#endif
}

/** @brief Sets the host FPCR to fpcr on arm64 hosts; no effect elsewhere (x86-64's MXCSR mode is rl_arm64_guest_enter's). */
RL_RUNTIME_API void rl_host_set_fpcr(uint32_t fpcr);
/** @brief Reads the host FPCR on arm64 hosts; 0 elsewhere. */
RL_RUNTIME_API uint32_t rl_host_get_fpcr(void);

/**
 * @brief Calls guest code at entry from the host, as the runtime does for a
 * thread entry, until it returns to x30 as it was at the call. A return
 * elsewhere (RL_PEND_REDIRECT, docs/abi.md section 5.4) continues at its
 * target in a fresh host frame, and a function so entered that returns
 * normally continues at the x30 it was entered with. Returns RL_OK, or
 * RL_PENDING with any other record set.
 */
RL_RUNTIME_API int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);
/** @brief rl_call_guest with the return address ra given rather than read from x30: a guest layer that takes a run
 * out of lifted code (a guest memory fault) goes on with the run's first return address and the thread's x30 as is. */
RL_RUNTIME_API int rl_arm64_call_guest_to(rl_ctx *c, uint8_t *mem, uint64_t entry, uint64_t ra);

/**
 * @brief Sets the number of guest virtual address bits (39 by default): a
 * code address with any bit set at or above it is not canonical, and a fetch
 * from it is an instruction abort. The guest layer calls this when it lays
 * out the address space.
 */
RL_RUNTIME_API void rl_arm64_set_va_bits(unsigned bits);

/**
 * @brief Names the kind of an instruction word that reached rl_undefined: "UDF
 * #imm", "BRK #imm", "HLT #imm" or "unliftable". Writes into buf and returns it.
 */
RL_RUNTIME_API const char *rl_arm64_insn_kind(uint32_t insn, char *buf, size_t n);

#endif
