/**
 * @file strings.c
 * @brief The string instructions of lifted x86-64 code (MOVS, STOS, LODS,
 * CMPS, SCAS, with or without REP): pure functions of guest memory and
 * registers, shared by the program runtime and embedded libraries.
 */
#include <relift/x64/abi.h>
#include <string.h>

/** @brief Reads size (1, 2, 4 or 8) bytes of guest memory at a, little-endian. */
static uint64_t str_ld(const uint8_t *mem, uint64_t a, unsigned size)
{
    uint64_t v = 0;
    memcpy(&v, RL_X64_HOST(mem, a), size);
    return v;
}

/** @brief The RFLAGS bits CF, PF, AF, ZF, SF and OF of `x - y` at size bytes, as CMP gives them. */
static uint64_t str_cmp_flags(uint64_t x, uint64_t y, unsigned size)
{
    unsigned bits = 8 * size;
    uint64_t m = bits == 64 ? ~(uint64_t)0 : ((uint64_t)1 << bits) - 1u;
    uint64_t r = (x - y) & m;
    uint64_t sign = (uint64_t)1 << (bits - 1);
    uint64_t fl = 0;
    fl |= (uint64_t)((x & m) < (y & m));
    fl |= (uint64_t)((__builtin_popcount((unsigned)(r & 0xffu)) & 1) == 0) << 2;
    fl |= (uint64_t)(((x ^ y ^ r) & 0x10u) != 0) << 4;
    fl |= (uint64_t)(r == 0) << 6;
    fl |= (uint64_t)((r & sign) != 0) << 7;
    fl |= (uint64_t)((((x ^ y) & (x ^ r)) & sign) != 0) << 11;
    return fl;
}

/** @brief The mask of size bytes. */
static uint64_t str_mask(unsigned size) { return size == 8 ? ~(uint64_t)0 : ((uint64_t)1 << (8 * size)) - 1u; }

uint64_t rl_x64_str(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax, uint64_t df)
{
    unsigned kind = spec & 15u, rep = (spec >> 4) & 15u, size = (spec >> 8) & 15u;
    uint64_t step = df ? (uint64_t)-(int64_t)size : size;
    uint64_t count = rep ? rcx : 1;
    uint64_t done = 0;
    while (done < count) {
        done++;
        switch (kind) {
        case 0: {
            uint64_t v = str_ld(mem, rsi, size);
            memcpy(RL_X64_HOST(mem, rdi), &v, size);
            rsi += step;
            rdi += step;
            break;
        }
        case 1:
            memcpy(RL_X64_HOST(mem, rdi), &rax, size);
            rdi += step;
            break;
        case 2:
            rsi += step;
            break;
        case 3: {
            uint64_t fl = str_cmp_flags(str_ld(mem, rsi, size), str_ld(mem, rdi, size), size);
            rsi += step;
            rdi += step;
            if ((rep == 1 && !(fl & 0x40u)) || (rep == 2 && (fl & 0x40u)))
                return done;
            break;
        }
        default: {
            uint64_t fl = str_cmp_flags(rax & str_mask(size), str_ld(mem, rdi, size), size);
            rdi += step;
            if ((rep == 1 && !(fl & 0x40u)) || (rep == 2 && (fl & 0x40u)))
                return done;
            break;
        }
        }
    }
    return done;
}

uint64_t rl_x64_strv(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t n, uint64_t rax, uint64_t df)
{
    unsigned kind = spec & 15u, size = (spec >> 8) & 15u;
    if (n == 0)
        return kind == 2 ? rax : 0;
    uint64_t step = df ? (uint64_t)-(int64_t)size : size;
    uint64_t back = (n - 1) * step;
    if (kind == 2) {
        uint64_t v = str_ld(mem, rsi + back, size);
        if (size == 4)
            return v;
        return (rax & ~str_mask(size)) | v;
    }
    if (kind == 3)
        return str_cmp_flags(str_ld(mem, rsi + back, size), str_ld(mem, rdi + back, size), size);
    return str_cmp_flags(rax & str_mask(size), str_ld(mem, rdi + back, size), size);
}
