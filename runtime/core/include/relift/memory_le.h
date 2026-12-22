/** @file memory_le.h
 * @brief Unaligned accesses to a little-endian guest byte window. */
#ifndef RELIFT_MEMORY_LE_H
#define RELIFT_MEMORY_LE_H

#include <relift/abi_core.h>

static inline uint8_t rl_ld8(const uint8_t *mem, uint64_t a) { return mem[a]; }
static inline void rl_st8(uint8_t *mem, uint64_t a, uint8_t v) { mem[a] = v; }

static inline uint16_t rl_ld16(const uint8_t *mem, uint64_t a)
{
    uint16_t v;
    memcpy(&v, mem + a, sizeof v);
    return RL_HOST_BE ? __builtin_bswap16(v) : v;
}

static inline void rl_st16(uint8_t *mem, uint64_t a, uint16_t v)
{
    if (RL_HOST_BE)
        v = __builtin_bswap16(v);
    memcpy(mem + a, &v, sizeof v);
}

static inline uint32_t rl_ld32(const uint8_t *mem, uint64_t a)
{
    uint32_t v;
    memcpy(&v, mem + a, sizeof v);
    return RL_HOST_BE ? __builtin_bswap32(v) : v;
}

static inline void rl_st32(uint8_t *mem, uint64_t a, uint32_t v)
{
    if (RL_HOST_BE)
        v = __builtin_bswap32(v);
    memcpy(mem + a, &v, sizeof v);
}

static inline uint64_t rl_ld64(const uint8_t *mem, uint64_t a)
{
    uint64_t v;
    memcpy(&v, mem + a, sizeof v);
    return RL_HOST_BE ? __builtin_bswap64(v) : v;
}

static inline void rl_st64(uint8_t *mem, uint64_t a, uint64_t v)
{
    if (RL_HOST_BE)
        v = __builtin_bswap64(v);
    memcpy(mem + a, &v, sizeof v);
}

static inline rl_u128 rl_ld128(const uint8_t *mem, uint64_t a)
{
    uint64_t lo = rl_ld64(mem, a), hi = rl_ld64(mem, a + 8);
#ifdef __SIZEOF_INT128__
    return ((rl_u128)hi << 64) | lo;
#else
    return (rl_u128){lo, hi};
#endif
}

static inline void rl_st128(uint8_t *mem, uint64_t a, rl_u128 v)
{
#ifdef __SIZEOF_INT128__
    rl_st64(mem, a, (uint64_t)v);
    rl_st64(mem, a + 8, (uint64_t)(v >> 64));
#else
    rl_st64(mem, a, v.lo);
    rl_st64(mem, a + 8, v.hi);
#endif
}
#endif
