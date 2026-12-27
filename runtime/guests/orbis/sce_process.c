#include "orbis_int.h"
#include "hle_handlers.h"

static int g_argc = -1;

void rl_orbis_process_set_argc(int argc)
{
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
