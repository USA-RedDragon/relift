/**
 * @file relift/x64/abi.h
 * @brief Runtime ABI contract between relift-emitted C for x86-64 guest code
 * (64-bit mode user code) and the relift C runtime: the register context,
 * dispatch with the return check, and the entries lifted code calls.
 *
 * Every lifted translation unit for an x86-64 guest includes this header.
 * The register slots follow relift-cpu-x86's 64-bit register file
 * (cpus/x86/src/regs64.rs): the sixteen general-purpose registers, the
 * status flags one byte each, the segment selectors with the FS and GS
 * bases, XMM0 to XMM15 (with the upper halves of YMM0 to YMM15 beside them)
 * and MXCSR, and the x87 state as for IA-32 (relift/x86/abi.h) with 64-bit
 * instruction and data pointers. Any change to a type, layout, signature or
 * constant here bumps RL_ABI_VERSION.
 *
 * Calls and returns (docs/abi.md section 5.4): x86-64 keeps return addresses
 * on the guest stack. A lifted function returns the guest address its RET
 * goes to; a call site goes on only when that is the call's return address
 * and otherwise continues through rl_x64_ret_elsewhere. rl_call_guest runs
 * the guest from an entry until it returns to the address on top of the
 * stack when it was called.
 *
 * Guest addresses are host offsets into the guest window (mem + address),
 * as for AArch64: the guest layer reserves the window for the address bits
 * it gives rl_x64_set_address_bits.
 */
#ifndef RELIFT_X64_ABI_H
#define RELIFT_X64_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_x64_dispatch_miss
#define rl_dispatch_jump_miss rl_x64_dispatch_jump_miss
#define rl_undefined rl_x64_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Trap code added to an exception vector (relift-cpu-x86 FAULT_BASE): RIP is at the instruction. */
#define RL_X64_FAULT_BASE 0x100u
/** @brief Trap code added to the vector of `INT n` (relift-cpu-x86 INT_BASE): RIP is after the instruction. */
#define RL_X64_INT_BASE 0x200u
/** @brief The trap code of `syscall` (relift-cpu-x86 TRAP_SYSCALL): RIP is after the instruction. */
#define RL_X64_TRAP_SYSCALL 0x301u
/** @brief The guard code of a floating-point instruction run with an exception unmasked (relift-cpu-x86 TRAP_FP_UNMASKED), which relift does not lift yet. */
#define RL_X64_TRAP_FP_UNMASKED 0x302u

/** @brief MXCSR after reset and as Linux starts a process: all exceptions masked, round to nearest. */
#define RL_X64_MXCSR_DEFAULT 0x1F80u
/** @brief The x87 control word after FNINIT. */
#define RL_X64_FCW_DEFAULT 0x037Fu

/**
 * @brief Guest thread context.
 *
 * r is RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8 to R15. The flags are one
 * byte each, 0 or 1 (iopl 0 to 3), in the order of relift-cpu-x86's flag
 * slots. seg is ES, CS, SS, DS, FS, GS.
 */
struct rl_ctx {
    /** @brief The general-purpose registers in encoding order. */
    uint64_t r[16];
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. Also RIP at a trap. */
    uint64_t pc;
    /** @brief Carry flag. */
    uint8_t cf;
    /** @brief Parity flag. */
    uint8_t pf;
    /** @brief Auxiliary carry flag. */
    uint8_t af;
    /** @brief Zero flag. */
    uint8_t zf;
    /** @brief Sign flag. */
    uint8_t sf;
    /** @brief Overflow flag. */
    uint8_t of;
    /** @brief Direction flag. */
    uint8_t df;
    /** @brief Alignment-check flag. */
    uint8_t ac;
    /** @brief ID flag. */
    uint8_t id;
    /** @brief Trap flag. */
    uint8_t tf;
    /** @brief Resume flag. */
    uint8_t rf;
    /** @brief Nested-task flag. */
    uint8_t nt;
    /** @brief I/O privilege level. */
    uint8_t iopl;
    /** @brief Interrupt-enable flag (1 in user code). */
    uint8_t if_;
    /** @brief MMX instructions ran since the last x87 one. */
    uint8_t mmx_last;
    /** @brief Reserved, zero. */
    uint8_t reserved0;
    /** @brief The segment selectors. */
    uint16_t seg[6];
    /** @brief Reserved, zero. */
    uint32_t reserved1;
    /** @brief The base of FS. */
    uint64_t fs_base;
    /** @brief The base of GS. */
    uint64_t gs_base;
    /** @brief MXCSR. */
    uint32_t mxcsr;
    /** @brief The x87 control word. */
    uint16_t fcw;
    /** @brief The x87 status word. */
    uint16_t fsw;
    /** @brief The x87 tag word, two bits per physical register (11 empty). */
    uint16_t ftw;
    /** @brief The last x87 instruction's code segment. */
    uint16_t fcs;
    /** @brief Its data segment. */
    uint16_t fds;
    /** @brief Its opcode (11 bits). */
    uint16_t fop;
    /** @brief Its address. */
    uint64_t fip;
    /** @brief Its memory operand's offset. */
    uint64_t fdp;
    /** @brief Nonzero while a host entry (rl_call_guest) runs on this context; entry_ra is then its return address. */
    uint64_t entry_set;
    /** @brief The return address the innermost host entry (rl_call_guest) was given. */
    uint64_t entry_ra;
    /** @brief Scratch of the Windows layer's reverse stub (rl_win_rev in thunk_x64.S): the guest function it enters. */
    uint64_t rev_target;
    /** @brief XMM0 to XMM15. */
    rl_u128 xmm[16];
    /** @brief The upper halves of YMM0 to YMM15 (bits 255 to 128). */
    rl_u128 ymmh[16];
    /** @brief The physical x87 registers, each an 80-bit value in the low bits. */
    rl_u128 st[8];
    /** @brief Pending record, valid while lifted frames return RL_PENDING. First field of the core's block (rl_ctx_common). */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per byte from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
    /** @brief Preemption clock: its budget stays positive while the thread may run on. */
    rl_time time;
    /** @brief The host stack address below which a lifted function that makes host calls starts again from the host entry (rl_host_floor). */
    uint64_t host_floor;
} __attribute__((aligned(16)));

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, pc) == 128, "pc");
_Static_assert(offsetof(rl_ctx, cf) == 136, "cf");
_Static_assert(offsetof(rl_ctx, seg) == 152, "seg");
_Static_assert(offsetof(rl_ctx, fs_base) == 168, "fs_base");
_Static_assert(offsetof(rl_ctx, gs_base) == 176, "gs_base");
_Static_assert(offsetof(rl_ctx, mxcsr) == 184, "mxcsr");
_Static_assert(offsetof(rl_ctx, fcw) == 188, "fcw");
_Static_assert(offsetof(rl_ctx, fip) == 200, "fip");
_Static_assert(offsetof(rl_ctx, entry_set) == 216, "entry_set");
_Static_assert(offsetof(rl_ctx, rev_target) == 232, "rev_target");
_Static_assert(offsetof(rl_ctx, xmm) == 240, "xmm");
_Static_assert(offsetof(rl_ctx, ymmh) == 496, "ymmh");
_Static_assert(offsetof(rl_ctx, st) == 752, "st");
_Static_assert(offsetof(rl_ctx, pend) == 880, "pend");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_X64_COMMON_OFFSET 880u
/** @brief log2 of the dispatch granule: x86-64 instructions start at any byte. */
#define RL_X64_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_X64_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_X64_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_X64_COMMON_OFFSET, "common block size");

/**
 * @brief The host address of guest address a. Flat (mem + a) for every x86-64 guest by default; with RL_ADDR_TABLE
 * (a guest whose space no host reserves whole: the x86_64 Mac guest, whose shared cache and commpage sit near 2^47)
 * through the address table, rl_addr_tbl's bias of a's 64 GiB slot (relift/abi_core.h). A non-canonical address never
 * gets here: the templates fault with #GP first (canonical_guard).
 */
#if defined(RL_ADDR_TABLE)
#define RL_X64_HOST(mem, a) ((void)(mem), RL_TBL_HOST(a))
#else
#define RL_X64_HOST(mem, a) ((mem) + (a))
#endif

/** @brief Guest memory accessors over the host window: little-endian, any alignment. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return *RL_X64_HOST(mem, a); }
/** @brief A 16-bit load. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, RL_X64_HOST(mem, a), 2); return v; }
/** @brief A 32-bit load. */
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, RL_X64_HOST(mem, a), 4); return v; }
/** @brief A 64-bit load. */
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, RL_X64_HOST(mem, a), 8); return v; }
/** @brief A 128-bit load. */
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, RL_X64_HOST(mem, a), 16); return v; }
/** @brief An 8-bit store. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { *RL_X64_HOST(mem, a) = v; }
/** @brief A 16-bit store. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(RL_X64_HOST(mem, a), &v, 2); }
/** @brief A 32-bit store. */
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(RL_X64_HOST(mem, a), &v, 4); }
/** @brief A 64-bit store. */
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(RL_X64_HOST(mem, a), &v, 8); }
/** @brief A 128-bit store. */
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(RL_X64_HOST(mem, a), &v, 16); }

/** @brief True when the host pointer p is naturally aligned for size bytes (1, 2, 4 or 8). */
static inline int rl_ord_aligned(const void *p, unsigned size) { return ((uintptr_t)p & (size - 1u)) == 0; }

/**
 * @brief An ordered (acquire) guest load of size 1, 2, 4 or 8 bytes. x86 is TSO, so every guest load is acquire: C11
 * has no RCpc distinction, so this lowers to LDAPR on arm64 hosts with +rcpc and to LDAR otherwise, and to a plain mov
 * on x86 hosts. An unaligned address (x86 allows it, a host atomic does not) falls back to a plain access plus an
 * acquire fence.
 */
static inline uint64_t rl_ldar(const uint8_t *mem, uint64_t a, unsigned size)
{
    const void *p = RL_X64_HOST(mem, a);
    if (rl_ord_aligned(p, size)) {
        switch (size) {
        case 1: return __atomic_load_n((const uint8_t *)p, __ATOMIC_ACQUIRE);
        case 2: return __atomic_load_n((const uint16_t *)p, __ATOMIC_ACQUIRE);
        case 4: return __atomic_load_n((const uint32_t *)p, __ATOMIC_ACQUIRE);
        default: return __atomic_load_n((const uint64_t *)p, __ATOMIC_ACQUIRE);
        }
    }
    uint64_t v = 0;
    memcpy(&v, p, size);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

/** @brief The RCpc acquire load: the same code as rl_ldar (see there). */
static inline uint64_t rl_ldapr(const uint8_t *mem, uint64_t a, unsigned size) { return rl_ldar(mem, a, size); }

/**
 * @brief An ordered (release) guest store of size 1, 2, 4 or 8 bytes: STLR on arm64 hosts, a plain mov on x86 hosts.
 * An unaligned address falls back to a release fence plus a plain access.
 */
static inline void rl_stlr(uint8_t *mem, uint64_t a, unsigned size, uint64_t v)
{
    void *p = RL_X64_HOST(mem, a);
    if (rl_ord_aligned(p, size)) {
        switch (size) {
        case 1: __atomic_store_n((uint8_t *)p, (uint8_t)v, __ATOMIC_RELEASE); return;
        case 2: __atomic_store_n((uint16_t *)p, (uint16_t)v, __ATOMIC_RELEASE); return;
        case 4: __atomic_store_n((uint32_t *)p, (uint32_t)v, __ATOMIC_RELEASE); return;
        default: __atomic_store_n((uint64_t *)p, v, __ATOMIC_RELEASE); return;
        }
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(p, &v, size);
}

/** @brief MFENCE: a sequentially consistent fence. */
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
/** @brief LFENCE: an acquire fence. */
static inline void rl_dmb_ld(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
/** @brief SFENCE: a release fence (the order it adds to the weakly ordered non-temporal stores). */
static inline void rl_dmb_st(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }

/**
 * @brief A load under a run-time condition, the intrinsic x86.load_if (an
 * element of VMASKMOV or VPMASKMOV): the bytes bytes at a, little-endian,
 * when cond is set, else 0 without touching guest memory.
 */
static inline rl_u128 rl_x64_load_if(const uint8_t *mem, unsigned cond, uint64_t a, unsigned bytes)
{
    rl_u128 v = 0;
    if (!cond)
        return 0;
    for (unsigned i = 0; i < bytes; i++)
        v |= (rl_u128)*RL_X64_HOST(mem, a + i) << (8 * i);
    return v;
}

/**
 * @brief A store under a run-time condition, the intrinsic x86.store_if: the
 * low bytes bytes of v at a when cond is set; guest memory is not touched
 * otherwise, so a masked-off element never faults.
 */
static inline void rl_x64_store_if(uint8_t *mem, unsigned cond, uint64_t a, rl_u128 v, unsigned bytes)
{
    if (!cond)
        return;
    for (unsigned i = 0; i < bytes; i++)
        *RL_X64_HOST(mem, a + i) = (uint8_t)(v >> (8 * i));
}

/** @brief Order selector of rl_cas: relaxed. */
#define RL_ORD_PLAIN 0
/** @brief Order selector of rl_cas: sequentially consistent. */
#define RL_ORD_SC 1

/** @brief The compare-and-swap of a locked read-modify-write (LOCK prefix, XCHG with memory; size 1, 2, 4, 8): stores v if memory holds expected and gives the old value, zero-extended. A word that is not naturally aligned is atomic only where the host makes it so (an x86-64 host's split lock, an arm64 host with FEAT_LSE2 within 16 bytes). */
static inline uint64_t rl_cas(uint8_t *mem, uint64_t a, unsigned size, uint64_t expected, uint64_t v, int ord)
{
    void *p = RL_X64_HOST(mem, a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    switch (size) {
    case 1: { uint8_t x = (uint8_t)expected; __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, o, o); return x; }
    case 2: { uint16_t x = (uint16_t)expected; __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, o, o); return x; }
    case 4: { uint32_t x = (uint32_t)expected; __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, o); return x; }
    default: __atomic_compare_exchange_n((uint64_t *)p, &expected, v, 0, o, o); return expected;
    }
}

/** @brief CMPXCHG16B: 16-byte compare-and-swap (the RDX:RAX pair in bits 127:0, RAX low). Stores v if memory holds expected and gives the old value. Needs -mcx16 on an x86-64 host. */
static inline rl_u128 rl_cas128(uint8_t *mem, uint64_t a, rl_u128 expected, rl_u128 v, int ord)
{
    rl_u128 *p = (rl_u128 *)(void *)RL_X64_HOST(mem, a);
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    __atomic_compare_exchange_n(p, &expected, v, 0, o, o);
    return expected;
}

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
#if defined(RL_EMBED_CODE)
    uint64_t i = embed_code_index(target);
#elif defined(RL_CODE_WINDOWS)
    /* A guest with code windows (relift/abi_core.h) dispatches over the compact index; outside every window it misses. */
    uint64_t i = rl_code_index(target) - c->disp_lo;
#else
    uint64_t i = target - c->disp_lo;
#endif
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
    return RL_UNLIKELY(!f) ? rl_dispatch_miss : f;
}

/** @brief Indirect call: records the target for the miss handler and returns the function to call. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_lookup(c, target);
}

/**
 * @brief Whether the lifted function this is used in is past the host stack its host entry allows (c->host_floor):
 * in trampoline mode a function that makes host calls then starts again from the entry (docs/abi.md section 5.5).
 */
#define rl_x64_host_deep(c) (RL_HOST_SP() < (c)->host_floor)

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_find(c, target);
}

/**
 * @brief The preemption check of trampoline mode with resume (docs/abi.md
 * section 5.5): the registers are in the context and c->pc is the entry the
 * check was about to go to. Runs the safe point hook (a signal handler may
 * run and change where the guest goes), then dispatches there.
 */
RL_RUNTIME_API uint64_t rl_x64_preempt_resume(rl_ctx *c, uint8_t *mem);

/**
 * @brief The miss path of RL_JUMP: the target is in c->pc and the guest
 * address of the transferring instruction in c->pend.pc.
 */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);

/**
 * @brief The slow path of a call site whose callee did not return the call's
 * return address, with the context stored (docs/abi.md section 5.4): to is
 * what the callee returned and pc the guest address of the call. RL_PENDING
 * with a pending record passes up; anything else records {RL_PEND_REDIRECT,
 * pc = to} so every host frame returns and rl_call_guest continues at to.
 * Returns RL_PENDING.
 */
RL_RUNTIME_API __attribute__((cold)) uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);

/**
 * @brief The function a landing pad's table entry names: a computed jump to the pad (an unwinder's
 * install step) records {RL_PEND_UNWIND, pc, sp}, so every host frame returns until the one whose
 * stack pointer after its call equals sp reaches the pad. Returns RL_PENDING.
 */
RL_RUNTIME_API uint64_t rl_x64_pad_resume(rl_ctx *c, uint8_t *mem);

/**
 * @brief Runs the guest from entry until it returns to the address on top of
 * the guest stack when it was called (the caller pushed it): RL_OK, or
 * RL_PENDING with the pending record set.
 */
RL_RUNTIME_API int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);

/** @brief RFLAGS from the context's flag bytes (bit 1 always set). */
static inline uint64_t rl_x64_rflags(const rl_ctx *c)
{
    return (uint64_t)c->cf | 2u | (uint64_t)c->pf << 2 | (uint64_t)c->af << 4 | (uint64_t)c->zf << 6 |
           (uint64_t)c->sf << 7 | (uint64_t)c->tf << 8 | (uint64_t)c->if_ << 9 | (uint64_t)c->df << 10 |
           (uint64_t)c->of << 11 | (uint64_t)(c->iopl & 3u) << 12 | (uint64_t)c->nt << 14 | (uint64_t)c->rf << 16 |
           (uint64_t)c->ac << 18 | (uint64_t)c->id << 21;
}

/** @brief The trapping instruction's RIP (rl_x64_eip, the intrinsic before every trap): c->pc. */
static inline void rl_x64_eip(rl_ctx *c, uint64_t rip) { c->pc = rip; }

/**
 * @brief A trap of lifted code with the context stored and RIP in c->pc (at
 * the instruction for a fault, after it for INT n and SYSCALL): code is
 * RL_X64_FAULT_BASE plus the vector, RL_X64_INT_BASE plus n, or
 * RL_X64_TRAP_SYSCALL. For SYSCALL the CPU layer first gives RCX the
 * return address and R11 RFLAGS, as the instruction does. The guest layer
 * handles it through the hook it installs (rl_x64_set_trap_hook): RL_OK
 * goes on at the instruction after the trap, RL_PENDING passes up (a
 * redirect continues at the record's pc).
 */
RL_RUNTIME_API int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief The slow path of a fault guard (relift-cpu-x86 raises a fault under
 * a run-time condition as an IR guard with the trap code): the fault of the
 * instruction at pc, with the context stored. Returns what rl_x64_trap does.
 */
RL_RUNTIME_API int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc);

/** @brief The guest executes an instruction the lifter cannot lift: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API __attribute__((cold)) int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);

/**
 * @brief A segment register load (MOV, POP and the like) of segment seg (ES
 * CS SS DS FS GS) with sel, the intrinsic x86.load_seg: the guest layer
 * resolves the selector and gives the segment's new base (0 for a null
 * selector and for ES, CS, SS and DS). In 64-bit mode Linux code sets the
 * FS and GS bases through arch_prctl, not descriptors, so a selector load
 * gives base 0.
 */
RL_RUNTIME_API uint64_t rl_x64_load_seg(rl_ctx *c, unsigned seg, uint16_t sel);

/**
 * @brief The string instruction spec (kind | rep << 4 | size << 8, with kind
 * 0 MOVS, 1 STOS, 2 LODS, 3 CMPS, 4 SCAS, rep 0 none, 1 F3, 2 F2 and size
 * 1, 2, 4 or 8) run on the registers the lifted block holds (rsi, rdi, rcx,
 * rax and the direction flag as 0 or 1), the intrinsic x86.str: all the
 * iterations in the order the CPU runs them, a REPE or REPNE compare
 * stopping as the CPU does. Returns how many iterations ran. The context is
 * not touched.
 */
RL_RUNTIME_API uint64_t rl_x64_str(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax, uint64_t df);

/**
 * @brief x86.strv after rl_x64_str ran n iterations from the same registers:
 * RAX as LODS leaves it (a 32-bit element zero-extends, narrower ones merge),
 * or the RFLAGS bits CF, PF, AF, ZF, SF and OF of the last compare of CMPS or
 * SCAS (0 when n is 0, which the block does not use).
 */
RL_RUNTIME_API uint64_t rl_x64_strv(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t n, uint64_t rax, uint64_t df);

/**
 * @brief Register reg (0 EAX, 1 EBX, 2 ECX, 3 EDX) of CPUID leaf `leaf`, subleaf `sub`
 * (the intrinsic x86.cpuid): the CPU the IA-32 layer reports (relift/x86/abi.h
 * rl_x86_cpuid, runtime/cpus/x86/cpuid.c), plus SYSCALL and LM in leaf
 * 0x80000001 EDX; leaf 1 EDX and ECX are masked by edx1 and ecx1.
 */
RL_RUNTIME_API uint32_t rl_x86_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t edx1, uint32_t ecx1);

/** @brief The time stamp counter, the intrinsic x86.rdtsc: nanoseconds of the host's monotonic clock. */
RL_RUNTIME_API uint64_t rl_x86_rdtsc(void);
/** @brief SGDT (which 0) and SIDT (1), the intrinsic x86.desc: the register as the guest system shows it to user code, the limit in bits 15:0 and the base in bits 79:16 (rl_x64_set_desc). */
RL_RUNTIME_API rl_u128 rl_x64_desc(unsigned which);

/** @brief Zen 2 RCP, binary32 bits in and out; no MXCSR or flags effect. */
uint32_t rl_x86_zen2_rcp_f32(uint32_t bits);
/** @brief Zen 2 RSQRT, binary32 bits in and out; no MXCSR or flags effect. */
uint32_t rl_x86_zen2_rsqrt_f32(uint32_t bits);

/** @name FIPS 197 byte substitution and column mixing for Sail AES instructions. */
/** @{ */
rl_u128 rl_x86_aes_subbytes(rl_u128 x);
rl_u128 rl_x86_aes_invsubbytes(rl_u128 x);
rl_u128 rl_x86_aes_mixcolumns(rl_u128 x);
rl_u128 rl_x86_aes_invmixcolumns(rl_u128 x);
/** @} */

/** @name Floating-point operations (runtime/cpus/x86/fp.c, relift-cpu-x86 lift/fp.rs): the operands and the control register, each zero-extended; the result in the low bits, the exception flags at bit 96. */
/** @{ */
rl_u128 rl_x86_f32_add(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_sub(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_mul(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_div(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_sqrt(rl_u128, rl_u128);
rl_u128 rl_x86_f32_min(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_max(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_add(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_sub(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_mul(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_div(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_sqrt(rl_u128, rl_u128);
rl_u128 rl_x86_f64_min(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_max(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_compare(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_compare(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_compare_s(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_compare_s(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_int32_to_f32(rl_u128, rl_u128);
rl_u128 rl_x86_int32_to_f64(rl_u128, rl_u128);
rl_u128 rl_x86_int64_to_f32(rl_u128, rl_u128);
rl_u128 rl_x86_int64_to_f64(rl_u128, rl_u128);
rl_u128 rl_x86_f32_to_int32(rl_u128, rl_u128);
rl_u128 rl_x86_f32_to_int64(rl_u128, rl_u128);
rl_u128 rl_x86_f64_to_int32(rl_u128, rl_u128);
rl_u128 rl_x86_f64_to_int64(rl_u128, rl_u128);
rl_u128 rl_x86_f32_to_int32_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f32_to_int64_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f64_to_int32_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f64_to_int64_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f32_to_f64(rl_u128, rl_u128);
rl_u128 rl_x86_f64_to_f32(rl_u128, rl_u128);
rl_u128 rl_x86_f32_round(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_round(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_fmadd(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_fmsub(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_fnmadd(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f32_fnmsub(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_fmadd(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_fmsub(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_fnmadd(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f64_fnmsub(rl_u128, rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_add(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_sub(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_mul(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_div(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_sqrt(rl_u128, rl_u128);
rl_u128 rl_x86_f80_round(rl_u128, rl_u128);
rl_u128 rl_x86_f80_compare(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_ucompare(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_f32(rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_f64(rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_f32_with(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_f64_with(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_int16(rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_int32(rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_int64(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_f32(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_f64(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int16(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int32(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int64(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int16_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int32_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_int64_trunc(rl_u128, rl_u128);
rl_u128 rl_x86_f80_prem(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_prem1(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_scale(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_from_bcd(rl_u128, rl_u128);
rl_u128 rl_x86_f80_atan2(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_yl2x(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_yl2xp1(rl_u128, rl_u128, rl_u128);
rl_u128 rl_x86_f80_2xm1(rl_u128, rl_u128);
rl_u128 rl_x86_f80_sin(rl_u128, rl_u128);
rl_u128 rl_x86_f80_cos(rl_u128, rl_u128);
rl_u128 rl_x86_f80_tan(rl_u128, rl_u128);
rl_u128 rl_x86_f80_sincos_sin(rl_u128, rl_u128);
rl_u128 rl_x86_f80_sincos_cos(rl_u128, rl_u128);
rl_u128 rl_x86_f80_to_bcd(rl_u128, rl_u128);
rl_u128 rl_x86_f80_extract_exponent(rl_u128, rl_u128);
rl_u128 rl_x86_f80_extract_significand(rl_u128, rl_u128);
/** @} */

#endif
