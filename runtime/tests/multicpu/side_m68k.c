/**
 * @file side_m68k.c
 * @brief The 68000 half of the mixed-CPU test: lifted functions written as
 * the 68000 lifter emits them, over relift/m68k/abi.h.
 */
#include "side.h"
#include "m68k.h"

#include <stdlib.h>

static uint8_t *ram;

static RL_LIFTED(work)
{
    (void)mem;
    c->d3 = 0x68000u;
    return RL_OK;
}

static RL_LIFTED(lost) { RL_JUMP(0x777776u, 0x2200u); }

static RL_LIFTED(step)
{
    c->time.budget -= MC_STEP_COST;
    rl_sched_order(rl_common(c)->thread->clock);
    rl_io_write(c, mem, MC_LOG_ADDR, 1, 0);
    if (c->time.budget <= 0)
        return (uint64_t)rl_sync(c, mem, 0x2300u);
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x2100, 2, 0, work},
    {0x2200u, 2, 0, lost},
    {0x2300u, 2, 0, step},
};

static const rl_unit *unit(void)
{
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "multicpu-m68k";
    return &u;
}

static uint8_t *mem(void)
{
    if (!ram)
        ram = calloc(1, 1u << 24);
    return ram;
}

static const rl_m68k_ints ints;

static int attach(rl_sched_cpu *k, struct rl_thread *t) { return rl_m68k_attach(k, t, &ints); }

static int run(rl_ctx *c, uint64_t pc) { return rl_m68k_run(c, mem(), pc); }

static int undefined(rl_ctx *c, uint64_t pc) { return rl_undefined(c, mem(), pc, 0x4AFC0000u); }

static uint32_t tag(const rl_ctx *c) { return c->d3; }

static void prime(rl_ctx *c) { c->isp = 0x8000; }

const mc_side mc_m68k = {
    .cpu = rl_m68k_cpu,
    .unit = unit,
    .mem = mem,
    .attach = attach,
    .run = run,
    .undefined = undefined,
    .work = 0x2100,
    .lost = 0x2200u,
    .step = 0x2300u,
    .tag = tag,
    .prime = prime,
};
