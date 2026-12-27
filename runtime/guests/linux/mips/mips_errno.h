#ifndef RL_LINUX_MIPS_ERRNO_H
#define RL_LINUX_MIPS_ERRNO_H

#include "abi.h"
#include "abi_mips_linux.h"

static inline uint32_t lx_mips_errno(uint32_t e)
{
    if (e >= L_ENOTSOCK && e <= L_ENOPROTOOPT)
        return e + 7;
    if (e >= L_EPROTONOSUPPORT && e <= L_ENOTCONN)
        return e + 27;
    if (e >= L_ESHUTDOWN && e <= L_EINPROGRESS)
        return e + 35;
    switch (e) {
    case L_EDEADLK: return 45;
    case L_ENAMETOOLONG: return 78;
    case L_ENOSYS: return LX_MIPS_ENOSYS;
    case L_ENOTEMPTY: return 93;
    case L_ELOOP: return 90;
    case L_EOVERFLOW: return 79;
    default: return e;
    }
}

#endif
