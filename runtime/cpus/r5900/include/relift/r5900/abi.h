/**
 * @file relift/r5900/abi.h
 * @brief Runtime ABI contract between relift-emitted C for R5900 guest code
 * (the PlayStation 2's EE core) and the relift C runtime: the register
 * context in relift-cpu-mips's r5900 slot order, little-endian guest memory
 * at physical addresses (32 MiB of RAM, then the 16 KiB scratchpad),
 * dispatch with a return address stack, and the entries lifted code calls.
 *
 * The register slots follow relift-cpu-mips's register file
 * (cpus/mips/src/r5900/regs.rs): RL_R5900_SLOTS lists them in slot order
 * with the context field that holds each one and its IR width, and
 * cpus/mips/tests/ctx_layout.rs checks the list against the register file.
 *
 * Calls and returns are as on the R3000A layer: JAL and JALR are host calls
 * (rl_r5900_call), and a computed jump to the address on top of the frame
 * stack returns from the host frame (rl_indirect).
 */
#ifndef RELIFT_R5900_ABI_H
#define RELIFT_R5900_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_r5900_dispatch_miss
#define rl_dispatch_jump_miss rl_r5900_dispatch_jump_miss
#define rl_undefined rl_r5900_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Entries of the return address stack (rl_ctx.shadow). */
#define RL_R5900_SHADOW 1024u

/**
 * @brief The register slots of relift-cpu-mips's r5900 profile in slot
 * order: X(model name, rl_ctx field, IR width in bits).
 */
#define RL_R5900_SLOTS(X) \
    X(r0, r[0], 128) \
    X(r1, r[1], 128) \
    X(r2, r[2], 128) \
    X(r3, r[3], 128) \
    X(r4, r[4], 128) \
    X(r5, r[5], 128) \
    X(r6, r[6], 128) \
    X(r7, r[7], 128) \
    X(r8, r[8], 128) \
    X(r9, r[9], 128) \
    X(r10, r[10], 128) \
    X(r11, r[11], 128) \
    X(r12, r[12], 128) \
    X(r13, r[13], 128) \
    X(r14, r[14], 128) \
    X(r15, r[15], 128) \
    X(r16, r[16], 128) \
    X(r17, r[17], 128) \
    X(r18, r[18], 128) \
    X(r19, r[19], 128) \
    X(r20, r[20], 128) \
    X(r21, r[21], 128) \
    X(r22, r[22], 128) \
    X(r23, r[23], 128) \
    X(r24, r[24], 128) \
    X(r25, r[25], 128) \
    X(r26, r[26], 128) \
    X(r27, r[27], 128) \
    X(r28, r[28], 128) \
    X(r29, r[29], 128) \
    X(r30, r[30], 128) \
    X(r31, r[31], 128) \
    X(HI, hi, 64) \
    X(LO, lo, 64) \
    X(HI1, hi1, 64) \
    X(LO1, lo1, 64) \
    X(SA, sa, 32) \
    X(CP0Status, cp0_status, 32) \
    X(CP0Cause, cp0_cause, 32) \
    X(CP0EPC, cp0_epc, 64) \
    X(CP0BadVAddr, cp0_bad_vaddr, 64) \
    X(CP0ErrorEPC, cp0_error_epc, 64) \
    X(f0, f[0], 32) \
    X(f1, f[1], 32) \
    X(f2, f[2], 32) \
    X(f3, f[3], 32) \
    X(f4, f[4], 32) \
    X(f5, f[5], 32) \
    X(f6, f[6], 32) \
    X(f7, f[7], 32) \
    X(f8, f[8], 32) \
    X(f9, f[9], 32) \
    X(f10, f[10], 32) \
    X(f11, f[11], 32) \
    X(f12, f[12], 32) \
    X(f13, f[13], 32) \
    X(f14, f[14], 32) \
    X(f15, f[15], 32) \
    X(f16, f[16], 32) \
    X(f17, f[17], 32) \
    X(f18, f[18], 32) \
    X(f19, f[19], 32) \
    X(f20, f[20], 32) \
    X(f21, f[21], 32) \
    X(f22, f[22], 32) \
    X(f23, f[23], 32) \
    X(f24, f[24], 32) \
    X(f25, f[25], 32) \
    X(f26, f[26], 32) \
    X(f27, f[27], 32) \
    X(f28, f[28], 32) \
    X(f29, f[29], 32) \
    X(f30, f[30], 32) \
    X(f31, f[31], 32) \
    X(FACC, facc, 32) \
    X(FCR31, fcr31, 32) \
    X(vf0, vf[0], 128) \
    X(vf1, vf[1], 128) \
    X(vf2, vf[2], 128) \
    X(vf3, vf[3], 128) \
    X(vf4, vf[4], 128) \
    X(vf5, vf[5], 128) \
    X(vf6, vf[6], 128) \
    X(vf7, vf[7], 128) \
    X(vf8, vf[8], 128) \
    X(vf9, vf[9], 128) \
    X(vf10, vf[10], 128) \
    X(vf11, vf[11], 128) \
    X(vf12, vf[12], 128) \
    X(vf13, vf[13], 128) \
    X(vf14, vf[14], 128) \
    X(vf15, vf[15], 128) \
    X(vf16, vf[16], 128) \
    X(vf17, vf[17], 128) \
    X(vf18, vf[18], 128) \
    X(vf19, vf[19], 128) \
    X(vf20, vf[20], 128) \
    X(vf21, vf[21], 128) \
    X(vf22, vf[22], 128) \
    X(vf23, vf[23], 128) \
    X(vf24, vf[24], 128) \
    X(vf25, vf[25], 128) \
    X(vf26, vf[26], 128) \
    X(vf27, vf[27], 128) \
    X(vf28, vf[28], 128) \
    X(vf29, vf[29], 128) \
    X(vf30, vf[30], 128) \
    X(vf31, vf[31], 128) \
    X(vi0, vi[0], 16) \
    X(vi1, vi[1], 16) \
    X(vi2, vi[2], 16) \
    X(vi3, vi[3], 16) \
    X(vi4, vi[4], 16) \
    X(vi5, vi[5], 16) \
    X(vi6, vi[6], 16) \
    X(vi7, vi[7], 16) \
    X(vi8, vi[8], 16) \
    X(vi9, vi[9], 16) \
    X(vi10, vi[10], 16) \
    X(vi11, vi[11], 16) \
    X(vi12, vi[12], 16) \
    X(vi13, vi[13], 16) \
    X(vi14, vi[14], 16) \
    X(vi15, vi[15], 16) \
    X(VU_ACC, vu_acc, 128) \
    X(VU_STATUS, vu_status, 32) \
    X(VU_MAC, vu_mac, 32) \
    X(VU_CLIP, vu_clip, 32) \
    X(VU_R, vu_r, 32) \
    X(VU_I, vu_i, 32) \
    X(VU_Q, vu_q, 32) \
    X(VU_VI24, vu_vi24, 32) \
    X(VU_CMSAR0, vu_cmsar0, 32) \
    X(VU_CMSAR1, vu_cmsar1, 32)

/** @brief The guard codes of relift-cpu-mips (cpus/mips/src/common/rt.rs): EXC + ExcCode, plus IN_DELAY in a delay slot. */
enum {
    RL_R5900_GUARD_EXC = 0x1000,
    RL_R5900_GUARD_IN_DELAY = 0x100,
};

/**
 * @brief Guest thread context. The fields from r to vu_cmsar1 are
 * relift-cpu-mips's register slots (RL_R5900_SLOTS); r[0] stays 0. The
 * fields after them belong to the runtime: lifted code reads only pc, time
 * and the frame stack.
 */
struct rl_ctx {
    /** @brief r0 to r31, 128 bits each. */
    rl_u128 r[32];
    /** @brief HI and LO (pipeline 0), HI1 and LO1 (pipeline 1). */
    uint64_t hi, lo, hi1, lo1;
    /** @brief SA, Status (COP0 12), Cause (COP0 13). */
    uint32_t sa, cp0_status, cp0_cause, pad0;
    /** @brief EPC (COP0 14), BadVAddr (COP0 8), ErrorEPC (COP0 30). */
    uint64_t cp0_epc, cp0_bad_vaddr, cp0_error_epc;
    /** @brief The FPU's registers. */
    uint32_t f[32];
    /** @brief The FPU's accumulator and FCR31. */
    uint32_t facc, fcr31;
    /** @brief VU0's vector registers. */
    rl_u128 vf[32];
    /** @brief VU0's integer registers. */
    uint16_t vi[16];
    /** @brief VU0's accumulator. */
    rl_u128 vu_acc;
    /** @brief VU0's control registers the lifter keeps. */
    uint32_t vu_status, vu_mac, vu_clip, vu_r, vu_i, vu_q, vu_vi24, vu_cmsar0, vu_cmsar1, pad1;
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
    /** @brief Guest cycle clock (the EE layer keeps its budget unbounded). */
    rl_time time;
    /** @brief The guest layer's machine. */
    RL_PTR(void *, machine);
    /** @brief Open entries of shadow. */
    uint32_t depth;
    /** @brief Unused. */
    uint32_t pad2;
    /** @brief Return addresses of the open host frames of lifted calls, innermost last. */
    uint64_t shadow[RL_R5900_SHADOW];
};

#define RL_R5900_SLOT_ASSERT(name, field, bits)                                                                        \
    _Static_assert(sizeof(((rl_ctx *)0)->field) * 8 == (bits), #name " width");
RL_R5900_SLOTS(RL_R5900_SLOT_ASSERT)
#undef RL_R5900_SLOT_ASSERT

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, hi) == 512, "hi");
_Static_assert(offsetof(rl_ctx, f) == 584, "f");
_Static_assert(offsetof(rl_ctx, vf) == 720, "vf");
_Static_assert(offsetof(rl_ctx, vu_acc) == 1264, "vu_acc");
_Static_assert(offsetof(rl_ctx, pc) == 1320, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 1328, "pend");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_R5900_COMMON_OFFSET 1328u
/** @brief log2 of the dispatch granule: instructions are words. */
#define RL_R5900_CODE_SHIFT 2u

_Static_assert(offsetof(rl_ctx, disp_count) == RL_R5900_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count),
               "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_R5900_COMMON_OFFSET, "common block size");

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
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a)
{
    rl_u128 v;
    memcpy(&v, mem + a, sizeof v);
    return v;
}
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + a, &v, sizeof v); }
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + a, &v, sizeof v); }

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
/** @brief Closes the innermost host frame: the target of rl_indirect for a return. */
RL_RUNTIME_API uint64_t rl_r5900_return(rl_ctx *c, uint8_t *mem);

/** @brief The host function for guest address target, or NULL when none is mapped. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = (target - c->disp_lo) >> RL_R5900_CODE_SHIFT;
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
    if (c->depth - 1u < RL_R5900_SHADOW && c->shadow[c->depth - 1u] == target)
        return rl_r5900_return;
    return rl_lookup(c, target);
}

/** @brief The lookup of RL_JUMP: rl_indirect, but NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    if (c->depth - 1u < RL_R5900_SHADOW && c->shadow[c->depth - 1u] == target)
        return rl_r5900_return;
    return rl_find(c, target);
}

/** @brief The miss path of RL_JUMP: the target is in c->pc and the guest address of the transferring instruction in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief A lifted call that returns to ret opens a host frame. */
static inline void rl_r5900_call(rl_ctx *c, uint64_t ret)
{
    if (c->depth < RL_R5900_SHADOW)
        c->shadow[c->depth] = ret;
    c->depth++;
}

/** @brief Stops the guest at pc with an undefined instruction. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

#endif
