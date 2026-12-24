/**
 * @file relift/abi_core.h
 * @brief The CPU-neutral half of the contract between relift-emitted C and
 * the relift C runtime: export macros, return codes, the pending record, the
 * block of the context the core owns, unit registration and the dev protocol.
 *
 * Lifted code does not include this header directly: it includes its CPU
 * layer's header (under runtime/cpus/), which includes this one and defines
 * struct rl_ctx. The runtime core includes only this one, so it never
 * sees a guest register. The rationale is in docs/abi.md. Any change to a type,
 * layout, signature or constant here bumps RL_ABI_VERSION.
 */
#ifndef RELIFT_ABI_CORE_H
#define RELIFT_ABI_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if !defined(__clang__) && !defined(__GNUC__)
#error "relift/abi_core.h needs clang or a gcc-compatible compiler (zig cc is clang)"
#endif
#if !defined(__BYTE_ORDER__) || !defined(__ORDER_LITTLE_ENDIAN__) || !defined(__ORDER_BIG_ENDIAN__)
#error "relift needs compiler byte order macros"
#elif __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define RL_HOST_BE 0
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define RL_HOST_BE 1
#else
#error "unsupported host byte order"
#endif
#if UINTPTR_MAX != UINT64_MAX && !defined(__wasm32__) && \
    !((defined(__powerpc__) || defined(__PPC__)) && UINTPTR_MAX == UINT32_MAX)
#error "relift supports 64-bit native hosts, PPC32 and wasm32"
#endif
_Static_assert(_Alignof(uint64_t) == 8, "host ABI needs 8-byte aligned uint64_t");

/**
 * @brief Marks a runtime entry point declared in a runtime header.
 *
 * The runtime library is built with hidden visibility by default, so every entry
 * a lifted or hot-loaded unit calls by name carries this. ELF and Mach-O: default
 * visibility. Windows: dllexport while building the runtime as a DLL (define
 * RL_BUILDING_RUNTIME), dllimport in everything else. Define RL_STATIC_RUNTIME
 * where the runtime is linked statically into the program (shipped builds) to
 * make it empty on Windows.
 */
#if defined(RL_EMBED_HEADER)
#define RL_RUNTIME_API
#elif defined(_WIN32) && !defined(RL_STATIC_RUNTIME)
#if defined(RL_BUILDING_RUNTIME)
#define RL_RUNTIME_API __declspec(dllexport)
#else
#define RL_RUNTIME_API __declspec(dllimport)
#endif
#elif defined(_WIN32)
#define RL_RUNTIME_API
#else
#define RL_RUNTIME_API __attribute__((visibility("default")))
#endif

/**
 * @brief Marks the `relift_unit` function a hot-loaded library exports.
 *
 * Units are built with hidden visibility; this is the only symbol they export.
 */
#if defined(_WIN32)
#define RL_UNIT_EXPORT __declspec(dllexport)
#else
#define RL_UNIT_EXPORT __attribute__((visibility("default")))
#endif

/** @brief Contract version. A hot-loaded unit with a different value is refused. */
#define RL_ABI_VERSION 25u

/** @brief Lifted function return on a CPU without a link register: normal return to the caller. A CPU with one returns where its return went instead (docs/abi.md section 5.4). */
#define RL_OK 0
/** @brief Lifted function return: a pending record is set in the context (pend.kind is not RL_PEND_NONE); return 1 up the host stack. */
#define RL_PENDING 1

/** @brief Pending record kinds (rl_pending.kind). */
enum rl_pending_kind {
    /** @brief Nothing pending. */
    RL_PEND_NONE = 0,
    /** @brief Guest unwind: resume at pend.pc in the frame whose guest stack pointer equals pend.sp. */
    RL_PEND_UNWIND = 1,
    /** @brief The guest thread exits (the guest OS's thread exit call); pend.code is unused. */
    RL_PEND_EXIT_THREAD = 2,
    /** @brief The process exits or stopped on a fatal guest error; pend.code is the exit status. */
    RL_PEND_EXIT_PROCESS = 3,
    /**
     * @brief Control goes to pend.pc with every host frame gone: frames pass the record up
     * (pend.sp is RL_SP_NONE) to the thread entry, which restarts at pend.pc (rl_run_from).
     */
    RL_PEND_REDIRECT = 4,
    /**
     * @brief The host entry that called into guest code (rl_call_guest) is done: the guest
     * reached the return address the entry was given, by a system call that ends it (a signal
     * handler's return). The thread entry returns RL_OK to its caller.
     */
    RL_PEND_RETURN = 5,
    /** @brief An identity-mapped run-time code fault awaiting guest exception dispatch; pc is the instruction,
     * sp is the fault address, and code is nonzero for writes. */
    RL_PEND_RTCODE_FAULT = 6
};

/** @brief pend.sp value that no guest frame can match (the CPU layers keep guest stack pointers aligned). */
#define RL_SP_NONE UINT64_MAX

/** @brief Wide guest value. Hosts without native 128-bit arithmetic keep two numerical halves. */
#ifdef __SIZEOF_INT128__
__extension__ typedef unsigned __int128 rl_u128;
#else
typedef struct rl_u128 {
    uint64_t lo, hi;
} rl_u128;
#endif
_Static_assert(sizeof(rl_u128) == 16, "wide value size");

/** @brief Low 64 bits of floor((a*b+c)/d), with a full-width numerator. d must be nonzero. */
static inline uint64_t rl_muladddiv64(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
#ifdef __SIZEOF_INT128__
    return (uint64_t)(((rl_u128)a * b + c) / d);
#else
    /* Four 32x32 products. Carry the middle column before shifting it. */
    uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    uint64_t low = al * bl, x = ah * bl, y = al * bh;
    uint64_t mid = (low >> 32) + (uint32_t)x + (uint32_t)y;
    uint64_t hi = ah * bh + (x >> 32) + (y >> 32) + (mid >> 32);
    uint64_t lo = (mid << 32) | (uint32_t)low;
    lo += c;
    hi += lo < c;
    if (!hi)
        return lo / d;
    /* Discard high quotient digits; feed in one low bit per step. */
    uint64_t rem = hi % d;
    for (unsigned i = 0; i < 64; i++) {
        uint64_t carry = rem >> 63;
        rem = (rem << 1) | (lo >> 63);
        lo <<= 1;
        if (carry || rem >= d) {
            rem -= d;
            lo |= 1;
        }
    }
    return lo;
#endif
}

/** @brief Low 64 bits of floor(a*b/d), with nonzero d. */
static inline uint64_t rl_muldiv64(uint64_t a, uint64_t b, uint64_t d) { return rl_muladddiv64(a, b, 0, d); }

/**
 * @brief A pointer member of a CPU context, padded to the 8-byte slot it fills
 * on a 64-bit host so that every offset in rl_ctx (which lifted code and the
 * layout assertions fix) is the same on PPC32 and wasm32. Read and written as `name`,
 * never as the integer member (the pointer occupies the first bytes even on big endian).
 */
#define RL_PTR(type, name) \
    union {                \
        type name;         \
        uint64_t name##_slot; \
    }

/** @brief Pending record: why lifted frames are returning RL_PENDING. */
typedef struct rl_pending {
    /** @brief RL_PEND_UNWIND: guest address of the landing pad to enter. */
    uint64_t pc;
    /** @brief RL_PEND_UNWIND: guest stack pointer of the target frame; RL_SP_NONE for the other kinds. */
    uint64_t sp;
    /** @brief One of enum rl_pending_kind. */
    uint32_t kind;
    /** @brief Exit status for RL_PEND_EXIT_PROCESS. */
    uint32_t code;
} rl_pending;

/** @brief Runtime thread object; opaque to lifted code. */
struct rl_thread;

/**
 * @brief Guest thread context. Each CPU layer defines struct rl_ctx (its
 * register file plus an rl_ctx_common block); the core sees it only as an
 * opaque pointer and reaches the common block through the CPU descriptor.
 */
typedef struct rl_ctx rl_ctx;

/**
 * @brief Type of every lifted function, host override with the lifted ABI, and
 * dispatch target. Returns RL_OK or RL_PENDING, or on a CPU with a link
 * register the guest address its return went to, or RL_PENDING with a
 * pending record set (docs/abi.md section 5.4).
 */
typedef uint64_t rl_fn_t(rl_ctx *c, uint8_t *mem);
/** @brief Pointer to a lifted function. */
typedef rl_fn_t *rl_fn;

/**
 * @brief The part of every rl_ctx the core owns. A CPU layer lays these fields
 * out in this order at one offset of its rl_ctx (it may spell them as plain
 * members of its own struct) and gives the offset to the core.
 */
typedef struct rl_ctx_common {
    /** @brief Pending record, valid while lifted frames return RL_PENDING. */
    rl_pending pend;
    /** @brief Runtime thread object. */
    RL_PTR(struct rl_thread *, thread);
    /** @brief Dispatch table: one entry per code granule of the CPU from disp_lo; NULL means miss. */
    RL_PTR(rl_fn *, disp_table);
    /** @brief Lowest guest code address covered by disp_table. */
    uint64_t disp_lo;
    /** @brief Number of entries in disp_table. */
    uint64_t disp_count;
} rl_ctx_common;

_Static_assert(sizeof(rl_pending) == 24, "rl_pending size");
_Static_assert(offsetof(rl_ctx_common, pend) == 0, "common pend");
_Static_assert(offsetof(rl_ctx_common, thread) == 24, "common thread");
_Static_assert(offsetof(rl_ctx_common, disp_table) == 32, "common disp_table");
_Static_assert(offsetof(rl_ctx_common, disp_lo) == 40, "common disp_lo");
_Static_assert(offsetof(rl_ctx_common, disp_count) == 48, "common disp_count");
_Static_assert(sizeof(rl_ctx_common) == 56, "rl_ctx_common size");

/**
 * @brief The guest cycle clock of a CPU whose guest drives devices through
 * registers (docs/abi.md section 13). The CPU layer puts one in its rl_ctx and
 * gives its offset in rl_cpu_desc.time_offset. The CPU is at cycle
 * deadline - budget. Lifted code subtracts block costs from budget and calls
 * rl_sync at a sync point when budget is zero or below; it keeps budget in a
 * local and stores it here before every runtime call.
 */
typedef struct rl_time {
    /** @brief Cycles left until the scheduler must run. */
    int64_t budget;
    /** @brief The cycle at which budget reaches zero. */
    uint64_t deadline;
} rl_time;

_Static_assert(offsetof(rl_time, budget) == 0, "time budget");
_Static_assert(offsetof(rl_time, deadline) == 8, "time deadline");
_Static_assert(sizeof(rl_time) == 16, "rl_time size");

/**
 * @brief The calling convention of rare calls out of lifted code, such as
 * rl_preempt: the callee keeps every register, so the caller saves none of
 * its live values around the call and needs no stack frame for them, and
 * the compiler lays the call out of the hot path.
 */
#if defined(__has_attribute)
#if __has_attribute(preserve_all) && (defined(__x86_64__) || defined(__aarch64__))
#define RL_COLD_CALL __attribute__((preserve_all, cold))
#endif
#endif
#ifndef RL_COLD_CALL
#define RL_COLD_CALL __attribute__((cold))
#endif

/**
 * @brief Whether the budget of t is spent, read at a preemption point of a
 * CPU whose guest OS preempts threads (docs/abi.md section 14.1): there the
 * budget stays positive while the thread may run on, and another host thread
 * ends it to make the thread call rl_preempt.
 */
static inline int rl_time_spent(rl_time *t) { return __atomic_load_n(&t->budget, __ATOMIC_RELAXED) <= 0; }
/**
 * @brief The slow path of a preemption point: runs the guest layer's
 * scheduler, which may block until the thread may run again. The context's
 * register fields are stale here (the registers live in the caller's
 * locals) and stay untouched.
 */
RL_RUNTIME_API RL_COLD_CALL void rl_preempt(rl_ctx *c);

RL_RUNTIME_API const uint64_t *rl_mods_words(void);

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if !defined(RL_NO_DEBUG_STUB) && !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE) && !defined(__wasm__)
/** @brief Defined where the GDB server is built in: lifted code of a cartridge guest checks breakpoints at guest pcs. */
#define RL_GDB_BREAKS 1
/** @brief Nonzero while the debugger has a breakpoint at a guest pc; read by the checks in lifted code. */
extern RL_RUNTIME_API int rl_gdb_bp_armed;
/**
 * @brief The breakpoint check of lifted code, called only while rl_gdb_bp_armed: when the debugger set a breakpoint at
 * guest pc, parks the thread with its registers exact and pc as the stop's pc. entry is 1 where dispatch entered a
 * lifted function at pc and 0 where a block exits to pc; an entry right after the exit that stopped at the same pc
 * does not stop again.
 */
RL_RUNTIME_API RL_COLD_CALL void rl_gdb_bp_at(rl_ctx *c, uint64_t pc, int entry);
/** @brief Nonzero while the debugger has a write watchpoint on a guest that reports its writes (rl_gdb_guest.bus_watch). */
extern RL_RUNTIME_API int rl_gdb_watch_armed;
/** @brief The slow path of a guest store check: notes a hit of a watched range for the next instruction boundary. */
RL_RUNTIME_API void rl_gdb_watch_note(uint64_t addr, uint64_t len);
#endif

/** @brief The interrupt hook's answer when no interrupt is taken. */
#define RL_NO_IRQ UINT64_MAX
/**
 * @brief The interrupt hook's answer when it took the interrupt as a
 * redirect (RL_PEND_REDIRECT) to its entry instead of a nested call: the
 * host frames unwind and the run goes on at the entry, for a handler that
 * does not return to the code it interrupted (it switches threads).
 */
#define RL_IRQ_REDIRECT (UINT64_MAX - 1u)

/**
 * @brief Runs devices and events up to the CPU's cycle, sets a new budget
 * and enters any interrupt the guest takes, as a nested call. When the handler
 * returns somewhere other than next (the CPU layer's return hook says so), the
 * record is RL_PEND_REDIRECT and this returns RL_PENDING. Called at a sync point when budget is zero or below, after the exit's
 * register stores; next is the guest pc the block goes to. Returns RL_OK, or
 * RL_PENDING to propagate the pending record.
 */
RL_RUNTIME_API int rl_sync(rl_ctx *c, uint8_t *mem, uint64_t next);
/**
 * @brief Tells the scheduler which interrupt lines may interrupt the CPU
 * from its current cycle on (rl_sched_set_mask on the CPU's clock). A CPU
 * layer whose interrupt enable lives in a register calls this wherever the
 * enable changes, with the lines the new state allows: all of them or none
 * for one master enable, the enabled lines for a per-line enable. When a
 * line in the new mask is already raised, the budget ends so the next sync
 * point sees it. Any delay between an enable instruction and its effect
 * is the caller's: call at the cycle the enable takes hold.
 */
RL_RUNTIME_API void rl_set_irq_mask(rl_ctx *c, uint64_t mask);
/** @brief A guest read of size bytes (1, 2, 4 or 8) at an address that may be a device register, at the CPU's current cycle. */
RL_RUNTIME_API uint64_t rl_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief A guest write of size bytes of value (little-endian) at an address that may be a device register, at the CPU's current cycle. */
RL_RUNTIME_API void rl_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

/** @brief Defines a lifted function with the contract signature. */
#define RL_LIFTED(name) uint64_t name(rl_ctx *restrict c, uint8_t *mem)
/** @brief Marks a guaranteed tail call: `RL_MUSTTAIL return f(c, mem);`. */
#define RL_MUSTTAIL __attribute__((musttail))
/** @brief Marks the unlikely branch of a pending check. */
#define RL_UNLIKELY(x) __builtin_expect(!!(x), 0)

/** @brief log2 of an address-table slot (64 GiB): the space of a guest built with RL_ADDR_TABLE comes in such slots. */
#define RL_SLOT_SHIFT 36u
/** @brief Guest slots the table covers: bits 47:36 of an address, the high half of a canonical x86 address too. */
#define RL_SLOT_COUNT 4096u
/**
 * @brief The address table of a guest whose addresses do not fit one host reservation (rl_vm_slots_init): entry i is
 * the bias of guest slot i, so guest address a is at host address rl_addr_tbl[(a >> RL_SLOT_SHIFT) & 4095] + a.
 * Slots nothing is mapped in, and the high half, reach a guard slot that is never mapped, so an access there faults.
 */
extern RL_RUNTIME_API uint8_t *rl_addr_tbl[RL_SLOT_COUNT];
/** @brief The host address of guest address a through the address table (a guest built with RL_ADDR_TABLE). */
#define RL_TBL_HOST(a) (rl_addr_tbl[((uint64_t)(a) >> RL_SLOT_SHIFT) & (RL_SLOT_COUNT - 1)] + (uint64_t)(a))

/**
 * @brief Code windows: a guest whose code lies far apart in a wide space (the x86_64 Mac's shared cache, 6 subcaches
 * 4 GiB apart near 2^47; high PIE or DLL mappings) dispatches over a compact index instead of the guest address, so
 * the table holds only the windows that have code (rl_dispatch_windows). A window is 2^RL_CODE_WIN_SHIFT bytes of
 * guest space, and rl_code_win has one entry per window of the low 2^RL_CODE_WIN_BITS bytes: 0 for a window with no
 * code, else 1 + its compact number. Compact index = (number << RL_CODE_WIN_SHIFT) | offset in the window. NULL for a
 * guest without windows, whose index is the address.
 */
#define RL_CODE_WIN_SHIFT 22u
/** @brief The guest address bits code windows cover. Set consistently for all runtime and guest objects. */
#ifndef RL_CODE_WIN_BITS
#define RL_CODE_WIN_BITS 47u
#endif
/** @brief The window map of rl_dispatch_windows, NULL without windows. */
extern RL_RUNTIME_API uint32_t *rl_code_win;
static inline uint64_t rl_code_index_in(const uint32_t *map, uint64_t a)
{
    if (RL_UNLIKELY(a >> RL_CODE_WIN_BITS))
        return UINT64_MAX;
    uint32_t e = map[a >> RL_CODE_WIN_SHIFT];
    if (RL_UNLIKELY(!e))
        return UINT64_MAX;
    return ((uint64_t)(e - 1) << RL_CODE_WIN_SHIFT) | (a & ((1ull << RL_CODE_WIN_SHIFT) - 1));
}

static inline uint64_t rl_code_index(uint64_t a) { return rl_code_index_in(rl_code_win, a); }

/**
 * @brief Write marks (docs/abi.md section 2.1): a guest that declares them (rl_guest_desc.write_marks) gets one byte per
 * RL_DIRTY_PAGE bytes of guest memory, at a constant distance below guest address 0, which every guest store of its
 * lifted code (outside the guest stack) sets to nonzero after the store, and the runtime's own writes into guest memory
 * set through rl_dirty_mark. rl_dirty_take reads and clears them.
 *
 * The granule is a constant of the lifted code, not the host page: the marks are plain stores, so a 16 KiB host page
 * changes nothing, and the granule is the guest page of every guest that uses them.
 */
#define RL_DIRTY_SHIFT 12u
/** @brief Bytes of guest memory one mark stands for. */
#define RL_DIRTY_PAGE (UINT64_C(1) << RL_DIRTY_SHIFT)
/** @brief Distance from guest address 0 down to the mark of guest page 0, in host bytes. */
#define RL_DIRTY_OFF (UINT64_C(1) << 29)
/**
 * @brief How far from the stack pointer a plain store may land and set no mark (relift_emit's STACK_REACH): a store at
 * the stack pointer at block entry plus a constant of less than this either way. The exemption is sound only for
 * memory no layer tracks by marks, so such a layer keeps every page within this distance of a guest stack on another
 * kind of tracking (the guest layer's own). More than any immediate offset reaches (65520 for a 16-byte store),
 * so only frames larger than this that build an offset with an add mark their far stores.
 */
#define RL_DIRTY_STACK_REACH (UINT64_C(1) << 16)
/** @brief Most marks the table holds (a guest space of up to RL_DIRTY_CAP << RL_DIRTY_SHIFT bytes, 1 TiB). */
#define RL_DIRTY_CAP (UINT64_C(1) << 28)

/**
 * @brief The order of a lifted mark store, by host. On aarch64 a plain store: a release store there waits for the
 * stores before it, about 60 ns for a store that streams past the cache, and the collector orders the data instead
 * (enum rl_dirty_rule in the core). Elsewhere a release store, which on x86-64 is a plain store too: whoever clears
 * the mark with an acquire exchange then sees the bytes the guest stored before it.
 */
#if defined(__aarch64__)
#define RL_DIRTY_ORDER __ATOMIC_RELAXED
#else
#define RL_DIRTY_ORDER __ATOMIC_RELEASE
#endif

/**
 * @brief Sets the marks of the pages of the first and the last byte of an n-byte guest store at a (n at most 64; a
 * store crosses at most one page boundary), after the store (RL_DIRTY_ORDER).
 */
static inline void rl_dirty_lifted(uint8_t *mem, uint64_t a, unsigned n)
{
    uint8_t *t = mem - RL_DIRTY_OFF;
    __atomic_store_n(t + (a >> RL_DIRTY_SHIFT), (uint8_t)1, RL_DIRTY_ORDER);
    if (n > 1)
        __atomic_store_n(t + ((a + n - 1u) >> RL_DIRTY_SHIFT), (uint8_t)1, RL_DIRTY_ORDER);
}
/**
 * @brief A transfer through dispatch that leaves no host frame (a computed
 * jump, a tail call, a jump to code outside the function's known targets),
 * as a statement inside a lifted function: `RL_JUMP(target, site);`, where
 * site is the guest address of the transferring instruction. The hot path is
 * the CPU layer's rl_jump_find and a tail call. On a miss the site goes to
 * c->pend.pc (unused while pend.kind is RL_PEND_NONE) and the CPU layer's
 * rl_dispatch_jump_miss runs in place, so the stop report names the site
 * while the hot path carries no constant.
 */
#define RL_JUMP(target, site)                                                                           \
    do {                                                                                                \
        rl_fn rl_j_ = rl_jump_find(c, (target));                                                        \
        if (RL_UNLIKELY(!rl_j_)) {                                                                      \
            c->pend.pc = (site);                                                                        \
            RL_MUSTTAIL return rl_dispatch_jump_miss(c, mem);                                           \
        }                                                                                               \
        RL_MUSTTAIL return rl_j_(c, mem);                                                               \
    } while (0)
/** @brief Pages of lifted code written since the start (docs/abi.md section 6.1): while zero, no entry guard looks further. */
RL_RUNTIME_API extern uint32_t rl_code_rewritten;
/** @brief Whether every page of guest [lo, hi) still holds the bytes the build lifted. */
RL_RUNTIME_API int rl_code_pristine(uint64_t lo, uint64_t hi);
/**
 * @brief A lifted function with guest bytes [lo, hi) of which a page was written: gives back the lifted code of the
 * pages whose bytes are the lifted ones again (rl_cw_try_restore); when one still differs, ends the lifted code of
 * every page of the range, so the function runs through the engine whole, and returns 1; else 0.
 */
RL_RUNTIME_API int rl_code_rewrite(uint64_t lo, uint64_t hi);
/** @brief The CPU layer's entry into the run-time code engine at c->pc, with the lifted signature. */
RL_RUNTIME_API uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem);
/**
 * @brief The entry guard of a lifted function with guest bytes [lo, hi), entered at at (docs/abi.md section 6.1): once
 * any page of lifted code was written, a function whose bytes are no longer the lifted ones runs through the engine.
 */
#define RL_ENTRY_GUARD(at, lo, hi)                                                                                       \
    do {                                                                                                               \
        if (RL_UNLIKELY(__atomic_load_n(&rl_code_rewritten, __ATOMIC_RELAXED)) && !rl_code_pristine((lo), (hi)) &&    \
            rl_code_rewrite((lo), (hi))) {                                                                             \
            c->pc = (at);                                                                                                \
            RL_MUSTTAIL return rl_rtcode_enter(c, mem);                                                                \
        }                                                                                                              \
    } while (0)
/** @brief How many instructions ran in code emitted with counting (the cold copy); see rl_count_insn. */
RL_RUNTIME_API extern uint64_t rl_counted_insns;
/** @brief Counts one instruction run, for code emitted with Options::count_insns. */
#define rl_count_insn() ((void)__atomic_fetch_add(&rl_counted_insns, 1, __ATOMIC_RELAXED))
/** @brief The host stack lifted code of one host entry may take for host calls in trampoline mode (docs/abi.md section 5.5). */
#define RL_HOST_CALL_BYTES (1u << 20)
/** @brief The host stack a nested host entry gives lifted code at least, however deep its outer entry was. */
#define RL_HOST_CALL_MIN (64u << 10)
/**
 * @brief The host floor of a host entry whose frame is at sp, inside an entry whose floor is outer (0 for none): lifted
 * code that makes host calls starts again from the entry (a redirect to its own address) once its frame is below it.
 * It is RL_HOST_CALL_BYTES below sp, but no lower than the outer floor, and at least RL_HOST_CALL_MIN below sp, so the
 * entry's first function never finds itself too deep.
 */
static inline uint64_t rl_host_floor(uint64_t outer, uint64_t sp)
{
    uint64_t f = sp > RL_HOST_CALL_BYTES ? sp - RL_HOST_CALL_BYTES : 0;
    if (outer > f)
        f = outer;
    if (sp < RL_HOST_CALL_MIN)
        return 0;
    if (f > sp - RL_HOST_CALL_MIN)
        f = sp - RL_HOST_CALL_MIN;
    return f;
}
/** @brief The host stack address of the calling function's frame. */
#define RL_HOST_SP() ((uint64_t)(uintptr_t)__builtin_frame_address(0))
/**
 * @brief The host return address of the calling function, or 0 where the target has no
 * such address (WebAssembly: a call site is a guest address, never a host code address).
 */
#if defined(__wasm__)
#define RL_HOST_RETURN_ADDRESS() ((uintptr_t)0)
#else
#define RL_HOST_RETURN_ADDRESS() ((uintptr_t)__builtin_return_address(0))
#endif
/** @brief The value RL_CALL leaves in c->pend.code for the jump miss path. */
#define RL_CALL_MARK 0x43414c4cu
/**
 * @brief RL_JUMP for a call in trampoline mode (docs/abi.md section 5.5): the same lookup and
 * tail call, and a miss is reported as a call (c->pend.code is RL_CALL_MARK for the miss path).
 */
#define RL_CALL(target, site)                                                                           \
    do {                                                                                                \
        rl_fn rl_j_ = rl_jump_find(c, (target));                                                        \
        if (RL_UNLIKELY(!rl_j_)) {                                                                      \
            c->pend.pc = (site);                                                                        \
            c->pend.code = RL_CALL_MARK;                                                                \
            RL_MUSTTAIL return rl_dispatch_jump_miss(c, mem);                                           \
        }                                                                                               \
        RL_MUSTTAIL return rl_j_(c, mem);                                                               \
    } while (0)
/** @brief Marks the likely branch of a return check. */
#define RL_LIKELY(x) __builtin_expect(!!(x), 1)
/** @brief Compiler-only barrier at the back edge of a loop whose exit depends on a guest load. */
#define RL_LOOP_FENCE() __atomic_signal_fence(__ATOMIC_SEQ_CST)

/** @brief Called from a landing-pad dispatch whose switch has no case for pend.pc. Reports and stops. */
RL_RUNTIME_API _Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn_guest_addr);

/** @brief Flags of a unit function entry (rl_fn_entry.flags). */
enum rl_fn_flags {
    /** @brief The function may return RL_PENDING; callers need a pending check. */
    RL_FN_MAY_UNWIND = 1u << 0,
    /** @brief The function has a landing-pad dispatch. */
    RL_FN_LANDING_PADS = 1u << 1,
    /** @brief The entry is not a function start (indirect jump target, hot-loaded fragment). */
    RL_FN_FRAGMENT = 1u << 2,
    /** @brief The entry is a host override of a guest symbol and replaces any lifted entry. */
    RL_FN_OVERRIDE = 1u << 3,
    /** @brief The entry fills every empty slot of [guest_addr, guest_addr + guest_size) with fn, rather than the one at guest_addr (a run of instructions of one enter-anywhere piece). */
    RL_FN_RANGE = 1u << 4,
    /** @brief With RL_FN_OVERRIDE: the override is lifted code of the build (a bundled mod's switch), not host code, so a CPU layer's host wrap (rl_dispatch_set_host_wrap) leaves it out. */
    RL_FN_LIFTED = 1u << 5
};

/** @brief One function a unit provides. */
typedef struct rl_fn_entry {
    /** @brief Guest entry address. */
    uint64_t guest_addr;
    /** @brief Guest bytes covered by this function (its lifted extent), for crash mapping. */
    uint32_t guest_size;
    /** @brief enum rl_fn_flags. */
    uint32_t flags;
    /** @brief Host function. */
    rl_fn fn;
} rl_fn_entry;

/** @brief Host code address to guest address map entry, sorted by host_off. */
typedef struct rl_line_entry {
    /** @brief Offset of the host instruction from the unit's code base. */
    uint32_t host_off;
    /** @brief Guest address of the guest instruction it was lifted from. */
    uint64_t guest_addr;
} rl_line_entry;

/** @brief rl_fn_map.version of this contract. */
#define RL_FN_MAP_VERSION 2u

/**
 * @brief One host function in a function map: its guest range, the guest
 * function it belongs to, host code and names. A split function has an entry
 * per piece, each over the guest range the piece holds; its stub has an
 * entry with guest_size 0.
 */
typedef struct rl_fn_info {
    /** @brief First guest address the host function covers. */
    uint64_t guest_addr;
    /** @brief Guest entry address of the guest function (guest_addr for a function that is not split). */
    uint64_t fn_addr;
    /** @brief Guest bytes it covers; [guest_addr, guest_addr + guest_size). */
    uint32_t guest_size;
    /** @brief enum rl_fn_flags, as in the function's rl_fn_entry. */
    uint32_t flags;
    /** @brief Host function. */
    rl_fn fn;
    /** @brief Host symbol of fn: the C identifier the emitter gave it. */
    const char *host_sym;
    /** @brief Readable guest name (the demangled guest symbol), or NULL to print host_sym. */
    const char *guest_name;
} rl_fn_info;

/**
 * @brief The function map of one shard: guest address ranges to function
 * names and host symbols, for crash reports and backtraces (docs/abi.md
 * section 11).
 */
typedef struct rl_fn_map {
    /** @brief RL_FN_MAP_VERSION. */
    uint32_t version;
    /** @brief Number of entries in fns. */
    uint32_t count;
    /** @brief Functions, sorted by guest_addr, ranges not overlapping. */
    const rl_fn_info *fns;
    /** @brief Guest module the functions belong to. */
    const char *module;
    /** @brief Shard name for reports. */
    const char *shard;
    /** @brief Guest load address of the module, for module+offset in reports. */
    uint64_t module_base;
    /** @brief Start of the host section that holds only lifted functions (RL_TEXT_LO), or NULL when unknown. */
    const void *text_lo;
    /** @brief End of that section (RL_TEXT_HI), or NULL. */
    const void *text_hi;
} rl_fn_map;

/**
 * @brief Places a lifted function in the section that holds only lifted
 * functions, so a host pc in [RL_TEXT_LO, RL_TEXT_HI) is lifted code and
 * belongs to the nearest function start below it.
 */
#if defined(RL_COLD_TEXT) && defined(__ELF__) && defined(__x86_64__)
#define RL_TEXT_SECTION "relift_cold"
#elif defined(_WIN32)
#define RL_TEXT_SECTION "relift$m"
#elif defined(__APPLE__)
#define RL_TEXT_SECTION "__TEXT,__relift_text,regular,pure_instructions"
#else
#define RL_TEXT_SECTION "relift_text"
#endif
/** @brief Attribute for a lifted function: `RL_TEXT RL_LIFTED(F) { ... }`. */
#define RL_TEXT __attribute__((section(RL_TEXT_SECTION)))

/**
 * @brief Declares the bounds of the lifted-code section in a translation
 * unit that names RL_TEXT_LO and RL_TEXT_HI. On Windows, exactly one
 * translation unit per image also expands RL_TEXT_BOUNDS_DEFINE().
 */
#if defined(__wasm__)
#define RL_TEXT_BOUNDS_DECLARE()
#define RL_TEXT_BOUNDS_DEFINE()
#define RL_TEXT_LO NULL
#define RL_TEXT_HI NULL
#elif defined(RL_COLD_TEXT) && defined(__ELF__) && defined(__x86_64__)
#define RL_TEXT_BOUNDS_DECLARE()                                                                        \
    extern const char __start_relift_cold[] __attribute__((visibility("hidden")));                     \
    extern const char __stop_relift_cold[] __attribute__((visibility("hidden")))
#define RL_TEXT_BOUNDS_DEFINE()
#define RL_TEXT_LO ((const void *)__start_relift_cold)
#define RL_TEXT_HI ((const void *)__stop_relift_cold)
#elif defined(_WIN32)
#define RL_TEXT_BOUNDS_DECLARE() void rl_text_lo_mark(void); void rl_text_hi_mark(void)
#define RL_TEXT_BOUNDS_DEFINE()                                                                         \
    __attribute__((section("relift$a"), used)) void rl_text_lo_mark(void) {}                            \
    __attribute__((section("relift$z"), used)) void rl_text_hi_mark(void) {}
#define RL_TEXT_LO ((const void *)rl_text_lo_mark)
#define RL_TEXT_HI ((const void *)rl_text_hi_mark)
#elif defined(__APPLE__)
#define RL_TEXT_BOUNDS_DECLARE()                                                                        \
    extern const char rl_text_lo_sym[] __asm("section$start$__TEXT$__relift_text");                     \
    extern const char rl_text_hi_sym[] __asm("section$end$__TEXT$__relift_text")
#define RL_TEXT_BOUNDS_DEFINE()
#define RL_TEXT_LO ((const void *)rl_text_lo_sym)
#define RL_TEXT_HI ((const void *)rl_text_hi_sym)
#else
#define RL_TEXT_BOUNDS_DECLARE()                                                                        \
    extern const char __start_relift_text[] __attribute__((visibility("hidden")));                     \
    extern const char __stop_relift_text[] __attribute__((visibility("hidden")))
#define RL_TEXT_BOUNDS_DEFINE()
#define RL_TEXT_LO ((const void *)__start_relift_text)
#define RL_TEXT_HI ((const void *)__stop_relift_text)
#endif

/** @brief Size in bytes of rl_unit.image_id. */
#define RL_IMAGE_ID_BYTES 32u

/**
 * @brief A unit: the registration record of statically linked lifted code or
 * of one hot-loaded library.
 */
typedef struct rl_unit {
    /** @brief RL_ABI_VERSION the unit was built against. */
    uint32_t abi_version;
    /** @brief sizeof(rl_ctx) the unit was built against. */
    uint32_t ctx_size;
    /** @brief Identity of the guest image set (modules and game.lock) the unit was lifted from. */
    uint8_t image_id[RL_IMAGE_ID_BYTES];
    /** @brief Number of entries in fns. */
    uint32_t fn_count;
    /** @brief Number of entries in lines; 0 when the map is a side file. */
    uint32_t line_count;
    /** @brief Functions, sorted by guest_addr. */
    const rl_fn_entry *fns;
    /** @brief Host-to-guest line map, or NULL. */
    const rl_line_entry *lines;
    /** @brief Host address that rl_line_entry.host_off is relative to. */
    const void *code_base;
    /** @brief Unit name for reports. */
    const char *name;
    /** @brief Number of entries in maps. */
    uint32_t map_count;
    /** @brief Function maps of the unit's shards (crash reports), or NULL. */
    const rl_fn_map *const *maps;
    /** @brief enum rl_unit_flags. */
    uint32_t flags;
    /** @brief Number of entries in pads. */
    uint32_t pad_count;
    /**
     * @brief Pad entries, sorted by guest_addr: at a landing pad whose dispatch slot is the CPU layer's pad entry
     * (rl_pad_resume), the lifted function that runs the guest code from the pad with the registers in the context
     * (a cold piece whose entry switch has the pad). Not dispatch slots: rl_unwind_entry enters them for an unwind
     * that no host frame takes (docs/abi.md section 7), or NULL.
     */
    const rl_fn_entry *pads;
} rl_unit;

/**
 * @brief What a unit's code is, for the checks at registration (rl_unit.flags). A guest that declares write marks
 * (rl_guest_desc.write_marks) refuses a unit with neither flag: lifted code emitted without marks, or before units said
 * so, would write guest memory unseen by the layers that read the marks.
 */
enum rl_unit_flags {
    /** @brief Lifted code whose guest stores set write marks (relift_emit::Options::write_marks). */
    RL_UNIT_WRITE_MARKS = 1u << 0,
    /** @brief Host code the runtime registers itself (overrides, thunks, callbacks): its writes mark as runtime writes do. */
    RL_UNIT_HOST = 1u << 1
};

/** @brief The class of one dispatch slot in an rl_code_map. */
enum rl_code_class {
    /** @brief No instruction (padding or data in an executable page): dispatch there stops the program. */
    RL_CODE_TRAP = 0,
    /** @brief An entry of the module's hot unit. */
    RL_CODE_HOT = 1,
    /** @brief An instruction only the module's cold unit enters. */
    RL_CODE_COLD = 2
};

/** @brief Dispatch slots per page of an rl_code_map. */
#define RL_CODE_PAGE_SLOTS 1024u
/** @brief Bytes of one page pattern: two bits per slot. */
#define RL_CODE_PAGE_BYTES (RL_CODE_PAGE_SLOTS / 4u)
/** @brief rl_code_map.version of this contract. */
#define RL_CODE_MAP_VERSION 1u

/**
 * @brief The class of every dispatch slot of a module's executable pages
 * (docs/abi.md section 5.1): with it the dispatch table over those pages has
 * no empty slot. Slot k of a page is bits 2 * (k % 4) and up of byte k / 4 of
 * its pattern, an enum rl_code_class.
 */
typedef struct rl_code_map {
    /** @brief RL_CODE_MAP_VERSION. */
    uint32_t version;
    /** @brief Number of pages. */
    uint32_t page_count;
    /** @brief Number of patterns. */
    uint32_t pattern_count;
    /** @brief Guest address of the first slot of the first page. */
    uint64_t lo;
    /** @brief Per page, the index of its pattern in patterns. */
    const uint32_t *pages;
    /** @brief The page patterns, RL_CODE_PAGE_BYTES each. */
    const uint8_t *patterns;
    /** @brief The module's hot unit: an entry at every RL_CODE_HOT slot. */
    const rl_unit *hot;
    /** @brief The module's cold unit: an entry at every RL_CODE_COLD slot. */
    const rl_unit *cold;
    /** @brief Module name for reports. */
    const char *module;
} rl_code_map;

/** @brief Name of the function a hot-loaded library exports: `RL_UNIT_EXPORT const rl_unit *relift_unit(void)`. */
#define RL_UNIT_SYMBOL "relift_unit"
/** @brief Type of the exported RL_UNIT_SYMBOL function. */
typedef const rl_unit *rl_unit_fn(void);

/** @brief Dev protocol frame magic, "RLDV" little-endian. */
#define RL_DEV_MAGIC 0x56444C52u
/**
 * @brief Environment variable with the dev socket path.
 *
 * The path must fit sockaddr_un.sun_path (108 bytes on Linux, 104 on macOS,
 * including the NUL). relift picks a short path; the runtime reports a longer one
 * as a dev path failure.
 */
#define RL_DEV_SOCKET_ENV "RELIFT_DEV_SOCKET"

/** @brief Dev protocol message kinds. */
enum rl_dev_kind {
    /** @brief Runtime to relift, once per connection: payload rl_dev_hello. */
    RL_DEV_HELLO = 1,
    /** @brief relift to runtime: payload rl_dev_reply, no path. */
    RL_DEV_HELLO_REPLY = 2,
    /** @brief Runtime to relift: payload rl_dev_lift_req. */
    RL_DEV_LIFT = 3,
    /** @brief relift to runtime: payload rl_dev_reply, then path_len bytes of library path, then msg_len bytes of text. */
    RL_DEV_LIFT_REPLY = 4
};

/** @brief Why the runtime asks for code (rl_dev_lift_req.reason). */
enum rl_miss_reason {
    /** @brief Indirect call to an address with no entry. */
    RL_MISS_CALL = 1,
    /** @brief Indirect jump or tail call to an address with no entry. */
    RL_MISS_JUMP = 2,
    /** @brief Thread entry or runtime callback into guest code. */
    RL_MISS_ENTRY = 3,
    /** @brief A landing pad with no case in its function's dispatch. */
    RL_MISS_RESUME = 4
};

/** @brief Values of rl_dev_reply.status. */
enum rl_dev_status {
    /** @brief Success. */
    RL_DEV_OK = 0,
    /** @brief relift failed for a reason not listed here; msg has the text. */
    RL_DEV_ERR_INTERNAL = 1,
    /** @brief relift refused the hello (image id or ABI version differs from the project's). */
    RL_DEV_ERR_HELLO = 2,
    /** @brief The lift or the compile of the library failed; msg has the compiler output. */
    RL_DEV_ERR_COMPILE = 3
};

/**
 * @brief Process exit status (EX_SOFTWARE) for an unrecoverable runtime failure.
 * Also used when a shipped build misses code or the dev path fails (no socket,
 * path too long, refused hello, failed compile, or a failed registration check).
 */
#define RL_EXIT_SOFTWARE 70

/**
 * @brief Process exit status when a lifted function wrote its own code while it ran (docs/abi.md section 6.1): the
 * stop report names it, a dev run has recorded it, and the next build runs it as code written at run time.
 */
#define RL_EXIT_SELF_WRITE 76

/** @brief Header of every dev protocol frame; payload_len bytes follow. */
typedef struct rl_dev_hdr {
    /** @brief RL_DEV_MAGIC. */
    uint32_t magic;
    /** @brief enum rl_dev_kind. */
    uint16_t kind;
    /** @brief Reserved, zero. */
    uint16_t reserved;
    /** @brief Request sequence number; a reply carries the request's. */
    uint32_t seq;
    /** @brief Payload bytes after this header. */
    uint32_t payload_len;
} rl_dev_hdr;

/** @brief RL_DEV_HELLO payload. */
typedef struct rl_dev_hello {
    /** @brief RL_ABI_VERSION of the runtime. */
    uint32_t abi_version;
    /** @brief Host page size. */
    uint32_t host_page;
    /** @brief Image set identity; relift refuses a different one. */
    uint8_t image_id[RL_IMAGE_ID_BYTES];
    /** @brief Host process id, for relift's logs. */
    uint64_t pid;
} rl_dev_hello;

/** @brief RL_DEV_LIFT payload. */
typedef struct rl_dev_lift_req {
    /** @brief Guest address that missed. */
    uint64_t target;
    /** @brief Guest address of the instruction that branched there. Best effort: 0 when unknown, and lost after a tail call. */
    uint64_t site;
    /** @brief Guest thread id. */
    uint64_t thread_id;
    /**
     * @brief enum rl_miss_reason. Best effort: the runtime only knows the
     * target at a miss, so it cannot tell an indirect call from an indirect
     * jump and may report RL_MISS_CALL for both. relift must not depend on it.
     */
    uint32_t reason;
    /** @brief Floating-point control value the thread runs with, as the CPU layer defines it (docs/abi.md section 6). */
    uint32_t fp_mode;
} rl_dev_lift_req;

/** @brief RL_DEV_HELLO_REPLY and RL_DEV_LIFT_REPLY payload head. */
typedef struct rl_dev_reply {
    /** @brief enum rl_dev_status; 0 on success, otherwise msg holds the text. */
    int32_t status;
    /** @brief Bytes of the UTF-8 absolute path to the shared library (no NUL). */
    uint32_t path_len;
    /** @brief Bytes of the UTF-8 message (no NUL). */
    uint32_t msg_len;
    /** @brief Reserved, zero. */
    uint32_t reserved;
} rl_dev_reply;

_Static_assert(sizeof(rl_fn_entry) == 24, "rl_fn_entry size");
_Static_assert(sizeof(rl_fn_info) == (sizeof(void *) == 4 ? 40 : 48), "rl_fn_info size");
_Static_assert(sizeof(rl_fn_map) == (sizeof(void *) == 4 ? 40 : 56), "rl_fn_map size");
_Static_assert(sizeof(rl_dev_hdr) == 16, "rl_dev_hdr size");
_Static_assert(sizeof(rl_dev_hello) == 48, "rl_dev_hello size");
_Static_assert(sizeof(rl_dev_lift_req) == 32, "rl_dev_lift_req size");
_Static_assert(sizeof(rl_dev_reply) == 16, "rl_dev_reply size");

#endif
