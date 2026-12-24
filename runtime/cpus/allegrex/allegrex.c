/**
 * @file allegrex.c
 * @brief The Allegrex CPU layer: the descriptor the core allocates contexts
 * from, the return address stack of lifted calls, the run loop, nested
 * guest calls, dispatch misses and register summaries for crash reports.
 */
#include "allegrex.h"

#include <stdio.h>

static rl_allegrex_stats g_stats;

rl_allegrex_stats *rl_allegrex_get_stats(void) { return &g_stats; }

uint64_t rl_allegrex_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->depth--;
    g_stats.returns++;
    return RL_OK;
}

int rl_allegrex_redirect(rl_ctx *c, uint64_t pc)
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

int rl_allegrex_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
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

uint64_t rl_allegrex_call_guest(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret)
{
    uint32_t depth = c->depth;
    uint64_t r = enter(c, mem, pc);
    if (r != ret)
        return r == RL_PENDING ? r : (uint64_t)rl_allegrex_redirect(c, r);
    c->depth = depth;
    return RL_OK;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    int k = snprintf(buf, n, "status %08x cause %08x epc %08x badvaddr %08x", c->cp0_status, c->cp0_cause, c->cp0_epc,
                     c->cp0_bad_vaddr);
    for (unsigned i = 1; i < 32 && k > 0 && (size_t)k < n; i++)
        k += snprintf(buf + k, n - (size_t)k, ", r%u %08x", i, c->r[i]);
    if (k > 0 && (size_t)k < n)
        snprintf(buf + k, n - (size_t)k, ", hi %08x, lo %08x, pc %08llx, frames %u", c->hi, c->lo,
                 (unsigned long long)c->pc, c->depth);
}

static const rl_cpu_desc g_allegrex = {
    .name = "allegrex",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_ALLEGREX_COMMON_OFFSET,
    .code_shift = RL_ALLEGREX_CODE_SHIFT,
    .big_endian = false,
    .time_offset = offsetof(rl_ctx, time),
    .describe = describe,
};

const rl_cpu_desc *rl_allegrex_cpu(void) { return &g_allegrex; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    g_stats.misses++;
    return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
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
