#ifndef RL_LINUX_MIPS_OPEN_H
#define RL_LINUX_MIPS_OPEN_H

#include "abi.h"
#include "arch.h"
#include "mips_errno.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct lx_mips_open_flag {
    uint32_t guest;
    uint32_t canonical;
} lx_mips_open_flag;

static const lx_mips_open_flag lx_mips_open_flags[] = {
    { 0x004010, L_O_SYNC },
    { 0x000008, L_O_APPEND },
    { 0x000010, L_O_DSYNC },
    { 0x000080, L_O_NONBLOCK },
    { 0x000100, L_O_CREAT },
    { 0x000200, L_O_TRUNC },
    { 0x000400, L_O_EXCL },
    { 0x000800, L_O_NOCTTY },
    { 0x002000, L_O_LARGEFILE },
    { 0x010000, L_O_DIRECTORY },
    { 0x020000, L_O_NOFOLLOW },
    { 0x080000, L_O_CLOEXEC },
};

static inline bool lx_mips_open_decode(uint64_t guest, uint32_t *canonical)
{
    uint32_t out;
    switch (guest & UINT64_C(3)) {
    case 0: out = L_O_RDONLY; break;
    case 1: out = L_O_WRONLY; break;
    case 2: out = L_O_RDWR; break;
    default: return false;
    }
    guest &= ~UINT64_C(3);
    for (unsigned i = 0; i < sizeof lx_mips_open_flags / sizeof *lx_mips_open_flags; ++i) {
        const lx_mips_open_flag f = lx_mips_open_flags[i];
        if ((guest & f.guest) == f.guest) {
            guest &= ~(uint64_t)f.guest;
            out |= f.canonical;
        }
    }
    if (guest)
        return false;
    *canonical = out;
    return true;
}

static inline int64_t lx_mips_file_result(rl_ctx *c, const char *abi, int64_t r)
{
    if (r >= 0 || r == LX_PENDING || r == -L_ERESTARTSYS || r == -L_ERESTARTNOHAND || r == -L_ERESTART_RESTARTBLOCK)
        return r;
    const uint64_t error = (uint64_t)-r;
    if (error <= UINT32_MAX && lx_mips_errno_lookup((uint32_t)error))
        return r;
    rl_guest_stop_at(c, abi, c->pc - 4, "unsupported %s file errno %llu", abi, (unsigned long long)error);
    return LX_PENDING;
}

static inline int64_t lx_mips_openat(rl_ctx *c, uint8_t *mem, const char *abi, uint64_t dir, uint64_t path, uint64_t flags, uint64_t mode)
{
    uint32_t canonical;
    if (!lx_mips_open_decode(flags, &canonical)) {
        rl_guest_stop_at(c, abi, c->pc - 4, "unsupported %s open flags 0x%llx", abi, (unsigned long long)flags);
        return LX_PENDING;
    }
    const uint64_t args[6] = {dir, path, canonical, mode};
    return lx_mips_file_result(c, abi, lx_dispatch(c, mem, NR_openat, args));
}

#endif
