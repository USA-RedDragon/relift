/** @file fast_write_guard.h
 * @brief Before-store notices for runtime paths outside the checked copy. */
#ifndef RL_ORBIS_FAST_WRITE_GUARD_H
#define RL_ORBIS_FAST_WRITE_GUARD_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

extern atomic_bool rl_fast_writer_active;
void rl_fast_writer_store(uint64_t addr, size_t bytes, const char *source);

/** @brief Source must have static lifetime. The recorder is the last lock;
 * release it before touching bytes. No exclusion or completion is implied. */
static inline void rl_fast_writer_notice(uint64_t addr, size_t bytes, const char *source)
{
    if (atomic_load(&rl_fast_writer_active) && bytes)
        rl_fast_writer_store(addr, bytes, source);
}

#endif
