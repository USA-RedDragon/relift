/**
 * @file relift/arm64/mod.h
 * @brief The A64 half of relift/mod.h: register bindings by name and by the AAPCS64 calling convention, the plain
 * register views and the return of a hook that ends the function.
 *
 * Bindings, each a typed C variable the body reads and writes and that is written back when it changed:
 * - RL_REG(r, T, n): register r (x0 to x30, sp, w0 to w30: the low 32 bits, written back zero-extended as an A64
 *   W write does; s0 to s31 and d0 to d31: the low bytes of the vector register, the rest kept). A float bound to a
 *   w register, or a double to an x register, holds the register's bits (a game that moves a float through a general
 *   register, `mov w9, #0x3f800000`, gives 1.0f); a float on an x register or a double on a w register does not
 *   compile.
 * - RL_ARG(i, T, n): the i-th integer or pointer argument, x0 to x7 (RL_HOOK_ENTRY).
 * - RL_FARG(i, T, n): the i-th floating-point argument, v0 to v7, float or double by T (RL_HOOK_ENTRY).
 * - RL_RET(T, n): the result, x0 or (for float and double T) v0 (RL_HOOK_RETURN).
 * A binding of pointer type T holds the host pointer to the register's guest address.
 *
 * Plain views: X[n] (lvalue), SP (lvalue), W(n), S(n), D(n) (values), rl_set_s(n, val), rl_set_d(n, val), and the
 * condition flags FLAG(N), FLAG(Z), FLAG(C), FLAG(V) (0 or 1), set with rl_set_flag(n, v).
 *
 * Calls: rl_call(fn, args...) runs the guest function at guest address fn (RL_ADDR) with x0 to x7 from the integer
 * args, through dispatch as a BLR would (a lifted, overridden or mod-switched function alike), and returns its x0;
 * rl_call_f32 and rl_call_f64 return its s0 or d0. Every register is as before afterwards, so the hooked code goes on
 * unchanged and the body's bindings keep their values. The callee runs below the stack pointer (below what
 * rl_stack_alloc reserved). Rules: the callee runs arbitrary guest code, so a hook must not call a function that
 * reaches the same hook again, nor one that takes a lock the hooked code holds; and the callee must return, an
 * exception thrown out of it or a thread exit ends the process.
 */
#ifndef RELIFT_ARM64_MOD_H
#define RELIFT_ARM64_MOD_H

#define RL_MOD_CPU arm64

#include <relift/arm64/abi.h>
#include <relift/mod.h>

#define RL_A64_x0 RLK_X, 0
#define RL_A64_x1 RLK_X, 1
#define RL_A64_x2 RLK_X, 2
#define RL_A64_x3 RLK_X, 3
#define RL_A64_x4 RLK_X, 4
#define RL_A64_x5 RLK_X, 5
#define RL_A64_x6 RLK_X, 6
#define RL_A64_x7 RLK_X, 7
#define RL_A64_x8 RLK_X, 8
#define RL_A64_x9 RLK_X, 9
#define RL_A64_x10 RLK_X, 10
#define RL_A64_x11 RLK_X, 11
#define RL_A64_x12 RLK_X, 12
#define RL_A64_x13 RLK_X, 13
#define RL_A64_x14 RLK_X, 14
#define RL_A64_x15 RLK_X, 15
#define RL_A64_x16 RLK_X, 16
#define RL_A64_x17 RLK_X, 17
#define RL_A64_x18 RLK_X, 18
#define RL_A64_x19 RLK_X, 19
#define RL_A64_x20 RLK_X, 20
#define RL_A64_x21 RLK_X, 21
#define RL_A64_x22 RLK_X, 22
#define RL_A64_x23 RLK_X, 23
#define RL_A64_x24 RLK_X, 24
#define RL_A64_x25 RLK_X, 25
#define RL_A64_x26 RLK_X, 26
#define RL_A64_x27 RLK_X, 27
#define RL_A64_x28 RLK_X, 28
#define RL_A64_x29 RLK_X, 29
#define RL_A64_x30 RLK_X, 30
#define RL_A64_sp RLK_X, 31
#define RL_A64_w0 RLK_W, 0
#define RL_A64_w1 RLK_W, 1
#define RL_A64_w2 RLK_W, 2
#define RL_A64_w3 RLK_W, 3
#define RL_A64_w4 RLK_W, 4
#define RL_A64_w5 RLK_W, 5
#define RL_A64_w6 RLK_W, 6
#define RL_A64_w7 RLK_W, 7
#define RL_A64_w8 RLK_W, 8
#define RL_A64_w9 RLK_W, 9
#define RL_A64_w10 RLK_W, 10
#define RL_A64_w11 RLK_W, 11
#define RL_A64_w12 RLK_W, 12
#define RL_A64_w13 RLK_W, 13
#define RL_A64_w14 RLK_W, 14
#define RL_A64_w15 RLK_W, 15
#define RL_A64_w16 RLK_W, 16
#define RL_A64_w17 RLK_W, 17
#define RL_A64_w18 RLK_W, 18
#define RL_A64_w19 RLK_W, 19
#define RL_A64_w20 RLK_W, 20
#define RL_A64_w21 RLK_W, 21
#define RL_A64_w22 RLK_W, 22
#define RL_A64_w23 RLK_W, 23
#define RL_A64_w24 RLK_W, 24
#define RL_A64_w25 RLK_W, 25
#define RL_A64_w26 RLK_W, 26
#define RL_A64_w27 RLK_W, 27
#define RL_A64_w28 RLK_W, 28
#define RL_A64_w29 RLK_W, 29
#define RL_A64_w30 RLK_W, 30
#define RL_A64_s0 RLK_V, 0
#define RL_A64_s1 RLK_V, 1
#define RL_A64_s2 RLK_V, 2
#define RL_A64_s3 RLK_V, 3
#define RL_A64_s4 RLK_V, 4
#define RL_A64_s5 RLK_V, 5
#define RL_A64_s6 RLK_V, 6
#define RL_A64_s7 RLK_V, 7
#define RL_A64_s8 RLK_V, 8
#define RL_A64_s9 RLK_V, 9
#define RL_A64_s10 RLK_V, 10
#define RL_A64_s11 RLK_V, 11
#define RL_A64_s12 RLK_V, 12
#define RL_A64_s13 RLK_V, 13
#define RL_A64_s14 RLK_V, 14
#define RL_A64_s15 RLK_V, 15
#define RL_A64_s16 RLK_V, 16
#define RL_A64_s17 RLK_V, 17
#define RL_A64_s18 RLK_V, 18
#define RL_A64_s19 RLK_V, 19
#define RL_A64_s20 RLK_V, 20
#define RL_A64_s21 RLK_V, 21
#define RL_A64_s22 RLK_V, 22
#define RL_A64_s23 RLK_V, 23
#define RL_A64_s24 RLK_V, 24
#define RL_A64_s25 RLK_V, 25
#define RL_A64_s26 RLK_V, 26
#define RL_A64_s27 RLK_V, 27
#define RL_A64_s28 RLK_V, 28
#define RL_A64_s29 RLK_V, 29
#define RL_A64_s30 RLK_V, 30
#define RL_A64_s31 RLK_V, 31
#define RL_A64_d0 RLK_V, 0
#define RL_A64_d1 RLK_V, 1
#define RL_A64_d2 RLK_V, 2
#define RL_A64_d3 RLK_V, 3
#define RL_A64_d4 RLK_V, 4
#define RL_A64_d5 RLK_V, 5
#define RL_A64_d6 RLK_V, 6
#define RL_A64_d7 RLK_V, 7
#define RL_A64_d8 RLK_V, 8
#define RL_A64_d9 RLK_V, 9
#define RL_A64_d10 RLK_V, 10
#define RL_A64_d11 RLK_V, 11
#define RL_A64_d12 RLK_V, 12
#define RL_A64_d13 RLK_V, 13
#define RL_A64_d14 RLK_V, 14
#define RL_A64_d15 RLK_V, 15
#define RL_A64_d16 RLK_V, 16
#define RL_A64_d17 RLK_V, 17
#define RL_A64_d18 RLK_V, 18
#define RL_A64_d19 RLK_V, 19
#define RL_A64_d20 RLK_V, 20
#define RL_A64_d21 RLK_V, 21
#define RL_A64_d22 RLK_V, 22
#define RL_A64_d23 RLK_V, 23
#define RL_A64_d24 RLK_V, 24
#define RL_A64_d25 RLK_V, 25
#define RL_A64_d26 RLK_V, 26
#define RL_A64_d27 RLK_V, 27
#define RL_A64_d28 RLK_V, 28
#define RL_A64_d29 RLK_V, 29
#define RL_A64_d30 RLK_V, 30
#define RL_A64_d31 RLK_V, 31

/** @brief Binds register r (x0..x30, sp, w0..w30, s0..s31, d0..d31) as a T named n. */
#define RL_REG(r, T, n) (RL_A64_##r, T, n)
/** @brief Binds the i-th integer or pointer argument (x0..x7) as a T named n. */
#define RL_ARG(i, T, n) (RLK_X, i, T, n)
/** @brief Binds the i-th floating-point argument (v0..v7) as a T (float or double) named n. */
#define RL_FARG(i, T, n) (RLK_V, i, T, n)
/** @brief Binds the result (x0, or v0 for float and double) as a T named n. */
#define RL_RET(T, n) (RLK_R, 0, T, n)

static inline uint64_t *rl_a64_xp_(rl_ctx *c, int i) { return i == 31 ? &c->sp : &c->x[i]; }

#define RL_MOD_MIN_(a, b) ((a) < (b) ? (a) : (b))
#define RL_MOD_LD_RLK_X(i, T)                                                                                          \
    __extension__({                                                                                                    \
        _Static_assert(!RL_MOD_IS_REAL_(T) || sizeof(T) == 8,                                                          \
                       "a float binding of an x register: an x register holds 64 bits, bind a float to a w register"); \
        RL_MOD_LD_X_(i, T);                                                                                            \
    })
#define RL_MOD_LD_X_(i, T)                                                                                             \
    __extension__({                                                                                                    \
        uint64_t rl_r_ = *rl_a64_xp_(rl_hc, (i));                                                                      \
        T rl_t_;                                                                                                       \
        if (RL_MOD_IS_PTR_(T)) {                                                                                       \
            uintptr_t rl_p_ = (uintptr_t)(rl_hm + rl_r_);                                                              \
            memcpy(&rl_t_, &rl_p_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_p_));                                           \
        } else if (RL_MOD_IS_REAL_(T)) {                                                                               \
            memcpy(&rl_t_, &rl_r_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_r_));                                           \
        } else {                                                                                                       \
            rl_t_ = (T)rl_r_;                                                                                          \
        }                                                                                                              \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_X(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint64_t rl_r_ = 0;                                                                                            \
        if (RL_MOD_IS_PTR_(T))                                                                                         \
            rl_r_ = rl_mod_addr_(rl_hm, &(val));                                                                       \
        else if (RL_MOD_IS_REAL_(T))                                                                                   \
            memcpy(&rl_r_, &(val), RL_MOD_MIN_(sizeof(T), sizeof rl_r_));                                              \
        else                                                                                                           \
            rl_r_ = (uint64_t)(val);                                                                                   \
        *rl_a64_xp_(rl_hc, (i)) = rl_r_;                                                                               \
    } while (0)
#define RL_MOD_LD_RLK_W(i, T)                                                                                          \
    __extension__({                                                                                                    \
        _Static_assert(!RL_MOD_IS_REAL_(T) || sizeof(T) == 4,                                                          \
                       "a double binding of a w register: a w register holds 32 bits, bind a double to an x register"); \
        uint32_t rl_r_ = (uint32_t)rl_hc->x[(i)];                                                                      \
        T rl_t_;                                                                                                       \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            memcpy(&rl_t_, &rl_r_, RL_MOD_MIN_(sizeof rl_t_, sizeof rl_r_));                                           \
        else                                                                                                           \
            rl_t_ = (T)(uintptr_t)rl_r_;                                                                               \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_W(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint32_t rl_r_ = 0;                                                                                            \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            memcpy(&rl_r_, &(val), RL_MOD_MIN_(sizeof(T), sizeof rl_r_));                                              \
        else                                                                                                           \
            rl_r_ = (uint32_t)(uintptr_t)(val);                                                                        \
        rl_hc->x[(i)] = rl_r_;                                                                                         \
    } while (0)
#define RL_MOD_LD_RLK_V(i, T)                                                                                          \
    __extension__({                                                                                                    \
        T rl_t_;                                                                                                       \
        memset(&rl_t_, 0, sizeof rl_t_);                                                                               \
        memcpy(&rl_t_, &rl_hc->v[(i)], sizeof rl_t_ < 16 ? sizeof rl_t_ : 16);                                         \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_V(i, T, val)                                                                                       \
    do {                                                                                                               \
        memcpy(&rl_hc->v[(i)], &(val), sizeof(T) < 16 ? sizeof(T) : 16);                                                 \
    } while (0)
#define RL_MOD_LD_RLK_R(i, T) (RL_MOD_IS_REAL_(T) ? RL_MOD_LD_RLK_V(i, T) : RL_MOD_LD_X_(i, T))
#define RL_MOD_ST_RLK_R(i, T, val)                                                                                       \
    do {                                                                                                               \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            RL_MOD_ST_RLK_V(i, T, val);                                                                                  \
        else                                                                                                           \
            RL_MOD_ST_RLK_X(i, T, val);                                                                                  \
    } while (0)

/** @brief x0 to x30, as lvalues. */
#define X (rl_hc->x)
/** @brief The stack pointer, as an lvalue. */
#define SP (rl_hc->sp)
/** @brief The low 32 bits of x<n>. */
#define W(n) ((uint32_t)rl_hc->x[(n)])
/** @brief The float in the low bits of v<n>. */
#define S(n) rl_mod_f32_(rl_hc->v[(n)].s[0])
/** @brief The double in the low bits of v<n>. */
#define D(n) rl_mod_f64_(rl_hc->v[(n)].d[0])
/** @brief The float in lane k (0 to 3) of v<n>. */
#define S_LANE(n, k) rl_mod_f32_(rl_hc->v[(n)].s[(k)])
/** @brief Sets lane k (0 to 3) of v<n> to the float v; the other lanes are kept. */
#define rl_set_s_lane(n, k, val) (rl_hc->v[(n)].s[(k)] = rl_mod_b32_((float)(val)))
/** @brief Sets the low 32 bits of v<n> to the float v; the rest is kept. */
#define rl_set_s(n, val) (rl_hc->v[(n)].s[0] = rl_mod_b32_((float)(val)))
/** @brief Sets the low 64 bits of v<n> to the double v; the rest is kept. */
#define rl_set_d(n, val) (rl_hc->v[(n)].d[0] = rl_mod_b64_((double)(val)))

#define RL_A64_FLAG_N 0
#define RL_A64_FLAG_Z 1
#define RL_A64_FLAG_C 2
#define RL_A64_FLAG_V 3
/**
 * @brief Condition flag n (N, Z, C or V of NZCV) as the hooked instruction would read it: 0 or 1. A flag another name
 * does not compile.
 */
#define FLAG(n) ((int)rl_hc->nzcv[RL_A64_FLAG_##n])
/**
 * @brief Sets condition flag n (N, Z, C or V) to v (nonzero is 1): the hooked instruction and the code after it see
 * the new flag, exactly as if the game had computed it, so a hook can change the outcome of a conditional branch,
 * select or compare chain without touching the compared registers.
 */
#define rl_set_flag(n, v) (rl_hc->nzcv[RL_A64_FLAG_##n] = (uint8_t)((v) != 0))

static inline uint64_t rl_mod_sp_(const rl_ctx *c) { return c->sp; }

#define RL_MOD_CALL_(fn, v0, ...)                                                                                      \
    __extension__({                                                                                                    \
        const uint64_t rl_a_[] = { 0, ##__VA_ARGS__ };                                                                 \
        _Static_assert(sizeof rl_a_ / sizeof rl_a_[0] <= 9, "rl_call takes at most 8 arguments (x0 to x7)");          \
        rl_arm64_hook_call(rl_hc, rl_hm, (uint64_t)(fn), rl_hr->sp ? rl_hr->sp : rl_hc->sp, rl_a_ + 1,                \
                           (unsigned)(sizeof rl_a_ / sizeof rl_a_[0] - 1), (v0));                                      \
    })
/** @brief Calls the guest function at guest address fn with up to 8 integer or guest address arguments; its x0. */
#define rl_call(fn, ...) RL_MOD_CALL_(fn, NULL, ##__VA_ARGS__)
/** @brief As rl_call; the float the callee returns (s0). */
#define rl_call_f32(fn, ...)                                                                                           \
    __extension__({                                                                                                    \
        rl_v128 rl_v_;                                                                                                 \
        (void)RL_MOD_CALL_(fn, &rl_v_, ##__VA_ARGS__);                                                                 \
        rl_mod_f32_(rl_v_.s[0]);                                                                                       \
    })
/** @brief As rl_call; the double the callee returns (d0). */
#define rl_call_f64(fn, ...)                                                                                           \
    __extension__({                                                                                                    \
        rl_v128 rl_v_;                                                                                                 \
        (void)RL_MOD_CALL_(fn, &rl_v_, ##__VA_ARGS__);                                                                 \
        rl_mod_f64_(rl_v_.d[0]);                                                                                       \
    })

/** @brief Puts a hook's return value in x0, s0 or d0 (AAPCS64) and gives whether to return. */
static inline int rl_mod_finish_(rl_ctx *c, const rl_hook_result *r)
{
    if (r->kind == 1)
        c->x[0] = r->x;
    else if (r->kind == 2)
        c->v[0].s[0] = rl_mod_b32_(r->f);
    else if (r->kind == 3)
        c->v[0].d[0] = rl_mod_b64_(r->d);
    return r->ret;
}

#endif
