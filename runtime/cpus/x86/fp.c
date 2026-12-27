/**
 * @file fp.c
 * @brief The floating-point operations of lifted IA-32 code (relift-cpu-x86
 * cpus/x86/src/lift/fp.rs): the Sail model's FP externs, computed on Berkeley
 * SoftFloat 3e (third_party/softfloat3e, BSD-3-Clause) with its 8086-SSE
 * specialization and the x86 rules SoftFloat does not have: MXCSR rounding,
 * DAZ and FTZ, the denormal-operand flag, MINSS and MAXSS, and the integer
 * indefinite.
 *
 * Every function takes its operands and last the control register, each
 * zero-extended to 128 bits, and gives the result in the low bits and the
 * exception flags (IE DE ZE OE UE PE, MXCSR order) at bit 96. The checks are
 * the native known answers of cpus/x86/tests/kat-fp run as emitted C
 * (relift/tests/emit_x86_fp.rs).
 */
#ifdef RL_FP_X64
#include <relift/x64/abi.h>
#else
#include <relift/x86/abi.h>
#endif

#include "../../third_party/softfloat3e/softfloat.c"
#include "zen2_approx_table.h"
#include <relift/aes_steps.h>

rl_u128 rl_x86_aes_subbytes(rl_u128 x) { return rl_aes_bytes(x, rl_aes_sbox); }
rl_u128 rl_x86_aes_invsubbytes(rl_u128 x) { return rl_aes_bytes(x, rl_aes_inv_sbox); }
rl_u128 rl_x86_aes_mixcolumns(rl_u128 x) { return rl_aes_columns(x, rl_aes_mc_k); }
rl_u128 rl_x86_aes_invmixcolumns(rl_u128 x) { return rl_aes_columns(x, rl_aes_imc_k); }

uint32_t rl_x86_zen2_rcp_f32(uint32_t bits)
{
    uint32_t sign = bits & UINT32_C(0x80000000);
    uint32_t exponent = (bits >> 23) & 255u;
    uint32_t mantissa = bits & UINT32_C(0x007fffff);
    if (!exponent) return sign | UINT32_C(0x7f800000);
    if (exponent == 255u && mantissa) return bits | UINT32_C(0x00400000);
    if (exponent >= 253u) return sign;
    uint32_t base = UINT32_C(0x7efff000) - (exponent << 23);
    return sign | (base - ((uint32_t)zen2_approx_curves[0][mantissa >> 11] << 11));
}

uint32_t rl_x86_zen2_rsqrt_f32(uint32_t bits)
{
    uint32_t sign = bits & UINT32_C(0x80000000);
    uint32_t exponent = (bits >> 23) & 255u;
    uint32_t mantissa = bits & UINT32_C(0x007fffff);
    if (!exponent) return sign | UINT32_C(0x7f800000);
    if (exponent == 255u) return sign || mantissa ? bits | UINT32_C(0x00400000) : 0;
    if (sign) return UINT32_C(0xffc00000);
    unsigned curve = 2u - (exponent & 1u);
    uint32_t base = (curve == 1u ? UINT32_C(0x5efff800) : UINT32_C(0x5f350000)) - ((exponent >> 1) << 23);
    return base - ((uint32_t)zen2_approx_curves[curve][mantissa >> 11] << 11);
}

#define FL_IE 0x01u
#define FL_DE 0x02u
#define FL_ZE 0x04u
#define FL_OE 0x08u
#define FL_UE 0x10u
#define FL_PE 0x20u

#define MX_DAZ 0x0040u
#define MX_UM 0x0800u
#define MX_FTZ 0x8000u

/** @brief The x86 flags of SoftFloat's exception flags. */
static unsigned x86_flags(uint_fast8_t f)
{
    return ((f & softfloat_flag_invalid) ? FL_IE : 0u) | ((f & softfloat_flag_infinite) ? FL_ZE : 0u) |
           ((f & softfloat_flag_overflow) ? FL_OE : 0u) | ((f & softfloat_flag_underflow) ? FL_UE : 0u) |
           ((f & softfloat_flag_inexact) ? FL_PE : 0u);
}

/** @brief SoftFloat's rounding mode of an x86 RC field. */
static uint_fast8_t rounding(unsigned rc)
{
    static const uint_fast8_t m[4] = {softfloat_round_near_even, softfloat_round_min, softfloat_round_max,
                                      softfloat_round_minMag};
    return m[rc & 3u];
}

/** @brief Starts an SSE operation under MXCSR mx. */
static void sse_begin(uint32_t mx)
{
    softfloat_roundingMode = rounding(mx >> 13);
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    softfloat_exceptionFlags = 0;
}

static rl_u128 pack(uint64_t v, unsigned flags) { return (rl_u128)v | (rl_u128)flags << 96; }

static bool is_den32(uint32_t a) { return (a & 0x7F800000u) == 0 && (a & 0x007FFFFFu) != 0; }
static bool is_den64(uint64_t a)
{
    return (a & UINT64_C(0x7FF0000000000000)) == 0 && (a & UINT64_C(0x000FFFFFFFFFFFFF)) != 0;
}
static bool is_nan32(uint32_t a) { return (a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu) != 0; }
static bool is_nan64(uint64_t a)
{
    return (a & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000) &&
           (a & UINT64_C(0x000FFFFFFFFFFFFF)) != 0;
}
static bool is_snan32(uint32_t a) { return is_nan32(a) && !(a & 0x00400000u); }
static bool is_snan64(uint64_t a) { return is_nan64(a) && !(a & UINT64_C(0x0008000000000000)); }

/**
 * @brief An SSE single-precision operand: zero with its sign under DAZ when
 * denormal, else itself, noting a denormal operand in *de.
 */
static uint32_t in32(uint32_t a, uint32_t mx, bool *de)
{
    if (!is_den32(a))
        return a;
    if (mx & MX_DAZ)
        return a & 0x80000000u;
    *de = true;
    return a;
}

static uint64_t in64(uint64_t a, uint32_t mx, bool *de)
{
    if (!is_den64(a))
        return a;
    if (mx & MX_DAZ)
        return a & UINT64_C(0x8000000000000000);
    *de = true;
    return a;
}

/** @brief A single-precision result under FTZ, and its flags. */
static rl_u128 out32(uint32_t r, uint32_t mx, bool de)
{
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if ((mx & MX_FTZ) && (mx & MX_UM) && (is_den32(r) || (fl & FL_UE))) {
        r &= 0x80000000u;
        fl |= FL_UE | FL_PE;
    }
    if (de && !(fl & FL_IE))
        fl |= FL_DE;
    return pack(r, fl);
}

static rl_u128 out64(uint64_t r, uint32_t mx, bool de)
{
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if ((mx & MX_FTZ) && (mx & MX_UM) && (is_den64(r) || (fl & FL_UE))) {
        r &= UINT64_C(0x8000000000000000);
        fl |= FL_UE | FL_PE;
    }
    if (de && !(fl & FL_IE))
        fl |= FL_DE;
    return pack(r, fl);
}

#define BIN32(name, op)                                                                                              \
    rl_u128 rl_x86_##name(rl_u128 a, rl_u128 b, rl_u128 ctl)                                                         \
    {                                                                                                                \
        uint32_t mx = (uint32_t)ctl;                                                                                 \
        bool de = false;                                                                                             \
        float32_t x = {in32((uint32_t)a, mx, &de)}, y = {in32((uint32_t)b, mx, &de)};                                \
        sse_begin(mx);                                                                                               \
        float32_t r = op(x, y);                                                                                      \
        if (is_nan32(x.v) || is_nan32(y.v))                                                                          \
            de = false;                                                                                              \
        return out32(r.v, mx, de);                                                                                   \
    }

#define BIN64(name, op)                                                                                              \
    rl_u128 rl_x86_##name(rl_u128 a, rl_u128 b, rl_u128 ctl)                                                         \
    {                                                                                                                \
        uint32_t mx = (uint32_t)ctl;                                                                                 \
        bool de = false;                                                                                             \
        float64_t x = {in64((uint64_t)a, mx, &de)}, y = {in64((uint64_t)b, mx, &de)};                                \
        sse_begin(mx);                                                                                               \
        float64_t r = op(x, y);                                                                                      \
        if (is_nan64(x.v) || is_nan64(y.v))                                                                          \
            de = false;                                                                                              \
        return out64(r.v, mx, de);                                                                                   \
    }

BIN32(f32_add, f32_add)
BIN32(f32_sub, f32_sub)
BIN32(f32_mul, f32_mul)
BIN32(f32_div, f32_div)
BIN64(f64_add, f64_add)
BIN64(f64_sub, f64_sub)
BIN64(f64_mul, f64_mul)
BIN64(f64_div, f64_div)

rl_u128 rl_x86_f32_sqrt(rl_u128 a, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float32_t x = {in32((uint32_t)a, mx, &de)};
    sse_begin(mx);
    float32_t r = f32_sqrt(x);
    return out32(r.v, mx, de && !is_nan32(x.v));
}

rl_u128 rl_x86_f64_sqrt(rl_u128 a, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float64_t x = {in64((uint64_t)a, mx, &de)};
    sse_begin(mx);
    float64_t r = f64_sqrt(x);
    return out64(r.v, mx, de && !is_nan64(x.v));
}

/**
 * @brief MINSS and MAXSS: the first operand when it is less (greater), else
 * the second, so a NaN in either or two zeros give the second; any NaN is
 * invalid (a signaling compare).
 */
static rl_u128 minmax32(rl_u128 a, rl_u128 b, rl_u128 ctl, bool max)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float32_t x = {in32((uint32_t)a, mx, &de)}, y = {in32((uint32_t)b, mx, &de)};
    sse_begin(mx);
    bool first = max ? f32_lt(y, x) : f32_lt(x, y);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (de && !(fl & FL_IE))
        fl |= FL_DE;
    return pack(first ? x.v : y.v, fl);
}

static rl_u128 minmax64(rl_u128 a, rl_u128 b, rl_u128 ctl, bool max)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float64_t x = {in64((uint64_t)a, mx, &de)}, y = {in64((uint64_t)b, mx, &de)};
    sse_begin(mx);
    bool first = max ? f64_lt(y, x) : f64_lt(x, y);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (de && !(fl & FL_IE))
        fl |= FL_DE;
    return pack(first ? x.v : y.v, fl);
}

rl_u128 rl_x86_f32_min(rl_u128 a, rl_u128 b, rl_u128 ctl) { return minmax32(a, b, ctl, false); }
rl_u128 rl_x86_f32_max(rl_u128 a, rl_u128 b, rl_u128 ctl) { return minmax32(a, b, ctl, true); }
rl_u128 rl_x86_f64_min(rl_u128 a, rl_u128 b, rl_u128 ctl) { return minmax64(a, b, ctl, false); }
rl_u128 rl_x86_f64_max(rl_u128 a, rl_u128 b, rl_u128 ctl) { return minmax64(a, b, ctl, true); }

/** @brief The model's FPCompareResult: FP_GT, FP_LT, FP_EQ, FP_UNORDERED. */
enum { CMP_GT, CMP_LT, CMP_EQ, CMP_UN };

static rl_u128 cmp32(rl_u128 a, rl_u128 b, rl_u128 ctl, bool signals)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float32_t x = {in32((uint32_t)a, mx, &de)}, y = {in32((uint32_t)b, mx, &de)};
    if (is_nan32(x.v) || is_nan32(y.v)) {
        bool ie = signals || is_snan32(x.v) || is_snan32(y.v);
        return pack(CMP_UN, ie ? FL_IE : 0u);
    }
    sse_begin(mx);
    unsigned r = f32_eq(x, y) ? CMP_EQ : f32_lt_quiet(x, y) ? CMP_LT : CMP_GT;
    return pack(r, de ? FL_DE : 0u);
}

static rl_u128 cmp64(rl_u128 a, rl_u128 b, rl_u128 ctl, bool signals)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float64_t x = {in64((uint64_t)a, mx, &de)}, y = {in64((uint64_t)b, mx, &de)};
    if (is_nan64(x.v) || is_nan64(y.v)) {
        bool ie = signals || is_snan64(x.v) || is_snan64(y.v);
        return pack(CMP_UN, ie ? FL_IE : 0u);
    }
    sse_begin(mx);
    unsigned r = f64_eq(x, y) ? CMP_EQ : f64_lt_quiet(x, y) ? CMP_LT : CMP_GT;
    return pack(r, de ? FL_DE : 0u);
}

rl_u128 rl_x86_f32_compare(rl_u128 a, rl_u128 b, rl_u128 ctl) { return cmp32(a, b, ctl, false); }
rl_u128 rl_x86_f64_compare(rl_u128 a, rl_u128 b, rl_u128 ctl) { return cmp64(a, b, ctl, false); }
rl_u128 rl_x86_f32_compare_s(rl_u128 a, rl_u128 b, rl_u128 ctl) { return cmp32(a, b, ctl, true); }
rl_u128 rl_x86_f64_compare_s(rl_u128 a, rl_u128 b, rl_u128 ctl) { return cmp64(a, b, ctl, true); }

rl_u128 rl_x86_int32_to_f32(rl_u128 a, rl_u128 ctl)
{
    sse_begin((uint32_t)ctl);
    float32_t r = i32_to_f32((int32_t)(uint32_t)a);
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

rl_u128 rl_x86_int32_to_f64(rl_u128 a, rl_u128 ctl)
{
    sse_begin((uint32_t)ctl);
    float64_t r = i32_to_f64((int32_t)(uint32_t)a);
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

rl_u128 rl_x86_int64_to_f32(rl_u128 a, rl_u128 ctl)
{
    sse_begin((uint32_t)ctl);
    float32_t r = i64_to_f32((int64_t)(uint64_t)a);
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

rl_u128 rl_x86_int64_to_f64(rl_u128 a, rl_u128 ctl)
{
    sse_begin((uint32_t)ctl);
    float64_t r = i64_to_f64((int64_t)(uint64_t)a);
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

#define TOINT(name, ft, in, conv, ity, mask)                                                                         \
    rl_u128 rl_x86_##name(rl_u128 a, rl_u128 ctl)                                                                    \
    {                                                                                                                \
        uint32_t mx = (uint32_t)ctl;                                                                                 \
        bool de = false;                                                                                             \
        ft x = {in(a, mx, &de)};                                                                                     \
        sse_begin(mx);                                                                                               \
        ity r = conv;                                                                                                \
        return pack((uint64_t)r & (mask), x86_flags(softfloat_exceptionFlags));                                     \
    }

#define IN32(a, mx, de) in32((uint32_t)(a), mx, de)
#define IN64(a, mx, de) in64((uint64_t)(a), mx, de)

TOINT(f32_to_int32, float32_t, IN32, f32_to_i32(x, softfloat_roundingMode, true), int_fast32_t, 0xFFFFFFFFu)
TOINT(f32_to_int64, float32_t, IN32, f32_to_i64(x, softfloat_roundingMode, true), int_fast64_t, ~UINT64_C(0))
TOINT(f64_to_int32, float64_t, IN64, f64_to_i32(x, softfloat_roundingMode, true), int_fast32_t, 0xFFFFFFFFu)
TOINT(f64_to_int64, float64_t, IN64, f64_to_i64(x, softfloat_roundingMode, true), int_fast64_t, ~UINT64_C(0))
TOINT(f32_to_int32_trunc, float32_t, IN32, f32_to_i32_r_minMag(x, true), int_fast32_t, 0xFFFFFFFFu)
TOINT(f32_to_int64_trunc, float32_t, IN32, f32_to_i64_r_minMag(x, true), int_fast64_t, ~UINT64_C(0))
TOINT(f64_to_int32_trunc, float64_t, IN64, f64_to_i32_r_minMag(x, true), int_fast32_t, 0xFFFFFFFFu)
TOINT(f64_to_int64_trunc, float64_t, IN64, f64_to_i64_r_minMag(x, true), int_fast64_t, ~UINT64_C(0))

rl_u128 rl_x86_f32_to_f64(rl_u128 a, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float32_t x = {in32((uint32_t)a, mx, &de)};
    sse_begin(mx);
    float64_t r = f32_to_f64(x);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (de && !is_nan32(x.v))
        fl |= FL_DE;
    return pack(r.v, fl);
}

rl_u128 rl_x86_f64_to_f32(rl_u128 a, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    float64_t x = {in64((uint64_t)a, mx, &de)};
    sse_begin(mx);
    float32_t r = f64_to_f32(x);
    return out32(r.v, mx, de && !is_nan64(x.v));
}

/**
 * @brief ROUNDSS and ROUNDSD: imm bits 1:0 the rounding, bit 2 MXCSR.RC
 * instead, bit 3 no precision flag.
 */
rl_u128 rl_x86_f32_round(rl_u128 a, rl_u128 imm, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    unsigned i = (unsigned)imm;
    bool de = false;
    float32_t x = {in32((uint32_t)a, mx, &de)};
    sse_begin(mx);
    uint_fast8_t m = (i & 4u) ? rounding(mx >> 13) : rounding(i);
    float32_t r = f32_roundToInt(x, m, !(i & 8u));
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

rl_u128 rl_x86_f64_round(rl_u128 a, rl_u128 imm, rl_u128 ctl)
{
    uint32_t mx = (uint32_t)ctl;
    unsigned i = (unsigned)imm;
    bool de = false;
    float64_t x = {in64((uint64_t)a, mx, &de)};
    sse_begin(mx);
    uint_fast8_t m = (i & 4u) ? rounding(mx >> 13) : rounding(i);
    float64_t r = f64_roundToInt(x, m, !(i & 8u));
    return pack(r.v, x86_flags(softfloat_exceptionFlags));
}

/**
 * @brief The FMA3 operations, one rounding of a*b+c with the product and
 * the addend negated as `neg` says (bit 0 the addend, bit 1 the product),
 * by flipping the signs of a and c (SoftFloat's subC drops the addend's
 * negation when the product is zero). A NaN operand gives the first NaN of a, b and c quieted, unnegated, as
 * the model passes the operands in that order for every 132/213/231 form;
 * a NaN addend alone wins over an invalid product (infinity times zero),
 * invalid only when it signals.
 */
static rl_u128 fma32(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl, unsigned neg)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    uint32_t x = in32((uint32_t)a, mx, &de), y = in32((uint32_t)b, mx, &de), z = in32((uint32_t)c, mx, &de);
    sse_begin(mx);
    bool nan = is_nan32(x) || is_nan32(y) || is_nan32(z);
    if (!nan) {
        x ^= (neg & 2u) ? 0x80000000u : 0u;
        z ^= (neg & 1u) ? 0x80000000u : 0u;
    }
    if (nan && !is_nan32(x) && !is_nan32(y))
        return pack(z | 0x00400000u, is_snan32(z) ? FL_IE : 0u);
    float32_t r = softfloat_mulAddF32(x, y, z, 0);
    return out32(r.v, mx, de && !nan);
}

static rl_u128 fma64(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl, unsigned neg)
{
    uint32_t mx = (uint32_t)ctl;
    bool de = false;
    uint64_t x = in64((uint64_t)a, mx, &de), y = in64((uint64_t)b, mx, &de), z = in64((uint64_t)c, mx, &de);
    sse_begin(mx);
    bool nan = is_nan64(x) || is_nan64(y) || is_nan64(z);
    if (!nan) {
        x ^= (neg & 2u) ? UINT64_C(0x8000000000000000) : 0u;
        z ^= (neg & 1u) ? UINT64_C(0x8000000000000000) : 0u;
    }
    if (nan && !is_nan64(x) && !is_nan64(y))
        return pack(z | UINT64_C(0x0008000000000000), is_snan64(z) ? FL_IE : 0u);
    float64_t r = softfloat_mulAddF64(x, y, z, 0);
    return out64(r.v, mx, de && !nan);
}

rl_u128 rl_x86_f32_fmadd(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma32(a, b, c, ctl, 0); }
rl_u128 rl_x86_f32_fmsub(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma32(a, b, c, ctl, 1); }
rl_u128 rl_x86_f32_fnmadd(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma32(a, b, c, ctl, 2); }
rl_u128 rl_x86_f32_fnmsub(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma32(a, b, c, ctl, 3); }
rl_u128 rl_x86_f64_fmadd(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma64(a, b, c, ctl, 0); }
rl_u128 rl_x86_f64_fmsub(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma64(a, b, c, ctl, 1); }
rl_u128 rl_x86_f64_fnmadd(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma64(a, b, c, ctl, 2); }
rl_u128 rl_x86_f64_fnmsub(rl_u128 a, rl_u128 b, rl_u128 c, rl_u128 ctl) { return fma64(a, b, c, ctl, 3); }

/* x87: the operands and results are 80-bit values in the low bits (bits 63
 * to 0 the significand with its explicit integer bit, 78 to 64 the
 * exponent, 79 the sign); the control word gives the rounding (RC) and, for
 * the arithmetic, the precision (PC). C1 (bit 102 of the result) is set
 * when the result was rounded up in magnitude. */

#define C1_BIT ((rl_u128)1 << 102)
#define X87_INDEFINITE ((rl_u128)0xFFFFu << 64 | (rl_u128)UINT64_C(0xC000000000000000))

static extFloat80_t f80_of(rl_u128 a)
{
    extFloat80_t x;
    x.signif = (uint64_t)a;
    x.signExp = (uint16_t)(a >> 64);
    return x;
}

/** @brief x as the x87 computes with it: a pseudo-denormal (exponent 0, integer bit set) has exponent 1. */
static extFloat80_t sf(extFloat80_t x)
{
    if ((x.signExp & 0x7FFF) == 0 && (x.signif >> 63))
        x.signExp |= 1;
    return x;
}

static rl_u128 f80_bits(extFloat80_t x) { return (rl_u128)x.signExp << 64 | x.signif; }

/** @brief An unsupported encoding: an exponent other than 0 without the integer bit. */
static bool f80_unsupported(extFloat80_t x) { return (x.signExp & 0x7FFF) != 0 && !(x.signif >> 63); }
static bool f80_denormal(extFloat80_t x) { return (x.signExp & 0x7FFF) == 0 && x.signif != 0; }
static bool f80_nan(extFloat80_t x) { return (x.signExp & 0x7FFF) == 0x7FFF && (x.signif << 1) != 0 && (x.signif >> 63); }
static bool f80_snan(extFloat80_t x) { return f80_nan(x) && !(x.signif >> 62 & 1); }

static void x87_begin(uint16_t cw, bool precision)
{
    static const uint_fast8_t pc[4] = {32, 80, 64, 80};
    softfloat_roundingMode = rounding(cw >> 10);
    extF80_roundingPrecision = precision ? pc[cw >> 8 & 3] : 80;
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    softfloat_exceptionFlags = 0;
}

/** @brief Whether |a| > |b| for two finite or infinite 80-bit values. */
static bool f80_mag_gt(extFloat80_t a, extFloat80_t b)
{
    uint16_t ea = a.signExp & 0x7FFF, eb = b.signExp & 0x7FFF;
    return ea != eb ? ea > eb : a.signif > b.signif;
}

typedef extFloat80_t (*f80_bin)(extFloat80_t, extFloat80_t);

/** @brief An x87 arithmetic operation on a and b (b ignored for a unary one); DE as the Zen 4 gives it: not with an invalid operation, a division by zero or a NaN operand. */
static rl_u128 x87_arith(rl_u128 a, rl_u128 b, rl_u128 ctl, f80_bin op2, extFloat80_t (*op1)(extFloat80_t))
{
    uint16_t cw = (uint16_t)ctl;
    extFloat80_t x = f80_of(a), y = f80_of(b);
    if (f80_unsupported(x) || (op2 && f80_unsupported(y)))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    bool de = (f80_denormal(x) || (op2 && f80_denormal(y))) && !f80_nan(x) && !(op2 && f80_nan(y));
    x87_begin(cw, true);
    extFloat80_t r = op2 ? op2(sf(x), sf(y)) : op1(sf(x));
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        softfloat_roundingMode = softfloat_round_minMag;
        extFloat80_t t = op2 ? op2(sf(x), sf(y)) : op1(sf(x));
        if (f80_mag_gt(r, t))
            c1 = C1_BIT;
    }
    if (de && !(fl & (FL_IE | FL_ZE)))
        fl |= FL_DE;
    return f80_bits(r) | (rl_u128)fl << 96 | c1;
}

rl_u128 rl_x86_f80_add(rl_u128 a, rl_u128 b, rl_u128 ctl) { return x87_arith(a, b, ctl, extF80_add, NULL); }
rl_u128 rl_x86_f80_sub(rl_u128 a, rl_u128 b, rl_u128 ctl) { return x87_arith(a, b, ctl, extF80_sub, NULL); }
rl_u128 rl_x86_f80_mul(rl_u128 a, rl_u128 b, rl_u128 ctl) { return x87_arith(a, b, ctl, extF80_mul, NULL); }
rl_u128 rl_x86_f80_div(rl_u128 a, rl_u128 b, rl_u128 ctl) { return x87_arith(a, b, ctl, extF80_div, NULL); }
rl_u128 rl_x86_f80_sqrt(rl_u128 a, rl_u128 ctl) { return x87_arith(a, 0, ctl, NULL, extF80_sqrt); }

static extFloat80_t round_int(extFloat80_t x) { return extF80_roundToInt(x, softfloat_roundingMode, true); }

/** @brief FRNDINT: to an integer by RC, without precision control. */
rl_u128 rl_x86_f80_round(rl_u128 a, rl_u128 ctl)
{
    uint16_t cw = (uint16_t)ctl;
    extFloat80_t x = f80_of(a);
    if (f80_unsupported(x))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    x87_begin(cw, false);
    extFloat80_t r = round_int(sf(x));
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        softfloat_roundingMode = softfloat_round_minMag;
        if (f80_mag_gt(r, round_int(sf(x))))
            c1 = C1_BIT;
    }
    if (f80_denormal(x) && !(fl & FL_IE))
        fl |= FL_DE;
    return f80_bits(r) | (rl_u128)fl << 96 | c1;
}

static rl_u128 x87_cmp(rl_u128 a, rl_u128 b, bool signals)
{
    extFloat80_t x = f80_of(a), y = f80_of(b);
    if (f80_unsupported(x) || f80_unsupported(y))
        return CMP_UN | (rl_u128)FL_IE << 96;
    if (f80_nan(x) || f80_nan(y)) {
        bool ie = signals || f80_snan(x) || f80_snan(y);
        return CMP_UN | (rl_u128)(ie ? FL_IE : 0u) << 96;
    }
    softfloat_exceptionFlags = 0;
    unsigned r = extF80_eq(sf(x), sf(y)) ? CMP_EQ : extF80_lt_quiet(sf(x), sf(y)) ? CMP_LT : CMP_GT;
    unsigned fl = (f80_denormal(x) || f80_denormal(y)) ? FL_DE : 0u;
    return r | (rl_u128)fl << 96;
}

rl_u128 rl_x86_f80_compare(rl_u128 a, rl_u128 b, rl_u128 ctl) { (void)ctl; return x87_cmp(a, b, true); }
rl_u128 rl_x86_f80_ucompare(rl_u128 a, rl_u128 b, rl_u128 ctl) { (void)ctl; return x87_cmp(a, b, false); }

/** @brief FLD m32 and m64: exact; a signaling NaN is invalid and quieted, a denormal sets DE. */
rl_u128 rl_x86_f80_from_f32(rl_u128 a, rl_u128 ctl)
{
    (void)ctl;
    float32_t x = {(uint32_t)a};
    x87_begin(0x37F, false);
    extFloat80_t r = f32_to_extF80(x);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (is_den32(x.v))
        fl |= FL_DE;
    return f80_bits(r) | (rl_u128)fl << 96;
}

rl_u128 rl_x86_f80_from_f64(rl_u128 a, rl_u128 ctl)
{
    (void)ctl;
    float64_t x = {(uint64_t)a};
    x87_begin(0x37F, false);
    extFloat80_t r = f64_to_extF80(x);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (is_den64(x.v))
        fl |= FL_DE;
    return f80_bits(r) | (rl_u128)fl << 96;
}

rl_u128 rl_x86_f80_from_int16(rl_u128 a, rl_u128 ctl) { (void)ctl; return f80_bits(i32_to_extF80((int16_t)(uint16_t)a)); }
rl_u128 rl_x86_f80_from_int32(rl_u128 a, rl_u128 ctl) { (void)ctl; return f80_bits(i32_to_extF80((int32_t)(uint32_t)a)); }
rl_u128 rl_x86_f80_from_int64(rl_u128 a, rl_u128 ctl) { (void)ctl; return f80_bits(i64_to_extF80((int64_t)(uint64_t)a)); }

/** @brief FST m32 and m64: rounded by RC; C1 when rounded up; a denormal source sets no DE (Zen 4). */
rl_u128 rl_x86_f80_to_f32(rl_u128 a, rl_u128 ctl)
{
    extFloat80_t x = f80_of(a);
    if (f80_unsupported(x))
        return 0xFFC00000u | (rl_u128)FL_IE << 96;
    x87_begin((uint16_t)ctl, false);
    float32_t r = extF80_to_f32(sf(x));
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        softfloat_roundingMode = softfloat_round_minMag;
        if ((r.v & 0x7FFFFFFFu) > (extF80_to_f32(sf(x)).v & 0x7FFFFFFFu))
            c1 = C1_BIT;
    }
    return (rl_u128)r.v | (rl_u128)fl << 96 | c1;
}

rl_u128 rl_x86_f80_to_f64(rl_u128 a, rl_u128 ctl)
{
    extFloat80_t x = f80_of(a);
    if (f80_unsupported(x))
        return (rl_u128)UINT64_C(0xFFF8000000000000) | (rl_u128)FL_IE << 96;
    x87_begin((uint16_t)ctl, false);
    float64_t r = extF80_to_f64(sf(x));
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        softfloat_roundingMode = softfloat_round_minMag;
        if ((r.v & ~(UINT64_C(1) << 63)) > (extF80_to_f64(sf(x)).v & ~(UINT64_C(1) << 63)))
            c1 = C1_BIT;
    }
    return (rl_u128)r.v | (rl_u128)fl << 96 | c1;
}

/** @brief FIST and FISTTP of `bits` bits: rounded by RC (truncated when trunc), the integer indefinite when out of range; a denormal source sets no DE (measured on the Zen 4). */
static rl_u128 x87_to_int(rl_u128 a, rl_u128 ctl, unsigned bits, bool trunc)
{
    extFloat80_t x = f80_of(a);
    uint64_t indef = UINT64_C(1) << (bits - 1);
    uint64_t mask = bits == 64 ? ~UINT64_C(0) : (UINT64_C(1) << bits) - 1;
    if (f80_unsupported(x))
        return (rl_u128)indef | (rl_u128)FL_IE << 96;
    x87_begin((uint16_t)ctl, false);
    uint_fast8_t mode = trunc ? softfloat_round_minMag : softfloat_roundingMode;
    int64_t r = extF80_to_i64(sf(x), mode, true);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    if (!(fl & FL_IE) && bits < 64 && (r < -(int64_t)indef || r > (int64_t)indef - 1)) {
        r = (int64_t)indef;
        fl = FL_IE;
    }
    if (fl & FL_IE)
        return (rl_u128)indef | (rl_u128)FL_IE << 96;
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        int64_t t = extF80_to_i64(sf(x), softfloat_round_minMag, false);
        if ((r < 0 ? -r : r) > (t < 0 ? -t : t))
            c1 = C1_BIT;
    }
    return (rl_u128)((uint64_t)r & mask) | (rl_u128)fl << 96 | c1;
}

rl_u128 rl_x86_f80_to_int16(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 16, false); }
rl_u128 rl_x86_f80_to_int32(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 32, false); }
rl_u128 rl_x86_f80_to_int64(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 64, false); }
rl_u128 rl_x86_f80_to_int16_trunc(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 16, true); }
rl_u128 rl_x86_f80_to_int32_trunc(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 32, true); }
rl_u128 rl_x86_f80_to_int64_trunc(rl_u128 a, rl_u128 ctl) { return x87_to_int(a, ctl, 64, true); }

/** @brief FLD and the arithmetic of a memory operand a with the other operand o: DE only when o is no NaN. */
rl_u128 rl_x86_f80_from_f32_with(rl_u128 a, rl_u128 o, rl_u128 ctl)
{
    rl_u128 r = rl_x86_f80_from_f32(a, ctl);
    extFloat80_t x = f80_of(o);
    if (f80_nan(x) || f80_unsupported(x))
        r &= ~((rl_u128)FL_DE << 96);
    return r;
}

rl_u128 rl_x86_f80_from_f64_with(rl_u128 a, rl_u128 o, rl_u128 ctl)
{
    rl_u128 r = rl_x86_f80_from_f64(a, ctl);
    extFloat80_t x = f80_of(o);
    if (f80_nan(x) || f80_unsupported(x))
        r &= ~((rl_u128)FL_DE << 96);
    return r;
}

/** @brief The NaN result of an operation on a and b, one of which is a NaN; IE for a signaling one. */
static rl_u128 f80_nan2(extFloat80_t x, extFloat80_t y)
{
    softfloat_exceptionFlags = 0;
    struct uint128 r = softfloat_propagateNaNExtF80UI(x.signExp, x.signif, y.signExp, y.signif);
    return (rl_u128)r.v64 << 64 | r.v0 | (rl_u128)x86_flags(softfloat_exceptionFlags) << 96;
}

/** @brief A finite nonzero value as a significand with the integer bit set and an unbiased exponent. */
static void f80_unpack(extFloat80_t x, uint64_t *m, int32_t *e)
{
    int32_t ex = x.signExp & 0x7FFF;
    uint64_t sg = x.signif;
    if (ex == 0)
        ex = 1;
    while (!(sg >> 63)) {
        sg <<= 1;
        ex--;
    }
    *m = sg;
    *e = ex - 0x3FFF;
}

/**
 * @brief FPREM (nearest false) and FPREM1 of a by b: the remainder in bits
 * 79 to 0, Q0, Q1 and Q2 of the quotient in bits 80 to 82, and C2 (a partial
 * remainder) in bit 83. An exponent difference of 64 or more is reduced to
 * 32 to 63 per step (32 times the integer part of (D - 32) / 32 is taken
 * off), with a truncated quotient for both instructions and Q 0, as the
 * Zen 4 does (3,000 native cases); the remainder itself is exact.
 */
static rl_u128 x87_prem(rl_u128 ra, rl_u128 rb, bool nearest)
{
    extFloat80_t a = f80_of(ra), b = f80_of(rb);
    if (f80_unsupported(a) || f80_unsupported(b))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (f80_nan(a) || f80_nan(b))
        return f80_nan2(a, b);
    unsigned de = (f80_denormal(a) || f80_denormal(b)) ? FL_DE : 0u;
    bool ainf = (a.signExp & 0x7FFF) == 0x7FFF, binf = (b.signExp & 0x7FFF) == 0x7FFF;
    bool azero = (a.signExp & 0x7FFF) == 0 && a.signif == 0, bzero = (b.signExp & 0x7FFF) == 0 && b.signif == 0;
    if (ainf || bzero)
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (azero)
        return ra | (rl_u128)de << 96;
    if (binf)
        return f80_bits(sf(a)) | (rl_u128)de << 96;
    a = sf(a);
    b = sf(b);
    uint64_t ma, mb;
    int32_t ea, eb;
    f80_unpack(a, &ma, &ea);
    f80_unpack(b, &mb, &eb);
    int32_t d = ea - eb;
    int32_t k = d < 64 ? 0 : 32 * ((d - 32) / 32);
    bool partial = k != 0;
    int32_t d2 = d - k;
    bool neg = (a.signExp >> 15) != 0;
    rl_u128 r;
    uint64_t q = 0;
    int32_t ebase = eb + k;
    if (d2 < 0) {
        r = ma;
        if (nearest && d2 == -1 && (r > mb || (r == mb && false))) {
            r = ((rl_u128)mb << 1) - r;
            neg = !neg;
            q = 1;
        }
        ebase = ea;
        if (q)
            ebase = ea;
    } else {
        r = ma % mb;
        q = ma / mb;
        for (int32_t i = 0; i < d2; i++) {
            r <<= 1;
            q <<= 1;
            if (r >= mb) {
                r -= mb;
                q |= 1;
            }
        }
        if (nearest && !partial && (r << 1 > mb || (r << 1 == mb && (q & 1)))) {
            r = mb - r;
            neg = !neg;
            q++;
        }
    }
    if (r == 0) {
        rl_u128 z = (rl_u128)(a.signExp & 0x8000) << 64;
        return z | (rl_u128)(q & 1) << 80 | (rl_u128)(q >> 1 & 1) << 81 | (rl_u128)(q >> 2 & 1) << 82 |
               (rl_u128)(partial ? 1 : 0) << 83 | (rl_u128)de << 96;
    }
    softfloat_exceptionFlags = 0;
    softfloat_roundingMode = softfloat_round_near_even;
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    extFloat80_t z = softfloat_normRoundPackToExtF80(neg, ebase + 0x3FFF, (uint64_t)r, 0, 80);
    unsigned fl = x86_flags(softfloat_exceptionFlags) | de;
    if (partial)
        q = 0;
    return f80_bits(z) | (rl_u128)(q & 1) << 80 | (rl_u128)(q >> 1 & 1) << 81 | (rl_u128)(q >> 2 & 1) << 82 |
           (rl_u128)(partial ? 1 : 0) << 83 | (rl_u128)fl << 96;
}

rl_u128 rl_x86_f80_prem(rl_u128 a, rl_u128 b, rl_u128 ctl) { (void)ctl; return x87_prem(a, b, false); }
rl_u128 rl_x86_f80_prem1(rl_u128 a, rl_u128 b, rl_u128 ctl) { (void)ctl; return x87_prem(a, b, true); }

/** @brief FSCALE: a times 2 to the power of b truncated toward zero, rounded by RC at full precision. */
rl_u128 rl_x86_f80_scale(rl_u128 ra, rl_u128 rb, rl_u128 ctl)
{
    extFloat80_t a = f80_of(ra), b = f80_of(rb);
    if (f80_unsupported(a) || f80_unsupported(b))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (f80_nan(a) || f80_nan(b))
        return f80_nan2(a, b);
    unsigned de = (f80_denormal(a) || f80_denormal(b)) ? FL_DE : 0u;
    bool ainf = (a.signExp & 0x7FFF) == 0x7FFF, binf = (b.signExp & 0x7FFF) == 0x7FFF;
    bool azero = (a.signExp & 0x7FFF) == 0 && a.signif == 0;
    bool bneg = (b.signExp >> 15) != 0;
    if (binf) {
        if ((azero && !bneg) || (ainf && bneg))
            return X87_INDEFINITE | (rl_u128)FL_IE << 96;
        if (azero || ainf)
            return ra | (rl_u128)de << 96;
        rl_u128 s = (rl_u128)(a.signExp & 0x8000) << 64;
        return (bneg ? s : s | (rl_u128)0x7FFF << 64 | (rl_u128)1 << 63) | (rl_u128)de << 96;
    }
    if (azero || ainf)
        return ra | (rl_u128)de << 96;
    softfloat_exceptionFlags = 0;
    softfloat_roundingMode = rounding((uint16_t)ctl >> 10);
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    int64_t n = (b.signExp & 0x7FFF) >= 0x3FFF + 60 ? (bneg ? -0x10000 : 0x10000)
                                                     : extF80_to_i64(sf(b), softfloat_round_minMag, false);
    if (n > 0x10000)
        n = 0x10000;
    if (n < -0x10000)
        n = -0x10000;
    softfloat_exceptionFlags = 0;
    uint64_t m;
    int32_t e;
    f80_unpack(sf(a), &m, &e);
    extFloat80_t z = softfloat_normRoundPackToExtF80((a.signExp >> 15) != 0, (int_fast32_t)(e + n + 0x3FFF), m, 0, 80);
    unsigned fl = x86_flags(softfloat_exceptionFlags);
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        uint_fast8_t keep = softfloat_roundingMode;
        softfloat_roundingMode = softfloat_round_minMag;
        extFloat80_t t = softfloat_normRoundPackToExtF80((a.signExp >> 15) != 0, (int_fast32_t)(e + n + 0x3FFF), m, 0, 80);
        softfloat_roundingMode = keep;
        if (f80_mag_gt(z, t))
            c1 = C1_BIT;
    }
    return f80_bits(z) | (rl_u128)(fl | de) << 96 | c1;
}

/** @brief FXTRACT's exponent: the unbiased exponent of a as a value; for 0 minus infinity and ZE. */
rl_u128 rl_x86_f80_extract_exponent(rl_u128 ra, rl_u128 ctl)
{
    (void)ctl;
    extFloat80_t a = f80_of(ra);
    if (f80_unsupported(a))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (f80_nan(a))
        return f80_nan2(a, a);
    if ((a.signExp & 0x7FFF) == 0x7FFF)
        return (rl_u128)0x7FFF << 64 | (rl_u128)1 << 63;
    if ((a.signExp & 0x7FFF) == 0 && a.signif == 0)
        return (rl_u128)0xFFFF << 64 | (rl_u128)1 << 63 | (rl_u128)FL_ZE << 96;
    uint64_t m;
    int32_t e;
    f80_unpack(sf(a), &m, &e);
    extFloat80_t z = i32_to_extF80(e);
    return f80_bits(z) | (rl_u128)(f80_denormal(a) ? FL_DE : 0u) << 96;
}

/** @brief FXTRACT's significand: a with exponent 0 (biased 3FFFH), its sign kept. */
rl_u128 rl_x86_f80_extract_significand(rl_u128 ra, rl_u128 ctl)
{
    (void)ctl;
    extFloat80_t a = f80_of(ra);
    if (f80_unsupported(a))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (f80_nan(a))
        return f80_nan2(a, a);
    if ((a.signExp & 0x7FFF) == 0x7FFF || ((a.signExp & 0x7FFF) == 0 && a.signif == 0))
        return ra;
    uint64_t m;
    int32_t e;
    f80_unpack(sf(a), &m, &e);
    return (rl_u128)((a.signExp & 0x8000) | 0x3FFF) << 64 | m | (rl_u128)(f80_denormal(a) ? FL_DE : 0u) << 96;
}

/** @brief FBLD: the 18 packed BCD digits of a (sign in bit 79) as an exact value; a digit over 9 counts as its value. */
rl_u128 rl_x86_f80_from_bcd(rl_u128 a, rl_u128 ctl)
{
    (void)ctl;
    uint64_t v = 0;
    for (int i = 17; i >= 0; i--)
        v = v * 10 + (uint64_t)(a >> (4 * i) & 0xF);
    extFloat80_t z = ui64_to_extF80(v);
    if (a >> 79 & 1)
        z.signExp |= 0x8000;
    return f80_bits(z);
}

/** @brief FBSTP: a rounded by RC to an integer, as 18 packed BCD digits; out of range, infinite or NaN gives IE and the BCD indefinite; a denormal source sets no DE (Zen 4). */
rl_u128 rl_x86_f80_to_bcd(rl_u128 ra, rl_u128 ctl)
{
    static const rl_u128 indefinite = (rl_u128)0xFFFF << 64 | (rl_u128)UINT64_C(0xC000000000000000);
    extFloat80_t a = f80_of(ra);
    if (f80_unsupported(a) || f80_nan(a) || (a.signExp & 0x7FFF) == 0x7FFF)
        return indefinite | (rl_u128)FL_IE << 96;
    x87_begin((uint16_t)ctl, false);
    extFloat80_t r = extF80_roundToInt(sf(a), softfloat_roundingMode, true);
    extFloat80_t mag = r;
    mag.signExp &= 0x7FFF;
    uint64_t v = (mag.signExp & 0x7FFF) >= 0x3FFF + 60 ? 0 : extF80_to_ui64(mag, softfloat_round_minMag, false);
    unsigned fl = x86_flags(softfloat_exceptionFlags) & FL_PE;
    bool neg = (a.signExp >> 15) != 0;
    if ((r.signExp & 0x7FFF) >= 0x3FFF + 60 || v >= UINT64_C(1000000000000000000))
        return indefinite | (rl_u128)FL_IE << 96;
    rl_u128 c1 = 0;
    if (fl & FL_PE) {
        extFloat80_t am = sf(a);
        am.signExp &= 0x7FFF;
        uint64_t t = extF80_to_ui64(am, softfloat_round_minMag, false);
        if (v > t)
            c1 = C1_BIT;
    }
    rl_u128 z = neg ? (rl_u128)0x8000 << 64 : 0;
    for (int i = 0; i < 18; i++) {
        z |= (rl_u128)(v % 10) << (4 * i);
        v /= 10;
    }
    return z | (rl_u128)fl << 96 | c1;
}

/*
 * The x87 transcendentals FPATAN, FYL2X, FYL2XP1 and F2XM1. Their results
 * are each CPU's own (neither manual defines them bit for bit, and Intel and
 * AMD differ), so on an x86 host the host's x87 instruction computes them,
 * under the guest's precision and rounding control with every exception
 * masked (a block reaches them only with all masked, TRAP_FP_UNMASKED). The
 * status word gives the flags and C1. Other hosts compute them in binary128
 * (below).
 */
#if (defined(__x86_64__) || defined(__i386__)) && !defined(RL_X87_SOFT)

typedef struct {
    uint64_t m;
    uint16_t e;
} __attribute__((packed)) x87_mem80;

static x87_mem80 mem80(rl_u128 a)
{
    x87_mem80 r = {(uint64_t)a, (uint16_t)(a >> 64)};
    return r;
}

static rl_u128 x87_status(rl_u128 bits, uint16_t sw)
{
    return bits | (rl_u128)(sw & 0x3Fu) << 96 | ((sw >> 9 & 1u) ? C1_BIT : 0);
}


/** @brief Runs x87 operation `op` (0 FPATAN, 1 FYL2X, 2 FYL2XP1, 3 F2XM1, 4 FSIN, 5 FCOS, 6 FPTAN's tangent, 7 FSINCOS: its cosine, ST(0), when y is nonzero, else its sine, ST(1)) with ST(1) = y and ST(0) = x. */
static rl_u128 x87_native(int op, rl_u128 y, rl_u128 x, rl_u128 ctl)
{
    x87_mem80 a = mem80(y), b = mem80(x), r;
    uint16_t cw = (uint16_t)((uint16_t)ctl | 0x3Fu), saved, sw;
    __asm__ volatile("fnstcw %0" : "=m"(saved));
    __asm__ volatile("fnclex; fldcw %0" : : "m"(cw));
    switch (op) {
    case 0:
        __asm__ volatile("fldt %2; fldt %3; fpatan; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(a), "m"(b));
        break;
    case 1:
        __asm__ volatile("fldt %2; fldt %3; fyl2x; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(a), "m"(b));
        break;
    case 2:
        __asm__ volatile("fldt %2; fldt %3; fyl2xp1; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(a), "m"(b));
        break;
    case 3:
        __asm__ volatile("fldt %2; f2xm1; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(b));
        break;
    case 4:
        __asm__ volatile("fldt %2; fsin; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(b));
        break;
    case 5:
        __asm__ volatile("fldt %2; fcos; fnstsw %1; fstpt %0" : "=m"(r), "=m"(sw) : "m"(b));
        break;
    case 7:
        if (y)
            __asm__ volatile("fldt %2; fsincos; fnstsw %1; fstpt %0; fstp %%st(0)" : "=m"(r), "=m"(sw) : "m"(b));
        else
            __asm__ volatile("fldt %2; fsincos; fnstsw %1; fstp %%st(0); fstpt %0" : "=m"(r), "=m"(sw) : "m"(b));
        break;
    default:
        __asm__ volatile("fldt %2; fptan; fnstsw %1; fstp %%st(0); fstpt %0" : "=m"(r), "=m"(sw) : "m"(b));
        break;
    }
    __asm__ volatile("fnclex; fldcw %0" : : "m"(saved));
    return x87_status((rl_u128)r.e << 64 | r.m, sw);
}

#else

/*
 * The fallback of hosts without an x87: the functions in SoftFloat's
 * binary128 (113-bit significand) by series, rounded once to the guest's
 * precision and rounding. That is correctly rounded but for results within
 * about 2^-100 of a rounding boundary; the CPU's own results are not
 * correctly rounded, and relift/tests/emit_x86_fp.rs records how many of
 * the native vectors this path gets wrong (RL_X87_SOFT forces it on x86).
 */

static float128_t q_int(int32_t i) { return i32_to_f128(i); }
static bool q_small(float128_t t, float128_t s)
{
    int32_t et = (int32_t)(t.v[1] >> 48 & 0x7FFF), es = (int32_t)(s.v[1] >> 48 & 0x7FFF);
    return (t.v[1] << 1 == 0 && t.v[0] == 0) || es - et > 118;
}

/** @brief The sum of z^(2k+1)/(2k+1), with alternating signs for atan. */
static float128_t q_odd_series(float128_t z, bool alternate)
{
    float128_t z2 = f128_mul(z, z), p = z, s = z;
    for (int32_t k = 1; k < 200; k++) {
        p = f128_mul(p, z2);
        float128_t t = f128_div(p, q_int(2 * k + 1));
        s = (alternate && (k & 1)) ? f128_sub(s, t) : f128_add(s, t);
        if (q_small(t, s))
            break;
    }
    return s;
}

static float128_t q_ln2(void) { return f128_mul(q_int(2), q_odd_series(f128_div(q_int(1), q_int(3)), false)); }

/** @brief atan(z) for 0 <= z <= 1. */
static float128_t q_atan(float128_t z)
{
    for (int i = 0; i < 2; i++)
        z = f128_div(z, f128_add(q_int(1), f128_sqrt(f128_add(q_int(1), f128_mul(z, z)))));
    return f128_mul(q_int(4), q_odd_series(z, true));
}

static float128_t q_pi(void) { return f128_mul(q_int(4), q_atan(q_int(1))); }

/** @brief ln(m) for m near 1. */
static float128_t q_ln(float128_t m)
{
    return f128_mul(q_int(2), q_odd_series(f128_div(f128_sub(m, q_int(1)), f128_add(m, q_int(1))), false));
}

/** @brief log2(x) for a finite x > 0. */
static float128_t q_log2(float128_t x)
{
    int32_t e = 0;
    if ((x.v[1] >> 48 & 0x7FFF) == 0) {
        x = f128_mul(x, ui64_to_f128(UINT64_C(1) << 62));
        x = f128_mul(x, ui64_to_f128(UINT64_C(1) << 62));
        e = -124;
    }
    e += (int32_t)(x.v[1] >> 48 & 0x7FFF) - 0x3FFF;
    x.v[1] = (x.v[1] & ~(UINT64_C(0x7FFF) << 48)) | UINT64_C(0x3FFF) << 48;
    if (f128_lt(f128_div(q_int(3), q_int(2)), x)) {
        x = f128_div(x, q_int(2));
        e++;
    }
    return f128_add(q_int(e), f128_div(q_ln(x), q_ln2()));
}

static float128_t q_neg(float128_t x)
{
    x.v[1] ^= UINT64_C(1) << 63;
    return x;
}

static bool q_neg_p(float128_t x) { return x.v[1] >> 63; }

static rl_u128 x87_inf(bool neg) { return (rl_u128)(neg ? 0xFFFF : 0x7FFF) << 64 | (rl_u128)1 << 63; }
static rl_u128 x87_zero(bool neg) { return neg ? (rl_u128)0x8000 << 64 : 0; }

/** @brief The x87 result of the quad value r: rounded to 64 bits by RC (precision control does not apply to the transcendentals), flags and C1. */
static rl_u128 x87_round_q(float128_t r, rl_u128 ctl, unsigned extra)
{
    x87_begin((uint16_t)ctl, false);
    extFloat80_t z;
    if (f128_eq(r, q_int(0)) || (r.v[1] >> 48 & 0x7FFF) == 0x7FFF) {
        bool zero = f128_eq(r, q_int(0));
        z = softfloat_roundPackToExtF80(q_neg_p(r), zero ? -20000 : 0x9000, UINT64_C(1) << 63, 0,
                                        extF80_roundingPrecision);
        softfloat_exceptionFlags |= zero ? (softfloat_flag_underflow | softfloat_flag_inexact) : 0;
    } else
        z = f128_to_extF80(r);
    unsigned fl = x86_flags(softfloat_exceptionFlags) | extra;
    rl_u128 c1 = 0;
    if ((z.signExp & 0x7FFF) == 0x7FFF || ((z.signExp & 0x7FFF) == 0 && z.signif == 1))
        c1 = (fl & FL_PE) ? C1_BIT : 0;
    else
    if (fl & FL_PE) {
        softfloat_roundingMode = softfloat_round_minMag;
        if (f80_mag_gt(z, f128_to_extF80(r)))
            c1 = C1_BIT;
    }
    return f80_bits(z) | (rl_u128)fl << 96 | c1;
}


/**
 * @brief The x87's pi/2 (pi rounded to 66 bits, 0xC90FDAA22168C234C * 2^-66, halved) in two 34-bit
 * parts, so that their products with an integer below 2^64 are exact: the CPU reduces its
 * operand by this, not by pi, and so does the fallback.
 */
static const float128_t Q_PIO2[2] = {
    {{UINT64_C(0x0000000000000000), UINT64_C(0x3fff921fb5440000)}},
    {{UINT64_C(0x0000000000000000), UINT64_C(0x3fdd0b4611a60000)}},
};
/** @brief 2/pi rounded to binary128. */
static const float128_t Q_2OPI = {{UINT64_C(0x2a53f84eafa3ea69), UINT64_C(0x3ffe45f306dc9c88)}};

/** @brief The sum of (-1)^k r^(2k+first)/(2k+first)!: sin for first 1, cos for first 0. */
static float128_t q_trig_series(float128_t r, int32_t first)
{
    float128_t r2 = f128_mul(r, r), p = first ? r : q_int(1), s = p;
    for (int32_t k = 1; k < 200; k++) {
        int32_t n = 2 * k + first;
        p = f128_div(f128_mul(p, r2), q_int((n - 1) * n));
        s = (k & 1) ? f128_sub(s, p) : f128_add(s, p);
        if (q_small(p, s))
            break;
    }
    return s;
}

/** @brief sin (op 4), cos (5) or tan (6) of a finite x below 2^63 in magnitude: x reduced by the x87's pi/2 to about [-pi/4, pi/4]. */
static float128_t q_trig(int op, float128_t x)
{
    float128_t k = f128_roundToInt(f128_mul(x, Q_2OPI), softfloat_round_near_even, false);
    float128_t r = x;
    for (int i = 0; i < 2; i++)
        r = f128_sub(r, f128_mul(k, Q_PIO2[i]));
    unsigned n = (unsigned)f128_to_i64(k, softfloat_round_near_even, false) & 3u;
    float128_t s = q_trig_series(r, 1), c = q_trig_series(r, 0);
    float128_t sn = (n & 1) ? c : s, cs = (n & 1) ? q_neg(s) : c;
    if (n & 2) {
        sn = q_neg(sn);
        cs = q_neg(cs);
    }
    return op == 4 ? sn : op == 5 ? cs : f128_div(sn, cs);
}

static rl_u128 x87_native(int op, rl_u128 ry, rl_u128 rx, rl_u128 ctl)
{
    if (op == 7)
        op = ry ? 5 : 4;
    extFloat80_t y = f80_of(ry), x = f80_of(rx);
    bool two = op < 3;
    if (f80_unsupported(x) || (two && f80_unsupported(y)))
        return X87_INDEFINITE | (rl_u128)FL_IE << 96;
    if (f80_nan(x) || (two && f80_nan(y)))
        return two ? f80_nan2(y, x) : f80_nan2(x, x);
    unsigned de = (f80_denormal(x) || (two && f80_denormal(y))) ? FL_DE : 0u;
    bool xinf = (x.signExp & 0x7FFF) == 0x7FFF, yinf = (y.signExp & 0x7FFF) == 0x7FFF;
    bool xzero = (x.signExp & 0x7FFF) == 0 && x.signif == 0, yzero = (y.signExp & 0x7FFF) == 0 && y.signif == 0;
    bool xneg = x.signExp >> 15, yneg = y.signExp >> 15;
    softfloat_roundingMode = softfloat_round_near_even;
    float128_t qx = extF80_to_f128(sf(x)), qy = extF80_to_f128(sf(y));
    switch (op) {
    case 0: {
        float128_t pi = q_pi(), r;
        if (yzero)
            r = (xneg) ? pi : q_int(0);
        else if (xzero)
            r = f128_div(pi, q_int(2));
        else if (yinf)
            r = xinf ? (xneg ? f128_div(f128_mul(pi, q_int(3)), q_int(4)) : f128_div(pi, q_int(4))) : f128_div(pi, q_int(2));
        else if (xinf)
            r = xneg ? pi : q_int(0);
        else {
            float128_t a = yneg ? q_neg(qy) : qy, b = xneg ? q_neg(qx) : qx;
            r = f128_le(a, b) ? q_atan(f128_div(a, b)) : f128_sub(f128_div(pi, q_int(2)), q_atan(f128_div(b, a)));
            if (xneg)
                r = f128_sub(pi, r);
        }
        if (yneg)
            r = q_neg(r);
        if ((yzero && !xneg) || (xinf && !xneg && !yinf))
            return x87_zero(yneg) | (rl_u128)de << 96;
        return x87_round_q(r, ctl, de);
    }
    case 1:
    case 2: {
        if (op == 1 && xneg && !xzero)
            return X87_INDEFINITE | (rl_u128)FL_IE << 96;
        if (op == 2 && xneg && xinf)
            return X87_INDEFINITE | (rl_u128)FL_IE << 96;
        if (op == 2 && xneg && !f128_lt(q_int(-1), qx)) {
            if (yinf || yzero)
                return (yinf ? x87_inf(!yneg) : x87_zero(!yneg)) | (rl_u128)de << 96;
            return rx | (rl_u128)(FL_PE | de) << 96;
        }
        if (op == 1 && xzero) {
            if (yzero)
                return X87_INDEFINITE | (rl_u128)FL_IE << 96;
            return x87_inf(!yneg) | (rl_u128)((yinf ? 0u : FL_ZE) | (f80_denormal(x) ? FL_DE : 0u)) << 96;
        }
        if (op == 2 && xzero) {
            if (yinf)
                return X87_INDEFINITE | (rl_u128)FL_IE << 96;
            return x87_zero(yneg != xneg) | (rl_u128)de << 96;
        }
        if (xinf) {
            if (yzero)
                return X87_INDEFINITE | (rl_u128)FL_IE << 96;
            return x87_inf(yneg) | (rl_u128)de << 96;
        }
        bool wide = f128_lt(f128_div(q_int(1), q_int(4)), xneg ? q_neg(qx) : qx);
        float128_t l = op == 1 ? q_log2(qx) : wide ? q_log2(f128_add(q_int(1), qx))
                               : f128_div(f128_mul(q_int(2), q_odd_series(f128_div(qx, f128_add(q_int(2), qx)), false)),
                                          q_ln2());
        bool lzero = f128_eq(l, q_int(0));
        if (yinf) {
            if (lzero)
                return X87_INDEFINITE | (rl_u128)FL_IE << 96;
            return x87_inf(yneg != q_neg_p(l)) | (rl_u128)de << 96;
        }
        if (yzero || lzero)
            return x87_zero(yneg != (lzero ? false : q_neg_p(l))) | (rl_u128)de << 96;
        return x87_round_q(f128_mul(qy, l), ctl, de);
    }
    case 4:
    case 5:
    case 6: {
        if (xinf)
            return X87_INDEFINITE | (rl_u128)FL_IE << 96;
        if (xzero)
            return (op == 5 ? (rl_u128)0x3FFF << 64 | (rl_u128)1 << 63 : rx) | (rl_u128)de << 96;
        float128_t q = q_trig(op, qx);
        bool lost = op == 5 ? f128_eq(q, q_int(1)) : f128_eq(q, qx);
        return x87_round_q(q, ctl, de | (lost ? FL_PE : 0u));
    }
    default: {
        if (xzero)
            return rx | (rl_u128)de << 96;
        if (xinf)
            return xneg ? (rl_u128)0xBFFF << 64 | (rl_u128)1 << 63 : rx;
        if (f128_lt(q_int(1), xneg ? q_neg(qx) : qx))
            return rx | (rl_u128)(FL_PE | de) << 96;
        float128_t t = f128_mul(qx, q_ln2()), p = t, s = t;
        for (int32_t k = 2; k < 200; k++) {
            p = f128_div(f128_mul(p, t), q_int(k));
            s = f128_add(s, p);
            if (q_small(p, s))
                break;
        }
        return x87_round_q(s, ctl, de);
    }
    }
}

#endif

rl_u128 rl_x86_f80_atan2(rl_u128 y, rl_u128 x, rl_u128 ctl) { return x87_native(0, y, x, ctl); }
rl_u128 rl_x86_f80_yl2x(rl_u128 y, rl_u128 x, rl_u128 ctl) { return x87_native(1, y, x, ctl); }
rl_u128 rl_x86_f80_yl2xp1(rl_u128 y, rl_u128 x, rl_u128 ctl) { return x87_native(2, y, x, ctl); }
rl_u128 rl_x86_f80_2xm1(rl_u128 x, rl_u128 ctl) { return x87_native(3, 0, x, ctl); }
rl_u128 rl_x86_f80_sin(rl_u128 x, rl_u128 ctl) { return x87_native(4, 0, x, ctl); }
rl_u128 rl_x86_f80_cos(rl_u128 x, rl_u128 ctl) { return x87_native(5, 0, x, ctl); }
rl_u128 rl_x86_f80_tan(rl_u128 x, rl_u128 ctl) { return x87_native(6, 0, x, ctl); }
rl_u128 rl_x86_f80_sincos_sin(rl_u128 x, rl_u128 ctl) { return x87_native(7, 0, x, ctl); }
rl_u128 rl_x86_f80_sincos_cos(rl_u128 x, rl_u128 ctl) { return x87_native(7, 1, x, ctl); }
