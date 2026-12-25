/**
 * @file relift/arm64/abi.h
 * @brief Runtime ABI contract between relift-emitted C for ARM64 (A64) guest
 * code and the relift C runtime: the register context, memory access,
 * exclusives, barriers, dispatch, system instructions and floating point.
 *
 * Every lifted translation unit for an A64 guest includes this header and
 * nothing else from the runtime; it includes relift/abi_core.h, the
 * CPU-neutral half. The rationale for each decision is in docs/abi.md. Any
 * change to a type, layout, signature or constant here bumps RL_ABI_VERSION.
 */
#ifndef RELIFT_ARM64_ABI_H
#define RELIFT_ARM64_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_arm64_dispatch_miss
#define rl_dispatch_jump_miss rl_arm64_dispatch_jump_miss
#define rl_undefined rl_arm64_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

#if defined(__x86_64__) && !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16)
#error "relift/arm64/abi.h needs -mcx16 on x86-64 so 16-byte compare-and-swap is lock-free"
#endif

/**
 * @brief The default counter rate, in Hz: the Switch's 19.2 MHz. CNTFRQ_EL0
 * itself reads the rate the guest layer gives the core (rl_guest_desc.tick_hz),
 * which also scales rl_mrs_cntpct, so a guest whose counter runs at another
 * rate (the Switch 2's 31.25 MHz) reads that one.
 */
#ifndef RL_CNTFRQ
#define RL_CNTFRQ 19200000u
#endif
/** @brief CTR_EL0 value reported to the guest (Cortex-A57). */
#define RL_CTR_EL0 0x8444C004u
/** @brief DCZID_EL0 value reported to the guest: DC ZVA allowed, 64-byte blocks. */
#define RL_DCZID_EL0 0x4u
/** @brief DC ZVA block size in bytes, from RL_DCZID_EL0. */
#define RL_DC_ZVA_BYTES 64u

/** @brief FPCR.AHP. */
#define RL_FPCR_AHP (1u << 26)
/** @brief FPCR.DN. */
#define RL_FPCR_DN (1u << 25)
/** @brief FPCR.FZ. */
#define RL_FPCR_FZ (1u << 24)
/** @brief FPCR.RMode field. */
#define RL_FPCR_RMODE (3u << 22)
/** @brief FPCR bits that change arithmetic results. */
#define RL_FPCR_MODE (RL_FPCR_AHP | RL_FPCR_DN | RL_FPCR_FZ | RL_FPCR_RMODE)

/**
 * @brief 1 in lifted code built for x86-64 with RL_FP_MXCSR_ENTRY (the build setting emit.fp-mxcsr-entry): while lifted
 * code runs, MXCSR holds the guest's flush mode, FTZ and DAZ (RL_CSR_FZ) exactly when FPCR.FZ is set, so the FZ fast paths
 * write no MXCSR. The runtime keeps the mode once program.c calls rl_arm64_set_fp_mxcsr(1): an MSR FPCR sets it
 * (rl_msr_fpcr_mode), rl_call_guest sets it on entry, and every runtime entry from lifted code that may compute in host
 * floating point runs on the host's default mode and gives the guest's back on return. Every other mode bit still takes
 * the exact path. Lifted code built with it must run in a process that turned the mode on, and the reverse.
 */
#if defined(__x86_64__) && defined(RL_FP_MXCSR_ENTRY)
#define RL_FP_MXCSR 1
#else
#define RL_FP_MXCSR 0
#endif
/**
 * @brief 1 where lifted scalar arithmetic runs on the host's own flush-to-zero when the guest's FPCR.FZ is set: x86-64
 * programs that do not produce FPSR flags (the host raises no IDC for a flushed input) and whose MXCSR holds the guest's
 * flush mode already (RL_FP_MXCSR), so an operation writes no MXCSR. Setting the host's flush mode around each operation
 * instead (stmxcsr, two ldmxcsr) cost 5 to 10 ns per operation, where RL_FP_FZ_CHECK's integer checks cost under 1 ns.
 */
#if defined(__x86_64__) && !defined(RL_FP_FLAGS) && RL_FP_MXCSR
#define RL_FP_FZ_HOST 1
#else
#define RL_FP_FZ_HOST 0
#endif
/**
 * @brief 1 where FZ runs on the host's default mode on x86-64 (every program but RL_FP_FZ_HOST's): the host result (and in
 * programs that produce FPSR flags, its flags) equals A64's whenever no operand is denormal and the exact result cannot be
 * tiny (rl_fz_pre, decided on the operands' bits before the host operation; rl_fz_slow for the rest); those cases take
 * the exact path. No MXCSR write is needed.
 */
#if defined(__x86_64__) && !RL_FP_FZ_HOST
#define RL_FP_FZ_CHECK 1
#else
#define RL_FP_FZ_CHECK 0
#endif
/** @brief 1 on x86-64, where FZ is the host's default mode plus exact-path checks or the MXCSR flush. */
#define RL_FP_FZ_X86 (RL_FP_FZ_HOST || RL_FP_FZ_CHECK)

/**
 * @brief Exact-flags mode: a bit of c->fpcr that is RES0 in the architecture
 * and never reaches the guest or the host FPCR. While it is set, every
 * FPCR-guarded block leaves for rl_fp_slow, which produces FPSR's
 * cumulative flags exactly (docs/abi.md section 10.1).
 */
#define RL_FPCR_EXACT (1u << 31)
/**
 * @brief The test of lifted code's hoisted FPCR guard: a nonzero FPCR leaves
 * for the slow path. A build whose analysis proves that no FPCR write
 * changes the mode from the thread-start default compiles lifted code with
 * RL_FPCR_CONST, and the guards fold away (docs/abi.md section 10.1).
 */
#ifdef RL_FPCR_CONST
#define RL_FPCR_GUARD(v) ((void)(v), 0)
#else
#define RL_FPCR_GUARD(v) ((v) != 0)
#endif
/** @brief FPCR bits the guest sees: AHP, DN, FZ, RMode, FZ16 (the Cortex-A57 implements no trap enables). */
#define RL_FPCR_GUEST 0x07C80000u
/** @brief FPSR cumulative exception and saturation bits (IOC DZC OFC UFC IXC IDC QC). */
#define RL_FPSR_MASK 0x0800009Fu

/**
 * @brief FP rounding modes, encoded like FPCR.RMode, plus the A (ties away)
 * mode of FCVTA and FRINTA and the round-to-odd mode of FCVTXN (truncate,
 * then set the lowest bit when inexact; overflow gives the largest normal).
 */
enum rl_rmode {
    RL_RM_NEAREST = 0,
    RL_RM_POSINF = 1,
    RL_RM_NEGINF = 2,
    RL_RM_ZERO = 3,
    RL_RM_AWAY = 4,
    RL_RM_FPCR = 5,
    RL_RM_ODD = 6
};

/** @brief One SIMD and FP register: 128 bits, viewable as lanes. */
typedef union rl_v128 {
    /** @brief Whole register. */
    _Alignas(16) rl_u128 q;
    /** @brief 64-bit lanes; d[0] is Dn. */
    uint64_t d[2];
    /** @brief 32-bit lanes; s[0] is Sn. */
    uint32_t s[4];
    /** @brief 16-bit lanes; h[0] is Hn. */
    uint16_t h[8];
    /** @brief Byte lanes; b[0] is Bn. */
    uint8_t b[16];
} rl_v128;

/** @brief Local exclusive monitor of one guest thread. */
typedef struct rl_excl {
    /** @brief Guest address marked by the last LDXR/LDAXR/LDXP. */
    uint64_t addr;
    /** @brief Value loaded by the marking load (low 64 bits). */
    uint64_t lo;
    /** @brief High 64 bits of a 128-bit LDXP; 0 otherwise. */
    uint64_t hi;
    /** @brief Access size in bytes (1, 2, 4, 8, 16); 0 when the monitor is open. */
    uint32_t size;
    /** @brief The generation of the marked address's slot in rl_excl_gen when the monitor was marked. */
    uint32_t gen;
} rl_excl;

/**
 * @brief Guest thread context. One per guest thread, allocated by the runtime.
 *
 * Holds the architectural state at every call boundary (see docs/abi.md,
 * "Locals and the context"). Lifted code keeps registers in C locals between
 * boundaries.
 */
struct rl_ctx {
    /** @brief x0 to x30. */
    uint64_t x[31];
    /** @brief Guest stack pointer. */
    uint64_t sp;
    /** @brief v0 to v31. */
    rl_v128 v[32];
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. */
    uint64_t pc;
    /** @brief N, Z, C and V in that order, one byte each, 0 or 1. Stored only where docs/abi.md says. */
    uint8_t nzcv[4];
    /** @brief FPCR. */
    uint32_t fpcr;
    /** @brief FPSR. */
    uint32_t fpsr;
    /** @brief Nonzero while a host entry (rl_call_guest) is running on this context; entry_ra is then its return address. */
    uint32_t entry_set;
    /** @brief TPIDR_EL0 (guest read-write thread pointer). */
    uint64_t tpidr_el0;
    /** @brief TPIDRRO_EL0 (guest address of this thread's 0x200-byte TLS slot). */
    uint64_t tpidrro_el0;
    /** @brief Local exclusive monitor. */
    rl_excl excl;
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per 4-byte A64 instruction word from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Preemption clock: its budget stays positive while the thread may run on; the guest layer ends it to preempt the thread. */
    rl_time time;
    /** @brief The return address the innermost host entry (rl_call_guest) was given: in trampoline mode a guest return to it ends the entry. */
    uint64_t entry_ra;
    /**
     * @brief The guest memory the guest layer knows as this thread's stack, both ends included (rl_sp_set): lifted code
     * tells the layer when the stack pointer is set to a value outside it.
     */
    uint64_t stack_lo, stack_hi;
    /** @brief PSTATE.DIT, 0 or 1 (FEAT_DIT; timing only, so the runtime keeps it for the guest to read back). */
    uint8_t dit;
} __attribute__((aligned(64)));

_Static_assert(sizeof(rl_v128) == 16, "rl_v128 size");
_Static_assert(_Alignof(rl_v128) == 16, "rl_v128 alignment");
_Static_assert(sizeof(rl_excl) == 32, "rl_excl size");
_Static_assert(offsetof(rl_ctx, x) == 0, "x");
_Static_assert(offsetof(rl_ctx, sp) == 248, "sp");
_Static_assert(offsetof(rl_ctx, v) == 256, "v");
_Static_assert(offsetof(rl_ctx, pc) == 768, "pc");
_Static_assert(offsetof(rl_ctx, nzcv) == 776, "nzcv");
_Static_assert(offsetof(rl_ctx, fpcr) == 780, "fpcr");
_Static_assert(offsetof(rl_ctx, fpsr) == 784, "fpsr");
_Static_assert(offsetof(rl_ctx, tpidr_el0) == 792, "tpidr_el0");
_Static_assert(offsetof(rl_ctx, tpidrro_el0) == 800, "tpidrro_el0");
_Static_assert(offsetof(rl_ctx, excl) == 808, "excl");
_Static_assert(offsetof(rl_ctx, pend) == 840, "pend");
_Static_assert(offsetof(rl_ctx, thread) == 864, "thread");
_Static_assert(offsetof(rl_ctx, disp_table) == 872, "disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == 880, "disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == 888, "disp_count");
_Static_assert(offsetof(rl_ctx, time) == 896, "time");
_Static_assert(offsetof(rl_ctx, entry_ra) == 912, "entry_ra");
_Static_assert(offsetof(rl_ctx, stack_lo) == 920, "stack_lo");
_Static_assert(offsetof(rl_ctx, stack_hi) == 928, "stack_hi");
_Static_assert(offsetof(rl_ctx, dit) == 936, "dit");
_Static_assert(sizeof(rl_ctx) == 960, "rl_ctx size");
_Static_assert(_Alignof(rl_ctx) == 64, "rl_ctx alignment");

/**
 * @brief The stack pointer was set to sp, outside [c->stack_lo, c->stack_hi]: the guest layer's hook
 * (rl_arm64_sp_notify) learns the memory the thread now runs its stack in and sets the two ends; with no hook every
 * value is inside from then on.
 */
RL_RUNTIME_API void rl_sp_left(rl_ctx *c, uint64_t sp);
/** @brief Sets the hook rl_sp_left calls. */
RL_RUNTIME_API void rl_arm64_sp_notify(void (*fn)(rl_ctx *c, uint64_t sp));

/**
 * @brief The value sp as lifted code sets the stack pointer to it, at every set: stores at the stack pointer plus a
 * constant set no write mark, which holds only while the guest layer knows the memory as a stack, so a stack pointer
 * that leaves that memory (by a frame's allocation, a frame pointer, a saved context) is told to it first.
 */
static inline uint64_t rl_sp_set(rl_ctx *c, uint64_t sp)
{
    if (__builtin_expect(sp - c->stack_lo > c->stack_hi - c->stack_lo, 0))
        rl_sp_left(c, sp);
    return sp;
}

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_ARM64_COMMON_OFFSET 840u
/** @brief log2 of the dispatch granule: A64 instructions are 4 bytes and 4-byte aligned. */
#define RL_ARM64_CODE_SHIFT 2u

_Static_assert(offsetof(rl_ctx, pend) == RL_ARM64_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, thread) == RL_ARM64_COMMON_OFFSET + offsetof(rl_ctx_common, thread), "common thread");
_Static_assert(offsetof(rl_ctx, disp_table) == RL_ARM64_COMMON_OFFSET + offsetof(rl_ctx_common, disp_table), "common disp_table");
_Static_assert(offsetof(rl_ctx, disp_lo) == RL_ARM64_COMMON_OFFSET + offsetof(rl_ctx_common, disp_lo), "common disp_lo");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_ARM64_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");

/** @brief NZCV of the context in the MRS NZCV layout (bits 31 to 28). */
static inline uint32_t rl_nzcv(const rl_ctx *c) { return (uint32_t)c->nzcv[0] << 31 | (uint32_t)c->nzcv[1] << 30 | (uint32_t)c->nzcv[2] << 29 | (uint32_t)c->nzcv[3] << 28; }
/** @brief Sets NZCV of the context from the MRS NZCV layout. */
static inline void rl_set_nzcv(rl_ctx *c, uint32_t v) { for (int i = 0; i < 4; i++) c->nzcv[i] = (v >> (31 - i)) & 1u; }

/**
 * @brief Top-byte ignore for data addresses, for a guest whose address layout has it (RL_ARM64_DATA_TBI: macOS):
 * bits 63:56 of a data address are not part of the address. RL_TBI(a) strips them wherever the address's value
 * matters (the exclusive monitor, its generation hash, cache maintenance); RL_TBI_HOST(a) where it becomes the host
 * address of a plain access. Both mask on every host: an aarch64 host's own top-byte ignore would place the access
 * right, but the C compiler takes mem + tagged and mem + untagged for different objects and forwards a store through
 * one to a load through the other (measured on an M2: tests/test_tbi.c read the old byte), so the tag must be gone
 * before the address is formed.
 */
#if defined(RL_ARM64_DATA_TBI)
#define RL_TBI(a) ((uint64_t)(a) & UINT64_C(0x00ffffffffffffff))
#define RL_TBI_HOST(a) RL_TBI(a)
#else
#define RL_TBI(a) (a)
#define RL_TBI_HOST(a) (a)
#endif

/** @brief Plain guest load, 1 byte. A64 guest data is little-endian, like every supported host, so plain accesses copy bytes as they are. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[RL_TBI_HOST(a)]; }
/** @brief Plain guest load, 2 bytes, any alignment. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, mem + RL_TBI_HOST(a), 2); return v; }
/** @brief Plain guest load, 4 bytes, any alignment. */
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, mem + RL_TBI_HOST(a), 4); return v; }
/** @brief Plain guest load, 8 bytes, any alignment. */
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, mem + RL_TBI_HOST(a), 8); return v; }
/** @brief Plain guest load, 16 bytes, any alignment. */
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, mem + RL_TBI_HOST(a), 16); return v; }
/** @brief Plain guest store, 1 byte. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[RL_TBI_HOST(a)] = v; }
/** @brief Plain guest store, 2 bytes, any alignment. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + RL_TBI_HOST(a), &v, 2); }
/** @brief Plain guest store, 4 bytes, any alignment. */
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + RL_TBI_HOST(a), &v, 4); }
/** @brief Plain guest store, 8 bytes, any alignment. */
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + RL_TBI_HOST(a), &v, 8); }
/** @brief Plain guest store, 16 bytes, any alignment. */
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + RL_TBI_HOST(a), &v, 16); }

/** @brief LDAR/LDARB/LDARH: sequentially consistent load of size bytes (1, 2, 4, 8) at a naturally aligned address. */
static inline uint64_t rl_ldar(const uint8_t *mem, uint64_t a, unsigned size)
{
    a = RL_TBI(a);
    const void *p = mem + a;
    switch (size) {
    case 1: return __atomic_load_n((const uint8_t *)p, __ATOMIC_SEQ_CST);
    case 2: return __atomic_load_n((const uint16_t *)p, __ATOMIC_SEQ_CST);
    case 4: return __atomic_load_n((const uint32_t *)p, __ATOMIC_SEQ_CST);
    default: return __atomic_load_n((const uint64_t *)p, __ATOMIC_SEQ_CST);
    }
}

#ifdef RL_LIFTED_RCPC
/** @brief Marks lifted code built with +rcpc, for the host's start-up check of the CPU (a weak definition in every unit). */
__attribute__((weak, visibility("default"))) const int rl_lifted_rcpc = 1;
#endif

/**
 * @brief LDAPR/LDAPRB/LDAPRH/LDAPUR: RCpc acquire load of size bytes (1, 2, 4, 8) at a naturally aligned address.
 *
 * Weaker than rl_ldar (it may be observed before an earlier STLR to another address). An acquire
 * load compiles to LDAPR when the host compile enables +rcpc and to LDAR otherwise, which is
 * stronger, so this is correct on every host.
 */
static inline uint64_t rl_ldapr(const uint8_t *mem, uint64_t a, unsigned size)
{
    a = RL_TBI(a);
    const void *p = mem + a;
    switch (size) {
    case 1: return __atomic_load_n((const uint8_t *)p, __ATOMIC_ACQUIRE);
    case 2: return __atomic_load_n((const uint16_t *)p, __ATOMIC_ACQUIRE);
    case 4: return __atomic_load_n((const uint32_t *)p, __ATOMIC_ACQUIRE);
    default: return __atomic_load_n((const uint64_t *)p, __ATOMIC_ACQUIRE);
    }
}

/** @brief Number of generation counters; an address maps to one by its 16-byte granule. */
#define RL_EXCL_GENS 65536u

/**
 * @brief Generation counters of the exclusive monitors, one per hashed 16-byte granule. A successful exclusive
 * store bumps its counter, so a store-exclusive fails when another exclusive store succeeded on the granule
 * since the load-exclusive, as the architecture's global monitor does, even if the value has returned to what
 * the load saw (the ABA case a value compare alone passes). Plain stores do not bump it. A store-exclusive holds the slot lock (bit 0) from its generation check to the end of its swap.
 */
RL_RUNTIME_API extern uint32_t rl_excl_gen[RL_EXCL_GENS];
RL_RUNTIME_API extern uint32_t rl_excl_open[RL_EXCL_GENS];

/**
 * @brief Dev counters of the exclusive monitor (`-DRL_EXCL_STATS`; off in every shipped build): [0] store-exclusive
 * attempts, [1] failed for no monitor or another address, [2] failed on the generation, [3] failed on the value,
 * [4] succeeded. rl_excl_stats_tick prints them to stderr every 2^22 attempts.
 */
#ifdef RL_EXCL_STATS
RL_RUNTIME_API extern uint64_t rl_excl_stats[8];
RL_RUNTIME_API void rl_excl_stats_tick(void);
#define RL_EXCL_COUNT(i) (void)__atomic_fetch_add(&rl_excl_stats[(i)], 1u, __ATOMIC_RELAXED)
#else
#define RL_EXCL_COUNT(i) ((void)0)
#endif

/** @brief Test hook: runs inside a store-exclusive, after its generation check and before its compare-and-swap. */
#ifndef RL_EXCL_WINDOW_HOOK
#define RL_EXCL_WINDOW_HOOK() ((void)0)
#endif

/**
 * @brief The generation counter of the granule holding guest address a. Bit 0 is a lock that a store-exclusive
 * holds from its generation check to the end of its compare-and-swap, so no other store-exclusive to the granule
 * (or to one that hashes with it) runs in between. A write-tracking fault in the swap is resolved by a core hook and the
 * instruction resumes with the lock held; a fault no hook resolves ends the process (core/fault.c arms no catch
 * around lifted code), so the lock cannot be left held for a thread that goes on; the generation proper is the rest, which moves in steps of 2.
 */
static inline uint32_t *rl_excl_slot(uint64_t a) { return &rl_excl_gen[(a >> 4) & (RL_EXCL_GENS - 1u)]; }

/**
 * @brief Marks a write to the granule of guest address a that a pending load-exclusive must see: the counter
 * moves one step on. A compare-and-swap from an unlocked value, not a load and a store: the counter's bit 0 is a
 * store-exclusive's lock, and a load and a store around another thread's lock and unlock would write the lock bit
 * back with no holder, after which every store-exclusive to the granule spins forever. Waiting out a held lock
 * (a few instructions) lets the unlock be a plain store.
 */
static inline void rl_excl_bump(uint64_t a)
{
    a = RL_TBI(a);
#ifndef RL_EXCL_VALUE_ONLY
    uint32_t *g = rl_excl_slot(a);
    uint32_t v = __atomic_load_n(g, __ATOMIC_RELAXED);
    for (;;) {
        if (v & 1u) {
            v = __atomic_load_n(g, __ATOMIC_RELAXED);
            continue;
        }
        if (__atomic_compare_exchange_n(g, &v, v + 2u, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            break;
    }
#else
    (void)a;
#endif
}

/**
 * @brief The generation a load-exclusive records, or the constant 0 when the build compares values only
 * (`-DRL_EXCL_VALUE_ONLY`: the cheaper monitor of earlier versions, which a store-exclusive passes when the
 * value is back to what the load saw, an ABA the hardware fails; for a guest that is known not to need it).
 */
static inline uint32_t rl_excl_gen_of(uint64_t a)
{
    a = RL_TBI(a);
#ifndef RL_EXCL_VALUE_ONLY
    return __atomic_load_n(rl_excl_slot(a), __ATOMIC_SEQ_CST) & ~1u;
#else
    (void)a;
    return 0;
#endif
}

/**
 * @brief Takes the lock of the granule of guest address a and returns the generation it holds. A store-exclusive
 * calls it before it compares generations, so a store-exclusive to the same granule that succeeded since the
 * load-exclusive is seen, and none can start between the check and the swap (the window in which a pop, a reuse
 * and a push back of the same node by other threads passed the value compare).
 */
static inline uint32_t rl_excl_lock(uint64_t a)
{
    a = RL_TBI(a);
    uint32_t *g = rl_excl_slot(a);
    for (;;) {
        uint32_t v = __atomic_load_n(g, __ATOMIC_RELAXED);
        if (!(v & 1u) && __atomic_compare_exchange_n(g, &v, v | 1u, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return v;
    }
}

/**
 * @brief Gives the granule's lock back, with the generation at gen (the value rl_excl_lock returned) or one step on.
 * A plain store: nothing else writes the counter while the lock is held (rl_excl_bump waits it out).
 */
static inline void rl_excl_unlock(uint64_t a, uint32_t gen, int wrote)
{
    a = RL_TBI(a);
    __atomic_store_n(rl_excl_slot(a), gen + (wrote ? 2u : 0u), __ATOMIC_RELEASE);
}

static inline uint32_t *rl_excl_open_slot(uint64_t a)
{
    return &rl_excl_open[(a >> 4) & (RL_EXCL_GENS - 1u)];
}

static inline void rl_excl_store_load_fence(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void rl_excl_after_write(uint64_t a)
{
#ifndef RL_EXCL_VALUE_ONLY
    rl_excl_store_load_fence();
    if (__atomic_load_n(rl_excl_open_slot(a), __ATOMIC_RELAXED))
        rl_excl_bump(a);
#else
    (void)a;
#endif
}

static inline void rl_excl_unregister(rl_excl *m)
{
#ifndef RL_EXCL_VALUE_ONLY
    if (m->gen & 1u) {
        __atomic_fetch_sub(rl_excl_open_slot(m->addr), 1u, __ATOMIC_RELEASE);
        m->gen &= ~1u;
    }
#else
    (void)m;
#endif
}

static inline void rl_excl_register(rl_excl *m, uint64_t a)
{
#ifndef RL_EXCL_VALUE_ONLY
    uint32_t *slot = rl_excl_open_slot(a);
    if (!(m->gen & 1u) || rl_excl_open_slot(m->addr) != slot) {
        rl_excl_unregister(m);
        __atomic_fetch_add(slot, 1u, __ATOMIC_SEQ_CST);
        rl_excl_store_load_fence();
    }
    m->gen = rl_excl_gen_of(a) | 1u;
#endif
    m->addr = a;
}

/** @brief STLR/STLRB/STLRH: sequentially consistent store of size bytes (1, 2, 4, 8) at a naturally aligned address. */
static inline void rl_stlr_raw_(uint8_t *mem, uint64_t a, unsigned size, uint64_t v)
{
    a = RL_TBI(a);
    void *p = mem + a;
    switch (size) {
    case 1: __atomic_store_n((uint8_t *)p, (uint8_t)v, __ATOMIC_SEQ_CST); break;
    case 2: __atomic_store_n((uint16_t *)p, (uint16_t)v, __ATOMIC_SEQ_CST); break;
    case 4: __atomic_store_n((uint32_t *)p, (uint32_t)v, __ATOMIC_SEQ_CST); break;
    default: __atomic_store_n((uint64_t *)p, v, __ATOMIC_SEQ_CST); break;
    }
}

/** @brief STLR/STLRB/STLRH: the release store, then a write mark for exclusive monitors (an unlock that puts back the value a load-exclusive saw). */
static inline void rl_stlr(uint8_t *mem, uint64_t a, unsigned size, uint64_t v)
{
    a = RL_TBI(a);
    rl_stlr_raw_(mem, a, size, v);
    rl_excl_after_write(a);
}

/** @brief DMB or DSB with a full (ISH, OSH, NSH, SY) domain and both access types. */
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
/** @brief DMB or DSB of the LD type (loads before, loads and stores after). */
static inline void rl_dmb_ld(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
/** @brief DMB or DSB of the ST type (stores before, stores after); lowered to a release fence, which is stronger. */
static inline void rl_dmb_st(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }
/** @brief ISB: compiler barrier only; guest self-modifying code is not supported. */
static inline void rl_isb(void) { __atomic_signal_fence(__ATOMIC_SEQ_CST); }

/** @brief DC ZVA: zero the RL_DC_ZVA_BYTES block that contains guest address a. */
static inline void rl_dc_zva(uint8_t *mem, uint64_t a) {
    a = RL_TBI(a); memset(mem + (a & ~(uint64_t)(RL_DC_ZVA_BYTES - 1)), 0, RL_DC_ZVA_BYTES); }
/** @brief DC CVAC, CVAU, CIVAC, CVAP and IC IVAU: no effect on a cache-coherent host without guest code generation. */
static inline void rl_cache_maint(uint64_t a) { (void)a; rl_isb(); }

/** @brief Default load or store order selector for the exclusive helpers: no ordering (LDXR, STXR). */
#define RL_ORD_PLAIN 0
/** @brief Acquire (LDAXR) or release (STLXR); lowered to sequentially consistent, see docs/abi.md. */
#define RL_ORD_SC 1

/** @brief LDXR/LDAXR (size 1, 2, 4, 8): load and mark the monitor. */
static inline uint64_t rl_ldx(rl_excl *m, const uint8_t *mem, uint64_t a, unsigned size, int ord)
{
    a = RL_TBI(a);
    const void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    uint64_t v;
    m->size = 0;
    rl_excl_register(m, a);
    switch (size) {
    case 1: v = __atomic_load_n((const uint8_t *)p, o); break;
    case 2: v = __atomic_load_n((const uint16_t *)p, o); break;
    case 4: v = __atomic_load_n((const uint32_t *)p, o); break;
    default: v = __atomic_load_n((const uint64_t *)p, o); break;
    }
    m->lo = v;
    m->hi = 0;
    m->size = size;
    return v;
}

/** @brief STXR/STLXR (size 1, 2, 4, 8): store if the monitor holds a and the value is unchanged. Returns the status register value (0 success, 1 fail) and opens the monitor. */
static inline uint32_t rl_stx(rl_excl *m, uint8_t *mem, uint64_t a, unsigned size, uint64_t v, int ord)
{
    a = RL_TBI(a);
    void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    uint32_t held = m->size == size && m->addr == a;
    uint64_t e = m->lo;
    m->size = 0;
    RL_EXCL_COUNT(0);
#ifdef RL_EXCL_STATS
    if (!(rl_excl_stats[0] & 0x3fffffu))
        rl_excl_stats_tick();
#endif
    if (!held) {
        rl_excl_unregister(m);
        RL_EXCL_COUNT(1);
        return 1;
    }
#ifndef RL_EXCL_VALUE_ONLY
    uint32_t gen = rl_excl_lock(a);
    if (gen != (m->gen & ~1u)) {
        rl_excl_unlock(a, gen, 0);
        rl_excl_unregister(m);
        RL_EXCL_COUNT(2);
        return 1;
    }
    RL_EXCL_WINDOW_HOOK();
#endif
    int ok;
    switch (size) {
    case 1: { uint8_t x = (uint8_t)e; ok = __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, o, __ATOMIC_RELAXED); break; }
    case 2: { uint16_t x = (uint16_t)e; ok = __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, o, __ATOMIC_RELAXED); break; }
    case 4: { uint32_t x = (uint32_t)e; ok = __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, __ATOMIC_RELAXED); break; }
    default: ok = __atomic_compare_exchange_n((uint64_t *)p, &e, v, 0, o, __ATOMIC_RELAXED); break;
    }
#ifndef RL_EXCL_VALUE_ONLY
    rl_excl_unlock(a, gen, ok);
#endif
    rl_excl_unregister(m);
    RL_EXCL_COUNT(ok ? 4 : 3);
    return !ok;
}

/** @brief LDXP/LDAXP with 64-bit registers: loads both halves, marks a 16-byte reservation, returns the low half and stores the high half in *hi. */
static inline uint64_t rl_ldxp64(rl_excl *m, const uint8_t *mem, uint64_t a, uint64_t *hi, int ord)
{
    a = RL_TBI(a);
    const uint64_t *p = (const uint64_t *)(const void *)(mem + a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    m->size = 0;
    rl_excl_register(m, a);
    uint64_t lo = __atomic_load_n(p, o);
    uint64_t h = __atomic_load_n(p + 1, __ATOMIC_RELAXED);
    m->lo = lo;
    m->hi = h;
    m->size = 16;
    *hi = h;
    return lo;
}

/** @brief STXP/STLXP with 64-bit registers: 16-byte compare-and-swap against the marked pair. Needs -mcx16 on x86-64. */
static inline uint32_t rl_stxp64(rl_excl *m, uint8_t *mem, uint64_t a, uint64_t lo, uint64_t hi, int ord)
{
    a = RL_TBI(a);
    rl_u128 *p = (rl_u128 *)(void *)(mem + a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    uint32_t held = m->size == 16 && m->addr == a;
    rl_u128 e = ((rl_u128)m->hi << 64) | m->lo;
    m->size = 0;
    if (!held) {
        rl_excl_unregister(m);
        return 1;
    }
#ifndef RL_EXCL_VALUE_ONLY
    uint32_t gen = rl_excl_lock(a);
    if (gen != (m->gen & ~1u)) {
        rl_excl_unlock(a, gen, 0);
        rl_excl_unregister(m);
        return 1;
    }
    RL_EXCL_WINDOW_HOOK();
#endif
    int ok = __atomic_compare_exchange_n(p, &e, ((rl_u128)hi << 64) | lo, 0, o, __ATOMIC_RELAXED);
#ifndef RL_EXCL_VALUE_ONLY
    rl_excl_unlock(a, gen, ok);
#endif
    rl_excl_unregister(m);
    return !ok;
}

/** @brief LDXP/LDAXP with 32-bit registers is rl_ldx with size 8 (lanes split by the caller); STXP 32-bit is rl_stx with size 8. */
#define RL_LDXP32_SIZE 8u

/** @brief CLREX, and the monitor clear on every runtime entry that models an exception return (svc). */
static inline void rl_clrex(rl_excl *m)
{
    m->size = 0;
    rl_excl_unregister(m);
}

/*
 * FEAT_LSE atomics (LDADD, LDCLR, LDEOR, LDSET, LDSMAX, LDSMIN, LDUMAX,
 * LDUMIN, SWP, CAS, CASP) and FEAT_LSE128 (LDCLRP, LDSETP, SWPP) as host
 * atomic read-modify-writes on guest memory, so they stay atomic against
 * other guest threads and against the exclusive helpers above. ord is
 * RL_ORD_PLAIN for the plain forms and RL_ORD_SC for any acquire or release
 * form (A, L, AL), lowered to sequentially consistent as for LDAR and STLR
 * (docs/abi.md section 8.1). The address must be aligned to the access size,
 * as the guest requires.
 */

/** @brief rl_atomic op: LDADD, old + v. */
#define RL_AT_ADD 0
/** @brief rl_atomic op: LDCLR, old & ~v. */
#define RL_AT_CLR 1
/** @brief rl_atomic op: LDEOR, old ^ v. */
#define RL_AT_EOR 2
/** @brief rl_atomic op: LDSET, old | v. */
#define RL_AT_SET 3
/** @brief rl_atomic op: LDSMAX, the signed maximum at the access size. */
#define RL_AT_SMAX 4
/** @brief rl_atomic op: LDSMIN, the signed minimum at the access size. */
#define RL_AT_SMIN 5
/** @brief rl_atomic op: LDUMAX, the unsigned maximum. */
#define RL_AT_UMAX 6
/** @brief rl_atomic op: LDUMIN, the unsigned minimum. */
#define RL_AT_UMIN 7
/** @brief rl_atomic op: SWP, v. */
#define RL_AT_SWP 8

/** @brief Defines rl_atomic_<bits>_: one atomic read-modify-write of type T (signed twin S); returns the old value. */
#define RL_ATOMIC_SIZED_(bits, T, S)                                                    \
    static inline T rl_atomic_##bits##_(T *p, int op, T v, int o)                       \
    {                                                                                   \
        switch (op) {                                                                   \
        case RL_AT_ADD: return __atomic_fetch_add(p, v, o);                             \
        case RL_AT_CLR: return __atomic_fetch_and(p, (T)~v, o);                         \
        case RL_AT_EOR: return __atomic_fetch_xor(p, v, o);                             \
        case RL_AT_SET: return __atomic_fetch_or(p, v, o);                              \
        case RL_AT_SWP: return __atomic_exchange_n(p, v, o);                            \
        default: break;                                                                 \
        }                                                                               \
        T old = __atomic_load_n(p, __ATOMIC_RELAXED);                                   \
        for (;;) {                                                                      \
            int gt_s = (S)old > (S)v, gt_u = old > v;                                   \
            T nv = op == RL_AT_SMAX ? (gt_s ? old : v)                                  \
                 : op == RL_AT_SMIN ? (gt_s ? v : old)                                  \
                 : op == RL_AT_UMAX ? (gt_u ? old : v)                                  \
                                    : (gt_u ? v : old);                                 \
            if (__atomic_compare_exchange_n(p, &old, nv, 1, o, __ATOMIC_RELAXED))       \
                return old;                                                             \
        }                                                                               \
    }
RL_ATOMIC_SIZED_(8, uint8_t, int8_t)
RL_ATOMIC_SIZED_(16, uint16_t, int16_t)
RL_ATOMIC_SIZED_(32, uint32_t, int32_t)
RL_ATOMIC_SIZED_(64, uint64_t, int64_t)
#undef RL_ATOMIC_SIZED_

/** @brief LD<op> and SWP (size 1, 2, 4, 8; op RL_AT_*): atomic read-modify-write at guest address a. Returns the old value, zero-extended. */
static inline uint64_t rl_atomic_raw_(uint8_t *mem, uint64_t a, unsigned size, int op, uint64_t v, int ord)
{
    a = RL_TBI(a);
    void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    switch (size) {
    case 1: return rl_atomic_8_((uint8_t *)p, op, (uint8_t)v, o);
    case 2: return rl_atomic_16_((uint16_t *)p, op, (uint16_t)v, o);
    case 4: return rl_atomic_32_((uint32_t *)p, op, (uint32_t)v, o);
    default: return rl_atomic_64_((uint64_t *)p, op, v, o);
    }
}

static inline uint64_t rl_atomic(uint8_t *mem, uint64_t a, unsigned size, int op, uint64_t v, int ord)
{
    a = RL_TBI(a);
    uint64_t old = rl_atomic_raw_(mem, a, size, op, v, ord);
    rl_excl_after_write(a);
    return old;
}

/** @brief A first guess of a 16-byte value for a CAS loop: two 8-byte loads; a torn pair only makes the first CAS fail and return the real value. */
static inline rl_u128 rl_load128_(const rl_u128 *p)
{
    const uint64_t *q = (const uint64_t *)(const void *)p;
    uint64_t lo = __atomic_load_n(q, __ATOMIC_RELAXED);
    uint64_t hi = __atomic_load_n(q + 1, __ATOMIC_RELAXED);
    return ((rl_u128)hi << 64) | lo;
}

/** @brief LDCLRP, LDSETP and SWPP (op RL_AT_CLR, RL_AT_SET, RL_AT_SWP; RL_AT_ADD and RL_AT_EOR also work): 16-byte atomic read-modify-write at guest address a, a CAS loop. Returns the old value. Needs -mcx16 on x86-64. */
static inline rl_u128 rl_atomic128_raw_(uint8_t *mem, uint64_t a, int op, rl_u128 v, int ord)
{
    a = RL_TBI(a);
    rl_u128 *p = (rl_u128 *)(void *)(mem + a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    rl_u128 old = rl_load128_(p);
    for (;;) {
        rl_u128 nv = op == RL_AT_CLR ? old & ~v
                   : op == RL_AT_SET ? old | v
                   : op == RL_AT_EOR ? old ^ v
                   : op == RL_AT_ADD ? old + v
                                     : v;
        if (__atomic_compare_exchange_n(p, &old, nv, 1, o, __ATOMIC_RELAXED))
            return old;
    }
}

static inline rl_u128 rl_atomic128(uint8_t *mem, uint64_t a, int op, rl_u128 v, int ord)
{
    a = RL_TBI(a);
    rl_u128 old = rl_atomic128_raw_(mem, a, op, v, ord);
    rl_excl_after_write(a);
    return old;
}

/** @brief CAS, CASA, CASL, CASAL (size 1, 2, 4, 8; CASP with 32-bit registers is size 8): store v if memory holds expected. Returns the old value, zero-extended; a failed compare stores nothing. */
static inline uint64_t rl_cas_raw_(uint8_t *mem, uint64_t a, unsigned size, uint64_t expected, uint64_t v, int ord)
{
    a = RL_TBI(a);
    void *p = mem + a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    switch (size) {
    case 1: { uint8_t x = (uint8_t)expected; __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, o, o); return x; }
    case 2: { uint16_t x = (uint16_t)expected; __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, o, o); return x; }
    case 4: { uint32_t x = (uint32_t)expected; __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, o); return x; }
    default: __atomic_compare_exchange_n((uint64_t *)p, &expected, v, 0, o, o); return expected;
    }
}

static inline uint64_t rl_cas(uint8_t *mem, uint64_t a, unsigned size, uint64_t expected, uint64_t v, int ord)
{
    a = RL_TBI(a);
    uint64_t old = rl_cas_raw_(mem, a, size, expected, v, ord);
    rl_excl_after_write(a);
    return old;
}

/** @brief CASP with 64-bit registers: 16-byte compare-and-swap (low register in bits 63:0). Returns the old value. Needs -mcx16 on x86-64. */
static inline rl_u128 rl_cas128_raw_(uint8_t *mem, uint64_t a, rl_u128 expected, rl_u128 v, int ord)
{
    a = RL_TBI(a);
    rl_u128 *p = (rl_u128 *)(void *)(mem + a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    __atomic_compare_exchange_n(p, &expected, v, 0, o, o);
    return expected;
}

static inline rl_u128 rl_cas128(uint8_t *mem, uint64_t a, rl_u128 expected, rl_u128 v, int ord)
{
    a = RL_TBI(a);
    rl_u128 old = rl_cas128_raw_(mem, a, expected, v, ord);
    rl_excl_after_write(a);
    return old;
}

/**
 * @brief Calls the guest function at fn from a bundled mod's hook (relift/arm64/mod.h rl_call) through dispatch, as a
 * BLR would: x0 to x(n-1) from args, the others of x0 to x7 zero, sp = sp (16-byte aligned down), x30 a return address
 * that ends the call. Every register of c is as before when it returns (the hooked code goes on unchanged); returns the
 * callee's x0 and, when v0 is not NULL, its v0. A callee that throws out, ends its thread or the process ends the
 * process (an exit with its status, else a fatal error that names fn).
 */
RL_RUNTIME_API uint64_t rl_arm64_hook_call(rl_ctx *c, uint8_t *mem, uint64_t fn, uint64_t sp, const uint64_t *args,
                                           unsigned n, rl_v128 *v0);

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief The function of a dev build's RL_CODE_COLD slot not dispatched to yet: logs the entry at c->pc (rl_core_cold) and runs the cold code there. */
RL_RUNTIME_API uint64_t rl_dispatch_cold(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss or a misaligned target. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t off = target - c->disp_lo;
    uint64_t i = (off >> RL_ARM64_CODE_SHIFT) | (off << (64 - RL_ARM64_CODE_SHIFT));
    if (RL_UNLIKELY(i >= c->disp_count))
        return 0;
    return __atomic_load_n(&c->disp_table[i], __ATOMIC_ACQUIRE);
}

/** @brief Looks up the host function for guest address target; returns rl_dispatch_miss on a miss or a misaligned target. */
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

/**
 * @brief The preemption check of trampoline mode with resume (docs/abi.md
 * section 5.5): the registers are in the context and c->pc is the address the
 * check was about to go to, an entry. Runs the safe point hook (a signal
 * handler may run, and may change where the guest goes), then dispatches
 * there. Has the lifted signature so it stays a tail call.
 */
RL_RUNTIME_API uint64_t rl_arm64_preempt_resume(rl_ctx *c, uint8_t *mem);

/**
 * @brief The miss path of RL_JUMP: the target is in c->pc and the guest
 * address of the transferring instruction in c->pend.pc. Has the lifted
 * signature so the miss stays a tail call.
 */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/**
 * @brief What an A64 host function with the lifted ABI returns when it
 * returns normally: x30, the address its caller's RET would go to (docs/abi.md
 * section 5.4).
 */
static inline uint64_t rl_arm64_ret(const rl_ctx *c) { return c->x[30]; }

/**
 * @brief The slow path of a call site whose callee did not return the call's
 * return address, with the context stored (docs/abi.md section 5.4). to is
 * what the callee returned and pc the guest address of the call. RL_PENDING
 * with a pending record set passes up; anything else is a return to to:
 * records {RL_PEND_REDIRECT, pc = to, sp = RL_SP_NONE} with c->pc = pc, so
 * every host frame returns and the runtime entry (rl_call_guest) continues at
 * to, or reports an instruction abort for a target outside the guest's
 * virtual address range (rl_arm64_set_va_bits). Out of line and cold, so
 * the call site's slow path is a tail jump and its fast path stays as short
 * as a plain pending check. Returns RL_PENDING.
 */
RL_RUNTIME_API __attribute__((cold)) uint64_t rl_arm64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);

/** @brief Register values installed by an unwinder or longjmp: the guest unwinder's install step converts its own layout to this. */
typedef struct rl_resume_regs {
    /** @brief x0 to x30. */
    uint64_t x[31];
    /** @brief Target guest sp (the CFA-derived sp of the frame that owns the landing pad). */
    uint64_t sp;
    /** @brief Landing pad or resume guest pc. */
    uint64_t pc;
    /** @brief d8 to d15 (low 64 bits of v8 to v15). */
    uint64_t d8_15[8];
} rl_resume_regs;

/** @brief Install r into c, set an RL_PEND_UNWIND record and return RL_PENDING. Replaces the guest unwinder's register-install step and guest longjmp. */
RL_RUNTIME_API int rl_resume(rl_ctx *c, uint8_t *mem, const rl_resume_regs *r);

/**
 * @brief Override of the register-install routine of LLVM libunwind's arm64
 * resume (`RL_FN_OVERRIDE | RL_FN_MAY_UNWIND`): reads the register block at
 * guest address x0 (x0 to x29 at 8 * n, sp at 0xf8, pc at 0x100, d0 to d31
 * from 0x110), installs it and calls rl_resume with the block's pc and sp.
 * Returns RL_PENDING.
 */
RL_RUNTIME_API uint64_t rl_arm64_unw_jumpto(rl_ctx *c, uint8_t *mem);

/**
 * @brief The dispatch-table function at every landing pad that is not a
 * function entry: a computed jump to the pad stores the context, records
 * {pc = the pad, sp = c->sp, RL_PEND_UNWIND} and returns RL_PENDING, so the
 * host stack unwinds to the frame whose landing-pad dispatch owns the pad.
 */
RL_RUNTIME_API uint64_t rl_pad_resume(rl_ctx *c, uint8_t *mem);

/**
 * @brief Where a guest libc's jmp_buf keeps the registers setjmp saves:
 * x19 to x30 as 12 consecutive 8-byte slots, sp, and d8 to d15 as 8
 * consecutive slots (docs/abi.md section 7.1).
 */
typedef struct rl_arm64_jmp_layout {
    /** @brief Byte offset of x19; x20 to x30 follow. */
    uint32_t x19;
    /** @brief Byte offset of sp. */
    uint32_t sp;
    /** @brief Byte offset of d8; d9 to d15 follow. */
    uint32_t d8;
    /** @brief Bytes of the jmp_buf the layout uses. */
    uint32_t size;
} rl_arm64_jmp_layout;

/** @brief The newlib (devkitA64, libnx) layout: x19 at 0, sp at 96, d8 at 112, 176 bytes. The default. */
RL_RUNTIME_API extern const rl_arm64_jmp_layout rl_arm64_jmp_newlib;
/** @brief Sets the layout rl_arm64_setjmp and rl_arm64_longjmp use (the guest layer, from the guest's libc); NULL restores the default. */
RL_RUNTIME_API void rl_arm64_set_jmp_layout(const rl_arm64_jmp_layout *l);
/** @brief The layout in use. */
RL_RUNTIME_API const rl_arm64_jmp_layout *rl_arm64_jmp_layout_current(void);
/**
 * @brief Override of guest setjmp (`RL_FN_OVERRIDE`): saves x19 to x30, sp and
 * d8 to d15 into the jmp_buf at guest address x0 and returns with x0 = 0. The
 * caller's call site is a resume point at the return address (section 7.1).
 */
RL_RUNTIME_API uint64_t rl_arm64_setjmp(rl_ctx *c, uint8_t *mem);
/**
 * @brief Override of guest longjmp (`RL_FN_OVERRIDE | RL_FN_MAY_UNWIND`): reads
 * the jmp_buf at guest address x0 and calls rl_resume with pc = the saved x30,
 * the saved sp and x0 = w1, or 1 when w1 is 0. Returns RL_PENDING.
 */
RL_RUNTIME_API uint64_t rl_arm64_longjmp(rl_ctx *c, uint8_t *mem);
/**
 * @brief Override of a guest libc memcpy or memmove (`RL_FN_OVERRIDE`): copies
 * x2 bytes from guest address x1 to x0 as memmove does and returns with x0
 * unchanged (section 7.2).
 */
RL_RUNTIME_API uint64_t rl_arm64_memmove(rl_ctx *c, uint8_t *mem);
/**
 * @brief Override of a guest libc memset (`RL_FN_OVERRIDE`): fills x2 bytes at
 * guest address x0 with the low byte of x1 and returns with x0 unchanged
 * (section 7.2).
 */
RL_RUNTIME_API uint64_t rl_arm64_memset(rl_ctx *c, uint8_t *mem);
/** @brief rl_arm64_setjmp with an explicit layout and jmp_buf address. */
RL_RUNTIME_API int rl_arm64_setjmp_at(rl_ctx *c, uint8_t *mem, const rl_arm64_jmp_layout *l, uint64_t buf);
/** @brief rl_arm64_longjmp with an explicit layout, jmp_buf address and value. */
RL_RUNTIME_API int rl_arm64_longjmp_at(rl_ctx *c, uint8_t *mem, const rl_arm64_jmp_layout *l, uint64_t buf, uint32_t val);
/** @brief SVC #imm, implemented by the guest layer (the guest OS's system call). Arguments and results in c->x and c->v; clears the monitor. Returns RL_PENDING for thread or process exit. */
RL_RUNTIME_API int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm);
/** @brief BRK #imm: a guest breakpoint. Reports a guest crash naming imm; always returns RL_PENDING with RL_PEND_EXIT_PROCESS. */
RL_RUNTIME_API int rl_brk(rl_ctx *c, uint8_t *mem, uint32_t imm);
/** @brief Trap code bit of BRK (Arm64::trap): the code is BRK's immediate with this bit, else SVC's. */
#define RL_TRAP_BRK 0x10000u
/** @brief Trap code of the undefined-instruction exception (Arm64::trap): an unallocated word or UDF at c->pc. */
#define RL_TRAP_UNDEF 0x20000u
/** @brief Guard slow-path code of FP operations under a nonzero FPCR (rl_fp_slow). */
#define RL_SLOW_FPCR 0x46504352u
/** @brief Guard slow-path code of FP operations that must produce FPSR flags (rl_fp_slow). */
#define RL_SLOW_FLAGS 0x46505352u
/** @brief Guard slow-path code of misaligned atomic, ordered or exclusive accesses (rl_align_fault). */
#define RL_SLOW_ALIGN 0x414c4e47u
/** @brief UDF, HLT, an instruction relift cannot lift, or MSR to a read-only register. Reports a guest crash; always returns RL_PENDING with RL_PEND_EXIT_PROCESS. */
RL_RUNTIME_API __attribute__((cold)) int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief The undefined-instruction exception of the word at guest c->pc (RL_TRAP_UNDEF): rl_undefined with that word. */
RL_RUNTIME_API __attribute__((cold)) int rl_undefined_trap(rl_ctx *c, uint8_t *mem);

/**
 * @brief The slow path of an atomic, ordered or exclusive access whose address is not naturally aligned (no FEAT_LSE2 on
 * the guest CPU): the guest takes an alignment fault. Reports a guest crash naming the base register and its value, which is
 * the access address for the forms without an offset; always returns RL_PENDING with RL_PEND_EXIT_PROCESS.
 */
RL_RUNTIME_API __attribute__((cold)) int rl_align_fault(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

/**
 * @brief A pointer authentication failed on a CPU with FEAT_FPAC (or FEAT_FPACCOMBINE for a combined form: RETAA, BLRAA,
 * LDRAA and the like): the guest takes the pointer authentication fault instead of getting a pointer with an error
 * code, which on Linux is a SIGILL with ILL_ILLOPN at the instruction. Reports a guest crash naming the instruction and
 * pc; always returns RL_PENDING with RL_PEND_EXIT_PROCESS.
 */
RL_RUNTIME_API __attribute__((cold)) int rl_pac_fault(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

/** @brief Branch kinds rl_bti_fault takes (the lifter's `BTI_BR_X16`, `BTI_BR`, `BTI_BLR`). */
enum { RL_BTI_BR_X16 = 1, RL_BTI_BR = 2, RL_BTI_BLR = 3 };

/**
 * @brief Marks the guest 4 KiB pages of [addr, addr + size) as guarded pages (FEAT_BTI, the `PROT_BTI` of mmap and
 * mprotect on Linux) or not. A guest layer calls it as the guest changes its map; a forked process keeps the marks.
 */
RL_RUNTIME_API void rl_arm64_set_guarded(uint64_t addr, uint64_t size, int on);
/** @brief Whether the page of guest address addr is a guarded page. */
RL_RUNTIME_API int rl_arm64_guarded(uint64_t addr);
/** @brief Whether the instruction word insn may follow an indirect branch that set `BTYPE` to btype (0 to 3) in a guarded page: a BTI of the right kind, or PACIASP and PACIBSP, which accept every BTYPE (SCTLR_EL1.BT0 is 0 for user space). */
RL_RUNTIME_API int rl_bti_accepts(uint32_t insn, unsigned btype);
/**
 * @brief The branch target check of an indirect branch made at guest pc with kind (RL_BTI_*) to target: 1 when target is
 * in a guarded page and its instruction does not accept the branch's `BTYPE` (rl_bti_accepts), so the guest takes the
 * branch target exception; 0 otherwise, and always 0 while no page is guarded.
 */
RL_RUNTIME_API int rl_bti_fault(const uint8_t *mem, uint64_t pc, uint64_t target, uint32_t kind);
/** @brief The slow path of that check: reports the exception as a guest stop and returns RL_PENDING with RL_PEND_EXIT_PROCESS. */
RL_RUNTIME_API __attribute__((cold)) int rl_bti_stop(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

/** @brief MRS CNTPCT_EL0 and CNTVCT_EL0: the guest's clock (rl_guest_clock_ns, the host's monotonic clock by default) in ticks of rl_mrs_cntfrq. */
RL_RUNTIME_API uint64_t rl_mrs_cntpct(rl_ctx *c);
/** @brief MRS CNTFRQ_EL0: the rate the guest's counter runs at (rl_guest_desc.tick_hz). */
RL_RUNTIME_API uint64_t rl_mrs_cntfrq(void);
/** @brief MSR FPCR. Stores the value; reports in dev builds when it selects a mode the lifted code was not generated for. */
RL_RUNTIME_API void rl_msr_fpcr(rl_ctx *c, uint64_t v);
/** @brief WFE: block briefly or yield the host thread. A spurious wake is allowed by the architecture. */
RL_RUNTIME_API void rl_wfe(rl_ctx *c);

/** @brief MRS TPIDR_EL0. */
static inline uint64_t rl_mrs_tpidr_el0(const rl_ctx *c) { return c->tpidr_el0; }
/** @brief MSR TPIDR_EL0. */
static inline void rl_msr_tpidr_el0(rl_ctx *c, uint64_t v) { c->tpidr_el0 = v; }
/** @brief MRS TPIDRRO_EL0. MSR to it is UNDEFINED at EL0 and goes to rl_undefined. */
static inline uint64_t rl_mrs_tpidrro_el0(const rl_ctx *c) { return c->tpidrro_el0; }
/** @brief MRS CNTFRQ_EL0 (rl_mrs_cntfrq). */
static inline uint64_t rl_mrs_cntfrq_el0(void) { return rl_mrs_cntfrq(); }
/** @brief MRS CTR_EL0. */
static inline uint64_t rl_mrs_ctr_el0(void) { return RL_CTR_EL0; }
/** @brief MRS DCZID_EL0. */
static inline uint64_t rl_mrs_dczid_el0(void) { return RL_DCZID_EL0; }
/** @brief MRS FPCR. */
static inline uint64_t rl_mrs_fpcr(const rl_ctx *c) { return c->fpcr & RL_FPCR_GUEST; }
/** @brief MRS FPSR. */
static inline uint64_t rl_mrs_fpsr(const rl_ctx *c) { return c->fpsr; }
/** @brief MSR FPSR. */
static inline void rl_msr_fpsr(rl_ctx *c, uint64_t v) { c->fpsr = (uint32_t)v & RL_FPSR_MASK; }
/** @brief YIELD: host spin-wait hint. */
static inline void rl_yield(void)
{
#if defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
}
/** @brief SEV and SEVL: no effect, because rl_wfe never sleeps longer than its bounded wait. */
/** @brief Records the guest address of the SVC about to run (c->pc), for the guest layer's call handler. */
static inline void rl_svc_site(rl_ctx *c, uint64_t pc) { c->pc = pc; }
static inline void rl_sev(void) { __atomic_signal_fence(__ATOMIC_SEQ_CST); }

/**
 * @brief FP cut layer, exact slow paths. Values are IEEE bit patterns.
 *
 * fpcr is the generation-time FPCR of the calling function. fpsr is NULL in
 * the default build; in the fp-exact build it points to the FPSR local and the
 * cumulative bits are ORed in.
 *
 * The A64 frontend depends on the add, sub, mul, div, muladd and sqrt slow
 * paths and their inline fast paths below giving Arm's NaN results
 * (FPProcessNaNs, FPDefaultNaN): the emitter's lift leaves out the IR's NaN
 * handling after those operations (sail::exact_host, docs/abi.md 10.1). A
 * change that lets a host NaN through must first make exact_host keep it.
 */
RL_RUNTIME_API uint32_t rl_fp32_add(uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPSub, single. */
RL_RUNTIME_API uint32_t rl_fp32_sub(uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPMul, single. */
RL_RUNTIME_API uint32_t rl_fp32_mul(uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPDiv, single. */
RL_RUNTIME_API uint32_t rl_fp32_div(uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPMulAdd, single: addend + a * b with one rounding. */
RL_RUNTIME_API uint32_t rl_fp32_muladd(uint32_t addend, uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPSqrt, single. */
RL_RUNTIME_API uint32_t rl_fp32_sqrt(uint32_t a, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPRoundInt, single (FRINT*): rmode from enum rl_rmode; exact set for FRINTX. */
RL_RUNTIME_API uint32_t rl_fp32_round_int(uint32_t a, uint32_t rmode, int exact, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPRSqrtEstimate, single (FRSQRTE). */
RL_RUNTIME_API uint32_t rl_fp32_rsqrt_est(uint32_t a, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPAdd, double. */
RL_RUNTIME_API uint64_t rl_fp64_add(uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPSub, double. */
RL_RUNTIME_API uint64_t rl_fp64_sub(uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPMul, double. */
RL_RUNTIME_API uint64_t rl_fp64_mul(uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPDiv, double. */
RL_RUNTIME_API uint64_t rl_fp64_div(uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPMulAdd, double. */
RL_RUNTIME_API uint64_t rl_fp64_muladd(uint64_t addend, uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPSqrt, double. */
RL_RUNTIME_API uint64_t rl_fp64_sqrt(uint64_t a, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPRoundInt, double. */
RL_RUNTIME_API uint64_t rl_fp64_round_int(uint64_t a, uint32_t rmode, int exact, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPRSqrtEstimate, double. */
RL_RUNTIME_API uint64_t rl_fp64_rsqrt_est(uint64_t a, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPConvert between 16, 32 and 64-bit formats (FCVT). */
RL_RUNTIME_API uint64_t rl_fp_convert(uint64_t a, unsigned from_bits, unsigned to_bits, uint32_t rmode, uint32_t fpcr, uint32_t *fpsr);
/** @brief FPToFixed (FCVT[NPMZA][SU], fixed-point FCVTZ[SU]): fbits fraction bits, saturating, NaN gives 0. */
RL_RUNTIME_API uint64_t rl_fp_to_fixed(uint64_t a, unsigned from_bits, unsigned to_bits, unsigned fbits, int is_unsigned, uint32_t rmode, uint32_t fpcr, uint32_t *fpsr);
/** @brief FixedToFP (SCVTF, UCVTF, fixed-point forms). */
RL_RUNTIME_API uint64_t rl_fixed_to_fp(uint64_t a, unsigned from_bits, unsigned to_bits, unsigned fbits, int is_unsigned, uint32_t rmode, uint32_t fpcr, uint32_t *fpsr);

/**
 * @brief The calling convention of the slow paths the inline fast paths
 * take with FPCR zero and no FPSR pointer (rl_fp32_add_cold and the rest):
 * the callee keeps every register, vector registers included, so the rare
 * call costs the lifted code around it no spills.
 */
#if defined(__has_attribute)
#if __has_attribute(preserve_all) && (defined(__x86_64__) || defined(__aarch64__))
#define RL_FP_COLD __attribute__((preserve_all))
#endif
#endif
#ifndef RL_FP_COLD
#define RL_FP_COLD
#endif

/**
 * @brief The inline fast paths (rl_fadd32 and the rest): always inlined. Their slow cases are calls that keep every
 * register (RL_FP_COLD), so a copy is a few instructions; left to its heuristics the compiler kept an out-of-line copy
 * in FP-heavy lifted functions, a call per operation.
 */
#if defined(RL_COLD_TEXT)
#define RL_FP_INLINE static inline
#else
#define RL_FP_INLINE static inline __attribute__((always_inline))
#endif

/** @brief rl_fp32_add with FPCR zero and no FPSR pointer, for the inline fast path's slow case. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_add_cold(uint32_t a, uint32_t b);
/** @brief rl_fp32_sub, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_sub_cold(uint32_t a, uint32_t b);
/** @brief rl_fp32_mul, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_mul_cold(uint32_t a, uint32_t b);
/** @brief rl_fp32_div, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_div_cold(uint32_t a, uint32_t b);
/** @brief rl_fp64_add, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_add_cold(uint64_t a, uint64_t b);
/** @brief rl_fp64_sub, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_sub_cold(uint64_t a, uint64_t b);
/** @brief rl_fp64_mul, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_mul_cold(uint64_t a, uint64_t b);
/** @brief rl_fp64_div, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_div_cold(uint64_t a, uint64_t b);
/** @brief rl_fp32_muladd, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_muladd_cold(uint32_t addend, uint32_t a, uint32_t b);
/** @brief rl_fp64_muladd, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_muladd_cold(uint64_t addend, uint64_t a, uint64_t b);
/**
 * @brief rl_fp32_add with the FPCR fpcr and no FPSR pointer, keeping every register as rl_fp32_add_cold does: the one
 * slow call of an inline fast path whatever its mode, so each copy of the fast path calls out from one place.
 */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_add_cold_fpcr(uint32_t a, uint32_t b, uint32_t fpcr);
/** @brief rl_fp32_sub, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_sub_cold_fpcr(uint32_t a, uint32_t b, uint32_t fpcr);
/** @brief rl_fp32_mul, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_mul_cold_fpcr(uint32_t a, uint32_t b, uint32_t fpcr);
/** @brief rl_fp32_div, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_div_cold_fpcr(uint32_t a, uint32_t b, uint32_t fpcr);
/** @brief rl_fp64_add, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_add_cold_fpcr(uint64_t a, uint64_t b, uint32_t fpcr);
/** @brief rl_fp64_sub, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_sub_cold_fpcr(uint64_t a, uint64_t b, uint32_t fpcr);
/** @brief rl_fp64_mul, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_mul_cold_fpcr(uint64_t a, uint64_t b, uint32_t fpcr);
/** @brief rl_fp64_div, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_div_cold_fpcr(uint64_t a, uint64_t b, uint32_t fpcr);
/** @brief rl_fp32_muladd, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_muladd_cold_fpcr(uint32_t addend, uint32_t a, uint32_t b, uint32_t fpcr);
/** @brief rl_fp64_muladd, as rl_fp32_add_cold_fpcr. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_muladd_cold_fpcr(uint64_t addend, uint64_t a, uint64_t b, uint32_t fpcr);
#if defined(__x86_64__) && !defined(RL_FP_FLAGS)
/**
 * @brief FMADD/FMLA single (addend + a * b, one rounding) under FPCR.FZ and no flags: the host's fused multiply-add in its
 * own flush-to-zero mode, with the exact path for a NaN, an operand or result at the smallest normal boundary, or a host
 * without FMA.
 */
RL_RUNTIME_API uint32_t rl_fp32_muladd_fz(uint32_t addend, uint32_t a, uint32_t b);
/** @brief rl_fp32_muladd_fz for double precision. */
RL_RUNTIME_API uint64_t rl_fp64_muladd_fz(uint64_t addend, uint64_t a, uint64_t b);
#endif
#if defined(__x86_64__)
/**
 * @brief 1 when the host has FMA3 (found once, before main): lifted code without FPSR flags then runs FMADD and FMLA as
 * one VFMADD231SS or VFMADD231SD, written as inline assembly, which needs no -mfma for the rest of the code.
 */
RL_RUNTIME_API extern int rl_fp_host_fma;
#endif
/** @brief rl_fp32_sqrt, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint32_t rl_fp32_sqrt_cold(uint32_t a);
/** @brief rl_fp64_sqrt, as rl_fp32_add_cold. */
RL_RUNTIME_API RL_FP_COLD uint64_t rl_fp64_sqrt_cold(uint64_t a);

/*
 * FPSR flags on host hardware (docs/abi.md section 10.1). The lifted
 * functions the build's flags-live analysis marks are compiled with
 * RL_FP_FLAGS and strict FP semantics: host FP operations raise the host's
 * sticky flags, fp.c deposits its flags there too, and MRS FPSR ORs them,
 * mapped to Arm bits, into the FPSR slot. Other code never reads them.
 */

/** @brief 1 in lifted code of a program that produces FPSR flags (the home of the arm64 frontend's FP_FLAGS slot). */
#if defined(RL_FP_FLAGS)
#define RL_FP_FLAGS_ON 1
#else
#define RL_FP_FLAGS_ON 0
#endif

/**
 * @brief x86-64 only: the thread's sticky FPSR.IDC (0x80), which MXCSR cannot hold (its DE flag is set by every denormal
 * operand, FZ or not). Raised by the exact path when FZ flushes an input; read by MRS FPSR and cleared by MSR FPSR.
 */
RL_RUNTIME_API uint32_t rl_fp_idc_get(void);
/** @brief Sets the thread's sticky IDC (x86-64). */
RL_RUNTIME_API void rl_fp_idc_raise(void);
/** @brief Clears the thread's sticky IDC (x86-64). */
RL_RUNTIME_API void rl_fp_idc_clear(void);

/** @brief The host's sticky FP flags as FPSR bits IOC, DZC, OFC, UFC, IXC (and IDC). */
static inline uint32_t rl_fp_host_flags(void)
{
#if defined(__x86_64__)
    unsigned m = _mm_getcsr();
    return (m & 1u) | ((m >> 1) & 0x1Eu) | rl_fp_idc_get();
#elif defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    return (uint32_t)v & 0x9Fu;
#else
    return 0;
#endif
}

/** @brief Clears the host's sticky FP flags. */
static inline void rl_fp_host_clear(void)
{
#if defined(__x86_64__)
    _mm_setcsr(_mm_getcsr() & ~0x3Fu);
    rl_fp_idc_clear();
#elif defined(__aarch64__)
    __asm__ volatile("msr fpsr, xzr" ::: "memory");
#endif
}

#if defined(__x86_64__)
/** @brief One host FP operation on a and b that the compiler keeps, for the flags it raises: x86 (an SSE instruction) or arm (an A64 one). */
#define RL_FP_HOST_OP(x86, arm, a, b)                              \
    do {                                                           \
        float rl_a_ = (a), rl_b_ = (b);                            \
        __asm__ volatile(x86 " %1, %0" : "+x"(rl_a_) : "x"(rl_b_)); \
    } while (0)
#elif defined(__aarch64__)
#define RL_FP_HOST_OP(x86, arm, a, b)                                       \
    do {                                                                    \
        float rl_a_ = (a), rl_b_ = (b);                                     \
        __asm__ volatile(arm " %s0, %s0, %s1" : "+w"(rl_a_) : "w"(rl_b_)); \
    } while (0)
#endif

/** @brief rl_fp_host_raise for any set of flags other than IXC alone. */
RL_RUNTIME_API void rl_fp_host_raise_any(uint32_t f);

/**
 * @brief ORs FPSR bits into the host's sticky FP flags (IDC only on arm64).
 * A host FP operation that raises the same flag is far cheaper than writing
 * MXCSR or FPSR, so IXC alone, by far the most common, comes from 1 +
 * 2^-100 inline and other sets from rl_fp_host_raise_any.
 */
RL_FP_INLINE void rl_fp_host_raise(uint32_t f)
{
#if defined(__x86_64__) || defined(__aarch64__)
    if (RL_UNLIKELY(f != 0x10u)) {
        if (f)
            rl_fp_host_raise_any(f);
    } else {
        RL_FP_HOST_OP("addss", "fadd", 1.0f, 0x1p-100f);
    }
#else
    (void)f;
#endif
}

/** @brief MRS FPSR: the slot value with the host's flags in flag-producing programs. */
static inline uint32_t rl_mrs_fpsr_flags(uint32_t slot)
{
#if defined(RL_FP_FLAGS)
    return slot | rl_fp_host_flags();
#else
    return slot;
#endif
}

/**
 * @brief After MSR FPSR (the slot takes the value): clears the host's flags.
 * Also in code built without RL_FP_FLAGS, because a write there may start
 * the region of a read in flag-producing code; clearing flags nothing reads
 * changes nothing.
 */
static inline void rl_msr_fpsr_flags(void) { rl_fp_host_clear(); }

/** @brief Raises FPSR flags an IR-built FP operation computed (compares, min/max, estimates); free without RL_FP_FLAGS. */
RL_FP_INLINE void rl_fp_raise(uint32_t f)
{
#if defined(RL_FP_FLAGS)
    if (RL_UNLIKELY(f))
        rl_fp_host_raise(f);
#else
    (void)f;
#endif
}

/** @brief True when the host's native IEEE operation gives the guest result for this FPCR, except possibly for NaN bits. */
RL_FP_INLINE int rl_fp_fast(uint32_t fpcr, const uint32_t *fpsr)
{
#if defined(__aarch64__)
    (void)fpcr;
    return fpsr == 0;
#else
    return fpsr == 0 && (fpcr & RL_FPCR_MODE) == 0;
#endif
}

/**
 * @brief rl_fp_fast for the operations whose emitted code is exact under FPCR.FZ (the set of `fz_tolerant` in the lifter):
 * FZ alone is allowed where RL_FP_FZ_HOST is 1, every other mode bit takes the slow path as in rl_fp_fast.
 */
RL_FP_INLINE int rl_fp_fastz(uint32_t fpcr, const uint32_t *fpsr)
{
#if defined(__aarch64__)
    (void)fpcr;
    return fpsr == 0;
#else
    return fpsr == 0 && (fpcr & (RL_FPCR_MODE & ~((RL_FP_FZ_HOST || RL_FP_FZ_CHECK) ? RL_FPCR_FZ : 0u))) == 0;
#endif
}

#if defined(__x86_64__)
/** @brief Reads the host's MXCSR. */
static inline uint32_t rl_csr_get(void)
{
    uint32_t v;
    __asm__ volatile("stmxcsr %0" : "=m"(v));
    return v;
}

/** @brief Writes the host's MXCSR. */
static inline void rl_csr_put(uint32_t v) { __asm__ volatile("ldmxcsr %0" : : "m"(v) : "memory"); }

/** @brief MXCSR.FTZ and DAZ: the host flush that A64's FPCR.FZ matches (rl_fp_fz_host tests). */
#define RL_CSR_FZ 0x8040u
#endif

/**
 * @brief Reports lifted code that found MXCSR's flush bits csr & RL_CSR_FZ out of step with FPCR.FZ (fz) in an
 * RL_FP_MXCSR build compiled with RL_CHECKS, and aborts: a runtime entry or exit that does not keep the mode.
 */
RL_RUNTIME_API _Noreturn void rl_fp_mxcsr_bad(int fz, uint32_t csr);

#if RL_FP_MXCSR && defined(RL_CHECKS)
/** @brief In RL_CHECKS builds, checks that MXCSR's flush bits are set exactly when fz is. */
#define RL_FP_MXCSR_CHECK(fz)                                                     \
    do {                                                                          \
        uint32_t rl_mx_ = rl_csr_get();                                           \
        if (RL_UNLIKELY((rl_mx_ & RL_CSR_FZ) != ((fz) ? RL_CSR_FZ : 0u)))        \
            rl_fp_mxcsr_bad((fz) != 0, rl_mx_);                                   \
    } while (0)
#else
#define RL_FP_MXCSR_CHECK(fz) ((void)0)
#endif

/**
 * @brief In RL_FP_MXCSR code, ties the FP value v to its place among the volatile statements that change MXCSR, so the
 * compiler moves no host operation on it across a mode change; no instruction. Nothing elsewhere.
 */
#if RL_FP_MXCSR
#define RL_FP_MXCSR_TIE(v) __asm__ volatile("" : "+x"(v))
#else
#define RL_FP_MXCSR_TIE(v) ((void)0)
#endif

/**
 * @brief After MSR FPCR, with fpcr the new value of the slot: in RL_FP_MXCSR code, sets MXCSR's flush bits to FPCR.FZ
 * (one MXCSR read, a write only on a change). On an arm64 host it sets the host's FPCR to the guest's, as
 * rl_host_set_fpcr does: the inline fast paths there compute in the host's mode (rl_fp_fastz) and rely on it. Nothing
 * elsewhere.
 */
static inline void rl_msr_fpcr_mode(uint32_t fpcr)
{
#if RL_FP_MXCSR
    uint32_t csr = rl_csr_get(), want = (fpcr & RL_FPCR_FZ) ? RL_CSR_FZ : 0u;
    if ((csr & RL_CSR_FZ) != want)
        rl_csr_put((csr & ~RL_CSR_FZ) | want);
#elif defined(__aarch64__)
    uint64_t v = fpcr & RL_FPCR_GUEST;
    __asm__ volatile("msr fpcr, %0" ::"r"(v));
#else
    (void)fpcr;
#endif
}

/**
 * @brief True when a NaN result of the inline fast path must come from the
 * slow path instead. On x86-64 the host NaN rules differ from Arm's; on
 * arm64 the host gives Arm's, but the compiler may fold an operation whose
 * NaN it does not keep (x * 1.0 to x keeps a signaling NaN). Must stay 1 on
 * every host: the emitter's lift has no NaN handling of its own for these
 * operations (`lift_for_emit`, see the FP cut layer above).
 */
static inline int rl_fp_nan_fixup(void) { return 1; }

/**
 * @brief In flag-producing programs, true when the host result u needs the
 * slow path: a NaN (as rl_fp_nan_fixup), or, on x86-64 when tiny is set,
 * a result of exactly the smallest normal magnitude, which x86 (tininess
 * after rounding) may give without the UFC Arm (before rounding) raises.
 * Sums and differences pass tiny 0: every finite value is a multiple of the
 * smallest subnormal, so a sum below the smallest normal is exact and raises
 * no UFC on either. The test is on the result's bits, which strict FP
 * semantics do not make dearer as they do a compare.
 */
RL_FP_INLINE int rl_fp_flags_fixup(uint64_t u, unsigned bits, int tiny)
{
    uint64_t mag = bits == 32 ? (u & 0x7FFFFFFFu) : (u & 0x7FFFFFFFFFFFFFFFull);
    uint64_t inf = bits == 32 ? 0x7F800000u : 0x7FF0000000000000ull;
#if defined(__aarch64__)
    (void)tiny;
    return RL_UNLIKELY(mag > inf);
#else
    uint64_t min = bits == 32 ? 0x00800000u : 0x0010000000000000ull;
    return RL_UNLIKELY(mag > inf) || (tiny && RL_UNLIKELY(mag == min));
#endif
}

/**
 * @brief Hides from the compiler what it knows of u on the path that
 * reaches it. Where a fast path and the call of its slow path meet, the
 * compiler would otherwise copy the code after the meeting into both, to
 * use on the fast path what the fixup test proved (on x86-64 that doubled
 * the code of FP-heavy functions). The slow path is rare, so the copy
 * gains nothing.
 */
#define RL_FP_OPAQUE(u) __asm__("" : "+r"(u))

/**
 * @brief Whether the host result r (its bits u, of type U) of an inline fast
 * path must come from the slow path instead: rl_fp_flags_fixup in
 * flag-producing programs (tiny as there), else a NaN result.
 */
#if defined(RL_FP_FLAGS)
#define RL_FP_NEEDS_SLOW_(U, u, r, tiny) rl_fp_flags_fixup((uint64_t)(u), sizeof(U) * 8, tiny)
#else
#define RL_FP_NEEDS_SLOW_(U, u, r, tiny) (rl_fp_nan_fixup() && RL_UNLIKELY((r) != (r)))
#endif

RL_FP_INLINE int rl_fp_qnan_take(unsigned bits, uint32_t fpcr, uint64_t a, uint64_t b, uint64_t *u)
{
    const uint64_t m = bits == 32 ? 0x7FFFFFFFu : 0x7FFFFFFFFFFFFFFFull, inf = bits == 32 ? 0x7F800000u : 0x7FF0000000000000ull;
    const uint64_t q = bits == 32 ? 0x00400000u : 0x0008000000000000ull;
    const int na = (a & m) > inf, nb = (b & m) > inf;
    if ((fpcr & RL_FPCR_DN) || (na && !(a & q)) || (nb && !(b & q)) || !(na || nb))
        return 0;
    *u = na ? a : b;
    return 1;
}

/** @brief Whether the bits v of a binary32 or binary64 (bits wide) are a nonzero denormal. */
RL_FP_INLINE int rl_fz_denorm(unsigned bits, uint64_t v)
{
    uint64_t mag = bits == 32 ? (v & 0x7FFFFFFFu) : (v & 0x7FFFFFFFFFFFFFFFull);
    uint64_t one = bits == 32 ? 0x00800000u : 0x0010000000000000ull;
    return mag != 0 && mag < one;
}

/** @brief The operation classes of rl_fz_pre. */
enum { RL_FZ_ADD, RL_FZ_MUL, RL_FZ_DIV };

/**
 * @brief Under FZ in flag-producing x86-64 code, whether the operation op (RL_FZ_ADD for a sum or difference) of the
 * bits a and b (bits wide) must take the exact path, decided before the host runs it: an operand is denormal, or the
 * exact result may be tiny. Every other case has a result of at least the smallest normal magnitude (or zero, or not a
 * number) on A64 and on the host alike, which FZ does not change, and the host raises the flags A64 does, in either
 * MXCSR flush mode. With ea, eb the biased exponents of nonzero normal operands, M the fraction bits and the smallest
 * normal 2^(1 - bias):
 * - a sum is a multiple of 2^(min(ea, eb) - bias - M), so it is zero or not tiny when min(ea, eb) >= M + 1; when the
 *   exponents differ by 2 or more it exceeds half the larger operand, at least 2^(1 - bias). Slow: both below M + 2.
 * - a product is at least 2^(ea + eb - 2 * bias): slow when ea + eb < bias + 1.
 * - a quotient exceeds 2^(ea - eb - 1): slow when ea - eb < 2 - bias.
 * A zero operand gives an exact zero, the other operand, or a division by zero, with the same flags on both.
 */
RL_FP_INLINE int rl_fz_pre(int op, unsigned bits, uint64_t a, uint64_t b)
{
    const unsigned frac = bits == 32 ? 23 : 52;
    const int64_t bias = bits == 32 ? 127 : 1023;
    const uint64_t m = bits == 32 ? 0x7FFFFFFFu : 0x7FFFFFFFFFFFFFFFull, one = (uint64_t)1 << frac;
    const uint64_t ma = a & m, mb = b & m;
    if ((ma != 0 && ma < one) || (mb != 0 && mb < one))
        return 1;
    if (ma == 0 || mb == 0)
        return 0;
    const int64_t ea = (int64_t)(ma >> frac), eb = (int64_t)(mb >> frac);
    switch (op) {
    case RL_FZ_ADD:
        return ea < (int64_t)frac + 2 && eb < (int64_t)frac + 2;
    case RL_FZ_MUL:
        return ea + eb < bias + 1;
    default:
        return ea - eb < 2 - bias;
    }
}

/**
 * @brief Under FZ in flag-producing x86-64 code, whether addend + a * b (bits wide) must take the exact path, decided
 * before the host's fused operation: an operand is denormal, or the exact result may be tiny. A zero product leaves the
 * addend. Otherwise, with M the fraction bits, the exact product is a multiple of 2^(ea + eb - 2 * bias - 2 * M), at
 * least 2^(1 - bias) (the smallest normal) when ea + eb >= bias + 1 + 2 * M; then an addend of exponent ec >= M + 1 is a
 * multiple of 2^(1 - bias) too, so the sum is zero or not tiny, and a smaller one is below 2^-M of the product, so the
 * sum is not tiny either. The addend needs no bound of its own.
 */
RL_FP_INLINE int rl_fz_pre_fma(unsigned bits, uint64_t c, uint64_t a, uint64_t b)
{
    const unsigned frac = bits == 32 ? 23 : 52;
    const int64_t bias = bits == 32 ? 127 : 1023;
    const uint64_t m = bits == 32 ? 0x7FFFFFFFu : 0x7FFFFFFFFFFFFFFFull, one = (uint64_t)1 << frac;
    const uint64_t ma = a & m, mb = b & m, mc = c & m;
    if ((ma != 0 && ma < one) || (mb != 0 && mb < one) || (mc != 0 && mc < one))
        return 1;
    if (ma == 0 || mb == 0)
        return 0;
    return (int64_t)(ma >> frac) + (int64_t)(mb >> frac) < bias + 1 + 2 * (int64_t)frac;
}

/**
 * @brief Under FZ, whether the host's result u of a, b (a * b + c for a fused operation passes c as b's partner by the
 * caller) needs the exact path: an operand or the result is denormal, or (tiny) a result of zero from two nonzero
 * operands (a multiplication or division that underflowed). The sticky flags then are the host's own for the cases left.
 */
RL_FP_INLINE int rl_fz_slow(unsigned bits, int tiny, uint64_t a, uint64_t b, uint64_t u)
{
    uint64_t m = bits == 32 ? 0x7FFFFFFFu : 0x7FFFFFFFFFFFFFFFull;
    return rl_fz_denorm(bits, a) || rl_fz_denorm(bits, b) || rl_fz_denorm(bits, u) ||
           (tiny && (((u & m) == 0 && (a & m) != 0 && (b & m) != 0) || (u & m) == (bits == 32 ? 0x00800000u : 0x0010000000000000ull)));
}

#if RL_FP_FZ_HOST && RL_FP_MXCSR
/* The host's flush mode is the guest's already (RL_FP_MXCSR): the operation only keeps its place among the mode changes. */
#define RL_FZ_BEGIN(fpcr, x, y)                                                        \
    const int fz_ = ((fpcr) & RL_FPCR_FZ) != 0;                                        \
    const uint32_t csr_ = 0;                                                           \
    RL_FP_MXCSR_CHECK(fz_);                                                            \
    __asm__ volatile("" : "+x"(x), "+x"(y))
#define RL_FZ_END(r)                                                                   \
    __asm__ volatile("" : "+x"(r));                                                    \
    (void)csr_
#define RL_FZ_TINY(U, u, tiny)                                                         \
    (fz_ && (tiny) && ((sizeof(U) == 4 ? (uint64_t)(u) & 0x7FFFFFFFu : (uint64_t)(u) & 0x7FFFFFFFFFFFFFFFull) ==   \
                       (sizeof(U) == 4 ? 0x00800000u : 0x0010000000000000ull)))
#elif RL_FP_FZ_HOST
/* Host flush-to-zero around one operation: operands tied after the mode is set, the result before it is restored. */
#define RL_FZ_BEGIN(fpcr, x, y)                                                        \
    uint32_t csr_ = 0;                                                                 \
    int fz_ = ((fpcr) & RL_FPCR_FZ) != 0;                                              \
    if (fz_) {                                                                         \
        csr_ = rl_csr_get();                                                           \
        rl_csr_put(csr_ | RL_CSR_FZ);                                                  \
        __asm__ volatile("" : "+x"(x), "+x"(y));                                       \
    }
#define RL_FZ_END(r)                                                                   \
    if (fz_) {                                                                         \
        __asm__ volatile("" : "+x"(r));                                                \
        rl_csr_put(csr_);                                                              \
    }
/* A result of the smallest normal magnitude may be a tiny result the host rounded up (A64 flushes it): exact path. */
#define RL_FZ_TINY(U, u, tiny)                                                         \
    (fz_ && (tiny) && ((sizeof(U) == 4 ? (uint64_t)(u) & 0x7FFFFFFFu : (uint64_t)(u) & 0x7FFFFFFFFFFFFFFFull) ==   \
                       (sizeof(U) == 4 ? 0x00800000u : 0x0010000000000000ull)))
#else
#if RL_FP_FZ_CHECK
/* Under FZ the operands passed rl_fz_pre: the host's result and flags are A64's in either MXCSR flush mode. */
#define RL_FZ_BEGIN(fpcr, x, y)                                \
    const int fz_ = ((fpcr) & RL_FPCR_FZ) != 0;                 \
    RL_FP_MXCSR_CHECK(fz_);                                     \
    RL_FP_MXCSR_TIE(x);                                         \
    RL_FP_MXCSR_TIE(y)
#define RL_FZ_END(r) \
    RL_FP_MXCSR_TIE(r); \
    (void)fz_
#define RL_FZ_TINY(U, u, tiny) 0
#else
#define RL_FZ_BEGIN(fpcr, x, y) \
    const int fz_ = 0;          \
    const uint32_t csr_ = 0
#define RL_FZ_END(r) ((void)fz_, (void)csr_)
#define RL_FZ_TINY(U, u, tiny) 0
#endif
#endif

/**
 * @brief 1 where a scalar FP operation of a program that keeps no FPSR flags (fpsr NULL) is the host's own A64
 * instruction: an arm64 host, whose FPCR holds the guest's mode bits while lifted code runs (rl_host_set_fpcr,
 * rl_msr_fpcr_mode). The instruction is deterministic given FPCR, so its result is the guest's bit for bit, NaNs, FZ,
 * DN and the rounding mode included. FPCR.AH, FIZ and NEP (FEAT_AFP) are outside RL_FPCR_GUEST: the guest cores have no
 * FEAT_AFP and the host runs with them clear. Each operation is one volatile asm, so the compiler neither folds it (x *
 * 1.0 to x would keep a signaling NaN), contracts it into a fused operation, reassociates it, nor moves it across an
 * FPCR write.
 */
#if defined(__aarch64__)
#define RL_FP_HOST_INSN 1
#else
#define RL_FP_HOST_INSN 0
#endif

/** @brief In RL_FP_HOST_INSN code: r = the A64 instruction insn (an asm template) on x and y. Elsewhere never reached. */
#if RL_FP_HOST_INSN
#define RL_FP_HOST2(insn, r, x, y) __asm__ volatile(insn : "=w"(r) : "w"(x), "w"(y))
#else
#define RL_FP_HOST2(insn, r, x, y) ((void)(y), (r) = (x))
#endif

/*
 * Every way off the fast path ends in one call (the exact path, keeping every register when there is no FPSR pointer),
 * so a copy of the fast path in lifted code is the checks, the host operation and one call: lifted functions hold
 * thousands of copies, and each further call site made them slower to compile than the code they run.
 */
#define RL_FP_BINOP(name, slow, T, U, expr, tiny, op, insn)                             \
    RL_FP_INLINE U name(U a, U b, uint32_t fpcr, uint32_t *fpsr)                       \
    {                                                                                  \
        if (RL_FP_HOST_INSN && RL_LIKELY(fpsr == 0)) {                                 \
            T hx_, hy_, hr_;                                                           \
            U hu_;                                                                     \
            memcpy(&hx_, &a, sizeof hx_);                                              \
            memcpy(&hy_, &b, sizeof hy_);                                              \
            RL_FP_HOST2(insn, hr_, hx_, hy_);                                          \
            memcpy(&hu_, &hr_, sizeof hu_);                                            \
            return hu_;                                                                \
        }                                                                              \
        if (RL_LIKELY(rl_fp_fastz(fpcr, fpsr) &&                                        \
                      !(RL_FP_FZ_CHECK && (fpcr & RL_FPCR_FZ) && rl_fz_pre(op, sizeof(U) * 8, a, b)))) { \
            T x, y, r;                                                                 \
            U u_;                                                                      \
            memcpy(&x, &a, sizeof x);                                                  \
            memcpy(&y, &b, sizeof y);                                                  \
            RL_FZ_BEGIN(fpcr, x, y);                                                   \
            r = (expr);                                                                \
            RL_FZ_END(r);                                                              \
            memcpy(&u_, &r, sizeof u_);                                                \
            if (RL_LIKELY(!(RL_FZ_TINY(U, u_, tiny) || RL_FP_NEEDS_SLOW_(U, u_, r, tiny)))) { \
                RL_FP_OPAQUE(u_);                                                      \
                return u_;                                                             \
            }                                                                          \
            uint64_t qn_;                                                              \
            if (rl_fp_qnan_take(sizeof(U) * 8, fpcr, a, b, &qn_)) {                     \
                u_ = (U)qn_;                                                           \
                RL_FP_OPAQUE(u_);                                                      \
                return u_;                                                             \
            }                                                                          \
        }                                                                              \
        return fpsr ? slow(a, b, fpcr, fpsr) : slow##_cold_fpcr(a, b, fpcr);           \
    }

/** @brief FADD single, inline fast path. */
RL_FP_BINOP(rl_fadd32, rl_fp32_add, float, uint32_t, x + y, 0, RL_FZ_ADD, "fadd %s0, %s1, %s2")
/** @brief FSUB single, inline fast path. */
RL_FP_BINOP(rl_fsub32, rl_fp32_sub, float, uint32_t, x - y, 0, RL_FZ_ADD, "fsub %s0, %s1, %s2")
/** @brief FMUL single, inline fast path. */
RL_FP_BINOP(rl_fmul32, rl_fp32_mul, float, uint32_t, x * y, 1, RL_FZ_MUL, "fmul %s0, %s1, %s2")
/** @brief FDIV single, inline fast path. */
RL_FP_BINOP(rl_fdiv32, rl_fp32_div, float, uint32_t, x / y, 1, RL_FZ_DIV, "fdiv %s0, %s1, %s2")
/** @brief FADD double, inline fast path. */
RL_FP_BINOP(rl_fadd64, rl_fp64_add, double, uint64_t, x + y, 0, RL_FZ_ADD, "fadd %d0, %d1, %d2")
/** @brief FSUB double, inline fast path. */
RL_FP_BINOP(rl_fsub64, rl_fp64_sub, double, uint64_t, x - y, 0, RL_FZ_ADD, "fsub %d0, %d1, %d2")
/** @brief FMUL double, inline fast path. */
RL_FP_BINOP(rl_fmul64, rl_fp64_mul, double, uint64_t, x * y, 1, RL_FZ_MUL, "fmul %d0, %d1, %d2")
/** @brief FDIV double, inline fast path. */
RL_FP_BINOP(rl_fdiv64, rl_fp64_div, double, uint64_t, x / y, 1, RL_FZ_DIV, "fdiv %d0, %d1, %d2")

#undef RL_FP_BINOP

/*
 * Vector FADD, FSUB and FMUL of a whole 128-bit register (.4S and .2D), as the lifter's arm64.vf* intrinsics: each lane
 * is the scalar helper's result on that lane (rl_fadd32 and the rest), so the A64 semantics are the scalar ones. On an
 * arm64 host the instruction itself, as the scalar helpers. On x86-64 in programs that do not
 * hold the guest's flush mode in MXCSR: one packed host operation when every lane would take the scalar fast path
 * there (FPCR zero or FZ alone, no lane's operands failing rl_fz_pre under FZ, no lane's result needing the fix-up of
 * RL_FP_NEEDS_SLOW_), else the scalar helper on each lane. In programs that keep FPSR flags the packed operation raises
 * the union of the host flags the lanes' scalar operations raise (MXCSR's flags are sticky), and a lane that leaves for
 * the scalar helper raises its own again, as the scalar path does. Elsewhere the scalar helper on each lane.
 */
typedef float rl_vf32x4 __attribute__((vector_size(16)));
typedef double rl_vf64x2 __attribute__((vector_size(16)));

#if RL_FP_HOST_INSN
#define RL_VFP_HOST(insn, r, x, y) __asm__ volatile(insn : "=w"(r) : "w"(x), "w"(y))
#define RL_VFP_FAST 1
#elif defined(__x86_64__) && !RL_FP_MXCSR
#define RL_VFP_FAST 1
#else
#define RL_VFP_FAST 0
#endif

/*
 * The checks of the packed path, on all lanes at once (each lane exactly as the scalar helper decides it): Vu is the
 * lanes' unsigned vector type, bits the width, op the rl_fz_pre class, tiny the result rule. An operand check (FZ
 * only): a lane leaves when an operand is denormal, or, both nonzero, the exact result may be tiny (rl_fz_pre). A
 * result check: a lane leaves when the result is a NaN, or, with tiny, of the smallest normal magnitude
 * (RL_FP_NEEDS_SLOW_; on x86-64 in flag-keeping programs, and every NaN otherwise).
 */
#define RL_VFP_ANY_(Vu, v) ((v)[0] | (v)[1] | (sizeof(Vu) / sizeof((v)[0]) > 2 ? (v)[sizeof(Vu) / sizeof((v)[0]) > 2 ? 2 : 0] | (v)[sizeof(Vu) / sizeof((v)[0]) > 2 ? 3 : 1] : 0))
#define RL_VFP_PRE_(Vu, bits, op, ua, ub)                                                                        \
    ({                                                                                                       \
        const Vu m_ = (Vu){} + ((bits) == 32 ? 0x7FFFFFFFull : 0x7FFFFFFFFFFFFFFFull);                    \
        const Vu one_ = (Vu){} + ((bits) == 32 ? 0x00800000ull : 0x0010000000000000ull);                   \
        const unsigned frac_ = (bits) == 32 ? 23 : 52;                                                       \
        const Vu ma_ = (ua) & m_, mb_ = (ub) & m_;                                                           \
        Vu den_ = (Vu)((ma_ - 1) < (one_ - 1)) | (Vu)((mb_ - 1) < (one_ - 1));                               \
        Vu nz_ = (Vu)(ma_ != 0) & (Vu)(mb_ != 0);                                                            \
        Vu ea_ = ma_ >> frac_, eb_ = mb_ >> frac_;                                                           \
        Vu t_ = (op) == RL_FZ_MUL ? (Vu)(ea_ + eb_ < ((Vu){} + ((bits) == 32 ? 128u : 1024u)))              \
                : (op) == RL_FZ_DIV ? (Vu)(ea_ + ((Vu){} + ((bits) == 32 ? 125u : 1021u)) < eb_)              \
                                   : (Vu)(ea_ < ((Vu){} + frac_ + 2)) & (Vu)(eb_ < ((Vu){} + frac_ + 2));     \
        Vu p_ = den_ | (nz_ & t_);                                                                           \
        RL_VFP_ANY_(Vu, p_) != 0;                                                                            \
    })
#if defined(RL_FP_FLAGS) && !defined(__aarch64__)
#define RL_VFP_POST_TINY_ 1
#else
#define RL_VFP_POST_TINY_ 0
#endif
#define RL_VFP_POST_(Vu, bits, tiny, ur)                                                                         \
    ({                                                                                                       \
        const Vu m_ = (Vu){} + ((bits) == 32 ? 0x7FFFFFFFull : 0x7FFFFFFFFFFFFFFFull);                    \
        const Vu inf_ = (Vu){} + ((bits) == 32 ? 0x7F800000ull : 0x7FF0000000000000ull);                  \
        const Vu min_ = (Vu){} + ((bits) == 32 ? 0x00800000ull : 0x0010000000000000ull);                   \
        Vu mag_ = (ur) & m_;                                                                                 \
        Vu q_ = (Vu)(mag_ > inf_);                                                                           \
        if (RL_VFP_POST_TINY_ && (tiny))                                                                     \
            q_ |= (Vu)(mag_ == min_);                                                                        \
        RL_VFP_ANY_(Vu, q_) != 0;                                                                            \
    })

#define RL_VFP_BINOP(name, scal, T, V, Vu, U, n, expr, tiny, op, insn)                                           \
    RL_FP_INLINE rl_u128 name(rl_u128 a, rl_u128 b, uint32_t fpcr)                                           \
    {                                                                                                        \
        if (RL_FP_HOST_INSN) {                                                                               \
            V x, y, r;                                                                                       \
            memcpy(&x, &a, 16);                                                                              \
            memcpy(&y, &b, 16);                                                                              \
            RL_VFP_HOST2_(insn, r, x, y);                                                                    \
            rl_u128 o;                                                                                       \
            memcpy(&o, &r, 16);                                                                              \
            return o;                                                                                        \
        }                                                                                                    \
        Vu ua, ub;                                                                                           \
        memcpy(&ua, &a, 16);                                                                                 \
        memcpy(&ub, &b, 16);                                                                                 \
        if (RL_VFP_FAST && RL_LIKELY(rl_fp_fastz(fpcr, 0)) &&                                                \
            RL_LIKELY(!(RL_FP_FZ_CHECK && (fpcr & RL_FPCR_FZ) && RL_VFP_PRE_(Vu, sizeof(U) * 8, op, ua, ub)))) { \
            V x, y, r;                                                                                       \
            memcpy(&x, &a, 16);                                                                              \
            memcpy(&y, &b, 16);                                                                              \
            r = (expr);                                                                                      \
            Vu ur;                                                                                           \
            memcpy(&ur, &r, 16);                                                                             \
            if (RL_LIKELY(!RL_VFP_POST_(Vu, sizeof(U) * 8, tiny, ur))) {                                     \
                rl_u128 o;                                                                                   \
                memcpy(&o, &ur, 16);                                                                         \
                RL_FP_OPAQUE(o);                                                                             \
                return o;                                                                                    \
            }                                                                                                \
        }                                                                                                    \
        U la[n], lb[n], lr[n];                                                                               \
        memcpy(la, &a, 16);                                                                                  \
        memcpy(lb, &b, 16);                                                                                  \
        for (int i = 0; i < (n); i++)                                                                        \
            lr[i] = scal(la[i], lb[i], fpcr, 0);                                                             \
        rl_u128 o;                                                                                           \
        memcpy(&o, lr, 16);                                                                                  \
        return o;                                                                                            \
    }

typedef uint32_t rl_vu32x4 __attribute__((vector_size(16)));
typedef uint64_t rl_vu64x2 __attribute__((vector_size(16)));

#if RL_FP_HOST_INSN
#define RL_VFP_HOST2_(insn, r, x, y) RL_VFP_HOST(insn, r, x, y)
#else
#define RL_VFP_HOST2_(insn, r, x, y) ((void)(x), (void)(y), (r) = (x))
#endif

/** @brief FADD .4S of a 128-bit register, inline fast path. */
RL_VFP_BINOP(rl_vfadd32x4, rl_fadd32, float, rl_vf32x4, rl_vu32x4, uint32_t, 4, x + y, 0, RL_FZ_ADD, "fadd %0.4s, %1.4s, %2.4s")
/** @brief FSUB .4S, inline fast path. */
RL_VFP_BINOP(rl_vfsub32x4, rl_fsub32, float, rl_vf32x4, rl_vu32x4, uint32_t, 4, x - y, 0, RL_FZ_ADD, "fsub %0.4s, %1.4s, %2.4s")
/** @brief FMUL .4S, inline fast path. */
RL_VFP_BINOP(rl_vfmul32x4, rl_fmul32, float, rl_vf32x4, rl_vu32x4, uint32_t, 4, x * y, 1, RL_FZ_MUL, "fmul %0.4s, %1.4s, %2.4s")
RL_VFP_BINOP(rl_vfdiv32x4, rl_fdiv32, float, rl_vf32x4, rl_vu32x4, uint32_t, 4, x / y, 1, RL_FZ_DIV, "fdiv %0.4s, %1.4s, %2.4s")
/** @brief FADD .2D, inline fast path. */
RL_VFP_BINOP(rl_vfadd64x2, rl_fadd64, double, rl_vf64x2, rl_vu64x2, uint64_t, 2, x + y, 0, RL_FZ_ADD, "fadd %0.2d, %1.2d, %2.2d")
/** @brief FSUB .2D, inline fast path. */
RL_VFP_BINOP(rl_vfsub64x2, rl_fsub64, double, rl_vf64x2, rl_vu64x2, uint64_t, 2, x - y, 0, RL_FZ_ADD, "fsub %0.2d, %1.2d, %2.2d")
/** @brief FMUL .2D, inline fast path. */
RL_VFP_BINOP(rl_vfmul64x2, rl_fmul64, double, rl_vf64x2, rl_vu64x2, uint64_t, 2, x * y, 1, RL_FZ_MUL, "fmul %0.2d, %1.2d, %2.2d")

#undef RL_VFP_BINOP
#undef RL_VFP_PRE_
#undef RL_VFP_POST_
#undef RL_VFP_ANY_

/** @brief FADDP .4S: add adjacent pairs of a, then b, with the even lane first for NaN propagation. */
RL_FP_INLINE rl_u128 rl_vfaddp32x4(rl_u128 a, rl_u128 b, uint32_t fpcr)
{
    rl_vu32x4 x, y;
    memcpy(&x, &a, 16);
    memcpy(&y, &b, 16);
    rl_vu32x4 even = __builtin_shufflevector(x, y, 0, 2, 4, 6);
    rl_vu32x4 odd = __builtin_shufflevector(x, y, 1, 3, 5, 7);
    memcpy(&a, &even, 16);
    memcpy(&b, &odd, 16);
    return rl_vfadd32x4(a, b, fpcr);
}

/** @brief FADDP .2S: add the low pair from each register; zero the upper half. */
RL_FP_INLINE rl_u128 rl_vfaddp32x2(rl_u128 a, rl_u128 b, uint32_t fpcr)
{
    return rl_vfaddp32x4((uint64_t)a | (b << 64), 0, fpcr);
}

/** @brief FADDP .2D: the low lane of each operand plus its high lane. */
RL_FP_INLINE rl_u128 rl_vfaddp64x2(rl_u128 a, rl_u128 b, uint32_t fpcr)
{
    rl_vu64x2 x, y;
    memcpy(&x, &a, 16);
    memcpy(&y, &b, 16);
    rl_vu64x2 even = __builtin_shufflevector(x, y, 0, 2);
    rl_vu64x2 odd = __builtin_shufflevector(x, y, 1, 3);
    memcpy(&a, &even, 16);
    memcpy(&b, &odd, 16);
    return rl_vfadd64x2(a, b, fpcr);
}

/**
 * @brief FMADD/FMLA single, scalar or one lane, inline fast path: addend +
 * a * b with one rounding. The result can round up to the smallest normal,
 * so in flag-producing programs it takes the tininess fix-up of FMUL. On an
 * x86-64 host with FMA3 (rl_fp_host_fma) it is one fused instruction: without
 * flags for FPCR zero, and under FZ where MXCSR holds the guest's flush mode
 * (RL_FP_MXCSR): DAZ and FTZ flush operands and results as FZ does, except a
 * tiny result the host rounds up to the smallest normal (exact path). In
 * flag-producing programs for FPCR zero, and under FZ for operands that pass
 * rl_fz_pre_fma; a host without FMA3 takes the exact path there.
 */
RL_FP_INLINE uint32_t rl_fmuladd32(uint32_t addend, uint32_t a, uint32_t b, uint32_t fpcr, uint32_t *fpsr)
{
#if RL_FP_HOST_INSN
    if (RL_LIKELY(fpsr == 0)) {
        float hz, hx, hy, hr;
        uint32_t hu;
        memcpy(&hz, &addend, 4);
        memcpy(&hx, &a, 4);
        memcpy(&hy, &b, 4);
        __asm__ volatile("fmadd %s0, %s1, %s2, %s3" : "=w"(hr) : "w"(hx), "w"(hy), "w"(hz));
        memcpy(&hu, &hr, 4);
        return hu;
    }
#endif
    if (!RL_FP_FZ_CHECK && !rl_fp_fastz(fpcr, fpsr))
        return rl_fp32_muladd(addend, a, b, fpcr, fpsr);
#if RL_FP_FZ_HOST
    if (RL_LIKELY(rl_fp_host_fma) && (RL_FP_MXCSR || !(fpcr & RL_FPCR_FZ))) {
        float z, x, y;
        uint32_t u;
        memcpy(&z, &addend, 4);
        memcpy(&x, &a, 4);
        memcpy(&y, &b, 4);
        RL_FP_MXCSR_CHECK(fpcr & RL_FPCR_FZ);
        RL_FP_MXCSR_TIE(x);
        RL_FP_MXCSR_TIE(y);
        RL_FP_MXCSR_TIE(z);
        __asm__("vfmadd231ss %2, %1, %0" : "+x"(z) : "x"(x), "x"(y));
        RL_FP_MXCSR_TIE(z);
        memcpy(&u, &z, 4);
        if (RL_UNLIKELY((u & 0x7FFFFFFFu) > 0x7F800000u) ||
            ((fpcr & RL_FPCR_FZ) && RL_UNLIKELY((u & 0x7FFFFFFFu) == 0x00800000u)))
            u = fpcr == 0 && fpsr == 0 ? rl_fp32_muladd_cold(addend, a, b) : rl_fp32_muladd(addend, a, b, fpcr, fpsr);
        RL_FP_OPAQUE(u);
        return u;
    }
    if (fpcr & RL_FPCR_FZ) {
        RL_FP_MXCSR_CHECK(1);
        return rl_fp32_muladd_fz(addend, a, b);
    }
#elif RL_FP_FZ_CHECK
    if (RL_LIKELY(rl_fp_fastz(fpcr, fpsr) && rl_fp_host_fma &&
                  !((fpcr & RL_FPCR_FZ) && rl_fz_pre_fma(32, addend, a, b)))) {
        float z, x, y;
        uint32_t u;
        memcpy(&z, &addend, 4);
        memcpy(&x, &a, 4);
        memcpy(&y, &b, 4);
        RL_FP_MXCSR_CHECK(fpcr & RL_FPCR_FZ);
        __asm__ volatile("vfmadd231ss %2, %1, %0" : "+x"(z) : "x"(x), "x"(y));
        memcpy(&u, &z, 4);
        if (RL_LIKELY(!RL_FP_NEEDS_SLOW_(uint32_t, u, z, 1))) {
            RL_FP_OPAQUE(u);
            return u;
        }
    }
    return fpsr ? rl_fp32_muladd(addend, a, b, fpcr, fpsr) : rl_fp32_muladd_cold_fpcr(addend, a, b, fpcr);
#endif
    float z, x, y, r;
    uint32_t u;
    memcpy(&z, &addend, 4);
    memcpy(&x, &a, 4);
    memcpy(&y, &b, 4);
    r = __builtin_fmaf(x, y, z);
    memcpy(&u, &r, 4);
    if (RL_FP_NEEDS_SLOW_(uint32_t, u, r, 1))
        u = fpcr == 0 && fpsr == 0 ? rl_fp32_muladd_cold(addend, a, b) : rl_fp32_muladd(addend, a, b, fpcr, fpsr);
    RL_FP_OPAQUE(u);
    return u;
}

/** @brief FMADD/FMLA double, scalar or one lane, inline fast path, as rl_fmuladd32. */
RL_FP_INLINE uint64_t rl_fmuladd64(uint64_t addend, uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr)
{
#if RL_FP_HOST_INSN
    if (RL_LIKELY(fpsr == 0)) {
        double hz, hx, hy, hr;
        uint64_t hu;
        memcpy(&hz, &addend, 8);
        memcpy(&hx, &a, 8);
        memcpy(&hy, &b, 8);
        __asm__ volatile("fmadd %d0, %d1, %d2, %d3" : "=w"(hr) : "w"(hx), "w"(hy), "w"(hz));
        memcpy(&hu, &hr, 8);
        return hu;
    }
#endif
    if (!RL_FP_FZ_CHECK && !rl_fp_fastz(fpcr, fpsr))
        return rl_fp64_muladd(addend, a, b, fpcr, fpsr);
#if RL_FP_FZ_HOST
    if (RL_LIKELY(rl_fp_host_fma) && (RL_FP_MXCSR || !(fpcr & RL_FPCR_FZ))) {
        double z, x, y;
        uint64_t u;
        memcpy(&z, &addend, 8);
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        RL_FP_MXCSR_CHECK(fpcr & RL_FPCR_FZ);
        RL_FP_MXCSR_TIE(x);
        RL_FP_MXCSR_TIE(y);
        RL_FP_MXCSR_TIE(z);
        __asm__("vfmadd231sd %2, %1, %0" : "+x"(z) : "x"(x), "x"(y));
        RL_FP_MXCSR_TIE(z);
        memcpy(&u, &z, 8);
        if (RL_UNLIKELY((u & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull) ||
            ((fpcr & RL_FPCR_FZ) && RL_UNLIKELY((u & 0x7FFFFFFFFFFFFFFFull) == 0x0010000000000000ull)))
            u = fpcr == 0 && fpsr == 0 ? rl_fp64_muladd_cold(addend, a, b) : rl_fp64_muladd(addend, a, b, fpcr, fpsr);
        RL_FP_OPAQUE(u);
        return u;
    }
    if (fpcr & RL_FPCR_FZ) {
        RL_FP_MXCSR_CHECK(1);
        return rl_fp64_muladd_fz(addend, a, b);
    }
#elif RL_FP_FZ_CHECK
    if (RL_LIKELY(rl_fp_fastz(fpcr, fpsr) && rl_fp_host_fma &&
                  !((fpcr & RL_FPCR_FZ) && rl_fz_pre_fma(64, addend, a, b)))) {
        double z, x, y;
        uint64_t u;
        memcpy(&z, &addend, 8);
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        RL_FP_MXCSR_CHECK(fpcr & RL_FPCR_FZ);
        __asm__ volatile("vfmadd231sd %2, %1, %0" : "+x"(z) : "x"(x), "x"(y));
        memcpy(&u, &z, 8);
        if (RL_LIKELY(!RL_FP_NEEDS_SLOW_(uint64_t, u, z, 1))) {
            RL_FP_OPAQUE(u);
            return u;
        }
    }
    return fpsr ? rl_fp64_muladd(addend, a, b, fpcr, fpsr) : rl_fp64_muladd_cold_fpcr(addend, a, b, fpcr);
#endif
    double z, x, y, r;
    uint64_t u;
    memcpy(&z, &addend, 8);
    memcpy(&x, &a, 8);
    memcpy(&y, &b, 8);
    r = __builtin_fma(x, y, z);
    memcpy(&u, &r, 8);
    if (RL_FP_NEEDS_SLOW_(uint64_t, u, r, 1))
        u = fpcr == 0 && fpsr == 0 ? rl_fp64_muladd_cold(addend, a, b) : rl_fp64_muladd(addend, a, b, fpcr, fpsr);
    RL_FP_OPAQUE(u);
    return u;
}

RL_FP_INLINE rl_u128 rl_vfmuladd32x4(rl_u128 addend, rl_u128 a, rl_u128 b, uint32_t fpcr)
{
    rl_u128 out;
#if RL_FP_HOST_INSN
    rl_vf32x4 x, y, z;
    memcpy(&x, &a, 16);
    memcpy(&y, &b, 16);
    memcpy(&z, &addend, 16);
    __asm__ volatile("fmla %0.4s, %1.4s, %2.4s" : "+w"(z) : "w"(x), "w"(y));
    memcpy(&out, &z, 16);
    (void)fpcr;
    return out;
#else
    uint32_t la[4], lb[4], lc[4], lr[4];
    memcpy(la, &a, 16);
    memcpy(lb, &b, 16);
    memcpy(lc, &addend, 16);
#if defined(__x86_64__) && !RL_FP_MXCSR
    if (RL_LIKELY(rl_fp_host_fma && rl_fp_fastz(fpcr, 0))) {
        int packed = 1;
        for (unsigned i = 0; i < 4; i++) {
            if ((la[i] & 0x7fffffff) >= 0x7f800000 || (lb[i] & 0x7fffffff) >= 0x7f800000 ||
                (lc[i] & 0x7fffffff) >= 0x7f800000 ||
                ((fpcr & RL_FPCR_FZ) && rl_fz_pre_fma(32, lc[i], la[i], lb[i]))) {
                packed = 0;
                break;
            }
        }
        if (RL_LIKELY(packed)) {
            rl_vf32x4 x, y, z;
            memcpy(&x, &a, 16);
            memcpy(&y, &b, 16);
            memcpy(&z, &addend, 16);
            __asm__ volatile("vfmadd231ps %2, %1, %0" : "+x"(z) : "x"(x), "x"(y));
            memcpy(lr, &z, 16);
#if defined(RL_FP_FLAGS)
            for (unsigned i = 0; i < 4; i++)
                packed &= (lr[i] & 0x7fffffff) != 0x00800000;
#endif
            if (RL_LIKELY(packed)) {
                memcpy(&out, lr, 16);
                RL_FP_OPAQUE(out);
                return out;
            }
        }
    }
#endif
    for (unsigned i = 0; i < 4; i++)
        lr[i] = rl_fmuladd32(lc[i], la[i], lb[i], fpcr, 0);
    memcpy(&out, lr, 16);
    return out;
#endif
}

/**
 * @brief FSQRT single, scalar or one lane, inline fast path. A square root
 * is never below the smallest normal, so it needs no tininess fix-up.
 */
RL_FP_INLINE uint32_t rl_fsqrt32(uint32_t a, uint32_t fpcr, uint32_t *fpsr)
{
#if RL_FP_HOST_INSN
    if (RL_LIKELY(fpsr == 0)) {
        float hx, hr;
        uint32_t hu;
        memcpy(&hx, &a, 4);
        __asm__ volatile("fsqrt %s0, %s1" : "=w"(hr) : "w"(hx));
        memcpy(&hu, &hr, 4);
        return hu;
    }
#endif
    if (RL_LIKELY(rl_fp_fastz(fpcr, fpsr) && !(RL_FP_FZ_CHECK && (fpcr & RL_FPCR_FZ) && rl_fz_denorm(32, a)))) {
        float x, r;
        uint32_t u;
        memcpy(&x, &a, 4);
        RL_FZ_BEGIN(fpcr, x, x);
        r = __builtin_sqrtf(x);
        RL_FZ_END(r);
        memcpy(&u, &r, 4);
        if (RL_LIKELY(!RL_FP_NEEDS_SLOW_(uint32_t, u, r, 0))) {
            RL_FP_OPAQUE(u);
            return u;
        }
    }
    return fpcr == 0 && fpsr == 0 ? rl_fp32_sqrt_cold(a) : rl_fp32_sqrt(a, fpcr, fpsr);
}

/** @brief FSQRT double, scalar or one lane, inline fast path, as rl_fsqrt32. */
RL_FP_INLINE uint64_t rl_fsqrt64(uint64_t a, uint32_t fpcr, uint32_t *fpsr)
{
#if RL_FP_HOST_INSN
    if (RL_LIKELY(fpsr == 0)) {
        double hx, hr;
        uint64_t hu;
        memcpy(&hx, &a, 8);
        __asm__ volatile("fsqrt %d0, %d1" : "=w"(hr) : "w"(hx));
        memcpy(&hu, &hr, 8);
        return hu;
    }
#endif
    if (RL_LIKELY(rl_fp_fastz(fpcr, fpsr) && !(RL_FP_FZ_CHECK && (fpcr & RL_FPCR_FZ) && rl_fz_denorm(64, a)))) {
        double x, r;
        uint64_t u;
        memcpy(&x, &a, 8);
        RL_FZ_BEGIN(fpcr, x, x);
        r = __builtin_sqrt(x);
        RL_FZ_END(r);
        memcpy(&u, &r, 8);
        if (RL_LIKELY(!RL_FP_NEEDS_SLOW_(uint64_t, u, r, 0))) {
            RL_FP_OPAQUE(u);
            return u;
        }
    }
    return fpcr == 0 && fpsr == 0 ? rl_fp64_sqrt_cold(a) : rl_fp64_sqrt(a, fpcr, fpsr);
}

/**
 * @brief FCVTZS/FCVTZU of 32 or 64 bits to a 32- or 64-bit integer, scalar
 * or one lane, inline fast path for the round-toward-zero mode (the others
 * and a NaN or out-of-range operand take rl_fp_to_fixed). The host's
 * truncating conversion of an in-range value is the Arm result and raises
 * IXC exactly when Arm does; the compare that rejects a NaN raises the IOC
 * the Arm conversion raises too.
 */
RL_FP_INLINE uint64_t rl_ftoint(uint64_t a, unsigned from_bits, unsigned to_bits, int is_unsigned, uint32_t rmode,
                                 uint32_t fpcr, uint32_t *fpsr)
{
    double x;
    if (rmode != RL_RM_ZERO || !rl_fp_fastz(fpcr, fpsr) || (from_bits != 32 && from_bits != 64) ||
        (to_bits != 32 && to_bits != 64) ||
        (RL_FP_FZ_X86 && (fpcr & RL_FPCR_FZ) && rl_fz_denorm(from_bits, a)))
        return rl_fp_to_fixed(a, from_bits, to_bits, 0, is_unsigned, rmode, fpcr, fpsr);
    if (from_bits == 32) {
        uint32_t b = (uint32_t)a;
        float f;
        memcpy(&f, &b, 4);
        x = (double)f;
    } else {
        memcpy(&x, &a, 8);
    }
    if (is_unsigned) {
        if (to_bits == 32 && x > -1.0 && x < 4294967296.0)
            return (uint32_t)x;
        if (to_bits == 64 && x > -1.0 && x < 18446744073709551616.0)
            return (uint64_t)x;
    } else {
        if (to_bits == 32 && x > -2147483649.0 && x < 2147483648.0)
            return (uint32_t)(int32_t)x;
        if (to_bits == 64 && x >= -9223372036854775808.0 && x < 9223372036854775808.0)
            return (uint64_t)(int64_t)x;
    }
    return rl_fp_to_fixed(a, from_bits, to_bits, 0, is_unsigned, rmode, fpcr, fpsr);
}

/**
 * @brief SCVTF/UCVTF of a 32- or 64-bit integer to 32 or 64 bits, scalar or
 * one lane, inline fast path for the FPCR rounding mode: the host's
 * conversion rounds to nearest even as FPCR zero does, never gives a NaN or
 * a tiny result, and raises IXC exactly when Arm does.
 */
RL_FP_INLINE uint64_t rl_inttof(uint64_t a, unsigned from_bits, unsigned to_bits, int is_unsigned, uint32_t rmode,
                                 uint32_t fpcr, uint32_t *fpsr)
{
    if (rmode != RL_RM_FPCR || !rl_fp_fastz(fpcr, fpsr) || (from_bits != 32 && from_bits != 64) ||
        (to_bits != 32 && to_bits != 64))
        return rl_fixed_to_fp(a, from_bits, to_bits, 0, is_unsigned, rmode, fpcr, fpsr);
    if (to_bits == 32) {
        float f;
        uint32_t u;
        if (from_bits == 32)
            f = is_unsigned ? (float)(uint32_t)a : (float)(int32_t)(uint32_t)a;
        else
            f = is_unsigned ? (float)a : (float)(int64_t)a;
        memcpy(&u, &f, 4);
        return u;
    }
    double d;
    uint64_t u;
    if (from_bits == 32)
        d = is_unsigned ? (double)(uint32_t)a : (double)(int32_t)(uint32_t)a;
    else
        d = is_unsigned ? (double)a : (double)(int64_t)a;
    memcpy(&u, &d, 8);
    return u;
}

/**
 * @brief FCVT between single and double, scalar or one lane, inline fast
 * path for the FPCR rounding mode. A NaN takes rl_fp_convert for Arm's NaN;
 * in flag-producing programs a narrowed result of the smallest normal
 * magnitude does too, for the tininess Arm detects before rounding, and under
 * FZ a nonzero operand below 2^-126 goes there before the host converts it
 * (its result is tiny), so the host's flags are A64's in either MXCSR mode.
 */
RL_FP_INLINE uint64_t rl_fcvt(uint64_t a, unsigned from_bits, unsigned to_bits, uint32_t rmode, uint32_t fpcr,
                               uint32_t *fpsr)
{
    if (rmode != RL_RM_FPCR || !rl_fp_fastz(fpcr, fpsr))
        return rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
#if RL_FP_HOST_INSN
    if (from_bits == 32 && to_bits == 64) {
        uint32_t b = (uint32_t)a;
        float f;
        double r;
        uint64_t u;
        memcpy(&f, &b, 4);
        __asm__ volatile("fcvt %d0, %s1" : "=w"(r) : "w"(f));
        memcpy(&u, &r, 8);
        return u;
    }
    if (from_bits == 64 && to_bits == 32) {
        double d;
        float r;
        uint32_t u;
        memcpy(&d, &a, 8);
        __asm__ volatile("fcvt %s0, %d1" : "=w"(r) : "w"(d));
        memcpy(&u, &r, 4);
        return u;
    }
#endif
    const int fz_ = RL_FP_FZ_X86 && (fpcr & RL_FPCR_FZ) != 0;
    if (fz_ && rl_fz_denorm(from_bits, a))
        return rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
    if (from_bits == 32 && to_bits == 64) {
        uint32_t b = (uint32_t)a;
        float f;
        double r;
        uint64_t u;
        memcpy(&f, &b, 4);
        RL_FP_MXCSR_TIE(f);
        r = (double)f;
        RL_FP_MXCSR_TIE(r);
        memcpy(&u, &r, 8);
        if (RL_FP_NEEDS_SLOW_(uint64_t, u, r, 0))
            u = rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
        RL_FP_OPAQUE(u);
        return u;
    }
    if (from_bits == 64 && to_bits == 32) {
        double d;
        float r;
        uint32_t u;
        memcpy(&d, &a, 8);
        if (RL_FP_FZ_CHECK && fz_ && (a & 0x7FFFFFFFFFFFFFFFull) != 0 &&
            (a & 0x7FFFFFFFFFFFFFFFull) < 0x3810000000000000ull)
            return rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
        RL_FP_MXCSR_CHECK(fz_);
        RL_FP_MXCSR_TIE(d);
        r = (float)d;
        RL_FP_MXCSR_TIE(r);
        memcpy(&u, &r, 4);
        if ((!RL_FP_FZ_CHECK && fz_ && rl_fz_slow(32, 1, (a & 0x7FFFFFFFFFFFFFFFull) ? 0x3F800000u : 0, 0x3F800000u, u)) ||
            RL_FP_NEEDS_SLOW_(uint32_t, u, r, 1))
            u = (uint32_t)rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
        RL_FP_OPAQUE(u);
        return u;
    }
    return rl_fp_convert(a, from_bits, to_bits, rmode, fpcr, fpsr);
}

#undef RL_FP_NEEDS_SLOW_

#endif
