#include "orbis_int.h"
#include "hle_handlers.h"

static uint64_t checked_result(const char *name, int rc)
{
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop("orbis-memory", "%s: unsupported backing or overlapping mapping output", name);
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop("orbis-memory", "%s: could not publish the mapped address", name);
    return rl_orbis_sce_error(rc);
}

static uint32_t cpu_prot(const char *name, uint64_t arg)
{
    uint32_t prot = (uint32_t)arg;
    if (prot != 0 && prot != RL_ORBIS_PROT_READ && prot != (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        rl_orbis_stop("orbis-memory", "%s: unsupported protection %#x", name, prot);
    return prot;
}

uint64_t h_sceKernelMapFlexibleMemory(rl_orbis_call *k)
{
    enum { FLEX_FIXED = 0x10, FLEX_NO_OVERWRITE = 0x80, FLEX_REJECTED = 0x8000 };
    const char *name = "sceKernelMapFlexibleMemory";
    uint32_t flags = (uint32_t)k->a[3];
    if (flags == FLEX_REJECTED)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (flags & ~(FLEX_FIXED | FLEX_NO_OVERWRITE))
        rl_orbis_stop("orbis-memory", "%s: unsupported flags %#x", name, flags);
    uint32_t prot = cpu_prot(name, k->a[2]);
    return checked_result(name, rl_orbis_flex_map(k->a[0], k->a[1], prot, flags & FLEX_FIXED, flags & FLEX_NO_OVERWRITE));
}

uint64_t h_sceKernelMprotect(rl_orbis_call *k)
{
    const char *name = "sceKernelMprotect";
    return checked_result(name, rl_orbis_flex_protect(k->a[0], k->a[1], cpu_prot(name, k->a[2])));
}

uint64_t h_sceKernelMunmap(rl_orbis_call *k)
{
    return rl_orbis_sce_error(rl_orbis_munmap(k->a[0], k->a[1]));
}

uint64_t h_sceKernelQueryMemoryProtection(rl_orbis_call *k)
{
    return checked_result("sceKernelQueryMemoryProtection", rl_orbis_flex_query_protection(k->a[0], k->a[1], k->a[2], k->a[3]));
}

uint64_t h_sceKernelVirtualQuery(rl_orbis_call *k)
{
    const char *name = "sceKernelVirtualQuery";
    uint32_t mode = (uint32_t)k->a[1];
    if (mode)
        rl_orbis_stop("orbis-memory", "%s: unsupported mode %#x", name, mode);
    if (k->a[3] != RL_ORBIS_VQUERY_SIZE)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    return checked_result(name, rl_orbis_flex_vquery(k->a[0], k->a[2]));
}
