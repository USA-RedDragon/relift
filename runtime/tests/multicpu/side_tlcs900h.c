/**
 * @file side_tlcs900h.c
 * @brief The TLCS-900/H half of the mixed-CPU test: lifted functions written as
 * the TLCS-900/H lifter emits them, over relift/tlcs900h/abi.h.
 */
#include "side.h"
#include "tlcs900h.h"

#include <stdlib.h>

static uint8_t *ram;

static RL_LIFTED(work)
{
    (void)mem;
    c->b0xbc = 0x900u;
    return RL_OK;
}

static RL_LIFTED(lost) { RL_JUMP(0xFF7777u, 0xFF0200u); }

static RL_LIFTED(step)
{
    c->time.budget -= MC_STEP_COST;
    rl_sched_order(rl_common(c)->thread->clock);
    rl_io_write(c, mem, MC_LOG_ADDR, 1, 0);
    if (c->time.budget <= 0)
        return (uint64_t)rl_sync(c, mem, 0xFF0300u);
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0xFF0100, 2, 0, work},
    {0xFF0200u, 2, 0, lost},
    {0xFF0300u, 2, 0, step},
};

static const rl_unit *unit(void)
{
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "multicpu-tlcs900h";
    return &u;
}

static uint8_t *mem(void)
{
    if (!ram)
        ram = calloc(1, 1u << 24);
    return ram;
}

static unsigned none_pending(void *opaque, rl_tlcs900h_source *out, unsigned max)
{
    (void)opaque;
    (void)out;
    (void)max;
    return 0;
}

static const rl_tlcs900h_ints ints = {.pending = none_pending};

static int attach(rl_sched_cpu *k, struct rl_thread *t) { return rl_tlcs900h_attach(k, t, &ints); }

static int run(rl_ctx *c, uint64_t pc) { return rl_tlcs900h_run(c, mem(), pc); }

static int undefined(rl_ctx *c, uint64_t pc) { return rl_undefined(c, mem(), pc, 0x4AFC0000u); }

static uint32_t tag(const rl_ctx *c) { return c->b0xbc; }

static void prime(rl_ctx *c) { c->xsp = 0x8000; }

const mc_side mc_tlcs900h = {
    .cpu = rl_tlcs900h_cpu,
    .unit = unit,
    .mem = mem,
    .attach = attach,
    .run = run,
    .undefined = undefined,
    .work = 0xFF0100,
    .lost = 0xFF0200u,
    .step = 0xFF0300u,
    .tag = tag,
    .prime = prime,
};
