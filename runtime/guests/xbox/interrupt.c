#include "xbox_int.h"

static int interrupt_vector(xb_call *k)
{
    uint32_t level = xb_arg(k, 0), out = xb_arg(k, 1);
    if (out)
        rl_st8(k->mem, out, (uint8_t)(26u - level));
    xb_ret(k, 0x30u + level);
    return RL_OK;
}

static int init_interrupt(xb_call *k)
{
    uint32_t in = xb_arg(k, 0);
    rl_st32(k->mem, in + 0x00u, xb_arg(k, 1));
    rl_st32(k->mem, in + 0x04u, xb_arg(k, 2));
    rl_st32(k->mem, in + 0x08u, xb_arg(k, 3));
    rl_st8(k->mem, in + 0x0Cu, (uint8_t)xb_arg(k, 4));
    rl_st8(k->mem, in + 0x0Du, 0);
    rl_st8(k->mem, in + 0x0Eu, (uint8_t)xb_arg(k, 5));
    return RL_OK;
}

static int connect_interrupt(xb_call *k)
{
    rl_st8(k->mem, xb_arg(k, 0) + 0x0Du, 1);
    xb_ret(k, 1);
    return RL_OK;
}

const xb_impl_row xb_interrupt_impls[] = {
    {44, interrupt_vector}, {98, connect_interrupt}, {109, init_interrupt}, {0, NULL},
};
