/**
 * @file relift/mips/mod.h
 * @brief The VR4300 half of relift/mod.h (Nintendo 64): register bindings by name and by the o32 calling convention,
 * guest memory as the lifted code addresses it, and the return of a hook that ends the function.
 *
 * Bindings, each a typed C variable the body reads and writes and that is written back when it changed:
 * - RL_REG(r, T, n): register r, by number (r0 to r31) or o32 name (zero at v0 v1 a0..a3 t0..t9 s0..s7 k0 k1 gp sp
 *   fp or s8 ra), hi, lo (64-bit, as the register holds it) and f0 to f31 (the FR = 1 view: 64 bits). An integer T
 *   of 4 bytes is written back sign-extended to 64 bits, as the VR4300 keeps a 32-bit value; a smaller or larger T
 *   as its C conversion gives. A float bound to a general register or to an f register holds the low 32 bits (a
 *   float written to an f register clears its upper half, as the lifted code does), a double the 64 bits.
 *   A binding of pointer type T holds the host pointer to the register's address in RDRAM (the address masked to
 *   its physical 29 bits); written back as the kseg0 address of the pointer.
 * - RL_ARG(i, T, n): the i-th integer or pointer argument, a0 to a3 (RL_HOOK_ENTRY).
 * - RL_FARG(i, T, n): the i-th floating-point argument, f12 and f14, float or double by T, for a function whose
 *   leading arguments are all floating point (RL_HOOK_ENTRY).
 * - RL_RET(T, n): the result, v0 or (for float and double T) f0 (RL_HOOK_RETURN). RL_HOOK_RETURN runs before the
 *   function's `jr ra`, so before the instruction in its delay slot: a result the slot sets is not seen yet, and a
 *   result the body writes is overwritten by it.
 *
 * Plain views: R(n) (lvalue, n 1 to 31; r0 reads 0), HI, LO (lvalues), SP, RA (lvalues), F32(n), F64(n) (values of f<n>),
 * rl_set_f32(n, val), rl_set_f64(n, val).
 *
 * Flags: the VR4300 has no flags register. FLAG(C) is the FPU condition bit (FCR31 bit 23, set by c.cond.fmt and read
 * by bc1t and bc1f) and rl_set_flag(C, v) sets it; no other flag name exists.
 *
 * Memory: RDRAM is kept as host-order 32-bit words (a byte at address ^ 3, a halfword at ^ 2, a doubleword as its
 * two words in address order), so rl_u8 to rl_u64, rl_f32, rl_f64, rl_put_*, rl_str, rl_streq, rl_ptr, rl_guest_addr
 * and the fields of RL_GUEST_STRUCT here address RDRAM as the lifted code does: the argument is a guest address of
 * kseg0, kseg1 or a physical RDRAM address (masked to 29 bits); device registers are not reachable. RL_FIELD takes
 * fields of 1, 2 or 4 bytes at an offset of the 4-byte aligned struct; use rl_u64 for a doubleword. A pointer
 * binding is for RL_GUEST_STRUCT and for 4-byte words only: byte and halfword accesses through it are not
 * swapped, use rl_u8 and rl_u16.
 *
 * Calls: rl_call(fn, args...) runs the guest function at guest address fn (RL_ADDR) with a0 to a3 from the integer
 * args, through dispatch as a JAL would, and returns its v0 (32-bit, sign-extended); rl_call_f32 and rl_call_f64 return
 * its f0. Every register, the callee's cycles aside, is as before afterwards. The callee runs below the stack
 * pointer (below what rl_stack_alloc reserved). Rules: the callee runs arbitrary guest code, so a hook must not
 * call a function that reaches the same hook again; and the callee must return, an exception taken out of it, a
 * thread exit or a stop ends the process.
 */
#ifndef RELIFT_MIPS_MOD_H
#define RELIFT_MIPS_MOD_H

#define RL_MOD_CPU mips

#include <relift/mips/abi.h>
#include <relift/mod.h>

#define RL_MIPS_r0 RLK_G, 0
#define RL_MIPS_r1 RLK_G, 1
#define RL_MIPS_r2 RLK_G, 2
#define RL_MIPS_r3 RLK_G, 3
#define RL_MIPS_r4 RLK_G, 4
#define RL_MIPS_r5 RLK_G, 5
#define RL_MIPS_r6 RLK_G, 6
#define RL_MIPS_r7 RLK_G, 7
#define RL_MIPS_r8 RLK_G, 8
#define RL_MIPS_r9 RLK_G, 9
#define RL_MIPS_r10 RLK_G, 10
#define RL_MIPS_r11 RLK_G, 11
#define RL_MIPS_r12 RLK_G, 12
#define RL_MIPS_r13 RLK_G, 13
#define RL_MIPS_r14 RLK_G, 14
#define RL_MIPS_r15 RLK_G, 15
#define RL_MIPS_r16 RLK_G, 16
#define RL_MIPS_r17 RLK_G, 17
#define RL_MIPS_r18 RLK_G, 18
#define RL_MIPS_r19 RLK_G, 19
#define RL_MIPS_r20 RLK_G, 20
#define RL_MIPS_r21 RLK_G, 21
#define RL_MIPS_r22 RLK_G, 22
#define RL_MIPS_r23 RLK_G, 23
#define RL_MIPS_r24 RLK_G, 24
#define RL_MIPS_r25 RLK_G, 25
#define RL_MIPS_r26 RLK_G, 26
#define RL_MIPS_r27 RLK_G, 27
#define RL_MIPS_r28 RLK_G, 28
#define RL_MIPS_r29 RLK_G, 29
#define RL_MIPS_r30 RLK_G, 30
#define RL_MIPS_r31 RLK_G, 31
#define RL_MIPS_zero RLK_G, 0
#define RL_MIPS_at RLK_G, 1
#define RL_MIPS_v0 RLK_G, 2
#define RL_MIPS_v1 RLK_G, 3
#define RL_MIPS_a0 RLK_G, 4
#define RL_MIPS_a1 RLK_G, 5
#define RL_MIPS_a2 RLK_G, 6
#define RL_MIPS_a3 RLK_G, 7
#define RL_MIPS_t0 RLK_G, 8
#define RL_MIPS_t1 RLK_G, 9
#define RL_MIPS_t2 RLK_G, 10
#define RL_MIPS_t3 RLK_G, 11
#define RL_MIPS_t4 RLK_G, 12
#define RL_MIPS_t5 RLK_G, 13
#define RL_MIPS_t6 RLK_G, 14
#define RL_MIPS_t7 RLK_G, 15
#define RL_MIPS_s0 RLK_G, 16
#define RL_MIPS_s1 RLK_G, 17
#define RL_MIPS_s2 RLK_G, 18
#define RL_MIPS_s3 RLK_G, 19
#define RL_MIPS_s4 RLK_G, 20
#define RL_MIPS_s5 RLK_G, 21
#define RL_MIPS_s6 RLK_G, 22
#define RL_MIPS_s7 RLK_G, 23
#define RL_MIPS_t8 RLK_G, 24
#define RL_MIPS_t9 RLK_G, 25
#define RL_MIPS_k0 RLK_G, 26
#define RL_MIPS_k1 RLK_G, 27
#define RL_MIPS_gp RLK_G, 28
#define RL_MIPS_sp RLK_G, 29
#define RL_MIPS_fp RLK_G, 30
#define RL_MIPS_ra RLK_G, 31
#define RL_MIPS_s8 RLK_G, 30
#define RL_MIPS_hi RLK_G, 32
#define RL_MIPS_lo RLK_G, 33
#define RL_MIPS_f0 RLK_F, 0
#define RL_MIPS_f1 RLK_F, 1
#define RL_MIPS_f2 RLK_F, 2
#define RL_MIPS_f3 RLK_F, 3
#define RL_MIPS_f4 RLK_F, 4
#define RL_MIPS_f5 RLK_F, 5
#define RL_MIPS_f6 RLK_F, 6
#define RL_MIPS_f7 RLK_F, 7
#define RL_MIPS_f8 RLK_F, 8
#define RL_MIPS_f9 RLK_F, 9
#define RL_MIPS_f10 RLK_F, 10
#define RL_MIPS_f11 RLK_F, 11
#define RL_MIPS_f12 RLK_F, 12
#define RL_MIPS_f13 RLK_F, 13
#define RL_MIPS_f14 RLK_F, 14
#define RL_MIPS_f15 RLK_F, 15
#define RL_MIPS_f16 RLK_F, 16
#define RL_MIPS_f17 RLK_F, 17
#define RL_MIPS_f18 RLK_F, 18
#define RL_MIPS_f19 RLK_F, 19
#define RL_MIPS_f20 RLK_F, 20
#define RL_MIPS_f21 RLK_F, 21
#define RL_MIPS_f22 RLK_F, 22
#define RL_MIPS_f23 RLK_F, 23
#define RL_MIPS_f24 RLK_F, 24
#define RL_MIPS_f25 RLK_F, 25
#define RL_MIPS_f26 RLK_F, 26
#define RL_MIPS_f27 RLK_F, 27
#define RL_MIPS_f28 RLK_F, 28
#define RL_MIPS_f29 RLK_F, 29
#define RL_MIPS_f30 RLK_F, 30
#define RL_MIPS_f31 RLK_F, 31

/** @brief Binds register r (r0..r31 or o32 name, hi, lo, f0..f31) as a T named n. */
#define RL_REG(r, T, n) (RL_MIPS_##r, T, n)
/** @brief Binds the i-th integer or pointer argument (a0..a3) as a T named n. */
#define RL_ARG(i, T, n) (RLK_G, 4 + (i), T, n)
/** @brief Binds the i-th floating-point argument (f12, f14) as a T (float or double) named n. */
#define RL_FARG(i, T, n) (RLK_F, 12 + 2 * (i), T, n)
/** @brief Binds the result (v0, or f0 for float and double) as a T named n. */
#define RL_RET(T, n) (RLK_R, 0, T, n)

/** @brief The RDRAM offset of guest address a: the physical 29 bits of a kseg0, kseg1 or physical address. */
static inline uint64_t rl_mips_phys_(uint64_t a) { return (uint32_t)a & 0x1FFFFFFFu; }
/** @brief The kseg0 address of RDRAM offset a, sign-extended as the VR4300 holds it. */
static inline uint64_t rl_mips_k0_(uint64_t a) { return (uint64_t)(int64_t)(int32_t)(0x80000000u | (uint32_t)a); }

static inline uint64_t *rl_mips_gp_(rl_ctx *c, int i) { return i == 32 ? &c->hi : i == 33 ? &c->lo : &c->r[i]; }
static inline void rl_mips_put_gp_(rl_ctx *c, int i, uint64_t v)
{
    if (i != 0)
        *rl_mips_gp_(c, i) = v;
}

#define RL_MOD_MIN_(a, b) ((a) < (b) ? (a) : (b))
#define RL_MOD_LD_RLK_G(i, T)                                                                                          \
    __extension__({                                                                                                    \
        _Static_assert(!RL_MOD_IS_REAL_(T) || sizeof(T) >= 4,                                                          \
                       "a float or double binding of a general register: bind a float to an f register or use 4 or 8 bytes"); \
        uint64_t rl_r_ = *rl_mips_gp_(rl_hc, (i));                                                                     \
        T rl_t_;                                                                                                       \
        if (RL_MOD_IS_PTR_(T)) {                                                                                       \
            uintptr_t rl_p_ = (uintptr_t)(rl_hm + rl_mips_phys_(rl_r_));                                               \
            memcpy(&rl_t_, &rl_p_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_p_));                                           \
        } else if (RL_MOD_IS_REAL_(T)) {                                                                               \
            memcpy(&rl_t_, &rl_r_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_r_));                                           \
        } else {                                                                                                       \
            rl_t_ = (T)rl_r_;                                                                                          \
        }                                                                                                              \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_G(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint64_t rl_r_ = 0;                                                                                            \
        if (RL_MOD_IS_PTR_(T))                                                                                         \
            rl_r_ = rl_mips_k0_(rl_mod_addr_(rl_hm, &(val)));                                                          \
        else if (RL_MOD_IS_REAL_(T))                                                                                   \
            memcpy(&rl_r_, &(val), RL_MOD_MIN_(sizeof(T), sizeof rl_r_));                                              \
        else if (sizeof(T) == 4)                                                                                       \
            rl_r_ = (uint64_t)(int64_t)(int32_t)(uint64_t)(uintptr_t)(val);                                                                 \
        else                                                                                                           \
            rl_r_ = (uint64_t)(uintptr_t)(val);                                                                        \
        rl_mips_put_gp_(rl_hc, (i), rl_r_);                                                                            \
    } while (0)
#define RL_MOD_LD_RLK_F(i, T)                                                                                          \
    __extension__({                                                                                                    \
        uint64_t rl_r_ = rl_hc->f[(i)];                                                                                \
        T rl_t_;                                                                                                       \
        memset(&rl_t_, 0, sizeof rl_t_);                                                                               \
        memcpy(&rl_t_, &rl_r_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_r_));                                               \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_F(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint64_t rl_r_ = 0;                                                                                            \
        memcpy(&rl_r_, &(val), RL_MOD_MIN_(sizeof(T), sizeof rl_r_));                                                  \
        rl_hc->f[(i)] = rl_r_;                                                                                         \
    } while (0)
#define RL_MOD_LD_RLK_R(i, T) (RL_MOD_IS_REAL_(T) ? RL_MOD_LD_RLK_F(0, T) : RL_MOD_LD_RLK_G(2, T))
#define RL_MOD_ST_RLK_R(i, T, val)                                                                                     \
    do {                                                                                                               \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            RL_MOD_ST_RLK_F(0, T, val);                                                                                \
        else                                                                                                           \
            RL_MOD_ST_RLK_G(2, T, val);                                                                                \
    } while (0)

/** @brief General register r<n> (n 1 to 31), as an lvalue. */
#define R(n) (rl_hc->r[(n)])
/** @brief HI and LO, as lvalues. */
#define HI (rl_hc->hi)
#define LO (rl_hc->lo)
/** @brief The stack pointer and the return address register, as lvalues. */
#define SP (rl_hc->r[29])
#define RA (rl_hc->r[31])
/** @brief The float in the low 32 bits of f<n>. */
#define F32(n) rl_mod_f32_((uint32_t)rl_hc->f[(n)])
/** @brief The double in f<n>. */
#define F64(n) rl_mod_f64_(rl_hc->f[(n)])
/** @brief Sets f<n> to the float v (its upper half cleared). */
#define rl_set_f32(n, val) (rl_hc->f[(n)] = (uint64_t)rl_mod_b32_((float)(val)))
/** @brief Sets f<n> to the double v. */
#define rl_set_f64(n, val) (rl_hc->f[(n)] = rl_mod_b64_((double)(val)))

#define RL_MOD_FLAG_C (((rl_hc->fcr31) >> 23) & 1u)
/** @brief The FPU condition bit: FLAG(C), 0 or 1. */
#define FLAG(n) RL_MOD_FLAG_##n
/** @brief Sets the FPU condition bit: rl_set_flag(C, v). */
#define rl_set_flag(n, v) RL_MOD_SETFLAG_##n(v)
#define RL_MOD_SETFLAG_C(v) (rl_hc->fcr31 = (rl_hc->fcr31 & ~(uint32_t)RL_MIPS_FCR_C) | ((v) ? (uint32_t)RL_MIPS_FCR_C : 0u))

static inline uint64_t rl_mod_sp_(const rl_ctx *c) { return c->r[29]; }

#undef rl_u8
#undef rl_u16
#undef rl_u32
#undef rl_u64
#undef rl_f32
#undef rl_f64
/** @brief Guest loads of RDRAM, as lifted code makes them (word layout). */
#define rl_u8(a) rl_ld8(rl_hm, rl_mips_phys_((uint64_t)(a)) ^ 3)
#define rl_u16(a) rl_ld16(rl_hm, rl_mips_phys_((uint64_t)(a)) ^ 2)
#define rl_u32(a) rl_ld32(rl_hm, rl_mips_phys_((uint64_t)(a)))
#define rl_u64(a) rl_e_rot32_(rl_ld64(rl_hm, rl_mips_phys_((uint64_t)(a))))
#define rl_f32(a) rl_mod_f32_(rl_u32(a))
#define rl_f64(a) rl_mod_f64_(rl_u64(a))
static inline uint64_t rl_e_rot32_(uint64_t x) { return x << 32 | x >> 32; }

#undef rl_put_u8
#undef rl_put_u16
#undef rl_put_u32
#undef rl_put_u64
#undef rl_put_f32
#undef rl_put_f64
/** @brief Guest stores to RDRAM, as lifted code makes them (word layout). */
#define rl_put_u8(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 1, (uint64_t)(uint8_t)(v))
#define rl_put_u16(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 2, (uint64_t)(uint16_t)(v))
#define rl_put_u32(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 4, (uint64_t)(uint32_t)(v))
#define rl_put_u64(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 8, (uint64_t)(v))
#define rl_put_f32(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 4, rl_mod_b32_((float)(v)))
#define rl_put_f64(a, v) rl_mips_put_(rl_hm, (uint64_t)(a), 8, rl_mod_b64_((double)(v)))
static inline void rl_mips_put_(uint8_t *mem, uint64_t a, unsigned n, uint64_t v)
{
    uint64_t p = rl_mips_phys_(a);
    switch (n) {
    case 1: rl_st8(mem, p ^ 3, (uint8_t)v); break;
    case 2: rl_st16(mem, p ^ 2, (uint16_t)v); break;
    case 4: rl_st32(mem, p, (uint32_t)v); break;
    default: rl_st64(mem, p, rl_e_rot32_(v)); break;
    }
    rl_mod_mark_(mem, p, n);
}

#undef rl_ptr
#undef rl_guest_addr
/** @brief The host pointer to RDRAM at guest address a. */
#define rl_ptr(a) ((void *)(rl_hm + rl_mips_phys_((uint64_t)(a))))
/** @brief The kseg0 address of host pointer p into RDRAM. */
#define rl_guest_addr(p) rl_mips_k0_((uint64_t)((const uint8_t *)(p)-rl_hm))

#undef rl_str
#undef rl_streq
/** @brief Copies the NUL-terminated guest string at a into buf (at most n - 1 bytes and a NUL); returns buf. */
#define rl_str(a, buf, n) rl_mips_str_(rl_hm, (uint64_t)(a), (buf), (n))
static inline char *rl_mips_str_(const uint8_t *mem, uint64_t a, char *buf, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && mem[(rl_mips_phys_(a) + i) ^ 3]; i++)
        buf[i] = (char)mem[(rl_mips_phys_(a) + i) ^ 3];
    if (n)
        buf[i] = 0;
    return buf;
}
/** @brief Whether the NUL-terminated guest string at a is s. */
#define rl_streq(a, s) rl_mips_streq_(rl_hm, (uint64_t)(a), (s))
static inline int rl_mips_streq_(const uint8_t *mem, uint64_t a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (mem[(rl_mips_phys_(a) + i) ^ 3] != (uint8_t)s[i])
            return 0;
    return mem[(rl_mips_phys_(a) + i) ^ 3] == 0;
}

#undef RL_FIELD
/** @brief A field of RL_GUEST_STRUCT: a T of 1, 2 or 4 bytes named n at byte offset off of a 4-byte aligned struct in RDRAM. */
#define RL_FIELD(off, T, n)                                                                                            \
    struct __attribute__((packed)) {                                                                                   \
        _Static_assert(sizeof(T) <= 4, "a field of RDRAM is 1, 2 or 4 bytes; read a doubleword with rl_u64");          \
        unsigned char rl_pad_##n[(off) ^ (sizeof(T) == 1 ? 3 : sizeof(T) == 2 ? 2 : 0)];                               \
        const T n;                                                                                                     \
    };

#define RL_MOD_CALL_(fn, f0, ...)                                                                                      \
    __extension__({                                                                                                    \
        const uint64_t rl_a_[] = { 0, ##__VA_ARGS__ };                                                                 \
        _Static_assert(sizeof rl_a_ / sizeof rl_a_[0] <= 5, "rl_call takes at most 4 arguments (a0 to a3)");          \
        rl_mips_hook_call(rl_hc, rl_hm, (uint64_t)(fn), rl_hr->sp ? rl_hr->sp : rl_hc->r[29], rl_a_ + 1,               \
                          (unsigned)(sizeof rl_a_ / sizeof rl_a_[0] - 1), (f0));                                       \
    })
/** @brief Calls the guest function at guest address fn with up to 4 integer or guest address arguments; its v0. */
#define rl_call(fn, ...) RL_MOD_CALL_(fn, NULL, ##__VA_ARGS__)
/** @brief As rl_call; the float the callee returns (f0). */
#define rl_call_f32(fn, ...)                                                                                           \
    __extension__({                                                                                                    \
        uint64_t rl_f_;                                                                                                \
        (void)RL_MOD_CALL_(fn, &rl_f_, ##__VA_ARGS__);                                                                 \
        rl_mod_f32_((uint32_t)rl_f_);                                                                                  \
    })
/** @brief As rl_call; the double the callee returns (f0). */
#define rl_call_f64(fn, ...)                                                                                           \
    __extension__({                                                                                                    \
        uint64_t rl_f_;                                                                                                \
        (void)RL_MOD_CALL_(fn, &rl_f_, ##__VA_ARGS__);                                                                 \
        rl_mod_f64_(rl_f_);                                                                                            \
    })

/** @brief Puts a hook's return value in v0 (sign-extended 32 bits) or f0 (o32) and gives whether to return. */
static inline int rl_mod_finish_(rl_ctx *c, const rl_hook_result *r)
{
    if (r->kind == 1)
        c->r[2] = (uint64_t)(int64_t)(int32_t)r->x;
    else if (r->kind == 2)
        c->f[0] = (uint64_t)rl_mod_b32_(r->f);
    else if (r->kind == 3)
        c->f[0] = rl_mod_b64_(r->d);
    return r->ret;
}

#endif
