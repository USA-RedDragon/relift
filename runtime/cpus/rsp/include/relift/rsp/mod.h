/**
 * @file relift/rsp/mod.h
 * @brief The RSP half of relift/mod.h (Nintendo 64 microcode): register bindings by name, vector lanes and DMEM as
 * the lifted code addresses it. RSP microcode has no calling convention, so there is no RL_ARG, RL_FARG, RL_RET,
 * rl_call, rl_stack_alloc or return from an entry hook, and the RSP has no flags a hook names (FLAG is not defined).
 *
 * Bindings, each a typed C variable the body reads and writes and that is written back when it changed:
 * - RL_REG(r, T, n): scalar register r0 to r31 (32 bits; r0 reads 0 and ignores writes) as an integer or a pointer
 *   T (the host pointer to DMEM at the register's address masked to 12 bits), or vector register vr0 to vr31 as a
 *   16-byte T (rl_u128): element 0 in the top 16 bits, element 7 in the low 16.
 *
 * Plain views: R(n) (lvalue, n 1 to 31), VR_LANE(n, k) (the 16-bit element k, 0 to 7, of v<n>), rl_set_vr_lane(n, k, v).
 *
 * Memory: DMEM is 4 KiB of the guest's big-endian bytes; rl_u8 to rl_u64, rl_put_*, rl_str, rl_streq, rl_ptr and
 * rl_guest_addr address it by DMEM address (masked to 12 bits), as the lifted code does. Fields of RL_GUEST_STRUCT
 * are read through a pointer binding in host order: a struct of DMEM is for its 1-byte fields only, use rl_u16 and
 * rl_u32 for the rest.
 */
#ifndef RELIFT_RSP_MOD_H
#define RELIFT_RSP_MOD_H

#define RL_MOD_CPU rsp

#include <relift/rsp/abi.h>
#include <relift/mod.h>

#define RL_RSP_r0 RLK_G, 0
#define RL_RSP_r1 RLK_G, 1
#define RL_RSP_r2 RLK_G, 2
#define RL_RSP_r3 RLK_G, 3
#define RL_RSP_r4 RLK_G, 4
#define RL_RSP_r5 RLK_G, 5
#define RL_RSP_r6 RLK_G, 6
#define RL_RSP_r7 RLK_G, 7
#define RL_RSP_r8 RLK_G, 8
#define RL_RSP_r9 RLK_G, 9
#define RL_RSP_r10 RLK_G, 10
#define RL_RSP_r11 RLK_G, 11
#define RL_RSP_r12 RLK_G, 12
#define RL_RSP_r13 RLK_G, 13
#define RL_RSP_r14 RLK_G, 14
#define RL_RSP_r15 RLK_G, 15
#define RL_RSP_r16 RLK_G, 16
#define RL_RSP_r17 RLK_G, 17
#define RL_RSP_r18 RLK_G, 18
#define RL_RSP_r19 RLK_G, 19
#define RL_RSP_r20 RLK_G, 20
#define RL_RSP_r21 RLK_G, 21
#define RL_RSP_r22 RLK_G, 22
#define RL_RSP_r23 RLK_G, 23
#define RL_RSP_r24 RLK_G, 24
#define RL_RSP_r25 RLK_G, 25
#define RL_RSP_r26 RLK_G, 26
#define RL_RSP_r27 RLK_G, 27
#define RL_RSP_r28 RLK_G, 28
#define RL_RSP_r29 RLK_G, 29
#define RL_RSP_r30 RLK_G, 30
#define RL_RSP_r31 RLK_G, 31
#define RL_RSP_vr0 RLK_V, 0
#define RL_RSP_vr1 RLK_V, 1
#define RL_RSP_vr2 RLK_V, 2
#define RL_RSP_vr3 RLK_V, 3
#define RL_RSP_vr4 RLK_V, 4
#define RL_RSP_vr5 RLK_V, 5
#define RL_RSP_vr6 RLK_V, 6
#define RL_RSP_vr7 RLK_V, 7
#define RL_RSP_vr8 RLK_V, 8
#define RL_RSP_vr9 RLK_V, 9
#define RL_RSP_vr10 RLK_V, 10
#define RL_RSP_vr11 RLK_V, 11
#define RL_RSP_vr12 RLK_V, 12
#define RL_RSP_vr13 RLK_V, 13
#define RL_RSP_vr14 RLK_V, 14
#define RL_RSP_vr15 RLK_V, 15
#define RL_RSP_vr16 RLK_V, 16
#define RL_RSP_vr17 RLK_V, 17
#define RL_RSP_vr18 RLK_V, 18
#define RL_RSP_vr19 RLK_V, 19
#define RL_RSP_vr20 RLK_V, 20
#define RL_RSP_vr21 RLK_V, 21
#define RL_RSP_vr22 RLK_V, 22
#define RL_RSP_vr23 RLK_V, 23
#define RL_RSP_vr24 RLK_V, 24
#define RL_RSP_vr25 RLK_V, 25
#define RL_RSP_vr26 RLK_V, 26
#define RL_RSP_vr27 RLK_V, 27
#define RL_RSP_vr28 RLK_V, 28
#define RL_RSP_vr29 RLK_V, 29
#define RL_RSP_vr30 RLK_V, 30
#define RL_RSP_vr31 RLK_V, 31

/** @brief Binds scalar register r0..r31 or vector register vr0..vr31 as a T named n. */
#define RL_REG(r, T, n) (RL_RSP_##r, T, n)

/** @brief The DMEM offset of address a. */
static inline uint64_t rl_rsp_dmem_(uint64_t a) { return a & (RL_RSP_MEM_SIZE - 1u); }
static inline uint64_t rl_rsp_read_(const uint8_t *mem, uint64_t a, unsigned n)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < n; i++)
        value = (value << 8) | mem[rl_rsp_dmem_(a + i)];
    return value;
}

#define RL_MOD_MIN_(a, b) ((a) < (b) ? (a) : (b))
#define RL_MOD_LD_RLK_G(i, T)                                                                                          \
    __extension__({                                                                                                    \
        uint32_t rl_r_ = (i) == 0 ? 0u : rl_hc->r[(i)];                                                                \
        T rl_t_;                                                                                                       \
        if (RL_MOD_IS_PTR_(T)) {                                                                                       \
            uintptr_t rl_p_ = (uintptr_t)(rl_hm + rl_rsp_dmem_(rl_r_));                                                \
            memcpy(&rl_t_, &rl_p_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_p_));                                           \
        } else if (RL_MOD_IS_REAL_(T)) {                                                                               \
            memcpy(&rl_t_, &rl_r_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_r_));                                           \
        } else {                                                                                                       \
            rl_t_ = (T)(uintptr_t)rl_r_;                                                                                     \
        }                                                                                                              \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_G(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint32_t rl_r_ = 0;                                                                                            \
        if (RL_MOD_IS_PTR_(T))                                                                                         \
            rl_r_ = (uint32_t)rl_rsp_dmem_(rl_mod_addr_(rl_hm, &(val)));                                               \
        else if (RL_MOD_IS_REAL_(T))                                                                                   \
            memcpy(&rl_r_, &(val), RL_MOD_MIN_(sizeof(T), sizeof rl_r_));                                              \
        else                                                                                                           \
            rl_r_ = (uint32_t)(uintptr_t)(val);                                                                        \
        if ((i) != 0)                                                                                                  \
            rl_hc->r[(i)] = rl_r_;                                                                                     \
    } while (0)
#define RL_MOD_LD_RLK_V(i, T)                                                                                          \
    __extension__({                                                                                                    \
        _Static_assert(sizeof(T) == 16, "a vector register binding is a 16-byte type, such as rl_u128");               \
        T rl_t_;                                                                                                       \
        memcpy(&rl_t_, &rl_hc->v[(i)], sizeof rl_t_);                                                                  \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_V(i, T, val)                                                                                     \
    do {                                                                                                               \
        memcpy(&rl_hc->v[(i)], &(val), sizeof(T) < 16 ? sizeof(T) : 16);                                               \
    } while (0)

/** @brief Scalar register r<n> (n 1 to 31), as an lvalue. */
#define R(n) (rl_hc->r[(n)])
/** @brief The 16-bit element k (0 to 7) of vector register v<n>. */
#define VR_LANE(n, k) ((uint16_t)(rl_hc->v[(n)] >> (112 - 16 * (k))))
/** @brief Sets the 16-bit element k (0 to 7) of vector register v<n>; the other elements are kept. */
#define rl_set_vr_lane(n, k, val)                                                                                      \
    (rl_hc->v[(n)] = (rl_hc->v[(n)] & ~((rl_u128)0xFFFFu << (112 - 16 * (k)))) |                                       \
                     ((rl_u128)(uint16_t)(val) << (112 - 16 * (k))))

static inline uint64_t rl_mod_sp_(const rl_ctx *c) { return c->r[29]; }

#undef rl_u8
#undef rl_u16
#undef rl_u32
#undef rl_u64
#undef rl_f32
#undef rl_f64
/** @brief Guest loads of DMEM, as lifted code makes them (big-endian bytes). */
#define rl_u8(a) rl_ld8(rl_hm, rl_rsp_dmem_((uint64_t)(a)))
#define rl_u16(a) ((uint16_t)rl_rsp_read_(rl_hm, (uint64_t)(a), 2))
#define rl_u32(a) ((uint32_t)rl_rsp_read_(rl_hm, (uint64_t)(a), 4))
#define rl_u64(a) rl_rsp_read_(rl_hm, (uint64_t)(a), 8)
#define rl_f32(a) rl_mod_f32_(rl_u32(a))
#define rl_f64(a) rl_mod_f64_(rl_u64(a))

#undef rl_put_u8
#undef rl_put_u16
#undef rl_put_u32
#undef rl_put_u64
#undef rl_put_f32
#undef rl_put_f64
/** @brief Guest stores to DMEM, as lifted code makes them. */
#define rl_put_u8(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 1, (uint64_t)(uint8_t)(v))
#define rl_put_u16(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 2, (uint64_t)(uint16_t)(v))
#define rl_put_u32(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 4, (uint64_t)(uint32_t)(v))
#define rl_put_u64(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 8, (uint64_t)(v))
#define rl_put_f32(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 4, rl_mod_b32_((float)(v)))
#define rl_put_f64(a, v) rl_rsp_put_(rl_hm, (uint64_t)(a), 8, rl_mod_b64_((double)(v)))
static inline void rl_rsp_put_(uint8_t *mem, uint64_t a, unsigned n, uint64_t v)
{
    for (unsigned i = 0; i < n; i++)
        mem[rl_rsp_dmem_(a + i)] = (uint8_t)(v >> ((n - i - 1u) * 8u));
}

#undef rl_ptr
#undef rl_guest_addr
/** @brief The host pointer to DMEM at address a. */
#define rl_ptr(a) ((void *)(rl_hm + rl_rsp_dmem_((uint64_t)(a))))
/** @brief The DMEM address of host pointer p into DMEM. */
#define rl_guest_addr(p) ((uint64_t)((const uint8_t *)(p)-rl_hm))

#undef rl_str
#undef rl_streq
/** @brief Copies the NUL-terminated string at DMEM address a into buf (at most n - 1 bytes and a NUL); returns buf. */
#define rl_str(a, buf, n) rl_rsp_str_(rl_hm, (uint64_t)(a), (buf), (n))
static inline char *rl_rsp_str_(const uint8_t *mem, uint64_t a, char *buf, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && mem[rl_rsp_dmem_(a + i)]; i++)
        buf[i] = (char)mem[rl_rsp_dmem_(a + i)];
    if (n)
        buf[i] = 0;
    return buf;
}
/** @brief Whether the NUL-terminated string at DMEM address a is s. */
#define rl_streq(a, s) rl_rsp_streq_(rl_hm, (uint64_t)(a), (s))
static inline int rl_rsp_streq_(const uint8_t *mem, uint64_t a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (mem[rl_rsp_dmem_(a + i)] != (uint8_t)s[i])
            return 0;
    return mem[rl_rsp_dmem_(a + i)] == 0;
}

/** @brief Puts a hook's return value in v0 (r2) and gives whether to return. */
static inline int rl_mod_finish_(rl_ctx *c, const rl_hook_result *r)
{
    if (r->kind == 1)
        c->r[2] = (uint32_t)r->x;
    return r->ret;
}

#endif
