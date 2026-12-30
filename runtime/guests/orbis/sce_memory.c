#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>
#include <stdio.h>

static uint64_t checked_result(rl_orbis_call *k, const char *name, int rc)
{
    if (rc == RL_ORBIS_FIXED_RANGE)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "address outside supported guest mapping range");
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported backing or overlapping mapping output");
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "could not publish the mapped address");
    return rl_orbis_sce_error(rc);
}

static uint32_t cpu_prot(rl_orbis_call *k, const char *name, uint64_t arg)
{
    uint32_t prot = (uint32_t)arg;
    if (prot == RL_ORBIS_PROT_WRITE)
        return RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    uint32_t cpu = prot & ~(uint32_t)RL_ORBIS_DEVICE_PROT;
    if (cpu != 0 && cpu != RL_ORBIS_PROT_READ && cpu != (RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE))
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported protection");
    return prot;
}

static uint64_t map_flexible(rl_orbis_call *k, bool named)
{
    enum { FLEX_FIXED = 0x10, FLEX_NO_OVERWRITE = 0x80, FLEX_REJECTED = 0x8000 };
    const char *name = named ? "sceKernelMapNamedFlexibleMemory" : "sceKernelMapFlexibleMemory";
    uint32_t flags = (uint32_t)k->a[3];
    if (flags == FLEX_REJECTED)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (flags & ~(FLEX_FIXED | FLEX_NO_OVERWRITE))
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported flags");
    uint32_t prot = cpu_prot(k, name, k->a[2]);
    char text[RL_ORBIS_FLEX_NAME_SIZE] = { 0 };
    if (named) {
        for (size_t i = 0; ; i++) {
            uint64_t at = k->a[4] + i;
            if (i == sizeof text)
                rl_orbis_stop_import_args(k->a, "orbis-memory", name, "name exceeds the query record");
            if (!k->a[4] || at < k->a[4] || !rl_orbis_guest_accessible(at, 1, RL_VM_R) || !rl_orbis_read(at, text + i, 1))
                rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unreadable name");
            if (!text[i]) {
                if (!i)
                    rl_orbis_stop_import_args(k->a, "orbis-memory", name, "empty name is not verified");
                break;
            }
        }
    }
    int rc = rl_orbis_flex_map(k->a[0], k->a[1], prot, flags & FLEX_FIXED, flags & FLEX_NO_OVERWRITE, named ? text : NULL);
    return checked_result(k, name, rc);
}

/** PS5 13.60 wrapper observations: https://github.com/orbkit-dev/orbdata/blob/4d899a8687592a2d0a50ca5fd6f002dfd1677b67/names/ps5/libkernel.yaml#L445-L461 */
uint64_t h_sceKernelReserveVirtualRange(rl_orbis_call *k)
{
    enum { FIXED = 0x10, NO_OVERWRITE = 0x80, NO_COALESCE = 0x400000 };
    uint32_t flags = (uint32_t)k->a[2];
    if (flags & ~(FIXED | NO_OVERWRITE | NO_COALESCE))
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelReserveVirtualRange", "unsupported reservation flags");
    int rc = rl_orbis_reserve_range(k->a[0], k->a[1], flags & FIXED, flags & NO_OVERWRITE, k->a[3]);
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelReserveVirtualRange", "unverified reservation overlap or null fixed address policy");
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelReserveVirtualRange", "reservation could not be rolled back");
    return checked_result(k, "sceKernelReserveVirtualRange", rc);
}

uint64_t h_sceKernelMapFlexibleMemory(rl_orbis_call *k) { return map_flexible(k, false); }
uint64_t h_sceKernelMapNamedFlexibleMemory(rl_orbis_call *k) { return map_flexible(k, true); }

uint64_t h_sceKernelMprotect(rl_orbis_call *k)
{
    const char *name = "sceKernelMprotect";
    if (!rl_orbis_ps5_space())
        return checked_result(k, name, rl_orbis_flex_protect(k->a[0], k->a[1], cpu_prot(k, name, k->a[2])));
    const char *kind = NULL, *reason = NULL;
    int rc = rl_orbis_ps5_mprotect(k->a[0], k->a[1], (uint32_t)k->a[2], &kind, &reason);
    if (reason)
        rl_orbis_stop("orbis-memory", "%s: %s (memory kind: %s)", name, reason, kind);
    return rl_orbis_sce_error(rc);
}

uint64_t h_sceKernelMtypeprotect(rl_orbis_call *k)
{
    const char *name = "sceKernelMtypeprotect";
    const uint32_t type = (uint32_t)k->a[2], prot = (uint32_t)k->a[3];
    const bool ps5 = rl_orbis_ps5_space();
    const bool measured = ps5 && (type == 0 || type == 3) && prot == RL_ORBIS_PROT_READ;
    const bool inferred = ps5 && type == RL_ORBIS_DIRECT_CACHED &&
                          prot == (RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ) && rl_orbis_local_control(name);
    const char *reason = "unmeasured memory type or protection";
    int rc = 0;
    if (measured || inferred) {
        reason = NULL;
        rc = rl_orbis_ps5_mtypeprotect(k->a[0], k->a[1], (uint8_t)type, prot, inferred, &reason);
    }
    if (reason) {
        char why[152];
        snprintf(why, sizeof why, "%s: type=%u prot=%#x size=%llu", reason, type, prot, (unsigned long long)k->a[1]);
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, why);
    }
    static atomic_bool warned;
    if (inferred && !rc && !atomic_exchange_explicit(&warned, true, memory_order_relaxed))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred type and protection on coherent host (physical type 0xb, 0x12 becomes 0x13 in the selected view)", name);
    return rl_orbis_sce_error(rc);
}

uint64_t h_sceKernelMunmap(rl_orbis_call *k)
{
    int rc = rl_orbis_munmap(k->a[0], k->a[1]);
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMunmap", "unsupported partial direct view unmap");
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMunmap", "could not discard the direct view");
    return checked_result(k, "sceKernelMunmap", rc);
}

uint64_t h_sceKernelQueryMemoryProtection(rl_orbis_call *k)
{
    const char *name = "sceKernelQueryMemoryProtection";
    int rc = rl_orbis_flex_query_protection(k->a[0], k->a[1], k->a[2], k->a[3]);
    if (rc == RL_ORBIS_QUERY_RESERVED)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "reserved range protection result is not verified");
    return checked_result(k, name, rc);
}

uint64_t h_sceKernelVirtualQuery(rl_orbis_call *k)
{
    const char *name = "sceKernelVirtualQuery";
    uint32_t mode = (uint32_t)k->a[1];
    if (mode)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported mode");
    if (k->a[3] != RL_ORBIS_VQUERY_SIZE)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    const char *kind = NULL;
    int rc = rl_orbis_vquery(k->a[0], k->a[2], &kind);
    if (kind)
        rl_orbis_stop_import_args_detail(k->a, "orbis-memory", name, "query record for this backing is not verified", kind);
    if (rc == RL_ORBIS_QUERY_RESERVED)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "reserved range query record is not verified");
    return checked_result(k, name, rc);
}
