#ifndef RL_LINUX_MIPS_ERRNO_H
#define RL_LINUX_MIPS_ERRNO_H

#include "abi.h"
#include "abi_mips_linux.h"
#include "sys_keys.h"

static inline uint32_t lx_mips_errno_lookup(uint32_t e)
{
    if ((e > 0 && e <= L_ERANGE) || e == L_ENODATA)
        return e;
    static const struct { uint32_t canonical, mips; } table[] = {
        { L_EDEADLK, 45 }, { L_ENAMETOOLONG, 78 }, { L_ENOSYS, 89 },
        { L_ENOMSG, 35 }, { L_EIDRM, 36 },
        { L_ENOTEMPTY, 93 }, { L_ELOOP, 90 }, { L_EOVERFLOW, 79 },
        { L_EUSERS, 94 }, { L_ENOTSOCK, 95 }, { L_EDESTADDRREQ, 96 }, { L_EMSGSIZE, 97 },
        { L_EPROTOTYPE, 98 }, { L_ENOPROTOOPT, 99 }, { L_EPROTONOSUPPORT, 120 },
        { L_ESOCKTNOSUPPORT, 121 }, { L_ENOTSUP, 122 }, { L_EPFNOSUPPORT, 123 },
        { L_EAFNOSUPPORT, 124 }, { L_EADDRINUSE, 125 }, { L_EADDRNOTAVAIL, 126 },
        { L_ENETDOWN, 127 }, { L_ENETUNREACH, 128 }, { L_ENETRESET, 129 },
        { L_ECONNABORTED, 130 }, { L_ECONNRESET, 131 }, { L_ENOBUFS, 132 },
        { L_EISCONN, 133 }, { L_ENOTCONN, 134 }, { L_ESHUTDOWN, 143 },
        { L_ETOOMANYREFS, 144 }, { L_ETIMEDOUT, 145 }, { L_ECONNREFUSED, 146 },
        { L_EHOSTDOWN, 147 }, { L_EHOSTUNREACH, 148 }, { L_EALREADY, 149 },
        { L_EINPROGRESS, 150 }, { L_ECANCELED, 158 },
        { LX_KEY_EDQUOT, 1133 }, { LX_KEY_ENOKEY, 161 },
        { LX_KEY_EEXPIRED, 162 }, { LX_KEY_EREVOKED, 163 },
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; ++i)
        if (e == table[i].canonical)
            return table[i].mips;
    return 0;
}

static inline uint32_t lx_mips_errno(uint32_t e)
{
    uint32_t mapped = lx_mips_errno_lookup(e);
    return mapped ? mapped : e;
}

#endif
