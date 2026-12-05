/**
 * @file arch_a64.c
 * @brief The AArch64 side of the 64-bit GPU-API thunks: AAPCS64 arguments
 * in x0 to x7 and v0 to v7, the rest in 8-byte stack slots; the result in
 * x0; a thunk returns to x30 like `ret`.
 */
#include "tg64.h"

#include <relift/arm64/abi.h>

/** @brief The arm64 layer's host entry into guest code (cpus/arm64/arm64.h, outside the public header). */
int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry);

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

uint64_t tg64_guest_call(tg64_call *k, uint64_t fn, const uint64_t *args, unsigned n)
{
    rl_ctx *c = k->c;
    uint8_t saved[offsetof(rl_ctx, pend)];
    memcpy(saved, c, sizeof saved);
    for (unsigned i = 0; i < n && i < 8; i++)
        c->x[i] = args[i];
    c->sp = c->sp & ~(uint64_t)15;
    c->x[30] = 0;
    int rc = rl_call_guest(c, k->mem, fn);
    uint64_t ret = c->x[0];
    memcpy(c, saved, sizeof saved);
    return rc == RL_OK ? ret : 0;
}

uint64_t tg64_arch_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_arm64_ret(c);
}
