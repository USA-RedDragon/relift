#ifndef RELIFT_WASM_SIMD_FLOAT_H
#define RELIFT_WASM_SIMD_FLOAT_H

#include <relift/abi_core.h>
#include <relift/wasm/scalar_float.h>
#include <stdint.h>
#include <string.h>

static inline uint32_t rl_wasm_simd_canon32(uint32_t a)
{
    return (a & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000) ? UINT32_C(0x7fc00000) : a;
}

static inline uint64_t rl_wasm_simd_canon64(uint64_t a)
{
    return (a & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000) ? UINT64_C(0x7ff8000000000000) : a;
}

/** @brief Round the encoded magnitude to an integer, ties to even, independently of the host rounding mode. */
static inline uint64_t rl_wasm_simd_nearest(uint64_t a, uint64_t sign_bit, uint64_t one, unsigned frac)
{
    uint64_t sign = a & sign_bit;
    uint64_t mag = a & ~sign_bit;
    if (mag <= one - (UINT64_C(1) << frac))
        return sign;
    if (mag < one)
        return sign | one;
    uint64_t exponent = (mag >> frac) - (one >> frac);
    if (exponent >= frac)
        return a;
    uint64_t unit = UINT64_C(1) << (frac - exponent);
    uint64_t rem = mag & (unit - 1);
    uint64_t base = mag - rem;
    if (rem > unit / 2 || (rem == unit / 2 && (exponent == 0 || (base & unit))))
        base += unit;
    return sign | base;
}

/** @brief Convert low lanes and zero any unused destination lanes. */
#define RL_WASM_SIMD_F_MAP(name, expr, from, to, count)                                                               \
    static inline rl_u128 rl_wasm_simd_##name(rl_u128 a)                                                              \
    {                                                                                                                \
        from x[sizeof(a) / sizeof(from)];                                                                            \
        to r[sizeof(a) / sizeof(to)] = {0};                                                                           \
        memcpy(x, &a, sizeof(a));                                                                                    \
        for (unsigned i = 0; i < (count); ++i) {                                                                       \
            from lane = x[i];                                                                                        \
            r[i] = (expr);                                                                                           \
        }                                                                                                            \
        memcpy(&a, r, sizeof(a));                                                                                    \
        return a;                                                                                                    \
    }

#define RL_WASM_SIMD_F_ZIP(name, type, expr)                                                                          \
    static inline rl_u128 rl_wasm_simd_##name(rl_u128 a, rl_u128 b)                                                     \
    {                                                                                                                \
        type x[sizeof(a) / sizeof(type)], y[sizeof(b) / sizeof(type)];                                                  \
        memcpy(x, &a, sizeof(a));                                                                                    \
        memcpy(y, &b, sizeof(b));                                                                                    \
        for (unsigned i = 0; i < sizeof(x) / sizeof(x[0]); ++i) {                                                       \
            type lhs = x[i], rhs = y[i];                                                                              \
            x[i] = (expr);                                                                                           \
        }                                                                                                            \
        memcpy(&a, x, sizeof(a));                                                                                    \
        return a;                                                                                                    \
    }

#define RL_WASM_SIMD_F_UNARY(name, expr, bits, lanes)                                                                 \
    RL_WASM_SIMD_F_MAP(name, expr, uint##bits##_t, uint##bits##_t, lanes)
#define RL_WASM_SIMD_F_ROUND(name, op, bits, lanes)                                                                   \
    RL_WASM_SIMD_F_UNARY(name, rl_wasm_simd_canon##bits(rl_wasm_f##bits##_##op(lane)), bits, lanes)

static inline uint32_t rl_wasm_simd_nearest32(uint32_t a)
{
    return rl_wasm_simd_canon32((uint32_t)rl_wasm_simd_nearest(a, UINT32_C(0x80000000), UINT32_C(0x3f800000), 23));
}

static inline uint64_t rl_wasm_simd_nearest64(uint64_t a)
{
    return rl_wasm_simd_canon64(rl_wasm_simd_nearest(a, UINT64_C(0x8000000000000000), UINT64_C(0x3ff0000000000000), 52));
}

#define RL_WASM_SIMD_F_ARITH(name, op, bits)                                                                         \
    RL_WASM_SIMD_F_ZIP(name, uint##bits##_t, rl_wasm_simd_canon##bits(rl_wasm_f##bits##_##op(lhs, rhs)))
#define RL_WASM_SIMD_F_CMP(name, op, bits)                                                                           \
    RL_WASM_SIMD_F_ZIP(name, uint##bits##_t, (uint##bits##_t)(0 - (uint##bits##_t)rl_wasm_f##bits##_##op(lhs, rhs)))
/** @brief Pseudo-min/max preserve the first operand exactly on a tie or an unordered comparison. */
#define RL_WASM_SIMD_F_PMINMAX(name, op, bits)                                                                       \
    RL_WASM_SIMD_F_ZIP(name, uint##bits##_t, rl_wasm_f##bits##_##op(rhs, lhs) ? rhs : lhs)

#define RL_WASM_SIMD_F_OPS(p, bits, lanes, sign)                                                                      \
    RL_WASM_SIMD_F_UNARY(p##Abs, lane & ~(sign), bits, lanes)                                                          \
    RL_WASM_SIMD_F_UNARY(p##Neg, lane ^ (sign), bits, lanes)                                                           \
    RL_WASM_SIMD_F_UNARY(p##Nearest, rl_wasm_simd_nearest##bits(lane), bits, lanes)                                     \
    RL_WASM_SIMD_F_ROUND(p##Sqrt, sqrt, bits, lanes)                                                                   \
    RL_WASM_SIMD_F_ROUND(p##Ceil, ceil, bits, lanes)                                                                   \
    RL_WASM_SIMD_F_ROUND(p##Floor, floor, bits, lanes)                                                                 \
    RL_WASM_SIMD_F_ROUND(p##Trunc, trunc, bits, lanes)                                                                 \
    RL_WASM_SIMD_F_ARITH(p##Add, add, bits)                                                                            \
    RL_WASM_SIMD_F_ARITH(p##Sub, sub, bits)                                                                            \
    RL_WASM_SIMD_F_ARITH(p##Mul, mul, bits)                                                                            \
    RL_WASM_SIMD_F_ARITH(p##Div, div, bits)                                                                            \
    RL_WASM_SIMD_F_ARITH(p##Min, min, bits)                                                                            \
    RL_WASM_SIMD_F_ARITH(p##Max, max, bits)                                                                            \
    RL_WASM_SIMD_F_PMINMAX(p##PMin, lt, bits)                                                                          \
    RL_WASM_SIMD_F_PMINMAX(p##PMax, gt, bits)                                                                          \
    RL_WASM_SIMD_F_CMP(p##Eq, eq, bits)                                                                                \
    RL_WASM_SIMD_F_CMP(p##Ne, ne, bits)                                                                                \
    RL_WASM_SIMD_F_CMP(p##Lt, lt, bits)                                                                                \
    RL_WASM_SIMD_F_CMP(p##Gt, gt, bits)                                                                                \
    RL_WASM_SIMD_F_CMP(p##Le, le, bits)                                                                                \
    RL_WASM_SIMD_F_CMP(p##Ge, ge, bits)

RL_WASM_SIMD_F_OPS(F32x4, 32, 4, UINT32_C(0x80000000))
RL_WASM_SIMD_F_OPS(F64x2, 64, 2, UINT64_C(0x8000000000000000))

RL_WASM_SIMD_F_MAP(I32x4TruncSatF32x4S, rl_wasm_f32_s32(lane), uint32_t, uint32_t, 4)
RL_WASM_SIMD_F_MAP(I32x4TruncSatF32x4U, rl_wasm_f32_u32(lane), uint32_t, uint32_t, 4)
RL_WASM_SIMD_F_MAP(I32x4TruncSatF64x2SZero, rl_wasm_f64_s32(lane), uint64_t, uint32_t, 2)
RL_WASM_SIMD_F_MAP(I32x4TruncSatF64x2UZero, rl_wasm_f64_u32(lane), uint64_t, uint32_t, 2)
RL_WASM_SIMD_F_MAP(F32x4ConvertI32x4S, rl_wasm_s32_f32(lane), uint32_t, uint32_t, 4)
RL_WASM_SIMD_F_MAP(F32x4ConvertI32x4U, rl_wasm_u32_f32(lane), uint32_t, uint32_t, 4)
RL_WASM_SIMD_F_MAP(F64x2ConvertLowI32x4S, rl_wasm_s32_f64(lane), uint32_t, uint64_t, 2)
RL_WASM_SIMD_F_MAP(F64x2ConvertLowI32x4U, rl_wasm_u32_f64(lane), uint32_t, uint64_t, 2)
RL_WASM_SIMD_F_MAP(F32x4DemoteF64x2Zero, rl_wasm_simd_canon32(rl_wasm_demote(lane)), uint64_t, uint32_t, 2)
RL_WASM_SIMD_F_MAP(F64x2PromoteLowF32x4, rl_wasm_simd_canon64(rl_wasm_promote(lane)), uint32_t, uint64_t, 2)

#undef RL_WASM_SIMD_F_OPS
#undef RL_WASM_SIMD_F_PMINMAX
#undef RL_WASM_SIMD_F_CMP
#undef RL_WASM_SIMD_F_ARITH

#undef RL_WASM_SIMD_F_ROUND
#undef RL_WASM_SIMD_F_UNARY
#undef RL_WASM_SIMD_F_ZIP
#undef RL_WASM_SIMD_F_MAP

#endif
