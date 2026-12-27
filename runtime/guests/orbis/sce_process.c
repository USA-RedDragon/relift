#include "orbis_int.h"
#include "hle_handlers.h"

uint64_t h_sceKernelGetProcParam(rl_orbis_call *k)
{
    (void)k;
    uint64_t addr = rl_orbis_proc_param();
    if (!addr)
        rl_orbis_stop("orbis-process", "sceKernelGetProcParam: no staged process parameter");
    return addr;
}

static int g_argc = -1;
static uint64_t g_argv;

void rl_orbis_process_set_args(int argc, uint64_t argv)
{
    __atomic_store_n(&g_argv, argv, __ATOMIC_RELEASE);
    __atomic_store_n(&g_argc, argc, __ATOMIC_RELEASE);
}

uint64_t h_getargc(rl_orbis_call *k)
{
    (void)k;
    int argc = __atomic_load_n(&g_argc, __ATOMIC_ACQUIRE);
    if (argc < 0)
        rl_orbis_stop("orbis-process", "getargc: guest arguments have not been staged");
    return (uint32_t)argc;
}

uint64_t h_getargv(rl_orbis_call *k)
{
    (void)k;
    uint64_t argv = __atomic_load_n(&g_argv, __ATOMIC_ACQUIRE);
    if (!argv)
        rl_orbis_stop("orbis-process", "getargv: guest arguments have not been staged");
    return argv;
}
