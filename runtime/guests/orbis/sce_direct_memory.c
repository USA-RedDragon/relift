#include "orbis_int.h"
#include "hle_handlers.h"

uint64_t h_sceKernelAllocateDirectMemory(rl_orbis_call *k)
{
    if ((uint32_t)k->a[4] != 12)
        rl_orbis_stop("orbis-memory", "sceKernelAllocateDirectMemory: unsupported memory type %u", (uint32_t)k->a[4]);
    return rl_orbis_sce_error(rl_orbis_direct_allocate(k->a[0], k->a[1], k->a[2], k->a[3], k->a[5]));
}

uint64_t h_sceKernelMapDirectMemory(rl_orbis_call *k)
{
    uint32_t prot = (uint32_t)k->a[2], flags = (uint32_t)k->a[3];
    if (prot != 0 && prot != 1 && prot != 3)
        rl_orbis_stop("orbis-memory", "sceKernelMapDirectMemory: unsupported protection %#x", prot);
    if (flags != 0 && flags != 0x10)
        rl_orbis_stop("orbis-memory", "sceKernelMapDirectMemory: unsupported flags %#x", flags);
    int rc = rl_orbis_direct_map(k->a[0], k->a[1], prot, flags == 0x10, k->a[4], k->a[5]);
    if (rc == RL_ORBIS_DIRECT_HOST_PAGE)
        rl_orbis_stop("orbis-memory", "sceKernelMapDirectMemory: view exceeds host page granularity");
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop("orbis-memory", "sceKernelMapDirectMemory: unsupported overlapping fixed view");
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop("orbis-memory", "sceKernelMapDirectMemory: could not publish or restore the view");
    return rl_orbis_sce_error(rc);
}

uint64_t h_sceKernelMapDirectMemory2(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory2", "PS5 mapping contract is not verified");
}

uint64_t h_sceKernelReleaseDirectMemory(rl_orbis_call *k)
{
    int rc = rl_orbis_direct_release(k->a[0], k->a[1]);
    if (rc == RL_ORBIS_EBUSY)
        rl_orbis_stop("orbis-memory", "sceKernelReleaseDirectMemory: allocation still has live views");
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop("orbis-memory", "sceKernelReleaseDirectMemory: unsupported partial release");
    return rl_orbis_sce_error(rc);
}

uint64_t h_sceKernelGetDirectMemorySize(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_stop("orbis-memory", "sceKernelGetDirectMemorySize: no verified base PS5 pool size");
}

uint64_t h_sceKernelAllocateMainDirectMemory(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_stop("orbis-memory", "sceKernelAllocateMainDirectMemory: no verified base PS5 pool bounds");
}
