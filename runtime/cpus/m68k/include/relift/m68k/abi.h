/**
 * @file relift/m68k/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Motorola 68000
 * guest code and the relift C runtime: the register context, the guest
 * cycle clock (68000 clocks), dispatch, the interrupt model and the entries
 * lifted code calls.
 *
 * Every lifted translation unit for a 68000 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. The clock and the interrupt model are docs/abi.md
 * section 13. Any change to a type, layout, signature or constant here bumps
 * RL_ABI_VERSION.
 *
 * Guest addresses that name lifted code (cpus/m68k/src/lift): an
 * instruction at its 24-bit address; RL_M68K_ENTRY plus a vector number is
 * the entry block of that exception or interrupt (reset at RL_M68K_ENTRY,
 * autovector level n at RL_M68K_ENTRY + 24 + n); the block that takes
 * exception site k of the instruction at pc is RL_M68K_SITE(pc, k), and
 * site x of its exception template RL_M68K_XSITE(that, x). Guest memory is
 * big endian. A program with site or entry blocks registers its units over
 * code windows (rl_units_register_windows) and builds its lifted code with
 * RL_CODE_WINDOWS defined, so the dispatch table holds only the windows that
 * have code.
 */
#ifndef RELIFT_M68K_ABI_H
#define RELIFT_M68K_ABI_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The address of the entry blocks: this plus the vector number. */
#define RL_M68K_ENTRY 0x1000000u
/** @brief Vector of the first autovector, level n uses RL_M68K_AUTOVECTOR_BASE + n. */
#define RL_M68K_AUTOVECTOR_BASE 24u
/** @brief The vector argument of rl_m68k_irq for an autovectored interrupt. */
#define RL_M68K_AUTOVECTOR 0x100u
/** @brief Guard codes of exception sites: RL_M68K_GUARD_SITE + k, inside an exception template RL_M68K_GUARD_XSITE + x. */
#define RL_M68K_GUARD_SITE 0x100u
#define RL_M68K_GUARD_XSITE 0x200u
/** @brief The block that takes exception site k of the instruction at pc. */
#define RL_M68K_SITE(pc, k) (((uint64_t)(pc) & 0xFFFFFFu) | ((uint64_t)(k) + 2u) << 24)
/** @brief The block that takes site x of the exception template entered from block at. */
#define RL_M68K_XSITE(at, x) (((uint64_t)(at) & 0xFFFFFFFFu) | ((uint64_t)(x) + 1u) << 32)

/** @brief The scheduler line of interrupt level n (1 to 7) is RL_M68K_LINE(n). */
#define RL_M68K_LINE(n) ((uint32_t)(n) - 1u)

/** @brief SR bits as the CPU has them. */
#define RL_M68K_SR_T 0x8000u
#define RL_M68K_SR_S 0x2000u
#define RL_M68K_SR_X 0x0010u
#define RL_M68K_SR_N 0x0008u
#define RL_M68K_SR_Z 0x0004u
#define RL_M68K_SR_V 0x0002u
#define RL_M68K_SR_C 0x0001u

/**
 * @brief The machine around the CPU, as the 68000 layer sees it. The guest
 * layer fills one in and gives it to rl_m68k_attach; it must outlive the
 * thread. Every callback is optional.
 */
typedef struct rl_m68k_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The interrupt acknowledge cycle of level (1 to 7): the vector the device puts on the bus, or
     * RL_M68K_AUTOVECTOR. NULL takes the vector rl_m68k_irq was given.
     */
    uint32_t (*ack)(void *opaque, uint32_t level);
    /** @brief RESET asserts the reset line: the machine resets its devices. */
    void (*reset)(void *opaque);
    /**
     * @brief TAS's locked read-modify-write of the byte at addr: returns the byte read and writes it back with
     * bit 7 set unless the bus refuses the write. NULL does it on guest memory.
     */
    uint8_t (*tas)(void *opaque, uint32_t addr);
} rl_m68k_ints;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"), in the order of relift-cpu-m68k's register
 * slots (cpus/m68k/src/regs.rs). A7 is usp or isp by SR.S. sr holds T, S
 * and the condition codes at their SR bits, and ipl the interrupt mask
 * (SR bits 10-8), so the SR is rl_m68k_sr(c). cyc is the checker's clock
 * slot, unused by lifted code. pstate is 0 running, 1 stopped, 2 halted
 * (double bus fault). ret and level are the inputs of an entry block (the
 * address it stacks and the mask it sets), which the runtime stores
 * before it runs one.
 */
struct rl_ctx {
    /** @brief D0-D7. */
    uint32_t d0, d1, d2, d3, d4, d5, d6, d7;
    /** @brief A0-A6. */
    uint32_t a0, a1, a2, a3, a4, a5, a6;
    /** @brief The user stack pointer. */
    uint32_t usp;
    /** @brief The supervisor stack pointer. */
    uint32_t isp;
    /** @brief The checker's block clock; unused by lifted code. */
    uint32_t cyc;
    /** @brief The return address the next entry block stacks. */
    uint32_t ret;
    /** @brief SR without the mask: T, S, X, N, Z, V, C at their SR bits. */
    uint16_t sr;
    /** @brief The interrupt mask, SR bits 10-8. */
    uint8_t ipl;
    /** @brief The mask the next entry block sets. */
    uint8_t level;
    /** @brief 0 running, 1 stopped (STOP), 2 halted. */
    uint8_t pstate;
    /** @brief The interrupt level the machine asserts (rl_m68k_irq), 0 for none. */
    uint8_t irq_level;
    /** @brief A level 7 edge not yet taken. */
    uint8_t nmi_edge;
    /** @brief Reserved, zero. */
    uint8_t reserved0;
    /** @brief The vector rl_m68k_irq was given for irq_level. */
    uint32_t irq_vector;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t pc;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per guest address from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Guest cycle clock in 68000 clocks (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine (rl_m68k_attach), or NULL. */
    RL_PTR(const rl_m68k_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, d0) == 0, "d0");
_Static_assert(offsetof(rl_ctx, a0) == 32, "a0");
_Static_assert(offsetof(rl_ctx, usp) == 60, "usp");
_Static_assert(offsetof(rl_ctx, isp) == 64, "isp");
_Static_assert(offsetof(rl_ctx, ret) == 72, "ret");
_Static_assert(offsetof(rl_ctx, sr) == 76, "sr");
_Static_assert(offsetof(rl_ctx, ipl) == 78, "ipl");
_Static_assert(offsetof(rl_ctx, level) == 79, "level");
_Static_assert(offsetof(rl_ctx, pstate) == 80, "pstate");
_Static_assert(offsetof(rl_ctx, irq_vector) == 84, "irq_vector");
_Static_assert(offsetof(rl_ctx, pc) == 88, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 96, "pend");
_Static_assert(offsetof(rl_ctx, time) == 152, "time");
_Static_assert(offsetof(rl_ctx, ints) == 168, "ints");
_Static_assert(sizeof(rl_ctx) == 176, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_M68K_COMMON_OFFSET 96u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_M68K_TIME_OFFSET 152u
/** @brief log2 of the dispatch granule: byte addresses, since entry blocks sit at odd ones. */
#define RL_M68K_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_M68K_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_M68K_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_M68K_COMMON_OFFSET, "common block size");

/** @brief Guest memory accessors the lifted code uses; it swaps them for the guest's big-endian accesses. */
#include <relift/memory_le.h>

/** @brief The SR of c. */
static inline uint16_t rl_m68k_sr(const rl_ctx *c) { return (uint16_t)((c->sr & 0xA01Fu) | (c->ipl & 7u) << 8); }
/** @brief Sets the SR of c (the stack pointers are not swapped: c holds both). */
static inline void rl_m68k_set_sr(rl_ctx *c, uint16_t sr)
{
    c->sr = (uint16_t)(sr & 0xA01Fu);
    c->ipl = (uint8_t)(sr >> 8 & 7u);
}

/** @brief Dispatch miss handler. Reads the target from c->pc and stops with a report. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
#if defined(RL_CODE_WINDOWS)
    uint64_t i = rl_code_index(target) - c->disp_lo;
#else
    uint64_t i = target - c->disp_lo;
#endif
    rl_fn f = 0;
    if (i < c->disp_count) {
#if defined(RL_HOTLOAD)
        f = __atomic_load_n(&c->disp_table[i], __ATOMIC_ACQUIRE);
#else
        f = c->disp_table[i];
#endif
    }
    return f;
}

/** @brief Looks up the host function for guest address target; returns rl_dispatch_miss on a miss. */
static inline rl_fn rl_lookup(const rl_ctx *c, uint64_t target)
{
    rl_fn f = rl_find(c, target);
    return f ? f : rl_dispatch_miss;
}

/** @brief Indirect call: records the target for the miss handler and returns the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->pc and the transferring instruction's address in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/**
 * @brief Runs the block that takes an exception (its address in c->pc, set by rl_m68k_retake) as a nested call, as
 * rl_sync runs an interrupt entry: the block stacks the frame and goes to the handler, whose RTE returns here; then
 * goes on at the PC the RTE popped (the long below the supervisor stack pointer). A block the program does not
 * contain stops the guest with a report (rl_dispatch_miss). Has the lifted signature.
 */
RL_RUNTIME_API uint64_t rl_m68k_take(rl_ctx *c, uint8_t *mem);

/**
 * @brief The guard of exception site code (RL_M68K_GUARD_SITE + k or RL_M68K_GUARD_XSITE + x) in the block at pc
 * left the block with the context stored: records the block that takes the exception (RL_M68K_SITE or
 * RL_M68K_XSITE) in c->pc and returns rl_m68k_take, which the lifted function tail-calls.
 */
static inline rl_fn rl_m68k_retake(rl_ctx *c, uint64_t pc, uint32_t code)
{
    c->pc = code >= RL_M68K_GUARD_XSITE ? RL_M68K_XSITE(pc, code - RL_M68K_GUARD_XSITE)
                                        : RL_M68K_SITE(pc, code - RL_M68K_GUARD_SITE);
    return rl_m68k_take;
}

/** @brief The guest executes an instruction the lifter cannot lift: reports it with the registers and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief STOP, after its clocks, with the mask it set (the lifted code keeps SR in locals): the CPU waits, its clock
 * moving through the scheduler, until an interrupt above mask (or a level 7 edge) is pending; the sync point that
 * ends the block takes it. A STOP that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_m68k_stop(rl_ctx *c, uint8_t *mem, uint8_t mask);
/** @brief The address a block goes to when it leaves the CPU halted (a double bus fault); no code is there. */
#define RL_M68K_HALT (RL_M68K_ENTRY + 0x100u)
/** @brief The CPU halts (a fault while it stacked an address or bus error frame; a jump to RL_M68K_HALT): stops the guest with a report, since only a reset moves a halted 68000. Returns RL_PENDING. */
RL_RUNTIME_API int rl_m68k_halt(rl_ctx *c, uint8_t *mem);
/** @brief RESET's reset line: the machine's reset callback. */
RL_RUNTIME_API void rl_m68k_reset(rl_ctx *c, uint8_t *mem);
/** @brief TAS's locked read-modify-write of the byte at addr: the byte read. */
RL_RUNTIME_API uint8_t rl_m68k_tas(rl_ctx *c, uint8_t *mem, uint32_t addr);

#endif
