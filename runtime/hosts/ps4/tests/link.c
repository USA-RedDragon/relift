/** Link a synthetic GameCube program against the real Orbis host and Flipper. */
#include "gcmain.h"
#include "ppc.h"

static uint64_t program(rl_ctx *c, uint8_t *mem)
{
    return rl_gc_halt(c, mem) == RL_OK ? 0 : RL_PENDING;
}

int main(int argc, char **argv)
{
    static const uint8_t dol[260] = {[2] = 1, [0x48] = 0x80, [0x4a] = 0x31, [0x93] = 4,
                                     [0xe0] = 0x80, [0xe2] = 0x31, [256] = 42};
    static const rl_fn_entry fns[] = {{0xc00, 4, 0, program}, {0x80003100, 4, 0, program}};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2, .fns = fns};
    const rl_unit *units[] = {&unit};
    rl_gc_program p = {.units = units, .unit_count = 1, .dol = dol, .dol_len = sizeof dol};
    return rl_gc_main(&p, argc, argv);
}
