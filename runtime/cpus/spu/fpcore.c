/**
 * @file fpcore.c
 * @brief The SPU floating-point core in C: the pure intrinsics spu.pure_fext
 * (single precision, extended range, the estimates and the conversions) and
 * spu.pure_fdbl (double precision). It is the C form of relift-cpu-spu's
 * fpcore.rs and gives the same bits for every operand; cpus/spu/tests/c_vectors.rs
 * generates the vectors runtime/cpus/spu/tests/test_spu.c compares against.
 */
#include <relift/spu/abi.h>

#include <stdbool.h>
#include <stdint.h>

typedef unsigned __int128 u128;

#define F_DIFF ((u128)1 << 32)
#define F_UNF ((u128)1 << 33)
#define F_OVF ((u128)1 << 34)
#define F_DBZ ((u128)1 << 35)
#define D_DENORM ((u128)1 << 64)
#define D_NAN ((u128)1 << 65)
#define D_INV ((u128)1 << 66)
#define D_INX ((u128)1 << 67)
#define D_UNF ((u128)1 << 68)
#define D_OVF ((u128)1 << 69)
#define QNAN UINT64_C(0x7FF8000000000000)

enum { FA, FS, FM, FMA, FMS, FNMS, CSFLT, CUFLT, CFLTS, CFLTU, FREST, FRSQEST, FI };
enum { DFA, DFS, DFM, DFMA, DFMS, DFNMS, DFNMA, FRDS, FESD };

static const uint32_t frest_t[32] = {
    0x7FFBE0, 0x7F87A6, 0x70EF72, 0x708B40, 0x638B12, 0x633AEA, 0x5792C4, 0x574AA0, 0x4CCA7E, 0x4C9262, 0x430A44,
    0x42D62A, 0x3A2E12, 0x39FDFA, 0x3215E4, 0x31F1D2, 0x2AA9BE, 0x2A85AC, 0x23D59A, 0x23BD8E, 0x1D8576, 0x1D8576,
    0x17AD5A, 0x17AD5A, 0x124543, 0x124543, 0x0D392D, 0x0D392D, 0x08851A, 0x08851A, 0x041D07, 0x041D07,
};

static const uint32_t frsqest_t[64] = {
    0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D, 0x21E4F9, 0x21E4F9, 0x1E00E9,
    0x1E00E9, 0x1A5CD9, 0x1A5CD9, 0x16F8CB, 0x16F8CB, 0x13CCC0, 0x13CCC0, 0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA,
    0x0B58A1, 0x0B58A1, 0x08D498, 0x08D498, 0x067491, 0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83, 0x7FFDF4,
    0x7FD1DE, 0x7859C8, 0x783DBA, 0x71559C, 0x71559C, 0x6AE57C, 0x6AE57C, 0x64F561, 0x64F561, 0x5F7149, 0x5F7149,
    0x5A4D33, 0x5A4D33, 0x55811F, 0x55811F, 0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE, 0x48D0F0, 0x48D0F0, 0x4510E4,
    0x4510E4, 0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA, 0x37E8BA,
};

/** @brief An exact value: (-1)^neg * mag * 2^exp. */
typedef struct exact {
    bool neg;
    u128 mag;
    int exp;
} exact;

static int clz128(u128 x)
{
    uint64_t hi = (uint64_t)(x >> 64), lo = (uint64_t)x;
    if (hi)
        return __builtin_clzll(hi);
    if (lo)
        return 64 + __builtin_clzll(lo);
    return 128;
}

static exact ex_zero(void) { return (exact){ false, 0, 0 }; }

static exact ex_of(uint32_t x)
{
    uint32_t e = (x >> 23) & 0xFF;
    if (e == 0)
        return ex_zero();
    return (exact){ x >> 31 == 1, (u128)((x & 0x7FFFFF) | 0x800000), (int)e - 150 };
}

static exact ex_neg(exact v)
{
    v.neg = !v.neg;
    return v;
}

static int ex_top(exact v) { return (128 - clz128(v.mag)) + v.exp; }

static exact ex_mul(exact x, exact y)
{
    if (x.mag == 0 || y.mag == 0)
        return ex_zero();
    return (exact){ x.neg != y.neg, x.mag * y.mag, x.exp + y.exp };
}

static u128 ex_align(exact v, int base)
{
    if (v.exp >= base)
        return v.mag << (v.exp - base);
    unsigned s = (unsigned)(base - v.exp);
    u128 kept = s >= 128 ? 0 : v.mag >> s;
    bool lost = s >= 128 || (kept << s) != v.mag;
    return kept | (u128)lost;
}

static exact ex_add(exact x, exact y)
{
    if (x.mag == 0)
        return y;
    if (y.mag == 0)
        return x;
    int tx = ex_top(x), ty = ex_top(y);
    int base = (tx > ty ? tx : ty) - 124;
    u128 a = ex_align(x, base), b = ex_align(y, base);
    bool neg;
    u128 mag;
    if (x.neg == y.neg) {
        neg = x.neg;
        mag = a + b;
    } else if (a >= b) {
        neg = x.neg;
        mag = a - b;
    } else {
        neg = y.neg;
        mag = b - a;
    }
    return (exact){ neg, mag, base };
}

static bool odd(uint32_t x)
{
    uint32_t e = (x >> 23) & 0xFF;
    return e == 0xFF || (e == 0 && (x & 0x7FFFFF) != 0);
}

static u128 round_single(exact v)
{
    if (v.mag == 0)
        return 0;
    int p = 127 - clz128(v.mag);
    int biased = p + v.exp + 127;
    u128 sign = (u128)v.neg << 31;
    if (biased > 255)
        return F_OVF | F_DIFF | sign | 0x7FFFFFFF;
    if (biased < 1)
        return F_UNF | F_DIFF;
    u128 m = p >= 23 ? v.mag >> (p - 23) : v.mag << (23 - p);
    u128 r = sign | (u128)biased << 23 | (m & 0x7FFFFF);
    if (biased == 255) {
        bool lost = p > 23 && (v.mag & (((u128)1 << (p - 23)) - 1)) != 0;
        if ((m & 0xFFFFFF) == 0xFFFFFF && lost)
            return r | F_OVF | F_DIFF;
        return r | F_DIFF;
    }
    return r;
}

static u128 to_int(exact v)
{
    if (v.mag == 0)
        return 0;
    if (v.exp >= 0) {
        if (ex_top(v) > 40)
            return (u128)1 << 40;
        return v.mag << v.exp;
    }
    unsigned s = (unsigned)-v.exp;
    return s >= 128 ? 0 : v.mag >> s;
}

static u128 do_frest(uint32_t x)
{
    uint32_t e = (x >> 23) & 0xFF;
    uint32_t f = frest_t[(x >> 18) & 31];
    uint32_t ee = e == 0 ? 255 : (e > 253 ? 0 : 253 - e);
    return (u128)((x & 0x80000000u) | ee << 23 | f) | (e == 0 ? F_DBZ : 0);
}

static u128 do_frsqest(uint32_t x)
{
    uint32_t e = (x >> 23) & 0xFF;
    uint32_t f = frsqest_t[((e & 1) << 5) | ((x >> 18) & 31)];
    uint32_t ee = e == 0 ? 255 : 190 - (e + 1) / 2;
    return (u128)(ee << 23 | f) | (e == 0 ? F_DBZ : 0);
}

static u128 do_fi(uint32_t a, uint32_t b)
{
    uint32_t e = (b >> 23) & 0xFF;
    u128 odd_in = (odd(a) || odd(b)) ? F_DIFF : 0;
    if (e == 0)
        return odd_in;
    uint64_t base = (b >> 10) & 0x1FFF;
    uint64_t step = b & 0x3FF;
    uint64_t y = a & 0x7FFFF;
    uint64_t m = ((8192 + base) << 19) - step * y;
    int p = 63 - __builtin_clzll(m);
    uint32_t f = (uint32_t)(m >> (p - 23));
    uint32_t ee = e - (uint32_t)(32 - p);
    if (ee == 0)
        return F_UNF | F_DIFF;
    uint32_t r = (b & 0x80000000u) | ee << 23 | (f & 0x7FFFFF);
    u128 d = ee == 255 ? F_DIFF : odd_in;
    return (u128)r | d;
}

rl_u128 rl_spu_fext(unsigned op, uint32_t a, uint32_t b, uint32_t c, unsigned i8)
{
    exact x = ex_of(a), y = ex_of(b), z = ex_of(c);
    u128 in2 = (odd(a) || odd(b)) ? F_DIFF : 0;
    u128 in3 = (odd(a) || odd(b) || odd(c)) ? F_DIFF : 0;
    int bias = (op == CSFLT || op == CUFLT) ? 155 : 173;
    int scale = bias - (int)(i8 & 0xFF);
    int sum = (int)((a >> 23) & 0xFF) + scale;
    switch (op) {
    case FA: return round_single(ex_add(x, y)) | in2;
    case FS: return round_single(ex_add(x, ex_neg(y))) | in2;
    case FM: return round_single(ex_mul(x, y)) | in2;
    case FMA: return round_single(ex_add(ex_mul(x, y), z)) | in3;
    case FMS: return round_single(ex_add(ex_mul(x, y), ex_neg(z))) | in3;
    case FNMS: return round_single(ex_add(z, ex_neg(ex_mul(x, y)))) | in3;
    case CSFLT:
    case CUFLT: {
        bool neg = false;
        u128 mag;
        if (op == CSFLT) {
            int32_t s = (int32_t)a;
            neg = s < 0;
            mag = s < 0 ? (uint32_t)0 - (uint32_t)s : (uint32_t)s;
        } else {
            mag = a;
        }
        return round_single((exact){ neg, mag, -scale });
    }
    case CFLTS: {
        if (sum >= 158)
            return a >> 31 ? 0x80000000u : 0x7FFFFFFFu;
        exact s = x;
        s.exp = x.exp + scale;
        u128 v = to_int(s);
        if (x.neg) {
            if (v >= (u128)1 << 31)
                return 0x80000000u;
            return (uint32_t)(0 - (uint32_t)v);
        }
        return v < 0x7FFFFFFF ? v : 0x7FFFFFFF;
    }
    case FREST: return do_frest(a);
    case FRSQEST: return do_frsqest(a);
    case FI: return do_fi(a, b);
    case CFLTU: {
        if (a >> 31)
            return 0;
        if (sum >= 159)
            return 0xFFFFFFFFu;
        exact s = x;
        s.exp = x.exp + scale;
        u128 v = to_int(s);
        return v < 0xFFFFFFFFu ? v : 0xFFFFFFFFu;
    }
    default: return 0;
    }
}

typedef struct dv {
    int kind;
    bool neg;
    bool signaling;
    exact num;
} dv;

enum { DV_NUM, DV_INF, DV_NAN };

static dv dread(uint64_t x, bool *den)
{
    bool neg = x >> 63;
    int e = (int)((x >> 52) & 0x7FF);
    uint64_t f = x & ((UINT64_C(1) << 52) - 1);
    dv r = { DV_NUM, neg, false, { neg, 0, 0 } };
    if (e == 0x7FF) {
        if (f == 0) {
            r.kind = DV_INF;
        } else {
            r.kind = DV_NAN;
            r.signaling = (f >> 51) == 0;
        }
    } else if (e == 0) {
        *den |= f != 0;
    } else {
        r.num.mag = f | (UINT64_C(1) << 52);
        r.num.exp = e - 1075;
    }
    return r;
}

typedef struct fmt {
    int prec, emin;
    uint64_t emax_field;
    unsigned frac;
} fmt;

static const fmt DOUBLE = { 53, -1022, 0x7FF, 52 };
static const fmt SINGLE = { 24, -126, 0xFF, 23 };

static bool rounds_away(unsigned rn, bool neg)
{
    switch (rn) {
    case 0: return true;
    case 1: return false;
    case 2: return !neg;
    default: return neg;
    }
}

static u128 dround(exact v, unsigned rn, const fmt *fm, uint64_t *bits)
{
    unsigned ebits = 64 - __builtin_clzll(fm->emax_field);
    uint64_t sign = (uint64_t)v.neg << (fm->frac + ebits);
    int p = 127 - clz128(v.mag);
    int top = p + v.exp;
    int q = (top > fm->emin ? top : fm->emin) - (fm->prec - 1);
    int shift = q - v.exp;
    u128 m;
    bool rem_up = false, inexact = false;
    if (shift <= 0) {
        m = v.mag << -shift;
    } else {
        unsigned s = (unsigned)shift;
        m = s >= 128 ? 0 : v.mag >> s;
        u128 rem = s >= 128 ? v.mag : v.mag & (((u128)1 << s) - 1);
        int cmp;
        if (s > 128) {
            cmp = -1;
        } else {
            u128 half = (u128)1 << (s - 1);
            cmp = rem < half ? -1 : rem > half ? 1 : 0;
        }
        bool up;
        if (rn == 0)
            up = cmp > 0 || (cmp == 0 && (m & 1));
        else
            up = rounds_away(rn, v.neg);
        rem_up = up && rem != 0;
        inexact = rem != 0;
    }
    if (rem_up)
        m += 1;
    if (m >> fm->prec) {
        m >>= 1;
        q += 1;
    }
    u128 flags = 0;
    if (inexact) {
        flags |= D_INX;
        if (top < fm->emin)
            flags |= D_UNF;
    }
    if (m == 0) {
        *bits = sign;
        return flags;
    }
    uint64_t field = (m >> (fm->prec - 1)) ? (uint64_t)(q + (fm->prec - 1) + (int)(fm->emax_field >> 1)) : 0;
    if (field >= fm->emax_field) {
        bool big = rounds_away(rn, v.neg);
        uint64_t r = big ? fm->emax_field << fm->frac : ((fm->emax_field - 1) << fm->frac) | ((UINT64_C(1) << fm->frac) - 1);
        *bits = sign | r;
        return D_OVF | D_INX;
    }
    uint64_t frac = (uint64_t)m & ((UINT64_C(1) << fm->frac) - 1);
    *bits = sign | field << fm->frac | frac;
    return flags;
}

static u128 dresult(exact v, bool zneg, unsigned rn)
{
    if (v.mag == 0)
        return (u128)((uint64_t)zneg << 63);
    uint64_t r;
    u128 f = dround(v, rn, &DOUBLE, &r);
    return (u128)r | f;
}

static u128 dinf(bool neg) { return (u128)((uint64_t)neg << 63 | UINT64_C(0x7FF) << 52); }

static u128 dadd(dv a, dv b, unsigned rn)
{
    if (a.kind == DV_INF && b.kind == DV_INF && a.neg != b.neg)
        return (u128)QNAN | D_INV;
    if (a.kind == DV_INF)
        return dinf(a.neg);
    if (b.kind == DV_INF)
        return dinf(b.neg);
    bool zneg = rn == 3 ? (a.num.neg || b.num.neg) : (a.num.neg && b.num.neg);
    return dresult(ex_add(a.num, b.num), zneg, rn);
}

static bool dzero(dv v) { return v.kind == DV_NUM && v.num.mag == 0; }

static u128 dmuladd(dv a, dv b, const dv *c, unsigned rn)
{
    bool pneg = a.neg ^ b.neg;
    bool pinf = a.kind == DV_INF || b.kind == DV_INF;
    if (pinf && (dzero(a) || dzero(b)))
        return (u128)QNAN | D_INV;
    if (pinf) {
        if (c && c->kind == DV_INF && c->neg != pneg)
            return (u128)QNAN | D_INV;
        return dinf(pneg);
    }
    exact p = ex_mul(a.num, b.num);
    p.neg = pneg;
    if (!c)
        return dresult(p, pneg, rn);
    if (c->kind == DV_INF)
        return dinf(c->neg);
    bool zneg;
    if (p.mag == 0 && c->num.mag == 0)
        zneg = rn == 3 ? (pneg || c->num.neg) : (pneg && c->num.neg);
    else
        zneg = rn == 3;
    return dresult(ex_add(p, c->num), zneg, rn);
}

rl_u128 rl_spu_fdbl(unsigned op, uint64_t a, uint64_t b, uint64_t c, unsigned rn)
{
    rn &= 3;
    bool den = false;
    if (op == FESD) {
        uint32_t x = (uint32_t)(a >> 32);
        uint32_t e = (x >> 23) & 0xFF;
        uint32_t f = x & 0x7FFFFF;
        uint64_t neg = (uint64_t)(x >> 31) << 63;
        if (e == 0xFF && f == 0)
            return (u128)(neg | UINT64_C(0x7FF) << 52);
        if (e == 0xFF)
            return (u128)QNAN | D_NAN | ((f >> 22) == 0 ? D_INV : 0);
        if (e == 0 && f == 0)
            return (u128)neg;
        if (e == 0)
            return (u128)neg | D_DENORM;
        return (u128)(neg | (uint64_t)(e + 896) << 52 | (uint64_t)f << 29);
    }
    if (op == FRDS) {
        dv x = dread(a, &den);
        u128 dflag = den ? D_DENORM : 0;
        uint64_t neg = (uint64_t)(a >> 63 == 1) << 31;
        uint64_t rb;
        u128 rf;
        if (x.kind == DV_NAN) {
            rb = 0x7FC00000;
            rf = D_NAN | (x.signaling ? D_INV : 0);
        } else if (x.kind == DV_INF) {
            rb = neg | 0x7F800000;
            rf = 0;
        } else if (x.num.mag == 0) {
            rb = neg;
            rf = 0;
        } else {
            rf = dround(x.num, rn, &SINGLE, &rb);
        }
        return (u128)(rb << 32) | rf | dflag;
    }
    uint64_t sb = UINT64_C(1) << 63;
    if (op == DFS)
        b ^= sb;
    if (op == DFMS || op == DFNMS)
        c ^= sb;
    dv x = dread(a, &den), y = dread(b, &den);
    bool three = op == DFMA || op == DFMS || op == DFNMS || op == DFNMA;
    dv z = dread(c, &den);
    u128 dflag = den ? D_DENORM : 0;
    bool any_nan = x.kind == DV_NAN || y.kind == DV_NAN || (three && z.kind == DV_NAN);
    if (any_nan) {
        bool sig = (x.kind == DV_NAN && x.signaling) || (y.kind == DV_NAN && y.signaling) ||
                   (three && z.kind == DV_NAN && z.signaling);
        return (u128)QNAN | D_NAN | (sig ? D_INV : 0) | dflag;
    }
    u128 r;
    if (op == DFA || op == DFS)
        r = dadd(x, y, rn);
    else if (op == DFM)
        r = dmuladd(x, y, NULL, rn);
    else
        r = dmuladd(x, y, &z, rn);
    if ((op == DFNMS || op == DFNMA) && (uint64_t)r != QNAN)
        r ^= (u128)1 << 63;
    return r | dflag;
}
