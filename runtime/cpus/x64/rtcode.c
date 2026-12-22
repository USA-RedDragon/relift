#include "x64.h"

int rl_rtcode_leaves(rl_ctx *c, uint64_t pc)
{
    return (c->entry_set && pc == c->entry_ra) || rl_dispatch_find_ctx(c, pc) != NULL;
}

int rl_rtcode_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t next)
{
    (void)pc;
    (void)next;
    return rl_x64_trap(c, mem, code);
}

int rl_rtcode_slow(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn)
{
    (void)insn;
    return rl_x64_guard_trap(c, mem, code, pc);
}

int rl_rtcode_direct(void) { return !rl_x64_trampoline(); }

int rl_rtcode_call(rl_ctx *c, uint8_t *mem, uint64_t target, uint64_t *back)
{
    *back = rl_ld64(mem, c->r[RL_X64_RSP]);
    return rl_call_guest(c, mem, target);
}

int rl_rtcode_due(rl_ctx *c) { return rl_time_spent(&c->time); }

int rl_rtcode_poll(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    rl_preempt_clear(c);
    c->pc = pc;
    return rl_x64_safepoint(c, mem);
}
