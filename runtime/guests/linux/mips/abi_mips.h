#ifndef RL_LINUX_MIPS_ABI_H
#define RL_LINUX_MIPS_ABI_H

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
#include <stdbool.h>

typedef struct rl_mips_excl {
    uint32_t addr, value;
    bool armed;
} rl_mips_excl;

enum { RL_ORD_PLAIN = 0 };

static inline uint64_t rl_ldx(rl_mips_excl *m, const uint8_t *mem, uint32_t addr, unsigned size, int order)
{
    (void)size;
    (void)order;
    m->value = __atomic_load_n((const uint32_t *)(mem + addr), __ATOMIC_RELAXED);
    m->addr = addr;
    m->armed = true;
    return m->value;
}

static inline uint32_t rl_stx(rl_mips_excl *m, uint8_t *mem, uint32_t addr, unsigned size, uint64_t value, int order)
{
    (void)size;
    (void)order;
    bool held = m->armed && m->addr == addr;
    m->armed = false;
    return !held || !__atomic_compare_exchange_n((uint32_t *)(mem + addr), &m->value, (uint32_t)value, false,
                                                 __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

struct rl_ctx {
    uint32_t r[32];
    uint32_t hi, lo;
    uint64_t pc;
    rl_pending pend;
    RL_PTR(struct rl_thread *, thread);
    RL_PTR(rl_fn *, disp_table);
    uint64_t disp_lo;
    uint64_t disp_count;
    uint32_t f[32];
    uint32_t userlocal;
    uint32_t signal_frame;
    rl_mips_excl excl;
};

_Static_assert(offsetof(rl_ctx, disp_count) - offsetof(rl_ctx, pend) == offsetof(rl_ctx_common, disp_count), "MIPS common layout");

RL_RUNTIME_API uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API uint64_t rl_mips_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc);
static inline void rl_dmb_full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

RL_RUNTIME_API int rl_mips_trap(rl_ctx *c, uint8_t *mem, uint32_t cause);
RL_RUNTIME_API int rl_mips_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn);
RL_RUNTIME_API int rl_mips_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn);
RL_RUNTIME_API int rl_mips_division_by_zero(rl_ctx *c, uint64_t pc);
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
