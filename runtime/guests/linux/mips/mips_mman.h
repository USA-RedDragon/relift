#ifndef RL_LINUX_MIPS_MMAN_H
#define RL_LINUX_MIPS_MMAN_H

#include "abi.h"
#include <stdbool.h>
#include <stdint.h>

enum {
    LX_MIPS_MAP_SHARED = 0x001,
    LX_MIPS_MAP_PRIVATE = 0x002,
    LX_MIPS_MAP_TYPE = 0x00f,
    LX_MIPS_MAP_FIXED = 0x010,
    LX_MIPS_MAP_ANONYMOUS = 0x800,
    LX_MIPS_MAP_FIXED_NOREPLACE = 0x100000,
};

static inline bool lx_mips_mmap_flags(uint64_t guest, uint64_t *canonical)
{
    const uint64_t mask = LX_MIPS_MAP_TYPE | LX_MIPS_MAP_FIXED | LX_MIPS_MAP_ANONYMOUS | LX_MIPS_MAP_FIXED_NOREPLACE;
    if (guest & ~mask)
        return false;
    switch (guest & LX_MIPS_MAP_TYPE) {
    case LX_MIPS_MAP_SHARED: *canonical = L_MAP_SHARED; break;
    case LX_MIPS_MAP_PRIVATE: *canonical = L_MAP_PRIVATE; break;
    default: return false;
    }
    if (guest & LX_MIPS_MAP_FIXED)
        *canonical |= L_MAP_FIXED;
    if (guest & LX_MIPS_MAP_ANONYMOUS)
        *canonical |= L_MAP_ANONYMOUS;
    if (guest & LX_MIPS_MAP_FIXED_NOREPLACE)
        *canonical |= L_MAP_FIXED_NOREPLACE;
    return true;
}

static inline bool lx_mips_mmap_prot(uint64_t prot)
{
    return !(prot & ~(uint64_t)(L_PROT_READ | L_PROT_WRITE));
}

#endif
