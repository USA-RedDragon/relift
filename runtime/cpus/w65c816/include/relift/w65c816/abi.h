/**
 * @file relift/w65c816/abi.h
 * @brief Runtime ABI contract between relift-emitted C for WDC 65C816 guest
 * code and the relift C runtime: the register context, the guest cycle clock
 * (CPU cycles), dispatch over block addresses that carry the processor mode,
 * the interrupt model and the entries lifted code calls.
 *
 * Every lifted translation unit for a 65C816 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. The clock and the interrupt model are docs/abi.md
 * section 13. Any change to a type, layout, signature or constant here bumps
 * RL_ABI_VERSION.
 *
 * A guest address that names lifted code is a block address
 * (cpus/w65c816/src/lift): the 24-bit address K:PC with the mode field above
 * it, RL_W65C816_MODE_SET plus E, M and X as bits 26, 25 and 24, so one
 * instruction has a block per template set it runs in. RL_W65C816_ENTRY plus
 * a mode field plus an RL_W65C816_ENTRY_* kind is an interrupt entry block.
 * A block address with no lifted block is a miss, reported with the address,
 * E, M and X; nothing is interpreted. The block addresses of one guest lie far
 * apart (the mode field and the entries), so a guest layer usually declares
 * its code as code windows (rl_dispatch_windows), and dispatch here takes
 * them into account.
 */
#ifndef RELIFT_W65C816_ABI_H
#define RELIFT_W65C816_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_w65c816_dispatch_miss
#define rl_dispatch_jump_miss rl_w65c816_dispatch_jump_miss
#define rl_undefined rl_w65c816_undefined
#define rl_trap rl_w65c816_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The position of the mode field in a block address. */
#define RL_W65C816_MODE_SHIFT 24u
/** @brief The mode field's bit that says the field names the template set. */
#define RL_W65C816_MODE_SET (8u << RL_W65C816_MODE_SHIFT)
/** @brief The address of the interrupt entry blocks: this plus a mode field plus an RL_W65C816_ENTRY_* kind. */
#define RL_W65C816_ENTRY (1u << 28)
/** @brief IRQ: pushes K (native mode), PC and P (B clear in emulation mode), sets I, clears D, through 0xFFEE or 0xFFFE. */
#define RL_W65C816_ENTRY_IRQ 0u
/** @brief NMI: the same through 0xFFEA or 0xFFFA. */
#define RL_W65C816_ENTRY_NMI 1u
/** @brief ABORT: the same through 0xFFE8 or 0xFFF8. */
#define RL_W65C816_ENTRY_ABORT 2u
/** @brief RESET: three stack reads in place of the pushes, emulation mode, D, DB and K cleared, through 0xFFFC. */
#define RL_W65C816_ENTRY_RESET 3u

/** @brief The bits E, M and X of a mode field (E bit 2, M bit 1, X bit 0) in emulation mode. */
#define RL_W65C816_EMULATION 7u

/** @brief The scheduler line of the IRQ input (level). */
#define RL_W65C816_LINE_IRQ 0u
/** @brief The scheduler line of the NMI input (edge triggered). */
#define RL_W65C816_LINE_NMI 1u
/** @brief The scheduler line of the ABORT input. */
#define RL_W65C816_LINE_ABORT 2u
/** @brief The scheduler line of the RESET input. */
#define RL_W65C816_LINE_RESET 3u
/** @brief Bit of rl_w65c816_ints.pending for the IRQ input being asserted. */
#define RL_W65C816_PEND_IRQ 1u
/** @brief Bit of rl_w65c816_ints.pending for a latched NMI edge. */
#define RL_W65C816_PEND_NMI 2u
/** @brief Bit of rl_w65c816_ints.pending for an ABORT the machine signalled. */
#define RL_W65C816_PEND_ABORT 4u
/** @brief Bit of rl_w65c816_ints.pending for the RESET input being asserted. */
#define RL_W65C816_PEND_RESET 8u

/** @brief rl_ctx.state: running. */
#define RL_W65C816_RUN 0u
/** @brief rl_ctx.state: WAI, waiting for an interrupt input. */
#define RL_W65C816_WAIT 1u
/** @brief rl_ctx.state: STP, the clock stopped until RESET. */
#define RL_W65C816_STOP 2u

/** @brief rl_w65c816_bus.cycle kind: a data cycle. */
#define RL_W65C816_CYCLE_DATA 0u
/** @brief rl_w65c816_bus.cycle kind: a vector pull. */
#define RL_W65C816_CYCLE_VECTOR 1u
/** @brief rl_w65c816_bus.cycle kind: a locked cycle of a read-modify-write. */
#define RL_W65C816_CYCLE_LOCKED 2u
/** @brief rl_w65c816_bus.cycle kind: the emulation-mode dummy write of a read-modify-write. */
#define RL_W65C816_CYCLE_DUMMY 3u

/**
 * @brief The machine's interrupt inputs, as the 65C816 layer sees them. The
 * guest layer fills one in and gives it to rl_w65c816_attach; it must
 * outlive the thread.
 */
typedef struct rl_w65c816_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The inputs that are asserted, as RL_W65C816_PEND_* bits: IRQ while the line is low (level, so it stays
     * set until the device releases it), NMI once a falling edge was latched, ABORT once signalled, RESET while held.
     */
    uint8_t (*pending)(void *opaque);
    /** @brief The CPU takes an input: for NMI, ABORT and RESET the machine clears it; for IRQ it may acknowledge. Optional. */
    void (*ack)(void *opaque, uint32_t pend_bit);
} rl_w65c816_ints;

/**
 * @brief What a machine sees of the bus cycles a block lifted with the
 * frontend's trace option reports (the intrinsics w65c816_idle and
 * w65c816_cycle). Both callbacks are optional.
 */
typedef struct rl_w65c816_bus {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief An internal cycle with addr on the bus, kind 2 when locked; on is 0 when the cycle was not taken. */
    void (*idle)(void *opaque, uint32_t on, uint32_t addr, uint32_t kind);
    /** @brief The next memory cycle is of kind (an RL_W65C816_CYCLE_*). */
    void (*cycle)(void *opaque, uint32_t kind);
} rl_w65c816_bus;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"). a to ret are relift-cpu-w65c816's register slots
 * in the order and widths of cpus/w65c816/src/regs.rs; the one-bit flags are
 * bytes holding 0 or 1, and P is rl_w65c816_p(c). ret is the slot the model
 * calls PC: the 24-bit address K:PC an interrupt entry returns to, which the
 * runtime stores before it runs one. K itself is part of every block address.
 * pc is the dispatch target, a block address.
 */
struct rl_ctx {
    /** @brief The accumulator C (A is its low byte, B its high byte). */
    uint16_t a;
    /** @brief Index X (the high byte is 0 while X is set). */
    uint16_t x;
    /** @brief Index Y. */
    uint16_t y;
    /** @brief Stack pointer (in page 1 in emulation mode). */
    uint16_t s;
    /** @brief Direct page register. */
    uint16_t d;
    /** @brief Data bank register. */
    uint8_t db;
    /** @brief N, bit 7 of P. */
    uint8_t fn;
    /** @brief V, bit 6. */
    uint8_t fv;
    /** @brief D, bit 3. */
    uint8_t fd;
    /** @brief I, bit 2: IRQ is masked while 1. */
    uint8_t fi;
    /** @brief Z, bit 1. */
    uint8_t fz;
    /** @brief C, bit 0. */
    uint8_t fc;
    /** @brief M, bit 5: 8-bit accumulator and memory while 1. */
    uint8_t fm;
    /** @brief X, bit 4: 8-bit index registers while 1. */
    uint8_t fx;
    /** @brief E: emulation mode while 1. */
    uint8_t fe;
    /** @brief The 24-bit address K:PC the next interrupt entry returns to (the model's PC slot). */
    uint32_t ret;
    /** @brief An RL_W65C816_RUN, WAIT or STOP. */
    uint8_t state;
    /** @brief Reserved, zero. */
    uint8_t reserved0[7];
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
    /** @brief Guest cycle clock in CPU cycles (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine's interrupt inputs (rl_w65c816_attach), or NULL. */
    RL_PTR(const rl_w65c816_ints *, ints);
    /** @brief The machine's bus cycle observers (rl_w65c816_set_bus), or NULL. */
    RL_PTR(const rl_w65c816_bus *, bus);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, x) == 2, "x");
_Static_assert(offsetof(rl_ctx, y) == 4, "y");
_Static_assert(offsetof(rl_ctx, s) == 6, "s");
_Static_assert(offsetof(rl_ctx, d) == 8, "d");
_Static_assert(offsetof(rl_ctx, db) == 10, "db");
_Static_assert(offsetof(rl_ctx, fn) == 11, "fn");
_Static_assert(offsetof(rl_ctx, fc) == 16, "fc");
_Static_assert(offsetof(rl_ctx, fm) == 17, "fm");
_Static_assert(offsetof(rl_ctx, fx) == 18, "fx");
_Static_assert(offsetof(rl_ctx, fe) == 19, "fe");
_Static_assert(offsetof(rl_ctx, ret) == 20, "ret");
_Static_assert(offsetof(rl_ctx, state) == 24, "state");
_Static_assert(offsetof(rl_ctx, pc) == 32, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 40, "pend");
_Static_assert(offsetof(rl_ctx, time) == 96, "time");
_Static_assert(offsetof(rl_ctx, ints) == 112, "ints");
_Static_assert(offsetof(rl_ctx, bus) == 120, "bus");
_Static_assert(sizeof(rl_ctx) == 128, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_W65C816_COMMON_OFFSET 40u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_W65C816_TIME_OFFSET 96u
/** @brief log2 of the dispatch granule: 65C816 instructions are byte aligned. */
#define RL_W65C816_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_W65C816_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_W65C816_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_W65C816_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_W65C816_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_W65C816_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_W65C816_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_W65C816_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the 16 MiB address space is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief E, M and X of c as the bits of a mode field. */
static inline uint32_t rl_w65c816_mode(const rl_ctx *c)
{
    return (uint32_t)((c->fe & 1u) << 2 | (c->fm & 1u) << 1 | (c->fx & 1u));
}

/** @brief The block address of the instruction at the 24-bit address addr in the mode of the bits mode. */
static inline uint64_t rl_w65c816_block(uint32_t addr, uint32_t mode)
{
    return (uint64_t)RL_W65C816_MODE_SET | (uint64_t)(mode & 7u) << RL_W65C816_MODE_SHIFT | (addr & 0xFFFFFFu);
}

/** @brief The block address of the interrupt entry kind in the mode of the bits mode. */
static inline uint64_t rl_w65c816_entry(uint32_t kind, uint32_t mode)
{
    return (uint64_t)RL_W65C816_ENTRY | rl_w65c816_block(kind & 3u, mode);
}

/** @brief P of c as PHP pushes it: N V M X D I Z C, with bits 5 and 4 (1 and B) set in emulation mode. */
static inline uint8_t rl_w65c816_p(const rl_ctx *c)
{
    uint8_t mx = c->fe ? 0x30u : (uint8_t)((c->fm & 1u) << 5 | (c->fx & 1u) << 4);
    return (uint8_t)((c->fn & 1u) << 7 | (c->fv & 1u) << 6 | mx | (c->fd & 1u) << 3 | (c->fi & 1u) << 2 |
                     (c->fz & 1u) << 1 | (c->fc & 1u));
}

/** @brief Sets the flags of c from p as PLP does: M and X stay 1 in emulation mode, and X set clears the high bytes of X and Y. */
static inline void rl_w65c816_set_p(rl_ctx *c, uint8_t p)
{
    c->fn = p >> 7 & 1u;
    c->fv = p >> 6 & 1u;
    c->fd = p >> 3 & 1u;
    c->fi = p >> 2 & 1u;
    c->fz = p >> 1 & 1u;
    c->fc = p & 1u;
    if (!c->fe) {
        c->fm = p >> 5 & 1u;
        c->fx = p >> 4 & 1u;
    }
    if (c->fx) {
        c->x &= 0xFFu;
        c->y &= 0xFFu;
    }
}

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief The dispatch index of block address target: the compact index under code windows, else the address. */
static inline uint64_t rl_w65c816_code_index(uint64_t target) { return rl_code_win ? rl_code_index(target) : target; }

/** @brief Looks up the host function for block address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t x = rl_w65c816_code_index(target);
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
 * @brief STP (intrinsic w65c816_stp; its block jumps to itself): stops the
 * clock until the RESET input, which the sync point after it then enters. A
 * STP that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_w65c816_stp(rl_ctx *c, uint8_t *mem);
/**
 * @brief WAI (intrinsic w65c816_wai): waits, advancing the clock through the
 * scheduler, until IRQ (masked or not), NMI, ABORT or RESET is asserted; the
 * block goes on to the next instruction and its sync point takes an
 * interrupt that I allows, so an IRQ with I set resumes without vectoring. A
 * WAI that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_w65c816_wai(rl_ctx *c, uint8_t *mem);
/** @brief An internal cycle under the trace option (intrinsic w65c816_idle): passed to the bus observer. */
RL_RUNTIME_API void rl_w65c816_idle(rl_ctx *c, uint8_t *mem, uint32_t on, uint32_t addr, uint32_t kind);
/** @brief The kind of the next memory cycle under the trace option (intrinsic w65c816_cycle): passed to the bus observer. */
RL_RUNTIME_API void rl_w65c816_cycle(rl_ctx *c, uint8_t *mem, uint32_t kind);

#endif
