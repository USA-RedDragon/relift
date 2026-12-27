/**
 * @file relift/x86/abi.h
 * @brief Runtime ABI contract between relift-emitted C for IA-32 guest code
 * (32-bit protected-mode user code) and the relift C runtime: the register
 * context, dispatch with the return check, and the entries lifted code
 * calls.
 *
 * Every lifted translation unit for an IA-32 guest includes this header. The
 * register slots follow relift-cpu-x86's register file (cpus/x86/src/regs.rs):
 * the eight general-purpose registers, the status flags one byte each, the
 * segment selectors with the FS and GS bases, XMM0 to XMM7 with MXCSR, and the
 * x87 state as the Sail model keeps it (eight physical 80-bit registers, each
 * in the low 80 bits of a 16-byte slot, the status word with TOP in bits 13
 * to 11, the full tag word with two bits per physical register), and bits 255
 * to 128 of YMM0 to YMM7 at the end. Any change to
 * a type, layout, signature or constant here bumps RL_ABI_VERSION.
 *
 * Calls and returns (docs/abi.md section 5.4): IA-32 keeps return addresses
 * on the guest stack. A lifted function returns the guest address its RET
 * goes to; a call site goes on only when that is the call's return address
 * and otherwise continues through rl_x86_ret_elsewhere. rl_call_guest runs
 * the guest from an entry until it returns to the address on top of the
 * stack when it was called.
 */
#ifndef RELIFT_X86_ABI_H
#define RELIFT_X86_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_x86_dispatch_miss
#define rl_dispatch_jump_miss rl_x86_dispatch_jump_miss
#define rl_undefined rl_x86_undefined

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Trap code added to an exception vector (relift-cpu-x86 FAULT_BASE): EIP is at the instruction. */
#define RL_X86_FAULT_BASE 0x100u
/** @brief Trap code added to the vector of `INT n` (relift-cpu-x86 INT_BASE): EIP is after the instruction. */
#define RL_X86_INT_BASE 0x200u
/** @brief The trap code of `int 0x80`. */
#define RL_X86_TRAP_INT80 (RL_X86_INT_BASE + 0x80u)
/** @brief The trap code of `sysenter`. */
#define RL_X86_TRAP_SYSENTER 0x300u
/** @brief The guard code of a floating-point instruction run with an exception unmasked (relift-cpu-x86 TRAP_FP_UNMASKED), which relift does not lift yet. */
#define RL_X86_TRAP_FP_UNMASKED 0x302u

/** @brief MXCSR after reset and as Linux starts a process: all exceptions masked, round to nearest. */
#define RL_X86_MXCSR_DEFAULT 0x1F80u
/** @brief The x87 control word after FNINIT. */
#define RL_X86_FCW_DEFAULT 0x037Fu

/**
 * @brief Guest thread context.
 *
 * r is EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI. The flags are one byte each,
 * 0 or 1 (iopl 0 to 3), in the order of relift-cpu-x86's flag slots. seg is
 * ES, CS, SS, DS, FS, GS.
 */
struct rl_ctx {
    /** @brief The general-purpose registers in encoding order. */
    uint32_t r[8];
    /** @brief Target guest address of the current indirect call or jump; read by rl_dispatch_miss. Also EIP at a trap. */
    uint32_t pc;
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
    /** @brief The base of FS. */
    uint32_t fs_base;
    /** @brief The base of GS. */
    uint32_t gs_base;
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
    uint32_t fip;
    /** @brief Its memory operand's offset. */
    uint32_t fdp;
    /** @brief Nonzero while a host entry (rl_call_guest) runs on this context; entry_ra is then its return address. */
    uint32_t entry_set;
    /** @brief The return address the innermost host entry (rl_call_guest) was given. */
    uint32_t entry_ra;
    /** @brief Reserved, zero. */
    uint32_t reserved1;
    /** @brief XMM0 to XMM7. */
    rl_u128 xmm[8];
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
    /** @brief Bases of the thread's three GDT TLS descriptors (set_thread_area), for rl_x86_load_seg. */
    uint32_t tls_base[3];
    /** @brief Bit n set when TLS descriptor n is in use. */
    uint32_t tls_used;
    /** @brief The host stack address below which a lifted function that makes host calls starts again from the host entry (rl_host_floor). */
    uint64_t host_floor;
    /** @brief Bits 255 to 128 of YMM0 to YMM7, contiguous as the XSAVE YMM_Hi128 component keeps them. */
    rl_u128 ymmh[8];
} __attribute__((aligned(16)));

_Static_assert(offsetof(rl_ctx, r) == 0, "r");
_Static_assert(offsetof(rl_ctx, pc) == 32, "pc");
_Static_assert(offsetof(rl_ctx, cf) == 36, "cf");
_Static_assert(offsetof(rl_ctx, seg) == 52, "seg");
_Static_assert(offsetof(rl_ctx, fs_base) == 64, "fs_base");
_Static_assert(offsetof(rl_ctx, gs_base) == 68, "gs_base");
_Static_assert(offsetof(rl_ctx, mxcsr) == 72, "mxcsr");
_Static_assert(offsetof(rl_ctx, fcw) == 76, "fcw");
_Static_assert(offsetof(rl_ctx, fip) == 88, "fip");
_Static_assert(offsetof(rl_ctx, entry_set) == 96, "entry_set");
_Static_assert(offsetof(rl_ctx, xmm) == 112, "xmm");
_Static_assert(offsetof(rl_ctx, st) == 240, "st");
_Static_assert(offsetof(rl_ctx, pend) == 368, "pend");
_Static_assert(offsetof(rl_ctx, time) == 424, "time");
_Static_assert(offsetof(rl_ctx, host_floor) == 456, "host_floor");
_Static_assert(offsetof(rl_ctx, ymmh) % 16 == 0, "ymmh");

/** @brief Offset of the core's block (rl_ctx_common) in rl_ctx: pend to disp_count. */
#define RL_X86_COMMON_OFFSET 368u
/** @brief log2 of the dispatch granule: IA-32 instructions start at any byte. */
#define RL_X86_CODE_SHIFT 0u

_Static_assert(offsetof(rl_ctx, pend) == RL_X86_COMMON_OFFSET + offsetof(rl_ctx_common, pend), "common pend");
_Static_assert(offsetof(rl_ctx, disp_count) == RL_X86_COMMON_OFFSET + offsetof(rl_ctx_common, disp_count), "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == offsetof(rl_ctx, time) - RL_X86_COMMON_OFFSET, "common block size");

/** @brief Guest memory accessors over the host window: little-endian, any alignment. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[(uint32_t)a]; }
/** @brief A 16-bit load. */
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, mem + (uint32_t)a, 2); return v; }
/** @brief A 32-bit load. */
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, mem + (uint32_t)a, 4); return v; }
/** @brief A 64-bit load. */
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, mem + (uint32_t)a, 8); return v; }
/** @brief A 128-bit load. */
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, mem + (uint32_t)a, 16); return v; }
/** @brief An 8-bit store. */
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[(uint32_t)a] = v; }
/** @brief A 16-bit store. */
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + (uint32_t)a, &v, 2); }
/** @brief A 32-bit store. */
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + (uint32_t)a, &v, 4); }
/** @brief A 64-bit store. */
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + (uint32_t)a, &v, 8); }
/** @brief A 128-bit store. */
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + (uint32_t)a, &v, 16); }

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
    const void *p = mem + (uint32_t)a;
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
    void *p = mem + (uint32_t)a;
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

/** @brief Order selector of rl_cas: relaxed. */
#define RL_ORD_PLAIN 0
/** @brief Order selector of rl_cas: sequentially consistent. */
#define RL_ORD_SC 1

/** @brief The compare-and-swap of a locked read-modify-write (LOCK prefix, XCHG with memory; size 1, 2, 4, 8): stores v if memory holds expected and gives the old value, zero-extended. A word that is not naturally aligned is atomic only where the host makes it so (an x86-64 host's split lock, an arm64 host with FEAT_LSE2 within 16 bytes). */
static inline uint64_t rl_cas(uint8_t *mem, uint64_t a, unsigned size, uint64_t expected, uint64_t v, int ord)
{
    void *p = mem + (uint32_t)a;
    int o = ord ? __ATOMIC_SEQ_CST : __ATOMIC_RELAXED;
    switch (size) {
    case 1: { uint8_t x = (uint8_t)expected; __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, o, o); return x; }
    case 2: { uint16_t x = (uint16_t)expected; __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, o, o); return x; }
    case 4: { uint32_t x = (uint32_t)expected; __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, o); return x; }
    default: __atomic_compare_exchange_n((uint64_t *)p, &expected, v, 0, o, o); return expected;
    }
}

/** @brief Dispatch miss handler. Reads the target from c->pc. Has the lifted signature so a miss is a call in place. */
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);

/** @brief Looks up the host function for guest address target; NULL on a miss. */
static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
    uint64_t i = (uint32_t)target - c->disp_lo;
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
    c->pc = (uint32_t)target;
    return rl_lookup(c, target);
}

/**
 * @brief Whether the lifted function this is used in is past the host stack its host entry allows (c->host_floor):
 * in trampoline mode a function that makes host calls then starts again from the entry (docs/abi.md section 5.5).
 */
#define rl_x86_host_deep(c) (RL_HOST_SP() < (c)->host_floor)

/** @brief The lookup of RL_JUMP: records the target and returns its function, or NULL on a miss. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = (uint32_t)target;
    return rl_find(c, target);
}

/**
 * @brief The preemption check of trampoline mode with resume (docs/abi.md
 * section 5.5): the registers are in the context and c->pc is the entry the
 * check was about to go to. Runs the safe point hook (a signal handler may
 * run and change where the guest goes), then dispatches there.
 */
RL_RUNTIME_API uint64_t rl_x86_preempt_resume(rl_ctx *c, uint8_t *mem);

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
RL_RUNTIME_API __attribute__((cold)) uint64_t rl_x86_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);

/**
 * @brief The function a landing pad's table entry names: a computed jump to the pad (an unwinder's
 * install step) records {RL_PEND_UNWIND, pc, sp}, so every host frame returns until the one whose
 * stack pointer after its call equals sp reaches the pad. Returns RL_PENDING.
 */
RL_RUNTIME_API uint64_t rl_x86_pad_resume(rl_ctx *c, uint8_t *mem);

/**
 * @brief Runs the guest from entry until it returns to the address on top of
 * the guest stack when it was called (the caller pushed it): RL_OK, or
 * RL_PENDING with the pending record set.
 */
RL_RUNTIME_API int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);

/** @brief The trapping instruction's EIP (rl_x86_eip, the intrinsic before every trap): c->pc. */
static inline void rl_x86_eip(rl_ctx *c, uint32_t eip) { c->pc = eip; }

/**
 * @brief A trap of lifted code with the context stored and EIP in c->pc (at
 * the instruction for a fault, after it for INT n and SYSENTER): code is
 * RL_X86_FAULT_BASE plus the vector, RL_X86_INT_BASE plus n, or
 * RL_X86_TRAP_SYSENTER. The guest layer handles it through the hook it
 * installs (rl_x86_set_trap_hook): RL_OK goes on at the instruction after
 * the trap, RL_PENDING passes up (a redirect continues at the record's pc).
 */
RL_RUNTIME_API int rl_x86_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/**
 * @brief The slow path of a fault guard (relift-cpu-x86 raises a fault under
 * a run-time condition as an IR guard with the trap code): the fault of the
 * instruction at pc, with the context stored. Returns what rl_x86_trap does.
 */
RL_RUNTIME_API int rl_x86_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc);

/** @brief The guest executes an instruction the lifter cannot lift: reports it and stops the guest. Returns RL_PENDING. */
RL_RUNTIME_API __attribute__((cold)) int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);

/**
 * @brief A segment register load (MOV, POP, LDS and the like) of segment seg
 * (ES CS SS DS FS GS) with sel, the intrinsic x86.load_seg: the guest layer
 * resolves the selector in its descriptor tables and gives the segment's new
 * base (0 for a null selector and for ES, CS, SS and DS); lifted code writes
 * the selector and the FS or GS base. A selector the guest layer refuses is
 * its #GP: it records the fault and the run stops at the next check.
 */
RL_RUNTIME_API uint32_t rl_x86_load_seg(rl_ctx *c, unsigned seg, uint16_t sel);

/**
 * @brief The codes of x86.sys (relift-cpu-x86 lift::sys): HLT; MOV from
 * control register a; MOV to control register a of b; the descriptor-table
 * register a (0 GDTR base, 1 GDTR limit, 2 IDTR base, 3 IDTR limit, 4 LDTR,
 * 5 TR) read, or written with b; INVLPG of linear address a; LLDT (a 0) or
 * LTR (a 1) of selector b; a far transfer to selector a, offset b.
 */
#define RL_X86_SYS_HLT 0u
#define RL_X86_SYS_READ_CR 1u
#define RL_X86_SYS_WRITE_CR 2u
#define RL_X86_SYS_INVLPG 4u
#define RL_X86_SYS_READ_DT 5u
#define RL_X86_SYS_WRITE_DT 6u
#define RL_X86_SYS_LOAD_SEL 7u
#define RL_X86_SYS_FAR 10u

/** @brief IN of CPL 0 code (x86.port_in): the guest layer's port_in hook. */
RL_RUNTIME_API uint32_t rl_x86_port_in(rl_ctx *c, uint32_t port, unsigned bits);
/** @brief OUT of CPL 0 code (x86.port_out). */
RL_RUNTIME_API void rl_x86_port_out(rl_ctx *c, uint32_t port, uint32_t value, unsigned bits);
/** @brief RDMSR of CPL 0 code (x86.rdmsr). */
RL_RUNTIME_API uint64_t rl_x86_rdmsr(rl_ctx *c, uint32_t msr);
/** @brief WRMSR of CPL 0 code (x86.wrmsr). */
RL_RUNTIME_API void rl_x86_wrmsr(rl_ctx *c, uint32_t msr, uint64_t value);
/** @brief The other system instructions of CPL 0 code (x86.sys, op one of RL_X86_SYS_*). */
RL_RUNTIME_API uint64_t rl_x86_sys(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, uint64_t b);

/**
 * @brief The string instruction spec (kind | rep << 4 | size << 8, with kind
 * 0 MOVS, 1 STOS, 2 LODS, 3 CMPS, 4 SCAS and rep 0 none, 1 F3, 2 F2) run on
 * the registers the lifted block holds (esi, edi, ecx, eax and the
 * direction flag as 0 or 1), the intrinsic x86.str: all the iterations, byte
 * by byte in the order the CPU does (overlapping copies included), a REPE or
 * REPNE compare stopping as the CPU does. Returns how many iterations ran.
 * The context is not touched.
 */
RL_RUNTIME_API uint32_t rl_x86_str(uint8_t *mem, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t ecx, uint32_t eax, uint32_t df);

/**
 * @brief x86.strv after rl_x86_str ran n iterations from the same registers:
 * EAX as LODS leaves it (the last element merged into eax at its size), or
 * the EFLAGS bits CF, PF, AF, ZF, SF and OF of the last compare of CMPS or
 * SCAS (0 when n is 0, which the block does not use).
 */
RL_RUNTIME_API uint32_t rl_x86_strv(uint8_t *mem, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t n, uint32_t eax, uint32_t df);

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

/**
 * @brief Register reg (0 EAX, 1 EBX, 2 ECX, 3 EDX) of CPUID leaf `leaf`, subleaf `sub`
 * (the intrinsic x86.cpuid): one fixed baseline CPU on every host, a
 * host's own answer for the vendor, family, model, brand string, cache and
 * topology leaves on an x86 host, with every feature bit the lifter does not
 * lift cleared (leaf 1 EDX is masked by edx1 and ECX by ecx1, which the
 * lifter computes from the instruction forms it lifts, cpus/x86
 * features.rs); a fixed
 * "GenuineIntel" family 6 model CPU of the lifted set on another host, or on
 * an x86 host when the environment variable RELIFT_CPUID is "model".
 */
RL_RUNTIME_API uint32_t rl_x86_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t edx1, uint32_t ecx1);

/** @brief The time stamp counter, the intrinsic x86.rdtsc: nanoseconds of the host's monotonic clock. */
RL_RUNTIME_API uint64_t rl_x86_rdtsc(void);

/**
 * @brief A load under a run-time condition, the intrinsic x86.load_if (an
 * element of VMASKMOV or VPMASKMOV): the bytes bytes at a, little-endian,
 * when cond is set, else 0 without touching guest memory.
 */
static inline rl_u128 rl_x86_load_if(const uint8_t *mem, unsigned cond, uint32_t a, unsigned bytes)
{
    rl_u128 v = 0;
    if (!cond)
        return 0;
    for (unsigned i = 0; i < bytes; i++)
        v |= (rl_u128)mem[(uint32_t)(a + i)] << (8 * i);
    return v;
}

/**
 * @brief A store under a run-time condition, the intrinsic x86.store_if (an
 * element of VMASKMOV or VPMASKMOV): writes the low bytes bytes of v at a,
 * little-endian, when cond is set, and does not touch guest memory otherwise,
 * so a masked-off element never faults.
 */
static inline void rl_x86_store_if(uint8_t *mem, unsigned cond, uint32_t a, rl_u128 v, unsigned bytes)
{
    if (!cond)
        return;
    for (unsigned i = 0; i < bytes; i++)
        mem[(uint32_t)(a + i)] = (uint8_t)(v >> (8 * i));
}

#endif
