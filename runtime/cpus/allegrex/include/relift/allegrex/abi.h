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

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_allegrex_dispatch_miss
#define rl_dispatch_jump_miss rl_allegrex_dispatch_jump_miss
#define rl_undefined rl_allegrex_undefined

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
    X(CP0LLAddr, ll_addr, 64) \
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
    X(FCR31, fcr31, 32) \
    X(v0, v[0], 32) \
    X(v1, v[1], 32) \
    X(v2, v[2], 32) \
    X(v3, v[3], 32) \
    X(v4, v[4], 32) \
    X(v5, v[5], 32) \
    X(v6, v[6], 32) \
    X(v7, v[7], 32) \
    X(v8, v[8], 32) \
    X(v9, v[9], 32) \
    X(v10, v[10], 32) \
    X(v11, v[11], 32) \
    X(v12, v[12], 32) \
    X(v13, v[13], 32) \
    X(v14, v[14], 32) \
    X(v15, v[15], 32) \
    X(v16, v[16], 32) \
    X(v17, v[17], 32) \
    X(v18, v[18], 32) \
    X(v19, v[19], 32) \
    X(v20, v[20], 32) \
    X(v21, v[21], 32) \
    X(v22, v[22], 32) \
    X(v23, v[23], 32) \
    X(v24, v[24], 32) \
    X(v25, v[25], 32) \
    X(v26, v[26], 32) \
    X(v27, v[27], 32) \
    X(v28, v[28], 32) \
    X(v29, v[29], 32) \
    X(v30, v[30], 32) \
    X(v31, v[31], 32) \
    X(v32, v[32], 32) \
    X(v33, v[33], 32) \
    X(v34, v[34], 32) \
    X(v35, v[35], 32) \
    X(v36, v[36], 32) \
    X(v37, v[37], 32) \
    X(v38, v[38], 32) \
    X(v39, v[39], 32) \
    X(v40, v[40], 32) \
    X(v41, v[41], 32) \
    X(v42, v[42], 32) \
    X(v43, v[43], 32) \
    X(v44, v[44], 32) \
    X(v45, v[45], 32) \
    X(v46, v[46], 32) \
    X(v47, v[47], 32) \
    X(v48, v[48], 32) \
    X(v49, v[49], 32) \
    X(v50, v[50], 32) \
    X(v51, v[51], 32) \
    X(v52, v[52], 32) \
    X(v53, v[53], 32) \
    X(v54, v[54], 32) \
    X(v55, v[55], 32) \
    X(v56, v[56], 32) \
    X(v57, v[57], 32) \
    X(v58, v[58], 32) \
    X(v59, v[59], 32) \
    X(v60, v[60], 32) \
    X(v61, v[61], 32) \
    X(v62, v[62], 32) \
    X(v63, v[63], 32) \
    X(v64, v[64], 32) \
    X(v65, v[65], 32) \
    X(v66, v[66], 32) \
    X(v67, v[67], 32) \
    X(v68, v[68], 32) \
    X(v69, v[69], 32) \
    X(v70, v[70], 32) \
    X(v71, v[71], 32) \
    X(v72, v[72], 32) \
    X(v73, v[73], 32) \
    X(v74, v[74], 32) \
    X(v75, v[75], 32) \
    X(v76, v[76], 32) \
    X(v77, v[77], 32) \
    X(v78, v[78], 32) \
    X(v79, v[79], 32) \
    X(v80, v[80], 32) \
    X(v81, v[81], 32) \
    X(v82, v[82], 32) \
    X(v83, v[83], 32) \
    X(v84, v[84], 32) \
    X(v85, v[85], 32) \
    X(v86, v[86], 32) \
    X(v87, v[87], 32) \
    X(v88, v[88], 32) \
    X(v89, v[89], 32) \
    X(v90, v[90], 32) \
    X(v91, v[91], 32) \
    X(v92, v[92], 32) \
    X(v93, v[93], 32) \
    X(v94, v[94], 32) \
    X(v95, v[95], 32) \
    X(v96, v[96], 32) \
    X(v97, v[97], 32) \
    X(v98, v[98], 32) \
    X(v99, v[99], 32) \
    X(v100, v[100], 32) \
    X(v101, v[101], 32) \
    X(v102, v[102], 32) \
    X(v103, v[103], 32) \
    X(v104, v[104], 32) \
    X(v105, v[105], 32) \
    X(v106, v[106], 32) \
    X(v107, v[107], 32) \
    X(v108, v[108], 32) \
    X(v109, v[109], 32) \
    X(v110, v[110], 32) \
    X(v111, v[111], 32) \
    X(v112, v[112], 32) \
    X(v113, v[113], 32) \
    X(v114, v[114], 32) \
    X(v115, v[115], 32) \
    X(v116, v[116], 32) \
    X(v117, v[117], 32) \
    X(v118, v[118], 32) \
    X(v119, v[119], 32) \
    X(v120, v[120], 32) \
    X(v121, v[121], 32) \
    X(v122, v[122], 32) \
    X(v123, v[123], 32) \
    X(v124, v[124], 32) \
    X(v125, v[125], 32) \
    X(v126, v[126], 32) \
    X(v127, v[127], 32) \
    X(VFPU_PFXS, vpfx_s, 32) \
    X(VFPU_PFXT, vpfx_t, 32) \
    X(VFPU_PFXD, vpfx_d, 32) \
    X(VFPU_CC, vfpu_cc, 32) \
    X(VFPU_RCX0, vfpu_rcx[0], 32) \
    X(VFPU_RCX1, vfpu_rcx[1], 32) \
    X(VFPU_RCX2, vfpu_rcx[2], 32) \
    X(VFPU_RCX3, vfpu_rcx[3], 32) \
    X(VFPU_RCX4, vfpu_rcx[4], 32) \
    X(VFPU_RCX5, vfpu_rcx[5], 32) \
    X(VFPU_RCX6, vfpu_rcx[6], 32) \
    X(VFPU_RCX7, vfpu_rcx[7], 32)

/** @brief The guard codes of relift-cpu-mips (cpus/mips/src/common/rt.rs): EXC + ExcCode, plus IN_DELAY in a delay slot. */
enum {
    RL_ALLEGREX_GUARD_EXC = 0x1000,
    RL_ALLEGREX_GUARD_IN_DELAY = 0x100,
};

/**
 * @brief Guest thread context. The fields from r to ll_addr and from f to
 * vfpu_rcx are relift-cpu-mips's register slots (RL_ALLEGREX_SLOTS); r[0]
 * stays 0. The other fields belong to the runtime: lifted code reads only
 * pc, time and the frame stack.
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
    /** @brief The FPU registers f0 to f31 (single-precision bits). */
    uint32_t f[32];
    /** @brief The FPU control and status register (FCR31). */
    uint32_t fcr31;
    /** @brief The VFPU registers, slot matrix * 16 + column * 4 + row (single-precision bits). */
    uint32_t v[128];
    /** @brief The VFPU prefixes of the source S, the source T and the destination. */
    uint32_t vpfx_s, vpfx_t, vpfx_d;
    /** @brief The VFPU condition codes. */
    uint32_t vfpu_cc;
    /** @brief The VFPU random generator's state (RCX0 to RCX7, control registers 136 to 143), low 20 bits each. */
    uint32_t vfpu_rcx[8];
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
