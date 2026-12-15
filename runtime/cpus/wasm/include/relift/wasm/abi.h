/**
 * @file relift/wasm/abi.h
 * @brief Runtime ABI contract between relift-emitted C for WebAssembly modules
 * and the runtime: the register window, linear memory, globals, tables,
 * traps and the exact floating-point helpers (.work/design/022-wasm-guest.md).
 *
 * A guest address is a module byte offset. Every operand stack slot and local
 * of a lifted function is a 64-bit register homed at c->fp[slot]; a call runs
 * the callee with c->fp moved to the first argument's slot, so arguments and
 * results stay in place. i32 and f32 values are kept zero-extended.
 */
#ifndef RELIFT_WASM_ABI_H
#define RELIFT_WASM_ABI_H

#include <relift/abi_core.h>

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
    RL_WASM_TRAP_EXIT = 100,
};

/** @brief One table element: a function, its type's identity and its frame size in slots; fn NULL for null. */
typedef struct rl_wasm_elem {
    rl_fn fn;
    uint64_t type;
    uint64_t frame;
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
    /** @brief The core's block. */
    rl_pending pend;
    struct rl_thread *thread;
    rl_fn *disp_table;
    uint64_t disp_lo;
    uint64_t disp_count;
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
 * @brief A float result as wasm gives it: a NaN with its quiet bit set. The
 * host's operations already quiet a NaN, but the C compiler folds x - 0.0,
 * x * 1.0 and the like to x, which would pass a signaling NaN through.
 */
static inline uint32_t rl_wasm_fq(float f) { return rl_wasm_fb(f) | (f != f ? UINT32_C(0x00400000) : 0); }
static inline uint64_t rl_wasm_dq(double d) { return rl_wasm_db(d) | (d != d ? UINT64_C(0x0008000000000000) : 0); }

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

#define RL_WASM_F32_BIN(name, op)                                                                                      \
    static inline uint32_t rl_wasm_f32_##name(uint32_t a, uint32_t b) { return rl_wasm_fq(rl_wasm_f(a) op rl_wasm_f(b)); }
#define RL_WASM_F64_BIN(name, op)                                                                                      \
    static inline uint64_t rl_wasm_f64_##name(uint64_t a, uint64_t b) { return rl_wasm_dq(rl_wasm_d(a) op rl_wasm_d(b)); }
RL_WASM_F32_BIN(add, +)
RL_WASM_F32_BIN(sub, -)
RL_WASM_F32_BIN(mul, *)
RL_WASM_F32_BIN(div, /)
RL_WASM_F64_BIN(add, +)
RL_WASM_F64_BIN(sub, -)
RL_WASM_F64_BIN(mul, *)
RL_WASM_F64_BIN(div, /)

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

#endif
