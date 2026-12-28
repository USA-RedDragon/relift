#include "orbis_int.h"

static uint64_t variadic_probe(rl_orbis_call *k)
{
    rl_ctx *c = k->c;
    uint64_t sp = c->r[RL_X64_RSP], ra, stack[4];
    if ((sp & 15) || !rl_orbis_read(sp - 8, &ra, sizeof ra) || !rl_orbis_import_stack_read(k, stack, sizeof stack))
        rl_orbis_stop("orbis-variadic", "invalid stack");
    const uint64_t args[] = { stack[2], ra, sp, UINT64_C(0x1122334455667788), 55, 66 };
    const unsigned regs[] = { RL_X64_RDI, RL_X64_RSI, RL_X64_RDX, RL_X64_RCX, RL_X64_R8, RL_X64_R9 };
    for (unsigned i = 0; i < 6; ++i)
        if (c->r[regs[i]] != args[i] || k->a[i] != args[i])
            rl_orbis_stop("orbis-variadic", "argument %u", i);
    if ((uint8_t)c->r[RL_X64_RAX] != 8 || c->mxcsr != 0x3f80)
        rl_orbis_stop("orbis-variadic", "AL or MXCSR");
    for (unsigned i = 0; i < 8; ++i) {
        double value = 1.0 + i;
        uint64_t lanes[2];
        memcpy(lanes, &c->xmm[i], sizeof lanes);
        if (memcmp(&value, lanes, sizeof value) || lanes[1] != 101 + i)
            rl_orbis_stop("orbis-variadic", "XMM%u", i);
    }
    if (stack[0] != 77 || stack[1] != UINT64_C(0x4022000000000000) || stack[3] != UINT64_C(0x4024000000000000))
        rl_orbis_stop("orbis-variadic", "stack order");
    uint64_t result[] = { UINT64_C(0x400c000000000000), 909 };
    memcpy(&c->xmm[0], result, sizeof result);
    return UINT64_C(0x7777777788888888);
}