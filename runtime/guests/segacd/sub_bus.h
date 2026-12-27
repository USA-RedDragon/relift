#ifndef RELIFT_SEGACD_SUB_BUS_H
#define RELIFT_SEGACD_SUB_BUS_H

#include <relift/m68k/abi.h>

/** @brief The sub CPU's device read: the rl_io_read of its lifted code. */
uint64_t segacd_sub_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief The sub CPU's device write: the rl_io_write of its lifted code. */
void segacd_sub_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
/** @brief Verifies the lifted disc SP against live PRG RAM. */
RL_RUNTIME_API int segacd_sub_code_guard(rl_ctx *c, uint64_t pc);

#undef RL_ENTRY_GUARD
#define RL_ENTRY_GUARD(at, lo, hi)                           \
    do {                                                     \
        int rl_guard_rc_ = segacd_sub_code_guard(c, (at));    \
        if (RL_UNLIKELY(rl_guard_rc_ != RL_OK))               \
            return (uint64_t)rl_guard_rc_;                   \
    } while (0)

#endif
