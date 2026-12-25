/**
 * @file relift/mcs48/abi.h
 * @brief Runtime ABI contract between relift-emitted C for MCS-48 guest code
 * (8048, 8049, 8035, 8039) and the relift C runtime: the register context,
 * the guest cycle clock (machine cycles of 15 oscillator clocks), the bus
 * addresses the lifted code reaches, dispatch, the interrupt model and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for an MCS-48 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_MCS48_ABI_VERSION.
 *
 * The context holds one field per register slot of cpus/mcs48/src/regs.rs,
 * named as the slot: lifted code reads and writes c->a, c->cy and so on.
 * Internal data RAM (R0 to R7 of both banks, the stack and @R0/@R1 targets)
 * and program memory are guest memory: program memory at guest address 0
 * (4 KiB, the A11 bank included) and internal RAM at RL_MCS48_RAM, both in
 * the window at mem, so the lifted code reads them without a call when the
 * guest's I/O map marks them as memory. External data memory (MOVX), BUS,
 * P1, P2, PROG, T0, T1, INT and the T0 clock enable are device addresses
 * the machine serves through rl_io_read and rl_io_write at the cycle of
 * each access (relift/mcs48/hook.h has a bus that maps them onto
 * callbacks).
 *
 * Guest addresses that name lifted code are 12-bit instruction addresses
 * and RL_MCS48_ENTRY plus an RL_MCS48_ENTRY_* kind, an interrupt entry
 * block: it pushes the return address in c->pc with PSW's high nibble,
 * sets iip, charges the entry's cycles and goes to the vector.
 */
#ifndef RELIFT_MCS48_ABI_H
#define RELIFT_MCS48_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_mcs48_dispatch_miss
#define rl_dispatch_jump_miss rl_mcs48_dispatch_jump_miss
#define rl_undefined rl_mcs48_undefined
#define rl_trap rl_mcs48_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_MCS48_ABI_VERSION 1u

/** @brief The address of the interrupt entry blocks: this plus an RL_MCS48_ENTRY_* kind. */
#define RL_MCS48_ENTRY 0x10000u
/** @brief The external interrupt (INT): a call to 0x003. */
#define RL_MCS48_ENTRY_EXTERNAL 0u
/** @brief The timer/counter overflow interrupt: a call to 0x007, clearing the pending overflow. */
#define RL_MCS48_ENTRY_TIMER 1u

/** @brief Oscillator clocks per machine cycle, the unit of the clock. */
#define RL_MCS48_CLOCKS_PER_CYCLE 15u
/** @brief Machine cycles per timer increment (the prescaler). */
#define RL_MCS48_PRESCALE 32u

/** @brief Guest address of internal data RAM byte 0. */
#define RL_MCS48_RAM 0x1000u
/** @brief Guest address of external data memory (MOVX) byte 0. */
#define RL_MCS48_XRAM 0x1100u
/** @brief BUS (port 0). */
#define RL_MCS48_BUS 0x1200u
/** @brief The P1 pins. */
#define RL_MCS48_PORT1 0x1201u
/** @brief The P2 pins. */
#define RL_MCS48_PORT2 0x1202u
/** @brief PROG, written 0 then 1 around an 8243 transfer. */
#define RL_MCS48_PROG 0x1203u
/** @brief The T0 pin, read nonzero when high. */
#define RL_MCS48_T0 0x1204u
/** @brief The T1 pin. */
#define RL_MCS48_T1 0x1205u
/** @brief The INT pin, read nonzero when asserted. */
#define RL_MCS48_INT 0x1206u
/** @brief The T0 clock output enable, written by ENT0 CLK. */
#define RL_MCS48_T0CLK 0x1207u
/** @brief One past the last device address. */
#define RL_MCS48_IO_END 0x1208u
/** @brief Bytes of the guest window: program memory, internal RAM and the device addresses. */
#define RL_MCS48_WINDOW 0x2000u

/** @brief The scheduler line of the INT input. */
#define RL_MCS48_LINE_INT 0u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * The register slots in the order of cpus/mcs48/src/regs.rs: one byte per
 * slot narrower than 9 bits, holding the slot's value in its low bits; pc is
 * the 12-bit address an interrupt entry returns to, which the runtime stores
 * before it runs one. target is the guest address of the current indirect
 * transfer, which rl_dispatch_miss reads.
 */
struct rl_ctx {
    /** @brief Accumulator. */
    uint8_t a;
    /** @brief Carry, PSW bit 7. */
    uint8_t cy;
    /** @brief Auxiliary carry, PSW bit 6. */
    uint8_t ac;
    /** @brief Flag 0, PSW bit 5. */
    uint8_t f0;
    /** @brief Register bank select, PSW bit 4: R0 to R7 at 0x00 (bank 0) or 0x18 (bank 1). */
    uint8_t bs;
    /** @brief Stack pointer, PSW bits 2 to 0: the stack is at 0x08 plus twice this. */
    uint8_t sp;
    /** @brief Flag 1. */
    uint8_t f1;
    /** @brief The A11 latch of SEL MB0 and SEL MB1. */
    uint8_t mb;
    /** @brief An interrupt is in progress, until RETR. */
    uint8_t iip;
    /** @brief External interrupt enable. */
    uint8_t xie;
    /** @brief Timer interrupt enable. */
    uint8_t tie;
    /** @brief The timer flag JTF tests. */
    uint8_t tf;
    /** @brief A timer interrupt is pending. */
    uint8_t tovf;
    /** @brief The timer runs (STRT T). */
    uint8_t ten;
    /** @brief The event counter runs (STRT CNT). */
    uint8_t cen;
    /** @brief The timer prescaler, 0 to 31. */
    uint8_t pre;
    /** @brief Timer/counter. */
    uint8_t t;
    /** @brief The T1 sample history of the event counter (bit 0 the last sample). */
    uint8_t t1h;
    /** @brief Port 1 latch. */
    uint8_t p1;
    /** @brief Port 2 latch. */
    uint8_t p2;
    /** @brief The address the next interrupt entry returns to. */
    uint16_t pc;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint16_t target;
    /** @brief Reserved, zero. */
    uint8_t reserved0[8];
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
    /** @brief Guest cycle clock in machine cycles. */
    rl_time time;
    /** @brief The machine's interrupt input (rl_mcs48_attach), or NULL. */
    RL_PTR(const struct rl_mcs48_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, a) == 0, "a");
_Static_assert(offsetof(rl_ctx, sp) == 5, "sp");
_Static_assert(offsetof(rl_ctx, t) == 16, "t");
_Static_assert(offsetof(rl_ctx, p2) == 19, "p2");
_Static_assert(offsetof(rl_ctx, pc) == 20, "pc");
_Static_assert(offsetof(rl_ctx, target) == 22, "target");
_Static_assert(offsetof(rl_ctx, pend) == 32, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 56, "thread");
_Static_assert(offsetof(rl_ctx, disp_table) == 64, "disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == 72, "disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == 80, "disp_count");
_Static_assert(offsetof(rl_ctx, time) == 88, "time");
_Static_assert(offsetof(rl_ctx, ints) == 104, "ints");
_Static_assert(sizeof(rl_ctx) == 112, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_MCS48_COMMON_OFFSET 32u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_MCS48_TIME_OFFSET 88u
/** @brief log2 of the dispatch granule: MCS-48 instructions are byte aligned. */
#define RL_MCS48_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_MCS48_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_MCS48_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_MCS48_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_MCS48_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_MCS48_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_MCS48_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_MCS48_TIME_OFFSET, "time offset");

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

/** @brief Indirect call: records the target for the miss handler and returns the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->target = (uint16_t)target;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->target = (uint16_t)target;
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
 * it with the registers and stops the guest. insn is the instruction bytes,
 * first byte most significant. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

#endif
