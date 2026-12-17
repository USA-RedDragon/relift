/**
 * @file fpcore.c
 * @brief The PowerPC FP core in C: the pure intrinsic ppc.pure_fcore that
 * lifted floating-point instructions call (relift/ppc/abi.h
 * rl_ppc_fcore). It implements the same numeric contract as relift-cpu-ppc;
 * relift/tests/ppc_fcore.rs checks that the cores agree bit for bit over
 * edge and random operands of every operation.
 */
#include <relift/ppc/abi.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "estimate.h"

typedef unsigned __int128 u128;

enum {
    OP_ADD = 0, OP_SUB = 1, OP_MUL = 2, OP_DIV = 3, OP_SQRT = 4, OP_MADD = 5, OP_MSUB = 6, OP_ROUND = 7,
    OP_TO_I32 = 8, OP_TO_I64 = 9, OP_FROM_I64 = 10, OP_RES = 11, OP_RSQRTE = 12, OP_VEST = 13, OP_RINT = 14, OP_HALF = 15,
};

#define FI ((u128)1 << 64)
#define FR ((u128)1 << 65)
#define OX ((u128)1 << 66)
#define UX ((u128)1 << 67)
#define RANGE ((u128)1 << 68)

typedef struct exact {
    bool neg;
    u128 sig;
    int exp;
    bool sticky;
} exact;

typedef struct mode {
    uint8_t rn;
    bool single, oe, ue, ni;
} mode;

static int bitlen(u128 x)
{
    uint64_t hi = (uint64_t)(x >> 64), lo = (uint64_t)x;
    if (hi)
        return 128 - __builtin_clzll(hi);
    if (lo)
        return 64 - __builtin_clzll(lo);
    return 0;
}

static bool unpack(uint64_t x, exact *out)
{
    int e = (int)((x >> 52) & 0x7FF);
    u128 f = x & ((UINT64_C(1) << 52) - 1);
    out->neg = x >> 63;
    out->sticky = false;
    if (e == 0x7FF)
        return false;
    if (e == 0) {
        out->sig = f;
        out->exp = -1074;
    } else {
        out->sig = f | ((u128)1 << 52);
        out->exp = e - 1075;
    }
    return true;
}

static u128 jam(u128 x, int n)
{
    if (n <= 0)
        return x;
    if (n >= 128)
        return x != 0;
    return (x >> n) | ((x & (((u128)1 << n) - 1)) != 0);
}

static u128 align_to(const exact *x, int t)
{
    if (x->sig == 0)
        return 0;
    if (x->exp >= t)
        return x->sig << (x->exp - t);
    return jam(x->sig, t - x->exp);
}

static exact add(const exact *a, const exact *b, uint8_t rn)
{
    if (a->sig == 0 && b->sig != 0)
        return *b;
    if (b->sig == 0 && a->sig != 0)
        return *a;
    int ta = a->exp + bitlen(a->sig), tb = b->exp + bitlen(b->sig);
    int t = (ta > tb ? ta : tb) - 124;
    u128 ma = align_to(a, t), mb = align_to(b, t);
    exact r = {0};
    if (a->neg == b->neg) {
        r.neg = a->neg;
        r.sig = ma + mb;
    } else if (ma >= mb) {
        r.neg = a->neg;
        r.sig = ma - mb;
    } else {
        r.neg = b->neg;
        r.sig = mb - ma;
    }
    if (r.sig == 0) {
        r.neg = a->neg == b->neg ? a->neg : rn == 3;
        r.exp = 0;
        return r;
    }
    r.exp = t;
    return r;
}

static exact mul(exact a, exact c)
{
    exact r = {a.neg != c.neg, a.sig * c.sig, a.exp + c.exp, false};
    return r;
}

static exact divide(exact a, exact b)
{
    exact r = {a.neg != b.neg, 0, 0, false};
    if (a.sig == 0 || b.sig == 0)
        return r;
    int sh = 126 - bitlen(a.sig);
    u128 n = a.sig << sh;
    r.sig = n / b.sig;
    r.exp = a.exp - sh - b.exp;
    r.sticky = n % b.sig != 0;
    return r;
}

static u128 isqrt(u128 n)
{
    if (n == 0)
        return 0;
    u128 x = (u128)1 << ((bitlen(n) + 1) / 2);
    for (;;) {
        u128 y = (x + n / x) >> 1;
        if (y >= x)
            break;
        x = y;
    }
    while (x * x > n)
        x--;
    while ((x + 1) * (x + 1) <= n)
        x++;
    return x;
}

static exact root(exact b)
{
    if (b.sig == 0)
        return b;
    int sh = 120 - bitlen(b.sig);
    if ((b.exp - sh) % 2 != 0)
        sh++;
    u128 n = b.sig << sh;
    u128 r = isqrt(n);
    exact x = {b.neg, r, (b.exp - sh) / 2, r * r != n};
    return x;
}

static u128 widen(bool neg, int e, uint64_t frac)
{
    u128 sign = (u128)neg << 63;
    if (e == -127) {
        if (frac == 0)
            return sign;
        int lead = 63 - __builtin_clzll(frac);
        int exp = -149 + lead;
        u128 f = ((u128)frac << (52 - lead)) & (((u128)1 << 52) - 1);
        return sign | ((u128)(exp + 1023) << 52) | f;
    }
    return sign | ((u128)(e + 1023) << 52) | ((u128)frac << 29);
}

static u128 round_to(const exact *x, mode m)
{
    int p = m.single ? 24 : 53, emin = m.single ? -126 : -1022, emax = m.single ? 127 : 1023;
    int adj = m.single ? 192 : 1536;
    u128 sign = (u128)x->neg << 63;
    if (x->sig == 0 && !x->sticky)
        return sign;
    int exp = x->exp;
    int len = bitlen(x->sig ? x->sig : 1);
    int top = exp + len - 1;
    int discard = len - p;
    if (discard > 64 && m.rn == 0 && top >= emin && top < emax) {
        /* Retained bits and guard fit in the high word; the low word
         * contributes only sticky. Even a carry stays in normal range. */
        unsigned sh = (unsigned)(discard - 64);
        uint64_t hi = (uint64_t)(x->sig >> 64);
        uint64_t keep = hi >> sh;
        uint64_t guard = UINT64_C(1) << (sh - 1);
        bool half = (hi & guard) != 0;
        bool rest = (hi & (guard - 1)) != 0 || (uint64_t)x->sig != 0 || x->sticky;
        bool up = half && (rest || (keep & 1));
        /* keep includes the implicit bit, so start one exponent lower.
         * Adding the rounded significand also handles an exponent carry. */
        uint64_t bits = ((uint64_t)(top + 1022) << 52) + ((keep + up) << (53 - p));
        return sign | bits | (half || rest ? FI : 0) | (up ? FR : 0);
    }
    u128 flags = 0;
    if (top < emin) {
        if (m.ue) {
            /* The trap adjustment changes the exponent, not the significand. */
            exp += adj;
            top += adj;
            flags = UX;
        } else if (m.ni) {
            return sign | FI | UX;
        }
    }
    bool tiny = top < emin;
    int q = top - (p - 1);
    if (q < emin - (p - 1))
        q = emin - (p - 1);
    int shift = q - exp;
    /* The retained significand has at most p bits plus a rounding carry. */
    uint64_t keep;
    bool half, rest;
    if (shift <= 0) {
        keep = (uint64_t)x->sig << (-shift);
        half = false;
        rest = x->sticky;
    } else if (shift > 128) {
        keep = 0;
        half = false;
        rest = x->sig != 0 || x->sticky;
    } else {
        keep = shift == 128 ? 0 : (uint64_t)(x->sig >> shift);
        half = (x->sig >> (shift - 1)) & 1;
        u128 below = shift == 1 ? 0 : x->sig & (((u128)1 << (shift - 1)) - 1);
        rest = below != 0 || x->sticky;
    }
    bool inexact = half || rest;
    bool up;
    switch (m.rn) {
    case 0: up = half && (rest || (keep & 1)); break;
    case 1: up = false; break;
    case 2: up = inexact && !x->neg; break;
    default: up = inexact && x->neg; break;
    }
    if (up) {
        keep++;
        if (keep == UINT64_C(1) << p) {
            keep >>= 1;
            q++;
        }
    }
    if (inexact)
        flags |= FI;
    if (up)
        flags |= FR;
    if (tiny && inexact)
        flags |= UX;
    /* A subnormal has q fixed at emin - (p - 1); otherwise the
     * leading bit is at p - 1, including after the carry above. */
    if (q + (p - 1) > emax) {
        if (m.oe) {
            int e = q + p - 1 - adj;
            uint64_t frac = keep & ((UINT64_C(1) << (p - 1)) - 1);
            u128 bits = m.single ? widen(x->neg, e, frac) : sign | ((u128)(e + 1023) << 52) | frac;
            return bits | flags | OX;
        }
        bool to_inf;
        switch (m.rn) {
        case 0: to_inf = true; break;
        case 1: to_inf = false; break;
        case 2: to_inf = !x->neg; break;
        default: to_inf = x->neg; break;
        }
        u128 mag = to_inf ? (u128)0x7FF0000000000000ull : m.single ? (u128)0x47EFFFFFE0000000ull : (u128)0x7FEFFFFFFFFFFFFFull;
        return sign | mag | FI | OX | (to_inf ? FR : 0);
    }
    bool normal = keep >= UINT64_C(1) << (p - 1);
    int e;
    u128 frac;
    if (normal) {
        e = q + (p - 1);
        frac = keep & ((UINT64_C(1) << (p - 1)) - 1);
    } else {
        e = emin - 1;
        frac = keep;
    }
    u128 bits;
    if (m.single) {
        bits = widen(x->neg, e, (uint64_t)frac);
    } else {
        u128 be = normal ? (u128)(e + 1023) : 0;
        bits = sign | (be << 52) | frac;
    }
    return bits | flags;
}

static uint64_t rint_to(uint64_t b, uint8_t rn)
{
    double x;
    memcpy(&x, &b, 8);
    double r = rn == 0 ? __builtin_roundeven(x) : rn == 1 ? __builtin_trunc(x) : rn == 2 ? __builtin_ceil(x) : __builtin_floor(x);
    uint64_t o;
    memcpy(&o, &r, 8);
    return o;
}

static const uint32_t VLOGEFP[16][2] = {
    {0x0000, 12},
    {0x0600, 10},
    {0x0b00, 10},
    {0x1000, 9},
    {0x1480, 9},
    {0x1900, 9},
    {0x1d80, 8},
    {0x2180, 8},
    {0x2580, 8},
    {0x297f, 7},
    {0x2cff, 7},
    {0x307f, 7},
    {0x33fe, 6},
    {0x36fe, 6},
    {0x39fe, 6},
    {0x3cfe, 6},
};
static const uint32_t VEXPTEFP[16][2] = {
    {0x0006, 6},
    {0x0306, 6},
    {0x0606, 6},
    {0x0906, 6},
    {0x0c07, 7},
    {0x0f87, 7},
    {0x1307, 7},
    {0x1680, 8},
    {0x1a80, 8},
    {0x1e80, 8},
    {0x2288, 9},
    {0x2708, 9},
    {0x2b88, 9},
    {0x3008, 10},
    {0x3508, 10},
    {0x3a08, 12},
};
static uint16_t half_of(uint32_t x)
{
    uint16_t sign = (uint16_t)((x >> 16) & 0x8000);
    int exp = (int)((x >> 23) & 0xFF);
    uint32_t m = x & 0x7FFFFF;
    if (exp == 0xFF)
        return m ? (uint16_t)(sign | 0x7E00 | (m >> 13)) : (uint16_t)(sign | 0x7C00);
    if (exp == 0)
        return sign;
    int e = exp - 127;
    if (e > 15)
        return (uint16_t)(sign | 0x7BFF);
    if (e >= -14)
        return (uint16_t)(sign | ((uint16_t)(e + 15) << 10) | (m >> 13));
    int shift = -e - 1;
    if (shift >= 24)
        return sign;
    return (uint16_t)(sign | ((0x800000u | m) >> shift));
}

static uint32_t single_of_half(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000) << 16;
    uint32_t e = (h >> 10) & 0x1F, m = h & 0x3FF;
    if (e == 0x1F)
        return m ? sign | 0x7FC00000u | (m << 13) : sign | 0x7F800000u;
    if (e == 0) {
        if (m == 0)
            return sign;
        uint32_t p = 31 - (uint32_t)__builtin_clz(m);
        uint32_t frac = (m << (23 - p)) & 0x7FFFFF;
        return sign | ((p + 127 - 24) << 23) | frac;
    }
    return sign | ((e + 112) << 23) | (m << 13);
}

static uint32_t vmx_log_or_exp(uint64_t kind, uint32_t x, bool nj)
{
    const uint32_t INF = 0x7F800000u, QNAN = 0x7FC00000u;
    uint32_t sign = x & 0x80000000u;
    int exp = (int)((x >> 23) & 0xFF);
    uint32_t frac = x & 0x7FFFFF;
    if (exp == 0xFF && frac != 0)
        return x | 0x400000u;
    bool zero = exp == 0 && (nj || frac == 0);
    int e = exp;
    uint32_t m = frac;
    if (exp == 0 && !zero) {
        unsigned shift = (unsigned)__builtin_clz(frac) - 8;
        m = (frac << shift) & 0x7FFFFF;
        e = 1 - (int)shift;
    }
    switch (kind) {
    case 2: {
        if (exp == 0xFF)
            return sign ? QNAN : x;
        if (zero)
            return 0xFF800000u;
        if (sign)
            return QNAN;
        uint32_t key = m >> 12;
        const uint32_t *seg = VLOGEFP[key >> 7];
        int fixed = (e - 127) * 2048 + (int)((seg[0] + seg[1] * (key & 0x7F)) >> 3);
        float f = (float)fixed / 2048.0f;
        uint32_t o;
        memcpy(&o, &f, 4);
        return o;
    }
    default: {
        if (exp == 0xFF)
            return sign ? 0 : x;
        if (exp > 150)
            return sign ? 0 : INF;
        int64_t full = frac | 0x800000;
        int64_t mag = exp >= 135 ? full << (exp - 135) : exp > 111 ? full >> (135 - exp) : 0;
        int64_t fixed = (sign ? -mag : mag) >> 4;
        int64_t r = 127 + (fixed >> 11);
        if (r >= 0xFF)
            return INF;
        if (r <= 0)
            return 0;
        const uint32_t *seg = VEXPTEFP[(fixed >> 7) & 0xF];
        return (uint32_t)r << 23 | ((seg[0] + seg[1] * (uint32_t)(fixed & 0x7F)) >> 3) << 12;
    }
    }
}

static u128 to_int(uint64_t b, uint8_t rn, unsigned bits)
{
    u128 max = ((u128)1 << (bits - 1)) - 1;
    exact x;
    if (!unpack(b, &x)) {
        if (b & 0x000FFFFFFFFFFFFFull)
            return RANGE;
        bool neg = b >> 63;
        u128 sat = neg ? (u128)1 << (bits - 1) : max;
        if (neg && bits == 32)
            sat |= (u128)0xFFFFFFFF00000000ull;
        return sat | RANGE;
    }
    u128 mag;
    bool inexact = false, up = false;
    if (x.exp >= 0) {
        if (x.sig != 0 && bitlen(x.sig) + x.exp > (int)bits)
            mag = ~(u128)0;
        else
            mag = x.sig << x.exp;
    } else {
        int s = -x.exp;
        u128 keep = s >= 128 ? 0 : x.sig >> s;
        bool half = s <= 128 && ((x.sig >> (s - 1)) & 1);
        int rs = s - 1 < 127 ? s - 1 : 127;
        bool rest = s > 1 && (x.sig & (((u128)1 << rs) - 1)) != 0;
        inexact = half || rest;
        switch (rn) {
        case 0: up = half && (rest || (keep & 1)); break;
        case 1: up = false; break;
        case 2: up = inexact && !x.neg; break;
        default: up = inexact && x.neg; break;
        }
        mag = keep + up;
    }
    u128 limit = x.neg ? max + 1 : max;
    if (mag > limit) {
        u128 sat = x.neg ? (u128)1 << (bits - 1) : max;
        if (x.neg && bits == 32)
            sat |= (u128)0xFFFFFFFF00000000ull;
        return sat | RANGE;
    }
    u128 mask = bits == 64 ? (u128)UINT64_MAX : ((u128)1 << bits) - 1;
    u128 v = x.neg ? ((u128)0 - mag) & mask : mag;
    if (bits == 32 && ((v >> 31) & 1))
        v |= (u128)0xFFFFFFFF00000000ull;
    if (inexact)
        v |= FI;
    if (up)
        v |= FR;
    return v;
}

/* Keep the exact arithmetic stack frame off the common rounding path. */
__attribute__((noinline)) static u128 general_fcore(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned ctl)
{
    mode m = {(uint8_t)(ctl & 3), (ctl & 4) != 0, (ctl & 8) != 0, (ctl & 16) != 0, (ctl & 32) != 0};
    bool xenon = (ctl & 64) != 0;
    switch (op) {
    case OP_TO_I32: return to_int(b, m.rn, 32);
    case OP_TO_I64: return to_int(b, m.rn, 64);
    case OP_FROM_I64: {
        bool neg = (int64_t)b < 0;
        exact x = {neg, neg ? (u128)(0 - b) : (u128)b, 0, false};
        return round_to(&x, m);
    }
    case OP_VEST:
        return a <= 1 ? ppc_vector_reciprocal(a == 1, (uint32_t)b, m.ni)
                      : vmx_log_or_exp(a, (uint32_t)b, m.ni);
    case OP_HALF: return a == 0 ? (u128)half_of((uint32_t)b) : (u128)single_of_half((uint16_t)b);
    case OP_RINT: return ((b >> 52) & 0x7FF) == 0x7FF ? 0 : rint_to(b, m.rn);
    case OP_RES:
    case OP_RSQRTE:
        return ppc_scalar_reciprocal(op == OP_RSQRTE, b, xenon, m.ni);
    default: break;
    }
    exact xa, xb, xc, x;
    if (!unpack(a, &xa) || !unpack(b, &xb) || !unpack(c, &xc))
        return 0;
    /* Only subtraction needs the opposite sign. Negating a separate
     * aggregate here copies the entire significand before dispatch. */
    switch (op) {
    case OP_ADD: x = add(&xa, &xb, m.rn); break;
    case OP_SUB:
        xb.neg = !xb.neg;
        x = add(&xa, &xb, m.rn);
        break;
    case OP_MUL: x = mul(xa, xc); break;
    case OP_DIV:
        if (xb.sig == 0)
            return 0;
        x = divide(xa, xb);
        break;
    case OP_SQRT:
        if (xb.neg && xb.sig != 0)
            return 0;
        x = root(xb);
        break;
    case OP_MADD:
    case OP_MSUB: {
        if (op == OP_MSUB)
            xb.neg = !xb.neg;
        exact product = mul(xa, xc);
        x = add(&product, &xb, m.rn);
        break;
    }
    case OP_ROUND: x = xb; break;
    default: return 0;
    }
    return round_to(&x, m);
}

rl_u128 rl_ppc_fcore(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned ctl)
{
    op &= 0xF;
    /* Quantized paired loads convert small signed integers. If all bits
     * fit the destination significand, normalization is exact in every
     * rounding mode and cannot set an exception flag. */
    if (op == OP_FROM_I64) {
        uint64_t sign = b & (UINT64_C(1) << 63);
        uint64_t mag = sign ? 0 - b : b;
        if (!mag)
            return 0;
        if (mag < (UINT64_C(1) << ((ctl & 4) ? 24 : 53))) {
            unsigned top = 63u - (unsigned)__builtin_clzll(mag);
            return sign | (((uint64_t)(1022 + top) << 52) + (mag << (52 - top)));
        }
    }
    /* A truncating store below 2^31 cannot saturate. The discarded
     * fractional bits set FI but truncation never rounds away from zero. */
    if (op == OP_TO_I32 && (ctl & 3) == 1) {
        unsigned e = (unsigned)(b >> 52) & 0x7FF;
        if (e < 1023)
            return (b << 1) ? FI : 0;
        if (e < 1023 + 31) {
            unsigned shift = 1023 + 52 - e;
            uint64_t sig = (b & UINT64_C(0x000FFFFFFFFFFFFF)) | (UINT64_C(1) << 52);
            uint64_t mag = sig >> shift;
            return ((b >> 63) ? 0 - mag : mag) | (sig != (mag << shift) ? FI : 0);
        }
    }
    /* FRSP usually rounds a normal double to nearest single. In the
     * interior of the single exponent range the widened result has the
     * same encoding with 29 low bits cleared. A carry can increment the
     * exponent directly; leave the last binade and tiny results to
     * round_to for overflow, underflow, traps and NI. Preserve unpack's
     * rejection of non-finite inputs, even in unused operand slots. */
    if (op == OP_ROUND && (ctl & 7) == 4) {
        if (((a >> 52) & 0x7FF) == 0x7FF || ((c >> 52) & 0x7FF) == 0x7FF)
            return 0;
        if ((b << 1) == 0)
            return b;
        unsigned e = (unsigned)(b >> 52) & 0x7FF;
        if (e >= 1023 - 126 && e < 1023 + 127) {
            const uint64_t unit = UINT64_C(1) << 29;
            uint64_t tail = b & (unit - 1);
            bool up = tail > unit / 2 || (tail == unit / 2 && (b & unit));
            uint64_t bits = (b - tail) + (up ? unit : 0);
            return bits | (tail ? FI : 0) | (up ? FR : 0);
        }
    }
    return general_fcore(op, a, b, c, ctl);
}
