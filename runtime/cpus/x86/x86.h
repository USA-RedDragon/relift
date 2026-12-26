/**
 * @file x86.h
 * @brief The IA-32 CPU layer of the runtime: its descriptor for the core, the
 * host-side entry into lifted IA-32 code, the trap hook, and the state
 * accessors a guest layer (the i386 Linux layer, runtime/guests/linux) and
 * the library wrappers use.
 *
 * Not tied to a guest OS: a guest layer with IA-32 code picks this
 * descriptor, passes it to rl_core_init with its own guest descriptor and
 * installs its trap hook.
 */
#ifndef RELIFT_X86_H
#define RELIFT_X86_H

#include "core.h"

#include <relift/x86/abi.h>

#include <stdbool.h>

/**
 * @brief The integer state a system call or a signal frame reads or writes.
 * tls_base holds the three GDT TLS descriptors of the thread (GDT entries 12
 * to 14, selectors 0x63, 0x6b, 0x73), which rl_x86_load_seg resolves a
 * selector to.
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

/** @brief The handler of lifted code's traps (rl_x86_trap), installed by the guest layer. */
typedef int rl_x86_trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code);

/** @brief The IA-32 CPU descriptor (context layout, 1-byte code granule, little-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_x86_cpu(void);
/** @brief Installs the guest layer's trap handler. */
RL_RUNTIME_API void rl_x86_set_trap_hook(rl_x86_trap_hook *hook);
/** @brief Sets whether the build was emitted in trampoline mode (emit.trampoline). */
RL_RUNTIME_API void rl_x86_set_trampoline(int on);
/** @brief Whether the build returns through dispatch (emit.trampoline). */
RL_RUNTIME_API bool rl_x86_trampoline(void);
/** @brief The guest layer's safe point (rl_x86_set_safepoint_hook) at c: RL_OK, or RL_PENDING when it set a pending record. */
RL_RUNTIME_API int rl_x86_safepoint(rl_ctx *c, uint8_t *mem);
/** @brief Installs the function the CPU layer calls at a preemption check to let the guest layer deliver signals. */
RL_RUNTIME_API void rl_x86_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem));
/** @brief EFLAGS as the flag bytes of c make it (bit 1 set, as the CPU reads it). */
RL_RUNTIME_API uint32_t rl_x86_eflags(const rl_ctx *c);
/** @brief Sets the flag bytes of c from EFLAGS (the bits a user program can change, and IF). */
RL_RUNTIME_API void rl_x86_set_eflags(rl_ctx *c, uint32_t eflags);
/** @brief Copies the integer state out of a context. */
RL_RUNTIME_API void rl_x86_regs_get(const rl_ctx *c, rl_x86_regs *r);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x86_regs_set(rl_ctx *c, const rl_x86_regs *r);
/** @brief Copies the 512-byte FXSAVE image (x87, MMX, XMM0 to XMM7, MXCSR) out of a context. */
RL_RUNTIME_API void rl_x86_fx_get(const rl_ctx *c, uint8_t fx[512]);
/** @brief Copies it into a context. */
RL_RUNTIME_API void rl_x86_fx_set(rl_ctx *c, const uint8_t fx[512]);
/** @brief Runs guest code from entry on this context (rl_call_guest): RL_OK, or RL_PENDING with the pending record set. */
RL_RUNTIME_API int rl_x86_call_guest(rl_ctx *c, uint8_t *mem, uint32_t entry);
/**
 * @brief Runs a thread's guest code from entry, where nothing called it: no return address, so it runs until it leaves
 * with a pending record (an exit), whatever word is on top of its stack. RL_PENDING with the pending record set.
 */
RL_RUNTIME_API int rl_x86_start_guest(rl_ctx *c, uint8_t *mem, uint32_t entry);

/** @brief ESP, for a library wrapper reading its arguments. */
RL_RUNTIME_API uint32_t tg_i386_esp(rl_ctx *c);
/** @brief Sets EAX, a wrapper's 32-bit result. */
RL_RUNTIME_API void tg_i386_set_eax(rl_ctx *c, uint32_t v);
/** @brief Sets EDX, the high half of a wrapper's 64-bit result. */
RL_RUNTIME_API void tg_i386_set_edx(rl_ctx *c, uint32_t v);
/** @brief Pushes the 80-bit value v (little-endian) on the x87 stack, a wrapper's float, double or long double result. */
RL_RUNTIME_API void tg_i386_push_x87(rl_ctx *c, const uint8_t v[10]);
/** @brief Pops the return address and pop more bytes (a callee-pop convention): what the lifted wrapper returns. */
RL_RUNTIME_API uint64_t tg_i386_return(rl_ctx *c, uint8_t *mem, uint32_t pop);
/**
 * @brief Calls the guest function fn with the n 32-bit stack slots slots
 * (pushed right to left, so slots[0] is at the lowest address) and a return
 * address below ESP, runs it until it returns, and restores ESP. Gives EAX,
 * and EDX in *edx when edx is not NULL.
 */
RL_RUNTIME_API uint32_t tg_i386_call_guest(rl_ctx *c, uint8_t *mem, uint32_t fn, const uint32_t *slots, unsigned n,
                                           uint32_t *edx);

/** @brief The return address tg_i386_call_guest pushes: no code lives there, so a return to it ends the call. */
#define RL_X86_CALL_SENTINEL 0xFFFFFFF0u

/**
 * @brief The guest layer's handlers of CPL 0 code's system instructions
 * (relift-cpu-x86's system set, X86::system()). A NULL handler, and every
 * handler of a guest layer that installs none, stops the guest with a
 * report naming the instruction.
 */
typedef struct rl_x86_sys_hooks {
    /** @brief IN and INS: the bits-wide (8, 16, 32) value of port. */
    uint32_t (*port_in)(rl_ctx *c, uint16_t port, unsigned bits);
    /** @brief OUT and OUTS: writes the low bits of value to port. */
    void (*port_out)(rl_ctx *c, uint16_t port, uint32_t value, unsigned bits);
    /** @brief RDMSR. */
    uint64_t (*rdmsr)(rl_ctx *c, uint32_t msr);
    /** @brief WRMSR. */
    void (*wrmsr)(rl_ctx *c, uint32_t msr, uint64_t value);
    /** @brief Every other system instruction, op one of RL_X86_SYS_* (relift/x86/abi.h). */
    uint64_t (*sys)(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, uint64_t b);
} rl_x86_sys_hooks;

/**
 * @brief Installs a filter every CPUID answer of lifted code goes through after the layer built it: the guest layer
 * gets the leaf, the subleaf, the register (0 EAX, 1 EBX, 2 ECX, 3 EDX) and the value, and returns the value to give.
 * A guest with a fixed CPU (the Xbox's Pentium III) answers as that CPU here. NULL removes the filter.
 */
RL_RUNTIME_API void rl_x86_set_cpuid_hook(uint32_t (*hook)(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value));

/** @brief Installs the guest layer's system instruction handlers (a copy); NULL removes them. */
RL_RUNTIME_API void rl_x86_set_sys_hooks(const rl_x86_sys_hooks *hooks);

#endif
