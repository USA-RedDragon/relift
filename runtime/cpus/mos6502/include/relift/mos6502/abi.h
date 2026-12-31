/**
 * @file relift/mos6502/abi.h
 * @brief Runtime ABI contract between relift-emitted C for 6502 family guest
 * code (NMOS 6502 and 6507, 65SC02, Synertek, Rockwell and WDC 65C02, the
 * HuC6280's registers) and the relift C runtime: the register context, the
 * guest cycle clock (CPU cycles), dispatch, the interrupt model and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for a 6502 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. The clock and the interrupt model are docs/abi.md
 * section 13. Any change to a type, layout, signature or constant here bumps
 * RL_ABI_VERSION.
 *
 * Guest addresses that name lifted code are 16-bit instruction addresses
 * and two synthetic ranges (cpus/mos6502/src/lift): an instruction whose bus
 * cycles depend on a run-time condition has one block per path through its
 * decisions at the address plus a multiple of RL_MOS6502_HALF, and
 * RL_MOS6502_ENTRY plus an RL_MOS6502_ENTRY_* is an interrupt entry block.
 */
#ifndef RELIFT_MOS6502_ABI_H
#define RELIFT_MOS6502_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_mos6502_dispatch_miss
#define rl_dispatch_jump_miss rl_mos6502_dispatch_jump_miss
#define rl_undefined rl_mos6502_undefined
#define rl_trap rl_mos6502_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Added to an instruction's address (times the path code) to name the blocks of its decision paths. */
#define RL_MOS6502_HALF 0x10000u
/** @brief The address of the interrupt entry blocks: this plus an RL_MOS6502_ENTRY_* kind. */
#define RL_MOS6502_ENTRY 0x1000000u
/** @brief IRQ: pushes the return address and P with B clear, sets I, jumps through 0xFFFE. */
#define RL_MOS6502_ENTRY_IRQ 0u
/** @brief NMI: the same through 0xFFFA. */
#define RL_MOS6502_ENTRY_NMI 1u
/** @brief RESET: three stack reads in place of the pushes, sets I, jumps through 0xFFFC. */
#define RL_MOS6502_ENTRY_RESET 2u
/** @brief HuC6280 TIMER: as IRQ through 0xFFFA. On the HuC6280 IRQ is IRQ1 (0xFFF8), NMI goes through 0xFFFC and RESET through 0xFFFE. */
#define RL_MOS6502_ENTRY_TIMER 3u
/** @brief HuC6280 IRQ2: as IRQ through 0xFFF6, the vector BRK shares. */
#define RL_MOS6502_ENTRY_IRQ2 4u

/** @brief The scheduler line of the IRQ input (level). */
#define RL_MOS6502_LINE_IRQ 0u
/** @brief The scheduler line of the NMI input (edge triggered). */
#define RL_MOS6502_LINE_NMI 1u
/** @brief The scheduler line of the RESET input. */
#define RL_MOS6502_LINE_RESET 2u
/** @brief HuC6280: the scheduler line of the timer interrupt (level). */
#define RL_MOS6502_LINE_TIMER 3u
/** @brief HuC6280: the scheduler line of the IRQ2 input (level). */
#define RL_MOS6502_LINE_IRQ2 4u
/** @brief Bit of rl_mos6502_ints.pending for the IRQ input being asserted. */
#define RL_MOS6502_PEND_IRQ 1u
/** @brief Bit of rl_mos6502_ints.pending for a latched NMI edge. */
#define RL_MOS6502_PEND_NMI 2u
/** @brief Bit of rl_mos6502_ints.pending for the RESET input being asserted. */
#define RL_MOS6502_PEND_RESET 4u
/** @brief HuC6280: bit of rl_mos6502_ints.pending for the timer interrupt (after the guest's interrupt disable register). */
#define RL_MOS6502_PEND_TIMER 8u
/** @brief HuC6280: bit of rl_mos6502_ints.pending for IRQ2 (after the guest's interrupt disable register). */
#define RL_MOS6502_PEND_IRQ2 16u

/** @brief HuC6280: master clocks per CPU cycle after CSH (7.16 MHz). */
#define RL_HUC6280_CLOCKS_FAST 3u
/** @brief HuC6280: master clocks per CPU cycle after CSL (1.79 MHz). */
#define RL_HUC6280_CLOCKS_SLOW 12u

/** @brief rl_ctx.state: running. */
#define RL_MOS6502_RUN 0u
/** @brief rl_ctx.state: WDC WAI, waiting for an interrupt input. */
#define RL_MOS6502_WAIT 1u
/** @brief rl_ctx.state: WDC STP, the clock stopped until RESET. */
#define RL_MOS6502_STOP 2u
/** @brief rl_ctx.state: a JAM opcode stopped the CPU; the next sync point reports it. */
#define RL_MOS6502_JAMMED 3u

/**
 * @brief The machine's interrupt inputs, as the 6502 layer sees them. The
 * guest layer fills one in and gives it to rl_mos6502_attach; it must
 * outlive the thread.
 */
typedef struct rl_mos6502_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The inputs that are asserted, as RL_MOS6502_PEND_* bits: IRQ while the line is low (level, so it stays
     * set until the device releases it), NMI once a falling edge was latched, RESET while it is held.
     */
    uint8_t (*pending)(void *opaque);
    /** @brief The CPU takes an input: for RL_MOS6502_PEND_NMI and RESET the machine clears it; for IRQ it may acknowledge. Optional. */
    void (*ack)(void *opaque, uint32_t pend_bit);
} rl_mos6502_ints;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"). a to mpr7 are relift-cpu-mos6502's register
 * slots in the order and widths of cpus/mos6502/src/regs.rs; the one-bit
 * flags are bytes holding 0 or 1, and P is rl_mos6502_p(c). ret is the slot
 * the model calls PC: the address an interrupt entry returns to, which the
 * runtime stores before it runs one. pc is the dispatch target, wide enough
 * for the synthetic addresses.
 */
struct rl_ctx {
    /** @brief Accumulator. */
    uint8_t a;
    /** @brief Index X. */
    uint8_t x;
    /** @brief Index Y. */
    uint8_t y;
    /** @brief Stack pointer (page 1). */
    uint8_t s;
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
    /** @brief The model's address latch. */
    uint16_t ea;
    /** @brief The address the next interrupt entry returns to (the model's PC slot). */
    uint16_t ret;
    /** @brief The model's data latch. */
    uint8_t dl;
    /** @brief HuC6280: the T flag, bit 5 of P there. */
    uint8_t ft;
    /** @brief HuC6280: the clock speed, 0 slow, 1 fast. */
    uint8_t spd;
    /** @brief HuC6280: MPR0 to MPR7. */
    uint8_t mpr0, mpr1, mpr2, mpr3, mpr4, mpr5, mpr6, mpr7;
    /** @brief An RL_MOS6502_RUN, WAIT, STOP or JAMMED. */
    uint8_t state;
    /** @brief The I flag the next interrupt poll sees, set by rl_mos6502_poll: 0 none (it sees fi), 2 or 3 for I 0 or 1. */
    uint8_t ipoll;
    /** @brief Number of outstanding lifted host calls, owned by the CPU, not guest state. */
    uint8_t host_depth;
    /** @brief Dispatch interrupt vectors without nesting during lifted sync. */
    uint8_t lifted_sync;
    /** @brief Reserved, zero. */
    uint8_t reserved0[3];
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
    /** @brief Guest cycle clock in CPU cycles (docs/abi.md section 13). */
    rl_time time;
    /** @brief The machine's interrupt inputs (rl_mos6502_attach), or NULL. */
    RL_PTR(const rl_mos6502_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, s) == 3, "s");
_Static_assert(offsetof(rl_ctx, fn) == 4, "fn");
_Static_assert(offsetof(rl_ctx, fc) == 9, "fc");
_Static_assert(offsetof(rl_ctx, ea) == 10, "ea");
_Static_assert(offsetof(rl_ctx, ret) == 12, "ret");
_Static_assert(offsetof(rl_ctx, dl) == 14, "dl");
_Static_assert(offsetof(rl_ctx, ft) == 15, "ft");
_Static_assert(offsetof(rl_ctx, spd) == 16, "spd");
_Static_assert(offsetof(rl_ctx, mpr0) == 17, "mpr0");
_Static_assert(offsetof(rl_ctx, mpr7) == 24, "mpr7");
_Static_assert(offsetof(rl_ctx, state) == 25, "state");
_Static_assert(offsetof(rl_ctx, ipoll) == 26, "ipoll");
_Static_assert(offsetof(rl_ctx, host_depth) == 27, "host_depth");
_Static_assert(offsetof(rl_ctx, lifted_sync) == 28, "lifted_sync");
_Static_assert(offsetof(rl_ctx, reserved0) == 29, "reserved0");
_Static_assert(offsetof(rl_ctx, pc) == 32, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 40, "pend");
_Static_assert(offsetof(rl_ctx, time) == 96, "time");
_Static_assert(offsetof(rl_ctx, ints) == 112, "ints");
_Static_assert(sizeof(rl_ctx) == 120, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_MOS6502_COMMON_OFFSET 40u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_MOS6502_TIME_OFFSET 96u
/** @brief log2 of the dispatch granule: 6502 instructions are byte aligned. */
#define RL_MOS6502_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_MOS6502_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_MOS6502_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_MOS6502_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_MOS6502_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_MOS6502_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_MOS6502_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_MOS6502_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the guest's 64 KiB window is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief Continue at a guest address after unwinding every host frame. */
static inline int rl_mos6502_redirect(rl_ctx *c, uint64_t pc)
{
    c->pc = pc;
    c->pend.kind = RL_PEND_REDIRECT;
    c->pend.pc = pc;
    c->pend.sp = RL_SP_NONE;
    c->pend.code = 0;
    return RL_PENDING;
}

/** @brief Limit speculative host frames even if the guest repeatedly discards its return word. */
static inline int rl_mos6502_enter(rl_ctx *c, uint64_t target)
{
    if (RL_UNLIKELY(c->host_depth >= 64))
        return rl_mos6502_redirect(c, target);
    c->host_depth++;
    return RL_OK;
}

/** @brief A return at the outer dispatch level still has a real guest target. */
static inline int rl_mos6502_return(rl_ctx *c, uint64_t target)
{
    if (RL_UNLIKELY(!c->host_depth))
        return rl_mos6502_redirect(c, target);
    c->pc = target;
    return RL_OK;
}

/** @brief Pop exactly one host frame, preserving pending exits even when the PC matches. */
static inline int rl_mos6502_leave(rl_ctx *c, uint64_t result, uint64_t expected)
{
    c->host_depth--;
    if (RL_UNLIKELY(result != RL_OK))
        return RL_PENDING;
    if (RL_UNLIKELY(c->pc != expected))
        return rl_mos6502_redirect(c, c->pc);
    return RL_OK;
}

/** @brief Lifted interrupt handlers can abandon the interrupted stack. Request
 * dispatch from the run loop rather than opening a nested scheduler frame. */
static inline int rl_mos6502_sync(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    c->lifted_sync = 1;
    int result = rl_sync(c, mem, next);
    c->lifted_sync = 0;
    return result;
}

/** @brief P of c as the CPU pushes it for PHP and BRK (bit 5 and B set). */
static inline uint8_t rl_mos6502_p(const rl_ctx *c)
{
    return (uint8_t)((c->fn & 1u) << 7 | (c->fv & 1u) << 6 | 0x30u | (c->fd & 1u) << 3 | (c->fi & 1u) << 2 |
                     (c->fz & 1u) << 1 | (c->fc & 1u));
}

/** @brief Sets the flags of c from p (B and bit 5 do not exist in the CPU). */
static inline void rl_mos6502_set_p(rl_ctx *c, uint8_t p)
{
    c->fn = p >> 7 & 1u;
    c->fv = p >> 6 & 1u;
    c->fd = p >> 3 & 1u;
    c->fi = p >> 2 & 1u;
    c->fz = p >> 1 & 1u;
    c->fc = p & 1u;
}

/**
 * @brief HuC6280: the 21-bit physical address of logical address a through
 * the MPRs of c (bits 15 to 13 pick MPR0 to MPR7, which gives bits 20 to 13).
 * Lifted HuC6280 code addresses its bus physically; a HuC6280 guest's mem is
 * the 2 MiB physical space.
 */
static inline uint32_t rl_huc6280_phys(const rl_ctx *c, uint16_t a)
{
    const uint8_t *mpr = &c->mpr0;
    return (uint32_t)mpr[a >> 13] << 13 | (uint32_t)(a & 0x1FFFu);
}

/** @brief HuC6280: the master clocks n CPU cycles take at the clock CSL or CSH selected (c->spd). */
static inline uint64_t rl_huc6280_clocks(const rl_ctx *c, uint64_t n)
{
    return n * (c->spd ? RL_HUC6280_CLOCKS_FAST : RL_HUC6280_CLOCKS_SLOW);
}

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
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
 * @brief A JAM opcode (intrinsic mos6502_jam; its block jumps to itself):
 * marks the CPU jammed and ends the budget, so the sync point that ends the
 * block writes the stop report with the opcode's address and unwinds the
 * guest. On a thread without a scheduler clock it stops at once.
 */
RL_RUNTIME_API void rl_mos6502_jam(rl_ctx *c, uint8_t *mem);
/**
 * @brief WDC STP (intrinsic mos6502_stp; its block jumps to itself): stops
 * the clock until the RESET input, which the sync point after it then
 * enters. A STP that nothing can end stops the guest with a report.
 */
RL_RUNTIME_API void rl_mos6502_stp(rl_ctx *c, uint8_t *mem);
/**
 * @brief WDC WAI (intrinsic mos6502_wai): waits, advancing the clock through
 * the scheduler, until IRQ (masked or not), NMI or RESET is asserted; the
 * block goes on to the next instruction and its sync point takes an
 * interrupt that I allows. A WAI that nothing can end stops the guest with a
 * report.
 */
RL_RUNTIME_API void rl_mos6502_wai(rl_ctx *c, uint8_t *mem);
/**
 * @brief CLI, SEI and PLP (intrinsic mos6502_poll): the interrupt poll at
 * the sync point that ends the block sees i, the I flag from before the
 * instruction, in place of fi. It ends the budget so that poll runs there,
 * and the poll clears it, so the new I counts from the next instruction on.
 */
RL_RUNTIME_API void rl_mos6502_poll(rl_ctx *c, uint8_t *mem, uint8_t i);

#endif
