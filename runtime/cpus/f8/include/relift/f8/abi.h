/**
 * @file relift/f8/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Fairchild F8
 * guest code (a 3850 CPU with the program and data counters of a 3851 PSU or
 * 3853 SMI) and the relift C runtime: the register context, the guest cycle
 * clock (oscillator clocks: a short ROMC cycle is 4, a long one 6), the bus
 * addresses the lifted code reaches, dispatch, the interrupt model and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for an F8 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_F8_ABI_VERSION.
 *
 * The context holds one field per register slot of cpus/f8/src/regs.rs,
 * named as the slot. Memory through DC0 is guest memory at its 16-bit
 * address in the window at mem, or a device where the guest's I/O map says
 * so. The 64-byte scratchpad is at RL_F8_SCRATCH plus the register number,
 * memory in the window too. The I/O ports (RL_F8_PORT plus the port number)
 * and the interrupting device's vector (RL_F8_VECTOR, low byte, and the next
 * address, high byte) are device addresses the machine serves through
 * rl_io_read and rl_io_write at the clock of each access.
 *
 * Guest addresses that name lifted code are 16-bit instruction addresses and
 * RL_F8_ENTRY plus RL_F8_ENTRY_VECTORED, the interrupt entry block: PC1
 * takes the return address in c->pc, ICB is cleared and execution goes to
 * the vector read from RL_F8_VECTOR.
 */
#ifndef RELIFT_F8_ABI_H
#define RELIFT_F8_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_f8_dispatch_miss
#define rl_dispatch_jump_miss rl_f8_dispatch_jump_miss
#define rl_undefined rl_f8_undefined
#define rl_trap rl_f8_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_F8_ABI_VERSION 1u

/** @brief The address of the interrupt entry blocks: this plus an RL_F8_ENTRY_* kind. */
#define RL_F8_ENTRY 0x10000u
/** @brief The vectored interrupt of a 3853 SMI or another interrupting device. */
#define RL_F8_ENTRY_VECTORED 0u

/** @brief Guest address of scratchpad register 0. */
#define RL_F8_SCRATCH 0x10000u
/** @brief Guest address of I/O port 0. */
#define RL_F8_PORT 0x10100u
/** @brief Guest address of the low byte of the interrupt vector; the high byte is at the next address. */
#define RL_F8_VECTOR 0x10200u
/** @brief Bytes of the guest window: the 64 KiB address space, the scratchpad, the ports and the vector. */
#define RL_F8_WINDOW 0x10300u

/** @brief The scheduler line of the interrupt request input (INT REQ from the 3853 or another device). */
#define RL_F8_LINE_INT 0u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * The register slots in the order of cpus/f8/src/regs.rs: a, the W bits ws,
 * wc, wz, wo and icb (one byte each, the bit in bit 0), is (ISAR, 6 bits),
 * pc1, dc0 and dc1; pc is the address an interrupt entry returns to, which
 * the runtime stores before it runs one. target is the guest address of the
 * current indirect transfer, which rl_dispatch_miss reads; hold is set by the
 * runtime while the sync point after a privileged instruction runs.
 */
struct rl_ctx {
    /** @brief Accumulator. */
    uint8_t a;
    /** @brief Sign, W bit 0: set when bit 7 of the result is 0. */
    uint8_t ws;
    /** @brief Carry, W bit 1. */
    uint8_t wc;
    /** @brief Zero, W bit 2. */
    uint8_t wz;
    /** @brief Overflow, W bit 3. */
    uint8_t wo;
    /** @brief Interrupt control bit, W bit 4: interrupts are taken while 1. */
    uint8_t icb;
    /** @brief The scratchpad pointer ISAR. */
    uint8_t is;
    /** @brief 1 while the sync point after a privileged instruction runs: no interrupt is taken. */
    uint8_t hold;
    /** @brief The stack register PC1. */
    uint16_t pc1;
    /** @brief Data counter 0. */
    uint16_t dc0;
    /** @brief Data counter 1. */
    uint16_t dc1;
    /** @brief The address the next interrupt entry returns to. */
    uint16_t pc;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint16_t target;
    /** @brief Reserved, zero. */
    uint8_t reserved0[6];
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
    /** @brief The machine's interrupt input (rl_f8_attach), or NULL. */
    RL_PTR(const struct rl_f8_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, icb) == 5, "icb");
_Static_assert(offsetof(rl_ctx, hold) == 7, "hold");
_Static_assert(offsetof(rl_ctx, pc1) == 8, "pc1");
_Static_assert(offsetof(rl_ctx, pc) == 14, "pc");
_Static_assert(offsetof(rl_ctx, target) == 16, "target");
_Static_assert(offsetof(rl_ctx, pend) == 24, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 48, "thread");
_Static_assert(offsetof(rl_ctx, time) == 80, "time");
_Static_assert(offsetof(rl_ctx, ints) == 96, "ints");
_Static_assert(sizeof(rl_ctx) == 104, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_F8_COMMON_OFFSET 24u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_F8_TIME_OFFSET 80u
/** @brief log2 of the dispatch granule: F8 instructions are byte aligned. */
#define RL_F8_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_F8_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_F8_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_F8_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_F8_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_F8_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_F8_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_F8_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the window is host memory at mem, little endian. */
#include <relift/memory_le.h>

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

/** @brief Indirect call: records the target for the miss handler and in pc for a fragment's dispatch, and returns the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->target = (uint16_t)target;
    c->pc = (uint16_t)target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target, also in pc for a fragment's dispatch, and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->target = (uint16_t)target;
    c->pc = (uint16_t)target;
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->target. Has the lifted signature so the miss stays a tail call. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief The guest executes an instruction the lifter cannot lift: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief The sync point after a privileged instruction (PK, EI, POP, LR W,J,
 * OUT, PI, JMP, OUTS 4 to 15): rl_sync with no interrupt taken; a request
 * that is pending and enabled ends the budget so the sync point after the
 * next instruction takes it. Returns RL_OK or RL_PENDING like rl_sync.
 */
RL_RUNTIME_API int rl_f8_sync_hold(rl_ctx *c, uint8_t *mem, uint64_t next);

#endif
