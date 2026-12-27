/** @file relift/wasm/simd_int.h
 * @brief Wasm SIMD integer operations on numeric rl_u128 values, with lane zero at the low end.
 */
#ifndef RELIFT_WASM_SIMD_INT_H
#define RELIFT_WASM_SIMD_INT_H

#include <relift/abi_core.h>
#include <stdint.h>
#include <string.h>

static inline uint64_t rl_wasm_simd_int_lo(rl_u128 v)
{
#ifdef __SIZEOF_INT128__
    return (uint64_t)v;
#else
    return v.lo;
#endif
}

static inline uint64_t rl_wasm_simd_int_hi(rl_u128 v)
{
#ifdef __SIZEOF_INT128__
    return (uint64_t)(v >> 64);
#else
    return v.hi;
#endif
}

static inline rl_u128 rl_wasm_simd_int_pack(uint64_t lo, uint64_t hi)
{
#ifdef __SIZEOF_INT128__
    return ((rl_u128)hi << 64) | lo;
#else
    return (rl_u128){lo, hi};
#endif
}

#if RL_HOST_BE
#define RL_WASM_SIMD_INT_UNPACK(B)                                                  \
    const uint64_t lo = rl_wasm_simd_int_lo(v), hi = rl_wasm_simd_int_hi(v);           \
    for (unsigned i = 0; i < 64 / (B); ++i) {                                        \
        lanes.x[i] = (uint##B##_t)(lo >> (i * (B)));                                 \
        lanes.x[i + 64 / (B)] = (uint##B##_t)(hi >> (i * (B)));                       \
    }
#define RL_WASM_SIMD_INT_PACK(B)                                                    \
    uint64_t lo = 0, hi = 0;                                                         \
    for (unsigned i = 0; i < 64 / (B); ++i) {                                        \
        lo |= (uint64_t)lanes.x[i] << (i * (B));                                     \
        hi |= (uint64_t)lanes.x[i + 64 / (B)] << (i * (B));                          \
    }                                                                               \
    return rl_wasm_simd_int_pack(lo, hi);
#else
#define RL_WASM_SIMD_INT_UNPACK(B) memcpy(&lanes, &v, sizeof(v));
#define RL_WASM_SIMD_INT_PACK(B)                                                    \
    rl_u128 v;                                                                      \
    memcpy(&v, &lanes, sizeof(v));                                                   \
    return v;
#endif

#define RL_WASM_SIMD_INT_LANES(B)                                                   \
    typedef struct { uint##B##_t x[128 / (B)]; } rl_wasm_simd_int_lanes##B;           \
    static inline rl_wasm_simd_int_lanes##B rl_wasm_simd_int_unpack##B(rl_u128 v)      \
    {                                                                               \
        rl_wasm_simd_int_lanes##B lanes;                                             \
        RL_WASM_SIMD_INT_UNPACK(B)                                                  \
        return lanes;                                                               \
    }                                                                               \
    static inline rl_u128 rl_wasm_simd_int_pack##B(rl_wasm_simd_int_lanes##B lanes)    \
    {                                                                               \
        RL_WASM_SIMD_INT_PACK(B)                                                    \
    }

RL_WASM_SIMD_INT_LANES(8)
RL_WASM_SIMD_INT_LANES(16)
RL_WASM_SIMD_INT_LANES(32)
RL_WASM_SIMD_INT_LANES(64)

#undef RL_WASM_SIMD_INT_LANES
#undef RL_WASM_SIMD_INT_PACK
#undef RL_WASM_SIMD_INT_UNPACK

#define RL_WASM_SIMD_INT_SIGN(B) (UINT64_C(1) << ((B) - 1))

/** @brief Interpret a lane of at most 32 bits as signed without implementation-defined casts. */
static inline int64_t rl_wasm_simd_int_signed(uint64_t bits, unsigned width)
{
    const uint64_t sign = RL_WASM_SIMD_INT_SIGN(width);
    return (int64_t)(bits ^ sign) - (int64_t)sign;
}

static inline int64_t rl_wasm_simd_int_clamp(int64_t v, int64_t lo, int64_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static inline rl_u128 rl_wasm_simd_V128Not(rl_u128 a)
{
    return rl_wasm_simd_int_pack(~rl_wasm_simd_int_lo(a), ~rl_wasm_simd_int_hi(a));
}

#define RL_WASM_SIMD_INT_BITWISE(F, OP)                                             \
    static inline rl_u128 rl_wasm_simd_V128##F(rl_u128 a, rl_u128 b)                   \
    {                                                                               \
        return rl_wasm_simd_int_pack(rl_wasm_simd_int_lo(a) OP rl_wasm_simd_int_lo(b), \
                                     rl_wasm_simd_int_hi(a) OP rl_wasm_simd_int_hi(b)); \
    }

RL_WASM_SIMD_INT_BITWISE(And, &)
RL_WASM_SIMD_INT_BITWISE(AndNot, & ~)
RL_WASM_SIMD_INT_BITWISE(Or, |)
RL_WASM_SIMD_INT_BITWISE(Xor, ^)

#undef RL_WASM_SIMD_INT_BITWISE

static inline rl_u128 rl_wasm_simd_V128Bitselect(rl_u128 a, rl_u128 b, rl_u128 mask)
{
    return rl_wasm_simd_V128Or(rl_wasm_simd_V128And(a, mask), rl_wasm_simd_V128AndNot(b, mask));
}

static inline uint32_t rl_wasm_simd_V128AnyTrue(rl_u128 a)
{
    return (rl_wasm_simd_int_lo(a) | rl_wasm_simd_int_hi(a)) != 0;
}

static inline rl_u128 rl_wasm_simd_I8x16Swizzle(rl_u128 a, rl_u128 b)
{
    const rl_wasm_simd_int_lanes8 x = rl_wasm_simd_int_unpack8(a), indices = rl_wasm_simd_int_unpack8(b);
    rl_wasm_simd_int_lanes8 out;
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned j = indices.x[i];
        out.x[i] = j < 16 ? x.x[j] : 0;
    }
    return rl_wasm_simd_int_pack8(out);
}

#define RL_WASM_SIMD_INT_UNARY(P, B, F, EXPR)                                       \
    static inline rl_u128 rl_wasm_simd_##P##F(rl_u128 a)                              \
    {                                                                               \
        rl_wasm_simd_int_lanes##B out = rl_wasm_simd_int_unpack##B(a);                \
        for (unsigned i = 0; i < 128 / (B); ++i) {                                   \
            const uint##B##_t x = out.x[i];                                          \
            out.x[i] = (uint##B##_t)(EXPR);                                          \
        }                                                                           \
        return rl_wasm_simd_int_pack##B(out);                                        \
    }

#define RL_WASM_SIMD_INT_BINARY(P, B, F, EXPR)                                      \
    static inline rl_u128 rl_wasm_simd_##P##F(rl_u128 a, rl_u128 b)                   \
    {                                                                               \
        rl_wasm_simd_int_lanes##B out = rl_wasm_simd_int_unpack##B(a);                \
        const rl_wasm_simd_int_lanes##B rhs = rl_wasm_simd_int_unpack##B(b);           \
        for (unsigned i = 0; i < 128 / (B); ++i) {                                   \
            const uint##B##_t x = out.x[i], y = rhs.x[i];                            \
            out.x[i] = (uint##B##_t)(EXPR);                                          \
        }                                                                           \
        return rl_wasm_simd_int_pack##B(out);                                        \
    }

#define RL_WASM_SIMD_INT_SHIFT(P, B, F, EXPR)                                       \
    static inline rl_u128 rl_wasm_simd_##P##F(rl_u128 a, uint64_t count)               \
    {                                                                               \
        rl_wasm_simd_int_lanes##B out = rl_wasm_simd_int_unpack##B(a);                \
        const unsigned n = (unsigned)(count & ((B) - 1));                            \
        for (unsigned i = 0; i < 128 / (B); ++i) {                                   \
            const uint##B##_t x = out.x[i];                                          \
            out.x[i] = (uint##B##_t)(EXPR);                                          \
        }                                                                           \
        return rl_wasm_simd_int_pack##B(out);                                        \
    }

#define RL_WASM_SIMD_INT_COMMON(P, B)                                              \
    RL_WASM_SIMD_INT_UNARY(P, B, Abs, x & RL_WASM_SIMD_INT_SIGN(B) ? 0u - x : x)      \
    RL_WASM_SIMD_INT_UNARY(P, B, Neg, 0u - x)                                        \
    RL_WASM_SIMD_INT_BINARY(P, B, Add, x + y)                                        \
    RL_WASM_SIMD_INT_BINARY(P, B, Sub, x - y)                                        \
    RL_WASM_SIMD_INT_SHIFT(P, B, Shl, (1u * x) << n)                                  \
    RL_WASM_SIMD_INT_SHIFT(P, B, ShrU, x >> n)                                       \
    RL_WASM_SIMD_INT_SHIFT(P, B, ShrS,                                               \
        ((x ^ RL_WASM_SIMD_INT_SIGN(B)) >> n) - (RL_WASM_SIMD_INT_SIGN(B) >> n))      \
    static inline uint32_t rl_wasm_simd_##P##AllTrue(rl_u128 a)                       \
    {                                                                               \
        const rl_wasm_simd_int_lanes##B in = rl_wasm_simd_int_unpack##B(a);           \
        uint32_t result = 1;                                                        \
        for (unsigned i = 0; i < 128 / (B); ++i)                                     \
            result &= in.x[i] != 0;                                                  \
        return result;                                                              \
    }                                                                               \
    static inline uint32_t rl_wasm_simd_##P##Bitmask(rl_u128 a)                        \
    {                                                                               \
        const rl_wasm_simd_int_lanes##B in = rl_wasm_simd_int_unpack##B(a);           \
        uint32_t result = 0;                                                        \
        for (unsigned i = 0; i < 128 / (B); ++i)                                     \
            result |= (uint32_t)(in.x[i] >> ((B) - 1)) << i;                          \
        return result;                                                              \
    }

RL_WASM_SIMD_INT_COMMON(I8x16, 8)
RL_WASM_SIMD_INT_COMMON(I16x8, 16)
RL_WASM_SIMD_INT_COMMON(I32x4, 32)
RL_WASM_SIMD_INT_COMMON(I64x2, 64)

RL_WASM_SIMD_INT_BINARY(I16x8, 16, Mul, 1u * x * y)
RL_WASM_SIMD_INT_BINARY(I32x4, 32, Mul, 1u * x * y)
RL_WASM_SIMD_INT_BINARY(I64x2, 64, Mul, 1u * x * y)
RL_WASM_SIMD_INT_UNARY(I8x16, 8, Popcnt, __builtin_popcount((unsigned)x))

#define RL_WASM_SIMD_INT_CMP(P, B, F, EXPR) \
    RL_WASM_SIMD_INT_BINARY(P, B, F, UINT64_C(0) - (unsigned)(EXPR))
#define RL_WASM_SIMD_INT_SCMP(P, B, F, OP)                                          \
    RL_WASM_SIMD_INT_CMP(P, B, F, (x ^ RL_WASM_SIMD_INT_SIGN(B)) OP (y ^ RL_WASM_SIMD_INT_SIGN(B)))

#define RL_WASM_SIMD_INT_CMP_COMMON(P, B)                                          \
    RL_WASM_SIMD_INT_CMP(P, B, Eq, x == y)                                            \
    RL_WASM_SIMD_INT_CMP(P, B, Ne, x != y)                                            \
    RL_WASM_SIMD_INT_SCMP(P, B, LtS, <)                                               \
    RL_WASM_SIMD_INT_SCMP(P, B, GtS, >)                                               \
    RL_WASM_SIMD_INT_SCMP(P, B, LeS, <=)                                              \
    RL_WASM_SIMD_INT_SCMP(P, B, GeS, >=)

#define RL_WASM_SIMD_INT_CMP_UNSIGNED(P, B)                                        \
    RL_WASM_SIMD_INT_CMP(P, B, LtU, x < y)                                            \
    RL_WASM_SIMD_INT_CMP(P, B, GtU, x > y)                                            \
    RL_WASM_SIMD_INT_CMP(P, B, LeU, x <= y)                                           \
    RL_WASM_SIMD_INT_CMP(P, B, GeU, x >= y)

RL_WASM_SIMD_INT_CMP_COMMON(I8x16, 8)
RL_WASM_SIMD_INT_CMP_COMMON(I16x8, 16)
RL_WASM_SIMD_INT_CMP_COMMON(I32x4, 32)
RL_WASM_SIMD_INT_CMP_COMMON(I64x2, 64)
RL_WASM_SIMD_INT_CMP_UNSIGNED(I8x16, 8)
RL_WASM_SIMD_INT_CMP_UNSIGNED(I16x8, 16)
RL_WASM_SIMD_INT_CMP_UNSIGNED(I32x4, 32)

#define RL_WASM_SIMD_INT_MINMAX(P, B)                                              \
    RL_WASM_SIMD_INT_BINARY(P, B, MinS,                                              \
        (x ^ RL_WASM_SIMD_INT_SIGN(B)) < (y ^ RL_WASM_SIMD_INT_SIGN(B)) ? x : y)      \
    RL_WASM_SIMD_INT_BINARY(P, B, MaxS,                                              \
        (x ^ RL_WASM_SIMD_INT_SIGN(B)) > (y ^ RL_WASM_SIMD_INT_SIGN(B)) ? x : y)      \
    RL_WASM_SIMD_INT_BINARY(P, B, MinU, x < y ? x : y)                                \
    RL_WASM_SIMD_INT_BINARY(P, B, MaxU, x > y ? x : y)

RL_WASM_SIMD_INT_MINMAX(I8x16, 8)
RL_WASM_SIMD_INT_MINMAX(I16x8, 16)
RL_WASM_SIMD_INT_MINMAX(I32x4, 32)

#define RL_WASM_SIMD_INT_SAT(P, B, F, OP)                                          \
    RL_WASM_SIMD_INT_BINARY(P, B, F##SatS, rl_wasm_simd_int_clamp(                     \
        rl_wasm_simd_int_signed(x, B) OP rl_wasm_simd_int_signed(y, B),                \
        -(int64_t)RL_WASM_SIMD_INT_SIGN(B), (int64_t)RL_WASM_SIMD_INT_SIGN(B) - 1))   \
    RL_WASM_SIMD_INT_BINARY(P, B, F##SatU,                                            \
        rl_wasm_simd_int_clamp((int64_t)x OP (int64_t)y, 0, UINT##B##_MAX))

RL_WASM_SIMD_INT_SAT(I8x16, 8, Add, +)
RL_WASM_SIMD_INT_SAT(I8x16, 8, Sub, -)
RL_WASM_SIMD_INT_SAT(I16x8, 16, Add, +)
RL_WASM_SIMD_INT_SAT(I16x8, 16, Sub, -)
RL_WASM_SIMD_INT_BINARY(I8x16, 8, AvgrU, (x + y + 1u) >> 1)
RL_WASM_SIMD_INT_BINARY(I16x8, 16, AvgrU, (x + y + 1u) >> 1)

static inline int64_t rl_wasm_simd_int_q15mulr(uint16_t x, uint16_t y)
{
    const int64_t biased = rl_wasm_simd_int_signed(x, 16) * rl_wasm_simd_int_signed(y, 16) + 16384;
    const int64_t rounded = (biased - (biased < 0 ? 32767 : 0)) / 32768;
    return rl_wasm_simd_int_clamp(rounded, INT16_MIN, INT16_MAX);
}

RL_WASM_SIMD_INT_BINARY(I16x8, 16, Q15MulrSatS, rl_wasm_simd_int_q15mulr(x, y))

#undef RL_WASM_SIMD_INT_SAT
#undef RL_WASM_SIMD_INT_MINMAX
#undef RL_WASM_SIMD_INT_CMP_UNSIGNED
#undef RL_WASM_SIMD_INT_CMP_COMMON
#undef RL_WASM_SIMD_INT_SCMP
#undef RL_WASM_SIMD_INT_CMP
#undef RL_WASM_SIMD_INT_COMMON
#undef RL_WASM_SIMD_INT_SHIFT
#undef RL_WASM_SIMD_INT_BINARY
#undef RL_WASM_SIMD_INT_UNARY

/** @brief Both narrow variants interpret inputs as signed; the result bounds differ. */
#define RL_WASM_SIMD_INT_NARROW(F, B, W, MIN, MAX)                                  \
    static inline rl_u128 rl_wasm_simd_##F(rl_u128 a, rl_u128 b)                      \
    {                                                                               \
        const rl_wasm_simd_int_lanes##W x = rl_wasm_simd_int_unpack##W(a);            \
        const rl_wasm_simd_int_lanes##W y = rl_wasm_simd_int_unpack##W(b);            \
        rl_wasm_simd_int_lanes##B out;                                               \
        for (unsigned i = 0; i < 128 / (W); ++i) {                                   \
            out.x[i] = (uint##B##_t)rl_wasm_simd_int_clamp(                           \
                rl_wasm_simd_int_signed(x.x[i], W), MIN, MAX);                       \
            out.x[i + 128 / (W)] = (uint##B##_t)rl_wasm_simd_int_clamp(               \
                rl_wasm_simd_int_signed(y.x[i], W), MIN, MAX);                       \
        }                                                                           \
        return rl_wasm_simd_int_pack##B(out);                                        \
    }

RL_WASM_SIMD_INT_NARROW(I8x16NarrowI16x8S, 8, 16, INT8_MIN, INT8_MAX)
RL_WASM_SIMD_INT_NARROW(I8x16NarrowI16x8U, 8, 16, 0, UINT8_MAX)
RL_WASM_SIMD_INT_NARROW(I16x8NarrowI32x4S, 16, 32, INT16_MIN, INT16_MAX)
RL_WASM_SIMD_INT_NARROW(I16x8NarrowI32x4U, 16, 32, 0, UINT16_MAX)

#define RL_WASM_SIMD_INT_WIDEN_U(X, B) ((uint64_t)(X))
#define RL_WASM_SIMD_INT_WIDEN_S(X, B) rl_wasm_simd_int_signed(X, B)

#define RL_WASM_SIMD_INT_WIDEN(P, Q, B, W, HALF, OFFSET, SU)                        \
    static inline rl_u128 rl_wasm_simd_##P##Extend##HALF##Q##SU(rl_u128 a)            \
    {                                                                               \
        const rl_wasm_simd_int_lanes##B in = rl_wasm_simd_int_unpack##B(a);           \
        rl_wasm_simd_int_lanes##W out;                                               \
        for (unsigned i = 0; i < 128 / (W); ++i)                                     \
            out.x[i] = (uint##W##_t)RL_WASM_SIMD_INT_WIDEN_##SU(in.x[i + (OFFSET)], B); \
        return rl_wasm_simd_int_pack##W(out);                                        \
    }                                                                               \
    static inline rl_u128 rl_wasm_simd_##P##ExtMul##HALF##Q##SU(rl_u128 a, rl_u128 b) \
    {                                                                               \
        const rl_wasm_simd_int_lanes##B x = rl_wasm_simd_int_unpack##B(a);            \
        const rl_wasm_simd_int_lanes##B y = rl_wasm_simd_int_unpack##B(b);            \
        rl_wasm_simd_int_lanes##W out;                                               \
        for (unsigned i = 0; i < 128 / (W); ++i) {                                   \
            const unsigned j = i + (OFFSET);                                        \
            out.x[i] = (uint##W##_t)(RL_WASM_SIMD_INT_WIDEN_##SU(x.x[j], B) *          \
                                     RL_WASM_SIMD_INT_WIDEN_##SU(y.x[j], B));         \
        }                                                                           \
        return rl_wasm_simd_int_pack##W(out);                                        \
    }

#define RL_WASM_SIMD_INT_WIDEN_BOTH(P, Q, B, W)                                     \
    RL_WASM_SIMD_INT_WIDEN(P, Q, B, W, Low, 0, S)                                    \
    RL_WASM_SIMD_INT_WIDEN(P, Q, B, W, Low, 0, U)                                    \
    RL_WASM_SIMD_INT_WIDEN(P, Q, B, W, High, 128 / (W), S)                           \
    RL_WASM_SIMD_INT_WIDEN(P, Q, B, W, High, 128 / (W), U)

RL_WASM_SIMD_INT_WIDEN_BOTH(I16x8, I8x16, 8, 16)
RL_WASM_SIMD_INT_WIDEN_BOTH(I32x4, I16x8, 16, 32)
RL_WASM_SIMD_INT_WIDEN_BOTH(I64x2, I32x4, 32, 64)

#define RL_WASM_SIMD_INT_PAIRWISE(P, Q, B, W, SU)                                  \
    static inline rl_u128 rl_wasm_simd_##P##ExtAddPairwise##Q##SU(rl_u128 a)          \
    {                                                                               \
        const rl_wasm_simd_int_lanes##B in = rl_wasm_simd_int_unpack##B(a);           \
        rl_wasm_simd_int_lanes##W out;                                               \
        for (unsigned i = 0; i < 128 / (W); ++i) {                                   \
            out.x[i] = (uint##W##_t)(RL_WASM_SIMD_INT_WIDEN_##SU(in.x[2 * i], B) +     \
                                     RL_WASM_SIMD_INT_WIDEN_##SU(in.x[2 * i + 1], B)); \
        }                                                                           \
        return rl_wasm_simd_int_pack##W(out);                                        \
    }

RL_WASM_SIMD_INT_PAIRWISE(I16x8, I8x16, 8, 16, S)
RL_WASM_SIMD_INT_PAIRWISE(I16x8, I8x16, 8, 16, U)
RL_WASM_SIMD_INT_PAIRWISE(I32x4, I16x8, 16, 32, S)
RL_WASM_SIMD_INT_PAIRWISE(I32x4, I16x8, 16, 32, U)

#undef RL_WASM_SIMD_INT_PAIRWISE
#undef RL_WASM_SIMD_INT_WIDEN_BOTH
#undef RL_WASM_SIMD_INT_WIDEN
#undef RL_WASM_SIMD_INT_WIDEN_S
#undef RL_WASM_SIMD_INT_WIDEN_U
#undef RL_WASM_SIMD_INT_NARROW
#undef RL_WASM_SIMD_INT_SIGN

static inline rl_u128 rl_wasm_simd_I32x4DotI16x8S(rl_u128 a, rl_u128 b)
{
    const rl_wasm_simd_int_lanes16 x = rl_wasm_simd_int_unpack16(a), y = rl_wasm_simd_int_unpack16(b);
    rl_wasm_simd_int_lanes32 out;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned j = 2 * i;
        out.x[i] = (uint32_t)(rl_wasm_simd_int_signed(x.x[j], 16) * rl_wasm_simd_int_signed(y.x[j], 16) +
                              rl_wasm_simd_int_signed(x.x[j + 1], 16) * rl_wasm_simd_int_signed(y.x[j + 1], 16));
    }
    return rl_wasm_simd_int_pack32(out);
}

#endif
