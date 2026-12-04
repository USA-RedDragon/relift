/**
 * @file relift/mod.h
 * @brief The C of a bundled mod's hooks (`source` in `[[mods.bundled]]`, docs/guides/workflow.md "Write a code mod").
 *
 * A hook is host C that lifted code runs before a guest instruction:
 *
 *     RL_HOOK(main, 0x31d3efc, RL_REG(x20, struct res *, res), RL_REG(w8, uint32_t, flags)) {
 *         if (res->scale != 1.0f) flags |= 8;
 *     }
 *
 * RL_HOOK runs the body before the instruction at module-relative offset `off` of module `mod`, RL_HOOK_ENTRY before
 * the first instruction of the function at `off`, RL_HOOK_RETURN before each of that function's returns. The
 * bindings after the offset name guest registers as typed C variables (the CPU's own mod header gives RL_REG,
 * RL_ARG, RL_FARG and RL_RET); a binding the body changed is written back to its register when the body ends, by
 * `return` too. A binding of pointer type points at the guest memory of the register's guest address.
 *
 * `relift build` compiles the file: it finds every hook by scanning for `RL_HOOK...(<module>, <offset>`, checks the
 * address against the analysis, and adds the bindings at the start of each body. A hook must not block or call into
 * the runtime beyond what this header gives: it runs inside lifted code, on the guest thread, with no lock held.
 *
 * Besides the registers a body has: RL_ADDR (a guest address by module and offset), guest loads and stores (rl_u32,
 * rl_put_u32, ...), guest strings, settings reads, the measured frame time (rl_frame_seconds, relift/frame.h), the
 * pads as the guest reads them (rl_pad, relift/pad.h), the CPU header's call of a guest function (rl_call), and the
 * HUD planner that places a game's 2D layouts for a picture of another shape (relift/hud.h).
 */
#ifndef RELIFT_MOD_H
#define RELIFT_MOD_H

#ifndef RL_MOD_CPU
#error "relift/mod.h is for the source of a bundled mod, which relift build compiles with its CPU's header"
#endif

#include <relift/appinfo.h>
#include <relift/control.h>
#include <relift/frame.h>
#include <relift/grade.h>
#include <relift/hud.h>
#include <relift/hwprofile.h>
#include <relift/jitter.h>
#include <relift/override.h>
#include <relift/pad_audio.h>
#include <relift/pad.h>
#include <relift/post.h>
#include <relift/progconst.h>
#include <relift/romfs.h>
#include <relift/scene_upscale.h>
#include <relift/settings.h>

#include <stdint.h>
#include <string.h>

/** @brief What a hook's body asked for: return from the function, and the value to return. */
typedef struct rl_hook_result {
    /** @brief Nonzero: return from the function at once (RL_HOOK_ENTRY only). */
    int ret;
    /** @brief 0: no value; 1: the integer x; 2: the float f; 3: the double d. */
    int kind;
    /** @brief The integer or guest address to return. */
    uint64_t x;
    /** @brief The float to return. */
    float f;
    /** @brief The double to return. */
    double d;
    /** @brief The lowest guest stack address rl_stack_alloc handed out in this body, 0 before the first. */
    uint64_t sp;
} rl_hook_result;

#ifndef RL_MOD_ID
#define RL_MOD_ID 0
#endif
#ifndef RL_MOD_WRITE_MARKS
#define RL_MOD_WRITE_MARKS 0
#endif

#define RL_MOD_CAT_(a, b) a##b
#define RL_MOD_CAT(a, b) RL_MOD_CAT_(a, b)
#define RL_MOD_NAME_(id, kind, mod, off, what) rl_hook_##id##_##kind##_##mod##_##off##what
#define RL_MOD_NAME(id, kind, mod, off, what) RL_MOD_NAME_(id, kind, mod, off, what)
#define RL_MOD_COUNT_(...) RL_MOD_COUNT2_(__VA_ARGS__, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define RL_MOD_COUNT2_(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, n, ...) n
#define RL_MOD_EACH(m, x, ...) RL_MOD_CAT(RL_MOD_EACH, RL_MOD_COUNT_(__VA_ARGS__))(m, x, __VA_ARGS__)
#define RL_MOD_1ST_(a, ...) a
#define RL_MOD_2ND_(a, b, ...) b
#define RL_MOD_EACH2(m, x, mod, off)
#define RL_MOD_EACH3(m, x, mod, off, b1) RL_MOD_B_(m, x, b1)
#define RL_MOD_EACH4(m, x, mod, off, b1, b2) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2)
#define RL_MOD_EACH5(m, x, mod, off, b1, b2, b3) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3)
#define RL_MOD_EACH6(m, x, mod, off, b1, b2, b3, b4) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4)
#define RL_MOD_EACH7(m, x, mod, off, b1, b2, b3, b4, b5) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5)
#define RL_MOD_EACH8(m, x, mod, off, b1, b2, b3, b4, b5, b6) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6)
#define RL_MOD_EACH9(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7)
#define RL_MOD_EACH10(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7, b8) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7) RL_MOD_B_(m, x, b8)
#define RL_MOD_EACH11(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7, b8, b9) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7) RL_MOD_B_(m, x, b8) RL_MOD_B_(m, x, b9)
#define RL_MOD_EACH12(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7) RL_MOD_B_(m, x, b8) RL_MOD_B_(m, x, b9) RL_MOD_B_(m, x, b10)
#define RL_MOD_EACH13(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7) RL_MOD_B_(m, x, b8) RL_MOD_B_(m, x, b9) RL_MOD_B_(m, x, b10) RL_MOD_B_(m, x, b11)
#define RL_MOD_EACH14(m, x, mod, off, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12) RL_MOD_B_(m, x, b1) RL_MOD_B_(m, x, b2) RL_MOD_B_(m, x, b3) RL_MOD_B_(m, x, b4) RL_MOD_B_(m, x, b5) RL_MOD_B_(m, x, b6) RL_MOD_B_(m, x, b7) RL_MOD_B_(m, x, b8) RL_MOD_B_(m, x, b9) RL_MOD_B_(m, x, b10) RL_MOD_B_(m, x, b11) RL_MOD_B_(m, x, b12)
#define RL_MOD_B_(m, x, t) RL_MOD_B2_(m, x, RL_MOD_UNPACK_ t)
#define RL_MOD_B2_(m, x, ...) RL_MOD_B3_(m, x, __VA_ARGS__)
#define RL_MOD_B3_(m, x, k, i, T, n) m(x, k, i, T, n)
#define RL_MOD_UNPACK_(...) __VA_ARGS__

#define RL_MOD_FIELD_(x, k, i, T, n) T *n; T *rl_o_##n;
#define RL_MOD_DECL_(x, k, i, T, n) T n = RL_MOD_LD_##k(i, T); T rl_o_##n = n;
#define RL_MOD_INIT_(x, k, i, T, n) &n, &rl_o_##n,
#define RL_MOD_BACK_(x, k, i, T, n)                                                                                    \
    if (memcmp(rl_b->n, rl_b->rl_o_##n, sizeof(T)))                                                                    \
        RL_MOD_ST_##k(i, T, *rl_b->n);

/**
 * @brief The running hook's guest context and memory, for helper functions a
 * hook calls: the memory and register helpers work in any function of a mod
 * file while a hook of that file runs on the thread.
 */
static _Thread_local rl_ctx *rl_hc;
/** @brief See rl_hc. */
static _Thread_local uint8_t *rl_hm;

#define RL_MOD_DEF_(kind, ...) RL_MOD_DEF2_(kind, RL_MOD_1ST_(__VA_ARGS__, ~), RL_MOD_2ND_(__VA_ARGS__, ~, ~), __VA_ARGS__)
#define RL_MOD_DEF2_(kind, mod, off, ...)                                                                               \
    struct RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _b) {                                                                \
        rl_ctx *rl_c;                                                                                                  \
        uint8_t *rl_m;                                                                                                 \
        RL_MOD_EACH(RL_MOD_FIELD_, ~, __VA_ARGS__)                                                           \
    };                                                                                                                 \
    static void RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _w)(struct RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _b) * rl_b)   \
    {                                                                                                                  \
        rl_ctx *rl_hc = rl_b->rl_c;                                                                                    \
        uint8_t *rl_hm = rl_b->rl_m;                                                                                   \
        (void)rl_hc;                                                                                                   \
        (void)rl_hm;                                                                                                   \
        RL_MOD_EACH(RL_MOD_BACK_, ~, __VA_ARGS__)                                                            \
    }                                                                                                                  \
    static void RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _body)(rl_ctx * rl_hc, uint8_t * rl_hm, rl_hook_result * rl_hr); \
    int RL_MOD_NAME(RL_MOD_ID, kind, mod, off, )(rl_ctx * rl_c_, uint8_t * rl_m_);                                     \
    int RL_MOD_NAME(RL_MOD_ID, kind, mod, off, )(rl_ctx * rl_c_, uint8_t * rl_m_)                                      \
    {                                                                                                                  \
        if (!rl_mod_on(RL_MOD_ID))                                                                                     \
            return 0;                                                                                                  \
        rl_hook_result r = { 0, 0, 0, 0, 0, 0 };                                                                        \
        rl_ctx *rl_c_was_ = rl_hc;                                                                                     \
        uint8_t *rl_m_was_ = rl_hm;                                                                                    \
        rl_hc = rl_c_;                                                                                                 \
        rl_hm = rl_m_;                                                                                                 \
        RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _body)(rl_c_, rl_m_, &r);                                               \
        rl_hc = rl_c_was_;                                                                                             \
        rl_hm = rl_m_was_;                                                                                             \
        return rl_mod_finish_(rl_c_, &r);                                                                              \
    }                                                                                                                  \
    static void RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _body)(rl_ctx * rl_hc, uint8_t * rl_hm, rl_hook_result * rl_hr)

/** @brief The bindings at the start of a hook's body; `relift build` adds it after the body's `{`. */
#define RL_MOD_BIND_(kind, ...) RL_MOD_BIND2_(kind, RL_MOD_1ST_(__VA_ARGS__, ~), RL_MOD_2ND_(__VA_ARGS__, ~, ~), __VA_ARGS__)
#define RL_MOD_BIND2_(kind, mod, off, ...)                                                                              \
    RL_MOD_EACH(RL_MOD_DECL_, ~, __VA_ARGS__)                                                                \
    struct RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _b) rl_hb_                                                           \
        __attribute__((cleanup(RL_MOD_NAME(RL_MOD_ID, kind, mod, off, _w))))                                           \
        = { rl_hc, rl_hm, RL_MOD_EACH(RL_MOD_INIT_, ~, __VA_ARGS__) };                                                 \
    (void)rl_hb_;                                                                                                      \
    (void)rl_hr;

/** @brief Runs the body before the instruction at module-relative offset `off` of module `mod`, then the bindings. */
#define RL_HOOK(...) RL_MOD_DEF_(at, __VA_ARGS__)
/** @brief Runs the body before the first instruction of the function at `off`; the body may rl_return. */
#define RL_HOOK_ENTRY(...) RL_MOD_DEF_(entry, __VA_ARGS__)
/** @brief Runs the body before each return of the function at `off` (a tail call out of it is not a return). */
#define RL_HOOK_RETURN(...) RL_MOD_DEF_(return, __VA_ARGS__)

/** @brief In RL_HOOK_ENTRY: return to the caller at once, the function not run. */
#define rl_return()                                                                                                    \
    do {                                                                                                               \
        rl_hr->ret = 1;                                                                                                \
        return;                                                                                                        \
    } while (0)
/** @brief As rl_return, returning the integer v (the CPU's integer result register). */
#define rl_return_u64(v)                                                                                               \
    do {                                                                                                               \
        rl_hr->ret = 1;                                                                                                \
        rl_hr->kind = 1;                                                                                               \
        rl_hr->x = (uint64_t)(v);                                                                                      \
        return;                                                                                                        \
    } while (0)
/** @brief As rl_return, returning the float v. */
#define rl_return_f32(v)                                                                                               \
    do {                                                                                                               \
        rl_hr->ret = 1;                                                                                                \
        rl_hr->kind = 2;                                                                                               \
        rl_hr->f = (float)(v);                                                                                         \
        return;                                                                                                        \
    } while (0)
/** @brief As rl_return, returning the double v. */
#define rl_return_f64(v)                                                                                               \
    do {                                                                                                               \
        rl_hr->ret = 1;                                                                                                \
        rl_hr->kind = 3;                                                                                               \
        rl_hr->d = (double)(v);                                                                                        \
        return;                                                                                                        \
    } while (0)

#define RL_MOD_IS_PTR_(T) (__builtin_classify_type((T)0) == 5)
#define RL_MOD_IS_REAL_(T) (__builtin_classify_type((T)0) == 8)

/** @brief The guest address of the host pointer at pv (a pointer binding's value), as lifted code addresses memory. */
static inline uint64_t rl_mod_addr_(const uint8_t *mem, const void *pv)
{
    uintptr_t p;
    memcpy(&p, pv, sizeof p);
    return (uint64_t)(p - (uintptr_t)mem);
}

/** @brief Marks a store of n bytes at guest address a for the runtime's caches, when the guest keeps write marks. */
static inline void rl_mod_mark_(uint8_t *mem, uint64_t a, unsigned n)
{
#if RL_MOD_WRITE_MARKS
    rl_dirty_lifted(mem, a, n);
#else
    (void)mem;
    (void)a;
    (void)n;
#endif
}

/**
 * @brief The guest address of module-relative offset off of module mod, as RL_HOOK names code: `relift build` checks
 * the module and that off lies in it, and gives each module's load address, so a hook never holds an absolute address
 * that moves when the modules are laid out again. off is a number literal.
 */
#define RL_ADDR(mod, off) ((uint64_t)(RL_MOD_BASE_##mod) + (uint64_t)(off))

/**
 * @brief Reserves n bytes of guest stack below the hooked code's stack pointer for the rest of the body and returns
 * their guest address (16-byte aligned): scratch memory for a guest function the body calls (rl_call), which runs
 * below it. Each call reserves more; the memory is gone when the body ends.
 */
#define rl_stack_alloc(n) rl_mod_alloc_(rl_hr, rl_mod_sp_(rl_hc), (uint64_t)(n))
static inline uint64_t rl_mod_alloc_(rl_hook_result *r, uint64_t sp, uint64_t n)
{
    uint64_t top = r->sp ? r->sp : sp;
    r->sp = (top - n) & ~(uint64_t)15;
    return r->sp;
}

/**
 * @brief Player player's pad (0 is player 1) as the player holds it now (relift/pad.h), before the mods' pad filters;
 * not connected when none.
 */
#define rl_pad(player) rl_pad_read((uint32_t)(player))

#include <relift/mods.h>

/**
 * @brief A patch of a constant a GPU program reads (relift/progconst.h): `RL_PROGRAM_CONST(reach, "stage:383a566958350efe", 3, 75)
 * { return value > 0 ? value * 2.0f : value; }` makes word 75 of the program's constant bank c[3] read as the body
 * returns for the program's draws and dispatches while the mod is on. The body is a function of `value`, the float
 * the game wrote; it runs on a render thread for each draw that binds the bank, so it must be quick, not block and share
 * state with the mod's hooks through atomics. name only has to differ from the mod's other patches.
 */
#define RL_PROGRAM_CONST(name, program, bank, word)                                                                    \
    static float name(float value);                                                                                    \
    __attribute__((constructor)) static void RL_MOD_CAT(rl_pcr_, name)(void)                                           \
    {                                                                                                                  \
        rl_prog_const_add(program, bank, word, name, RL_MOD_ID);                                                       \
    }                                                                                                                  \
    static float name(float value)

/**
 * @brief A stand-in of this mod for a damaged file of the game's RomFS (relift/romfs.h):
 * `RL_ROMFS_STAND_IN(tex, "Tex/a.zs", "Tex/b.zs", RL_ROMFS_NOT_ZSTD)` serves Tex/b.zs's bytes as Tex/a.zs when the
 * dump's Tex/a.zs is damaged by that test, while the mod is on, from the next start. name only has to differ from
 * the mod's other stand-ins.
 */
#define RL_ROMFS_STAND_IN(name, path, with, when)                                                                      \
    __attribute__((constructor)) static void RL_MOD_CAT(rl_rsi_, name)(void)                                           \
    {                                                                                                                  \
        rl_romfs_stand_in_add(path, with, when, RL_MOD_ID);                                                            \
    }

/**
 * @brief The kinds of sound of this mod's game and the function that classes a wave (relift/pad_audio.h):
 * `RL_SOUND_CLASSES(classify, { "pad_speaker_voice", "voice" }, { "pad_speaker_ui", "ui" })` declares two classes, each
 * routed by the game setting it names (an enum with the choices tv, controller and both), while the mod is on.
 * `static int32_t classify(void *user, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format,
 * uint32_t *id)` (declared before the macro) returns the class's index, or -1; it runs on the audio thread, not in
 * lifted code, and reads guest memory only through read.
 */
#define RL_SOUND_CLASSES(classify, ...)                                                                                \
    static const rl_sound_class RL_MOD_CAT(rl_scl_, classify)[] = { __VA_ARGS__ };                                     \
    __attribute__((constructor)) static void RL_MOD_CAT(rl_scr_, classify)(void)                                       \
    {                                                                                                                  \
        rl_pad_audio_classes(RL_MOD_CAT(rl_scl_, classify),                                                            \
                             sizeof RL_MOD_CAT(rl_scl_, classify) / sizeof *RL_MOD_CAT(rl_scl_, classify), classify,  \
                             NULL, RL_MOD_ID);                                                                         \
    }

/**
 * @brief A pad filter of this mod (relift/pad.h): `RL_PAD_FILTER(name) { if (flying) pad->buttons &= ~RL_PAD_B; }`
 * runs on each pad state the guest layer makes, while the mod is on, before the game sees it, so the mod takes a
 * button or stick for itself (clear it, and for a stick set its two axes to 0) or presses one. Its parameters are
 * player (0 is player 1) and pad (rl_pad_state *), which holds the bindings' and input script's state after the
 * filters of mods declared earlier. It runs on the input thread, not in lifted code: guest memory, registers and
 * rl_call are not there, and it must not block; share state with the mod's hooks through atomics.
 */
#define RL_PAD_FILTER(name)                                                                                            \
    static void name(uint32_t player __attribute__((unused)), rl_pad_state *pad __attribute__((unused)));             \
    static void RL_MOD_CAT(rl_pf_, name)(uint32_t player, rl_pad_state * pad, void *user)                              \
    {                                                                                                                  \
        (void)user;                                                                                                    \
        name(player, pad);                                                                                             \
    }                                                                                                                  \
    __attribute__((constructor)) static void RL_MOD_CAT(rl_pfr_, name)(void)                                           \
    {                                                                                                                  \
        rl_pad_filter_add(RL_MOD_CAT(rl_pf_, name), NULL, RL_MOD_ID);                                                  \
    }                                                                                                                  \
    static void name(uint32_t player __attribute__((unused)), rl_pad_state *pad __attribute__((unused)))

/** @brief The host pointer to guest address a. */
#define rl_ptr(a) ((void *)(rl_hm + (uint64_t)(a)))
/** @brief The guest address of host pointer p into guest memory. */
#define rl_guest_addr(p) ((uint64_t)((const uint8_t *)(p)-rl_hm))

/** @brief Guest loads, as lifted code makes them. */
#define rl_u8(a) rl_ld8(rl_hm, (uint64_t)(a))
#define rl_u16(a) rl_ld16(rl_hm, (uint64_t)(a))
#define rl_u32(a) rl_ld32(rl_hm, (uint64_t)(a))
#define rl_u64(a) rl_ld64(rl_hm, (uint64_t)(a))
#define rl_f32(a) rl_mod_f32_(rl_ld32(rl_hm, (uint64_t)(a)))
#define rl_f64(a) rl_mod_f64_(rl_ld64(rl_hm, (uint64_t)(a)))
static inline float rl_mod_f32_(uint32_t b)
{
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}
static inline double rl_mod_f64_(uint64_t b)
{
    double f;
    memcpy(&f, &b, sizeof f);
    return f;
}
static inline uint32_t rl_mod_b32_(float f)
{
    uint32_t b;
    memcpy(&b, &f, sizeof b);
    return b;
}
static inline uint64_t rl_mod_b64_(double f)
{
    uint64_t b;
    memcpy(&b, &f, sizeof b);
    return b;
}

/** @brief Guest stores, as lifted code makes them, write marks included. */
#define rl_put_u8(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 1, (uint64_t)(uint8_t)(v))
#define rl_put_u16(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 2, (uint64_t)(uint16_t)(v))
#define rl_put_u32(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 4, (uint64_t)(uint32_t)(v))
#define rl_put_u64(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 8, (uint64_t)(v))
#define rl_put_f32(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 4, rl_mod_b32_((float)(v)))
#define rl_put_f64(a, v) rl_mod_put_(rl_hm, (uint64_t)(a), 8, rl_mod_b64_((double)(v)))
static inline void rl_mod_put_(uint8_t *mem, uint64_t a, unsigned n, uint64_t v)
{
    switch (n) {
    case 1: rl_st8(mem, a, (uint8_t)v); break;
    case 2: rl_st16(mem, a, (uint16_t)v); break;
    case 4: rl_st32(mem, a, (uint32_t)v); break;
    default: rl_st64(mem, a, v); break;
    }
    rl_mod_mark_(mem, a, n);
}

/**
 * @brief Writes v to lv, a field of a guest struct (RL_GUEST_STRUCT) or any lvalue in guest memory, with the write
 * marks of the store. Fields of guest structs are const, so a plain assignment does not compile.
 */
#define RL_SET(lv, v)                                                                                                  \
    do {                                                                                                               \
        __typeof__(lv) rl_v_ = (v);                                                                                    \
        void *rl_p_ = (void *)&(lv);                                                                                   \
        memcpy(rl_p_, &rl_v_, sizeof rl_v_);                                                                           \
        rl_mod_mark_(rl_hm, (uint64_t)((uint8_t *)rl_p_ - rl_hm), (unsigned)sizeof rl_v_);                            \
    } while (0)

/**
 * @brief Copies the NUL-terminated guest string at a into buf (at most n - 1 bytes and a NUL); returns buf.
 */
#define rl_str(a, buf, n) rl_mod_str_(rl_hm, (uint64_t)(a), (buf), (n))
static inline char *rl_mod_str_(const uint8_t *mem, uint64_t a, char *buf, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && mem[a + i]; i++)
        buf[i] = (char)mem[a + i];
    if (n)
        buf[i] = 0;
    return buf;
}
/** @brief Whether the NUL-terminated guest string at a is s. */
#define rl_streq(a, s) rl_mod_streq_(rl_hm, (uint64_t)(a), (s))
static inline int rl_mod_streq_(const uint8_t *mem, uint64_t a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (mem[a + i] != (uint8_t)s[i])
            return 0;
    return mem[a + i] == 0;
}

/**
 * @brief A guest struct by the offsets of the fields a hook uses: `RL_GUEST_STRUCT(res, RL_FIELD(0xe5c, float,
 * scale) RL_FIELD(0xe2c, uint32_t, apply))` (no commas between fields) declares `struct res`, whose `scale` is the
 * float at offset 0xe5c. A pointer binding of type `struct res *` reads the fields straight from guest memory; they
 * are const, write them with RL_SET.
 */
#define RL_GUEST_STRUCT(name, ...)                                                                                     \
    struct name {                                                                                                      \
        union {                                                                                                        \
            __VA_ARGS__                                                                                                \
        };                                                                                                             \
    }
/** @brief A field of RL_GUEST_STRUCT: a T named n at byte offset off. */
#define RL_FIELD(off, T, n)                                                                                            \
    struct __attribute__((packed)) {                                                                                   \
        unsigned char rl_pad_##n[off];                                                                                 \
        const T n;                                                                                                     \
    };

#define RL_MOD_CELL_(key, type)                                                                                        \
    __extension__({                                                                                                    \
        static const uint64_t *rl_cell_;                                                                               \
        const uint64_t *rl_p_ = __atomic_load_n(&rl_cell_, __ATOMIC_ACQUIRE);                                         \
        if (__builtin_expect(!rl_p_, 0)) {                                                                             \
            rl_p_ = rl_setting_cell((key), (type));                                                                    \
            __atomic_store_n(&rl_cell_, rl_p_, __ATOMIC_RELEASE);                                                      \
        }                                                                                                              \
        __atomic_load_n(rl_p_, __ATOMIC_RELAXED);                                                                      \
    })

/*
 * Settings reads in a hook: the same names and checks as in an override, but each call site looks its setting up
 * once and then reads its cell (rl_setting_cell), one load, so a hook that runs every frame pays nothing for them.
 * A hook sees a new value as soon as the runtime takes it. The key is a game setting of relift.toml or one of relift's
 * own (`relift_setting_int("video.frame_cap")`), checked at build by key and type either way; relift_setting_is(key,
 * "choice") tests an enum against a choice by name, the choice checked at build too.
 */
#undef relift_setting_bool
#undef relift_setting_int
#undef relift_setting_float
#undef relift_setting_enum
#define relift_setting_bool(key) (RL_MOD_CELL_(key, RL_SETTING_BOOL) != 0)
#define relift_setting_int(key) ((int64_t)RL_MOD_CELL_(key, RL_SETTING_INT))
#define relift_setting_enum(key) ((uint32_t)RL_MOD_CELL_(key, RL_SETTING_ENUM))
#define relift_setting_float(key) rl_mod_f64_(RL_MOD_CELL_(key, RL_SETTING_FLOAT))
/*
 * relift_setting_pressed(key): true once for each press of the game's action setting key (a button row of the
 * settings screen, or the value "press" from an input script or --relift-set) since this call site last looked; two
 * presses between two looks count once. Each call site keeps its own count, so read it in one place.
 */
#define relift_setting_pressed(key)                                                                                    \
    __extension__({                                                                                                    \
        static uint64_t rl_seen_;                                                                                      \
        uint64_t rl_n_ = RL_MOD_CELL_(key, RL_SETTING_ACTION);                                                         \
        uint64_t rl_was_ = __atomic_exchange_n(&rl_seen_, rl_n_, __ATOMIC_RELAXED);                                    \
        rl_n_ != rl_was_;                                                                                              \
    })
#undef relift_setting_is
#define relift_setting_is(key, name)                                                                                   \
    __extension__({                                                                                                    \
        static int64_t rl_choice_ = -2;                                                                                \
        int64_t rl_i_ = __atomic_load_n(&rl_choice_, __ATOMIC_RELAXED);                                               \
        if (__builtin_expect(rl_i_ == -2, 0)) {                                                                        \
            rl_i_ = rl_setting_choice((key), (name));                                                                  \
            __atomic_store_n(&rl_choice_, rl_i_, __ATOMIC_RELAXED);                                                    \
        }                                                                                                              \
        rl_i_ >= 0 && (int64_t)RL_MOD_CELL_(key, RL_SETTING_ENUM) == rl_i_;                                            \
    })

#endif
