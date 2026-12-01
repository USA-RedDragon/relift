/**
 * @file test_fp_flags_bounds.c
 * @brief The inline operations of flag-producing programs against the exact layer, result and cumulative FPSR flags,
 * with operands drawn at the bounds the x86-64 FZ pre-checks (rl_fz_pre, rl_fz_pre_fma) draw: sums of two operands at
 * the exponents where an exact sum can be tiny, products and quotients whose exact value lies within a few binades of
 * the smallest normal, fused products whose cancellation lands there, denormal, zero, infinite and NaN operands, near
 * overflow, with FZ on and off. Single operations and sequences whose flags accumulate (read once at the end as MRS
 * FPSR does) are both compared. BOUNDS_N sets the count; the soak script builds the test with a larger one.
 */
#define RL_FP_FLAGS 1
#pragma STDC FENV_ACCESS ON

#include "arm64.h"
#include "runner.h"

#ifndef BOUNDS_N
#define BOUNDS_N 1000000
#endif

static uint64_t g_rng = 0x6A09E667F3BCC908ull;

static uint64_t next(void)
{
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/** @brief The format of a test: fraction bits, bias, and the operations of that width. */
typedef struct {
    unsigned bits, frac;
    int64_t bias;
} fmt;

static const fmt F32 = { 32, 23, 127 }, F64 = { 64, 52, 1023 };

static uint64_t make(const fmt *f, uint64_t sign, int64_t e, uint64_t frac)
{
    uint64_t emax = ((uint64_t)1 << (f->bits - 1 - f->frac)) - 1;
    if (e < 0)
        e = 0;
    if ((uint64_t)e > emax)
        e = (int64_t)emax;
    return (sign << (f->bits - 1)) | ((uint64_t)e << f->frac) | (frac & (((uint64_t)1 << f->frac) - 1));
}

/** @brief A fraction: random, or all ones, zero, one ulp, or with few low bits set, so results land on exact values. */
static uint64_t frac_of(const fmt *f)
{
    uint64_t r = next(), all = ((uint64_t)1 << f->frac) - 1;
    switch (r % 6) {
    case 0: return 0;
    case 1: return all;
    case 2: return 1;
    case 3: return all - 1;
    case 4: return (r >> 8) & 0xFF;
    default: return next() & all;
    }
}

/** @brief A special operand: zeros, infinities, NaNs (quiet and signaling), the smallest normal and its neighbours,
 * denormals, the largest finite, one. */
static uint64_t special(const fmt *f)
{
    uint64_t r = next(), s = r & 1;
    uint64_t one = (uint64_t)1 << f->frac, inf = make(f, 0, 1 << 30, 0);
    switch ((r >> 1) % 12) {
    case 0: return make(f, s, 0, 0);
    case 1: return inf | (s << (f->bits - 1));
    case 2: return inf | (one >> 1) | (s << (f->bits - 1));
    case 3: return inf | 1 | (s << (f->bits - 1));
    case 4: return make(f, s, 1, 0);
    case 5: return make(f, s, 1, 1);
    case 6: return make(f, s, 0, one - 1);
    case 7: return make(f, s, 0, 1);
    case 8: return make(f, s, 0, frac_of(f));
    case 9: return inf - 1 - (r >> 40 & 3);
    case 10: return make(f, s, f->bias, 0);
    default: return make(f, s, 2, frac_of(f));
    }
}

/** @brief A pair of operands for op (0 sum or difference, 1 product, 2 quotient) near the bound of rl_fz_pre. */
static void pick2(const fmt *f, int op, uint64_t *a, uint64_t *b)
{
    uint64_t r = next();
    int64_t d = (int64_t)((r >> 8) % 7) - 3;
    int64_t ea, eb;
    if (r % 8 == 0) {
        *a = special(f);
        *b = (r >> 4) & 1 ? special(f) : make(f, next() & 1, (int64_t)(next() % (2 * f->bias)), frac_of(f));
        if ((r >> 5) & 1) {
            uint64_t t = *a;
            *a = *b;
            *b = t;
        }
        return;
    }
    switch (op) {
    case 0:
        ea = (int64_t)f->frac + 1 + d;
        eb = ea + (int64_t)((r >> 16) % 5) - 2;
        break;
    case 1:
        ea = 1 + (int64_t)((r >> 16) % (uint64_t)(f->bias + 60));
        eb = f->bias + 1 + d - ea;
        break;
    default:
        eb = 1 + (int64_t)((r >> 16) % (uint64_t)(f->bias + 60));
        ea = eb + 2 - f->bias + d;
        break;
    }
    *a = make(f, next() & 1, ea, frac_of(f));
    *b = make(f, next() & 1, eb, frac_of(f));
    if (op == 0 && (r >> 24) % 3 == 0) {
        /* Nearly equal magnitudes of opposite signs: the exact difference is a few units of the smaller exponent. */
        uint64_t m = *a & ~((uint64_t)1 << (f->bits - 1));
        *b = (m + ((r >> 28) % 5) - 2) | ((~*a) & ((uint64_t)1 << (f->bits - 1)));
    }
}

typedef uint64_t (*bin_fast)(uint64_t, uint64_t, uint32_t, uint32_t *);
typedef uint64_t (*bin_slow)(uint64_t, uint64_t, uint32_t, uint32_t *);

#define WRAP2(name, fn, T)                                                                \
    static uint64_t name(uint64_t a, uint64_t b, uint32_t fpcr, uint32_t *fpsr)         \
    {                                                                                     \
        return fn((T)a, (T)b, fpcr, fpsr);                                                \
    }
WRAP2(f_add32, rl_fadd32, uint32_t)
WRAP2(f_sub32, rl_fsub32, uint32_t)
WRAP2(f_mul32, rl_fmul32, uint32_t)
WRAP2(f_div32, rl_fdiv32, uint32_t)
WRAP2(f_add64, rl_fadd64, uint64_t)
WRAP2(f_sub64, rl_fsub64, uint64_t)
WRAP2(f_mul64, rl_fmul64, uint64_t)
WRAP2(f_div64, rl_fdiv64, uint64_t)
WRAP2(s_add32, rl_fp32_add, uint32_t)
WRAP2(s_sub32, rl_fp32_sub, uint32_t)
WRAP2(s_mul32, rl_fp32_mul, uint32_t)
WRAP2(s_div32, rl_fp32_div, uint32_t)
WRAP2(s_add64, rl_fp64_add, uint64_t)
WRAP2(s_sub64, rl_fp64_sub, uint64_t)
WRAP2(s_mul64, rl_fp64_mul, uint64_t)
WRAP2(s_div64, rl_fp64_div, uint64_t)

static uint64_t f_fma32(uint64_t c, uint64_t a, uint64_t b, uint32_t fpcr)
{
    return rl_fmuladd32((uint32_t)c, (uint32_t)a, (uint32_t)b, fpcr, 0);
}
static uint64_t f_fma64(uint64_t c, uint64_t a, uint64_t b, uint32_t fpcr) { return rl_fmuladd64(c, a, b, fpcr, 0); }

/** @brief One operation of a test: its class (0 sum, 1 product, 2 quotient, 3 fused) and its two paths. */
typedef struct {
    const char *name;
    int op;
    const fmt *f;
    bin_fast fast;
    bin_slow slow;
} binop;

static const binop OPS[] = {
    { "fadd32", 0, &F32, f_add32, s_add32 }, { "fsub32", 0, &F32, f_sub32, s_sub32 },
    { "fmul32", 1, &F32, f_mul32, s_mul32 }, { "fdiv32", 2, &F32, f_div32, s_div32 },
    { "fadd64", 0, &F64, f_add64, s_add64 }, { "fsub64", 0, &F64, f_sub64, s_sub64 },
    { "fmul64", 1, &F64, f_mul64, s_mul64 }, { "fdiv64", 2, &F64, f_div64, s_div64 },
};
#define NOPS (sizeof OPS / sizeof OPS[0])

/** @brief Fused operands near rl_fz_pre_fma's bound: products whose exponent sum is near it, the addend often the
 * negated rounded product (cancellation down to the product's rounding error), or a special. */
static void pick3(const fmt *f, uint64_t *c, uint64_t *a, uint64_t *b)
{
    uint64_t r = next();
    int64_t d = (int64_t)((r >> 8) % 7) - 3;
    if (r % 8 == 0) {
        uint64_t v[3] = { special(f), make(f, next() & 1, (int64_t)(next() % (2 * f->bias)), frac_of(f)),
                          make(f, next() & 1, (int64_t)(next() % (2 * f->bias)), frac_of(f)) };
        unsigned k = (unsigned)((r >> 4) % 3);
        *c = v[k];
        *a = v[(k + 1) % 3];
        *b = v[(k + 2) % 3];
        if ((r >> 6) & 1)
            *a = special(f);
        return;
    }
    int64_t sum = (r >> 16) % 4 == 0 ? f->bias + 1 + d : f->bias + 1 + 2 * (int64_t)f->frac + d;
    int64_t ea = 1 + (int64_t)((r >> 20) % (uint64_t)(f->bias + 60));
    *a = make(f, next() & 1, ea, frac_of(f));
    *b = make(f, next() & 1, sum - ea, frac_of(f));
    switch ((r >> 32) % 4) {
    case 0:
    case 1: {
        uint32_t ignore = 0;
        uint64_t p = f->bits == 32 ? rl_fp32_mul((uint32_t)*a, (uint32_t)*b, 0, &ignore)
                                   : rl_fp64_mul(*a, *b, 0, &ignore);
        *c = (p ^ ((uint64_t)1 << (f->bits - 1))) + ((r >> 40) % 3) - 1;
        break;
    }
    case 2: *c = make(f, next() & 1, (int64_t)f->frac + 1 + d, frac_of(f)); break;
    default: *c = (r >> 44) & 1 ? make(f, next() & 1, 0, 0) : make(f, next() & 1, ea + d, frac_of(f)); break;
    }
}

static unsigned check_one(const char *name, uint64_t got, uint32_t flags, uint64_t ref, uint32_t want, uint64_t a,
                          uint64_t b, uint64_t c, uint32_t fpcr, unsigned bad)
{
    if (got == ref && flags == want)
        return bad;
    if (bad < 8)
        fprintf(stderr, "  %s fpcr %#x (%#llx, %#llx, %#llx): %#llx flags %#x, exact %#llx flags %#x\n", name, fpcr,
                (unsigned long long)a, (unsigned long long)b, (unsigned long long)c, (unsigned long long)got, flags,
                (unsigned long long)ref, want);
    return bad + 1;
}

static void begin(uint32_t fpcr)
{
    rl_arm64_set_fp_flags(1);
    rl_host_set_fpcr(fpcr);
}

static void end(void)
{
    rl_fp_host_clear();
    rl_arm64_set_fp_flags(0);
    rl_host_set_fpcr(0);
}

static const uint32_t FPCRS[] = { RL_FPCR_FZ, 0 };

TEST(fp_flags_bounds_binary)
{
    unsigned bad = 0;
    for (unsigned m = 0; m < 2; m++) {
        begin(FPCRS[m]);
        for (unsigned i = 0; i < BOUNDS_N; i++) {
            const binop *o = &OPS[i % NOPS];
            uint64_t a, b;
            pick2(o->f, o->op, &a, &b);
            uint32_t want = 0;
            uint64_t ref = o->slow(a, b, FPCRS[m], &want);
            rl_fp_host_clear();
            uint64_t got = o->fast(a, b, FPCRS[m], 0);
            uint32_t flags = rl_mrs_fpsr_flags(0) & 0x9Fu;
            bad = check_one(o->name, got, flags, ref, want, a, b, 0, FPCRS[m], bad);
        }
        end();
    }
    CHECK_EQ(bad, 0);
}

TEST(fp_flags_bounds_fused)
{
    unsigned bad = 0;
    for (unsigned m = 0; m < 2; m++) {
        begin(FPCRS[m]);
        for (unsigned i = 0; i < BOUNDS_N; i++) {
            const fmt *f = i & 1 ? &F64 : &F32;
            uint64_t a, b, c;
            pick3(f, &c, &a, &b);
            uint32_t want = 0;
            uint64_t ref = f->bits == 32 ? rl_fp32_muladd((uint32_t)c, (uint32_t)a, (uint32_t)b, FPCRS[m], &want)
                                         : rl_fp64_muladd(c, a, b, FPCRS[m], &want);
            rl_fp_host_clear();
            uint64_t got = f->bits == 32 ? f_fma32(c, a, b, FPCRS[m]) : f_fma64(c, a, b, FPCRS[m]);
            uint32_t flags = rl_mrs_fpsr_flags(0) & 0x9Fu;
            bad = check_one(f->bits == 32 ? "fmuladd32" : "fmuladd64", got, flags, ref, want, a, b, c, FPCRS[m], bad);
        }
        end();
    }
    CHECK_EQ(bad, 0);
}

/* Sequences of eight operations of mixed classes, the flags accumulating in the host as in lifted code and read once
 * at the end (MRS FPSR); each result is compared too. */
TEST(fp_flags_bounds_sequences)
{
    unsigned bad = 0;
    for (unsigned m = 0; m < 2; m++) {
        begin(FPCRS[m]);
        for (unsigned i = 0; i < BOUNDS_N / 8; i++) {
            uint32_t want = 0;
            rl_fp_host_clear();
            for (unsigned k = 0; k < 8; k++) {
                uint64_t r = next();
                if (r % 5 == 0) {
                    const fmt *f = (r >> 3) & 1 ? &F64 : &F32;
                    uint64_t a, b, c;
                    pick3(f, &c, &a, &b);
                    uint64_t ref = f->bits == 32
                                       ? rl_fp32_muladd((uint32_t)c, (uint32_t)a, (uint32_t)b, FPCRS[m], &want)
                                       : rl_fp64_muladd(c, a, b, FPCRS[m], &want);
                    uint64_t got = f->bits == 32 ? f_fma32(c, a, b, FPCRS[m]) : f_fma64(c, a, b, FPCRS[m]);
                    bad = check_one("seq fmuladd", got, want, ref, want, a, b, c, FPCRS[m], bad);
                } else {
                    const binop *o = &OPS[(r >> 3) % NOPS];
                    uint64_t a, b;
                    pick2(o->f, o->op, &a, &b);
                    uint64_t ref = o->slow(a, b, FPCRS[m], &want);
                    uint64_t got = o->fast(a, b, FPCRS[m], 0);
                    bad = check_one(o->name, got, want, ref, want, a, b, 0, FPCRS[m], bad);
                }
            }
            uint32_t flags = rl_mrs_fpsr_flags(0) & 0x9Fu;
            bad = check_one("sequence flags", 0, flags, 0, want, 0, 0, 0, FPCRS[m], bad);
        }
        end();
    }
    CHECK_EQ(bad, 0);
}

/* A NaN result: the host raises invalid (IE) exactly where A64 raises IOC, so the flags the host op raised before the
 * exact path recomputes the NaN are A64's. Every pairing of quiet and signaling NaNs, infinities and zeros. */
TEST(fp_flags_bounds_nan_invalid)
{
    static const uint32_t v32[] = { 0x7FC00000u, 0xFFC00001u, 0x7F800001u, 0xFFA00000u, 0x7F800000u, 0xFF800000u,
                                    0, 0x80000000u, 0x3F800000u, 0x00000001u };
    static const uint64_t v64[] = { 0x7FF8000000000000ull, 0xFFF8000000000001ull, 0x7FF0000000000001ull,
                                    0xFFF4000000000000ull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0,
                                    0x8000000000000000ull, 0x3FF0000000000000ull, 1 };
    unsigned bad = 0, n = sizeof v32 / sizeof v32[0];
    for (unsigned m = 0; m < 2; m++) {
        begin(FPCRS[m]);
        for (unsigned o = 0; o < NOPS; o++)
            for (unsigned i = 0; i < n; i++)
                for (unsigned j = 0; j < n; j++) {
                    uint64_t a = OPS[o].f->bits == 32 ? v32[i] : v64[i], b = OPS[o].f->bits == 32 ? v32[j] : v64[j];
                    uint32_t want = 0;
                    uint64_t ref = OPS[o].slow(a, b, FPCRS[m], &want);
                    rl_fp_host_clear();
                    uint64_t got = OPS[o].fast(a, b, FPCRS[m], 0);
                    bad = check_one(OPS[o].name, got, rl_mrs_fpsr_flags(0) & 0x9Fu, ref, want, a, b, 0, FPCRS[m], bad);
                }
        for (unsigned w = 0; w < 2; w++)
            for (unsigned i = 0; i < n; i++)
                for (unsigned j = 0; j < n; j++)
                    for (unsigned k = 0; k < n; k++) {
                        uint64_t c = w ? v64[i] : v32[i], a = w ? v64[j] : v32[j], b = w ? v64[k] : v32[k];
                        uint32_t want = 0;
                        uint64_t ref = w ? rl_fp64_muladd(c, a, b, FPCRS[m], &want)
                                         : rl_fp32_muladd((uint32_t)c, (uint32_t)a, (uint32_t)b, FPCRS[m], &want);
                        rl_fp_host_clear();
                        uint64_t got = w ? f_fma64(c, a, b, FPCRS[m]) : f_fma32(c, a, b, FPCRS[m]);
                        bad = check_one(w ? "fmuladd64" : "fmuladd32", got, rl_mrs_fpsr_flags(0) & 0x9Fu, ref, want, a,
                                        b, c, FPCRS[m], bad);
                    }
        end();
    }
    CHECK_EQ(bad, 0);
}

/* Narrowing conversion under FZ: operands at and around 2^-126, the smallest single normal, from below and above. */
TEST(fp_flags_bounds_narrow)
{
    unsigned bad = 0;
    for (unsigned m = 0; m < 2; m++) {
        begin(FPCRS[m]);
        for (unsigned i = 0; i < BOUNDS_N / 4; i++) {
            uint64_t r = next();
            uint64_t a = (0x3810000000000000ull + (int64_t)((r >> 4) % 4096) - 2048 +
                          (((r >> 16) % 5) - 2) * 0x0010000000000000ull) |
                         ((r & 1) << 63);
            if (r % 7 == 0)
                a = special(&F64);
            uint32_t want = 0;
            uint64_t ref = rl_fp_convert(a, 64, 32, RL_RM_FPCR, FPCRS[m], &want);
            rl_fp_host_clear();
            uint64_t got = rl_fcvt(a, 64, 32, RL_RM_FPCR, FPCRS[m], 0);
            bad = check_one("fcvt 64->32", got, rl_mrs_fpsr_flags(0) & 0x9Fu, ref, want, a, 0, 0, FPCRS[m], bad);
        }
        end();
    }
    CHECK_EQ(bad, 0);
}
