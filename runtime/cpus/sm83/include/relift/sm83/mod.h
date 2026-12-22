/**
 * @file relift/sm83/mod.h
 * @brief The SM83 half of relift/mod.h: register and flag bindings by name for hooks in Game Boy and Game Boy Color code. The
 * SM83 has no calling convention, so there is no RL_ARG, RL_FARG or RL_RET; a hook reads and writes the registers it
 * binds, and rl_return_u64 puts its value in a.
 *
 * Bindings, each a typed C variable the body reads and writes and that is written back when it changed:
 * - RL_REG(r, T, n): register r (a, b, c, d, e, f, h, l, af, bc, de, hl, sp) as an integer T of at least its width (a
 *   register pair is its 16-bit value, h the high byte of hl). The binding of f and af keeps the low nibble of f zero.
 *   A binding of pointer type does not compile: guest memory is the machine's bus, read it with rl_u8 and write it
 *   with rl_put_u8.
 *
 * Flags: FLAG(n) is 0 or 1 and rl_set_flag(n, v) sets the flag from the truth of v, with n one of Z, N, H, C.
 *
 * Plain views: SP (lvalue), R(r) (the value of register r by the names RL_REG takes) and rl_set_r(r, v).
 *
 * Memory: rl_u8, rl_u16, rl_u32, rl_u64 and their stores read and write the guest's bus without the access's cycle
 * cost or its side effects on devices that a read has (a peek), as the debugger sees memory: the cartridge's mapper and banks as the
 * guest sees them now. rl_ptr, RL_SET and RL_GUEST_STRUCT do not apply.
 *
 * Calls: rl_call(fn, args...) runs the guest function at guest address fn (RL_ADDR) with a, hl and de set from the
 * first three integer args (a missing one keeps the register), as a CALL would, and returns its a; rl_call_u16
 * returns its hl. Every register is as before afterwards. The callee runs below the stack pointer (below what
 * rl_stack_alloc reserved). Rules: the hook must not call a function that reaches the same hook again, and the callee
 * must return. A guest whose machine cannot run a function inside an open instruction stops the program with a
 * message at the call (the Game Boy guest).
 */
#ifndef RELIFT_SM83_MOD_H
#define RELIFT_SM83_MOD_H

#define RL_MOD_CPU sm83

#include <relift/sm83/abi.h>
#include <relift/mod.h>

#include <relift/sm83/hook.h>

#define RL_SM83_a RLK_R8, 0
#define RL_SM83_b RLK_R8, 1
#define RL_SM83_c RLK_R8, 2
#define RL_SM83_d RLK_R8, 3
#define RL_SM83_e RLK_R8, 4
#define RL_SM83_h RLK_R8, 5
#define RL_SM83_l RLK_R8, 6
#define RL_SM83_f RLK_R8, 7
#define RL_SM83_af RLK_R16, 0
#define RL_SM83_bc RLK_R16, 1
#define RL_SM83_de RLK_R16, 2
#define RL_SM83_hl RLK_R16, 3
#define RL_SM83_sp RLK_SP, 0

#define RL_SM83_FLAG_Z 7
#define RL_SM83_FLAG_N 6
#define RL_SM83_FLAG_H 5
#define RL_SM83_FLAG_C 4

/** @brief Binds register r (a, b, c, d, e, f, h, l, af, bc, de, hl, sp) as an integer T named n. */
#define RL_REG(r, T, n) (RL_SM83_##r, T, n)

static inline uint8_t *rl_sm83_r8p_(rl_ctx *c, int i) { return (uint8_t *)c + i; }
static inline uint16_t rl_sm83_pair_(const rl_ctx *c, int i)
{
    static const uint8_t hi[4] = {0, 1, 3, 5}, lo[4] = {7, 2, 4, 6};
    return (uint16_t)(((const uint8_t *)c)[hi[i]] << 8 | ((const uint8_t *)c)[lo[i]]);
}
static inline void rl_sm83_set_pair_(rl_ctx *c, int i, uint16_t v)
{
    static const uint8_t hi[4] = {0, 1, 3, 5}, lo[4] = {7, 2, 4, 6};
    ((uint8_t *)c)[hi[i]] = (uint8_t)(v >> 8);
    ((uint8_t *)c)[lo[i]] = (uint8_t)(i == 0 ? v & 0xF0u : v);
}

#define RL_MOD_NOPTR_(T) _Static_assert(!RL_MOD_IS_PTR_(T), "a pointer binding of a register: guest memory is the machine's bus, use rl_u8 and rl_put_u8")
#define RL_MOD_LD_RLK_R8(i, T) __extension__({ RL_MOD_NOPTR_(T); (T) * rl_sm83_r8p_(rl_hc, (i)); })
#define RL_MOD_ST_RLK_R8(i, T, val)                                                                                    \
    do {                                                                                                               \
        RL_MOD_NOPTR_(T);                                                                                              \
        *rl_sm83_r8p_(rl_hc, (i)) = (uint8_t)((i) == 7 ? (uint8_t)(val) & 0xF0u : (uint8_t)(val));                                                                    \
    } while (0)
#define RL_MOD_LD_RLK_R16(i, T) __extension__({ RL_MOD_NOPTR_(T); (T) rl_sm83_pair_(rl_hc, (i)); })
#define RL_MOD_ST_RLK_R16(i, T, val)                                                                                   \
    do {                                                                                                               \
        RL_MOD_NOPTR_(T);                                                                                              \
        rl_sm83_set_pair_(rl_hc, (i), (uint16_t)(val));                                                                \
    } while (0)
#define RL_MOD_LD_RLK_SP(i, T) __extension__({ RL_MOD_NOPTR_(T); (T) rl_hc->sp; })
#define RL_MOD_ST_RLK_SP(i, T, val)                                                                                    \
    do {                                                                                                               \
        RL_MOD_NOPTR_(T);                                                                                              \
        rl_hc->sp = (uint16_t)(val);                                                                                    \
    } while (0)

/** @brief The stack pointer, as an lvalue. */
#define SP (rl_hc->sp)
/** @brief The value of register r, by the names RL_REG takes. */
#define R(r) RL_MOD_VIEW_LD_(RL_SM83_##r)
#define RL_MOD_VIEW_LD_(...) RL_MOD_VIEW_LD2_(__VA_ARGS__)
#define RL_MOD_VIEW_LD2_(k, i) ((uint16_t)RL_MOD_LD_##k(i, uint16_t))
/** @brief Sets register r to v. */
#define rl_set_r(r, v) RL_MOD_VIEW_ST_(RL_SM83_##r, (v))
#define RL_MOD_VIEW_ST_(...) RL_MOD_VIEW_ST2_(__VA_ARGS__)
#define RL_MOD_VIEW_ST2_(k, i, v) RL_MOD_ST_##k(i, uint16_t, (v))

/** @brief Flag n (Z, N, H, C) of f, 0 or 1. */
#define FLAG(n) ((unsigned)((rl_hc->f >> RL_SM83_FLAG_##n) & 1u))
/** @brief Sets flag n of f to 1 when v is nonzero, else 0. */
#define rl_set_flag(n, v)                                                                                              \
    do {                                                                                                               \
        if (v)                                                                                                         \
            rl_hc->f = (uint8_t)(rl_hc->f | (1u << RL_SM83_FLAG_##n));                                                  \
        else                                                                                                           \
            rl_hc->f = (uint8_t)(rl_hc->f & ~(1u << RL_SM83_FLAG_##n));                                                 \
    } while (0)

static inline uint64_t rl_mod_sp_(const rl_ctx *c) { return c->sp; }

#undef rl_u8
#undef rl_u16
#undef rl_u32
#undef rl_u64
#undef rl_put_u8
#undef rl_put_u16
#undef rl_put_u32
#undef rl_put_u64
#undef rl_str
#undef rl_streq
static inline uint64_t rl_mod_sm83_get_(rl_ctx *c, uint8_t *mem, uint16_t a, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= (uint64_t)rl_sm83_hook_peek(c, mem, (uint16_t)(a + i)) << (8 * i);
    return v;
}
static inline void rl_mod_sm83_put_(rl_ctx *c, uint8_t *mem, uint16_t a, unsigned n, uint64_t v)
{
    for (unsigned i = 0; i < n; i++)
        rl_sm83_hook_poke(c, mem, (uint16_t)(a + i), (uint8_t)(v >> (8 * i)));
}
#define rl_u8(a) ((uint8_t)rl_mod_sm83_get_(rl_hc, rl_hm, (uint16_t)(a), 1))
#define rl_u16(a) ((uint16_t)rl_mod_sm83_get_(rl_hc, rl_hm, (uint16_t)(a), 2))
#define rl_u32(a) ((uint32_t)rl_mod_sm83_get_(rl_hc, rl_hm, (uint16_t)(a), 4))
#define rl_u64(a) rl_mod_sm83_get_(rl_hc, rl_hm, (uint16_t)(a), 8)
#define rl_put_u8(a, v) rl_mod_sm83_put_(rl_hc, rl_hm, (uint16_t)(a), 1, (uint8_t)(v))
#define rl_put_u16(a, v) rl_mod_sm83_put_(rl_hc, rl_hm, (uint16_t)(a), 2, (uint16_t)(v))
#define rl_put_u32(a, v) rl_mod_sm83_put_(rl_hc, rl_hm, (uint16_t)(a), 4, (uint32_t)(v))
#define rl_put_u64(a, v) rl_mod_sm83_put_(rl_hc, rl_hm, (uint16_t)(a), 8, (uint64_t)(v))
#define rl_str(a, buf, n) rl_mod_sm83_str_(rl_hc, rl_hm, (uint16_t)(a), (buf), (n))
static inline char *rl_mod_sm83_str_(rl_ctx *c, uint8_t *mem, uint16_t a, char *buf, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && rl_sm83_hook_peek(c, mem, (uint16_t)(a + i)); i++)
        buf[i] = (char)rl_sm83_hook_peek(c, mem, (uint16_t)(a + i));
    if (n)
        buf[i] = 0;
    return buf;
}
#define rl_streq(a, s) rl_mod_sm83_streq_(rl_hc, rl_hm, (uint16_t)(a), (s))
static inline int rl_mod_sm83_streq_(rl_ctx *c, uint8_t *mem, uint16_t a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (rl_sm83_hook_peek(c, mem, (uint16_t)(a + i)) != (uint8_t)s[i])
            return 0;
    return rl_sm83_hook_peek(c, mem, (uint16_t)(a + i)) == 0;
}

#define RL_MOD_CALL_(fn, hlp, ...)                                                                                     \
    __extension__({                                                                                                    \
        const uint16_t rl_a_[] = { 0, ##__VA_ARGS__ };                                                                 \
        _Static_assert(sizeof rl_a_ / sizeof rl_a_[0] <= 4, "rl_call takes at most 3 arguments (a, hl, de)");          \
        rl_sm83_hook_call(rl_hc, rl_hm, (uint64_t)(fn), rl_hr->sp ? rl_hr->sp : rl_hc->sp, rl_a_ + 1,                \
                          (unsigned)(sizeof rl_a_ / sizeof rl_a_[0] - 1), (hlp));                                      \
    })
/** @brief Calls the guest function at guest address fn with a, hl and de set from up to 3 args; its a. */
#define rl_call(fn, ...) RL_MOD_CALL_(fn, NULL, ##__VA_ARGS__)
/** @brief As rl_call; its hl. */
#define rl_call_u16(fn, ...)                                                                                           \
    __extension__({                                                                                                    \
        uint16_t rl_h_ = 0;                                                                                            \
        (void)RL_MOD_CALL_(fn, &rl_h_, ##__VA_ARGS__);                                                                 \
        rl_h_;                                                                                                         \
    })

/** @brief Puts a hook's return value in a and gives whether to return. */
static inline int rl_mod_finish_(rl_ctx *c, const rl_hook_result *r)
{
    if (r->kind == 1)
        c->a = (uint8_t)r->x;
    return r->ret;
}

#endif
