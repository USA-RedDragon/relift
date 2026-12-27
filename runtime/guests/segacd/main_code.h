#ifndef RELIFT_SEGACD_MAIN_CODE_H
#define RELIFT_SEGACD_MAIN_CODE_H

#include <relift/m68k/abi.h>

/** @brief Verifies the lifted disc IP against live Genesis work RAM. */
RL_RUNTIME_API int segacd_main_code_guard(rl_ctx *c, uint64_t pc);

#undef RL_ENTRY_GUARD
#define RL_ENTRY_GUARD(at, lo, hi)                            \
    do {                                                      \
        int rl_guard_rc_ = segacd_main_code_guard(c, (at));    \
        if (RL_UNLIKELY(rl_guard_rc_ != RL_OK))                \
            return (uint64_t)rl_guard_rc_;                    \
    } while (0)

#endif
