/**
 * @file r5900.c
 * @brief The R5900 CPU layer: the descriptor the core allocates contexts
 * from, the return address stack of lifted calls, the run loop, nested
 * guest calls, dispatch misses and register summaries for crash reports.
 */
#include "r5900.h"

#include <stdio.h>

static rl_r5900_stats g_stats;

rl_r5900_stats *rl_r5900_get_stats(void) { return &g_stats; }

uint64_t rl_r5900_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->depth--;
    g_stats.returns++;
    return RL_OK;
}

int rl_r5900_redirect(rl_ctx *c, uint64_t pc)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

static uint64_t enter(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    rl_fn fn = rl_dispatch_find(pc);
    return fn ? fn(c, mem) : rl_dispatch_miss(c, mem);
}

int rl_r5900_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    for (;;) {
        c->depth = 0;
        int r = (int)enter(c, mem, pc);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        g_stats.redirects++;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

uint64_t rl_r5900_call_guest(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret)
{
    uint32_t depth = c->depth;
    uint64_t r = enter(c, mem, pc);
    if (r != ret)
        return r == RL_PENDING ? r : (uint64_t)rl_r5900_redirect(c, r);
    c->depth = depth;
    return RL_OK;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    int k = snprintf(buf, n, "status %08x cause %08x epc %08llx badvaddr %08llx", c->cp0_status, c->cp0_cause,
                     (unsigned long long)c->cp0_epc, (unsigned long long)c->cp0_bad_vaddr);
    for (unsigned i = 1; i < 32 && k > 0 && (size_t)k < n; i++)
        k += snprintf(buf + k, n - (size_t)k, ", r%u %016llx", i, (unsigned long long)(uint64_t)c->r[i]);
    if (k > 0 && (size_t)k < n)
        snprintf(buf + k, n - (size_t)k, ", hi %016llx, lo %016llx, pc %08llx, frames %u", (unsigned long long)c->hi,
                 (unsigned long long)c->lo, (unsigned long long)c->pc, c->depth);
}

static const rl_cpu_desc g_r5900 = {
    .name = "r5900",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_R5900_COMMON_OFFSET,
    .code_shift = RL_R5900_CODE_SHIFT,
    .big_endian = false,
    .time_offset = offsetof(rl_ctx, time),
    .describe = describe,
};

const rl_cpu_desc *rl_r5900_cpu(void) { return &g_r5900; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    g_stats.misses++;
    return rl_core_miss(c, mem, c->pc, (uintptr_t)__builtin_return_address(0));
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    g_stats.misses++;
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%08llx", insn,
                            (unsigned long long)pc);
}
