/**
 * @file relift/wasm/abi.h
 * @brief Runtime ABI contract between relift-emitted C for WebAssembly modules
 * and the runtime: the register window, linear memory, globals, tables,
 * traps and the exact floating-point helpers (.work/design/022-wasm-guest.md).
 *
 * A guest address is a module byte offset. A defined direct call passes
 * 64-bit value bits as C arguments and returns status and results by value.
 * Imports and table calls exchange values through c->fp, which advances to
 * the callee's first argument. Split functions also use that window across
 * pieces. i32 and f32 values are kept zero-extended.
 */
#ifndef RELIFT_WASM_ABI_H
#define RELIFT_WASM_ABI_H

#include <relift/abi_core.h>

/** @brief The entries lifted code calls by their plain names are this CPU layer's own symbols, so layers of
 * several CPU families link into one program. */
#define rl_dispatch_miss rl_wasm_dispatch_miss
#define rl_dispatch_jump_miss rl_wasm_dispatch_jump_miss
#define rl_undefined rl_wasm_undefined

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Trap codes, as rl_ctx.trap records them. */
enum rl_wasm_trap_code {
    RL_WASM_TRAP_NONE = 0,
    RL_WASM_TRAP_UNREACHABLE = 1,
    RL_WASM_TRAP_MEMORY = 2,
    RL_WASM_TRAP_DIV_ZERO = 3,
    RL_WASM_TRAP_INT_OVERFLOW = 4,
    RL_WASM_TRAP_INVALID_CONV = 5,
    RL_WASM_TRAP_UNDEFINED_ELEMENT = 6,
    RL_WASM_TRAP_UNINITIALIZED_ELEMENT = 7,
    RL_WASM_TRAP_SIGNATURE = 8,
    RL_WASM_TRAP_STACK = 9,
    RL_WASM_TRAP_TABLE = 10,
    RL_WASM_TRAP_UNSUPPORTED = 11,
    RL_WASM_TRAP_UNALIGNED = 12,
    RL_WASM_TRAP_UNSHARED = 13,
    RL_WASM_TRAP_EXCEPTION = 14,
    RL_WASM_TRAP_EXIT = 100,
};

/** @brief One table element: a function, its type's identity and its frame size in slots; fn NULL for null. */
typedef struct rl_wasm_elem {
    rl_fn fn;
    uint64_t type;
    uint64_t frame;
    uint64_t value;
} rl_wasm_elem;

/** @brief A table. */
typedef struct rl_wasm_table {
    rl_wasm_elem *e;
    uint32_t size;
    uint32_t max;
} rl_wasm_table;

/** @brief Guest thread context. */
struct rl_ctx {
    /** @brief The current function's frame: its locals, then its operand stack. */
    uint64_t *fp;
    /** @brief Linear memory size in bytes. */
    uint64_t mem_size;
    /** @brief Globals, imported first. */
    uint64_t *g;
    /** @brief Target of the current computed transfer. */
    uint64_t pc;
    /** @brief The value stack's end: no frame may reach past it. */
    uint64_t *fp_hi;
    /** @brief Calls in progress, and the most allowed. */
    uint32_t depth, depth_max;
    /** @brief The trap that stopped the guest (rl_wasm_trap_code) and its module offset. */
    uint32_t trap, exit_code;
    uint64_t trap_pc;
    /** @brief The tables. */
    rl_wasm_table *tables;
    /** @brief The memory's largest size in bytes (the reservation). */
    uint64_t mem_max;
    /** @brief The module's description (struct rl_wasm_module, runtime/cpus/wasm/wasm.h). */
    const struct rl_wasm_module *mod;
    /** @brief A shared memory's state, which every thread's context points at; NULL for an unshared one. */
    struct rl_wasm_shared *shared;
    /** @brief Per passive data segment: 1 once dropped (data.drop, or every active segment after instantiation). */
    uint8_t *dropped;
    /** @brief Per element segment: 1 once dropped (elem.drop, or every active and declared segment after instantiation). */
    uint8_t *elem_dropped;
    /** @brief The core's block. */
    rl_pending pend;
    struct rl_thread *thread;
    rl_fn *disp_table;
    uint64_t disp_lo;
    uint64_t disp_count;
    void *host;
};

/** @brief Linear memory accessors: little endian at mem plus the effective address. */
static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[a]; }
static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a) { uint16_t v; memcpy(&v, mem + a, 2); return v; }
static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a) { uint64_t v; memcpy(&v, mem + a, 8); return v; }
static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a) { rl_u128 v; memcpy(&v, mem + a, 16); return v; }
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }
static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v) { memcpy(mem + a, &v, 2); }
static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v) { memcpy(mem + a, &v, 4); }
static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v) { memcpy(mem + a, &v, 8); }
static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v) { memcpy(mem + a, &v, 16); }

/** @brief A shared memory: its size, which any thread may grow, and the lock of growing. */
struct rl_wasm_shared {
    uint64_t size;
    void *lock;
};

/** @brief The memory size in bytes as every thread sees it now. */
static inline uint64_t rl_wasm_size(const rl_ctx *c)
{
    return c->shared ? __atomic_load_n(&c->shared->size, __ATOMIC_ACQUIRE) : c->mem_size;
}

/** @brief The bytes of passive data segment k that memory.init may read: none once it was dropped. */
RL_RUNTIME_API uint64_t rl_wasm_seg_len(const rl_ctx *c, uint64_t k);
/** @brief memory.init after the lifted code checked both ranges: n bytes of segment k from s to memory at d. */
RL_RUNTIME_API void rl_wasm_init_seg(rl_ctx *c, uint8_t *mem, uint64_t k, uint64_t d, uint64_t s, uint64_t n);

/** @brief The items of element segment k that table.init may read: none once it was dropped. */
RL_RUNTIME_API uint64_t rl_wasm_elem_len(const rl_ctx *c, uint64_t k);
/** @brief table.init after the lifted code checked both ranges: n items of segment k from s into table t at d. */
RL_RUNTIME_API uint32_t rl_wasm_table_grow(rl_ctx *c, uint64_t t, uint64_t v, uint32_t n, uint64_t external);
RL_RUNTIME_API void rl_wasm_table_set(rl_ctx *c, uint64_t t, uint64_t i, uint64_t v, uint64_t external);
RL_RUNTIME_API void rl_wasm_table_init(rl_ctx *c, uint64_t t, uint64_t k, uint64_t d, uint64_t s, uint64_t n);
/** @brief table.copy after the lifted code checked both ranges: n elements of table st from s to table dt at d. */
RL_RUNTIME_API void rl_wasm_table_copy(rl_ctx *c, uint64_t dt, uint64_t st, uint64_t d, uint64_t s, uint64_t n);
RL_RUNTIME_API void rl_wasm_table_fill(rl_ctx *c, uint64_t t, uint64_t d, uint64_t v, uint64_t n, uint64_t external);

/** @brief Selectors of the atomic helpers below, as relift-emit names them. */
#define RL_ORD_PLAIN 0
#define RL_ORD_SC 1
#define RL_AT_ADD 0
#define RL_AT_CLR 1
#define RL_AT_EOR 2
#define RL_AT_SET 3
#define RL_AT_SMAX 4
#define RL_AT_SMIN 5
#define RL_AT_UMAX 6
#define RL_AT_UMIN 7
#define RL_AT_SWP 8

/** @brief Wasm atomic load and store: sequentially consistent, at a naturally aligned address the lifted code checked. */
static inline uint64_t rl_ldar(const uint8_t *mem, uint64_t a, unsigned size)
{
    const void *p = mem + a;
    switch (size) {
    case 1: return __atomic_load_n((const uint8_t *)p, __ATOMIC_SEQ_CST);
    case 2: return __atomic_load_n((const uint16_t *)p, __ATOMIC_SEQ_CST);
    case 4: return __atomic_load_n((const uint32_t *)p, __ATOMIC_SEQ_CST);
    default: return __atomic_load_n((const uint64_t *)p, __ATOMIC_SEQ_CST);
    }
}
static inline uint64_t rl_ldapr(const uint8_t *mem, uint64_t a, unsigned size) { return rl_ldar(mem, a, size); }
static inline void rl_stlr(uint8_t *mem, uint64_t a, unsigned size, uint64_t v)
{
    void *p = mem + a;
    switch (size) {
    case 1: __atomic_store_n((uint8_t *)p, (uint8_t)v, __ATOMIC_SEQ_CST); break;
    case 2: __atomic_store_n((uint16_t *)p, (uint16_t)v, __ATOMIC_SEQ_CST); break;
    case 4: __atomic_store_n((uint32_t *)p, (uint32_t)v, __ATOMIC_SEQ_CST); break;
    default: __atomic_store_n((uint64_t *)p, v, __ATOMIC_SEQ_CST); break;
    }
}
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static inline void rl_dmb_ld(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
static inline void rl_dmb_st(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }

#define RL_WASM_RMW_(bits, T)                                                                                          \
    static inline T rl_wasm_rmw##bits##_(T *p, int op, T v)                                                            \
    {                                                                                                                  \
        switch (op) {                                                                                                  \
        case RL_AT_ADD: return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);                                             \
        case RL_AT_CLR: return __atomic_fetch_and(p, (T)~v, __ATOMIC_SEQ_CST);                                         \
        case RL_AT_EOR: return __atomic_fetch_xor(p, v, __ATOMIC_SEQ_CST);                                             \
        case RL_AT_SET: return __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST);                                              \
        default: return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);                                                   \
        }                                                                                                              \
    }
RL_WASM_RMW_(8, uint8_t)
RL_WASM_RMW_(16, uint16_t)
RL_WASM_RMW_(32, uint32_t)
RL_WASM_RMW_(64, uint64_t)
#undef RL_WASM_RMW_

/** @brief Wasm atomic read-modify-write (op RL_AT_ADD, CLR, EOR, SET or SWP): returns the old value, zero-extended. */
static inline uint64_t rl_atomic(uint8_t *mem, uint64_t a, unsigned size, int op, uint64_t v, int ord)
{
    (void)ord;
    void *p = mem + a;
    switch (size) {
    case 1: return rl_wasm_rmw8_((uint8_t *)p, op, (uint8_t)v);
    case 2: return rl_wasm_rmw16_((uint16_t *)p, op, (uint16_t)v);
    case 4: return rl_wasm_rmw32_((uint32_t *)p, op, (uint32_t)v);
    default: return rl_wasm_rmw64_((uint64_t *)p, op, v);
    }
}

/** @brief Wasm atomic compare-exchange: stores v when memory holds expected; returns the old value, zero-extended. */
static inline uint64_t rl_cas(uint8_t *mem, uint64_t a, unsigned size, uint64_t expected, uint64_t v, int ord)
{
    (void)ord;
    void *p = mem + a;
    const int o = __ATOMIC_SEQ_CST;
    switch (size) {
    case 1: { uint8_t x = (uint8_t)expected; __atomic_compare_exchange_n((uint8_t *)p, &x, (uint8_t)v, 0, o, o); return x; }
    case 2: { uint16_t x = (uint16_t)expected; __atomic_compare_exchange_n((uint16_t *)p, &x, (uint16_t)v, 0, o, o); return x; }
    case 4: { uint32_t x = (uint32_t)expected; __atomic_compare_exchange_n((uint32_t *)p, &x, (uint32_t)v, 0, o, o); return x; }
    default: __atomic_compare_exchange_n((uint64_t *)p, &expected, v, 0, o, o); return expected;
    }
}

/**
 * @brief memory.atomic.wait32/64 (size 4 or 8) on a shared memory: 1 when the value at a is not expected, else blocks
 * until a notify of a wakes it (0) or timeout nanoseconds pass (2; a negative timeout never passes).
 */
RL_RUNTIME_API uint32_t rl_wasm_wait(rl_ctx *c, uint8_t *mem, uint64_t a, uint64_t expected, uint64_t timeout, uint64_t size);
/** @brief memory.atomic.notify: wakes up to count waiters on a; returns how many it woke. */
RL_RUNTIME_API uint32_t rl_wasm_notify(rl_ctx *c, uint8_t *mem, uint64_t a, uint32_t count);

/** @brief Records trap code at module offset pc and returns RL_PENDING: every lifted caller returns it upward. */
RL_RUNTIME_API int rl_wasm_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc);
/** @brief memory.grow by delta pages: the old size in pages, or 0xFFFFFFFF when it cannot grow. */
RL_RUNTIME_API uint32_t rl_wasm_grow(rl_ctx *c, uint8_t *mem, uint64_t size, uint32_t delta);

/** @brief No computed transfer leaves a function's own instructions, so a lookup always misses. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return 0;
}
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_dispatch_miss;
}
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

static inline float rl_wasm_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline double rl_wasm_d(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static inline uint32_t rl_wasm_fb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline uint64_t rl_wasm_db(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }

/**
 * @brief Quiet NaNs in arithmetic results, never in bit moves. A folded
 * operation or a library rounding function may leave a NaN signaling.
 */
#if defined(__clang__)
static inline uint32_t rl_wasm_fq(float f) { return rl_wasm_fb(__builtin_canonicalizef(f)); }
static inline uint64_t rl_wasm_dq(double d) { return rl_wasm_db(__builtin_canonicalize(d)); }
#else
static inline uint32_t rl_wasm_fq(float f) { return rl_wasm_fb(f) | (f != f ? UINT32_C(0x00400000) : 0); }
static inline uint64_t rl_wasm_dq(double d) { return rl_wasm_db(d) | (d != d ? UINT64_C(0x0008000000000000) : 0); }
#endif

/** @brief Wasm min and max: a NaN operand gives a NaN (an arithmetic one), and -0 is below +0. */
static inline uint32_t rl_wasm_f32_min(uint32_t a, uint32_t b)
{
    float x = rl_wasm_f(a), y = rl_wasm_f(b);
    if (x != x || y != y)
        return rl_wasm_fq(x + y);
    if (x == y)
        return a | b;
    return x < y ? a : b;
}
static inline uint32_t rl_wasm_f32_max(uint32_t a, uint32_t b)
{
    float x = rl_wasm_f(a), y = rl_wasm_f(b);
    if (x != x || y != y)
        return rl_wasm_fq(x + y);
    if (x == y)
        return a & b;
    return x > y ? a : b;
}
static inline uint64_t rl_wasm_f64_min(uint64_t a, uint64_t b)
{
    double x = rl_wasm_d(a), y = rl_wasm_d(b);
    if (x != x || y != y)
        return rl_wasm_dq(x + y);
    if (x == y)
        return a | b;
    return x < y ? a : b;
}
static inline uint64_t rl_wasm_f64_max(uint64_t a, uint64_t b)
{
    double x = rl_wasm_d(a), y = rl_wasm_d(b);
    if (x != x || y != y)
        return rl_wasm_dq(x + y);
    if (x == y)
        return a & b;
    return x > y ? a : b;
}

/**
 * @brief The hardware operation itself quiets NaNs. Strict exceptions keep
 * Clang from replacing x * 1 or x - 0 with a move; force inlining because
 * the caller does not otherwise use strict FP. Other targets quiet explicitly.
 */
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
#define RL_WASM_BIN(name, op, type, unpack, pack, quiet)                                                              \
    static inline __attribute__((always_inline)) type name(type a, type b)                                            \
    {                                                                                                                 \
        _Pragma("clang fp exceptions(strict)")                                                                        \
        return pack(unpack(a) op unpack(b));                                                                          \
    }
#else
#define RL_WASM_BIN(name, op, type, unpack, pack, quiet)                                                              \
    static inline type name(type a, type b) { return quiet(unpack(a) op unpack(b)); }
#endif
#define RL_WASM_F32_BIN(name, op) RL_WASM_BIN(rl_wasm_f32_##name, op, uint32_t, rl_wasm_f, rl_wasm_fb, rl_wasm_fq)
#define RL_WASM_F64_BIN(name, op) RL_WASM_BIN(rl_wasm_f64_##name, op, uint64_t, rl_wasm_d, rl_wasm_db, rl_wasm_dq)
RL_WASM_F32_BIN(add, +)
RL_WASM_F32_BIN(sub, -)
RL_WASM_F32_BIN(mul, *)
RL_WASM_F32_BIN(div, /)
RL_WASM_F64_BIN(add, +)
RL_WASM_F64_BIN(sub, -)
RL_WASM_F64_BIN(mul, *)
RL_WASM_F64_BIN(div, /)
/** @brief The same operations without strict FP, for results only more arithmetic reads: that quiets a signaling NaN itself. */
#define RL_WASM_LAZY(name, op, type, unpack, pack)                                                                    \
    static inline __attribute__((always_inline)) type name(type a, type b) { return pack(unpack(a) op unpack(b)); }
#define RL_WASM_F32_LAZY(name, op) RL_WASM_LAZY(rl_wasm_lazy_f32_##name, op, uint32_t, rl_wasm_f, rl_wasm_fb)
#define RL_WASM_F64_LAZY(name, op) RL_WASM_LAZY(rl_wasm_lazy_f64_##name, op, uint64_t, rl_wasm_d, rl_wasm_db)
RL_WASM_F32_LAZY(add, +)
RL_WASM_F32_LAZY(sub, -)
RL_WASM_F32_LAZY(mul, *)
RL_WASM_F32_LAZY(div, /)
RL_WASM_F64_LAZY(add, +)
RL_WASM_F64_LAZY(sub, -)
RL_WASM_F64_LAZY(mul, *)
RL_WASM_F64_LAZY(div, /)
#undef RL_WASM_F32_LAZY
#undef RL_WASM_F64_LAZY
#undef RL_WASM_LAZY
#undef RL_WASM_F32_BIN
#undef RL_WASM_F64_BIN
#undef RL_WASM_BIN

#define RL_WASM_F32_CMP(name, op)                                                                                      \
    static inline uint8_t rl_wasm_f32_##name(uint32_t a, uint32_t b) { return rl_wasm_f(a) op rl_wasm_f(b); }
#define RL_WASM_F64_CMP(name, op)                                                                                      \
    static inline uint8_t rl_wasm_f64_##name(uint64_t a, uint64_t b) { return rl_wasm_d(a) op rl_wasm_d(b); }
RL_WASM_F32_CMP(eq, ==)
RL_WASM_F32_CMP(ne, !=)
RL_WASM_F32_CMP(lt, <)
RL_WASM_F32_CMP(gt, >)
RL_WASM_F32_CMP(le, <=)
RL_WASM_F32_CMP(ge, >=)
RL_WASM_F64_CMP(eq, ==)
RL_WASM_F64_CMP(ne, !=)
RL_WASM_F64_CMP(lt, <)
RL_WASM_F64_CMP(gt, >)
RL_WASM_F64_CMP(le, <=)
RL_WASM_F64_CMP(ge, >=)

static inline uint32_t rl_wasm_f32_sqrt(uint32_t a) { return rl_wasm_fq(sqrtf(rl_wasm_f(a))); }
static inline uint64_t rl_wasm_f64_sqrt(uint64_t a) { return rl_wasm_dq(sqrt(rl_wasm_d(a))); }
static inline uint32_t rl_wasm_f32_ceil(uint32_t a) { return rl_wasm_fq(ceilf(rl_wasm_f(a))); }
static inline uint64_t rl_wasm_f64_ceil(uint64_t a) { return rl_wasm_dq(ceil(rl_wasm_d(a))); }
static inline uint32_t rl_wasm_f32_floor(uint32_t a) { return rl_wasm_fq(floorf(rl_wasm_f(a))); }
static inline uint64_t rl_wasm_f64_floor(uint64_t a) { return rl_wasm_dq(floor(rl_wasm_d(a))); }
static inline uint32_t rl_wasm_f32_trunc(uint32_t a) { return rl_wasm_fq(truncf(rl_wasm_f(a))); }
static inline uint64_t rl_wasm_f64_trunc(uint64_t a) { return rl_wasm_dq(trunc(rl_wasm_d(a))); }
static inline uint32_t rl_wasm_f32_nearest(uint32_t a) { return rl_wasm_fq(rintf(rl_wasm_f(a))); }
static inline uint64_t rl_wasm_f64_nearest(uint64_t a) { return rl_wasm_dq(rint(rl_wasm_d(a))); }

/** @brief Saturating float to integer, NaN to 0 (the IR's ToSInt/ToUInt toward zero). */
#define RL_WASM_SAT(name, ft, conv, it, st, lo, hi)                                                                    \
    static inline it rl_wasm_##name(ft bits)                                                                           \
    {                                                                                                                  \
        __typeof__(conv(bits)) x = conv(bits);                                                                         \
        if (x != x)                                                                                                    \
            return 0;                                                                                                  \
        if (x <= (__typeof__(x))(lo))                                                                                  \
            return (it)(lo);                                                                                           \
        if (x >= (__typeof__(x))(hi))                                                                                  \
            return (it)(hi);                                                                                           \
        return (it)(st)x;                                                                                              \
    }
RL_WASM_SAT(f32_s32, uint32_t, rl_wasm_f, uint32_t, int32_t, INT32_MIN, INT32_MAX)
RL_WASM_SAT(f32_u32, uint32_t, rl_wasm_f, uint32_t, uint32_t, 0, UINT32_MAX)
RL_WASM_SAT(f64_s32, uint64_t, rl_wasm_d, uint32_t, int32_t, INT32_MIN, INT32_MAX)
RL_WASM_SAT(f64_u32, uint64_t, rl_wasm_d, uint32_t, uint32_t, 0, UINT32_MAX)
RL_WASM_SAT(f32_s64, uint32_t, rl_wasm_f, uint64_t, int64_t, INT64_MIN, INT64_MAX)
RL_WASM_SAT(f32_u64, uint32_t, rl_wasm_f, uint64_t, uint64_t, 0, UINT64_MAX)
RL_WASM_SAT(f64_s64, uint64_t, rl_wasm_d, uint64_t, int64_t, INT64_MIN, INT64_MAX)
RL_WASM_SAT(f64_u64, uint64_t, rl_wasm_d, uint64_t, uint64_t, 0, UINT64_MAX)

/** @brief Integer to float, round to nearest even (the host conversion). */
static inline uint32_t rl_wasm_s32_f32(uint32_t a) { return rl_wasm_fb((float)(int32_t)a); }
static inline uint32_t rl_wasm_u32_f32(uint32_t a) { return rl_wasm_fb((float)a); }
static inline uint32_t rl_wasm_s64_f32(uint64_t a) { return rl_wasm_fb((float)(int64_t)a); }
static inline uint32_t rl_wasm_u64_f32(uint64_t a) { return rl_wasm_fb((float)a); }
static inline uint64_t rl_wasm_s32_f64(uint32_t a) { return rl_wasm_db((double)(int32_t)a); }
static inline uint64_t rl_wasm_u32_f64(uint32_t a) { return rl_wasm_db((double)a); }
static inline uint64_t rl_wasm_s64_f64(uint64_t a) { return rl_wasm_db((double)(int64_t)a); }
static inline uint64_t rl_wasm_u64_f64(uint64_t a) { return rl_wasm_db((double)a); }
static inline uint64_t rl_wasm_promote(uint32_t a) { return rl_wasm_dq((double)rl_wasm_f(a)); }
static inline uint32_t rl_wasm_demote(uint64_t a) { return rl_wasm_fq((float)rl_wasm_d(a)); }

#include <relift/wasm/simd_int.h>
#include <relift/wasm/simd_float.h>

#endif
