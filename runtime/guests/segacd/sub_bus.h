#ifndef RELIFT_SEGACD_SUB_BUS_H
#define RELIFT_SEGACD_SUB_BUS_H

#include <relift/m68k/abi.h>

/** @brief The sub CPU's device read: the rl_io_read of its lifted code. */
uint64_t segacd_sub_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
/** @brief The sub CPU's device write: the rl_io_write of its lifted code. */
void segacd_sub_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
/** @brief Verifies the lifted disc SP against live PRG RAM. */
RL_RUNTIME_API int segacd_sub_code_guard(rl_ctx *c, uint64_t pc, uint64_t end, const rl_unit *unit, rl_fn *next);

#ifndef SEGACD_SUB_UNIT
#define SEGACD_SUB_UNIT rl_unit_segacd_sub
#endif
extern const rl_unit SEGACD_SUB_UNIT;

#undef RL_ENTRY_GUARD
#define RL_ENTRY_GUARD(at, lo, hi)                                                         \
    do {                                                                                   \
        rl_fn rl_sub_next_ = NULL;                                                         \
        int rl_guard_rc_ = segacd_sub_code_guard(c, (at), (hi), &SEGACD_SUB_UNIT, &rl_sub_next_); \
        if (RL_UNLIKELY(rl_guard_rc_ != RL_OK))                                             \
            return (uint64_t)rl_guard_rc_;                                                 \
        if (RL_UNLIKELY(rl_sub_next_))                                                      \
            RL_MUSTTAIL return rl_sub_next_(c, mem);                                        \
    } while (0)

#endif
