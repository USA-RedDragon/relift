/** @file relift/wasm/scalar_float.h
 * @brief Scalar Wasm floating-point operations shared by the scalar and SIMD ABIs.
 */
#ifndef RELIFT_WASM_SCALAR_FLOAT_H
#define RELIFT_WASM_SCALAR_FLOAT_H

#include <math.h>
#include <stdint.h>
#include <string.h>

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

#endif
