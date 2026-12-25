/**
 * @file x64.h
 * @brief The x86-64 CPU layer as the Linux guest layer uses it: the
 * descriptor for the core, the trap hook, and the state accessors a system
 * call or a signal frame needs. Registers are reached only through these.
 */
#ifndef RELIFT_X64_H
#define RELIFT_X64_H

#include "core.h"

#include <relift/x64/abi.h>

#include <stdbool.h>

/** @brief The integer and segment state a system call or a signal frame reads or writes. */
typedef struct rl_x64_regs {
    /** @brief RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8 to R15. */
    uint64_t r[16];
    /** @brief The address of the next instruction to run (for a trap, the one after it). */
    uint64_t rip;
    /** @brief RFLAGS. */
    uint64_t rflags;
    /** @brief CS, SS, DS, ES, FS, GS selectors. */
    uint16_t cs, ss, ds, es, fs, gs;
    /** @brief The bases FS and GS address with. */
    uint64_t fs_base, gs_base;
} rl_x64_regs;

/** @brief Register indexes into rl_x64_regs.r. */
enum { RL_X64_RAX, RL_X64_RCX, RL_X64_RDX, RL_X64_RBX, RL_X64_RSP, RL_X64_RBP, RL_X64_RSI, RL_X64_RDI, RL_X64_R8, RL_X64_R9, RL_X64_R10, RL_X64_R11, RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15 };

/** @brief XCR0 bits a signal frame's XSAVE area can carry. */
enum { RL_X64_XF_X87 = 1, RL_X64_XF_SSE = 2, RL_X64_XF_AVX = 4 };

/** @brief The handler of lifted code's traps (rl_x64_trap), installed by the guest layer. */
typedef int rl_x64_trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief The guest layer's look at a dispatch miss before the core's: a
 * function with the lifted signature that takes the transfer to target (in
 * c->pc), or NULL for the core's missed-code path. The Windows guest sends
 * calls into the system's DLLs through it.
 */
typedef rl_fn rl_x64_miss_hook(rl_ctx *c, uint64_t target);

/** @brief The x86-64 CPU descriptor. */
RL_RUNTIME_API const rl_cpu_desc *rl_x64_cpu(void);
/** @brief Installs the guest layer's trap handler. */
RL_RUNTIME_API void rl_x64_set_trap_hook(rl_x64_trap_hook *hook);
/** @brief Installs the guest layer's miss hook (rl_x64_miss_hook). */
RL_RUNTIME_API void rl_x64_set_miss_hook(rl_x64_miss_hook *hook);
/** @brief Sets whether the build was emitted in trampoline mode. */
RL_RUNTIME_API void rl_x64_set_trampoline(int on);
/** @brief Whether the build returns through dispatch. */
RL_RUNTIME_API bool rl_x64_trampoline(void);
/** @brief Installs the function the CPU layer calls at a preemption check to let the guest layer deliver signals. */
RL_RUNTIME_API void rl_x64_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem));
/** @brief Runs the installed safe point hook (what a preemption check calls): RL_OK, or RL_PENDING when a handler ended the run. */
RL_RUNTIME_API int rl_x64_safepoint(rl_ctx *c, uint8_t *mem);
/** @brief Copies the integer state out of a context. */
RL_RUNTIME_API void rl_x64_regs_get(const rl_ctx *c, rl_x64_regs *r);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x64_regs_set(rl_ctx *c, const rl_x64_regs *r);
/** @brief Copies the 512-byte FXSAVE image (x87, MMX, XMM0 to XMM15, MXCSR) out of a context. */
RL_RUNTIME_API void rl_x64_fx_get(const rl_ctx *c, uint8_t fx[512]);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x64_fx_set(rl_ctx *c, const uint8_t fx[512]);
/** @brief Copies the upper halves of YMM0 to YMM15 (the XSAVE AVX component, 256 bytes) out of a context. */
RL_RUNTIME_API void rl_x64_ymmh_get(const rl_ctx *c, uint8_t ymmh[256]);
/** @brief Copies them into a context. */
RL_RUNTIME_API void rl_x64_ymmh_set(rl_ctx *c, const uint8_t ymmh[256]);
/** @brief The XCR0 bits the CPU the build lifts for has enabled: RL_X64_XF_*. */
RL_RUNTIME_API uint64_t rl_x64_xcr0(void);
/** @brief Runs guest code from entry on this context: RL_OK, or RL_PENDING with the pending record set. */
RL_RUNTIME_API int rl_x64_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);
/**
 * @brief Runs a thread's guest code from entry, where nothing called it: no return address, so it runs until it leaves
 * with a pending record (an exit), whatever word is on top of its stack. RL_PENDING with the pending record set.
 */
RL_RUNTIME_API int rl_x64_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);

/** @brief Tells the CPU layer how many address bits the guest space has (how lifted code masks and bounds addresses). */
RL_RUNTIME_API void rl_x64_set_address_bits(unsigned bits);
/** @brief The bits last given to rl_x64_set_address_bits. */
RL_RUNTIME_API unsigned rl_x64_address_bits(void);

/**
 * @brief What SGDT and SIDT store for user code: a function of which (0 GDTR, 1 IDTR) giving the limit in bits 15:0
 * and the base in bits 79:16. Without one both read 0. The guest layer installs the system's answer (macOS gives a
 * CPU number in the IDT limit, which libsystem_malloc reads).
 */
RL_RUNTIME_API void rl_x64_set_desc_hook(rl_u128 (*hook)(unsigned which));

/**
 * @brief Installs a filter every CPUID answer of lifted code goes through after the layer built it: the guest layer
 * gets the leaf, the subleaf, the register (0 EAX, 1 EBX, 2 ECX, 3 EDX) and the value, and returns the value to give.
 * A guest whose CPU lacks features the host's answer could carry (the PS4's Jaguar has no AVX2) masks them here.
 * NULL removes the filter.
 */
RL_RUNTIME_API void rl_x64_set_cpuid_hook(uint32_t (*hook)(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value));

/** @brief CPUID.1:EDX the CPU answers (AT_HWCAP on x86-64 carries it). */
RL_RUNTIME_API uint32_t rl_x64_cpuid_1_edx(void);

#endif
