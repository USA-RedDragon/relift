/**
 * @file arch_x64.c
 * @brief The x86-64 side of the 64-bit GPU-API thunks: System V arguments
 * in rdi, rsi, rdx, rcx, r8, r9 and xmm0 to xmm7, the rest on the stack
 * after the return address; the result in rax; a thunk pops the return
 * address like `ret`.
 */
#include "tg64.h"

#include <relift/x64/abi.h>

void tg64_arch_args(const rl_ctx *c, uint8_t *mem, tg64_args *a)
{
    static const unsigned order[6] = { 7, 6, 2, 1, 8, 9 };
    memset(a, 0, sizeof *a);
    for (unsigned i = 0; i < 6; i++)
        a->ai[i] = c->r[order[i]];
    for (unsigned i = 0; i < 8; i++)
        a->af[i] = (uint64_t)c->xmm[i];
    a->stack = c->r[4] + 8;
    (void)mem;
}

void tg64_arch_ret(rl_ctx *c, uint64_t v) { c->r[0] = v; }

uint64_t tg64_arch_return(rl_ctx *c, uint8_t *mem)
{
    uint64_t ret;
    memcpy(&ret, mem + c->r[4], 8);
    c->r[4] += 8;
    return ret;
}
