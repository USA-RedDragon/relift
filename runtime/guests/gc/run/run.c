/**
 * @file run.c
 * @brief The run layer's half that lifted code reaches: the CPU's accesses
 * outside MEM1's cached window (rl_gc_cpu_read, rl_gc_cpu_write), the halt
 * of a branch to itself, and the PowerPC layer's hooks for the GameCube.
 */
#include "gcmain.h"
#include "ppc.h"

static rl_gc *g_m;

rl_gc *rl_gc_run_machine(void) { return g_m; }

/* The n low bytes of v reversed: a register value (host order) to memory
 * order with the first byte low, and back. */
static uint64_t swap(uint64_t v, uint32_t n)
{
    uint64_t r = 0;
    for (uint32_t i = 0; i < n; i++)
        r |= (v >> (8 * i) & 0xFFu) << (8 * (n - 1 - i));
    return r;
}

uint64_t rl_gc_cpu_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)c;
    (void)mem;
    uint32_t a = (uint32_t)addr;
    int64_t off = rl_gc_mem1_offset(a, size);
    if (off >= 0) {
        const uint8_t *p = rl_gc_mem1(g_m) + off;
        uint64_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v |= (uint64_t)p[i] << (8 * i);
        return v;
    }
    return swap(rl_gc_read(g_m, a, size), size);
}

void rl_gc_cpu_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)c;
    (void)mem;
    uint32_t a = (uint32_t)addr;
    int64_t off = rl_gc_mem1_offset(a, size);
    if (off >= 0) {
        uint8_t *p = rl_gc_mem1(g_m) + off;
        for (uint32_t i = 0; i < size; i++)
            p[i] = (uint8_t)(value >> (8 * i));
        return;
    }
    rl_gc_write(g_m, a, size, (uint32_t)swap(value, size));
}

int rl_gc_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.code = 0;
    return RL_PENDING;
}

static int trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    (void)mem;
    rl_log(RL_LOG_ERROR, "gc", "the guest stopped: trap %#x at %#llx (instruction %#010x); system calls and program exceptions are not delivered yet",
           code, (unsigned long long)c->pc, insn);
    c->pend.kind = RL_PEND_EXIT_PROCESS;
    c->pend.code = 1;
    return RL_PENDING;
}

void rl_gc_run_attach(rl_gc *m)
{
    g_m = m;
    rl_ppc_set_trap_hook(trap);
    rl_ppc_set_timebase_hook(NULL);
    rl_ppc_set_timebase_hz(RL_GC_BUS_HZ / 4u);
}
