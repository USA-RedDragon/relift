/**
 * @file relift/r3000a/abi.h
 * @brief Runtime ABI contract between relift-emitted C for R3000A guest code
 * (the PlayStation CPU, and the PS2's IOP) and the relift C runtime: the
 * register context in relift-cpu-mips's r3000a slot order, little-endian
 * guest memory, dispatch with a return address stack, and the entries
 * lifted code calls.
 *
 * The register slots follow relift-cpu-mips's register file
 * (cpus/mips/src/r3000a/regs.rs): RL_R3000A_SLOTS lists them in slot order
 * with the context field that holds each one and its IR width, and
 * cpus/mips/tests/ctx_layout.rs checks the list against the register file.
 * Any change to a type, layout, signature or constant here bumps
 * RL_ABI_VERSION.
 *
 * Load delay. A load whose value lands one instruction late leaves its
 * register number in load_reg (0: none) and the value in load_val at the
 * end of its block (relift-cpu-mips, "Load delay slots"); the next block is
 * the lifter's lift_pending variant for that register. An exception or an
 * interrupt that takes the CPU out of the block in between lands the load
 * first (rl_r3000a_land_load), since the load's write-back has happened by
 * then.
 *
 * Calls and returns are as on the VR4300 layer: JAL and JALR are host calls
 * (rl_r3000a_call), and a computed jump to the address on top of the frame
 * stack returns from the host frame (rl_indirect). An interrupt entry
 * pushes its return address with bit 0 set; the handler's jump to that
 * address closes the entry's frame.
 */
#ifndef RELIFT_R3000A_ABI_H
#define RELIFT_R3000A_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_r3000a_dispatch_miss
#define rl_dispatch_jump_miss rl_r3000a_dispatch_jump_miss
#define rl_undefined rl_r3000a_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Entries of the return address stack (rl_ctx.shadow). */
#define RL_R3000A_SHADOW 1024u

/**
 * @brief The register slots of relift-cpu-mips's r3000a profile in slot
 * order: X(model name, rl_ctx field, IR width in bits).
 */
#define RL_R3000A_SLOTS(X) \
    X(r0, r[0], 32) \
    X(r1, r[1], 32) \
    X(r2, r[2], 32) \
    X(r3, r[3], 32) \
    X(r4, r[4], 32) \
    X(r5, r[5], 32) \
    X(r6, r[6], 32) \
    X(r7, r[7], 32) \
    X(r8, r[8], 32) \
    X(r9, r[9], 32) \
    X(r10, r[10], 32) \
    X(r11, r[11], 32) \
    X(r12, r[12], 32) \
    X(r13, r[13], 32) \
    X(r14, r[14], 32) \
    X(r15, r[15], 32) \
    X(r16, r[16], 32) \
    X(r17, r[17], 32) \
    X(r18, r[18], 32) \
    X(r19, r[19], 32) \
    X(r20, r[20], 32) \
    X(r21, r[21], 32) \
    X(r22, r[22], 32) \
    X(r23, r[23], 32) \
    X(r24, r[24], 32) \
    X(r25, r[25], 32) \
    X(r26, r[26], 32) \
    X(r27, r[27], 32) \
    X(r28, r[28], 32) \
    X(r29, r[29], 32) \
    X(r30, r[30], 32) \
    X(r31, r[31], 32) \
    X(HI, hi, 32) \
    X(LO, lo, 32) \
    X(CP0BadVAddr, cp0_bad_vaddr, 32) \
    X(CP0Status, cp0_status, 32) \
    X(CP0Cause, cp0_cause, 32) \
    X(CP0EPC, cp0_epc, 32) \
    X(LoadReg, load_reg, 32) \
    X(LoadVal, load_val, 32) \
    X(BPC, bpc, 32) \
    X(BDA, bda, 32) \
    X(JUMPDEST, jumpdest, 32) \
    X(DCIC, dcic, 32) \
    X(BDAM, bdam, 32) \
    X(BPCM, bpcm, 32) \
    X(GD0, gd[0], 32) \
    X(GD1, gd[1], 32) \
    X(GD2, gd[2], 32) \
    X(GD3, gd[3], 32) \
    X(GD4, gd[4], 32) \
    X(GD5, gd[5], 32) \
    X(GD6, gd[6], 32) \
    X(GD7, gd[7], 32) \
    X(GD8, gd[8], 32) \
    X(GD9, gd[9], 32) \
    X(GD10, gd[10], 32) \
    X(GD11, gd[11], 32) \
    X(GD12, gd[12], 32) \
    X(GD13, gd[13], 32) \
    X(GD14, gd[14], 32) \
    X(GD15, gd[15], 32) \
    X(GD16, gd[16], 32) \
    X(GD17, gd[17], 32) \
    X(GD18, gd[18], 32) \
    X(GD19, gd[19], 32) \
    X(GD20, gd[20], 32) \
    X(GD21, gd[21], 32) \
    X(GD22, gd[22], 32) \
    X(GD23, gd[23], 32) \
    X(GD24, gd[24], 32) \
    X(GD25, gd[25], 32) \
    X(GD26, gd[26], 32) \
    X(GD27, gd[27], 32) \
    X(GD28, gd[28], 32) \
    X(GD29, gd[29], 32) \
    X(GD30, gd[30], 32) \
    X(GD31, gd[31], 32) \
    X(GC0, gc[0], 32) \
    X(GC1, gc[1], 32) \
    X(GC2, gc[2], 32) \
    X(GC3, gc[3], 32) \
    X(GC4, gc[4], 32) \
    X(GC5, gc[5], 32) \
    X(GC6, gc[6], 32) \
    X(GC7, gc[7], 32) \
    X(GC8, gc[8], 32) \
    X(GC9, gc[9], 32) \
    X(GC10, gc[10], 32) \
    X(GC11, gc[11], 32) \
    X(GC12, gc[12], 32) \
    X(GC13, gc[13], 32) \
    X(GC14, gc[14], 32) \
    X(GC15, gc[15], 32) \
    X(GC16, gc[16], 32) \
    X(GC17, gc[17], 32) \
    X(GC18, gc[18], 32) \
    X(GC19, gc[19], 32) \
    X(GC20, gc[20], 32) \
    X(GC21, gc[21], 32) \
    X(GC22, gc[22], 32) \
    X(GC23, gc[23], 32) \
    X(GC24, gc[24], 32) \
    X(GC25, gc[25], 32) \
    X(GC26, gc[26], 32) \
    X(GC27, gc[27], 32) \
    X(GC28, gc[28], 32) \
    X(GC29, gc[29], 32) \
    X(GC30, gc[30], 32) \
    X(GC31, gc[31], 32)

/** @brief Status register bits. IEc, KUc, IEp, KUp, IEo and KUo are the three-level stack at bits 5 to 0. */
enum {
    RL_R3000A_SR_IEC = 1u << 0,
    RL_R3000A_SR_KUC = 1u << 1,
    RL_R3000A_SR_STACK = 0x3Fu,
    RL_R3000A_SR_ISC = 1u << 16,
    RL_R3000A_SR_SWC = 1u << 17,
    RL_R3000A_SR_IM = 0xFFu << 8,
    RL_R3000A_SR_BEV = 1u << 22,
    RL_R3000A_SR_CU0 = 1u << 28,
    RL_R3000A_SR_CU2 = 1u << 30,
};

/** @brief Cause register bits. IP2 (bit 10) is the hardware interrupt line; IP0 and IP1 are writable. */
enum {
    RL_R3000A_CAUSE_EXC = 0x1Fu << 2,
    RL_R3000A_CAUSE_IP = 0xFFu << 8,
    RL_R3000A_CAUSE_IP0 = 1u << 8,
    RL_R3000A_CAUSE_IP1 = 1u << 9,
    RL_R3000A_CAUSE_IP2 = 1u << 10,
    RL_R3000A_CAUSE_CE = 3u << 28,
    RL_R3000A_CAUSE_BD = 1u << 31,
};

/** @brief Cause.ExcCode values. */
enum {
    /* coverage: ps1/modes exc.0 */
    RL_R3000A_EXC_INT = 0,
    /* coverage: ps1/modes exc.4 */
    RL_R3000A_EXC_ADEL = 4,
    /* coverage: ps1/modes exc.5 */
    RL_R3000A_EXC_ADES = 5,
    RL_R3000A_EXC_IBE = 6,
    RL_R3000A_EXC_DBE = 7,
    /* coverage: ps1/modes exc.8 */
    RL_R3000A_EXC_SYS = 8,
    /* coverage: ps1/modes exc.9 */
    RL_R3000A_EXC_BP = 9,
    /* coverage: ps1/modes exc.10 */
    RL_R3000A_EXC_RI = 10,
    /* coverage: ps1/modes exc.11 */
    RL_R3000A_EXC_CPU = 11,
    /* coverage: ps1/modes exc.12 */
    RL_R3000A_EXC_OV = 12,
};

/** @brief The guard codes of relift-cpu-mips (cpus/mips/src/common/rt.rs): EXC + ExcCode, plus IN_DELAY in a delay slot. */
enum {
    RL_R3000A_GUARD_EXC = 0x1000,
    RL_R3000A_GUARD_IN_DELAY = 0x100,
};

/**
 * @brief Guest thread context. The fields from r to gc are
 * relift-cpu-mips's register slots (RL_R3000A_SLOTS); r[0] stays 0. The
 * fields after them belong to the runtime: lifted code reads only pc, time
 * and the frame stack.
 */
struct rl_ctx {
    /** @brief r0 to r31. */
    uint32_t r[32];
    /** @brief HI. */
    uint32_t hi;
    /** @brief LO. */
    uint32_t lo;
    /** @brief BadVAddr (COP0 8). */
    uint32_t cp0_bad_vaddr;
    /** @brief Status, SR (COP0 12). */
    uint32_t cp0_status;
    /** @brief Cause (COP0 13). */
    uint32_t cp0_cause;
    /** @brief EPC (COP0 14). */
    uint32_t cp0_epc;
    /** @brief The register a load in flight writes, 0 for none. */
    uint32_t load_reg;
    /** @brief The value of the load in flight. */
    uint32_t load_val;
    /** @brief BPC (COP0 3). */
    uint32_t bpc;
    /** @brief BDA (COP0 5). */
    uint32_t bda;
    /** @brief JUMPDEST (COP0 6). */
    uint32_t jumpdest;
    /** @brief DCIC (COP0 7). */
    uint32_t dcic;
    /** @brief BDAM (COP0 9). */
    uint32_t bdam;
    /** @brief BPCM (COP0 11). */
    uint32_t bpcm;
    /** @brief The GTE's data registers 0 to 31, as written. */
    uint32_t gd[32];
    /** @brief The GTE's control registers 0 to 31, as written. */
    uint32_t gc[32];
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t pc;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per word from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Guest cycle clock, in CPU cycles. */
    rl_time time;
    /** @brief The guest layer's machine. */
    RL_PTR(void *, machine);
    /** @brief Interrupt entries whose handler has not returned yet. */
    uint32_t irq_open;
    /** @brief Open entries of shadow. */
    uint32_t depth;
    /** @brief Return addresses of the open host frames of lifted calls, innermost last. */
    uint64_t shadow[RL_R3000A_SHADOW];
};

#define RL_R3000A_SLOT_ASSERT(name, field, bits)                                                                       \
    _Static_assert(sizeof(((rl_ctx *)0)->field) * 8 == (bits), #name " width");
RL_R3000A_SLOTS(RL_R3000A_SLOT_ASSERT)
#undef RL_R3000A_SLOT_ASSERT

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, hi) == 128, "hi");
_Static_assert(offsetof(rl_ctx, cp0_status) == 140, "cp0_status");
_Static_assert(offsetof(rl_ctx, load_reg) == 152, "load_reg");
_Static_assert(offsetof(rl_ctx, gd) == 184, "gd");
_Static_assert(offsetof(rl_ctx, gc) == 312, "gc");
_Static_assert(offsetof(rl_ctx, pc) == 440, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 448, "pend");
_Static_assert(offsetof(rl_ctx, time) == 504, "time");
_Static_assert(offsetof(rl_ctx, machine) == 520, "machine");
_Static_assert(offsetof(rl_ctx, shadow) == 536, "shadow");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_R3000A_COMMON_OFFSET 448u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_R3000A_TIME_OFFSET 504u
/** @brief log2 of the dispatch granule: instructions are words. */
#define RL_R3000A_CODE_SHIFT 2u

_Static_assert(offsetof(rl_ctx, pend) == RL_R3000A_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_R3000A_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_R3000A_COMMON_OFFSET, "common block size");

/** @brief Raw accessors over the host window at physical addresses, as the emitted C uses them: little-endian, as the guest. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[a]; }
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a)
{
    uint16_t v;
    memcpy(&v, mem + a, sizeof v);
    return v;
}
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a)
{
    uint32_t v;
    memcpy(&v, mem + a, sizeof v);
    return v;
}
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, sizeof v); }

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
/** @brief Closes the innermost host frame: the target of rl_indirect for a return. */
RL_RUNTIME_API uint64_t rl_r3000a_return(rl_ctx *c, uint8_t *mem);
/** @brief Closes the innermost host frame, an interrupt entry's: as rl_r3000a_return, and the entry is no longer open. */
RL_RUNTIME_API uint64_t rl_r3000a_irq_return(rl_ctx *c, uint8_t *mem);
/** @brief Returns RL_PENDING: the target of a transfer that leaves with the pending record set. */
RL_RUNTIME_API uint64_t rl_r3000a_pending(rl_ctx *c, uint8_t *mem);

/** @brief The host function for guest address target, or NULL when none is mapped. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = (target - c->disp_lo) >> RL_R3000A_CODE_SHIFT;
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

/**
 * @brief Indirect call or jump: records the target for the miss handler and
 * returns the function to call. A transfer to the return address of the
 * innermost open host frame returns from that frame; one to the address an
 * open interrupt entry was given (the handler's return to EPC) closes the
 * entry.
 */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    if (c->depth - 1u < RL_R3000A_SHADOW) {
        uint64_t top = c->shadow[c->depth - 1u];
        if (top == target)
            return rl_r3000a_return;
        if (top == (target | 1u))
            return rl_r3000a_irq_return;
    }
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: rl_indirect, but NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    if (c->depth - 1u < RL_R3000A_SHADOW) {
        uint64_t top = c->shadow[c->depth - 1u];
        if (top == target)
            return rl_r3000a_return;
        if (top == (target | 1u))
            return rl_r3000a_irq_return;
    }
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->pc and the guest address of the transferring instruction in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief A lifted call that returns to ret opens a host frame. */
static inline void rl_r3000a_call(rl_ctx *c, uint64_t ret)
{
    if (c->depth < RL_R3000A_SHADOW)
        c->shadow[c->depth] = ret;
    c->depth++;
}

/** @brief A lifted `jr ra` ends the call's host frame (none is open at depth 0). */
static inline void rl_r3000a_pop(rl_ctx *c)
{
    if (c->depth)
        c->depth--;
}

/**
 * @brief The exception of guard code (RL_R3000A_GUARD_EXC + ExcCode, plus
 * RL_R3000A_GUARD_IN_DELAY) raised by the instruction at pc: lands a load in
 * flight, enters the exception (rl_r3000a_exception) with Cause.CE taken
 * from the instruction word insn, and returns the vector. addr is the
 * BadVAddr of an address error and ignored for the others.
 */
RL_RUNTIME_API uint64_t rl_r3000a_guard(rl_ctx *c, uint32_t code, uint32_t pc, uint32_t insn, uint32_t addr);
/** @brief The address a load or store word insn computes from the context's registers: BadVAddr of an address error. */
RL_RUNTIME_API uint32_t rl_r3000a_bad_vaddr(const rl_ctx *c, uint32_t insn);
/** @brief RFE: pops the Status stack (bits 3 to 0 take bits 5 to 2; bits 5 and 4 stay). */
RL_RUNTIME_API void rl_r3000a_rfe(rl_ctx *c);
/** @brief Lands the load in flight: r[load_reg] := load_val, and none is in flight. */
RL_RUNTIME_API void rl_r3000a_land_load(rl_ctx *c);
/** @brief The intrinsic of a write to Status or Cause: ends the budget when an interrupt is now due, so the block's sync point takes it. */
RL_RUNTIME_API void rl_r3000a_cp0_sync(rl_ctx *c);

/** @brief Stops the guest at pc with an undefined instruction. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

/** @brief Stops the guest at pc with an undefined instruction. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

#endif
