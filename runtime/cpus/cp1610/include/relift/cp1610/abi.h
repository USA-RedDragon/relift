/**
 * @file relift/cp1610/abi.h
 * @brief Runtime ABI contract between relift-emitted C for General
 * Instrument CP1610 guest code and the relift C runtime: the register
 * context, the guest cycle clock (CPU cycles: a bus cycle is 3), the word
 * memory the lifted code reaches, dispatch, the interrupt model and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for a CP1610 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_CP1610_ABI_VERSION.
 *
 * The context holds one field per register slot of cpus/cp1610/src/regs.rs,
 * named as the slot. Guest addresses are 16-bit word addresses and every
 * access the lifted code makes is one 16-bit word. Memory is the window at
 * mem with the word at address a in the two bytes at mem + 2a, low byte
 * first; an address the guest's I/O map names a device reaches the machine
 * through rl_io_read and rl_io_write at the clock of the access, with size 2
 * and the word address.
 *
 * Guest addresses that name lifted code are the 16-bit instruction
 * addresses, an instruction's address plus RL_CP1610_DBD (the instruction
 * after SDBD), and RL_CP1610_ENTRY plus an RL_CP1610_ENTRY_* kind: the
 * interrupt sequence (the return address, which the runtime stores in c->pc
 * first, is written at R6, R6 is incremented and execution goes to
 * RL_CP1610_VECTOR) and reset (execution goes to RL_CP1610_RESET).
 */
#ifndef RELIFT_CP1610_ABI_H
#define RELIFT_CP1610_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_cp1610_dispatch_miss
#define rl_dispatch_jump_miss rl_cp1610_dispatch_jump_miss
#define rl_undefined rl_cp1610_undefined
#define rl_trap rl_cp1610_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_CP1610_ABI_VERSION 1u

/** @brief Added to an instruction's address to name its block after SDBD. */
#define RL_CP1610_DBD 0x10000u
/** @brief The address of the entry blocks: this plus an RL_CP1610_ENTRY_* kind. */
#define RL_CP1610_ENTRY 0x20000u
/** @brief The interrupt sequence (INTRM). */
#define RL_CP1610_ENTRY_INTERRUPT 0u
/** @brief Reset. */
#define RL_CP1610_ENTRY_RESET 1u

/** @brief Where the interrupt sequence goes: the address the interrupting device puts on the bus. */
#define RL_CP1610_VECTOR 0x1004u
/** @brief Where reset goes. */
#define RL_CP1610_RESET 0x1000u

/** @brief Guest word addresses: the 16-bit address space. */
#define RL_CP1610_WORDS 0x10000u
/** @brief Bytes of the guest window: two per word address. */
#define RL_CP1610_WINDOW 0x20000u

/** @brief The scheduler line of the maskable interrupt input INTRM. */
#define RL_CP1610_LINE_INTRM 0u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * The register slots in the order of cpus/cp1610/src/regs.rs: r0 to r6 (R6
 * the stack pointer; R7, the program counter, has no slot), the flags fs,
 * fz, fo and fc and the interrupt enable fi (one byte each, the bit in bit
 * 0), and pc, the address an interrupt entry returns to, which the runtime
 * stores before it runs one. hold is set by the runtime while a sync point
 * after an instruction no interrupt may follow runs; halt counts the sync
 * points since HLT. target is the guest address of the current indirect
 * transfer, which rl_dispatch_miss reads.
 */
struct rl_ctx {
    /** @brief R0. */
    uint16_t r0;
    /** @brief R1. */
    uint16_t r1;
    /** @brief R2. */
    uint16_t r2;
    /** @brief R3. */
    uint16_t r3;
    /** @brief R4, auto-incrementing. */
    uint16_t r4;
    /** @brief R5, auto-incrementing. */
    uint16_t r5;
    /** @brief R6, the stack pointer. */
    uint16_t r6;
    /** @brief Sign, bit 7 of the status word. */
    uint8_t fs;
    /** @brief Zero, bit 6 of the status word. */
    uint8_t fz;
    /** @brief Overflow, bit 5 of the status word. */
    uint8_t fo;
    /** @brief Carry, bit 4 of the status word. */
    uint8_t fc;
    /** @brief The interrupt enable flip-flop: INTRM is taken while 1. */
    uint8_t fi;
    /** @brief 1 while the sync point after an instruction no interrupt may follow runs. */
    uint8_t hold;
    /** @brief 0, or 1 after HLT, then 2 after its own sync point: the next sync point stops the guest. */
    uint8_t halt;
    /** @brief Reserved, zero. */
    uint8_t reserved0;
    /** @brief The address the next interrupt entry returns to. */
    uint16_t pc;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint32_t target;
    /** @brief Reserved, zero. */
    uint32_t reserved1;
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
    /** @brief Guest cycle clock in CPU cycles. */
    rl_time time;
    /** @brief The machine's interrupt and pin inputs (rl_cp1610_attach), or NULL. */
    RL_PTR(const struct rl_cp1610_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, r0) == 0, "r0");
_Static_assert(offsetof(rl_ctx, r6) == 12, "r6");
_Static_assert(offsetof(rl_ctx, fs) == 14, "fs");
_Static_assert(offsetof(rl_ctx, fc) == 17, "fc");
_Static_assert(offsetof(rl_ctx, fi) == 18, "fi");
_Static_assert(offsetof(rl_ctx, hold) == 19, "hold");
_Static_assert(offsetof(rl_ctx, halt) == 20, "halt");
_Static_assert(offsetof(rl_ctx, pc) == 22, "pc");
_Static_assert(offsetof(rl_ctx, target) == 24, "target");
_Static_assert(offsetof(rl_ctx, pend) == 32, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 56, "thread");
_Static_assert(offsetof(rl_ctx, time) == 88, "time");
_Static_assert(offsetof(rl_ctx, ints) == 104, "ints");
_Static_assert(sizeof(rl_ctx) == 112, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_CP1610_COMMON_OFFSET 32u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_CP1610_TIME_OFFSET 88u
/** @brief log2 of the dispatch granule: every word address can start an instruction. */
#define RL_CP1610_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_CP1610_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_CP1610_COMMON_OFFSET + offsetof(rl_ctx_common, thread),
               "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_CP1610_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_CP1610_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo),
               "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_CP1610_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_CP1610_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_CP1610_TIME_OFFSET, "time offset");

/** @brief The word at word address a: the two bytes at mem + 2a, low byte first. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a)
{
    const uint8_t *p = mem + 2u * (a & 0xFFFFu);
    return (uint16_t)(p[0] | p[1] << 8);
}

/** @brief Writes the word v at word address a. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v)
{
    uint8_t *p = mem + 2u * (a & 0xFFFFu);
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/** @brief The low byte of the word at word address a: the narrow read of an 8-bit device or memory. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[2u * (a & 0xFFFFu)]; }

/** @brief A narrow write: the word at word address a becomes v zero-extended. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { rl_st16(mem, a, v); }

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
 * @brief HLT (the cp1610_hlt intrinsic): the CPU halts after the next
 * instruction. The first sync point after that instruction stops the guest
 * with a stop report of kind "halt"; a machine that restarts the CPU resets
 * it (rl_cp1610_reset).
 */
RL_RUNTIME_API void rl_cp1610_hlt(rl_ctx *c, uint8_t *mem);
/** @brief TCI (the cp1610_tci intrinsic): the terminate-current-interrupt pulse, passed to the machine. */
RL_RUNTIME_API void rl_cp1610_tci(rl_ctx *c, uint8_t *mem);
/** @brief SIN (the cp1610_sin intrinsic): the PCIT pulse of a software interrupt, passed to the machine. */
RL_RUNTIME_API void rl_cp1610_sin(rl_ctx *c, uint8_t *mem);
/** @brief BEXT (the cp1610_bext intrinsic): external condition line 0 to 15, 1 while the machine asserts it. */
RL_RUNTIME_API uint8_t rl_cp1610_bext(rl_ctx *c, uint8_t *mem, uint8_t line);

/**
 * @brief The sync point after an instruction no interrupt may follow (SDBD,
 * EIS, DIS, TCI, CLRC, SETC, the shifts, rotates and SWAP, MVO): rl_sync
 * with no interrupt taken; a request that is pending and enabled ends the
 * budget so the next sync point takes it. Returns RL_OK or RL_PENDING like
 * rl_sync.
 */
RL_RUNTIME_API int rl_cp1610_sync_hold(rl_ctx *c, uint8_t *mem, uint64_t next);

#endif
