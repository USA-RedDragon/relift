/**
 * @file relift/s1c88/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Epson S1C88 guest
 * code (MODEL3 in maximum mode: 24-bit data addresses through the page
 * registers, code banks of 32 KiB through NB and CB) and the relift C
 * runtime: the register context, the guest cycle clock (oscillator clocks,
 * four to a bus cycle), the block addresses, dispatch, the interrupt model
 * and the entries lifted code calls.
 *
 * Every lifted translation unit for an S1C88 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_S1C88_ABI_VERSION.
 *
 * The context holds one field per register slot of cpus/s1c88/src/regs.rs,
 * named as the slot, except the flags of SC, which are the bits of the byte
 * sc (I1 I0 U D N V C Z from bit 7 to bit 0). Every data access is a byte on
 * the 24-bit bus: guest memory at its address in the window at mem, or a
 * device where the guest's I/O map says so, which the machine serves through
 * rl_io_read and rl_io_write at the clock of each access. The stack is page
 * 0.
 *
 * A block address is the physical address of an instruction: a logical
 * address below 0x8000 is itself, one above is CB times 0x8000 plus its low
 * 15 bits, and while CB is 0 the bank area is the logical address's low 15
 * bits with RL_S1C88_BANK0 set. RL_S1C88_HALF plus a block address is the
 * taken half of a conditional call or of DIV. RL_S1C88_ENTRY plus n (0 to
 * 127) is exception entry n: it pushes CB, the logical return address the
 * runtime stores in c->ret and SC, sets I1 I0 to c->lvl when it is not 0,
 * and goes to the vector word at 2n in bank 0.
 */
#ifndef RELIFT_S1C88_ABI_H
#define RELIFT_S1C88_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_s1c88_dispatch_miss
#define rl_dispatch_jump_miss rl_s1c88_dispatch_jump_miss
#define rl_undefined rl_s1c88_undefined
#define rl_trap rl_s1c88_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_S1C88_ABI_VERSION 1u

/** @brief Bit 23 of a block address: the bank area while CB is 0. */
#define RL_S1C88_BANK0 0x800000u
/** @brief Added to a block address to name the taken half of a conditional call or of DIV. */
#define RL_S1C88_HALF 0x1000000u
/** @brief The address of the exception entry blocks: this plus the entry number (the vector address over 2). */
#define RL_S1C88_ENTRY 0x2000000u
/** @brief The number of exception entries. */
#define RL_S1C88_ENTRIES 128u

/** @brief Entry number of the reset vector (address 0). */
#define RL_S1C88_VEC_RESET 0u
/** @brief Entry number of the zero division exception (address 2). */
#define RL_S1C88_VEC_ZERO_DIVIDE 1u
/** @brief Entry number of the non-maskable interrupt (address 4). */
#define RL_S1C88_VEC_NMI 2u

/** @brief The priority level of NMI: accepted whatever I1 I0 say. IRQ3, IRQ2 and IRQ1 are levels 3, 2 and 1. */
#define RL_S1C88_LEVEL_NMI 4u

/** @brief The zero flag's bit in sc. */
#define RL_S1C88_SC_Z 0x01u
/** @brief The carry flag's bit in sc. */
#define RL_S1C88_SC_C 0x02u
/** @brief The overflow flag's bit in sc. */
#define RL_S1C88_SC_V 0x04u
/** @brief The negative flag's bit in sc. */
#define RL_S1C88_SC_N 0x08u
/** @brief The decimal flag's bit in sc. */
#define RL_S1C88_SC_D 0x10u
/** @brief The unpack flag's bit in sc. */
#define RL_S1C88_SC_U 0x20u
/** @brief Interrupt flag I0's bit in sc. */
#define RL_S1C88_SC_I0 0x40u
/** @brief Interrupt flag I1's bit in sc. */
#define RL_S1C88_SC_I1 0x80u

/** @brief Bytes of the guest window: the 24-bit physical address space. */
#define RL_S1C88_WINDOW 0x1000000u

/** @brief The scheduler line the layer raises while an interrupt it can take is requested. */
#define RL_S1C88_LINE_IRQ 0u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * The register slots of cpus/s1c88/src/regs.rs: ba, hl, ix, iy and sp, the
 * page registers br, ep, xp and yp, the bank registers nb and cb, the flags
 * in sc, cc (the customize condition flags F0 to F3 in bits 0 to 3), lvl
 * (the interrupt level the next exception entry sets, 0 for none) and ret
 * (the logical address the next exception entry returns to); the runtime
 * stores the last two before it runs an entry. target is the block address
 * of the current indirect transfer, which rl_dispatch_miss reads; pc is the
 * block address the emitted code enters a split function at. hold is set
 * by an instruction that writes SC: the next sync point takes no interrupt.
 * entry is set while an exception entry the runtime started runs, whose own
 * write of I1 I0 does not hold. halted is 1 while HALT or SLP waits.
 */
struct rl_ctx {
    /** @brief Data register pair BA (B high, A low). */
    uint16_t ba;
    /** @brief Index (data) register HL (H high, L low). */
    uint16_t hl;
    /** @brief Index register IX. */
    uint16_t ix;
    /** @brief Index register IY. */
    uint16_t iy;
    /** @brief Stack pointer (page 0). */
    uint16_t sp;
    /** @brief The logical address the next exception entry returns to. */
    uint16_t ret;
    /** @brief Base register: the high byte of an 8-bit absolute address. */
    uint8_t br;
    /** @brief Expand page register of [HL] and the absolute addresses. */
    uint8_t ep;
    /** @brief Expand page register of [IX]. */
    uint8_t xp;
    /** @brief Expand page register of [IY]. */
    uint8_t yp;
    /** @brief New code bank register: the bank the next taken branch selects. */
    uint8_t nb;
    /** @brief Code bank register: the bank at logical 0x8000-0xFFFF. */
    uint8_t cb;
    /** @brief The system condition flags SC: I1 I0 U D N V C Z from bit 7 to bit 0. */
    uint8_t sc;
    /** @brief The customize condition flags F0 to F3 in bits 0 to 3, which the peripheral circuit drives. */
    uint8_t cc;
    /** @brief The interrupt level the next exception entry sets (I1 I0), 0 for none. */
    uint8_t lvl;
    /** @brief 1 from an instruction that writes SC to the sync point that ends it: no interrupt is taken there. */
    uint8_t hold;
    /** @brief 1 while an exception entry the runtime started runs. */
    uint8_t entry;
    /** @brief 1 while HALT or SLP waits for an interrupt. */
    uint8_t halted;
    /** @brief Target block address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint32_t target;
    /** @brief The block address a split function enters at, and a breakpoint's pc; set by the emitted code. */
    uint32_t pc;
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
    /** @brief Guest cycle clock in oscillator clocks. */
    rl_time time;
    /** @brief The machine's interrupt sources (rl_s1c88_attach), or NULL. */
    RL_PTR(const struct rl_s1c88_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, ba) == 0, "ba");
_Static_assert(offsetof(rl_ctx, sp) == 8, "sp");
_Static_assert(offsetof(rl_ctx, ret) == 10, "ret");
_Static_assert(offsetof(rl_ctx, br) == 12, "br");
_Static_assert(offsetof(rl_ctx, cb) == 17, "cb");
_Static_assert(offsetof(rl_ctx, sc) == 18, "sc");
_Static_assert(offsetof(rl_ctx, cc) == 19, "cc");
_Static_assert(offsetof(rl_ctx, lvl) == 20, "lvl");
_Static_assert(offsetof(rl_ctx, hold) == 21, "hold");
_Static_assert(offsetof(rl_ctx, halted) == 23, "halted");
_Static_assert(offsetof(rl_ctx, target) == 24, "target");
_Static_assert(offsetof(rl_ctx, pc) == 28, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 32, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 56, "thread");
_Static_assert(offsetof(rl_ctx, time) == 88, "time");
_Static_assert(offsetof(rl_ctx, ints) == 104, "ints");
_Static_assert(sizeof(rl_ctx) == 112, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_S1C88_COMMON_OFFSET 32u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_S1C88_TIME_OFFSET 88u
/** @brief log2 of the dispatch granule: S1C88 instructions are byte aligned. */
#define RL_S1C88_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_S1C88_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_S1C88_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_S1C88_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_S1C88_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo),
               "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_S1C88_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_S1C88_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_S1C88_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the window is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief The block address of logical address pc with bank in CB. */
static inline uint32_t rl_s1c88_block(uint16_t pc, uint8_t bank)
{
    if (pc < 0x8000u)
        return pc;
    if (!bank)
        return RL_S1C88_BANK0 | (pc & 0x7FFFu);
    return (uint32_t)bank << 15 | (pc & 0x7FFFu);
}

/** @brief The logical address of block address addr (its low 24 bits). */
static inline uint16_t rl_s1c88_logical(uint64_t addr)
{
    uint32_t a = (uint32_t)(addr & 0xFFFFFFu);
    return a < 0x8000u ? (uint16_t)a : (uint16_t)(0x8000u | (a & 0x7FFFu));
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
    c->target = (uint32_t)target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->target = (uint32_t)target;
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->target. Has the lifted signature so the miss stays a tail call. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief The guest executes an instruction the lifter cannot lift: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief An instruction gave SC the interrupt level (I1 I0) level, just
 * before the sync point that ends its block; the lifted code stores sc
 * itself. Interrupts are not taken at that sync point (the manual takes them
 * after the following instruction); one that the new level lets through ends
 * the budget there so the next sync point takes it. The write of an
 * exception entry the runtime started does not hold.
 */
RL_RUNTIME_API void rl_s1c88_level(rl_ctx *c, uint8_t level);

/**
 * @brief HALT, once its clocks are charged: the clock runs on until an
 * interrupt the current level lets through is requested, which the sync
 * point after HALT takes. On a thread with no interrupt sources (no
 * rl_s1c88_attach) it returns at once.
 */
RL_RUNTIME_API void rl_s1c88_halt(rl_ctx *c, uint8_t *mem);

/**
 * @brief SLP, once its clocks are charged: the machine is told the
 * oscillator stops, then the clock runs on until an interrupt is requested
 * (from outside the chip: the machine's sources say which can be), and the
 * machine is told it runs again.
 */
RL_RUNTIME_API void rl_s1c88_sleep(rl_ctx *c, uint8_t *mem);

#endif
