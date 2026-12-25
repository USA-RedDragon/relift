/**
 * @file sys_misc.c
 * @brief The dispatch of the memory, time, IPC and socket batch calls
 * (lxmisc.h): lx_dispatch asks lx_misc_io_call for the calls that take a
 * descriptor (they run under lx_io_call) and lx_misc_call for the rest.
 */
#include "lxmisc.h"

lx_sys_fn *lx_misc_io_call(uint32_t nr)
{
    lx_sys_fn *f = lx_mem_io_call(nr);
    return f ? f : lx_netx_io_call(nr);
}

lx_sys_fn *lx_misc_call(uint32_t nr)
{
    lx_sys_fn *f = lx_mem_call(nr);
    if (!f)
        f = lx_time_call(nr);
    return f ? f : lx_ptimer_call(nr);
}
