/**
 * @file relift/arm32/mod.h
 * @brief The ARM32 half of relift/mod.h, for ARMv4T and ARMv5TE code in ARM and Thumb state (Game Boy Advance, Nintendo
 * DS): register bindings by name and by the AAPCS calling convention, the flags, guest memory through the machine's
 * bus and the return of a hook that ends the function.
 *
 * Bindings, each a typed C variable the body reads and writes and that is written back when it changed:
 * - RL_REG(r, T, n): register r (r0 to r14, or fp, ip, sp, lr for r11 to r14), as the current mode sees it. T is an
 *   integer type, or a float, whose bits the register holds.
 * - RL_ARG(i, T, n): the i-th argument, r0 to r3 (RL_HOOK_ENTRY).
 * - RL_RET(T, n): the result, r0 (RL_HOOK_RETURN).
 * A pointer type does not compile: the guest's memory is behind its bus, not in the host's address space. Bind a
 * uint32_t address and read it with rl_u8, rl_u16, rl_u32 and rl_u64, write it with rl_put_u8 and its kin.
 *
 * Plain views: R[n] (lvalue, r0 to r14) and SP (lvalue); flags: FLAG(N), FLAG(Z), FLAG(C), FLAG(V), FLAG(T) read the
 * flag, 0 or 1; rl_set_flag(N, v) (also Z, C, V) writes it (Thumb state cannot be changed by a hook).
 *
 * Memory: rl_u8 to rl_u64 and rl_put_u8 to rl_put_u64 (and the float forms) read and write guest addresses through the
 * machine's bus without charging cycles or waiting, as a debugger does; RL_ADDR(mod, off) gives the address of an
 * offset of a module. rl_ptr, rl_guest_addr and RL_GUEST_STRUCT are not available.
 *
 * Calls: rl_call(fn, args...) runs the guest function at fn with r0 to r3 from up to four args and returns its r0.
 * fn is the address as BX takes it: bit 0 set for a Thumb function (RL_ADDR(rom, 0x1234) | 1). Every register, flag
 * and mode is as before afterwards, so the hooked code goes on unchanged and the body's bindings keep their values.
 * The callee runs below the stack pointer (below what rl_stack_alloc reserved), its cycles are charged to the guest's
 * clock, and it must return. A hook must not call a function that reaches the same hook again.
 *
 * rl_return and rl_return_u64 at a function's entry return as `bx lr` does, in the function's own state; the value
 * goes to r0 (a float in r0 as its bits, a double in r0 and r1, as the soft-float AAPCS does).
 */
#ifndef RELIFT_ARM32_MOD_H
#define RELIFT_ARM32_MOD_H

#define RL_MOD_CPU arm32
#define RL_MOD_BEFORE_HOOK(ctx) ((ctx)->poll = 0)

#include <relift/arm32/abi.h>
#include <relift/mod.h>

#define RL_ARM32_r0 RLK_R, 0
#define RL_ARM32_r1 RLK_R, 1
#define RL_ARM32_r2 RLK_R, 2
#define RL_ARM32_r3 RLK_R, 3
#define RL_ARM32_r4 RLK_R, 4
#define RL_ARM32_r5 RLK_R, 5
#define RL_ARM32_r6 RLK_R, 6
#define RL_ARM32_r7 RLK_R, 7
#define RL_ARM32_r8 RLK_R, 8
#define RL_ARM32_r9 RLK_R, 9
#define RL_ARM32_r10 RLK_R, 10
#define RL_ARM32_r11 RLK_R, 11
#define RL_ARM32_r12 RLK_R, 12
#define RL_ARM32_r13 RLK_R, 13
#define RL_ARM32_r14 RLK_R, 14
#define RL_ARM32_fp RLK_R, 11
#define RL_ARM32_ip RLK_R, 12
#define RL_ARM32_sp RLK_R, 13
#define RL_ARM32_lr RLK_R, 14

/** @brief Binds register r (r0..r14, fp, ip, sp, lr) as a T named n. */
#define RL_REG(r, T, n) (RL_ARM32_##r, T, n)
/** @brief Binds the i-th argument (r0..r3) as a T named n. */
#define RL_ARG(i, T, n) (RLK_R, i, T, n)
/** @brief Binds the result (r0) as a T named n. */
#define RL_RET(T, n) (RLK_R, 0, T, n)

#define RL_MOD_LD_RLK_R(i, T)                                                                                          \
    __extension__({                                                                                                    \
        _Static_assert(sizeof(T) <= 4, "an ARM32 register holds 32 bits");                                             \
        _Static_assert(!RL_MOD_IS_PTR_(T),                                                                             \
                       "a pointer binding: guest memory is behind the bus, bind a uint32_t address and use rl_u32");   \
        uint32_t rl_r_ = rl_hc->r[(i)];                                                                                \
        T rl_t_;                                                                                                       \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            memcpy(&rl_t_, &rl_r_, sizeof rl_t_);                                                                      \
        else                                                                                                           \
            rl_t_ = (T)rl_r_;                                                                                          \
        rl_t_;                                                                                                         \
    })
#define RL_MOD_ST_RLK_R(i, T, val)                                                                                     \
    do {                                                                                                               \
        uint32_t rl_r_ = 0;                                                                                            \
        if (RL_MOD_IS_REAL_(T))                                                                                        \
            memcpy(&rl_r_, &(val), sizeof(T));                                                                         \
        else                                                                                                           \
            rl_r_ = (uint32_t)(val);                                                                                   \
        rl_hc->r[(i)] = rl_r_;                                                                                         \
    } while (0)

/** @brief r0 to r14 of the current mode, as lvalues. */
#define R (rl_hc->r)
/** @brief The stack pointer (r13), as an lvalue. */
#define SP (rl_hc->r[13])

#define RL_ARM32_FLAG_N n
#define RL_ARM32_FLAG_Z z
#define RL_ARM32_FLAG_C c
#define RL_ARM32_FLAG_V v
#define RL_ARM32_FLAG_T t
#define RL_ARM32_SETFLAG_N n
#define RL_ARM32_SETFLAG_Z z
#define RL_ARM32_SETFLAG_C c
#define RL_ARM32_SETFLAG_V v
/** @brief The flag f (N, Z, C, V or T) as 0 or 1. */
#define FLAG(f) ((unsigned)(rl_hc->RL_ARM32_FLAG_##f != 0))
/** @brief Sets the flag f (N, Z, C or V) to 0 or 1 (v nonzero). */
#define rl_set_flag(f, v) (rl_hc->RL_ARM32_SETFLAG_##f = (uint8_t)((v) != 0))

static inline uint64_t rl_arm32_mod_read64_(rl_ctx *c, uint32_t a)
{
    return (uint64_t)rl_arm32_mod_read(c, a, 4) | (uint64_t)rl_arm32_mod_read(c, a + 4u, 4) << 32;
}
static inline void rl_arm32_mod_write64_(rl_ctx *c, uint32_t a, uint64_t v)
{
    rl_arm32_mod_write(c, a, 4, (uint32_t)v);
    rl_arm32_mod_write(c, a + 4u, 4, (uint32_t)(v >> 32));
}

#undef rl_u8
#undef rl_u16
#undef rl_u32
#undef rl_u64
#undef rl_f32
#undef rl_f64
#undef rl_put_u8
#undef rl_put_u16
#undef rl_put_u32
#undef rl_put_u64
#undef rl_put_f32
#undef rl_put_f64
#undef rl_str
#undef rl_streq
#undef rl_ptr
#undef rl_guest_addr
#undef RL_SET
#define rl_u8(a) ((uint8_t)rl_arm32_mod_read(rl_hc, (uint32_t)(a), 1))
#define rl_u16(a) ((uint16_t)rl_arm32_mod_read(rl_hc, (uint32_t)(a), 2))
#define rl_u32(a) rl_arm32_mod_read(rl_hc, (uint32_t)(a), 4)
#define rl_u64(a) rl_arm32_mod_read64_(rl_hc, (uint32_t)(a))
#define rl_f32(a) rl_mod_f32_(rl_u32(a))
#define rl_f64(a) rl_mod_f64_(rl_u64(a))
#define rl_put_u8(a, v) rl_arm32_mod_write(rl_hc, (uint32_t)(a), 1, (uint8_t)(v))
#define rl_put_u16(a, v) rl_arm32_mod_write(rl_hc, (uint32_t)(a), 2, (uint16_t)(v))
#define rl_put_u32(a, v) rl_arm32_mod_write(rl_hc, (uint32_t)(a), 4, (uint32_t)(v))
#define rl_put_u64(a, v) rl_arm32_mod_write64_(rl_hc, (uint32_t)(a), (uint64_t)(v))
#define rl_put_f32(a, v) rl_put_u32(a, rl_mod_b32_((float)(v)))
#define rl_put_f64(a, v) rl_put_u64(a, rl_mod_b64_((double)(v)))

/** @brief Copies the NUL-terminated guest string at a into buf (at most n - 1 bytes and a NUL); returns buf. */
#define rl_str(a, buf, n) rl_arm32_mod_str_(rl_hc, (uint32_t)(a), (buf), (n))
static inline char *rl_arm32_mod_str_(rl_ctx *c, uint32_t a, char *buf, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n; i++) {
        uint8_t b = (uint8_t)rl_arm32_mod_read(c, a + (uint32_t)i, 1);
        if (!b)
            break;
        buf[i] = (char)b;
    }
    if (n)
        buf[i] = 0;
    return buf;
}
/** @brief Whether the NUL-terminated guest string at a is s. */
#define rl_streq(a, s) rl_arm32_mod_streq_(rl_hc, (uint32_t)(a), (s))
static inline int rl_arm32_mod_streq_(rl_ctx *c, uint32_t a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if ((uint8_t)rl_arm32_mod_read(c, a + (uint32_t)i, 1) != (uint8_t)s[i])
            return 0;
    return rl_arm32_mod_read(c, a + (uint32_t)i, 1) == 0;
}

#define RL_MOD_NO_PTR_ __extension__({ _Static_assert(0, "guest memory is behind the bus: use rl_u32 and rl_put_u32 on a uint32_t address"); 0; })
#define rl_ptr(a) RL_MOD_NO_PTR_
#define rl_guest_addr(p) RL_MOD_NO_PTR_
#define RL_SET(lv, v) RL_MOD_NO_PTR_

static inline uint64_t rl_mod_sp_(const rl_ctx *c) { return c->r[13]; }

#define RL_MOD_CALL_(fn, ...)                                                                                          \
    __extension__({                                                                                                    \
        const uint32_t rl_a_[] = { 0, ##__VA_ARGS__ };                                                                 \
        _Static_assert(sizeof rl_a_ / sizeof rl_a_[0] <= 5, "rl_call takes at most 4 arguments (r0 to r3)");           \
        rl_arm32_hook_call(rl_hc, (uint32_t)(fn), (uint32_t)(rl_hr->sp ? rl_hr->sp : rl_hc->r[13]), rl_a_ + 1,        \
                           (unsigned)(sizeof rl_a_ / sizeof rl_a_[0] - 1));                                            \
    })
/** @brief Calls the guest function at fn (bit 0 set: Thumb) with up to 4 integer or guest address arguments; its r0. */
#define rl_call(fn, ...) RL_MOD_CALL_(fn, ##__VA_ARGS__)

/** @brief Puts a hook's return value in r0 (and r1 for a double) and gives whether to return. */
static inline int rl_mod_finish_(rl_ctx *c, const rl_hook_result *r)
{
    if (r->kind == 1) {
        c->r[0] = (uint32_t)r->x;
    } else if (r->kind == 2) {
        c->r[0] = rl_mod_b32_(r->f);
    } else if (r->kind == 3) {
        uint64_t b = rl_mod_b64_(r->d);
        c->r[0] = (uint32_t)b;
        c->r[1] = (uint32_t)(b >> 32);
    }
    return r->ret;
}

#endif
