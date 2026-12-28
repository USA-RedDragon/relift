#ifndef RELIFT_TEAK_ABI_H
#define RELIFT_TEAK_ABI_H

#include <relift/teak/dispatch.h>
#define rl_ctx rl_teak_cpu
#include <relift/abi_core.h>
#include <string.h>

#undef RL_JUMP
#define RL_JUMP(target, site) do { c->pc = (uint32_t)(target); return 0; } while (0)

static inline uint16_t rl_teak_read_if(rl_teak_cpu *c, unsigned active, uint16_t address)
{
    return active ? rl_teak_data_read(c, address) : 0;
}

static inline void rl_teak_store_if(rl_teak_cpu *c, unsigned active, uint16_t address, uint16_t value)
{
    if (active) rl_teak_data_write(c, address, value);
}

static inline void rl_teak_check_loop(rl_teak_cpu *c, unsigned invalid)
{
    if (invalid && !c->stop) c->stop = "teak.loop.invalid";
}

static inline void rl_teak_check_minus_modulo(rl_teak_cpu *c, unsigned unsupported)
{
    if (unsupported && !c->stop) c->stop = "teak.modulo.unsupported";
}

#endif
