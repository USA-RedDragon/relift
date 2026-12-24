/**
 * @file relift/allegrex/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Allegrex guest
 * code (the PlayStation Portable CPU) and the relift C runtime: the register
 * context in relift-cpu-mips's allegrex slot order, little-endian guest
 * memory at physical addresses (the low 29 bits of an address), dispatch with
 * a return address stack, and the entries lifted code calls.
 *
 * The register slots follow relift-cpu-mips's register file
 * (cpus/mips/src/allegrex/regs.rs): RL_ALLEGREX_SLOTS lists them in slot
 * order with the context field that holds each one and its IR width. A 1-bit
 * slot is a byte holding 0 or 1.
 *
 * Calls and returns are as on the R5900 layer: JAL and JALR are host calls
 * (rl_allegrex_call), and a computed jump to the address on top of the frame
 * stack returns from the host frame (rl_indirect).
 */
#ifndef RELIFT_ALLEGREX_ABI_H
#define RELIFT_ALLEGREX_ABI_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Entries of the return address stack (rl_ctx.shadow). */
#define RL_ALLEGREX_SHADOW 1024u

/**
 * @brief The register slots of relift-cpu-mips's allegrex profile in slot
 * order: X(model name, rl_ctx field, IR width in bits).
 */
#define RL_ALLEGREX_SLOTS(X) \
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
    X(CP0LLBit, ll_bit, 1) \
    X(CP0LLAddr, ll_addr, 64)

/** @brief The guard codes of relift-cpu-mips (cpus/mips/src/common/rt.rs): EXC + ExcCode, plus IN_DELAY in a delay slot. */
enum {
    RL_ALLEGREX_GUARD_EXC = 0x1000,
    RL_ALLEGREX_GUARD_IN_DELAY = 0x100,
};

/**
 * @brief Guest thread context. The fields from r to ll_addr are
 * relift-cpu-mips's register slots (RL_ALLEGREX_SLOTS); r[0] stays 0. The
 * fields after them belong to the runtime: lifted code reads only pc, time
 * and the frame stack.
 */
struct rl_ctx {
    /** @brief r0 to r31. */
    uint32_t r[32];
    /** @brief HI and LO. */
    uint32_t hi, lo;
    /** @brief BadVAddr (COP0 8), Status (COP0 12), Cause (COP0 13), EPC (COP0 14). */
    uint32_t cp0_bad_vaddr, cp0_status, cp0_cause, cp0_epc;
    /** @brief The LL/SC link bit. */
    uint8_t ll_bit;
    /** @brief Unused. */
    uint8_t pad0[7];
    /** @brief The physical address of the last LL. */
    uint64_t ll_addr;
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
    /** @brief Guest cycle clock (the PSP layer keeps its budget unbounded). */
    rl_time time;
    /** @brief The guest layer's machine. */
    RL_PTR(void *, machine);
    /** @brief Open entries of shadow. */
    uint32_t depth;
    /** @brief Unused. */
    uint32_t pad1;
    /** @brief Return addresses of the open host frames of lifted calls, innermost last. */
    uint64_t shadow[RL_ALLEGREX_SHADOW];
};

#define RL_ALLEGREX_SLOT_ASSERT(name, field, bits)                                                                     \
    _Static_assert(sizeof(((rl_ctx *)0)->field) * 8 == ((bits) < 8 ? 8 : (bits)), #name " width");
RL_ALLEGREX_SLOTS(RL_ALLEGREX_SLOT_ASSERT)
#undef RL_ALLEGREX_SLOT_ASSERT

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, hi) == 128, "hi");
_Static_assert(offsetof(rl_ctx, ll_bit) == 152, "ll_bit");
_Static_assert(offsetof(rl_ctx, ll_addr) == 160, "ll_addr");
_Static_assert(offsetof(rl_ctx, pc) == 168, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 176, "pend");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_ALLEGREX_COMMON_OFFSET 176u
/** @brief log2 of the dispatch granule: instructions are words. */
#define RL_ALLEGREX_CODE_SHIFT 2u

_Static_assert(offsetof(rl_ctx, disp_count) == RL_ALLEGREX_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_ALLEGREX_COMMON_OFFSET, "common block size");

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
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a)
{
    uint64_t v;
    memcpy(&v, mem + a, sizeof v);
    return v;
}
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + a, &v, sizeof v); }

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
/** @brief Closes the innermost host frame: the target of rl_indirect for a return. */
RL_RUNTIME_API uint64_t rl_allegrex_return(rl_ctx *c, uint8_t *mem);

/** @brief The host function for guest address target, or NULL when none is mapped. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = (target - c->disp_lo) >> RL_ALLEGREX_CODE_SHIFT;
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

/** @brief Indirect call or jump: a transfer to the return address of the innermost open host frame returns from it. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    if (c->depth - 1u < RL_ALLEGREX_SHADOW && c->shadow[c->depth - 1u] == target)
        return rl_allegrex_return;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: rl_indirect, but NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    if (c->depth - 1u < RL_ALLEGREX_SHADOW && c->shadow[c->depth - 1u] == target)
        return rl_allegrex_return;
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->pc and the guest address of the transferring instruction in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief A lifted call that returns to ret opens a host frame. */
static inline void rl_allegrex_call(rl_ctx *c, uint64_t ret)
{
    if (c->depth < RL_ALLEGREX_SHADOW)
        c->shadow[c->depth] = ret;
    c->depth++;
}

/** @brief Stops the guest at pc with an undefined instruction. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

#endif
