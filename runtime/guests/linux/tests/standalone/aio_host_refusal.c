#include "../../sys_aio.c"

int main(void)
{
    if (lx_sys_aio_call(NR_io_setup) != sys_io_setup ||
        lx_sys_aio_call(NR_io_submit) != sys_io_submit ||
        lx_sys_aio_call(NR_io_getevents) != sys_io_getevents ||
        lx_sys_aio_call(NR_io_pgetevents) != sys_io_pgetevents ||
        lx_sys_aio_call(NR_io_cancel) != sys_io_cancel ||
        lx_sys_aio_call(NR_io_destroy) != sys_io_destroy)
        return 81;
    return lx_aio_usage(false) == -L_ENOSYS && lx_aio_usage(true) == -L_ENOSYS ? 0 : 83;
}
