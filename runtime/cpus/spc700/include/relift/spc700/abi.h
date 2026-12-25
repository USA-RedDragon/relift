/**
 * @file relift/spc700/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Sony SPC700 guest
 * code and the relift C runtime: the register context, the guest cycle clock
 * (CPU cycles), dispatch over 16-bit block addresses, the RESET, SLEEP and
 * STOP model and the entries lifted code calls.
 *
 * Every lifted translation unit for an SPC700 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. The clock is docs/abi.md section 13. Any change to a
 * type, layout, signature or constant here bumps RL_ABI_VERSION.
 *
 * A guest address that names lifted code is a block address: the 16-bit
 * address of its instruction (cpus/spc700/src/lift). A block address with no
 * lifted block is a miss, reported with the address; nothing is interpreted.
 *
 * The clock counts SPC700 CPU cycles, the frontend's tick unit: one cycle is
 * one bus cycle of the core, 1.024 MHz on the SNES, where the S-SMP's
 * 2.048 MHz clock gives each CPU cycle two clocks. A guest layer sets the
 * ratio of its scheduler CPU to the ticks one CPU cycle takes.
 *
 * The SNES wires no IRQ or NMI into the SPC700, so this layer has no
 * interrupt entries. BRK is an ordinary lifted instruction (it pushes PC and
 * PSW and goes through the vector at 0xFFDE), and so is RETI. What the layer
 * does model is RESET, which a guest layer raises on a scheduler line and
 * which enters at the address the guest's binding gives (the reset vector
 * lies in the boot ROM area, which belongs to the guest), and an optional
 * wake line that ends SLEEP.
 */
#ifndef RELIFT_SPC700_ABI_H
#define RELIFT_SPC700_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_spc700_dispatch_miss
#define rl_dispatch_jump_miss rl_spc700_dispatch_jump_miss
#define rl_undefined rl_spc700_undefined
#define rl_trap rl_spc700_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The CPU cycles of one second on the SNES (1.024 MHz). */
#define RL_SPC700_CYCLE_HZ 1024000u
/** @brief The CPU cycles of one round of the SLEEP and STOP halt loop (a read of the byte after the opcode and an internal cycle). */
#define RL_SPC700_HALT_ROUND 2u
/** @brief The vector BRK goes through. */
#define RL_SPC700_BRK_VECTOR 0xFFDEu

/** @brief rl_spc700_binding.line_reset or line_wake when the machine has no such line. */
#define RL_SPC700_NO_LINE UINT32_MAX

/** @brief rl_ctx.state: running. */
#define RL_SPC700_RUN 0u
/** @brief rl_ctx.state: SLEEP, halted until the wake line or RESET. */
#define RL_SPC700_SLEEP 1u
/** @brief rl_ctx.state: STOP, halted until RESET. */
#define RL_SPC700_STOP 2u

/**
 * @brief How a guest layer binds the SPC700 to its machine: the scheduler
 * lines of RESET and of the wake input, and where RESET enters. The guest
 * layer fills one in and gives it to rl_spc700_attach; it must outlive the
 * thread.
 */
typedef struct rl_spc700_binding {
    /** @brief Passed to reset. */
    void *opaque;
    /** @brief The scheduler line of the RESET input, or RL_SPC700_NO_LINE. */
    uint32_t line_reset;
    /** @brief The scheduler line that wakes the CPU from SLEEP, or RL_SPC700_NO_LINE (the SNES has none). */
    uint32_t line_wake;
    /** @brief Where RESET enters when reset is NULL. */
    uint16_t reset_pc;
    /** @brief Reserved, zero. */
    uint16_t reserved0[3];
    /**
     * @brief Optional: the CPU takes RESET. Sets the registers the reset
     * leaves (a guest layer's boot ROM replacement does its work here) and
     * returns the address RESET enters at.
     */
    uint16_t (*reset)(void *opaque, rl_ctx *c);
} rl_spc700_binding;

/**
 * @brief What a machine sees of the internal cycles a block lifted with the
 * frontend's trace option reports (the intrinsic spc700_idle). The callback
 * is optional.
 */
typedef struct rl_spc700_bus {
    /** @brief Passed to the callback. */
    void *opaque;
    /** @brief An internal cycle; on is 0 when the cycle was not taken. */
    void (*idle)(void *opaque, uint32_t on);
} rl_spc700_bus;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"). a to fc are relift-cpu-spc700's register slots
 * in the order and widths of cpus/spc700/src/regs.rs; the one-bit flags are
 * bytes holding 0 or 1, and PSW is rl_spc700_psw(c). The model has no PC
 * slot: a block's address is its instruction's. pc is the dispatch target,
 * a block address.
 */
struct rl_ctx {
    /** @brief The accumulator (the low byte of YA). */
    uint8_t a;
    /** @brief Index X. */
    uint8_t x;
    /** @brief Index Y (the high byte of YA). */
    uint8_t y;
    /** @brief Stack pointer, in page 1. */
    uint8_t sp;
    /** @brief N, bit 7 of PSW. */
    uint8_t fn;
    /** @brief V, bit 6. */
    uint8_t fv;
    /** @brief P, bit 5: the direct page is 0x01xx while 1. */
    uint8_t fp;
    /** @brief B, bit 4. */
    uint8_t fb;
    /** @brief H, bit 3. */
    uint8_t fh;
    /** @brief I, bit 2. */
    uint8_t fi;
    /** @brief Z, bit 1. */
    uint8_t fz;
    /** @brief C, bit 0. */
    uint8_t fc;
    /** @brief An RL_SPC700_RUN, SLEEP or STOP. */
    uint8_t state;
    /** @brief Reserved, zero. */
    uint8_t reserved0[3];
    /** @brief Target block address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t pc;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per dispatch index from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest dispatch index covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Guest cycle clock in SPC700 CPU cycles (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine binding (rl_spc700_attach), or NULL. */
    RL_PTR(const rl_spc700_binding *, binding);
    /** @brief The machine's internal cycle observer (rl_spc700_set_bus), or NULL. */
    RL_PTR(const rl_spc700_bus *, bus);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, x) == 1, "x");
_Static_assert(offsetof(rl_ctx, y) == 2, "y");
_Static_assert(offsetof(rl_ctx, sp) == 3, "sp");
_Static_assert(offsetof(rl_ctx, fn) == 4, "fn");
_Static_assert(offsetof(rl_ctx, fv) == 5, "fv");
_Static_assert(offsetof(rl_ctx, fp) == 6, "fp");
_Static_assert(offsetof(rl_ctx, fb) == 7, "fb");
_Static_assert(offsetof(rl_ctx, fh) == 8, "fh");
_Static_assert(offsetof(rl_ctx, fi) == 9, "fi");
_Static_assert(offsetof(rl_ctx, fz) == 10, "fz");
_Static_assert(offsetof(rl_ctx, fc) == 11, "fc");
_Static_assert(offsetof(rl_ctx, state) == 12, "state");
_Static_assert(offsetof(rl_ctx, pc) == 16, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 24, "pend");
_Static_assert(offsetof(rl_ctx, time) == 80, "time");
_Static_assert(offsetof(rl_ctx, binding) == 96, "binding");
_Static_assert(offsetof(rl_ctx, bus) == 104, "bus");
_Static_assert(sizeof(rl_ctx) == 112, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_SPC700_COMMON_OFFSET 24u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_SPC700_TIME_OFFSET 80u
/** @brief log2 of the dispatch granule: SPC700 instructions are byte aligned. */
#define RL_SPC700_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_SPC700_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_SPC700_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_SPC700_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_SPC700_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_SPC700_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_SPC700_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_SPC700_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the 64 KiB address space is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief PSW of c as PUSH PSW pushes it: N V P B H I Z C. */
static inline uint8_t rl_spc700_psw(const rl_ctx *c)
{
    return (uint8_t)((c->fn & 1u) << 7 | (c->fv & 1u) << 6 | (c->fp & 1u) << 5 | (c->fb & 1u) << 4 |
                     (c->fh & 1u) << 3 | (c->fi & 1u) << 2 | (c->fz & 1u) << 1 | (c->fc & 1u));
}

/** @brief Sets the flags of c from psw as POP PSW does. */
static inline void rl_spc700_set_psw(rl_ctx *c, uint8_t psw)
{
    c->fn = psw >> 7 & 1u;
    c->fv = psw >> 6 & 1u;
    c->fp = psw >> 5 & 1u;
    c->fb = psw >> 4 & 1u;
    c->fh = psw >> 3 & 1u;
    c->fi = psw >> 2 & 1u;
    c->fz = psw >> 1 & 1u;
    c->fc = psw & 1u;
}

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief The dispatch index of block address target: the compact index under code windows, else the address. */
static inline uint64_t rl_spc700_code_index(uint64_t target) { return rl_code_win ? rl_code_index(target) : target; }

/** @brief Looks up the host function for block address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t x = rl_spc700_code_index(target);
    if (RL_UNLIKELY(x == UINT64_MAX || x < c->disp_lo))
        return 0;
    uint64_t i = x - c->disp_lo;
    if (RL_UNLIKELY(i >= c->disp_count))
        return 0;
#if defined(RL_HOTLOAD)
    return __atomic_load_n(&c->disp_table[i], __ATOMIC_ACQUIRE);
#else
    return c->disp_table[i];
#endif
}

/** @brief Looks up the host function for block address target; returns rl_dispatch_miss on a miss. */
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

/**
 * @brief The miss path of RL_JUMP: the target is in c->pc and the guest
 * address of the transferring instruction in c->pend.pc. Has the lifted
 * signature so the miss stays a tail call.
 */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/**
 * @brief The guest executes an instruction the lifter cannot lift: reports
 * it with the registers and stops the guest. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief SLEEP at pc (intrinsic spc700_sleep, after the block ran the first
 * halt round): halts through the scheduler until the wake line or RESET is
 * raised, the clock moving in whole halt rounds; the block then goes on to
 * the next instruction, and its sync point enters RESET. A SLEEP that
 * nothing can end (on the SNES nothing wakes the CPU) is a halt, not a
 * crash: it writes a stop report of kind "halted" naming pc and ends the
 * thread (RL_PEND_EXIT_THREAD).
 */
RL_RUNTIME_API void rl_spc700_sleep(rl_ctx *c, uint8_t *mem, uint16_t pc);
/**
 * @brief STOP at pc (intrinsic spc700_stop): halts until RESET, which the
 * sync point after it enters; the wake line does not end it. A STOP that
 * nothing can reset is a halt reported as SLEEP's is.
 */
RL_RUNTIME_API void rl_spc700_stop(rl_ctx *c, uint8_t *mem, uint16_t pc);
/** @brief An internal cycle under the trace option (intrinsic spc700_idle): passed to the bus observer. */
RL_RUNTIME_API void rl_spc700_idle(rl_ctx *c, uint8_t *mem, uint32_t on);

#endif
