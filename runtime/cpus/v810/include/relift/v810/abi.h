/**
 * @file relift/v810/abi.h
 * @brief Runtime ABI contract between relift-emitted C for NEC V810 guest code
 * (the PC-FX's V810 and the Virtual Boy's NVC) and the relift C runtime: the
 * register context, the guest cycle clock, dispatch, the entry blocks and the
 * entries lifted code calls.
 *
 * Every lifted translation unit for a V810 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_V810_ABI_VERSION.
 *
 * The context holds one field per register slot of cpus/v810/src/regs.rs,
 * named as the slot: r0 to r31, the system registers, ret, fatal and lastop. The
 * one-bit PSW slots are the bits of psw as the CPU has them (Z bit 0, S 1,
 * OV 2, CY 3, ID 12, AE 13, EP 14, NP 15); fpf (PSW bits 4 to 9) and il (PSW
 * bits 16 to 19) are fields of their own, so the PSW the CPU shows is
 * psw | fpf << 4 | il << 16 (rl_v810_psw in v810.h).
 *
 * Guest addresses that name lifted code are 32-bit instruction addresses,
 * even, and the entry blocks at
 * RL_V810_ENTRY_PC(kind, arg): exception processing the runtime runs at a
 * sync point. A guest whose code lies at both ends of the 32-bit space (the
 * Virtual Boy's ROM at 0x07000000 and its mirror under 0xFFFFFFFF) declares
 * code windows (rl_dispatch_windows), and dispatch then goes through the
 * compact index of relift/abi_core.h.
 */
#ifndef RELIFT_V810_ABI_H
#define RELIFT_V810_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_v810_dispatch_miss
#define rl_dispatch_jump_miss rl_v810_dispatch_jump_miss
#define rl_undefined rl_v810_undefined
#define rl_trap rl_v810_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_V810_ABI_VERSION 3u

/** @brief The address of the entry blocks: this plus the kind shifted left 16 plus the argument. */
#define RL_V810_ENTRY UINT64_C(0x100000000)
/** @brief Entry kind: a maskable interrupt; the argument is its level, 0 to 15. */
#define RL_V810_ENTRY_INTERRUPT 1u
/** @brief Entry kind: the NMI. */
#define RL_V810_ENTRY_NMI 2u
/** @brief Entry kind: a fatal exception; the argument is its exception code. */
#define RL_V810_ENTRY_FATAL 3u
/** @brief Entry kind: the address trap, before the instruction at ADTRE. */
#define RL_V810_ENTRY_TRAP 4u
/** @brief The guest address of the entry block of kind with argument arg. */
#define RL_V810_ENTRY_PC(kind, arg) (RL_V810_ENTRY | ((uint64_t)(kind) << 16) | (uint64_t)(arg))

/** @brief Set in fatal with the exception code in the low 16 bits when an instruction took a fatal exception. */
#define RL_V810_FATAL_TAG 0x10000u

/** @brief The kinds of instruction lastop holds: any other, a load, one store, an IN, one OUT, an instruction of many clocks that does not use the bus, the second or a later store in a row, the second or a later OUT in a row. */
#define RL_V810_LASTOP_OTHER 0u
#define RL_V810_LASTOP_LOAD 1u
#define RL_V810_LASTOP_STORE 2u
#define RL_V810_LASTOP_IN 3u
#define RL_V810_LASTOP_OUT 4u
#define RL_V810_LASTOP_LONG 5u
#define RL_V810_LASTOP_STORES 6u
#define RL_V810_LASTOP_OUTS 7u

/** @brief PSW.Z. */
#define RL_V810_PSW_Z 0x0001u
/** @brief PSW.S. */
#define RL_V810_PSW_S 0x0002u
/** @brief PSW.OV. */
#define RL_V810_PSW_OV 0x0004u
/** @brief PSW.CY. */
#define RL_V810_PSW_CY 0x0008u
/** @brief PSW.ID: maskable interrupts disabled. */
#define RL_V810_PSW_ID 0x1000u
/** @brief PSW.AE: the address trap enabled. */
#define RL_V810_PSW_AE 0x2000u
/** @brief PSW.EP: an exception or interrupt is being handled. */
#define RL_V810_PSW_EP 0x4000u
/** @brief PSW.NP: an NMI or duplexed exception is being handled. */
#define RL_V810_PSW_NP 0x8000u

/** @brief The scheduler line the CPU layer raises while the machine requests an interrupt. */
#define RL_V810_LINE 0u

/** @brief rl_ctx.halted: the CPU runs. */
#define RL_V810_RUNNING 0u
/** @brief rl_ctx.halted: the CPU waits in HALT. */
#define RL_V810_HALTED 1u
/** @brief rl_ctx.halted: the CPU took a fatal exception (or could never leave HALT) and runs nothing until reset. */
#define RL_V810_STOPPED 2u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * r0 to adtre, ret and fatal are the register slots (r0 stays 0). ret is the
 * address an entry block saves, which the runtime stores before it runs one
 * (an instruction that takes a fatal exception stores it itself, with fatal).
 * req is the machine's highest interrupt request as its level plus 1 (0: none)
 * and nmi_req a pending NMI, both as rl_v810_update last read them; halted is
 * an RL_V810_* state; nmi_stack holds one bit per open entry (1 for the NMI),
 * so the return hook knows whether RETI went to FEPC or EIPC; pc is the guest
 * address of the current indirect transfer, which rl_dispatch_miss reads.
 */
struct rl_ctx {
    /** @brief r0, always 0. */
    uint32_t r0;
    /** @brief r1. */
    uint32_t r1;
    /** @brief r2. */
    uint32_t r2;
    /** @brief r3, the stack pointer. */
    uint32_t r3;
    /** @brief r4. */
    uint32_t r4;
    /** @brief r5. */
    uint32_t r5;
    /** @brief r6. */
    uint32_t r6;
    /** @brief r7. */
    uint32_t r7;
    /** @brief r8. */
    uint32_t r8;
    /** @brief r9. */
    uint32_t r9;
    /** @brief r10. */
    uint32_t r10;
    /** @brief r11. */
    uint32_t r11;
    /** @brief r12. */
    uint32_t r12;
    /** @brief r13. */
    uint32_t r13;
    /** @brief r14. */
    uint32_t r14;
    /** @brief r15. */
    uint32_t r15;
    /** @brief r16. */
    uint32_t r16;
    /** @brief r17. */
    uint32_t r17;
    /** @brief r18. */
    uint32_t r18;
    /** @brief r19. */
    uint32_t r19;
    /** @brief r20. */
    uint32_t r20;
    /** @brief r21. */
    uint32_t r21;
    /** @brief r22. */
    uint32_t r22;
    /** @brief r23. */
    uint32_t r23;
    /** @brief r24. */
    uint32_t r24;
    /** @brief r25. */
    uint32_t r25;
    /** @brief r26, a bit-string instruction's state. */
    uint32_t r26;
    /** @brief r27. */
    uint32_t r27;
    /** @brief r28. */
    uint32_t r28;
    /** @brief r29. */
    uint32_t r29;
    /** @brief r30. */
    uint32_t r30;
    /** @brief r31, the link register. */
    uint32_t r31;
    /** @brief The one-bit PSW fields at their PSW bits (RL_V810_PSW_*); the other bits are 0. */
    uint32_t psw;
    /** @brief EIPC. */
    uint32_t eipc;
    /** @brief EIPSW. */
    uint32_t eipsw;
    /** @brief FEPC. */
    uint32_t fepc;
    /** @brief FEPSW. */
    uint32_t fepsw;
    /** @brief ECR: the code of the last NMI or duplexed exception (high half) and of the last exception (low half). */
    uint32_t ecr;
    /** @brief PIR. */
    uint32_t pir;
    /** @brief TKCW. */
    uint32_t tkcw;
    /** @brief CHCW. */
    uint32_t chcw;
    /** @brief ADTRE. */
    uint32_t adtre;
    /** @brief The address the next entry block saves. */
    uint32_t ret;
    /** @brief A fatal exception taken: RL_V810_FATAL_TAG plus its code, or 0. */
    uint32_t fatal;
    /** @brief PSW bits 4 to 9: FPR, FUD, FOV, FZD, FIV, FRO from bit 0. */
    uint8_t fpf;
    /** @brief PSW bits 16 to 19: the interrupt level. */
    uint8_t il;
    /** @brief RL_V810_RUNNING, RL_V810_HALTED or RL_V810_STOPPED. */
    uint8_t halted;
    /** @brief The machine's highest interrupt request: its level plus 1, or 0. */
    uint8_t req;
    /** @brief Nonzero while the machine requests the NMI. */
    uint8_t nmi_req;
    /** @brief Entries open, the bits of nmi_stack in use. */
    uint8_t depth;
    /** @brief Set by rl_v810_wake: a HALT ends at once. */
    uint8_t wake;
    /** @brief The kind of the instruction that ran before, for the load, store and OUT interlocks (RL_V810_LASTOP_*). */
    uint8_t lastop;
    /** @brief One bit per open entry from bit 0 (the outermost): 1 for the NMI, 0 for an interrupt. */
    uint32_t nmi_stack;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t pc;
    /** @brief The machine's model of the instruction cache, or NULL for none (every fetch with the cache on a hit). */
    RL_PTR(struct rl_v810_icache *, icache);
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per code granule from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest code index covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Guest cycle clock in CPU clocks. */
    rl_time time;
    /** @brief The machine's interrupt sources and I/O space (rl_v810_attach), or NULL. */
    RL_PTR(const struct rl_v810_ints *, ints);
};

_Static_assert(offsetof(rl_ctx, r0) == 0, "r0");
_Static_assert(offsetof(rl_ctx, r31) == 124, "r31");
_Static_assert(offsetof(rl_ctx, psw) == 128, "psw");
_Static_assert(offsetof(rl_ctx, adtre) == 164, "adtre");
_Static_assert(offsetof(rl_ctx, ret) == 168, "ret");
_Static_assert(offsetof(rl_ctx, fatal) == 172, "fatal");
_Static_assert(offsetof(rl_ctx, fpf) == 176, "fpf");
_Static_assert(offsetof(rl_ctx, il) == 177, "il");
_Static_assert(offsetof(rl_ctx, nmi_stack) == 184, "nmi_stack");
_Static_assert(offsetof(rl_ctx, pc) == 192, "pc");
_Static_assert(offsetof(rl_ctx, icache) == 200, "icache");
_Static_assert(offsetof(rl_ctx, pend) == 208, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 232, "thread");
_Static_assert(offsetof(rl_ctx, disp_table) == 240, "disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == 248, "disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == 256, "disp_count");
_Static_assert(offsetof(rl_ctx, time) == 264, "time");
_Static_assert(offsetof(rl_ctx, ints) == 280, "ints");
_Static_assert(sizeof(rl_ctx) == 288, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_V810_COMMON_OFFSET 208u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_V810_TIME_OFFSET 264u
/**
 * @brief log2 of the dispatch granule: 0, though V810 instructions are halfword aligned, because the entry block of an
 * odd interrupt level has an odd address.
 */
#define RL_V810_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_V810_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_V810_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_V810_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table),
               "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_V810_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_V810_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_V810_COMMON_OFFSET, "common block size");
_Static_assert(offsetof(rl_ctx, time) == RL_V810_TIME_OFFSET, "time offset");

/** @brief Guest memory accessors the lifted code uses: the window is host memory at mem, little endian. */
#include <relift/memory_le.h>

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief The dispatch index of guest address target: the compact index under code windows, else the address. */
static inline uint64_t rl_v810_code_index(uint64_t target) { return rl_code_win ? rl_code_index(target) : target; }

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t x = rl_v810_code_index(target);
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

/** @brief Instruction cache blocks (NEC V810 architecture manual chapter 7: 1 KiB, direct mapped, 8-byte blocks). */
#define RL_V810_ICACHE_BLOCKS 128u

/**
 * @brief The instruction cache's state: for each block the upper 22 bits of
 * the address it holds (tag), and for each 4-byte subblock (sub, two per
 * block, the low one first) the subblock's address over 4 plus 1 while it is
 * valid, 0 while it is not. A valid subblock's entry holds its block's tag
 * too, so a fetch at a lift-time address checks one entry at a constant
 * offset against a constant. The data is not kept: lifted code fetches
 * nothing, and a dump reads what memory holds at the cached addresses. Zero
 * is an empty cache.
 */
typedef struct rl_v810_icache {
    /** @brief Each subblock's address over 4 plus 1 while valid, else 0. */
    uint32_t sub[2u * RL_V810_ICACHE_BLOCKS];
    /** @brief The tag (address bits 10 to 31) of each block. */
    uint32_t tag[RL_V810_ICACHE_BLOCKS];
} rl_v810_icache;

/** @brief The valid bits of block i: bit 0 the low subblock, bit 1 the high one. */
static inline unsigned rl_v810_icache_valid(const rl_v810_icache *k, unsigned i)
{
    return (k->sub[2u * i] != 0) | (unsigned)(k->sub[2u * i + 1u] != 0) << 1;
}

/** @brief A fetch at a whose subblock is not valid: takes the block for a's tag (dropping its other subblock when the tag changes), marks the subblock valid and returns fill. */
RL_RUNTIME_API uint32_t rl_v810_icache_miss(rl_v810_icache *k, uint32_t a, uint32_t fill);

/** @brief One halfword fetch at a through the cache k: the clocks it takes, fill when its subblock misses. */
static inline uint32_t rl_v810_icache_fetch(rl_v810_icache *k, uint32_t a, uint32_t fill)
{
    if (k->sub[(a >> 2) & (2u * RL_V810_ICACHE_BLOCKS - 1u)] == (a >> 2) + 1u)
        return 0;
    return rl_v810_icache_miss(k, a, fill);
}

/**
 * @brief The clocks of an instruction's fetch, before it runs, for lifted
 * code: with CHCW's ICE clear the second halfword of a 4-byte instruction
 * takes 2; with it set the instruction's subblocks go through the cache model
 * (the second only when the instruction crosses into it), a miss costing fill
 * (nothing without a model).
 */
static inline uint32_t rl_v810_fetch(rl_ctx *c, uint32_t pc, uint32_t len, uint32_t fill, uint32_t chcw)
{
    if (!(chcw & 2u))
        return len == 4u ? 2u : 0u;
    rl_v810_icache *k = c->icache;
    if (!k)
        return 0;
    uint32_t n = rl_v810_icache_fetch(k, pc, fill);
    if (len == 4u && (pc & 2u))
        n += rl_v810_icache_fetch(k, pc + 2u, fill);
    return n;
}

/**
 * @brief Whether every rl_v810_fetch of a straight run of instructions,
 * whose fetches look up the n subblocks from address a on (n at most 256),
 * takes no clock and changes nothing, with CHCW at chcw: CHCW's ICE set and
 * either no cache model or each of those subblocks valid for its address.
 * Lifted code then runs a copy of the run without its fetches.
 */
static inline int rl_v810_icache_run(const rl_ctx *c, uint32_t chcw, uint32_t a, uint32_t n)
{
    if (!(chcw & 2u))
        return 0;
    const rl_v810_icache *k = c->icache;
    if (!k)
        return 1;
    uint32_t s = a >> 2;
    for (uint32_t i = 0; i < n; i++)
        if (k->sub[(s + i) & (2u * RL_V810_ICACHE_BLOCKS - 1u)] != s + i + 1u)
            return 0;
    return 1;
}

/**
 * @brief A CHCW write of v: with ICC alone it clears CEC blocks from CEN
 * (bits 8 to 19 and 20 to 31, as far as block 127), with ICD alone it dumps
 * the cache to SA (v & ~0xFF: 128 blocks of 8 bytes, then 128 tag words of
 * the tag in bits 0 to 21 and the valid bits in 22 and 23), with ICR alone it
 * restores the tags and valid bits from there; any other mix does nothing. A
 * dump's or restore's word takes 2 clocks, 4 when halves is set, and goes
 * through the machine's mem_read and mem_write (rl_v810_ints). Works on
 * c->time.budget.
 */
RL_RUNTIME_API void rl_v810_cache_op(rl_ctx *c, uint8_t *mem, uint32_t v, uint32_t halves);

/** @brief rl_v810_cache_op from lifted code: the budget local is stored before it and reloaded after. */
static inline void rl_v810_cache(rl_ctx *c, uint8_t *mem, int64_t *budget, uint32_t v, uint32_t halves)
{
    if (!(v & 0x31u))
        return;
    c->time.budget = *budget;
    rl_v810_cache_op(c, mem, v, halves);
    *budget = c->time.budget;
}

/**
 * @brief HALT, once its cycle is charged: waits until the machine requests an
 * interrupt the CPU accepts (or the NMI), then ends the budget so the sync
 * point after HALT enters it, saving the next instruction's address.
 */
RL_RUNTIME_API void rl_v810_halt(rl_ctx *c, uint8_t *mem);
/**
 * @brief The fatal entry's stop, after it stored the code, PSW and PC at 0, 4
 * and 8: reports the fatal exception, stops the CPU (RL_V810_STOPPED) and ends
 * the budget, so the sync point after it returns RL_PENDING.
 */
RL_RUNTIME_API void rl_v810_fatal(rl_ctx *c, uint8_t *mem);
/** @brief IN of size bytes (1, 2 or 4) of the I/O space at addr, for a machine with a separate I/O space. */
RL_RUNTIME_API uint32_t rl_v810_in(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t size);
/** @brief OUT of the low size bytes of value to the I/O space at addr. */
RL_RUNTIME_API void rl_v810_out(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t size, uint32_t value);

/**
 * @brief The guest executes an instruction the lifter cannot lift: reports
 * it with the registers and stops the guest. insn is the instruction bytes,
 * first halfword most significant. Returns RL_PENDING.
 */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

#endif
