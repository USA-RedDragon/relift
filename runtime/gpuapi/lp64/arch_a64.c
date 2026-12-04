/**
 * @file arch_a64.c
 * @brief The AArch64 side of the 64-bit GPU-API thunks: AAPCS64 arguments
 * in x0 to x7 and v0 to v7, the rest in 8-byte stack slots; the result in
 * x0; a thunk returns to x30 like `ret`.
 */
#include "tg64.h"

#include <relift/arm64/abi.h>

void tg64_arch_args(const rl_ctx *c, uint8_t *mem, tg64_args *a)
{
    for (unsigned i = 0; i < 8; i++) {
        a->ai[i] = c->x[i];
        a->af[i] = c->v[i].d[0];
    }
    a->stack = c->sp;
    (void)mem;
}

void tg64_arch_ret(rl_ctx *c, uint64_t v) { c->x[0] = v; }

uint64_t tg64_arch_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_arm64_ret(c);
}
