#ifndef RL_LINUX_MIPS_FCNTL_H
#define RL_LINUX_MIPS_FCNTL_H

#include "mips_open.h"

static inline int64_t lx_mips_fcntl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint32_t cmd = (uint32_t)a[1];
    uint64_t args[6] = {a[0], cmd, a[2]};
    switch (cmd) {
    case L_F_DUPFD:
    case L_F_DUPFD_CLOEXEC:
    case L_F_GETFD:
    case L_F_GETFL:
        break;
    case L_F_SETFD:
        if (a[2] & ~(uint64_t)L_FD_CLOEXEC)
            goto bad_flags;
        break;
    case L_F_SETFL: {
        uint32_t flags;
        if (!lx_mips_open_decode(a[2], &flags) || (flags & ~(uint32_t)(L_O_ACCMODE | L_O_LARGEFILE | L_O_APPEND | L_O_NONBLOCK)))
            goto bad_flags;
        args[2] = flags;
        break;
    }
    default:
        rl_guest_stop_at(c, lx_arch_name, c->pc - 4, "unsupported %s fcntl command %u", lx_arch_name, cmd);
        return LX_PENDING;
    }
    int64_t result = lx_mips_file_result(c, lx_arch_name, lx_dispatch(c, mem, NR_fcntl, args));
    if (cmd != L_F_GETFL || result < 0)
        return result;
    uint32_t flags = (uint32_t)result;
    uint32_t guest = flags & L_O_ACCMODE;
    flags &= ~(uint32_t)L_O_ACCMODE;
    for (unsigned i = 0; i < sizeof lx_mips_open_flags / sizeof *lx_mips_open_flags; ++i) {
        lx_mips_open_flag f = lx_mips_open_flags[i];
        if ((flags & f.canonical) == f.canonical) {
            guest |= f.guest;
            flags &= ~f.canonical;
        }
    }
    if (!flags)
        return guest;
    args[2] = flags;
bad_flags:
    rl_guest_stop_at(c, lx_arch_name, c->pc - 4, "unsupported %s fcntl flags 0x%llx", lx_arch_name, (unsigned long long)args[2]);
    return LX_PENDING;
}

#endif
