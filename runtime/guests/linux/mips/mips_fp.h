#ifndef RELIFT_LINUX_MIPS_FP_H
#define RELIFT_LINUX_MIPS_FP_H

#include "../../../cpus/mips/softfloat.h"

typedef struct lx_fp_result {
    uint64_t bits;
    uint32_t status;
} lx_fp_result;

static inline uint32_t lx_fp_status(uint32_t s, unsigned flags)
{
    unsigned sticky = ((s >> 7) & flags) ? 0 : flags;
    return (s & ~UINT32_C(0x3f000)) | (flags << 12) | (sticky << 2);
}

static inline int lx_fp_code(uint32_t s)
{
    unsigned cause = s >> 12;
    if (cause & RL_SF_V) return 7;
    if (cause & RL_SF_Z) return 3;
    if (cause & RL_SF_O) return 4;
    if (cause & RL_SF_U) return 5;
    return 6;
}

static inline bool lx_fp_snan(bool d, uint64_t x)
{
    return rl_sf_classify(d, x) == RL_SF_NAN && rl_sf_frac_msb(d, x);
}

static inline lx_fp_result lx_fp_pack(bool d, uint32_t s, uint64_t bits, unsigned flags)
{
    if (rl_sf_classify(d, bits) == RL_SF_NAN)
        bits = d ? UINT64_C(0x7ff7ffffffffffff) : UINT32_C(0x7fbfffff);
    return (lx_fp_result){bits, lx_fp_status(s, flags)};
}

#define LX_BINARY(name) \
static inline lx_fp_result lx_fp_##name(bool d, uint32_t s, uint64_t x, uint64_t y) \
{ \
    unsigned flags = lx_fp_snan(d, x) || lx_fp_snan(d, y) ? RL_SF_V : 0; \
    uint64_t result = rl_sf_##name(d, x, y, s & 3, &flags); \
    return lx_fp_pack(d, s, result, flags); \
}
LX_BINARY(add)
LX_BINARY(sub)
LX_BINARY(mul)
LX_BINARY(div)
#undef LX_BINARY

static inline lx_fp_result lx_fp_sqrt(bool d, uint32_t s, uint64_t x, uint64_t y)
{
    (void)y;
    unsigned flags = lx_fp_snan(d, x) ? RL_SF_V : 0;
    uint64_t result = rl_sf_sqrt(d, x, s & 3, &flags);
    return lx_fp_pack(d, s, result, flags);
}

static inline lx_fp_result lx_fp_abs(bool d, uint32_t s, uint64_t x, uint64_t y)
{
    (void)y;
    uint64_t sign = UINT64_C(1) << (d ? 63 : 31);
    return lx_fp_pack(d, s, x & ~sign, lx_fp_snan(d, x) ? RL_SF_V : 0);
}

static inline lx_fp_result lx_fp_neg(bool d, uint32_t s, uint64_t x, uint64_t y)
{
    (void)y;
    uint64_t sign = UINT64_C(1) << (d ? 63 : 31);
    return lx_fp_pack(d, s, x ^ sign, lx_fp_snan(d, x) ? RL_SF_V : 0);
}

static inline lx_fp_result lx_fp_convert(bool d, uint32_t s, uint64_t x, uint64_t y)
{
    (void)y;
    unsigned flags = lx_fp_snan(!d, x) ? RL_SF_V : 0;
    uint64_t result = rl_sf_convert(d, x, s & 3, &flags);
    return lx_fp_pack(d, s, result, flags);
}

static inline lx_fp_result lx_fp_from_int(bool d, uint32_t s, uint64_t x, uint64_t y)
{
    (void)y;
    unsigned flags = 0;
    uint64_t result = rl_sf_from_int(d, (int32_t)x, s & 3, &flags);
    return lx_fp_pack(d, s, result, flags);
}

static inline lx_fp_result lx_fp_word(bool d, uint32_t s, uint64_t x, unsigned rm)
{
    unsigned flags = 0;
    uint64_t mag = d ? x & INT64_MAX : x & INT32_MAX;
    int64_t result = mag >= (d ? UINT64_C(0x41f0000000000000) : UINT32_C(0x4f800000))
        ? INT64_MAX : rl_sf_to_int(d, x, rm, &flags);
    if (result < INT32_MIN || result > INT32_MAX) {
        flags = RL_SF_V;
        result = INT32_MAX;
    }
    return (lx_fp_result){(uint32_t)result, lx_fp_status(s, flags)};
}

#define LX_WORD(name, rm) \
static inline lx_fp_result lx_fp_##name(bool d, uint32_t s, uint64_t x, uint64_t y) \
{ \
    (void)y; \
    return lx_fp_word(d, s, x, rm); \
}
LX_WORD(round, RL_SF_RN)
LX_WORD(trunc, RL_SF_RZ)
LX_WORD(ceil, RL_SF_RP)
LX_WORD(floor, RL_SF_RM)
LX_WORD(cvt_w, s & 3)
#undef LX_WORD

static inline uint32_t lx_fp_compare(bool d, uint32_t s, uint64_t x, uint64_t y, unsigned cond)
{
    rl_sf_order order = rl_sf_compare(d, x, y);
    unsigned flags = order == RL_SF_UNORDERED && ((cond & 8) || lx_fp_snan(d, x) || lx_fp_snan(d, y)) ? RL_SF_V : 0;
    unsigned bit = order == RL_SF_UNORDERED ? 1 : order == RL_SF_EQUAL ? 2 : order == RL_SF_LESS ? 4 : 0;
    if ((s >> 7) & flags)
        return lx_fp_status(s, flags);
    unsigned cc = cond >> 4;
    uint32_t mask = UINT32_C(1) << (cc ? 24 + cc : 23);
    return lx_fp_status(s & ~mask, flags) | ((cond & bit) ? mask : 0);
}

#endif
