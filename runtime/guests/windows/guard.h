#ifndef RELIFT_WIN_GUARD_H
#define RELIFT_WIN_GUARD_H

#include <relift/x64/abi.h>

RL_RUNTIME_API extern uint64_t rl_win_code_version;
RL_RUNTIME_API int rl_win_pristine(uint64_t lo, uint64_t hi);
RL_RUNTIME_API uint64_t rl_win_unlifted(rl_ctx *c, uint8_t *mem);

#undef RL_ENTRY_GUARD
#define RL_ENTRY_GUARD(at, lo, hi)                                                                                     \
    do {                                                                                                               \
        if (RL_UNLIKELY(__atomic_load_n(&rl_win_code_version, __ATOMIC_ACQUIRE)) && !rl_win_pristine((lo), (hi))) {    \
            c->pc = (at);                                                                                              \
            RL_MUSTTAIL return rl_win_unlifted(c, mem);                                                                \
        }                                                                                                              \
    } while (0)

#endif
