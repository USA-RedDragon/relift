/**
 * @file fpcore.c
 * @brief The PowerPC FP core in C: the pure intrinsic ppc.pure_fcore that
 * lifted floating-point instructions call (relift/ppc/abi.h
 * rl_ppc_fcore). It implements the same rounding rules as relift-cpu-ppc's
 * src/fpcore.rs, and relift/tests/ppc_fcore.rs checks the two agree bit for
 * bit over edge and random operands of every operation.
 */
#include <relift/ppc/abi.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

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

static const uint32_t VREFP[32][2] = {
    {0x7ff800, 0x3e1},
    {0x783800, 0x3a7},
    {0x70ea00, 0x371},
    {0x6a0800, 0x340},
    {0x638800, 0x313},
    {0x5d6200, 0x2ea},
    {0x579000, 0x2c4},
    {0x520800, 0x2a0},
    {0x4cc800, 0x27f},
    {0x47ca00, 0x261},
    {0x430800, 0x245},
    {0x3e8000, 0x22a},
    {0x3a2c00, 0x212},
    {0x360800, 0x1fb},
    {0x321400, 0x1e5},
    {0x2e4a00, 0x1d1},
    {0x2aa800, 0x1be},
    {0x272c00, 0x1ac},
    {0x23d600, 0x19b},
    {0x209e00, 0x18b},
    {0x1d8800, 0x17c},
    {0x1a9000, 0x16e},
    {0x17ae00, 0x15b},
    {0x14f800, 0x15b},
    {0x124400, 0x143},
    {0x0fbe00, 0x143},
    {0x0d3800, 0x12d},
    {0x0ade00, 0x12d},
    {0x088400, 0x11a},
    {0x065000, 0x11a},
    {0x041c00, 0x108},
    {0x020c00, 0x106},
};
static const uint32_t VRSQRTEFP[32][3] = {
    {0x34fd00, 0x568, 0x00},
    {0x2f9700, 0x4f3, 0x26},
    {0x2aa500, 0x48d, 0xc8},
    {0x261800, 0x435, 0xc8},
    {0x21e400, 0x3e7, 0x26},
    {0x1dfe00, 0x3a2, 0x88},
    {0x1a5c00, 0x365, 0xc8},
    {0x16f800, 0x32e, 0x22},
    {0x13ca00, 0x2fc, 0x00},
    {0x10ce00, 0x2d0, 0x00},
    {0x0dfe00, 0x2a8, 0x00},
    {0x0b5700, 0x283, 0x26},
    {0x08d400, 0x261, 0xc8},
    {0x067300, 0x243, 0x26},
    {0x043100, 0x226, 0x22},
    {0x020b00, 0x20b, 0x26},
    {0x7ff400, 0x7a4, 0x00},
    {0x785200, 0x700, 0x00},
    {0x715400, 0x670, 0x00},
    {0x6ae400, 0x5f2, 0x88},
    {0x64f200, 0x584, 0x00},
    {0x5f6e00, 0x524, 0x00},
    {0x5a4c00, 0x4cc, 0x00},
    {0x558000, 0x47e, 0x22},
    {0x510200, 0x43a, 0x88},
    {0x4cca00, 0x3fa, 0x88},
    {0x48d000, 0x3c2, 0x88},
    {0x450e00, 0x38e, 0x22},
    {0x418200, 0x35e, 0x22},
    {0x3e2400, 0x332, 0x88},
    {0x3af200, 0x30a, 0x88},
    {0x37e800, 0x2e6, 0x22},
};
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
static const int64_t RES_750[32][2] = {
    {0xfff000, -0x3e1},
    {0xf07000, -0x3a7},
    {0xe1d400, -0x371},
    {0xd41000, -0x340},
    {0xc71000, -0x313},
    {0xbac400, -0x2ea},
    {0xaf2000, -0x2c4},
    {0xa41000, -0x2a0},
    {0x999000, -0x27f},
    {0x8f9400, -0x261},
    {0x861000, -0x245},
    {0x7d0000, -0x22a},
    {0x745800, -0x212},
    {0x6c1000, -0x1fb},
    {0x642800, -0x1e5},
    {0x5c9400, -0x1d1},
    {0x555000, -0x1be},
    {0x4e5800, -0x1ac},
    {0x47ac00, -0x19b},
    {0x413c00, -0x18b},
    {0x3b1000, -0x17c},
    {0x352000, -0x16e},
    {0x2f5c00, -0x15b},
    {0x29f000, -0x15b},
    {0x248800, -0x143},
    {0x1f7c00, -0x143},
    {0x1a7000, -0x12d},
    {0x15bc00, -0x12d},
    {0x110800, -0x11a},
    {0x0ca000, -0x11a},
    {0x083800, -0x108},
    {0x041800, -0x106},
};
static const int64_t RSQRTE_750[32][2] = {
    {0x1a7e800, -0x568},
    {0x17cb800, -0x4f3},
    {0x1552800, -0x48d},
    {0x130c000, -0x435},
    {0x10f2000, -0x3e7},
    {0x0eff000, -0x3a2},
    {0x0d2e000, -0x365},
    {0x0b7c000, -0x32e},
    {0x09e5000, -0x2fc},
    {0x0867000, -0x2d0},
    {0x06ff000, -0x2a8},
    {0x05ab800, -0x283},
    {0x046a000, -0x261},
    {0x0339800, -0x243},
    {0x0218800, -0x226},
    {0x0105800, -0x20b},
    {0x3ffa000, -0x7a4},
    {0x3c29000, -0x700},
    {0x38aa000, -0x670},
    {0x3572000, -0x5f2},
    {0x3279000, -0x584},
    {0x2fb7000, -0x524},
    {0x2d26000, -0x4cc},
    {0x2ac0000, -0x47e},
    {0x2881000, -0x43a},
    {0x2665000, -0x3fa},
    {0x2468000, -0x3c2},
    {0x2287000, -0x38e},
    {0x20c1000, -0x35e},
    {0x1f12000, -0x332},
    {0x1d79000, -0x30a},
    {0x1bf4000, -0x2e6},
};
static const uint32_t RES_XENON[128] = {0x7f0000, 0x7d0800, 0x7b1800, 0x793000, 0x775000, 0x757000, 0x73a000, 0x71e000, 0x700000, 0x6e4000, 0x6ca000, 0x6ae000, 0x694000, 0x678000, 0x660000, 0x646000, 0x62c000, 0x614000, 0x5fc000, 0x5e4000, 0x5cc000, 0x5b4000, 0x59c000, 0x584000, 0x570000, 0x558000, 0x540000, 0x52c000, 0x518000, 0x500000, 0x4ec000, 0x4d8000, 0x4c0000, 0x4b0000, 0x498000, 0x488000, 0x474000, 0x460000, 0x44c000, 0x438000, 0x428000, 0x418000, 0x400000, 0x3f0000, 0x3e0000, 0x3d0000, 0x3bc000, 0x3ac000, 0x398000, 0x388000, 0x378000, 0x368000, 0x358000, 0x348000, 0x338000, 0x328000, 0x318000, 0x308000, 0x2f8000, 0x2ec000, 0x2e0000, 0x2d0000, 0x2c0000, 0x2b0000, 0x2a0000, 0x298000, 0x288000, 0x278000, 0x26c000, 0x260000, 0x250000, 0x244000, 0x238000, 0x228000, 0x220000, 0x210000, 0x200000, 0x1f8000, 0x1e8000, 0x1e0000, 0x1d0000, 0x1c8000, 0x1b8000, 0x1b0000, 0x1a0000, 0x198000, 0x190000, 0x180000, 0x178000, 0x168000, 0x160000, 0x158000, 0x148000, 0x140000, 0x138000, 0x128000, 0x120000, 0x118000, 0x108000, 0x100000, 0x0f8000, 0x0f0000, 0x0e0000, 0x0d8000, 0x0d0000, 0x0c8000, 0x0b8000, 0x0b0000, 0x0a8000, 0x0a0000, 0x098000, 0x090000, 0x080000, 0x078000, 0x070000, 0x068000, 0x060000, 0x058000, 0x050000, 0x048000, 0x040000, 0x038000, 0x030000, 0x028000, 0x020000, 0x018000, 0x010000, 0x000000};
static const uint64_t RSQRTE_XENON[16] = {0xf1000, 0xd8000, 0xc0000, 0xa8000, 0x98000, 0x88000, 0x80000, 0x70000, 0x60000, 0x4c000, 0x3c000, 0x30000, 0x20000, 0x18000, 0x10000, 0x08000};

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

static uint32_t vmx_estimate(uint64_t kind, uint32_t x, bool nj)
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
    case 0: {
        if (exp == 0xFF)
            return sign;
        if (zero)
            return sign | INF;
        const uint32_t *seg = VREFP[m >> 18];
        uint32_t mant = seg[0] - seg[1] * ((m >> 9) & 0x1FF);
        int r = 253 - e;
        if (r >= 0xFF)
            return sign | INF;
        if (r > 0)
            return sign | (uint32_t)r << 23 | mant;
        if (nj)
            return sign;
        uint32_t full = mant | 0x800000u, sh = (uint32_t)(1 - r), half = 1u << (sh - 1);
        uint32_t rest = full & ((half << 1) - 1), q = full >> sh;
        bool upr = rest > half || (rest == half && (q & 1));
        return sign | (q + upr);
    }
    case 1: {
        if (exp == 0xFF)
            return sign ? QNAN : 0;
        if (zero)
            return sign | INF;
        if (sign)
            return QNAN;
        const uint32_t *seg = VRSQRTEFP[(uint32_t)((e & 1) << 4) | (m >> 19)];
        uint32_t key = (m >> 9) & 0x3FF;
        uint32_t mant = seg[0] - ((seg[1] * key) >> 2) - ((seg[2] >> (key & 7)) & 1);
        return (uint32_t)((380 - e) >> 1) << 23 | mant;
    }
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

static u128 res_750(uint64_t b, bool ni)
{
    uint32_t sign = (uint32_t)(b >> 32) & 0x80000000u;
    uint64_t dexp = (b >> 52) & 0x7FF;
    uint32_t bits;
    if (dexp <= 0x37E) {
        bits = sign | 0x7F7FFFFFu;
    } else if (dexp >= (ni ? 0x47D : 0x494)) {
        return b & (UINT64_C(1) << 63);
    } else {
        int64_t m = (int64_t)((b >> 29) & 0x7FFFFF);
        int64_t e = 253 - ((int64_t)dexp - 0x380);
        const int64_t *seg = RES_750[m >> 18];
        uint32_t nm = (uint32_t)(seg[0] + seg[1] * ((m >> 8) & 0x3FF)) >> 1;
        if (e <= 0)
            bits = ni ? sign : sign | (((1u << 23) | nm) >> (1 + (uint32_t)(-e)));
        else
            bits = sign | (uint32_t)e << 23 | nm;
    }
    float f;
    memcpy(&f, &bits, 4);
    double d = f;
    uint64_t o;
    memcpy(&o, &d, 8);
    return o;
}

static u128 rsqrte_750(uint64_t b)
{
    int64_t mant = (int64_t)(b & ((UINT64_C(1) << 52) - 1));
    int64_t exp = (int64_t)(b & (UINT64_C(0x7FF) << 52));
    if (exp == 0) {
        do {
            exp -= INT64_C(1) << 52;
            mant <<= 1;
        } while (!(mant & (INT64_C(1) << 52)));
        mant &= (INT64_C(1) << 52) - 1;
        exp += INT64_C(1) << 52;
    }
    int64_t lsb = exp & (INT64_C(1) << 52);
    int64_t e = ((INT64_C(0x3FF) << 52) - ((exp - (INT64_C(0x3FE) << 52)) / 2)) & (INT64_C(0x7FF) << 52);
    int64_t i = (lsb | mant) >> 37;
    const int64_t *seg = RSQRTE_750[i / 2048];
    return (uint64_t)(e | ((seg[0] + seg[1] * (i % 2048)) << 26));
}

static u128 res_xenon(uint64_t b)
{
    uint64_t sign = b & (UINT64_C(1) << 63), e = (b >> 52) & 0x7FF;
    if (e < 0x37F || e > 0x47C)
        return RANGE;
    unsigned i = (unsigned)((b >> 45) & 0x7F);
    return sign | ((0x7FD - e) << 52) | ((uint64_t)RES_XENON[i] << 29);
}

static u128 rsqrte_xenon(uint64_t b)
{
    uint64_t e = (b >> 52) & 0x7FF;
    if (e == 0)
        return RANGE;
    uint64_t exp = (UINT64_C(0x3FE00000) - (((e + 0x1C01) >> 1) << 20)) & 0xFFFFFFFFu;
    unsigned idx = 8 ^ (unsigned)((b >> 49) & 0xF);
    return (RSQRTE_XENON[idx] | exp) << 32;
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
    case OP_VEST: return vmx_estimate(a, (uint32_t)b, m.ni);
    case OP_HALF: return a == 0 ? (u128)half_of((uint32_t)b) : (u128)single_of_half((uint16_t)b);
    case OP_RINT: return ((b >> 52) & 0x7FF) == 0x7FF ? 0 : rint_to(b, m.rn);
    case OP_RES:
    case OP_RSQRTE:
        if ((b << 1) == 0 || ((b >> 52) & 0x7FF) == 0x7FF)
            return 0;
        if (op == OP_RES)
            return xenon ? res_xenon(b) : res_750(b, m.ni);
        return xenon ? rsqrte_xenon(b) : rsqrte_750(b);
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
