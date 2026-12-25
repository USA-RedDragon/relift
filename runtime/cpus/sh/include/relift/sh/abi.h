/**
 * @file relift/sh/abi.h
 * @brief Runtime ABI contract between relift-emitted C for SuperH (SH-2 and
 * SH-4) guest code and the relift C runtime: the register context, the guest
 * cycle clock (CPU clocks), dispatch, the interrupt model and the entries
 * lifted code calls.
 *
 * Every lifted translation unit for a SuperH guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. Any change to a type, layout, signature or constant here
 * bumps RL_ABI_VERSION.
 *
 * Guest addresses that name lifted code (cpus/sh/src/lift): an instruction
 * at its 32-bit address; RL_SH_ENTRY_EXCEPTION plus a vector number is the
 * entry block of an exception the runtime raises (SR and ret stacked,
 * the mask kept), RL_SH_ENTRY_INTERRUPT plus a vector number the entry block
 * of an interrupt (the mask becomes level). Entry blocks sit above 4 GiB, so
 * a program registers its units over code windows (rl_units_register_windows)
 * and builds its lifted code with RL_CODE_WINDOWS defined. SH-2 guest memory
 * is big endian.
 *
 * The SH-4 (rl_sh4_cpu, little endian) shares the context and appends its
 * own registers after the SH-2's. Its entry blocks follow the SH-4's
 * exception processing instead (cpus/sh/sail/sh4.sail): SR to SSR, the
 * return address to SPC and R15 to SGR, then MD, RB and BL set and a jump to
 * VBR plus 0x100 (general), 0x400 (TLB miss) or 0x600 (interrupt); the
 * vector is the EXPEVT or INTEVT code divided by 32 and nothing is stacked.
 */
#ifndef RELIFT_SH_ABI_H
#define RELIFT_SH_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_sh_dispatch_miss
#define rl_dispatch_jump_miss rl_sh_dispatch_jump_miss
#define rl_undefined rl_sh_undefined
#define rl_trap rl_sh_trap

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The address of the entry blocks (cpus/sh ENTRY). */
#define RL_SH_ENTRY UINT64_C(0x100000000)
/** @brief The entry block of exception vector v: SR and ret stacked, the mask kept. */
#define RL_SH_ENTRY_EXCEPTION(v) (RL_SH_ENTRY | ((uint64_t)(v) & 0xFFu))
/** @brief The entry block of interrupt vector v: SR and ret stacked, the mask set to level. */
#define RL_SH_ENTRY_INTERRUPT(v) (RL_SH_ENTRY | 0x100u | ((uint64_t)(v) & 0xFFu))

/** @brief Vector numbers the CPU itself uses. */
#define RL_SH_VEC_POWER_ON_PC 0u
#define RL_SH_VEC_POWER_ON_SP 1u
#define RL_SH_VEC_MANUAL_PC 2u
#define RL_SH_VEC_MANUAL_SP 3u
#define RL_SH_VEC_ILLEGAL 4u
#define RL_SH_VEC_SLOT_ILLEGAL 6u
#define RL_SH_VEC_CPU_ADDRESS_ERROR 9u
#define RL_SH_VEC_DMA_ADDRESS_ERROR 10u
#define RL_SH_VEC_NMI 11u
#define RL_SH_VEC_USER_BREAK 12u

/** @brief SR bits as the CPU has them; sr holds M, Q, S and T, imask the mask (bits 7-4). */
#define RL_SH_SR_M 0x200u
#define RL_SH_SR_Q 0x100u
#define RL_SH_SR_S 0x002u
#define RL_SH_SR_T 0x001u
#define RL_SH_SR_FLAGS (RL_SH_SR_M | RL_SH_SR_Q | RL_SH_SR_S | RL_SH_SR_T)

/**
 * @brief The machine around the CPU, as the SH layer sees it. The guest layer
 * (or the SH7604 layer, rl_sh7604_bind) fills one in and gives it to
 * rl_sh_attach; it must outlive the thread. Every callback is optional.
 */
typedef struct rl_sh_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The scheduler line this CPU's interrupt request raises; routed to the CPU by rl_sh_attach. */
    uint32_t line;
    /**
     * @brief The interrupt acknowledge of level (1 to 15, or 16 for NMI): the vector number of the source
     * taken. NULL takes the auto-vector of an IRL level (64 + level / 2) and 11 for NMI.
     */
    uint32_t (*ack)(void *opaque, uint32_t level);
    /** @brief A longword read of guest memory at addr (the stacked PC after RTE). NULL reads mem directly. */
    uint32_t (*read32)(void *opaque, uint32_t addr);
    /**
     * @brief The level (1 to 15) of the highest request the interrupt controller holds above imask, or 0. Set, it
     * replaces the level rl_sh_irq stores, so a controller that keeps its own requests (the SH-4's INTC) is asked
     * at every sync point instead of pushing levels. On the SH-4, ack then answers the INTEVT code.
     */
    uint32_t (*pending)(void *opaque, uint32_t imask);
    /**
     * @brief The CPU's effective mask changed to mask (0 to 15, or 16 while the SH-4's SR.BL blocks interrupts): a
     * controller that owns the line (pending set) raises it only for a request above mask, so SLEEP waits for one.
     */
    void (*set_mask)(void *opaque, uint32_t mask);
    /** @brief SH-4: the runtime raises exception code expevt (the machine's copy of CCN.EXPEVT). */
    void (*exception)(void *opaque, uint32_t expevt);
    /** @brief SH-4 PREF to the store queue area: writes the queue addr selects to memory. NULL stops the guest. */
    void (*sq_flush)(void *opaque, uint32_t addr);
} rl_sh_ints;

/** @brief rl_ctx.variant of an SH-2 context. */
#define RL_SH_VARIANT_SH2 0u
/** @brief rl_ctx.variant of an SH-4 context. */
#define RL_SH_VARIANT_SH4 1u

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (docs/abi.md,
 * "Locals and the context"), in the order of relift-cpu-sh's register slots
 * (cpus/sh/src/regs.rs) and named as the frontend's homes: r0-r15, sr (M, Q,
 * S and T at their SR bits), imask (SR bits 7-4), gbr, vbr, mach, macl, pr,
 * then ret and level, the inputs of an entry block (the address it stacks
 * and the mask it sets), which the runtime stores before it runs one.
 * pstate is 0 running, 1 sleeping. irq_level is the request the machine
 * asserts (rl_sh_irq) and nmi_edge a latched NMI not yet taken. The SH-4
 * appends its state after ints, in the order of relift-cpu-sh's SH-4 slots;
 * nothing before it moves, and an SH-2 leaves it zero. On the SH-4, sr also
 * holds MD, RB, BL and FD at their SR bits, R0 to R7 are the bank in use
 * and r0_bank to r7_bank the other, fr0 to fr15 the FPU bank FPSCR.FR
 * selects and xf0 to xf15 the other.
 */
struct rl_ctx {
    /** @brief R0-R15; R15 is the stack pointer. */
    uint32_t r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14, r15;
    /** @brief SR without the mask: M, Q, S, T at their SR bits. */
    uint32_t sr;
    /** @brief The interrupt mask, SR bits 7-4, as 0 to 15. */
    uint8_t imask;
    /** @brief The CPU: RL_SH_VARIANT_SH2 or RL_SH_VARIANT_SH4, set by the descriptor's context init. */
    uint8_t variant;
    /** @brief Reserved, zero. */
    uint8_t reserved0[2];
    /** @brief Global base register. */
    uint32_t gbr;
    /** @brief Vector base register. */
    uint32_t vbr;
    /** @brief Multiply-accumulate high. */
    uint32_t mach;
    /** @brief Multiply-accumulate low. */
    uint32_t macl;
    /** @brief Procedure register. */
    uint32_t pr;
    /** @brief The return address the next entry block stacks. */
    uint32_t ret;
    /** @brief The mask the next interrupt entry block sets. */
    uint8_t level;
    /** @brief 0 running, 1 sleeping (SLEEP). */
    uint8_t pstate;
    /** @brief A latched NMI not yet taken. */
    uint8_t nmi_edge;
    /** @brief The interrupt level the machine asserts (rl_sh_irq), 0 for none. */
    uint8_t irq_level;
    /** @brief Reserved, zero. */
    uint32_t reserved1;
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
    /** @brief Guest cycle clock in CPU clocks. */
    rl_time time;
    /** @brief The machine (rl_sh_attach), or NULL. */
    RL_PTR(const rl_sh_ints *, ints);
    /** @brief SH-4: SR saved by exception entry. */
    uint32_t ssr;
    /** @brief SH-4: the return address saved by exception entry. */
    uint32_t spc;
    /** @brief SH-4: R15 saved by exception entry. */
    uint32_t sgr;
    /** @brief SH-4: debug base register. */
    uint32_t dbr;
    /** @brief SH-4: TRAPA's immediate times four. */
    uint32_t tra;
    /** @brief SH-4: the code of the last exception or reset. */
    uint32_t expevt;
    /** @brief SH-4: the code of the last interrupt. */
    uint32_t intevt;
    /** @brief SH-4: R0 to R7 of the bank not in use. */
    union {
        struct {
            uint32_t r0_bank, r1_bank, r2_bank, r3_bank, r4_bank, r5_bank, r6_bank, r7_bank;
        };
        uint32_t rbank[8];
    };
    /** @brief SH-4: FPU status and control. */
    uint32_t fpscr;
    /** @brief SH-4: FPU communication register. */
    uint32_t fpul;
    /** @brief SH-4: FR0 to FR15, the bank FPSCR.FR selects. */
    union {
        struct {
            uint32_t fr0, fr1, fr2, fr3, fr4, fr5, fr6, fr7, fr8, fr9, fr10, fr11, fr12, fr13, fr14, fr15;
        };
        uint32_t fr[16];
    };
    /** @brief SH-4: XF0 to XF15, the other FPU bank. */
    union {
        struct {
            uint32_t xf0, xf1, xf2, xf3, xf4, xf5, xf6, xf7, xf8, xf9, xf10, xf11, xf12, xf13, xf14, xf15;
        };
        uint32_t xf[16];
    };
    /** @brief Reserved, zero. */
    uint32_t reserved2;
};

_Static_assert(offsetof(rl_ctx, r0) == 0, "r0");
_Static_assert(offsetof(rl_ctx, r15) == 60, "r15");
_Static_assert(offsetof(rl_ctx, sr) == 64, "sr");
_Static_assert(offsetof(rl_ctx, imask) == 68, "imask");
_Static_assert(offsetof(rl_ctx, variant) == 69, "variant");
_Static_assert(offsetof(rl_ctx, gbr) == 72, "gbr");
_Static_assert(offsetof(rl_ctx, vbr) == 76, "vbr");
_Static_assert(offsetof(rl_ctx, mach) == 80, "mach");
_Static_assert(offsetof(rl_ctx, macl) == 84, "macl");
_Static_assert(offsetof(rl_ctx, pr) == 88, "pr");
_Static_assert(offsetof(rl_ctx, ret) == 92, "ret");
_Static_assert(offsetof(rl_ctx, level) == 96, "level");
_Static_assert(offsetof(rl_ctx, pstate) == 97, "pstate");
_Static_assert(offsetof(rl_ctx, nmi_edge) == 98, "nmi_edge");
_Static_assert(offsetof(rl_ctx, irq_level) == 99, "irq_level");
_Static_assert(offsetof(rl_ctx, pc) == 104, "pc");
_Static_assert(offsetof(rl_ctx, pend) == 112, "pend");
_Static_assert(offsetof(rl_ctx, time) == 168, "time");
_Static_assert(offsetof(rl_ctx, ints) == 184, "ints");
_Static_assert(offsetof(rl_ctx, ssr) == 192, "ssr");
_Static_assert(offsetof(rl_ctx, intevt) == 216, "intevt");
_Static_assert(offsetof(rl_ctx, r0_bank) == 220, "r0_bank");
_Static_assert(offsetof(rl_ctx, r7_bank) == 248, "r7_bank");
_Static_assert(offsetof(rl_ctx, fpscr) == 252, "fpscr");
_Static_assert(offsetof(rl_ctx, fpul) == 256, "fpul");
_Static_assert(offsetof(rl_ctx, fr0) == 260, "fr0");
_Static_assert(offsetof(rl_ctx, fr15) == 320, "fr15");
_Static_assert(offsetof(rl_ctx, xf0) == 324, "xf0");
_Static_assert(offsetof(rl_ctx, xf15) == 384, "xf15");
_Static_assert(sizeof(rl_ctx) == 392, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 8, "rl_ctx alignment");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_SH_COMMON_OFFSET 112u
/** @brief Offset of the rl_time clock in rl_ctx. */
#define RL_SH_TIME_OFFSET 168u
/** @brief log2 of the dispatch granule: byte addresses, since entry blocks sit at odd ones. */
#define RL_SH_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_SH_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_SH_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_SH_COMMON_OFFSET, "common block size");

/** @brief Guest memory accessors the lifted code uses; it swaps them for the guest's big-endian accesses. */
#include <relift/memory_le.h>

/** @brief SH-4 SR bits the context keeps in sr besides the SH-2's: MD, RB, BL and FD. */
#define RL_SH4_SR_MD 0x40000000u
#define RL_SH4_SR_RB 0x20000000u
#define RL_SH4_SR_BL 0x10000000u
#define RL_SH4_SR_FD 0x00008000u
#define RL_SH4_SR_FLAGS (RL_SH_SR_FLAGS | RL_SH4_SR_MD | RL_SH4_SR_RB | RL_SH4_SR_BL | RL_SH4_SR_FD)
/** @brief FPSCR.FR (bit 21): which FPU bank FR0 to FR15 name. */
#define RL_SH4_FPSCR_FR 0x00200000u
/** @brief FPSCR after a reset: DN set, round to zero (cpus/sh FPSCR_RESET). */
#define RL_SH4_FPSCR_RESET 0x00040001u
/** @brief The FPSCR bits a lifted FPU block is specialised on: SZ, PR, DN and RM (cpus/sh FPSCR_MODE_BITS). */
#define RL_SH4_FPSCR_MODE_BITS 0x001C0003u

/** @brief Guard codes of SH-4 lifted code (cpus/sh FPU_DISABLED, SLOT_FPU_DISABLED, FPSCR_MODE). */
#define RL_SH4_GUARD_FPU_DISABLED 0x800u
#define RL_SH4_GUARD_SLOT_FPU_DISABLED 0x820u
#define RL_SH4_GUARD_FPSCR_MODE 0x10000u

/** @brief SH-4 EXPEVT and INTEVT codes the runtime raises. */
#define RL_SH4_EXPEVT_POWER_ON 0x000u
#define RL_SH4_EXPEVT_MANUAL 0x020u
#define RL_SH4_EXPEVT_FPU_DISABLED 0x800u
#define RL_SH4_EXPEVT_SLOT_FPU_DISABLED 0x820u
#define RL_SH4_INTEVT_NMI 0x1C0u
/** @brief The INTEVT code of IRL level l (1 to 15) with ICR.IRLM 0: 0x200 + 0x20 * (15 - l). */
#define RL_SH4_INTEVT_IRL(l) (0x200u + 0x20u * (15u - ((uint32_t)(l) & 15u)))

/** @brief The SR of c. */
static inline uint32_t rl_sh_sr(const rl_ctx *c) { return (c->sr & RL_SH_SR_FLAGS) | (uint32_t)(c->imask & 15u) << 4; }
/** @brief Sets the SR of c. */
static inline void rl_sh_set_sr(rl_ctx *c, uint32_t sr)
{
    c->sr = sr & RL_SH_SR_FLAGS;
    c->imask = (uint8_t)(sr >> 4 & 15u);
}

/** @brief The SR of an SH-4 context c, with MD, RB, BL and FD. */
static inline uint32_t rl_sh4_sr(const rl_ctx *c) { return (c->sr & RL_SH4_SR_FLAGS) | (uint32_t)(c->imask & 15u) << 4; }

/**
 * @brief Sets the SR of an SH-4 context as LDC SR does (sh4.sail SetSR): RB keeps MD and RB, and a change of it
 * swaps R0 to R7 with r0_bank to r7_bank.
 */
static inline void rl_sh4_set_sr(rl_ctx *c, uint32_t sr)
{
    uint32_t old = c->sr & RL_SH4_SR_RB;
    uint32_t rb = (sr & RL_SH4_SR_MD) && (sr & RL_SH4_SR_RB) ? RL_SH4_SR_RB : 0u;
    c->sr = (sr & (RL_SH4_SR_FLAGS & ~RL_SH4_SR_RB)) | rb;
    c->imask = (uint8_t)(sr >> 4 & 15u);
    if (old != rb) {
        uint32_t *r[8] = {&c->r0, &c->r1, &c->r2, &c->r3, &c->r4, &c->r5, &c->r6, &c->r7};
        for (unsigned i = 0; i < 8; i++) {
            uint32_t a = *r[i];
            *r[i] = c->rbank[i];
            c->rbank[i] = a;
        }
    }
}

/** @brief Sets FPSCR of an SH-4 context as LDS FPSCR does: a change of FR swaps fr0 to fr15 with xf0 to xf15. */
static inline void rl_sh4_set_fpscr(rl_ctx *c, uint32_t fpscr)
{
    fpscr &= 0x003FFFFFu;
    if ((c->fpscr ^ fpscr) & RL_SH4_FPSCR_FR) {
        for (unsigned i = 0; i < 16; i++) {
            uint32_t a = c->fr[i];
            c->fr[i] = c->xf[i];
            c->xf[i] = a;
        }
    }
    c->fpscr = fpscr;
}

/** @brief Dispatch miss handler. Reads the target from c->pc and stops with a report. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
#if defined(RL_CODE_WINDOWS)
    uint64_t i = rl_code_index(target) - c->disp_lo;
#else
    uint64_t i = target - c->disp_lo;
#endif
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

/** @brief The miss path of RL_JUMP: the target is in c->pc and the transferring instruction's address in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief The guest executes an instruction the lifter cannot lift: reports it with the registers and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A trap the lifter placed for an operation with no lifted meaning: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief SLEEP (the intrinsic sh_sleep), after its clocks: the CPU waits, its clock moving through the scheduler,
 * until an interrupt above c->imask (or an NMI) is pending; the sync point that ends the block takes it. The mask is
 * read from the context: every block that writes it ends in a sync point, which stores it. A SLEEP that nothing can
 * end stops the guest with a report.
 */
RL_RUNTIME_API void rl_sh_sleep(rl_ctx *c, uint8_t *mem);

/**
 * @brief SH-4 PREF @Rn (the intrinsic sh4_pref): in the store queue area (sq nonzero) writes the queue the address
 * selects to memory through rl_sh_ints.sq_flush; elsewhere a prefetch, which changes nothing in a model without a
 * cache. A store queue flush with no hook stops the guest with a report.
 */
RL_RUNTIME_API void rl_sh4_pref(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t sq);

/**
 * @brief SH-4 OCBI, OCBP, OCBWB and MOVCA.L (op 0 to 3, the intrinsic sh4_cache; MOVCA.L after its store). The
 * runtime models no operand cache: every store is in memory at once, so write-back and purge have nothing to write
 * and these are no-ops, also with CCR.ORA set, where the operand cache RAM is a memory of its own that the cache
 * operations do not reach. Not modelled: OCBI dropping a dirty line's data.
 */
RL_RUNTIME_API void rl_sh4_cache(rl_ctx *c, uint8_t *mem, uint32_t op, uint32_t addr);

/** @brief SH-4 LDTLB (the intrinsic sh4_ldtlb): the MMU is not modelled, so it stops the guest with an sh4-ldtlb report. */
RL_RUNTIME_API void rl_sh4_ldtlb(rl_ctx *c, uint8_t *mem);

/**
 * @brief Runs the block whose address is in c->pc (an SH-4 entry block, set by rl_sh4_retake) as a nested call, as
 * rl_sync runs an interrupt entry, and goes on at SPC once the handler's RTE returns. Has the lifted signature.
 */
RL_RUNTIME_API uint64_t rl_sh4_take(rl_ctx *c, uint8_t *mem);

/**
 * @brief A stop for an FPU guard that cannot go on: the block at c->pc was lifted for other FPSCR mode bits
 * (RL_SH4_GUARD_FPSCR_MODE) and no block for the mode in force exists. Stops with an sh4-fpscr-mode report naming
 * the address, FPSCR and its mode bits. Has the lifted signature.
 */
RL_RUNTIME_API uint64_t rl_sh4_fpscr_mode_stop(rl_ctx *c, uint8_t *mem);

/**
 * @brief The function an SH-4 FPU guard of code at the block pc leaves to, with the context stored:
 * RL_SH4_GUARD_FPU_DISABLED and RL_SH4_GUARD_SLOT_FPU_DISABLED take the FPU disabled exception (EXPEVT 0x800 or
 * 0x820, SPC pc) through rl_sh4_take; RL_SH4_GUARD_FPSCR_MODE stops (rl_sh4_fpscr_mode_stop) until discovery lifts
 * a block per mode. The lifted function tail-calls it.
 */
static inline rl_fn rl_sh4_retake(rl_ctx *c, uint64_t pc, uint32_t code)
{
    c->ret = (uint32_t)pc;
    c->level = c->imask;
    if (code == RL_SH4_GUARD_FPU_DISABLED || code == RL_SH4_GUARD_SLOT_FPU_DISABLED) {
        c->pc = RL_SH_ENTRY_EXCEPTION(code >> 5);
        return rl_sh4_take;
    }
    c->pc = pc;
    return rl_sh4_fpscr_mode_stop;
}

#endif
