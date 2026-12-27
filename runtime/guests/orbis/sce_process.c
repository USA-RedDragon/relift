#include "orbis_int.h"
#include "hle_handlers.h"

typedef enum {
    ORBIS_MODEL_PS5_BASE,
    ORBIS_MODEL_PS5_PRO,
} orbis_console_model;

static const orbis_console_model g_console_model = ORBIS_MODEL_PS5_BASE;

static uint32_t has_trinity_mode(void)
{
    return g_console_model == ORBIS_MODEL_PS5_PRO;
}

/** The orbdata PS5 13.60 firmware annotation describes the SoC mask test, not a hardware run:
 * https://github.com/orbkit-dev/orbdata/blob/4d899a8687592a2d0a50ca5fd6f002dfd1677b67/annotations/ps5/13.60/libkernel.yaml#L2549-L2552
 * Relift implements the base console; no hardware probe is performed.
 */
uint64_t h_sceKernelHasTrinityMode(rl_orbis_call *k)
{
    (void)k;
    return has_trinity_mode();
}

uint64_t h_sceKernelIsTrinityMode(rl_orbis_call *k)
{
    (void)k;
    return has_trinity_mode();
}

uint64_t h_sceAgcGetIsTrinityMode(rl_orbis_call *k)
{
    (void)k;
    return (uint8_t)has_trinity_mode();
}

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
