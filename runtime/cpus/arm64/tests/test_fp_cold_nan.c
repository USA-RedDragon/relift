#define RL_FP_FLAGS 1
#pragma STDC FENV_ACCESS ON

#include "arm64.h"
#include "runner.h"

static uint64_t next_bits(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

#define CHECK_COLD_NAN(tag, operation)                                                                                 \
    TEST(fp_cold_##tag##_nan_payloads_and_flags_match_the_exact_layer)                                                 \
    {                                                                                                                  \
        uint64_t state = UINT64_C(0x9e3779b97f4a7c15);                                                                 \
        rl_arm64_set_fp_flags(1);                                                                                      \
        for (unsigned i = 0; i < 200000; i++)                                                                          \
        {                                                                                                              \
            uint64_t bits = next_bits(&state);                                                                         \
            uint32_t a = (uint32_t)bits, b = (uint32_t)(bits >> 32), fpcr = RL_FPCR_FZ;                                \
            switch (i % 8)                                                                                             \
            {                                                                                                          \
            case 0:                                                                                                    \
                a |= 0x7fc00000u;                                                                                      \
                break;                                                                                                 \
            case 1:                                                                                                    \
                b |= 0x7fc00000u;                                                                                      \
                break;                                                                                                 \
            case 2:                                                                                                    \
                a |= 0x7fc00000u;                                                                                      \
                b |= 0x7fc00000u;                                                                                      \
                break;                                                                                                 \
            case 3:                                                                                                    \
                a |= 0x7fc00000u;                                                                                      \
                b = (b & 0x803fffffu) | 0x7f800001u;                                                                   \
                break;                                                                                                 \
            case 4:                                                                                                    \
                a |= 0x7fc00000u;                                                                                      \
                b &= 0x807fffffu;                                                                                      \
                break;                                                                                                 \
            case 5:                                                                                                    \
                fpcr = 0;                                                                                              \
                break;                                                                                                 \
            case 6:                                                                                                    \
                fpcr |= RL_FPCR_DN;                                                                                    \
                break;                                                                                                 \
            case 7:                                                                                                    \
                fpcr |= (uint32_t)((bits >> 40) & 3u) << 22;                                                           \
                break;                                                                                                 \
            default:                                                                                                   \
                break;                                                                                                 \
            }                                                                                                          \
            rl_host_set_fpcr(fpcr);                                                                                    \
            uint32_t flags = 0;                                                                                        \
            uint32_t expected = operation(a, b, fpcr, &flags);                                                         \
            rl_fp_host_clear();                                                                                        \
            uint32_t result = operation##_cold_fpcr(a, b, fpcr);                                                       \
            uint32_t got_flags = rl_fp_host_flags() & 0x9fu;                                                           \
            CHECK_EQ(result, expected);                                                                                \
            CHECK_EQ(got_flags, flags);                                                                                \
        }                                                                                                              \
        rl_fp_host_clear();                                                                                            \
        rl_arm64_set_fp_flags(0);                                                                                      \
        rl_host_set_fpcr(0);                                                                                           \
    }

CHECK_COLD_NAN(add, rl_fp32_add)
CHECK_COLD_NAN(sub, rl_fp32_sub)
CHECK_COLD_NAN(mul, rl_fp32_mul)
