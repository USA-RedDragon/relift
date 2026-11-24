/**
 * @file rtcode.c
 * @brief The IA-32 entries of the run-time code engine (runtime/core/rtcode.c, docs/abi.md section 6.1): the same
 * trap and slow-path calls X86::trap and X86::guard_slow give lifted code, the engine's view of the host entry, and the
 * entry guard's way into the engine.
 */
#include "x86.h"

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem)
{
    uint64_t at;
    int rt = rl_rtcode_miss(c, mem, c->pc, &at);
    rl_fn f;
    if (rt == 2 && (f = rl_dispatch_find_ctx(c, c->pc)) != NULL)
        RL_MUSTTAIL return f(c, mem);
    if (rt == 0 || rt == 1)
        return rt ? RL_PENDING : at;
    return rl_dispatch_miss(c, mem);
}

int rl_rtcode_leaves(rl_ctx *c, uint64_t pc)
{
    return (c->entry_set && (uint32_t)pc == c->entry_ra) || rl_dispatch_find_ctx(c, pc) != NULL;
}

int rl_rtcode_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t next)
{
    (void)pc;
    (void)next;
    return rl_x86_trap(c, mem, code);
}

int rl_rtcode_slow(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn)
{
    (void)insn;
    return rl_x86_guard_trap(c, mem, code, pc);
}

int rl_rtcode_direct(void) { return !rl_x86_trampoline(); }

int rl_rtcode_call(rl_ctx *c, uint8_t *mem, uint64_t target, uint64_t *back)
{
    *back = rl_ld32(mem, c->r[4]);
    return rl_call_guest(c, mem, target);
}

int rl_rtcode_due(rl_ctx *c) { return rl_time_spent(&c->time); }

int rl_rtcode_poll(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    rl_preempt_clear(c);
    c->pc = (uint32_t)pc;
    return rl_x86_safepoint(c, mem);
}
