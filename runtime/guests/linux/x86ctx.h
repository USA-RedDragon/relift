/**
 * @file x86ctx.h
 * @brief What the i386 Linux layer needs from the x86 CPU layer (the lane
 * that lifts x86 implements these; tests/i386/mock_x86.c is a stand-in).
 * The Linux layer reaches a context only through these calls.
 */
#ifndef RL_LINUX_X86CTX_H
#define RL_LINUX_X86CTX_H

#include "core.h"

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief The integer state a system call or a signal frame reads or writes.
 * tls_base holds the three GDT TLS descriptors (GDT entries 12 to 14, selectors
 * 0x63, 0x6b, 0x73) of the thread: rl_x86_load_seg (the Linux layer) resolves a
 * selector the program loads into %fs or %gs to the base of the descriptor it
 * names, which is why they live here.
 */
typedef struct rl_x86_regs {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    /** @brief The address of the next instruction to run (for a trap, the one after it). */
    uint32_t eip;
    uint32_t eflags;
    /** @brief The segment selectors. */
    uint16_t cs, ss, ds, es, fs, gs;
    /** @brief The base %gs addresses with now. */
    uint32_t gs_base;
    /** @brief The base %fs addresses with now. */
    uint32_t fs_base;
    /** @brief Bases of the TLS descriptors set_thread_area made. */
    uint32_t tls_base[3];
    /** @brief Bit n set when TLS descriptor n is in use. */
    uint8_t tls_used;
} rl_x86_regs;

/** @brief Sets whether the build was emitted in trampoline mode (emit.trampoline); the program description calls it first thing in main. */
RL_RUNTIME_API void rl_x86_set_trampoline(int on);
/** @brief The CPU descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_x86_cpu(void);
/** @brief Copies the integer state out of a context. */
RL_RUNTIME_API void rl_x86_regs_get(const rl_ctx *c, rl_x86_regs *r);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x86_regs_set(rl_ctx *c, const rl_x86_regs *r);
/** @brief Copies the 512-byte FXSAVE image (x87, MMX, XMM0 to XMM7, MXCSR) out of a context. */
RL_RUNTIME_API void rl_x86_fx_get(const rl_ctx *c, uint8_t fx[512]);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x86_fx_set(rl_ctx *c, const uint8_t fx[512]);
/** @brief Installs the function the CPU layer calls at a preemption check to let the guest layer deliver signals. */
RL_RUNTIME_API void rl_x86_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem));
/** @brief Whether the build returns through dispatch (emit.trampoline). */
RL_RUNTIME_API bool rl_x86_trampoline(void);
/** @brief Runs guest code from entry on this context: RL_OK, or RL_PENDING with the pending record set. */
RL_RUNTIME_API int rl_x86_call_guest(rl_ctx *c, uint8_t *mem, uint32_t entry);

/**
 * @brief The segment register load `mov %seg, sel`, `pop %seg`, `lds` and the
 * like lift to, implemented in arch_i386.c. seg is the x86 encoding (0 ES, 1
 * CS, 2 SS, 3 DS, 4 FS, 5 GS). Sets the selector, and for FS and GS the base
 * of the TLS descriptor the selector names (0 for the null selector and the
 * flat user selectors). Returns 0, or -1 when the load faults (a selector
 * that names nothing, or CS, which a program cannot load): the caller raises
 * SIGSEGV.
 */
RL_RUNTIME_API int rl_x86_load_seg(rl_ctx *c, unsigned seg, uint16_t sel);

/** @brief `int 0x80`: the Linux layer's entry, implemented in arch_i386.c, called by lifted code. */
RL_RUNTIME_API int rl_int80(rl_ctx *c, uint8_t *mem);
/** @brief `sysenter`: as rl_int80, with the sixth argument read from the user stack at ebp and the return to the vDSO's return label. */
RL_RUNTIME_API int rl_sysenter(rl_ctx *c, uint8_t *mem);

#endif
