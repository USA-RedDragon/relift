/**
 * @file relift/ppc/abi.h
 * @brief Runtime ABI contract between relift-emitted C for PowerPC guest code
 * (Xenon, Gekko, Broadway; 32-bit and 64-bit Linux user code) and the relift C
 * runtime: the register context, dispatch with the return check, the
 * reservation of lwarx and stwcx., and the entries lifted code calls.
 *
 * Every lifted translation unit for a PowerPC guest includes this header. The
 * register slots follow relift-cpu-ppc's register file (cpus/ppc/src/regs.rs)
 * and the homes of its frontend (cpus/ppc/src/frontend.rs). Any change to a
 * type, layout, signature or constant here bumps RL_ABI_VERSION.
 *
 * Byte order: guest memory holds the guest's own (big-endian) order. The
 * accessors below are plain host-order copies; the emitter swaps every
 * big-endian access around them, so a lifted load of a word gives the
 * guest's value.
 *
 * Calls and returns (docs/abi.md section 5.4): PowerPC keeps the return
 * address in LR. A lifted function returns the guest address its blr goes to;
 * a call site goes on only when that is the call's return address and
 * otherwise continues through rl_ppc_ret_elsewhere.
 */
#ifndef RELIFT_PPC_ABI_H
#define RELIFT_PPC_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_ppc_dispatch_miss
#define rl_dispatch_jump_miss rl_ppc_dispatch_jump_miss
#define rl_undefined rl_ppc_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The trap code of `sc` (relift-cpu-ppc SC_TRAP): the pc is after the instruction, the call number in r0. */
#define RL_PPC_TRAP_SC 0x100u
/** @brief The guard code of a trap instruction whose condition holds (relift-cpu-ppc TRAP): the program interrupt at the instruction. */
#define RL_PPC_TRAP_PROGRAM 0x200u
/** @brief The guard code of an estimate whose value no source gives for the CPU (relift-cpu-ppc FP_UNKNOWN). */
#define RL_PPC_TRAP_FP_UNKNOWN 0x300u
/** @brief Guard code of an instruction illegal in the CPU's state (dcbz_l with HID2[LCE] clear): the program interrupt. */
#define RL_PPC_TRAP_ILLEGAL 0x500u
/** @brief Guard code of the alignment interrupt (dcbz_l with HID0[DCE] clear). */
#define RL_PPC_TRAP_ALIGNMENT 0x600u
/** @brief Floating-point unavailable on Gekko: MSR[FP] clear. */
#define RL_PPC_TRAP_FP_UNAVAILABLE 0x800u
#define RL_PPC_SPRS 68u
/** @brief X(slot, name, SPR number) for each plain supervisor SPR slot of rl_ctx.spr. */
#define RL_PPC_SPR_SLOTS(X) \
    X(0, srr0, 26) \
    X(1, srr1, 27) \
    X(2, sprg0, 272) \
    X(3, sprg1, 273) \
    X(4, sprg2, 274) \
    X(5, sprg3, 275) \
    X(6, dar, 19) \
    X(7, dsisr, 18) \
    X(8, sdr1, 25) \
    X(9, ear, 282) \
    X(10, ibat0u, 528) \
    X(11, ibat0l, 529) \
    X(12, ibat1u, 530) \
    X(13, ibat1l, 531) \
    X(14, ibat2u, 532) \
    X(15, ibat2l, 533) \
    X(16, ibat3u, 534) \
    X(17, ibat3l, 535) \
    X(18, dbat0u, 536) \
    X(19, dbat0l, 537) \
    X(20, dbat1u, 538) \
    X(21, dbat1l, 539) \
    X(22, dbat2u, 540) \
    X(23, dbat2l, 541) \
    X(24, dbat3u, 542) \
    X(25, dbat3l, 543) \
    X(26, ibat4u, 560) \
    X(27, ibat4l, 561) \
    X(28, ibat5u, 562) \
    X(29, ibat5l, 563) \
    X(30, ibat6u, 564) \
    X(31, ibat6l, 565) \
    X(32, ibat7u, 566) \
    X(33, ibat7l, 567) \
    X(34, dbat4u, 568) \
    X(35, dbat4l, 569) \
    X(36, dbat5u, 570) \
    X(37, dbat5l, 571) \
    X(38, dbat6u, 572) \
    X(39, dbat6l, 573) \
    X(40, dbat7u, 574) \
    X(41, dbat7l, 575) \
    X(42, wpar, 921) \
    X(43, dmau, 922) \
    X(44, dmal, 923) \
    X(45, mmcr0, 952) \
    X(46, pmc1, 953) \
    X(47, pmc2, 954) \
    X(48, sia, 955) \
    X(49, mmcr1, 956) \
    X(50, pmc3, 957) \
    X(51, pmc4, 958) \
    X(52, ummcr0, 936) \
    X(53, usia, 939) \
    X(54, ummcr1, 940) \
    X(55, hid0, 1008) \
    X(56, hid1, 1009) \
    X(57, iabr, 1010) \
    X(58, hid4, 1011) \
    X(59, dabr, 1013) \
    X(60, l2cr, 1017) \
    X(61, ictc, 1019) \
    X(62, thrm1, 1020) \
    X(63, thrm2, 1021) \
    X(64, thrm3, 1022) \
    X(65, asr, 280) \
    X(66, usda, 943) \
    X(67, sda, 959)

/** @brief Generations of the reservation monitors, one per hashed 16-byte granule (as the arm64 layer's rl_excl_gen). */
#define RL_PPC_EXCL_GENS 65536u

/** @brief The reservation of one guest thread (lwarx, ldarx; stwcx., stdcx.). */
typedef struct rl_excl {
    /** @brief The reserved guest address. */
    uint64_t addr;
    /** @brief The value the reserving load saw. */
    uint64_t lo;
    /** @brief Reserved, zero. */
    uint64_t hi;
    /** @brief Access size in bytes (4, 8); 0 when there is no reservation. */
    uint32_t size;
    /** @brief The generation of the reserved granule's slot when the reservation was made. */
    uint32_t gen;
} rl_excl;

/**
 * @brief Guest thread context.
 *
 * r is GPR0 to GPR31 (64 bits; a 32-bit CPU keeps the high words zero), f
 * the FPRs as doubles and ps1 their paired-single halves (the 750), v the
 * 128 vector registers of Xenon (VMX's 32 then VMX128's 96, element 0 in
 * the high bits). cr holds the 32 condition register bits one byte each (0
 * or 1), ISA bit 32 + i in cr[i].
 */
struct rl_ctx {
    /** @brief The vector registers. */
    rl_u128 v[128];
    /** @brief The general registers. */
    uint64_t r[32];
    /** @brief The floating-point registers. */
    uint64_t f[32];
    /** @brief The second (ps1) halves of the floating-point registers on the 750. */
    uint64_t ps1[32];
    /** @brief The link register. */
    uint64_t lr;
    /** @brief The count register. */
    uint64_t ctr;
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. Also the pc at a trap. */
    uint64_t pc;
    /** @brief Nonzero while a host entry (rl_call_guest) runs on this context; entry_ra is then its return address. */
    uint64_t entry_set;
    /** @brief The return address the innermost host entry (rl_call_guest) was given. */
    uint64_t entry_ra;
    /** @brief The floating-point status and control register. */
    uint32_t fpscr;
    /** @brief The vector status and control register. */
    uint32_t vscr;
    /** @brief The 750's graphics quantization registers. */
    uint32_t gqr[8];
    /** @brief The 750's HID2. */
    uint32_t hid2;
    /** @brief The condition register, one bit per byte. */
    uint8_t cr[32];
    /** @brief XER summary overflow. */
    uint8_t so;
    /** @brief XER overflow. */
    uint8_t ov;
    /** @brief XER carry. */
    uint8_t ca;
    /** @brief XER byte count (7 bits). */
    uint8_t xerbc;
    /** @brief The reservation. */
    rl_excl excl;
    /** @brief VMX's register save mask (SPR 256) on CPUs with VMX: software reads and writes it, nothing else uses it. */
    uint32_t vrsave;
    /** @brief Reserved, zero. */
    uint32_t reserved0;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per word from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address (compact index under RL_CODE_WINDOWS) covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Preemption clock: its budget stays positive while the thread may run on. */
    rl_time time;
    /** @brief The 750's machine state register (privileged guests). */
    uint32_t msr;
    /** @brief The 750's segment registers. */
    uint32_t sr[16];
    /**
     * @brief The 750's plain supervisor SPRs, in relift-cpu-ppc's slot order
     * (cpus/ppc/sail/system.sail SprIndex): RL_PPC_SPR_SLOTS(X) lists them.
     */
    uint32_t spr[RL_PPC_SPRS];
} __attribute__((aligned(16)));

_Static_assert(offsetof(rl_ctx, v) == 0, "v");
_Static_assert(offsetof(rl_ctx, r) == 2048, "r");
_Static_assert(offsetof(rl_ctx, f) == 2304, "f");
_Static_assert(offsetof(rl_ctx, ps1) == 2560, "ps1");
_Static_assert(offsetof(rl_ctx, lr) == 2816, "lr");
_Static_assert(offsetof(rl_ctx, pc) == 2832, "pc");
_Static_assert(offsetof(rl_ctx, fpscr) == 2856, "fpscr");
_Static_assert(offsetof(rl_ctx, cr) == 2900, "cr");
_Static_assert(offsetof(rl_ctx, excl) == 2936, "excl");
_Static_assert(offsetof(rl_ctx, vrsave) == 2968, "vrsave");
_Static_assert(offsetof(rl_ctx, pend) == 2976, "pend");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_PPC_COMMON_OFFSET 2976u
/** @brief log2 of the dispatch granule: PowerPC instructions are 4-byte words. */
#define RL_PPC_CODE_SHIFT 2u

_Static_assert(offsetof(rl_ctx, pend) == RL_PPC_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_PPC_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_PPC_COMMON_OFFSET, "common block size");

/** @brief Guest memory accessors over the host window: host order, any alignment (the emitter swaps big-endian accesses). */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[a]; }
/** @brief A 16-bit load. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, mem + a, 2); return v; }
/** @brief A 32-bit load. */
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
/** @brief A 64-bit load. */
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, mem + a, 8); return v; }
/** @brief A 128-bit load. */
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, mem + a, 16); return v; }
/** @brief An 8-bit store. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
/** @brief A 16-bit store. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, 2); }
/** @brief A 32-bit store. */
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, 4); }
/** @brief A 64-bit store. */
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + a, &v, 8); }
/** @brief A 128-bit store. */
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + a, &v, 16); }

/** @brief sync: a sequentially consistent fence. */
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
/** @brief lwsync and isync's ordering of loads: an acquire fence. */
static inline void rl_dmb_ld(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
/** @brief eieio: a release fence. */
static inline void rl_dmb_st(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }

/**
 * @brief A load under a run-time condition, the intrinsic ppc.load_if (the
 * quantized loads, lvrx): the bytes bytes at a, big-endian, as the low bytes
 * of the result when cond is set, else 0 without touching guest memory.
 */
static inline rl_u128 rl_ppc_load_if(const uint8_t *mem, unsigned cond, uint64_t a, unsigned bytes)
{
    rl_u128 v = 0;
    if (!cond)
        return 0;
    for (unsigned i = 0; i < bytes; i++)
        v = v << 8 | mem[a + i];
    return v;
}

/** @brief A store under a run-time condition, the intrinsic ppc.store_if: the low bytes bytes of v at a, big-endian, when cond is set. */
static inline void rl_ppc_store_if(uint8_t *mem, unsigned cond, uint64_t a, rl_u128 v, unsigned bytes)
{
    if (!cond)
        return;
    for (unsigned i = 0; i < bytes; i++)
        mem[a + i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
}

/** @brief Order selector of the reservation helpers: no ordering. */
#define RL_ORD_PLAIN 0
/** @brief Sequentially consistent. */
#define RL_ORD_SC 1

/**
 * @brief The reservation generations (runtime/cpus/ppc/ppc.c). A successful
 * stwcx. or stdcx. bumps its granule's counter, so a conditional store fails
 * when another one succeeded on the granule since the reserving load, even
 * if the value is back (the ABA a value compare alone passes). Bit 0 is the
 * lock a conditional store holds from its check to the end of its swap.
 */
RL_RUNTIME_API extern uint32_t rl_ppc_excl_gen[RL_PPC_EXCL_GENS];

/** @brief The generation slot of the granule holding guest address a. */
static inline uint32_t *rl_ppc_excl_slot(uint64_t a) { return &rl_ppc_excl_gen[(a >> 4) & (RL_PPC_EXCL_GENS - 1u)]; }

/** @brief Takes the granule's lock; returns the generation it held. */
static inline uint32_t rl_ppc_excl_lock(uint64_t a)
{
    uint32_t *g = rl_ppc_excl_slot(a);
    for (;;) {
        uint32_t v = __atomic_load_n(g, __ATOMIC_RELAXED);
        if (!(v & 1u) && __atomic_compare_exchange_n(g, &v, v | 1u, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return v;
    }
}

/** @brief Gives the lock back, the generation one step on when the store happened. */
static inline void rl_ppc_excl_unlock(uint64_t a, uint32_t gen, int wrote)
{
    __atomic_store_n(rl_ppc_excl_slot(a), gen + (wrote ? 2u : 0u), __ATOMIC_RELEASE);
}

/** @brief lwarx and ldarx (size 4, 8): the load, host order, and the reservation. */
static inline uint64_t rl_ldx(rl_excl *m, const uint8_t *mem, uint64_t a, unsigned size, int ord)
{
    const void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    uint64_t v;
    m->gen = __atomic_load_n(rl_ppc_excl_slot(a), __ATOMIC_SEQ_CST) & ~1u;
    v = size == 4 ? __atomic_load_n((const uint32_t *)p, o) : __atomic_load_n((const uint64_t *)p, o);
    m->addr = a;
    m->lo = v;
    m->hi = 0;
    m->size = size;
    return v;
}

/** @brief stwcx. and stdcx. (size 4, 8): stores v (host order) if the reservation holds a; 0 when it stored, 1 when not. The reservation is cleared either way. */
static inline uint32_t rl_stx(rl_excl *m, uint8_t *mem, uint64_t a, unsigned size, uint64_t v, int ord)
{
    void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    uint32_t held = m->size == size && m->addr == a;
    uint64_t e = m->lo;
    m->size = 0;
    if (!held)
        return 1;
    uint32_t gen = rl_ppc_excl_lock(a);
    if (gen != m->gen) {
        rl_ppc_excl_unlock(a, gen, 0);
        return 1;
    }
    int ok;
    if (size == 4) {
        uint32_t x = (uint32_t)e;
        ok = __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, __ATOMIC_RELAXED);
    } else {
        ok = __atomic_compare_exchange_n((uint64_t *)p, &e, v, 0, o, __ATOMIC_RELAXED);
    }
    rl_ppc_excl_unlock(a, gen, ok);
    return !ok;
}

/** @brief Clears the reservation (every runtime entry that models an interrupt, as the kernel's return does). */
static inline void rl_clrex(rl_excl *m) { m->size = 0; }

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
#if defined(RL_CODE_WINDOWS)
    if (RL_UNLIKELY(!rl_code_win))
        return NULL;
    uint64_t i = (rl_code_index(target) - c->disp_lo) >> RL_PPC_CODE_SHIFT;
#else
    uint64_t i = (target - c->disp_lo) >> RL_PPC_CODE_SHIFT;
#endif
    if (RL_UNLIKELY(i >= c->disp_count || (target & 3u)))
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
    return RL_UNLIKELY(!f) ? rl_dispatch_miss : f;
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

/** @brief The preemption check of trampoline mode with resume (docs/abi.md section 5.5): runs the safe point hook, then dispatches to c->pc. */
RL_RUNTIME_API uint64_t rl_ppc_preempt_resume(rl_ctx *c, uint8_t *mem);

/** @brief The miss path of RL_JUMP: the target is in c->pc and the guest address of the transferring instruction in c->pend.pc. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/** @brief The slow path of a call site whose callee did not return the call's return address (docs/abi.md section 5.4). Returns RL_PENDING. */
RL_RUNTIME_API __attribute__((cold)) uint64_t rl_ppc_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);

/** @brief Runs the guest from entry until it returns to the address in LR when it was called: RL_OK, or RL_PENDING with the pending record set. */
RL_RUNTIME_API int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);

/**
 * @brief A trap of lifted code with the context stored and the pc after the
 * instruction in c->pc: code is RL_PPC_TRAP_SC. The guest layer handles it
 * through the hook it installs (rl_ppc_set_trap_hook): RL_OK goes on after
 * the trap, RL_PENDING passes up.
 */
RL_RUNTIME_API int rl_ppc_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/** @brief The slow path of a guard (RL_PPC_TRAP_PROGRAM, RL_PPC_TRAP_FP_UNKNOWN) of the instruction insn at pc, with the context stored. */
RL_RUNTIME_API int rl_ppc_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn);

/** @brief The guest executes an instruction the lifter cannot lift: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API __attribute__((cold)) int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);

/** @brief The time base (mftb), the intrinsic ppc_timebase. */
RL_RUNTIME_API uint64_t rl_ppc_timebase(rl_ctx *c);

/**
 * @brief The FP core, the pure intrinsic ppc.pure_fcore (runtime/cpus/ppc/fpcore.c,
 * the C form of relift-cpu-ppc's fpcore.rs): operation op on a, b and c under
 * the control ctl; the result in bits 63 to 0 and the outcome flags above.
 */
/** @brief The operations of rl_ppc_sup (cpus/ppc/sail/system.sail). */
enum rl_ppc_sup_op {
    /** @brief The decrementer's value now. */
    RL_PPC_SUP_DEC_READ = 0,
    /** @brief A write of DEC (a): the decrementer counts down from a; a 0 to 1 change of its top bit raises the decrementer interrupt. */
    RL_PPC_SUP_DEC_WRITE = 1,
    /** @brief A write of the time base's low word (a). */
    RL_PPC_SUP_TBL_WRITE = 2,
    /** @brief A write of the time base's high word (a). */
    RL_PPC_SUP_TBU_WRITE = 3,
    /** @brief A read of WPAR whose stored value is a: gives it with bit 0 (buffer not empty) from the gather pipe. */
    RL_PPC_SUP_WPAR_READ = 4,
    /** @brief A write of WPAR (a): the gather pipe's address, its buffer emptied. */
    RL_PPC_SUP_WPAR_WRITE = 5,
    /** @brief A write of DMAL: a is DMAU << 32 | DMAL; when DMA_T (bit 1) is set, the locked-cache DMA runs. */
    RL_PPC_SUP_DMA = 6,
    /** @brief icbi of the block holding guest address a: code there may have changed. */
    RL_PPC_SUP_ICBI = 7,
    /** @brief HID0[ICFI]: the whole instruction cache is invalidated. */
    RL_PPC_SUP_ICFI = 8,
};

/**
 * @brief A supervisor operation on run-time state (enum rl_ppc_sup_op) with
 * operand a, done when cond is 1; gives the value of a read. Goes to the
 * guest layer's hook (rl_ppc_set_sup_hook in ppc.h); without one the guest
 * stops with a report.
 */
RL_RUNTIME_API uint64_t rl_ppc_sup(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, unsigned cond);

RL_RUNTIME_API rl_u128 rl_ppc_fcore(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned ctl);

/** @brief Keep paired-load dequantization out of the call ABI. A signed
 * 32-bit integer always fits binary64 exactly, regardless of rounding mode,
 * without raising exceptions. Other operands keep the full FP core. */
static inline rl_u128 rl_ppc_fcore_inline(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned ctl)
{
    if (op == 10 && ctl == 0 && (uint64_t)(int64_t)(int32_t)b == b) {
        double exact = (double)(int32_t)b;
        uint64_t bits;
        memcpy(&bits, &exact, sizeof bits);
        return bits;
    }
    return rl_ppc_fcore(op, a, b, c, ctl);
}

#endif