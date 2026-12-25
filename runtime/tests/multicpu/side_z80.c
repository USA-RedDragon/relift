/**
 * @file side_z80.c
 * @brief The Z80 half of the mixed-CPU test: lifted functions written as the
 * Z80 lifter emits them, over relift/z80/abi.h.
 */
#include "side.h"
#include "z80.h"

static uint8_t ram[0x10000];

static RL_LIFTED(work)
{
    (void)mem;
    c->b = 0x80;
    return RL_OK;
}

static RL_LIFTED(lost) { RL_JUMP(0x7777u, 0x0200u); }

static RL_LIFTED(step)
{
    c->time.budget -= MC_STEP_COST;
    rl_sched_order(rl_common(c)->thread->clock);
    rl_io_write(c, mem, MC_LOG_ADDR, 1, 0);
    if (c->time.budget <= 0)
        return (uint64_t)rl_sync(c, mem, 0x0300u);
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x0100, 4, 0, work},
    {0x0200, 4, 0, lost},
    {0x0300, 4, 0, step},
};

static const rl_unit *unit(void)
{
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "multicpu-z80";
    return &u;
}

static uint8_t *mem(void) { return ram; }

static uint8_t none_pending(void *opaque)
{
    (void)opaque;
    return 0;
}

static const rl_z80_ints ints = {.pending = none_pending};

static int attach(rl_sched_cpu *k, struct rl_thread *t) { return rl_z80_attach(k, t, &ints); }

static int run(rl_ctx *c, uint64_t pc) { return rl_z80_run(c, ram, pc); }

static int undefined(rl_ctx *c, uint64_t pc) { return rl_undefined(c, ram, pc, 0xED000000u); }

static uint32_t tag(const rl_ctx *c) { return c->b; }

static void prime(rl_ctx *c) { c->sp = 0xFFF0; }

const mc_side mc_z80 = {
    .cpu = rl_z80_cpu,
    .unit = unit,
    .mem = mem,
    .attach = attach,
    .run = run,
    .undefined = undefined,
    .work = 0x0100,
    .lost = 0x0200,
    .step = 0x0300,
    .tag = tag,
    .prime = prime,
};
