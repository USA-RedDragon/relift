/**
 * @file test_vfp.c
 * @brief The whole-register vector FADD, FSUB and FMUL helpers (rl_vfadd32x4 and the rest, the lifter's arm64.vf*
 * intrinsics) against the scalar helpers lane by lane: every lane must be the scalar result bit for bit, for operands
 * at the edges (zeros, denormals, the smallest normal, infinities, quiet and signaling NaNs, the largest finite) and
 * random ones, with FPCR zero, FZ, DN, FZ with DN and each rounding mode. The packed path is taken only where every
 * lane would take the scalar fast path, so the two agree by construction; this checks it on the bits.
 */
#include "arm64.h"
#include "runner.h"

#include <relift/arm64/abi.h>

#include <string.h>

static const uint32_t edge32[] = { 0x00000000u, 0x80000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x80800000u,
                                   0x00800001u, 0x01000000u, 0x0C000000u, 0x34000000u, 0x3F800000u, 0xBF800000u,
                                   0x3F7FFFFFu, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u,
                                   0x7F800001u, 0xFFC12345u, 0x40490FDBu, 0x1F800000u, 0x20000000u, 0x5F800000u };
static const uint64_t edge64[] = { 0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull,
                                   0x000FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x8010000000000000ull,
                                   0x0010000000000001ull, 0x0020000000000000ull, 0x3FF0000000000000ull,
                                   0xBFF0000000000000ull, 0x7FEFFFFFFFFFFFFFull, 0x7FF0000000000000ull,
                                   0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
                                   0x2000000000000000ull, 0x1FF0000000000000ull, 0x400921FB54442D18ull };

static const uint32_t fpcrs[] = { 0, RL_FPCR_FZ, RL_FPCR_DN, RL_FPCR_FZ | RL_FPCR_DN, 1u << 22, 2u << 22, 3u << 22 };

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t next(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static uint32_t pick32(void)
{
    uint64_t r = next();
    return r & 1 ? edge32[(r >> 1) % (sizeof edge32 / sizeof *edge32)] : (uint32_t)(r >> 8);
}

static uint64_t pick64(void)
{
    uint64_t r = next();
    return r & 1 ? edge64[(r >> 1) % (sizeof edge64 / sizeof *edge64)] : next();
}

typedef uint32_t (*scal32)(uint32_t, uint32_t, uint32_t, uint32_t *);
typedef uint64_t (*scal64)(uint64_t, uint64_t, uint32_t, uint32_t *);
typedef rl_u128 (*vec)(rl_u128, rl_u128, uint32_t);

static int check32(vec v, scal32 s, const char *name)
{
    int bad = 0;
    for (size_t f = 0; f < sizeof fpcrs / sizeof *fpcrs; f++)
        for (int k = 0; k < 20000; k++) {
            /* An arm64 host computes in its own FPCR, the guest's while lifted code runs: the scalar reference too. */
            rl_host_set_fpcr(fpcrs[f]);
            uint32_t a[4], b[4], want[4], got[4];
            for (int i = 0; i < 4; i++)
                a[i] = pick32();
            for (int i = 0; i < 4; i++) {
                b[i] = k & 1 ? pick32() : a[(i + 1) & 3] ^ (uint32_t)(next() & 3);
                want[i] = s(a[i], b[i], fpcrs[f], 0);
            }
            rl_u128 va, vb;
            memcpy(&va, a, 16);
            memcpy(&vb, b, 16);
            rl_u128 r = v(va, vb, fpcrs[f]);
            memcpy(got, &r, 16);
            if (memcmp(got, want, 16) && bad++ < 4)
                fprintf(stderr, "%s fpcr %08x lane mismatch: %08x %08x %08x %08x vs %08x %08x %08x %08x\n", name,
                        fpcrs[f], got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
        }
    rl_host_set_fpcr(0);
    return bad;
}

static int check64(vec v, scal64 s, const char *name)
{
    int bad = 0;
    for (size_t f = 0; f < sizeof fpcrs / sizeof *fpcrs; f++)
        for (int k = 0; k < 20000; k++) {
            /* An arm64 host computes in its own FPCR, the guest's while lifted code runs: the scalar reference too. */
            rl_host_set_fpcr(fpcrs[f]);
            uint64_t a[2], b[2], want[2], got[2];
            for (int i = 0; i < 2; i++)
                a[i] = pick64();
            for (int i = 0; i < 2; i++) {
                b[i] = k & 1 ? pick64() : a[i ^ 1] ^ (next() & 3);
                want[i] = s(a[i], b[i], fpcrs[f], 0);
            }
            rl_u128 va, vb;
            memcpy(&va, a, 16);
            memcpy(&vb, b, 16);
            rl_u128 r = v(va, vb, fpcrs[f]);
            memcpy(got, &r, 16);
            if (memcmp(got, want, 16) && bad++ < 4)
                fprintf(stderr, "%s fpcr %08x mismatch: %016llx %016llx vs %016llx %016llx\n", name, fpcrs[f],
                        (unsigned long long)got[0], (unsigned long long)got[1], (unsigned long long)want[0],
                        (unsigned long long)want[1]);
        }
    rl_host_set_fpcr(0);
    return bad;
}

static uint32_t s_add32(uint32_t a, uint32_t b, uint32_t f, uint32_t *p) { return rl_fadd32(a, b, f, p); }
static uint32_t s_sub32(uint32_t a, uint32_t b, uint32_t f, uint32_t *p) { return rl_fsub32(a, b, f, p); }
static uint32_t s_mul32(uint32_t a, uint32_t b, uint32_t f, uint32_t *p) { return rl_fmul32(a, b, f, p); }
static uint32_t s_div32(uint32_t a, uint32_t b, uint32_t f, uint32_t *p) { return rl_fdiv32(a, b, f, p); }
static uint64_t s_add64(uint64_t a, uint64_t b, uint32_t f, uint32_t *p) { return rl_fadd64(a, b, f, p); }
static uint64_t s_sub64(uint64_t a, uint64_t b, uint32_t f, uint32_t *p) { return rl_fsub64(a, b, f, p); }
static uint64_t s_mul64(uint64_t a, uint64_t b, uint32_t f, uint32_t *p) { return rl_fmul64(a, b, f, p); }

TEST(vfp_lanes_are_the_scalar_helpers_results)
{
    CHECK_EQ(check32(rl_vfadd32x4, s_add32, "fadd.4s"), 0);
    CHECK_EQ(check32(rl_vfsub32x4, s_sub32, "fsub.4s"), 0);
    CHECK_EQ(check32(rl_vfmul32x4, s_mul32, "fmul.4s"), 0);
    CHECK_EQ(check32(rl_vfdiv32x4, s_div32, "fdiv.4s"), 0);
    CHECK_EQ(check64(rl_vfadd64x2, s_add64, "fadd.2d"), 0);
    CHECK_EQ(check64(rl_vfsub64x2, s_sub64, "fsub.2d"), 0);
    CHECK_EQ(check64(rl_vfmul64x2, s_mul64, "fmul.2d"), 0);
}

TEST(vfp_pairwise_add_preserves_lane_and_nan_order)
{
    for (size_t f = 0; f < sizeof fpcrs / sizeof *fpcrs; f++) {
        rl_host_set_fpcr(fpcrs[f]);
        for (int k = 0; k < 2000; k++) {
            uint32_t x[8] = { 0x7FC00011u, 0x7FC00022u, 0x7FC00033u, 0x7F800044u,
                              0x7F800055u, 0x7F800066u, 0x00000001u, 0x80000000u };
            uint64_t y[4] = { 0x7FF8000000000011ull, 0x7FF8000000000022ull,
                              0x7FF8000000000033ull, 0x7FF0000000000044ull };
            if (k) {
                for (int i = 0; i < 8; i++)
                    x[i] = pick32();
                for (int i = 0; i < 4; i++)
                    y[i] = pick64();
            }
            rl_u128 a, b;
            memcpy(&a, x, 16);
            memcpy(&b, x + 4, 16);
            rl_u128 r = rl_vfaddp32x4(a, b, fpcrs[f]);
            for (int i = 0; i < 4; i++)
                CHECK_EQ((uint32_t)(r >> (i * 32)), rl_fadd32(x[2 * i], x[2 * i + 1], fpcrs[f], 0));
            r = rl_vfaddp32x2(a, b, fpcrs[f]);
            CHECK_EQ((uint32_t)r, rl_fadd32(x[0], x[1], fpcrs[f], 0));
            CHECK_EQ((uint32_t)(r >> 32), rl_fadd32(x[4], x[5], fpcrs[f], 0));
            CHECK_EQ((uint64_t)(r >> 64), 0);
            memcpy(&a, y, 16);
            memcpy(&b, y + 2, 16);
            r = rl_vfaddp64x2(a, b, fpcrs[f]);
            for (int i = 0; i < 2; i++)
                CHECK_EQ((uint64_t)(r >> (i * 64)), rl_fadd64(y[2 * i], y[2 * i + 1], fpcrs[f], 0));
        }
    }
    rl_host_set_fpcr(0);
}

TEST(vfp_known_lanes)
{
    uint32_t a[4] = { 0x3F800000u, 0x40000000u, 0x00400000u, 0x7F800000u };
    uint32_t b[4] = { 0x40000000u, 0x40400000u, 0x3F800000u, 0x00000000u };
    rl_u128 va, vb, r;
    memcpy(&va, a, 16);
    memcpy(&vb, b, 16);
    uint32_t out[4];
    r = rl_vfmul32x4(va, vb, 0);
    memcpy(out, &r, 16);
    CHECK_EQ(out[0], 0x40000000u);
    CHECK_EQ(out[1], 0x40C00000u);
    CHECK_EQ(out[2], 0x00400000u);
    CHECK_EQ(out[3], 0x7FC00000u);
    rl_host_set_fpcr(RL_FPCR_FZ);
    r = rl_vfmul32x4(va, vb, RL_FPCR_FZ);
    rl_host_set_fpcr(0);
    memcpy(out, &r, 16);
    CHECK_EQ(out[2], 0x00000000u);
}
