#include "arm64.h"
#include "runner.h"

static const uint32_t values32[] = {
    0x7fc00001u, 0xffe12345u, 0x7f800001u, 0xff800002u, 0, 0x80000000u,
    1, 0x807fffffu, 0x00800000u, 0x3f800000u, 0x7f800000u, 0xff800000u,
};
static const uint64_t values64[] = {
    UINT64_C(0x7ff8000000000001), UINT64_C(0xfffc0000deadbeef), UINT64_C(0x7ff0000000000001),
    UINT64_C(0xfff0000000000002), 0, UINT64_C(0x8000000000000000), 1, UINT64_C(0x800fffffffffffff),
    UINT64_C(0x0010000000000000), UINT64_C(0x3ff0000000000000),
    UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000),
};
static const uint32_t modes[] = {
    0, RL_FPCR_FZ, RL_FPCR_DN, RL_FPCR_FZ | RL_FPCR_DN, 1u << 22, 2u << 22,
    3u << 22, RL_FPCR_FZ | (3u << 22), RL_FPCR_AHP | RL_FPCR_FZ,
};

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define SWEEP(name, fast, exact, T, values)                              \
    TEST(name)                                                          \
    {                                                                   \
        uint64_t got_sum = 0, want_sum = 0;                              \
        for (unsigned m = 0; m < N(modes); ++m)                          \
            for (unsigned i = 0; i < N(values); ++i)                     \
                for (unsigned j = 0; j < N(values); ++j) {               \
                    uint32_t flags = 0;                                 \
                    T want = exact(values[i], values[j], modes[m], &flags); \
                    rl_host_set_fpcr(modes[m]);                          \
                    T got = fast(values[i], values[j], modes[m], NULL);  \
                    rl_host_set_fpcr(0);                                 \
                    got_sum += (uint64_t)got;                            \
                    want_sum += (uint64_t)want;                          \
                    CHECK_EQ(got, want);                                 \
                }                                                       \
        CHECK_EQ(got_sum, want_sum);                                    \
    }

SWEEP(inline_add32_preserves_architectural_nan_payloads, rl_fadd32, rl_fp32_add, uint32_t, values32)
SWEEP(inline_sub32_preserves_architectural_nan_payloads, rl_fsub32, rl_fp32_sub, uint32_t, values32)
SWEEP(inline_mul32_preserves_architectural_nan_payloads, rl_fmul32, rl_fp32_mul, uint32_t, values32)
SWEEP(inline_div32_preserves_architectural_nan_payloads, rl_fdiv32, rl_fp32_div, uint32_t, values32)
SWEEP(inline_add64_preserves_architectural_nan_payloads, rl_fadd64, rl_fp64_add, uint64_t, values64)
SWEEP(inline_sub64_preserves_architectural_nan_payloads, rl_fsub64, rl_fp64_sub, uint64_t, values64)
SWEEP(inline_mul64_preserves_architectural_nan_payloads, rl_fmul64, rl_fp64_mul, uint64_t, values64)
SWEEP(inline_div64_preserves_architectural_nan_payloads, rl_fdiv64, rl_fp64_div, uint64_t, values64)
