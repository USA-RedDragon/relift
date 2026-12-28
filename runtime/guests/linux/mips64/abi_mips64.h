#ifndef RL_LINUX_MIPS64_ABI_H
#define RL_LINUX_MIPS64_ABI_H

#include <relift/abi_core.h>
#include <relift/memory_le.h>
#include <string.h>

static inline float rl_mips_float(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static inline uint32_t rl_mips_bits(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    return bits;
}

struct rl_ctx {
    uint64_t r[32];
    uint64_t pc;
    rl_pending pend;
    RL_PTR(struct rl_thread *, thread);
    RL_PTR(rl_fn *, disp_table);
    uint64_t disp_lo;
    uint64_t disp_count;
    uint64_t f[32];
    uint64_t userlocal;
    uint64_t signal_frame;
};

_Static_assert(offsetof(rl_ctx, disp_count) - offsetof(rl_ctx, pend) == offsetof(rl_ctx_common, disp_count), "MIPS64 common layout");

RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API uint64_t rl_mips_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);
RL_RUNTIME_API int rl_mips_trap(rl_ctx *c, uint8_t *mem, uint32_t cause);
RL_RUNTIME_API int rl_mips_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);
RL_RUNTIME_API int rl_mips_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn);
RL_RUNTIME_API void rl_mips_set_trampoline(void);

static inline rl_fn rl_find(const rl_ctx *c, uint64_t target)
{
#ifdef RL_CODE_WINDOWS
    if (!rl_code_win)
        return NULL;
    uint64_t i = (rl_code_index(target) - c->disp_lo) >> 2;
#else
    uint64_t i = (target - c->disp_lo) >> 2;
#endif
    if (i >= c->disp_count || (target & 3))
        return NULL;
#ifdef RL_HOTLOAD
    return __atomic_load_n(&c->disp_table[i], __ATOMIC_ACQUIRE);
#else
    return c->disp_table[i];
#endif
}

static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_find(c, target);
}

static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    rl_fn fn = rl_jump_find(c, target);
    return fn ? fn : rl_dispatch_miss;
}

#endif
