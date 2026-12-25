/**
 * @file relift/sh/abi.h
 * @brief Runtime ABI contract between relift-emitted C for SuperH (SH-2)
 * guest code and the relift C runtime: the register context, the guest
 * cycle clock (CPU clocks), dispatch, the interrupt model and the entries
 * lifted code calls.
 *
 * Every lifted translation unit for a SuperH guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_ABI_VERSION.
 *
 * Guest addresses that name lifted code (cpus/sh/src/lift): an instruction
 * at its 32-bit address; RL_SH_ENTRY_EXCEPTION plus a vector number is the
 * entry block of an exception the runtime raises (SR and ret stacked,
 * the mask kept), RL_SH_ENTRY_INTERRUPT plus a vector number the entry block
 * of an interrupt (the mask becomes level). Entry blocks sit above 4 GiB, so
 * a program registers its units over code windows (rl_units_register_windows)
 * and builds its lifted code with RL_CODE_WINDOWS defined. Guest memory is
 * big endian.
 */
#ifndef RELIFT_SH_ABI_H
#define RELIFT_SH_ABI_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The address of the entry blocks (cpus/sh ENTRY). */
#define RL_SH_ENTRY UINT64_C(0x100000000)
/** @brief The entry block of exception vector v: SR and ret stacked, the mask kept. */
#define RL_SH_ENTRY_EXCEPTION(v) (RL_SH_ENTRY | ((uint64_t)(v) & 0xFFu))
/** @brief The entry block of interrupt vector v: SR and ret stacked, the mask set to level. */
#define RL_SH_ENTRY_INTERRUPT(v) (RL_SH_ENTRY | 0x100u | ((uint64_t)(v) & 0xFFu))

/** @brief Vector numbers the CPU itself uses. */
#define RL_SH_VEC_POWER_ON_PC 0u
#define RL_SH_VEC_POWER_ON_SP 1u
#define RL_SH_VEC_MANUAL_PC 2u
#define RL_SH_VEC_MANUAL_SP 3u
#define RL_SH_VEC_ILLEGAL 4u
#define RL_SH_VEC_SLOT_ILLEGAL 6u
#define RL_SH_VEC_CPU_ADDRESS_ERROR 9u
#define RL_SH_VEC_DMA_ADDRESS_ERROR 10u
#define RL_SH_VEC_NMI 11u
#define RL_SH_VEC_USER_BREAK 12u

/** @brief SR bits as the CPU has them; sr holds M, Q, S and T, imask the mask (bits 7-4). */
#define RL_SH_SR_M 0x200u
#define RL_SH_SR_Q 0x100u
#define RL_SH_SR_S 0x002u
#define RL_SH_SR_T 0x001u
#define RL_SH_SR_FLAGS (RL_SH_SR_M | RL_SH_SR_Q | RL_SH_SR_S | RL_SH_SR_T)

/**
 * @brief The machine around the CPU, as the SH layer sees it. The guest layer
 * (or the SH7604 layer, rl_sh7604_bind) fills one in and gives it to
 * rl_sh_attach; it must outlive the thread. Every callback is optional.
 */
typedef struct rl_sh_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The scheduler line this CPU's interrupt request raises; routed to the CPU by rl_sh_attach. */
    uint32_t line;
    /**
     * @brief The interrupt acknowledge of level (1 to 15, or 16 for NMI): the vector number of the source
     * taken. NULL takes the auto-vector of an IRL level (64 + level / 2) and 11 for NMI.
     */
    uint32_t (*ack)(void *opaque, uint32_t level);
    /** @brief A longword read of guest memory at addr (the stacked PC after RTE). NULL reads mem directly. */
    uint32_t (*read32)(void *opaque, uint32_t addr);
} rl_sh_ints;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"), in the order of relift-cpu-sh's register slots
 * (cpus/sh/src/regs.rs) and named as the frontend's homes: r0-r15, sr (M, Q,
 * S and T at their SR bits), imask (SR bits 7-4), gbr, vbr, mach, macl, pr,
 * then ret and level, the inputs of an entry block (the address it stacks
 * and the mask it sets), which the runtime stores before it runs one.
 * pstate is 0 running, 1 sleeping. irq_level is the request the machine
 * asserts (rl_sh_irq) and nmi_edge a latched NMI not yet taken. A later
 * variant (SH-4) appends its state after ints; nothing before it moves.
 */
struct rl_ctx {
    /** @brief R0-R15; R15 is the stack pointer. */
    uint32_t r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14, r15;
    /** @brief SR without the mask: M, Q, S, T at their SR bits. */
    uint32_t sr;
    /** @brief The interrupt mask, SR bits 7-4, as 0 to 15. */
    uint8_t imask;
    /** @brief Reserved, zero. */
    uint8_t reserved0[3];
    /** @brief Global base register. */
    uint32_t gbr;
    /** @brief Vector base register. */
    uint32_t vbr;
    /** @brief Multiply-accumulate high. */
    uint32_t mach;
    /** @brief Multiply-accumulate low. */
    uint32_t macl;
    /** @brief Procedure register. */
    uint32_t pr;
    /** @brief The return address the next entry block stacks. */
    uint32_t ret;
    /** @brief The mask the next interrupt entry block sets. */
    uint8_t level;
    /** @brief 0 running, 1 sleeping (SLEEP). */
    uint8_t pstate;
    /** @brief A latched NMI not yet taken. */
    uint8_t nmi_edge;
    /** @brief The interrupt level the machine asserts (rl_sh_irq), 0 for none. */
    uint8_t irq_level;
    /** @brief Reserved, zero. */
    uint32_t reserved1;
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
    /** @brief Guest cycle clock in CPU clocks. */
    rl_time time;
    /** @brief The machine (rl_sh_attach), or NULL. */
    RL_PTR(const rl_sh_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, r0) == 0, "r0");
_Static_assert(offsetof(rl_ctx, r15) == 60, "r15");
_Static_assert(offsetof(rl_ctx, sr) == 64, "sr");
_Static_assert(offsetof(rl_ctx, imask) == 68, "imask");
_Static_assert(offsetof(rl_ctx, gbr) == 72, "gbr");
_Static_assert(offsetof(rl_ctx, vbr) == 76, "vbr");
_Static_assert(offsetof(rl_ctx, mach) == 80, "mach");
_Static_assert(offsetof(rl_ctx, macl) == 84, "macl");
_Static_assert(offsetof(rl_ctx, pr) == 88, "pr");
_Static_assert(offsetof(rl_ctx, ret) == 92, "ret");
_Static_assert(offsetof(rl_ctx, level) == 96, "level");
_Static_assert(offsetof(rl_ctx, pstate) == 97, "pstate");
_Static_assert(offsetof(rl_ctx, nmi_edge) == 98, "nmi_edge");
_Static_assert(offsetof(rl_ctx, irq_level) == 99, "irq_level");
_Static_assert(offsetof(rl_ctx, pc) == 104, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 112, "pend");
_Static_assert(offsetof(rl_ctx, time) == 168, "time");
_Static_assert(offsetof(rl_ctx, ints) == 184, "ints");
_Static_assert(sizeof(rl_ctx) == 192, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_SH_COMMON_OFFSET 112u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_SH_TIME_OFFSET 168u
/** @brief log2 of the dispatch granule: byte addresses, since entry blocks sit at odd ones. */
#define RL_SH_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_SH_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_SH_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_SH_COMMON_OFFSET, "common block size");

/** @brief Guest memory accessors the lifted code uses; it swaps them for the guest's big-endian accesses. */
#include <relift/memory_le.h>

/** @brief The SR of c. */
static inline uint32_t rl_sh_sr(const rl_ctx *c) { return (c->sr & RL_SH_SR_FLAGS) | (uint32_t)(c->imask & 15u) << 4; }
/** @brief Sets the SR of c. */
static inline void rl_sh_set_sr(rl_ctx *c, uint32_t sr)
{
    c->sr = sr & RL_SH_SR_FLAGS;
    c->imask = (uint8_t)(sr >> 4 & 15u);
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

/** @brief The guest executes an instruction the lifter cannot lift: reports it with the registers and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief SLEEP (the intrinsic sh_sleep), after its clocks: the CPU waits, its clock moving through the scheduler,
 * until an interrupt above c->imask (or an NMI) is pending; the sync point that ends the block takes it. The mask is
 * read from the context: every block that writes it ends in a sync point, which stores it. A SLEEP that nothing can
 * end stops the guest with a report.
 */
RL_RUNTIME_API void rl_sh_sleep(rl_ctx *c, uint8_t *mem);

#endif
