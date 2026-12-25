/**
 * @file relift/m6809/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Motorola 6809
 * guest code (MC6809 and MC6809E, the CPU of the Tandy CoCo and Dragon, the
 * Williams boards and others) and the relift C runtime: the register context,
 * the guest cycle clock (CPU cycles), dispatch, the interrupt model and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for a 6809 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_M6809_ABI_VERSION.
 *
 * Bus accesses are IoLoad and IoStore operations of the lifted code: guest
 * memory is the 64 KiB window at mem, and an address the guest's I/O map
 * says is a device goes through rl_io_read and rl_io_write at the clock of
 * the access, which the lifted code has charged up to that cycle first. The
 * address map, banking and devices are the guest layer's.
 *
 * Guest addresses that name lifted code are 16-bit instruction addresses and
 * two synthetic ranges (cpus/m6809/src/lift): an instruction whose bus
 * cycles depend on a run-time condition has one block per outcome at the
 * address plus RL_M6809_HALF (true) or RL_M6809_OTHER (false), and
 * RL_M6809_ENTRY plus an RL_M6809_ENTRY_* is an interrupt entry block.
 */
#ifndef RELIFT_M6809_ABI_H
#define RELIFT_M6809_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_m6809_dispatch_miss
#define rl_dispatch_jump_miss rl_m6809_dispatch_jump_miss
#define rl_undefined rl_m6809_undefined
#define rl_trap rl_m6809_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_M6809_ABI_VERSION 1u

/** @brief Added to an instruction's address to name the block after a true decision, and the SYNC block after the wait. */
#define RL_M6809_HALF 0x10000u
/** @brief Added to an instruction's address to name the block after a false decision. */
#define RL_M6809_OTHER 0x20000u
/** @brief The address of the interrupt entry blocks: this plus an RL_M6809_ENTRY_* kind. */
#define RL_M6809_ENTRY 0x40000u
/** @brief IRQ: pushes every register, sets I, jumps through 0xFFF8. */
#define RL_M6809_ENTRY_IRQ 0u
/** @brief FIRQ: pushes PC and CC with E clear, sets I and F, jumps through 0xFFF6. */
#define RL_M6809_ENTRY_FIRQ 1u
/** @brief NMI: pushes every register, sets I and F, jumps through 0xFFFC. */
#define RL_M6809_ENTRY_NMI 2u
/** @brief RESET: clears DP, sets I and F, jumps through 0xFFFE. */
#define RL_M6809_ENTRY_RESET 3u
/** @brief The vector fetch after CWAI, through the vector address in the context's vec. */
#define RL_M6809_ENTRY_WAKE 4u

/** @brief The vector address of IRQ. */
#define RL_M6809_VEC_IRQ 0xFFF8u
/** @brief The vector address of FIRQ. */
#define RL_M6809_VEC_FIRQ 0xFFF6u
/** @brief The vector address of NMI. */
#define RL_M6809_VEC_NMI 0xFFFCu
/** @brief The vector address of RESET. */
#define RL_M6809_VEC_RESET 0xFFFEu

/** @brief The scheduler line of the IRQ input (level). */
#define RL_M6809_LINE_IRQ 0u
/** @brief The scheduler line of the FIRQ input (level). */
#define RL_M6809_LINE_FIRQ 1u
/** @brief The scheduler line of the NMI input (edge triggered). */
#define RL_M6809_LINE_NMI 2u
/** @brief The scheduler line of the RESET input. */
#define RL_M6809_LINE_RESET 3u
/** @brief Bit of rl_m6809_ints.pending for the IRQ input being asserted. */
#define RL_M6809_PEND_IRQ 1u
/** @brief Bit of rl_m6809_ints.pending for the FIRQ input being asserted. */
#define RL_M6809_PEND_FIRQ 2u
/** @brief Bit of rl_m6809_ints.pending for a latched NMI edge. */
#define RL_M6809_PEND_NMI 4u
/** @brief Bit of rl_m6809_ints.pending for the RESET input being asserted. */
#define RL_M6809_PEND_RESET 8u

/** @brief rl_ctx.state: running. */
#define RL_M6809_RUN 0u
/** @brief rl_ctx.state: waiting in SYNC for any interrupt line. */
#define RL_M6809_SYNCING 1u
/** @brief rl_ctx.state: waiting in CWAI for an interrupt the registers pushed allow. */
#define RL_M6809_CWAITING 2u

/**
 * @brief The machine's interrupt inputs, as the 6809 layer sees them. The
 * guest layer fills one in and gives it to rl_m6809_attach; it must outlive
 * the thread.
 */
typedef struct rl_m6809_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The inputs that are asserted, as RL_M6809_PEND_* bits: IRQ and FIRQ while the line is low (level, so
     * it stays set until the device releases it), NMI once a falling edge was latched, RESET while it is held.
     */
    uint8_t (*pending)(void *opaque);
    /** @brief The CPU takes an input: for RL_M6809_PEND_NMI and RESET the machine clears it; for IRQ and FIRQ it may acknowledge. Optional. */
    void (*ack)(void *opaque, uint32_t pend_bit);
} rl_m6809_ints;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"). a to vec are relift-cpu-m6809's register slots
 * in the order and widths of cpus/m6809/src/regs.rs; the one-bit flags are
 * bytes holding 0 or 1, and CC is rl_m6809_cc(c). pc is the slot the model
 * calls PC: the address an interrupt entry returns to, which the runtime
 * stores before it runs one. vec is the vector address CWAI left for the
 * wake entry. target is the dispatch target, wide enough for the synthetic
 * addresses.
 */
struct rl_ctx {
    /** @brief Accumulator A. */
    uint8_t a;
    /** @brief Accumulator B (D is A:B). */
    uint8_t b;
    /** @brief Direct page register. */
    uint8_t dp;
    /** @brief E, bit 7 of CC: the whole state was pushed. */
    uint8_t fe;
    /** @brief F, bit 6: FIRQ is masked while 1. */
    uint8_t ff;
    /** @brief H, bit 5. */
    uint8_t fh;
    /** @brief I, bit 4: IRQ is masked while 1. */
    uint8_t fi;
    /** @brief N, bit 3. */
    uint8_t fn;
    /** @brief Z, bit 2. */
    uint8_t fz;
    /** @brief V, bit 1. */
    uint8_t fv;
    /** @brief C, bit 0. */
    uint8_t fc;
    /** @brief Reserved, zero. */
    uint8_t reserved0;
    /** @brief Index X. */
    uint16_t x;
    /** @brief Index Y. */
    uint16_t y;
    /** @brief User stack pointer. */
    uint16_t u;
    /** @brief System stack pointer. */
    uint16_t s;
    /** @brief The address the next interrupt entry returns to (the model's PC slot). */
    uint16_t pc;
    /** @brief The vector address CWAI took, for the wake entry. */
    uint16_t vec;
    /** @brief An RL_M6809_RUN, SYNCING or CWAITING. */
    uint8_t state;
    /** @brief Reserved, zero. */
    uint8_t reserved1[7];
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t target;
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
    /** @brief Guest cycle clock in CPU cycles (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine's interrupt inputs (rl_m6809_attach), or NULL. */
    RL_PTR(const rl_m6809_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, b) == 1, "b");
_Static_assert(offsetof(rl_ctx, dp) == 2, "dp");
_Static_assert(offsetof(rl_ctx, fe) == 3, "fe");
_Static_assert(offsetof(rl_ctx, ff) == 4, "ff");
_Static_assert(offsetof(rl_ctx, fh) == 5, "fh");
_Static_assert(offsetof(rl_ctx, fi) == 6, "fi");
_Static_assert(offsetof(rl_ctx, fn) == 7, "fn");
_Static_assert(offsetof(rl_ctx, fz) == 8, "fz");
_Static_assert(offsetof(rl_ctx, fv) == 9, "fv");
_Static_assert(offsetof(rl_ctx, fc) == 10, "fc");
_Static_assert(offsetof(rl_ctx, x) == 12, "x");
_Static_assert(offsetof(rl_ctx, y) == 14, "y");
_Static_assert(offsetof(rl_ctx, u) == 16, "u");
_Static_assert(offsetof(rl_ctx, s) == 18, "s");
_Static_assert(offsetof(rl_ctx, pc) == 20, "pc");
_Static_assert(offsetof(rl_ctx, vec) == 22, "vec");
_Static_assert(offsetof(rl_ctx, state) == 24, "state");
_Static_assert(offsetof(rl_ctx, target) == 32, "target");
_Static_assert(offsetof(rl_ctx, pend) == 40, "pend");
_Static_assert(offsetof(rl_ctx, time) == 96, "time");
_Static_assert(offsetof(rl_ctx, ints) == 112, "ints");
_Static_assert(sizeof(rl_ctx) == 120, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_M6809_COMMON_OFFSET 40u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_M6809_TIME_OFFSET 96u
/** @brief log2 of the dispatch granule: 6809 instructions are byte aligned. */
#define RL_M6809_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_M6809_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_M6809_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_M6809_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_M6809_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_M6809_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_M6809_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_M6809_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the guest's 64 KiB window is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief CC of c: E F H I N Z V C in bits 7 to 0. */
static inline uint8_t rl_m6809_cc(const rl_ctx *c)
{
    return (uint8_t)((c->fe & 1u) << 7 | (c->ff & 1u) << 6 | (c->fh & 1u) << 5 | (c->fi & 1u) << 4 | (c->fn & 1u) << 3 |
                     (c->fz & 1u) << 2 | (c->fv & 1u) << 1 | (c->fc & 1u));
}

/** @brief Sets the flags of c from cc. */
static inline void rl_m6809_set_cc(rl_ctx *c, uint8_t cc)
{
    c->fe = cc >> 7 & 1u;
    c->ff = cc >> 6 & 1u;
    c->fh = cc >> 5 & 1u;
    c->fi = cc >> 4 & 1u;
    c->fn = cc >> 3 & 1u;
    c->fz = cc >> 2 & 1u;
    c->fv = cc >> 1 & 1u;
    c->fc = cc & 1u;
}

/** @brief Dispatch miss handler. Reads the target from c->target. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = target - c->disp_lo;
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
    c->target = target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->target = target;
    return rl_find(c, target);
}

/**
 * @brief The miss path of RL_JUMP: the target is in c->target and the guest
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
 * @brief CWAI (intrinsic m6809_wait_cwai), after the registers are pushed
 * and the masks ANDed into CC: waits, advancing the clock through the
 * scheduler, until RESET, NMI, or an IRQ or FIRQ that I and F allow is
 * asserted, takes that input (the ack callback) and returns the address of
 * its vector for the wake entry. RESET also clears DP. A CWAI that nothing
 * can end stops the guest with a report and returns the RESET vector.
 */
RL_RUNTIME_API uint16_t rl_m6809_wait_cwai(rl_ctx *c, uint8_t *mem);
/**
 * @brief SYNC (intrinsic m6809_wait_sync): waits, advancing the clock through
 * the scheduler, until any interrupt input (masked or not) is asserted; the
 * block goes on to its last cycle and its sync point takes an interrupt that
 * I and F allow, while a masked one is left pending and execution continues.
 * A SYNC that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_m6809_wait_sync(rl_ctx *c, uint8_t *mem);

#endif
